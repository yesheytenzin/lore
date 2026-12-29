/*
 * arm64_direct.c — direct Linux AArch64 backend for verified LangIrModule.
 *
 * Self-contained lowering on top of src/backend/arm64.{h,c}: instruction
 * emission through the shared A64 encoder, stack-slot lowering, raw-syscall
 * runtime helpers, custom GAS-style assembly writer, arm64 ELF object writer
 * and freestanding ELF executable writer.
 */
#include "arm64_direct.h"

#include "arm64.h"
#include "dwarf_line.h"
#include "dwarf_info.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The standalone IR test drivers may link arm64_direct.c without
 * dwarf_line.c.  Weak declarations let those links succeed while the full
 * compiler (and the regular harness build) uses the real deterministic
 * line-table builder. */
#if defined(__GNUC__)
#define DIRECT_ARM64_WEAK_DWARF 1
extern int dwarf_line_builder_new(const DwarfLineOptions *options,
                                  DwarfLineBuilder **out_builder)
    __attribute__((weak));
extern void dwarf_line_builder_free(DwarfLineBuilder *builder)
    __attribute__((weak));
extern int dwarf_line_add_file(DwarfLineBuilder *builder, const char *path,
                               uint32_t *out_file) __attribute__((weak));
extern int dwarf_line_add_row(DwarfLineBuilder *builder, uint32_t file,
                              uint64_t address, uint32_t line,
                              uint32_t column) __attribute__((weak));
extern int dwarf_line_end_sequence(DwarfLineBuilder *builder,
                                   uint64_t end_address)
    __attribute__((weak));
extern int dwarf_line_build(const DwarfLineBuilder *builder,
                            uint8_t **out_buf, size_t *out_len)
    __attribute__((weak));
extern void dwarf_line_free_buffer(uint8_t *buf) __attribute__((weak));
extern int dwarf_line_normalize_path(const char *path, char *out,
                                     size_t out_cap) __attribute__((weak));
extern int dwarf_info_build(const DwarfInfoModule *mod,
                            uint8_t **out_info, size_t *out_info_len,
                            uint8_t **out_abbrev, size_t *out_abbrev_len,
                            uint8_t **out_str, size_t *out_str_len,
                            uint8_t **out_eh_frame,
                            size_t *out_eh_frame_len) __attribute__((weak));
#endif

/* IEEE-754 double bit constants shared by the soft-float helpers. */
#define F64_QNAN UINT64_C(0x7ff8000000000000)
#define F64_INF UINT64_C(0x7ff0000000000000)
#define F64_SIGN UINT64_C(0x8000000000000000)
#define F64_FRAC_MASK UINT64_C(0x000fffffffffffff)
#define F64_IMPLICIT UINT64_C(0x0010000000000000)

/* ---------------------------------------------------------------------- */
/* Small growable buffers and diagnostics                                 */
/* ---------------------------------------------------------------------- */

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

/* ---------------------------------------------------------------------- */
/* Data/BSS symbols, code symbols and backend context                     */
/* ---------------------------------------------------------------------- */

typedef enum DsSec { DS_DATA = 0, DS_BSS = 1 } DsSec;

typedef struct DataSym {
  char *name;
  int sec;
  size_t off;
  size_t size;
} DataSym;

typedef struct CodeSym {
  char *name;
  size_t off;
  int defined;
  int global;
  int is_func;
  int emitted;
} CodeSym;

typedef struct DLineRow {
  size_t off; /* offset within .text */
  uint32_t line;
  uint32_t col;
  size_t seq; /* per-function sequence ordinal */
} DLineRow;

typedef struct DFunc {
  char *name;
  size_t low_off;
  size_t high_off;
  uint32_t decl_line;
  size_t body_off;
  uint32_t frame_size;
} DFunc;

typedef struct Cg {
  A64Code *code;
  Buf data;
  size_t bss_len;
  DataSym *dsyms;
  size_t n_dsyms;
  size_t cap_dsyms;
  CodeSym *csyms;
  size_t n_csyms;
  size_t cap_csyms;
  LangIrIssueList *issues;
  int failed;
  A64Label trap_r0001;
  A64Label trap_r0002;
  A64Label trap_cast;
  A64Label trap_r0003;
  A64Label trap_assert;
  A64Label trap_contract;
  A64Label trap_oom;
  /* DWARF .debug_line source rows, recorded as code is emitted. */
  DLineRow *dline_rows;
  size_t n_dline_rows;
  size_t cap_dline_rows;
  size_t *dline_ends;
  size_t n_dline_ends;
  size_t cap_dline_ends;
  /* Source path for deterministic .debug_line file entries. */
  const char *source_path;
  /* Source-level function ranges for .debug_info and .eh_frame. */
  DFunc *dfuncs;
  size_t n_dfuncs;
  size_t cap_dfuncs;
} Cg;

static void cg_fail(Cg *cg, const char *msg) {
  if (!cg->failed) {
    cg->failed = 1;
    if (cg->issues != NULL) {
      (void)lang_ir_issue_add(cg->issues, "E0000", NULL, SIZE_MAX,
                              "direct arm64 backend: %s", msg);
    }
  }
}

static void cg_a64_fail(Cg *cg, const char *what, int rc) {
  if (!cg->failed) {
    cg->failed = 1;
    if (cg->issues != NULL) {
      (void)lang_ir_issue_add(cg->issues, "E0000", NULL, SIZE_MAX,
                              "direct arm64 backend: %s failed (error %d)",
                              what, rc);
    }
  }
}

static char *dup_name(const char *name) {
  size_t n = name != NULL ? strlen(name) : 0u;
  char *copy = (char *)malloc(n + 1u);
  if (copy == NULL) {
    return NULL;
  }
  if (n > 0u) {
    memcpy(copy, name, n);
  }
  copy[n] = '\0';
  return copy;
}

/* ---------------------------------------------------------------------- */
/* DWARF .debug_line row collection                                       */
/* ---------------------------------------------------------------------- */

/* Record that the code emitted at [off, current code end) corresponds to the
 * instruction's source line/column.  Callers invoke this only after an
 * instruction emitted at least one byte, so zero-code instructions (labels,
 * nops, pops) never create rows. */
static void cg_record_line(Cg *cg, size_t off, uint32_t line, uint32_t col) {
  if (cg->failed || line == 0u || off >= a64_code_size(cg->code)) {
    return;
  }
  if (cg->n_dline_rows > 0u) {
    DLineRow *prev = &cg->dline_rows[cg->n_dline_rows - 1u];
    if (prev->seq == cg->n_dline_ends && prev->off == off) {
      return; /* never emit duplicate-address rows */
    }
  }
  if (cg->n_dline_rows == cg->cap_dline_rows) {
    size_t nc = cg->cap_dline_rows == 0u ? 64u : cg->cap_dline_rows * 2u;
    DLineRow *grown =
        (DLineRow *)realloc(cg->dline_rows, nc * sizeof(DLineRow));
    if (grown == NULL) {
      cg_fail(cg, "out of memory recording debug lines");
      return;
    }
    cg->dline_rows = grown;
    cg->cap_dline_rows = nc;
  }
  DLineRow *row = &cg->dline_rows[cg->n_dline_rows++];
  row->off = off;
  row->line = line;
  row->col = col;
  row->seq = cg->n_dline_ends;
}

/* Close the current function's line sequence at the current code offset. */
static void cg_end_debug_sequence(Cg *cg) {
  if (cg->failed) {
    return;
  }
  if (cg->n_dline_ends == cg->cap_dline_ends) {
    size_t nc = cg->cap_dline_ends == 0u ? 16u : cg->cap_dline_ends * 2u;
    size_t *grown =
        (size_t *)realloc(cg->dline_ends, nc * sizeof(size_t));
    if (grown == NULL) {
      cg_fail(cg, "out of memory recording debug sequences");
      return;
    }
    cg->dline_ends = grown;
    cg->cap_dline_ends = nc;
  }
  cg->dline_ends[cg->n_dline_ends++] = a64_code_size(cg->code);
}

static void cg_add_dfunc(Cg *cg, const char *name, size_t low_off,
                         size_t high_off, uint32_t decl_line,
                         size_t body_off, uint32_t frame_size) {
  if (cg->failed || high_off <= low_off) {
    return;
  }
  if (cg->n_dfuncs == cg->cap_dfuncs) {
    size_t nc = cg->cap_dfuncs == 0u ? 16u : cg->cap_dfuncs * 2u;
    DFunc *grown = (DFunc *)realloc(cg->dfuncs, nc * sizeof(DFunc));
    if (grown == NULL) {
      cg_fail(cg, "out of memory recording debug functions");
      return;
    }
    cg->dfuncs = grown;
    cg->cap_dfuncs = nc;
  }
  const char *src = (name != NULL && name[0] != '\0') ? name : "?";
  char *copy = dup_name(src);
  if (copy == NULL) {
    cg_fail(cg, "out of memory recording debug functions");
    return;
  }
  DFunc *df = &cg->dfuncs[cg->n_dfuncs++];
  df->name = copy;
  df->low_off = low_off;
  df->high_off = high_off;
  df->decl_line = decl_line;
  df->body_off = body_off;
  df->frame_size = frame_size;
}

static int cg_add_dsym(Cg *cg, const char *name, int sec, size_t off,
                       size_t size) {
  if (cg->failed) {
    return -1;
  }
  if (cg->n_dsyms == cg->cap_dsyms) {
    size_t nc = cg->cap_dsyms == 0 ? 32u : cg->cap_dsyms * 2u;
    DataSym *grown = (DataSym *)realloc(cg->dsyms, nc * sizeof(DataSym));
    if (grown == NULL) {
      cg_fail(cg, "out of memory");
      return -1;
    }
    cg->dsyms = grown;
    cg->cap_dsyms = nc;
  }
  char *copy = dup_name(name);
  if (copy == NULL) {
    cg_fail(cg, "out of memory");
    return -1;
  }
  int id = (int)cg->n_dsyms;
  cg->dsyms[cg->n_dsyms].name = copy;
  cg->dsyms[cg->n_dsyms].sec = sec;
  cg->dsyms[cg->n_dsyms].off = off;
  cg->dsyms[cg->n_dsyms].size = size;
  cg->n_dsyms++;
  return id;
}

static int cg_codesym_get(Cg *cg, const char *name) {
  if (cg->failed) {
    return -1;
  }
  for (size_t i = 0; i < cg->n_csyms; i++) {
    if (strcmp(cg->csyms[i].name, name) == 0) {
      return (int)i;
    }
  }
  if (cg->n_csyms == cg->cap_csyms) {
    size_t nc = cg->cap_csyms == 0 ? 32u : cg->cap_csyms * 2u;
    CodeSym *grown = (CodeSym *)realloc(cg->csyms, nc * sizeof(CodeSym));
    if (grown == NULL) {
      cg_fail(cg, "out of memory");
      return -1;
    }
    cg->csyms = grown;
    cg->cap_csyms = nc;
  }
  char *copy = dup_name(name);
  if (copy == NULL) {
    cg_fail(cg, "out of memory");
    return -1;
  }
  int id = (int)cg->n_csyms;
  cg->csyms[cg->n_csyms].name = copy;
  cg->csyms[cg->n_csyms].off = 0;
  cg->csyms[cg->n_csyms].defined = 0;
  cg->csyms[cg->n_csyms].global = 0;
  cg->csyms[cg->n_csyms].is_func = 0;
  cg->csyms[cg->n_csyms].emitted = 0;
  cg->n_csyms++;
  return id;
}

static int cg_codesym_lookup(Cg *cg, const char *name) {
  for (size_t i = 0; i < cg->n_csyms; i++) {
    if (strcmp(cg->csyms[i].name, name) == 0) {
      return (int)i;
    }
  }
  return -1;
}

static void cg_codesym_define(Cg *cg, int id, int global, int is_func) {
  if (cg->failed || id < 0 || (size_t)id >= cg->n_csyms) {
    return;
  }
  cg->csyms[id].off = a64_code_size(cg->code);
  cg->csyms[id].defined = 1;
  cg->csyms[id].global = global;
  cg->csyms[id].is_func = is_func;
}

static int cg_begin_code(Cg *cg, const char *name, int global, int is_func) {
  int id = cg_codesym_get(cg, name);
  if (cg->failed || id < 0) {
    return -1;
  }
  if (cg->csyms[id].defined) {
    cg_fail(cg, "duplicate code symbol definition");
    return -1;
  }
  cg_codesym_define(cg, id, global, is_func);
  return id;
}

/* ---------------------------------------------------------------------- */
/* Thin checked wrappers over the shared A64 encoder                      */
/* ---------------------------------------------------------------------- */

#define TRY(cg, expr)                                                       \
  do {                                                                      \
    int try_rc_ = (expr);                                                   \
    if (try_rc_ != A64_OK) {                                                \
      cg_a64_fail((cg), #expr, try_rc_);                                    \
      return;                                                               \
    }                                                                       \
  } while (0)

static A64Label cg_new_label(Cg *cg) {
  A64Label label = A64_NO_LABEL;
  if (cg->failed) {
    return 0;
  }
  int rc = a64_label_new(cg->code, &label);
  if (rc != A64_OK) {
    cg_a64_fail(cg, "a64_label_new", rc);
    return 0;
  }
  return label;
}

static void bind_label(Cg *cg, A64Label label) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_label_bind(cg->code, label));
}

static void e_mov_imm(Cg *cg, A64Reg rd, uint64_t imm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_mov_imm(cg->code, rd, imm));
}

static void e_mov_reg(Cg *cg, A64Reg rd, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_mov_reg(cg->code, rd, rm));
}

static void e_add_reg(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_add_reg(cg->code, rd, rn, rm));
}

static void e_sub_reg(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_sub_reg(cg->code, rd, rn, rm));
}

static void e_add_imm(Cg *cg, A64Reg rd, A64Reg rn, uint32_t imm12,
                      unsigned lsl) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_add_imm(cg->code, rd, rn, imm12, lsl));
}

static void e_sub_imm(Cg *cg, A64Reg rd, A64Reg rn, uint32_t imm12,
                      unsigned lsl) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_sub_imm(cg->code, rd, rn, imm12, lsl));
}

static void e_mul(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_mul(cg->code, rd, rn, rm));
}

static void e_sdiv(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_sdiv(cg->code, rd, rn, rm));
}

static void e_udiv(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_udiv(cg->code, rd, rn, rm));
}

static void e_neg(Cg *cg, A64Reg rd, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_neg(cg->code, rd, rm));
}

static void e_and_reg(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_and_reg(cg->code, rd, rn, rm));
}

static void e_orr_reg(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_orr_reg(cg->code, rd, rn, rm));
}

static void e_eor_reg(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_eor_reg(cg->code, rd, rn, rm));
}

static void e_and_imm(Cg *cg, A64Reg rd, A64Reg rn, uint64_t imm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_and_imm(cg->code, rd, rn, imm));
}

static void e_eor_imm(Cg *cg, A64Reg rd, A64Reg rn, uint64_t imm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_eor_imm(cg->code, rd, rn, imm));
}

static void e_not(Cg *cg, A64Reg rd, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_not(cg->code, rd, rm));
}

static void e_lsl_imm(Cg *cg, A64Reg rd, A64Reg rn, unsigned amount) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_lsl_imm(cg->code, rd, rn, amount));
}

static void e_lsr_imm(Cg *cg, A64Reg rd, A64Reg rn, unsigned amount) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_lsr_imm(cg->code, rd, rn, amount));
}

static void e_asr_imm(Cg *cg, A64Reg rd, A64Reg rn, unsigned amount) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_asr_imm(cg->code, rd, rn, amount));
}

static void e_lsl_reg(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_lsl_reg(cg->code, rd, rn, rm));
}

static void e_lsr_reg(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_lsr_reg(cg->code, rd, rn, rm));
}

static void e_asr_reg(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_asr_reg(cg->code, rd, rn, rm));
}

static void e_cmp_reg(Cg *cg, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_cmp_reg(cg->code, rn, rm));
}

static void e_cmp_imm(Cg *cg, A64Reg rn, uint32_t imm12, unsigned lsl) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_cmp_imm(cg->code, rn, imm12, lsl));
}

static void e_cset(Cg *cg, A64Reg rd, A64Cond cond) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_cset(cg->code, rd, cond));
}

static void e_b(Cg *cg, A64Label label) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_b_label(cg->code, label));
}

static void e_b_symbol(Cg *cg, const char *symbol) {
  if (cg->failed) {
    return;
  }
  int id = cg_codesym_get(cg, symbol);
  if (cg->failed || id < 0) {
    return;
  }
  TRY(cg, a64_b_symbol(cg->code, symbol));
}

static void e_b_cond(Cg *cg, A64Cond cond, A64Label label) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_b_cond_label(cg->code, cond, label));
}

static void e_bl_symbol(Cg *cg, const char *symbol) {
  if (cg->failed) {
    return;
  }
  int id = cg_codesym_get(cg, symbol);
  if (cg->failed || id < 0) {
    return;
  }
  TRY(cg, a64_bl_symbol(cg->code, symbol));
}

static void e_adrp_add_symbol(Cg *cg, A64Reg rd, const char *symbol) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_adrp_add_symbol(cg->code, rd, symbol));
}

static void e_cbz(Cg *cg, A64Reg rt, A64Label label) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_cbz_label(cg->code, rt, label));
}

static void e_cbnz(Cg *cg, A64Reg rt, A64Label label) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_cbnz_label(cg->code, rt, label));
}

static void e_ret(Cg *cg) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_ret(cg->code));
}

static void e_svc(Cg *cg, uint16_t imm16) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_svc(cg->code, imm16));
}

/* Materialise base + signed byte offset into Xd (never SP). */
static void emit_addr_off(Cg *cg, A64Reg xd, A64Reg rn, int64_t off) {
  if (cg->failed) {
    return;
  }
  if (rn == A64_SP) {
    e_add_imm(cg, xd, A64_SP, 0u, 0u);
  } else {
    e_mov_reg(cg, xd, rn);
  }
  if (off == 0) {
    return;
  }
  uint64_t mag = off < 0 ? (uint64_t)(-(off + 1)) + 1u : (uint64_t)off;
  int is_sub = off < 0;
  if (mag <= 4095u) {
    if (is_sub) {
      e_sub_imm(cg, xd, xd, (uint32_t)mag, 0u);
    } else {
      e_add_imm(cg, xd, xd, (uint32_t)mag, 0u);
    }
  } else if ((mag & 0xfffu) == 0u && (mag >> 12) <= 4095u) {
    if (is_sub) {
      e_sub_imm(cg, xd, xd, (uint32_t)(mag >> 12), 12u);
    } else {
      e_add_imm(cg, xd, xd, (uint32_t)(mag >> 12), 12u);
    }
  } else {
    A64Reg tmp = (xd == A64_X17) ? A64_X16 : A64_X17;
    e_mov_imm(cg, tmp, mag);
    if (is_sub) {
      e_sub_reg(cg, xd, xd, tmp);
    } else {
      e_add_reg(cg, xd, xd, tmp);
    }
  }
}

/* Load/store a 64-bit word at [rn + off]; uses x16/x17 as scratch if far. */
static void emit_ld_off(Cg *cg, A64Reg rt, A64Reg rn, int64_t off) {
  if (cg->failed) {
    return;
  }
  if (off >= 0 && off <= 32760 && (off & 7) == 0) {
    TRY(cg, a64_ldr_imm(cg->code, rt, rn, (uint32_t)off));
    return;
  }
  emit_addr_off(cg, A64_X16, rn, off);
  TRY(cg, a64_ldr_imm(cg->code, rt, A64_X16, 0u));
}

static void emit_st_off(Cg *cg, A64Reg rt, A64Reg rn, int64_t off) {
  if (cg->failed) {
    return;
  }
  if (off >= 0 && off <= 32760 && (off & 7) == 0) {
    TRY(cg, a64_str_imm(cg->code, rt, rn, (uint32_t)off));
    return;
  }
  emit_addr_off(cg, A64_X16, rn, off);
  TRY(cg, a64_str_imm(cg->code, rt, A64_X16, 0u));
}

static void e_ldr_sp(Cg *cg, A64Reg rt, uint32_t off) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_ldr_imm(cg->code, rt, A64_SP, off));
}

static void e_str_sp(Cg *cg, A64Reg rt, uint32_t off) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_str_imm(cg->code, rt, A64_SP, off));
}

static void emit_sext32(Cg *cg, A64Reg rd, A64Reg rn) {
  e_lsl_imm(cg, rd, rn, 32u);
  e_asr_imm(cg, rd, rd, 32u);
}

static void emit_zext32(Cg *cg, A64Reg rd, A64Reg rn) {
  e_lsl_imm(cg, rd, rn, 32u);
  e_lsr_imm(cg, rd, rd, 32u);
}

static A64Cond invert_cond(A64Cond cond) {
  switch (cond) {
    case A64_COND_EQ:
      return A64_COND_NE;
    case A64_COND_NE:
      return A64_COND_EQ;
    case A64_COND_CS:
      return A64_COND_CC;
    case A64_COND_CC:
      return A64_COND_CS;
    case A64_COND_MI:
      return A64_COND_PL;
    case A64_COND_PL:
      return A64_COND_MI;
    case A64_COND_VS:
      return A64_COND_VC;
    case A64_COND_VC:
      return A64_COND_VS;
    case A64_COND_HI:
      return A64_COND_LS;
    case A64_COND_LS:
      return A64_COND_HI;
    case A64_COND_GE:
      return A64_COND_LT;
    case A64_COND_LT:
      return A64_COND_GE;
    case A64_COND_GT:
      return A64_COND_LE;
    case A64_COND_LE:
      return A64_COND_GT;
    default:
      return A64_COND_AL;
  }
}

/* Branch to `trap` when `cond` holds, using a nearby inverted conditional
 * branch plus an unconditional B26 so trap distance is not B.cond-limited. */
static void emit_trap_if(Cg *cg, A64Cond cond, A64Label trap) {
  if (cg->failed) {
    return;
  }
  A64Label skip = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_b_cond(cg, invert_cond(cond), skip);
  e_b(cg, trap);
  bind_label(cg, skip);
}

/* Adjust SP by a 16-byte-aligned amount using at most two immediates. */
static void emit_adjust_sp(Cg *cg, size_t amount, int is_sub) {
  if (cg->failed || amount == 0) {
    return;
  }
  size_t remaining = amount;
  while (remaining > 0) {
    size_t chunk;
    unsigned lsl = 0u;
    if (remaining <= 4095u) {
      chunk = remaining;
    } else if ((remaining & 0xfffu) == 0x0u && (remaining >> 12) <= 4095u) {
      chunk = remaining;
      lsl = 12u;
    } else if (remaining > 4095u) {
      chunk = remaining & ~(size_t)0xfffu;
      if ((chunk >> 12) > 4095u) {
        chunk = (size_t)4095u << 12;
      }
      lsl = 12u;
    } else {
      chunk = remaining;
    }
    uint32_t imm12 = lsl == 0u ? (uint32_t)chunk : (uint32_t)(chunk >> 12);
    if (is_sub) {
      e_sub_imm(cg, A64_SP, A64_SP, imm12, lsl);
    } else {
      e_add_imm(cg, A64_SP, A64_SP, imm12, lsl);
    }
    remaining -= chunk;
    if (cg->failed) {
      return;
    }
  }
}

static void emit_copy_words(Cg *cg, A64Reg dst, A64Reg src, uint64_t count) {
  if (cg->failed || count == 0u) {
    return;
  }
  if (count <= 8u) {
    for (uint64_t k = 0; k < count; k++) {
      emit_ld_off(cg, A64_X13, src, (int64_t)(8u * k));
      emit_st_off(cg, A64_X13, dst, (int64_t)(8u * k));
    }
    return;
  }
  A64Label loop = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_mov_imm(cg, A64_X12, count);
  bind_label(cg, loop);
  TRY(cg, a64_ldr_imm(cg->code, A64_X13, src, 0u));
  TRY(cg, a64_str_imm(cg->code, A64_X13, dst, 0u));
  e_add_imm(cg, src, src, 8u, 0u);
  e_add_imm(cg, dst, dst, 8u, 0u);
  e_sub_imm(cg, A64_X12, A64_X12, 1u, 0u);
  e_cmp_imm(cg, A64_X12, 0u, 0u);
  e_b_cond(cg, A64_COND_NE, loop);
}

/* ---------------------------------------------------------------------- */
/* Runtime data layout and literals                                       */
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

static int cg_literal(Cg *cg, const char *name, const char *bytes,
                      size_t len) {
  if (cg->failed) {
    return -1;
  }
  size_t sz = len == 0 ? 1u : len;
  size_t off = cg->data.len;
  if (len > 0) {
    if (buf_append(&cg->data, bytes, len) != 0) {
      cg_fail(cg, "out of memory");
      return -1;
    }
  } else if (buf_zeros(&cg->data, 1u) != 0) {
    cg_fail(cg, "out of memory");
    return -1;
  }
  return cg_add_dsym(cg, name, DS_DATA, off, sz);
}

static int cg_bss_alloc(Cg *cg, const char *name, size_t size,
                        size_t align) {
  if (cg->failed) {
    return -1;
  }
  if (align > 1u) {
    size_t rem = cg->bss_len % align;
    if (rem != 0u) {
      cg->bss_len += align - rem;
    }
  }
  size_t off = cg->bss_len;
  cg->bss_len += size;
  return cg_add_dsym(cg, name, DS_BSS, off, size);
}

static void cg_init_data(Cg *cg, const LangIrModule *mod) {
  for (size_t i = 0; i < mod->n_strings; i++) {
    char nm[64];
    const LangIrString *s = &mod->strings[i];
    (void)snprintf(nm, sizeof(nm), "lang_str_data_%zu", i);
    size_t len = s->len;
    size_t sz = len == 0 ? 1u : len;
    size_t off = cg->data.len;
    if (len > 0) {
      if (buf_append(&cg->data, s->data, len) != 0) {
        cg_fail(cg, "out of memory");
        return;
      }
    } else if (buf_zeros(&cg->data, 1u) != 0) {
      cg_fail(cg, "out of memory");
      return;
    }
    if (cg_add_dsym(cg, nm, DS_DATA, off, sz) < 0) {
      return;
    }
    (void)snprintf(nm, sizeof(nm), "lang_str_desc_%zu", i);
    if (cg_bss_alloc(cg, nm, 16u, 8u) < 0) {
      return;
    }
  }
  for (size_t i = 0; i < mod->n_globals; i++) {
    char nm[64];
    (void)snprintf(nm, sizeof(nm), "lang_global_%zu", i);
    if (cg_bss_alloc(cg, nm, 8u, 8u) < 0) {
      return;
    }
  }
  if (cg_bss_alloc(cg, "lang_heap_cur", 8u, 8u) < 0) {
    return;
  }
  if (cg_bss_alloc(cg, "lang_heap_end", 8u, 8u) < 0) {
    return;
  }
  (void)cg_literal(cg, "lang_lit_nl", "\n", 1u);
  (void)cg_literal(cg, "lang_lit_minus", "-", 1u);
  (void)cg_literal(cg, "lang_lit_true", "true", 4u);
  (void)cg_literal(cg, "lang_lit_false", "false", 5u);
  (void)cg_literal(cg, "lang_msg_R0001", k_msg_r0001,
                   sizeof(k_msg_r0001) - 1u);
  (void)cg_literal(cg, "lang_msg_R0002", k_msg_r0002,
                   sizeof(k_msg_r0002) - 1u);
  (void)cg_literal(cg, "lang_msg_cast_range", k_msg_cast_range,
                   sizeof(k_msg_cast_range) - 1u);
  (void)cg_literal(cg, "lang_msg_R0003", k_msg_r0003,
                   sizeof(k_msg_r0003) - 1u);
  (void)cg_literal(cg, "lang_msg_assert", k_msg_assert,
                   sizeof(k_msg_assert) - 1u);
  (void)cg_literal(cg, "lang_msg_contract", k_msg_contract,
                   sizeof(k_msg_contract) - 1u);
  (void)cg_literal(cg, "lang_msg_oom", k_msg_oom,
                   sizeof(k_msg_oom) - 1u);
}

/* ---------------------------------------------------------------------- */
/* Per-function stack depth / type analysis                               */
/* ---------------------------------------------------------------------- */

typedef struct TState {
  int seen;
  uint32_t *types;
  size_t depth;
  size_t cap;
} TState;

typedef struct FnAnalysis {
  size_t *depth;  /* SIZE_MAX when unreachable */
  uint32_t *top;  /* type of top before instruction, or NO_INDEX */
  size_t max_depth;
  size_t max_spill;
} FnAnalysis;

static void tstate_free(TState *s) {
  free(s->types);
  s->types = NULL;
  s->depth = 0;
  s->cap = 0;
  s->seen = 0;
}

static int tstate_push(TState *s, uint32_t type) {
  if (s->depth == s->cap) {
    size_t nc = s->cap == 0 ? 8u : s->cap * 2u;
    uint32_t *grown =
        (uint32_t *)realloc(s->types, nc * sizeof(uint32_t));
    if (grown == NULL) {
      return -1;
    }
    s->types = grown;
    s->cap = nc;
  }
  s->types[s->depth++] = type;
  return 0;
}

static int tstate_copy(TState *dst, const TState *src) {
  memset(dst, 0, sizeof(*dst));
  dst->seen = 1;
  dst->depth = src->depth;
  if (src->depth > 0) {
    dst->types = (uint32_t *)malloc(src->depth * sizeof(uint32_t));
    if (dst->types == NULL) {
      return -1;
    }
    memcpy(dst->types, src->types, src->depth * sizeof(uint32_t));
    dst->cap = src->depth;
  }
  return 0;
}

static int analyze_queue_push(size_t **q, size_t *len, size_t *cap,
                              size_t v) {
  if (*len == *cap) {
    size_t nc = *cap == 0 ? 32u : *cap * 2u;
    size_t *grown = (size_t *)realloc(*q, nc * sizeof(size_t));
    if (grown == NULL) {
      return -1;
    }
    *q = grown;
    *cap = nc;
  }
  (*q)[(*len)++] = v;
  return 0;
}

static void analysis_free(FnAnalysis *a) {
  free(a->depth);
  free(a->top);
  memset(a, 0, sizeof(*a));
}

static void analysis_issue(LangIrIssueList *issues, const LangIrFunction *fn,
                           size_t pos, const char *fmt, ...) {
  char msg[256];
  va_list ap;
  va_start(ap, fmt);
  (void)vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  (void)lang_ir_issue_add(issues, "E0000", fn->name != NULL ? fn->name : "?",
                          pos, "%s", msg);
}

static void analysis_type_name(const LangIrModule *mod, uint32_t type,
                               char *buf, size_t cap) {
  if (mod != NULL && type < mod->n_types) {
    lang_ir_type_format(mod, type, buf, cap);
  } else {
    (void)snprintf(buf, cap, "type#%u", (unsigned)type);
  }
}

static int analysis_pop_expect(const LangIrModule *mod,
                               const LangIrFunction *fn, TState *st,
                               uint32_t want, size_t pos,
                               LangIrIssueList *issues, const char *what) {
  if (st->depth == 0) {
    analysis_issue(issues, fn, pos, "%s operand stack underflow", what);
    return 1;
  }
  uint32_t got = st->types[st->depth - 1u];
  if (got != want) {
    char eb[64];
    char gb[64];
    analysis_type_name(mod, want, eb, sizeof(eb));
    analysis_type_name(mod, got, gb, sizeof(gb));
    analysis_issue(issues, fn, pos, "%s operand type mismatch: expected %s, found %s",
                   what, eb, gb);
    return 1;
  }
  st->depth--;
  return 0;
}

static int analysis_pop_any(const LangIrFunction *fn, TState *st, size_t pos,
                            LangIrIssueList *issues, const char *what,
                            uint32_t *out_type) {
  if (st->depth == 0) {
    analysis_issue(issues, fn, pos, "%s operand stack underflow", what);
    return 1;
  }
  st->depth--;
  if (out_type != NULL) {
    *out_type = st->types[st->depth];
  }
  return 0;
}

static int analysis_merge(TState *states, size_t target, const TState *cur,
                          size_t **queue, size_t *qlen, size_t *qcap) {
  TState *dst = &states[target];
  if (!dst->seen) {
    if (tstate_copy(dst, cur) != 0) {
      return -1;
    }
    if (analyze_queue_push(queue, qlen, qcap, target) != 0) {
      return -1;
    }
    return 0;
  }
  if (dst->depth != cur->depth) {
    return 1;
  }
  for (size_t i = 0; i < cur->depth; i++) {
    if (dst->types[i] != cur->types[i]) {
      return 1;
    }
  }
  return 2; /* consistent join, no enqueue */
}

static int analyze_function(const LangIrModule *mod,
                            const LangIrFunction *fn, FnAnalysis *out,
                            LangIrIssueList *issues) {
  memset(out, 0, sizeof(*out));
  size_t n = fn->n_instrs;
  size_t nmax = n == 0 ? 1u : n;
  out->depth = (size_t *)malloc(nmax * sizeof(size_t));
  out->top = (uint32_t *)malloc(nmax * sizeof(uint32_t));
  if (out->depth == NULL || out->top == NULL) {
    analysis_free(out);
    analysis_issue(issues, fn, SIZE_MAX,
                   "out of memory in direct arm64 analysis");
    return 1;
  }
  for (size_t i = 0; i < nmax; i++) {
    out->depth[i] = SIZE_MAX;
    out->top[i] = LANG_IR_NO_INDEX;
  }
  uint32_t *label_pos = NULL;
  if (fn->n_labels > 0) {
    label_pos = (uint32_t *)malloc(fn->n_labels * sizeof(uint32_t));
    if (label_pos == NULL) {
      analysis_free(out);
      analysis_issue(issues, fn, SIZE_MAX,
                     "out of memory in direct arm64 analysis");
      return 1;
    }
    for (uint32_t l = 0; l < fn->n_labels; l++) {
      label_pos[l] = LANG_IR_NO_INDEX;
    }
    for (size_t i = 0; i < n; i++) {
      if (fn->instrs[i].op == LIR_LABEL && fn->instrs[i].a < fn->n_labels) {
        if (label_pos[fn->instrs[i].a] != LANG_IR_NO_INDEX) {
          analysis_issue(issues, fn, i, "duplicate definition of label L%u",
                         (unsigned)fn->instrs[i].a);
          free(label_pos);
          analysis_free(out);
          return 1;
        }
        label_pos[fn->instrs[i].a] = (uint32_t)i;
      }
    }
  }
  TState *states = (TState *)calloc(nmax, sizeof(TState));
  if (states == NULL) {
    free(label_pos);
    analysis_free(out);
    analysis_issue(issues, fn, SIZE_MAX,
                   "out of memory in direct arm64 analysis");
    return 1;
  }
  size_t *queue = NULL;
  size_t qlen = 0;
  size_t qcap = 0;
  size_t qhead = 0;
  int rc = 0;
  if (n > 0) {
    states[0].seen = 1;
    if (analyze_queue_push(&queue, &qlen, &qcap, 0) != 0) {
      rc = 1;
      analysis_issue(issues, fn, SIZE_MAX,
                     "out of memory in direct arm64 analysis");
    }
  }
  while (rc == 0 && qhead < qlen) {
    size_t pos = queue[qhead++];
    TState cur;
    memset(&cur, 0, sizeof(cur));
    if (tstate_copy(&cur, &states[pos]) != 0) {
      analysis_issue(issues, fn, pos,
                     "out of memory in direct arm64 analysis");
      rc = 1;
      break;
    }
    out->depth[pos] = cur.depth;
    out->top[pos] =
        cur.depth > 0 ? cur.types[cur.depth - 1u] : LANG_IR_NO_INDEX;
    if (cur.depth > out->max_depth) {
      out->max_depth = cur.depth;
    }
    const LangIrInstr *in = &fn->instrs[pos];
    int fallthrough = 1;
    int conditional = 0;
    size_t jump_target = SIZE_MAX;
    int type_ok = 1;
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
      case LIR_PUSH_STR: {
        uint32_t want = LIR_T_VOID;
        if (in->op == LIR_PUSH_I32) {
          want = LIR_T_I32;
        } else if (in->op == LIR_PUSH_I64) {
          want = LIR_T_I64;
        } else if (in->op == LIR_PUSH_U32) {
          want = LIR_T_U32;
        } else if (in->op == LIR_PUSH_U64) {
          want = LIR_T_U64;
        } else if (in->op == LIR_PUSH_BOOL) {
          want = LIR_T_BOOL;
        } else if (in->op == LIR_PUSH_F64) {
          want = LIR_T_F64;
        } else {
          want = LIR_T_STR;
        }
        if (in->type != want) {
          char eb[64];
          char gb[64];
          analysis_type_name(mod, want, eb, sizeof(eb));
          analysis_type_name(mod, in->type, gb, sizeof(gb));
          analysis_issue(issues, fn, pos,
                         "push type mismatch: expected %s, found %s", eb, gb);
          rc = 1;
          type_ok = 0;
        } else if (in->op == LIR_PUSH_STR &&
                   in->a >= mod->n_strings) {
          analysis_issue(issues, fn, pos, "string index %u out of range",
                         (unsigned)in->a);
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_LOAD_LOCAL:
        if (in->a >= fn->n_locals) {
          analysis_issue(issues, fn, pos, "local index %u out of range",
                         (unsigned)in->a);
          rc = 1;
          type_ok = 0;
        } else if (in->type != fn->locals[in->a].type) {
          analysis_issue(issues, fn, pos, "local load type mismatch");
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_STORE_LOCAL:
        if (in->a >= fn->n_locals) {
          analysis_issue(issues, fn, pos, "local index %u out of range",
                         (unsigned)in->a);
          rc = 1;
          type_ok = 0;
        } else if (in->type != fn->locals[in->a].type) {
          analysis_issue(issues, fn, pos, "local store type mismatch");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                       issues, "store.local") != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_LOAD_GLOBAL:
        if (in->a >= mod->n_globals) {
          analysis_issue(issues, fn, pos, "global index %u out of range",
                         (unsigned)in->a);
          rc = 1;
          type_ok = 0;
        } else if (in->type != mod->globals[in->a].type) {
          analysis_issue(issues, fn, pos, "global load type mismatch");
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_STORE_GLOBAL:
        if (in->a >= mod->n_globals) {
          analysis_issue(issues, fn, pos, "global index %u out of range",
                         (unsigned)in->a);
          rc = 1;
          type_ok = 0;
        } else if (in->type != mod->globals[in->a].type) {
          analysis_issue(issues, fn, pos, "global store type mismatch");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                       issues, "store.global") != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_ARRAY_NEW: {
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ARRAY) {
          analysis_issue(issues, fn, pos, "array.new requires an array type");
          rc = 1;
          type_ok = 0;
          break;
        }
        const LangIrType *t = &mod->types[in->type];
        if ((int64_t)in->a != t->len) {
          analysis_issue(issues, fn, pos, "array.new element count mismatch");
          rc = 1;
          type_ok = 0;
          break;
        }
        for (uint32_t k = 0; k < in->a; k++) {
          if (analysis_pop_expect(mod, fn, &cur, t->elem, pos, issues,
                                  "array.new") != 0) {
            rc = 1;
            type_ok = 0;
            break;
          }
        }
        if (type_ok && tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_ARRAY_GET: {
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ARRAY) {
          analysis_issue(issues, fn, pos, "array.get requires an array type");
          rc = 1;
          type_ok = 0;
          break;
        }
        uint32_t idx_t = LANG_IR_NO_INDEX;
        if (analysis_pop_any(fn, &cur, pos, issues, "array.get", &idx_t) != 0 ||
            !lang_ir_type_is_integer(mod, idx_t)) {
          if (rc == 0) {
            analysis_issue(issues, fn, pos, "array index must be an integer");
          }
          rc = 1;
          type_ok = 0;
          break;
        }
        if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                "array.get") != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (tstate_push(&cur, mod->types[in->type].elem) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_ARRAY_SET: {
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ARRAY) {
          analysis_issue(issues, fn, pos, "array.set requires an array type");
          rc = 1;
          type_ok = 0;
          break;
        }
        const LangIrType *t = &mod->types[in->type];
        if (analysis_pop_expect(mod, fn, &cur, t->elem, pos, issues,
                                "array.set") != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        uint32_t idx_t = LANG_IR_NO_INDEX;
        if (analysis_pop_any(fn, &cur, pos, issues, "array.set", &idx_t) != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (!lang_ir_type_is_integer(mod, idx_t)) {
          analysis_issue(issues, fn, pos, "array index must be an integer");
          rc = 1;
          type_ok = 0;
          break;
        }
        if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                "array.set") != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_STRUCT_NEW: {
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_STRUCT ||
            mod->types[in->type].fields == NULL) {
          analysis_issue(issues, fn, pos, "struct.new requires a struct type");
          rc = 1;
          type_ok = 0;
          break;
        }
        const LangIrType *t = &mod->types[in->type];
        if (in->a != t->n_fields) {
          analysis_issue(issues, fn, pos, "struct.new field count mismatch");
          rc = 1;
          type_ok = 0;
          break;
        }
        for (uint32_t k = t->n_fields; k > 0; k--) {
          if (analysis_pop_expect(mod, fn, &cur, t->fields[k - 1u].type, pos,
                                  issues, "struct.new") != 0) {
            rc = 1;
            type_ok = 0;
            break;
          }
        }
        if (type_ok && tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_STRUCT_GET: {
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_STRUCT ||
            in->a >= mod->types[in->type].n_fields) {
          analysis_issue(issues, fn, pos, "invalid struct.get");
          rc = 1;
          type_ok = 0;
          break;
        }
        const LangIrType *t = &mod->types[in->type];
        if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                "struct.get") != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (tstate_push(&cur, t->fields[in->a].type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_STRUCT_SET: {
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_STRUCT ||
            in->a >= mod->types[in->type].n_fields) {
          analysis_issue(issues, fn, pos, "invalid struct.set");
          rc = 1;
          type_ok = 0;
          break;
        }
        const LangIrType *t = &mod->types[in->type];
        if (analysis_pop_expect(mod, fn, &cur, t->fields[in->a].type, pos,
                                issues, "struct.set") != 0 ||
            analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                "struct.set") != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_ENUM_NEW: {
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ENUM ||
            mod->types[in->type].variants == NULL ||
            in->a >= mod->types[in->type].n_variants) {
          analysis_issue(issues, fn, pos, "invalid enum.new");
          rc = 1;
          type_ok = 0;
          break;
        }
        const LangIrType *t = &mod->types[in->type];
        const LangIrVariant *v = &t->variants[in->a];
        if (in->b != v->n_payload ||
            (v->n_payload > 0u && v->payload_types == NULL)) {
          analysis_issue(issues, fn, pos, "enum.new payload mismatch");
          rc = 1;
          type_ok = 0;
          break;
        }
        for (uint32_t k = v->n_payload; k > 0; k--) {
          if (analysis_pop_expect(mod, fn, &cur, v->payload_types[k - 1u],
                                  pos, issues, "enum.new") != 0) {
            rc = 1;
            type_ok = 0;
            break;
          }
        }
        if (type_ok && tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_ENUM_TAG:
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ENUM) {
          analysis_issue(issues, fn, pos, "enum.tag requires an enum type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "enum.tag") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, LIR_T_I32) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_ENUM_PAYLOAD: {
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ENUM ||
            mod->types[in->type].variants == NULL ||
            in->a >= mod->types[in->type].n_variants ||
            in->b >= mod->types[in->type].variants[in->a].n_payload) {
          analysis_issue(issues, fn, pos, "invalid enum.payload");
          rc = 1;
          type_ok = 0;
          break;
        }
        uint32_t pt = mod->types[in->type]
                          .variants[in->a]
                          .payload_types[in->b];
        if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                "enum.payload") != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (tstate_push(&cur, pt) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_STR_LEN:
        if (analysis_pop_expect(mod, fn, &cur, LIR_T_STR, pos, issues,
                                "str.len") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, LIR_T_U32) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_STR_GET: {
        uint32_t idx_t = LANG_IR_NO_INDEX;
        if (analysis_pop_any(fn, &cur, pos, issues, "str.get", &idx_t) != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (!lang_ir_type_is_integer(mod, idx_t)) {
          analysis_issue(issues, fn, pos, "string index must be an integer");
          rc = 1;
          type_ok = 0;
          break;
        }
        if (analysis_pop_expect(mod, fn, &cur, LIR_T_STR, pos, issues,
                                "str.get") != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (tstate_push(&cur, LIR_T_U32) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_CAST: {
        uint32_t src_t = LANG_IR_NO_INDEX;
        if (in->type >= mod->n_types ||
            !(lang_ir_type_is_numeric(mod, in->type) ||
              in->type == LIR_T_BOOL)) {
          analysis_issue(issues, fn, pos, "cast target must be numeric or bool");
          rc = 1;
          type_ok = 0;
          break;
        }
        if (analysis_pop_any(fn, &cur, pos, issues, "cast", &src_t) != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (!(lang_ir_type_is_numeric(mod, src_t) || src_t == LIR_T_BOOL)) {
          analysis_issue(issues, fn, pos,
                         "cast operand must be numeric or bool");
          rc = 1;
          type_ok = 0;
          break;
        }
        if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_NEG:
        if (in->type >= mod->n_types ||
            !lang_ir_type_is_numeric(mod, in->type)) {
          analysis_issue(issues, fn, pos, "neg requires a numeric type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "neg") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_NOT:
        if (in->type != LIR_T_BOOL) {
          analysis_issue(issues, fn, pos, "not requires bool type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, LIR_T_BOOL, pos, issues,
                                       "not") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, LIR_T_BOOL) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_BITNOT:
        if (in->type >= mod->n_types ||
            !lang_ir_type_is_integer(mod, in->type)) {
          analysis_issue(issues, fn, pos, "bitnot requires an integer type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "bitnot") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_ADD:
      case LIR_SUB:
      case LIR_MUL:
      case LIR_DIV:
        if (in->type >= mod->n_types ||
            !(lang_ir_type_is_numeric(mod, in->type) ||
              (in->op == LIR_ADD && in->type == LIR_T_STR))) {
          analysis_issue(issues, fn, pos,
                         "arithmetic requires a numeric type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "arithmetic") != 0 ||
                   analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "arithmetic") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_MOD:
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR:
        if (in->type >= mod->n_types ||
            !lang_ir_type_is_integer(mod, in->type)) {
          analysis_issue(issues, fn, pos,
                         "operator requires an integer type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "integer operator") != 0 ||
                   analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "integer operator") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE: {
        int is_eq = in->op == LIR_EQ || in->op == LIR_NE;
        int ok_type = in->type < mod->n_types &&
                      (lang_ir_type_is_numeric(mod, in->type) ||
                       in->type == LIR_T_STR ||
                       (is_eq && in->type == LIR_T_BOOL));
        if (!ok_type) {
          analysis_issue(issues, fn, pos, "invalid comparison type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "comparison") != 0 ||
                   analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "comparison") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, LIR_T_BOOL) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_DUP: {
        if (cur.depth == 0) {
          analysis_issue(issues, fn, pos, "dup operand stack underflow");
          rc = 1;
          type_ok = 0;
          break;
        }
        uint32_t top = cur.types[cur.depth - 1u];
        if (tstate_push(&cur, top) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_POP:
        if (cur.depth == 0) {
          analysis_issue(issues, fn, pos, "pop operand stack underflow");
          rc = 1;
          type_ok = 0;
        } else {
          cur.depth--;
        }
        break;
      case LIR_JMP:
      case LIR_JZ:
      case LIR_JNZ:
        if (in->op != LIR_JMP &&
            analysis_pop_expect(mod, fn, &cur, LIR_T_BOOL, pos, issues,
                                "branch") != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (in->a >= fn->n_labels || label_pos == NULL ||
            label_pos[in->a] == LANG_IR_NO_INDEX) {
          analysis_issue(issues, fn, pos, "jump target label %u is undefined",
                         (unsigned)in->a);
          rc = 1;
          type_ok = 0;
          break;
        }
        jump_target = label_pos[in->a];
        if (in->op == LIR_JMP) {
          fallthrough = 0;
        } else {
          conditional = 1;
        }
        break;
      case LIR_CALL: {
        if (in->a >= mod->n_funcs) {
          analysis_issue(issues, fn, pos, "call target %u out of range",
                         (unsigned)in->a);
          rc = 1;
          type_ok = 0;
          break;
        }
        const LangIrFunction *callee = &mod->funcs[in->a];
        for (size_t k = callee->n_params; k > 0; k--) {
          if (analysis_pop_expect(mod, fn, &cur,
                                  callee->param_types[k - 1u], pos, issues,
                                  "call") != 0) {
            rc = 1;
            type_ok = 0;
            break;
          }
        }
        if (!type_ok) {
          break;
        }
        if (callee->ret_type != LIR_T_VOID &&
            tstate_push(&cur, callee->ret_type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        if (in->a >= (uint32_t)LIR_B_COUNT ||
            lang_ir_builtin_arity(in->a) != (int)in->b) {
          analysis_issue(issues, fn, pos, "invalid builtin call");
          rc = 1;
          type_ok = 0;
          break;
        }
        for (uint32_t k = in->b; k > 0; k--) {
          if (analysis_pop_expect(mod, fn, &cur,
                                  lang_ir_builtin_arg_type(in->a, k - 1u), pos,
                                  issues, "builtin") != 0) {
            rc = 1;
            type_ok = 0;
            break;
          }
        }
        if (!type_ok) {
          break;
        }
        uint32_t rt = lang_ir_builtin_ret_type(in->a);
        if (rt != LIR_T_VOID && tstate_push(&cur, rt) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_RET:
        fallthrough = 0;
        if (in->type != LIR_T_VOID) {
          if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                  "ret") != 0) {
            rc = 1;
            type_ok = 0;
          }
        }
        break;
      default:
        analysis_issue(issues, fn, pos, "unsupported opcode %d in direct arm64 analysis",
                       (int)in->op);
        rc = 1;
        type_ok = 0;
        break;
    }
    if (rc == 0 && cur.depth > out->max_depth) {
      out->max_depth = cur.depth;
    }
    if (rc == 0 && type_ok) {
      if (conditional && jump_target != SIZE_MAX) {
        int mr = analysis_merge(states, jump_target, &cur, &queue, &qlen,
                                &qcap);
        if (mr < 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
        } else if (mr == 1) {
          analysis_issue(issues, fn, pos,
                         "inconsistent operand stack at branch target");
          rc = 1;
        }
      }
      if (rc == 0 && fallthrough && pos + 1u < n) {
        int mr = analysis_merge(states, pos + 1u, &cur, &queue, &qlen,
                                &qcap);
        if (mr < 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
        } else if (mr == 1) {
          analysis_issue(issues, fn, pos,
                         "inconsistent operand stack at control-flow join");
          rc = 1;
        }
      }
      if (rc == 0 && !conditional && jump_target != SIZE_MAX) {
        int mr = analysis_merge(states, jump_target, &cur, &queue, &qlen,
                                &qcap);
        if (mr < 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
        } else if (mr == 1) {
          analysis_issue(issues, fn, pos,
                         "inconsistent operand stack at jump target");
          rc = 1;
        }
      }
    }
    tstate_free(&cur);
  }
  for (size_t i = 0; i < nmax; i++) {
    tstate_free(&states[i]);
  }
  free(states);
  free(label_pos);
  free(queue);
  if (rc != 0) {
    analysis_free(out);
    if (issues != NULL && issues->count == 0u) {
      analysis_issue(issues, fn, SIZE_MAX,
                     "malformed function in direct arm64 analysis");
    }
    return 1;
  }
  /* Compute maximum outgoing stack arguments for user calls.  AAPCS64
   * integer/pointer convention used here: x0..x7 carry all argument kinds
   * (f64 as raw bits), every extra argument spills to the stack. */
  for (size_t i = 0; i < n; i++) {
    if (out->depth[i] == SIZE_MAX || fn->instrs[i].op != LIR_CALL) {
      continue;
    }
    if (fn->instrs[i].a >= mod->n_funcs) {
      continue;
    }
    const LangIrFunction *callee = &mod->funcs[fn->instrs[i].a];
    size_t spill = callee->n_params > 8u ? callee->n_params - 8u : 0u;
    if (spill > out->max_spill) {
      out->max_spill = spill;
    }
  }
  return 0;
}

/* Naming / per-function emission helpers                                 */
/* ---------------------------------------------------------------------- */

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

static uint32_t fn_decl_line(const LangIrFunction *fn) {
  for (size_t i = 0u; i < fn->n_instrs; i++) {
    if (fn->instrs[i].line != 0u) {
      return fn->instrs[i].line;
    }
  }
  return 1u;
}

static const A64Reg k_arg_reg[8] = {
    A64_X0, A64_X1, A64_X2, A64_X3, A64_X4, A64_X5, A64_X6, A64_X7};

typedef struct FnGen {
  Cg *cg;
  const LangIrModule *mod;
  const LangIrFunction *fn;
  FnAnalysis an;
  size_t n_locals;
  size_t outbytes;
  size_t framesize;
  A64Label epi_label;
  A64Label *ulabels;
  unsigned char *ulabel_def;
} FnGen;

static size_t fn_local_off(const FnGen *g, uint32_t idx) {
  return g->outbytes + 8u * (size_t)idx;
}

static size_t fn_stack_off(const FnGen *g, size_t idx) {
  return g->outbytes + 8u * (g->n_locals + idx);
}

static size_t fn_incoming_off(const FnGen *g, size_t spill) {
  return g->framesize + 16u + 8u * spill;
}

static void emit_load_local(FnGen *g, uint32_t idx, A64Reg r) {
  emit_ld_off(g->cg, r, A64_SP, (int64_t)fn_local_off(g, idx));
}

static void emit_store_local(FnGen *g, uint32_t idx, A64Reg r) {
  emit_st_off(g->cg, r, A64_SP, (int64_t)fn_local_off(g, idx));
}

static void emit_load_stack(FnGen *g, size_t idx, A64Reg r) {
  emit_ld_off(g->cg, r, A64_SP, (int64_t)fn_stack_off(g, idx));
}

static void emit_store_stack(FnGen *g, size_t idx, A64Reg r) {
  emit_st_off(g->cg, r, A64_SP, (int64_t)fn_stack_off(g, idx));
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

static int a64_cast_target_unsigned(uint32_t target_kind, uint32_t dst_type) {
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

/* Emit integer conversion/cast in x9 (input and output) for source IR type
 * src_type and target described by `in`. */
static void emit_cast_value(FnGen *g, const LangIrInstr *in,
                            uint32_t src_type) {
  Cg *cg = g->cg;
  uint32_t dst_type = in->type;
  uint32_t target_kind = in->a;
  int src_is_f64 = src_type == LIR_T_F64;
  int dst_is_f64 = dst_type == LIR_T_F64;
  int target_unsigned = a64_cast_target_unsigned(target_kind, dst_type);

  if (target_kind == (uint32_t)LANG_TYPE_U8 ||
      target_kind == (uint32_t)LANG_TYPE_U16 ||
      target_kind == (uint32_t)LANG_TYPE_I8 ||
      target_kind == (uint32_t)LANG_TYPE_I16) {
    if (src_is_f64) {
      e_mov_reg(cg, A64_X0, A64_X9);
      e_mov_imm(cg, A64_X1, target_unsigned ? 1u : 0u);
      e_bl_symbol(cg, "__lang_rt_f64_to_int");
      e_mov_reg(cg, A64_X9, A64_X0);
    }
    if (target_kind == (uint32_t)LANG_TYPE_U8) {
      e_and_imm(cg, A64_X9, A64_X9, UINT64_C(0xff));
    } else if (target_kind == (uint32_t)LANG_TYPE_U16) {
      e_and_imm(cg, A64_X9, A64_X9, UINT64_C(0xffff));
    } else if (target_kind == (uint32_t)LANG_TYPE_I8) {
      e_lsl_imm(cg, A64_X9, A64_X9, 56u);
      e_asr_imm(cg, A64_X9, A64_X9, 56u);
    } else {
      e_lsl_imm(cg, A64_X9, A64_X9, 48u);
      e_asr_imm(cg, A64_X9, A64_X9, 48u);
    }
    return;
  }
  if (src_type == dst_type &&
      !(dst_is_f64 && target_kind == (uint32_t)LANG_TYPE_F32)) {
    return;
  }
  if (dst_is_f64) {
    int f32_round = target_kind == (uint32_t)LANG_TYPE_F32;
    if (src_is_f64) {
      if (f32_round) {
        e_mov_reg(cg, A64_X0, A64_X9);
        e_bl_symbol(cg, "__lang_rt_f64_round_f32");
        e_mov_reg(cg, A64_X9, A64_X0);
      }
      return;
    }
    int src_signed = lang_ir_type_is_signed(g->mod, src_type);
    e_mov_reg(cg, A64_X0, A64_X9);
    if (src_type != LIR_T_BOOL && src_signed) {
      e_bl_symbol(cg, "__lang_rt_f64_from_i64");
    } else {
      e_bl_symbol(cg, "__lang_rt_f64_from_u64");
    }
    if (f32_round) {
      e_bl_symbol(cg, "__lang_rt_f64_round_f32");
    }
    e_mov_reg(cg, A64_X9, A64_X0);
    return;
  }
  if (src_is_f64) {
    if (dst_type == LIR_T_BOOL) {
      e_mov_imm(cg, A64_X10, UINT64_C(0x7fffffffffffffff));
      e_and_reg(cg, A64_X11, A64_X9, A64_X10);
      e_cmp_imm(cg, A64_X11, 0u, 0u);
      e_cset(cg, A64_X9, A64_COND_NE);
      e_mov_imm(cg, A64_X10, F64_INF);
      e_cmp_reg(cg, A64_X11, A64_X10);
      e_cset(cg, A64_X10, A64_COND_LS);
      e_and_reg(cg, A64_X9, A64_X9, A64_X10);
      return;
    }
    e_mov_reg(cg, A64_X0, A64_X9);
    e_mov_imm(cg, A64_X1, target_unsigned ? 1u : 0u);
    e_bl_symbol(cg, "__lang_rt_f64_to_int");
    e_mov_reg(cg, A64_X9, A64_X0);
  }
  if (dst_type == LIR_T_BOOL) {
    e_cmp_imm(cg, A64_X9, 0u, 0u);
    e_cset(cg, A64_X9, A64_COND_NE);
  } else if (dst_type == LIR_T_I32) {
    emit_sext32(cg, A64_X9, A64_X9);
  } else if (dst_type == LIR_T_U32) {
    emit_zext32(cg, A64_X9, A64_X9);
  }
}

typedef struct IntTypes {
  int is64;
  int is_signed;
} IntTypes;

static IntTypes int_types(const LangIrModule *mod, uint32_t type) {
  IntTypes t;
  t.is64 = type == LIR_T_I64 || type == LIR_T_U64;
  t.is_signed = lang_ir_type_is_signed(mod, type);
  return t;
}

/* Canonicalise a 32-bit result (x11) given signedness; for 64-bit no-op. */
static void canon_result(Cg *cg, IntTypes it, A64Reg rd) {
  if (it.is64) {
    return;
  }
  if (it.is_signed) {
    emit_sext32(cg, rd, rd);
  } else {
    emit_zext32(cg, rd, rd);
  }
}

/* Emit a binary integer operation.  Result in x11; inputs already in x9,x10. */
static void emit_int_binop_regs(Cg *cg, const LangIrModule *mod,
                                const LangIrInstr *in) {
  uint32_t type = in->type;
  IntTypes it = int_types(mod, type);
  int is64 = it.is64;
  int is_signed = it.is_signed;
  switch (in->op) {
    case LIR_ADD:
      e_add_reg(cg, A64_X11, A64_X9, A64_X10);
      if (is_signed) {
        if (is64) {
          e_eor_reg(cg, A64_X12, A64_X9, A64_X11);
          e_eor_reg(cg, A64_X13, A64_X10, A64_X11);
          e_and_reg(cg, A64_X12, A64_X12, A64_X13);
          e_cmp_imm(cg, A64_X12, 0u, 0u);
          emit_trap_if(cg, A64_COND_MI, cg->trap_r0002);
        } else {
          emit_sext32(cg, A64_X12, A64_X11);
          e_cmp_reg(cg, A64_X12, A64_X11);
          emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
          e_mov_reg(cg, A64_X11, A64_X12);
        }
      } else {
        canon_result(cg, it, A64_X11);
      }
      break;
    case LIR_SUB:
      e_sub_reg(cg, A64_X11, A64_X9, A64_X10);
      if (is_signed) {
        if (is64) {
          e_eor_reg(cg, A64_X12, A64_X9, A64_X10);
          e_eor_reg(cg, A64_X13, A64_X9, A64_X11);
          e_and_reg(cg, A64_X12, A64_X12, A64_X13);
          e_cmp_imm(cg, A64_X12, 0u, 0u);
          emit_trap_if(cg, A64_COND_MI, cg->trap_r0002);
        } else {
          emit_sext32(cg, A64_X12, A64_X11);
          e_cmp_reg(cg, A64_X12, A64_X11);
          emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
          e_mov_reg(cg, A64_X11, A64_X12);
        }
      } else {
        canon_result(cg, it, A64_X11);
      }
      break;
    case LIR_MUL:
      e_mul(cg, A64_X11, A64_X9, A64_X10);
      if (is_signed && !is64) {
        emit_sext32(cg, A64_X12, A64_X11);
        e_cmp_reg(cg, A64_X12, A64_X11);
        emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
        e_mov_reg(cg, A64_X11, A64_X12);
      } else if (is_signed && is64) {
        A64Label skip = cg_new_label(cg);
        A64Label do_div = cg_new_label(cg);
        if (cg->failed) {
          return;
        }
        e_cmp_imm(cg, A64_X9, 0u, 0u);
        e_b_cond(cg, A64_COND_EQ, skip);
        e_mov_imm(cg, A64_X14, UINT64_C(0xffffffffffffffff));
        e_cmp_reg(cg, A64_X9, A64_X14);
        e_b_cond(cg, A64_COND_NE, do_div);
        e_mov_imm(cg, A64_X15, UINT64_C(0x8000000000000000));
        e_cmp_reg(cg, A64_X10, A64_X15);
        emit_trap_if(cg, A64_COND_EQ, cg->trap_r0002);
        bind_label(cg, do_div);
        e_sdiv(cg, A64_X12, A64_X11, A64_X9);
        e_cmp_reg(cg, A64_X12, A64_X10);
        emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
        bind_label(cg, skip);
      } else {
        canon_result(cg, it, A64_X11);
      }
      break;
    case LIR_DIV:
    case LIR_MOD: {
      e_cmp_imm(cg, A64_X10, 0u, 0u);
      emit_trap_if(cg, A64_COND_EQ, cg->trap_r0003);
      if (is_signed) {
        A64Label not_min = cg_new_label(cg);
        if (cg->failed) {
          return;
        }
        e_mov_imm(cg, A64_X12,
                  is64 ? UINT64_C(0x8000000000000000)
                       : UINT64_C(0xffffffff80000000));
        e_cmp_reg(cg, A64_X9, A64_X12);
        e_b_cond(cg, A64_COND_NE, not_min);
        e_mov_imm(cg, A64_X13, UINT64_C(0xffffffffffffffff));
        e_cmp_reg(cg, A64_X10, A64_X13);
        emit_trap_if(cg, A64_COND_EQ, cg->trap_r0002);
        bind_label(cg, not_min);
        e_sdiv(cg, A64_X11, A64_X9, A64_X10);
      } else {
        e_udiv(cg, A64_X11, A64_X9, A64_X10);
      }
      if (in->op == LIR_MOD) {
        e_mul(cg, A64_X12, A64_X11, A64_X10);
        e_sub_reg(cg, A64_X11, A64_X9, A64_X12);
      }
      canon_result(cg, it, A64_X11);
      break;
    }
    case LIR_BITAND:
      e_and_reg(cg, A64_X11, A64_X9, A64_X10);
      canon_result(cg, it, A64_X11);
      break;
    case LIR_BITOR:
      e_orr_reg(cg, A64_X11, A64_X9, A64_X10);
      canon_result(cg, it, A64_X11);
      break;
    case LIR_BITXOR:
      e_eor_reg(cg, A64_X11, A64_X9, A64_X10);
      canon_result(cg, it, A64_X11);
      break;
    case LIR_SHL:
      e_and_imm(cg, A64_X10, A64_X10, is64 ? UINT64_C(63) : UINT64_C(31));
      e_lsl_reg(cg, A64_X11, A64_X9, A64_X10);
      canon_result(cg, it, A64_X11);
      break;
    case LIR_SHR:
      e_and_imm(cg, A64_X10, A64_X10, is64 ? UINT64_C(63) : UINT64_C(31));
      if (is_signed) {
        e_asr_reg(cg, A64_X11, A64_X9, A64_X10);
      } else {
        e_lsr_reg(cg, A64_X11, A64_X9, A64_X10);
      }
      canon_result(cg, it, A64_X11);
      break;
    default:
      cg_fail(cg, "unsupported integer binary operation");
      break;
  }
}

static void emit_compare(FnGen *g, const LangIrInstr *in, size_t lhs_slot,
                         size_t rhs_slot, size_t res_slot) {
  Cg *cg = g->cg;
  uint32_t type = in->type;
  if (type == LIR_T_STR) {
    emit_load_stack(g, lhs_slot, A64_X0);
    emit_load_stack(g, rhs_slot, A64_X1);
    if (in->op == LIR_EQ || in->op == LIR_NE) {
      e_bl_symbol(cg, "__lang_rt_str_eq");
      if (in->op == LIR_NE) {
        e_eor_imm(cg, A64_X0, A64_X0, UINT64_C(1));
      }
    } else {
      e_bl_symbol(cg, "__lang_rt_str_cmp");
      e_cmp_imm(cg, A64_X0, 0u, 0u);
      A64Cond cond = A64_COND_LT;
      if (in->op == LIR_LE) {
        cond = A64_COND_LE;
      } else if (in->op == LIR_GT) {
        cond = A64_COND_GT;
      } else if (in->op == LIR_GE) {
        cond = A64_COND_GE;
      }
      e_cset(cg, A64_X0, cond);
    }
    emit_store_stack(g, res_slot, A64_X0);
    return;
  }
  if (type == LIR_T_F64) {
    emit_load_stack(g, lhs_slot, A64_X0);
    emit_load_stack(g, rhs_slot, A64_X1);
    e_bl_symbol(cg, "__lang_rt_f64_cmp");
    switch (in->op) {
      case LIR_EQ:
        e_cmp_imm(cg, A64_X0, 0u, 0u);
        e_cset(cg, A64_X0, A64_COND_EQ);
        break;
      case LIR_NE:
        e_cmp_imm(cg, A64_X0, 0u, 0u);
        e_cset(cg, A64_X0, A64_COND_NE);
        break;
      case LIR_LT:
        e_mov_imm(cg, A64_X1, UINT64_C(0xffffffffffffffff));
        e_cmp_reg(cg, A64_X0, A64_X1);
        e_cset(cg, A64_X0, A64_COND_EQ);
        break;
      case LIR_LE:
        e_cmp_imm(cg, A64_X0, 0u, 0u);
        e_cset(cg, A64_X0, A64_COND_LE);
        break;
      case LIR_GT:
        e_cmp_imm(cg, A64_X0, 1u, 0u);
        e_cset(cg, A64_X0, A64_COND_EQ);
        break;
      default:
        e_cmp_imm(cg, A64_X0, 1u, 0u);
        e_cset(cg, A64_X0, A64_COND_LS);
        break;
    }
    emit_store_stack(g, res_slot, A64_X0);
    return;
  }
  IntTypes it = int_types(g->mod, type);
  emit_load_stack(g, lhs_slot, A64_X9);
  emit_load_stack(g, rhs_slot, A64_X10);
  e_cmp_reg(cg, A64_X9, A64_X10);
  A64Cond cond = A64_COND_EQ;
  switch (in->op) {
    case LIR_EQ:
      cond = A64_COND_EQ;
      break;
    case LIR_NE:
      cond = A64_COND_NE;
      break;
    case LIR_LT:
      cond = it.is_signed ? A64_COND_LT : A64_COND_CC;
      break;
    case LIR_LE:
      cond = it.is_signed ? A64_COND_LE : A64_COND_LS;
      break;
    case LIR_GT:
      cond = it.is_signed ? A64_COND_GT : A64_COND_HI;
      break;
    default:
      cond = it.is_signed ? A64_COND_GE : A64_COND_CS;
      break;
  }
  e_cset(cg, A64_X9, cond);
  emit_store_stack(g, res_slot, A64_X9);
}

static void emit_user_call(FnGen *g, const LangIrInstr *in, size_t d) {
  Cg *cg = g->cg;
  const LangIrFunction *callee = &g->mod->funcs[in->a];
  size_t n = callee->n_params;
  size_t base = d - n;
  size_t gi = 0;
  size_t spill = 0;
  for (size_t k = 0; k < n; k++) {
    if (gi < 8u) {
      emit_load_stack(g, base + k, k_arg_reg[gi]);
      gi++;
    } else {
      emit_load_stack(g, base + k, A64_X9);
      emit_st_off(cg, A64_X9, A64_SP, (int64_t)(8u * spill));
      spill++;
    }
  }
  char name[160];
  fn_symbol_name(g->mod, in->a, name, sizeof(name));
  e_bl_symbol(cg, name);
  if (callee->ret_type != LIR_T_VOID) {
    emit_store_stack(g, base, A64_X0);
  }
}

static void emit_write_literal(Cg *cg, const char *symbol, uint64_t len,
                               uint64_t fd) {
  e_adrp_add_symbol(cg, A64_X1, symbol);
  e_mov_imm(cg, A64_X0, fd);
  e_mov_imm(cg, A64_X2, len);
  e_mov_imm(cg, A64_X8, 64u);
  e_svc(cg, 0u);
}

static void emit_write_desc(FnGen *g, size_t slot, uint64_t fd) {
  Cg *cg = g->cg;
  emit_load_stack(g, slot, A64_X9);
  emit_ld_off(cg, A64_X1, A64_X9, 0);
  emit_ld_off(cg, A64_X2, A64_X9, 8);
  e_mov_imm(cg, A64_X0, fd);
  e_mov_imm(cg, A64_X8, 64u);
  e_svc(cg, 0u);
}

static void emit_builtin_call(FnGen *g, const LangIrInstr *in, size_t d) {
  Cg *cg = g->cg;
  unsigned b = in->a;
  size_t argc = (size_t)in->b;
  size_t base = d - argc;
  switch (b) {
    case LIR_B_PRINT_STR:
      emit_write_desc(g, base, 1u);
      break;
    case LIR_B_PRINT_I32:
      emit_load_stack(g, base, A64_X0);
      e_bl_symbol(cg, "__lang_rt_print_i32");
      break;
    case LIR_B_PRINT_I64:
      emit_load_stack(g, base, A64_X0);
      e_bl_symbol(cg, "__lang_rt_print_i64");
      break;
    case LIR_B_PRINT_U32:
      emit_load_stack(g, base, A64_X0);
      e_bl_symbol(cg, "__lang_rt_print_u32");
      break;
    case LIR_B_PRINT_U64:
      emit_load_stack(g, base, A64_X0);
      e_bl_symbol(cg, "__lang_rt_print_u64");
      break;
    case LIR_B_PRINT_BOOL:
      emit_load_stack(g, base, A64_X0);
      e_bl_symbol(cg, "__lang_rt_print_bool");
      break;
    case LIR_B_PRINT_NL:
      emit_write_literal(cg, "lang_lit_nl", 1u, 1u);
      break;
    case LIR_B_EPRINT_STR:
      emit_write_desc(g, base, 2u);
      break;
    case LIR_B_EPRINT_NL:
      emit_write_literal(cg, "lang_lit_nl", 1u, 2u);
      break;
    case LIR_B_ASSERT:
      emit_load_stack(g, base, A64_X9);
      e_cmp_imm(cg, A64_X9, 0u, 0u);
      emit_trap_if(cg, A64_COND_EQ, cg->trap_assert);
      break;
    case LIR_B_CONTRACT:
      emit_load_stack(g, base, A64_X9);
      e_cmp_imm(cg, A64_X9, 0u, 0u);
      emit_trap_if(cg, A64_COND_EQ, cg->trap_contract);
      break;
    case LIR_B_STR_LEN:
      emit_load_stack(g, base, A64_X0);
      emit_ld_off(cg, A64_X0, A64_X0, 8);
      emit_zext32(cg, A64_X0, A64_X0);
      break;
    case LIR_B_STR_CONCAT:
      emit_load_stack(g, base, A64_X0);
      emit_load_stack(g, base + 1u, A64_X1);
      e_bl_symbol(cg, "__lang_rt_str_concat");
      break;
    default:
      cg_fail(cg, "unsupported builtin in direct arm64 backend");
      break;
  }
  if (lang_ir_builtin_ret_type(b) != LIR_T_VOID) {
    emit_store_stack(g, base, A64_X0);
  }
}

static void emit_bounds_imm(Cg *cg, A64Reg idx, uint64_t len,
                            A64Label trap) {
  e_mov_imm(cg, A64_X16, len);
  e_cmp_reg(cg, idx, A64_X16);
  emit_trap_if(cg, A64_COND_CS, trap);
}

static void emit_function(Cg *cg, const LangIrModule *mod, size_t fi) {
  const LangIrFunction *fn = &mod->funcs[fi];
  FnGen g;
  memset(&g, 0, sizeof(g));
  g.cg = cg;
  g.mod = mod;
  g.fn = fn;
  g.n_locals = fn->n_locals;
  if (analyze_function(mod, fn, &g.an, cg->issues) != 0) {
    cg_fail(cg, "function analysis failed");
    return;
  }
  g.outbytes = 8u * g.an.max_spill;
  size_t total = g.outbytes + 8u * (fn->n_locals + g.an.max_depth);
  total = (total + 15u) & ~(size_t)15u;
  g.framesize = total;
  g.epi_label = cg_new_label(cg);
  size_t nl = fn->n_labels == 0 ? 1u : (size_t)fn->n_labels;
  g.ulabels = (A64Label *)calloc(nl, sizeof(A64Label));
  g.ulabel_def = (unsigned char *)calloc(nl, 1u);
  if (g.ulabels == NULL || g.ulabel_def == NULL) {
    cg_fail(cg, "out of memory");
    goto cleanup;
  }
  for (uint32_t l = 0; l < fn->n_labels; l++) {
    g.ulabels[l] = cg_new_label(cg);
  }
  char sym[160];
  fn_symbol_name(mod, fi, sym, sizeof(sym));
  size_t func_start = a64_code_size(cg->code);
  uint32_t decl_line = fn_decl_line(fn);
  (void)cg_begin_code(cg, sym, 1, 1);
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  emit_adjust_sp(cg, g.framesize, 1);
  size_t body_off = a64_code_size(cg->code);
  size_t gi = 0;
  size_t spill = 0;
  for (size_t k = 0; k < fn->n_params; k++) {
    if (gi < 8u) {
      emit_store_local(&g, (uint32_t)k, k_arg_reg[gi]);
      gi++;
    } else {
      emit_ld_off(cg, A64_X9, A64_SP, (int64_t)fn_incoming_off(&g, spill));
      emit_store_local(&g, (uint32_t)k, A64_X9);
      spill++;
    }
  }
  for (size_t pos = 0; pos < fn->n_instrs && !cg->failed; pos++) {
    size_t d = g.an.depth[pos];
    if (d == SIZE_MAX) {
      continue;
    }
    const LangIrInstr *in = &fn->instrs[pos];
    size_t line_off = a64_code_size(cg->code);
    switch (in->op) {
      case LIR_NOP:
        break;
      case LIR_LABEL:
        if (in->a < fn->n_labels && g.ulabel_def[in->a] == 0u) {
          g.ulabel_def[in->a] = 1u;
          bind_label(cg, g.ulabels[in->a]);
        }
        break;
      case LIR_PUSH_I32: {
        int64_t v = (int64_t)(int32_t)in->i64;
        e_mov_imm(cg, A64_X9, (uint64_t)v);
        emit_store_stack(&g, d, A64_X9);
        break;
      }
      case LIR_PUSH_I64:
        e_mov_imm(cg, A64_X9, (uint64_t)in->i64);
        emit_store_stack(&g, d, A64_X9);
        break;
      case LIR_PUSH_U32:
        e_mov_imm(cg, A64_X9, (uint64_t)(uint32_t)in->u64);
        emit_store_stack(&g, d, A64_X9);
        break;
      case LIR_PUSH_U64:
        e_mov_imm(cg, A64_X9, (uint64_t)in->u64);
        emit_store_stack(&g, d, A64_X9);
        break;
      case LIR_PUSH_BOOL:
        e_mov_imm(cg, A64_X9, in->u64 != 0u ? 1u : 0u);
        emit_store_stack(&g, d, A64_X9);
        break;
      case LIR_PUSH_F64: {
        uint64_t bits = 0;
        memcpy(&bits, &in->f64, sizeof(bits));
        e_mov_imm(cg, A64_X9, bits);
        emit_store_stack(&g, d, A64_X9);
        break;
      }
      case LIR_PUSH_STR: {
        if (in->a >= mod->n_strings) {
          cg_fail(cg, "string index out of range");
          break;
        }
        char nm[64];
        (void)snprintf(nm, sizeof(nm), "lang_str_desc_%u",
                       (unsigned)in->a);
        e_adrp_add_symbol(cg, A64_X9, nm);
        emit_store_stack(&g, d, A64_X9);
        break;
      }
      case LIR_LOAD_LOCAL:
        emit_load_local(&g, in->a, A64_X9);
        emit_store_stack(&g, d, A64_X9);
        break;
      case LIR_STORE_LOCAL:
        emit_load_stack(&g, d - 1u, A64_X9);
        emit_store_local(&g, in->a, A64_X9);
        break;
      case LIR_LOAD_GLOBAL: {
        if (in->a >= mod->n_globals) {
          cg_fail(cg, "global index out of range");
          break;
        }
        char nm[64];
        (void)snprintf(nm, sizeof(nm), "lang_global_%u",
                       (unsigned)in->a);
        e_adrp_add_symbol(cg, A64_X9, nm);
        TRY(cg, a64_ldr_imm(cg->code, A64_X10, A64_X9, 0u));
        emit_store_stack(&g, d, A64_X10);
        break;
      }
      case LIR_STORE_GLOBAL: {
        if (in->a >= mod->n_globals) {
          cg_fail(cg, "global index out of range");
          break;
        }
        char nm[64];
        (void)snprintf(nm, sizeof(nm), "lang_global_%u",
                       (unsigned)in->a);
        e_adrp_add_symbol(cg, A64_X9, nm);
        emit_load_stack(&g, d - 1u, A64_X10);
        TRY(cg, a64_str_imm(cg->code, A64_X10, A64_X9, 0u));
        break;
      }
      case LIR_ARRAY_NEW: {
        uint32_t count = in->a;
        uint64_t bytes = 8u * (uint64_t)(count == 0u ? 1u : count);
        e_mov_imm(cg, A64_X0, bytes);
        e_bl_symbol(cg, "__lang_rt_alloc");
        e_mov_reg(cg, A64_X9, A64_X0);
        for (uint32_t k = 0; k < count; k++) {
          emit_load_stack(&g, d - (size_t)count + (size_t)k, A64_X10);
          emit_st_off(cg, A64_X10, A64_X9, (int64_t)(8u * (size_t)k));
        }
        emit_store_stack(&g, d - (size_t)count, A64_X9);
        break;
      }
      case LIR_ARRAY_GET: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        emit_load_stack(&g, d - 2u, A64_X9);
        emit_load_stack(&g, d - 1u, A64_X10);
        emit_bounds_imm(cg, A64_X10, len, cg->trap_r0001);
        e_lsl_imm(cg, A64_X10, A64_X10, 3u);
        e_add_reg(cg, A64_X9, A64_X9, A64_X10);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        emit_store_stack(&g, d - 2u, A64_X9);
        break;
      }
      case LIR_ARRAY_SET: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        emit_load_stack(&g, d - 2u, A64_X10);
        emit_bounds_imm(cg, A64_X10, len, cg->trap_r0001);
        uint64_t bytes = 8u * (len == 0u ? 1u : len);
        e_mov_imm(cg, A64_X0, bytes);
        e_bl_symbol(cg, "__lang_rt_alloc");
        e_mov_reg(cg, A64_X8, A64_X0);
        emit_load_stack(&g, d - 3u, A64_X9);
        e_mov_reg(cg, A64_X10, A64_X8);
        emit_copy_words(cg, A64_X10, A64_X9, len);
        emit_load_stack(&g, d - 2u, A64_X10);
        e_lsl_imm(cg, A64_X10, A64_X10, 3u);
        e_add_reg(cg, A64_X10, A64_X8, A64_X10);
        emit_load_stack(&g, d - 1u, A64_X11);
        TRY(cg, a64_str_imm(cg->code, A64_X11, A64_X10, 0u));
        emit_store_stack(&g, d - 3u, A64_X8);
        break;
      }
      case LIR_STRUCT_NEW: {
        uint32_t count = in->a;
        uint64_t bytes = 8u * (uint64_t)(count == 0u ? 1u : count);
        e_mov_imm(cg, A64_X0, bytes);
        e_bl_symbol(cg, "__lang_rt_alloc");
        e_mov_reg(cg, A64_X9, A64_X0);
        for (uint32_t k = 0; k < count; k++) {
          emit_load_stack(&g, d - (size_t)count + (size_t)k, A64_X10);
          emit_st_off(cg, A64_X10, A64_X9, (int64_t)(8u * (size_t)k));
        }
        emit_store_stack(&g, d - (size_t)count, A64_X9);
        break;
      }
      case LIR_STRUCT_GET:
        emit_load_stack(&g, d - 1u, A64_X9);
        emit_ld_off(cg, A64_X9, A64_X9, (int64_t)(8u * (size_t)in->a));
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_STRUCT_SET: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t bytes = 8u * (uint64_t)(t->n_fields == 0u ? 1u : t->n_fields);
        e_mov_imm(cg, A64_X0, bytes);
        e_bl_symbol(cg, "__lang_rt_alloc");
        e_mov_reg(cg, A64_X8, A64_X0);
        emit_load_stack(&g, d - 2u, A64_X9);
        e_mov_reg(cg, A64_X10, A64_X8);
        emit_copy_words(cg, A64_X10, A64_X9, (uint64_t)t->n_fields);
        emit_load_stack(&g, d - 1u, A64_X11);
        emit_st_off(cg, A64_X11, A64_X8,
                    (int64_t)(8u * (size_t)in->a));
        emit_store_stack(&g, d - 2u, A64_X8);
        break;
      }
      case LIR_ENUM_NEW: {
        uint32_t variant = in->a;
        uint32_t payload = in->b;
        uint32_t total_p = enum_total_payloads(mod, in->type);
        uint32_t prefix = enum_variant_prefix(mod, in->type, variant);
        uint64_t bytes = 8u * (uint64_t)(1u + total_p);
        e_mov_imm(cg, A64_X0, bytes);
        e_bl_symbol(cg, "__lang_rt_alloc");
        e_mov_reg(cg, A64_X9, A64_X0);
        e_mov_imm(cg, A64_X10, (uint64_t)variant);
        TRY(cg, a64_str_imm(cg->code, A64_X10, A64_X9, 0u));
        for (uint32_t k = 0; k < payload; k++) {
          emit_load_stack(&g, d - (size_t)payload + (size_t)k, A64_X11);
          emit_st_off(cg, A64_X11, A64_X9,
                      (int64_t)(8u * (size_t)(1u + prefix + k)));
        }
        emit_store_stack(&g, d - (size_t)payload, A64_X9);
        break;
      }
      case LIR_ENUM_TAG:
        emit_load_stack(&g, d - 1u, A64_X9);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        emit_sext32(cg, A64_X9, A64_X9);
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_ENUM_PAYLOAD: {
        uint32_t prefix = enum_variant_prefix(mod, in->type, in->a);
        emit_load_stack(&g, d - 1u, A64_X9);
        emit_ld_off(cg, A64_X9, A64_X9,
                    (int64_t)(8u * (size_t)(1u + prefix + in->b)));
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      }
      case LIR_STR_LEN:
        emit_load_stack(&g, d - 1u, A64_X9);
        emit_ld_off(cg, A64_X9, A64_X9, 8);
        emit_zext32(cg, A64_X9, A64_X9);
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_STR_GET: {
        emit_load_stack(&g, d - 2u, A64_X9);
        emit_load_stack(&g, d - 1u, A64_X10);
        emit_ld_off(cg, A64_X11, A64_X9, 8);
        e_cmp_reg(cg, A64_X10, A64_X11);
        emit_trap_if(cg, A64_COND_CS, cg->trap_r0001);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        e_add_reg(cg, A64_X9, A64_X9, A64_X10);
        e_and_imm(cg, A64_X12, A64_X9, UINT64_C(7));
        e_lsl_imm(cg, A64_X12, A64_X12, 3u);
        e_lsr_imm(cg, A64_X13, A64_X9, 3u);
        e_lsl_imm(cg, A64_X13, A64_X13, 3u);
        TRY(cg, a64_ldr_imm(cg->code, A64_X13, A64_X13, 0u));
        e_lsr_reg(cg, A64_X13, A64_X13, A64_X12);
        e_and_imm(cg, A64_X13, A64_X13, UINT64_C(0xff));
        emit_store_stack(&g, d - 2u, A64_X13);
        break;
      }
      case LIR_CAST: {
        uint32_t src_type = g.an.top[pos];
        emit_load_stack(&g, d - 1u, A64_X9);
        emit_cast_value(&g, in, src_type);
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      }
      case LIR_NEG:
        emit_load_stack(&g, d - 1u, A64_X9);
        if (in->type == LIR_T_F64) {
          e_mov_imm(cg, A64_X10, UINT64_C(0x8000000000000000));
          e_eor_reg(cg, A64_X9, A64_X9, A64_X10);
        } else {
          uint32_t ty = in->type;
          IntTypes it = int_types(mod, ty);
          if (it.is_signed) {
            if (it.is64) {
              e_mov_imm(cg, A64_X10, UINT64_C(0x8000000000000000));
              e_cmp_reg(cg, A64_X9, A64_X10);
              emit_trap_if(cg, A64_COND_EQ, cg->trap_r0002);
              e_neg(cg, A64_X9, A64_X9);
            } else {
              e_neg(cg, A64_X9, A64_X9);
              emit_sext32(cg, A64_X10, A64_X9);
              e_cmp_reg(cg, A64_X10, A64_X9);
              emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
              e_mov_reg(cg, A64_X9, A64_X10);
            }
          } else {
            e_neg(cg, A64_X9, A64_X9);
            canon_result(cg, it, A64_X9);
          }
        }
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_NOT:
        emit_load_stack(&g, d - 1u, A64_X9);
        e_eor_imm(cg, A64_X9, A64_X9, UINT64_C(1));
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_BITNOT: {
        uint32_t ty = in->type;
        IntTypes it = int_types(mod, ty);
        emit_load_stack(&g, d - 1u, A64_X9);
        e_not(cg, A64_X9, A64_X9);
        canon_result(cg, it, A64_X9);
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      }
      case LIR_ADD:
        if (in->type == LIR_T_STR) {
          emit_load_stack(&g, d - 2u, A64_X0);
          emit_load_stack(&g, d - 1u, A64_X1);
          e_bl_symbol(cg, "__lang_rt_str_concat");
          emit_store_stack(&g, d - 2u, A64_X0);
        } else if (in->type == LIR_T_F64) {
          emit_load_stack(&g, d - 2u, A64_X0);
          emit_load_stack(&g, d - 1u, A64_X1);
          e_mov_imm(cg, A64_X2, 0u);
          e_bl_symbol(cg, "__lang_rt_f64_addsub");
          emit_store_stack(&g, d - 2u, A64_X0);
        } else {
          emit_load_stack(&g, d - 2u, A64_X9);
          emit_load_stack(&g, d - 1u, A64_X10);
          emit_int_binop_regs(cg, mod, in);
          emit_store_stack(&g, d - 2u, A64_X11);
        }
        break;
      case LIR_SUB:
      case LIR_MUL:
      case LIR_DIV:
        if (in->type == LIR_T_F64) {
          emit_load_stack(&g, d - 2u, A64_X0);
          emit_load_stack(&g, d - 1u, A64_X1);
          if (in->op == LIR_SUB) {
            e_mov_imm(cg, A64_X2, 1u);
            e_bl_symbol(cg, "__lang_rt_f64_addsub");
          } else if (in->op == LIR_MUL) {
            e_bl_symbol(cg, "__lang_rt_f64_mul");
          } else {
            e_bl_symbol(cg, "__lang_rt_f64_div");
          }
          emit_store_stack(&g, d - 2u, A64_X0);
        } else {
          emit_load_stack(&g, d - 2u, A64_X9);
          emit_load_stack(&g, d - 1u, A64_X10);
          emit_int_binop_regs(cg, mod, in);
          emit_store_stack(&g, d - 2u, A64_X11);
        }
        break;
      case LIR_MOD:
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR:
        emit_load_stack(&g, d - 2u, A64_X9);
        emit_load_stack(&g, d - 1u, A64_X10);
        emit_int_binop_regs(cg, mod, in);
        emit_store_stack(&g, d - 2u, A64_X11);
        break;
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE:
        emit_compare(&g, in, d - 2u, d - 1u, d - 2u);
        break;
      case LIR_DUP:
        emit_load_stack(&g, d - 1u, A64_X9);
        emit_store_stack(&g, d, A64_X9);
        break;
      case LIR_POP:
        break;
      case LIR_JMP:
        if (in->a >= fn->n_labels) {
          cg_fail(cg, "jump label out of range");
          break;
        }
        e_b(cg, g.ulabels[in->a]);
        break;
      case LIR_JZ:
      case LIR_JNZ:
        if (in->a >= fn->n_labels) {
          cg_fail(cg, "branch label out of range");
          break;
        }
        emit_load_stack(&g, d - 1u, A64_X9);
        e_cmp_imm(cg, A64_X9, 0u, 0u);
        e_b_cond(cg, in->op == LIR_JZ ? A64_COND_EQ : A64_COND_NE,
                 g.ulabels[in->a]);
        break;
      case LIR_CALL:
        emit_user_call(&g, in, d);
        break;
      case LIR_CALL_BUILTIN:
        emit_builtin_call(&g, in, d);
        break;
      case LIR_RET:
        if (in->type != LIR_T_VOID) {
          emit_load_stack(&g, d - 1u, A64_X0);
        }
        e_b(cg, g.epi_label);
        break;
      default:
        cg_fail(cg, "unsupported instruction in direct arm64 backend");
        break;
    }
    if (!cg->failed && a64_code_size(cg->code) > line_off) {
      cg_record_line(cg, line_off, in->line, in->col);
    }
    if (cg->failed) {
      break;
    }
  }
  if (!cg->failed) {
    if (fn->ret_type == LIR_T_VOID) {
      /* leave x0 unspecified like the direct x86-64 backend */
    } else {
      e_mov_imm(cg, A64_X0, 0u);
    }
    bind_label(cg, g.epi_label);
    emit_adjust_sp(cg, g.framesize, 0);
    TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
    e_ret(cg);
  }
  cg_end_debug_sequence(cg);
  if (!cg->failed) {
    uint64_t fsz = (uint64_t)g.framesize;
    uint32_t frame_size = fsz > UINT32_MAX ? UINT32_MAX : (uint32_t)fsz;
    cg_add_dfunc(cg, fn->name, func_start, a64_code_size(cg->code),
                 decl_line, body_off, frame_size);
  }
cleanup:
  free(g.ulabels);
  free(g.ulabel_def);
  analysis_free(&g.an);
}

/* ---------------------------------------------------------------------- */
/* Raw-syscall runtime helpers                                            */
/* ---------------------------------------------------------------------- */

static void emit_rt_init(Cg *cg, const LangIrModule *mod) {
  (void)cg_begin_code(cg, "__lang_rt_init", 0, 1);
  for (size_t i = 0; i < mod->n_strings; i++) {
    char data_name[64];
    char desc_name[64];
    (void)snprintf(data_name, sizeof(data_name), "lang_str_data_%zu", i);
    (void)snprintf(desc_name, sizeof(desc_name), "lang_str_desc_%zu", i);
    e_adrp_add_symbol(cg, A64_X9, data_name);
    e_adrp_add_symbol(cg, A64_X10, desc_name);
    TRY(cg, a64_str_imm(cg->code, A64_X9, A64_X10, 0u));
    e_mov_imm(cg, A64_X11, (uint64_t)mod->strings[i].len);
    TRY(cg, a64_str_imm(cg->code, A64_X11, A64_X10, 8u));
  }
  e_ret(cg);
}

static void emit_rt_alloc(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_alloc", 0, 1);
  /* x9 = (req + 7) & ~7 */
  e_add_imm(cg, A64_X9, A64_X0, 7u, 0u);
  e_lsr_imm(cg, A64_X9, A64_X9, 3u);
  e_lsl_imm(cg, A64_X9, A64_X9, 3u);
  e_adrp_add_symbol(cg, A64_X10, "lang_heap_cur");
  TRY(cg, a64_ldr_imm(cg->code, A64_X11, A64_X10, 0u));
  A64Label slow = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_cmp_imm(cg, A64_X11, 0u, 0u);
  e_b_cond(cg, A64_COND_EQ, slow);
  e_add_reg(cg, A64_X12, A64_X11, A64_X9);
  e_adrp_add_symbol(cg, A64_X13, "lang_heap_end");
  TRY(cg, a64_ldr_imm(cg->code, A64_X14, A64_X13, 0u));
  e_cmp_reg(cg, A64_X12, A64_X14);
  e_b_cond(cg, A64_COND_HI, slow);
  TRY(cg, a64_str_imm(cg->code, A64_X12, A64_X10, 0u));
  e_mov_reg(cg, A64_X0, A64_X11);
  e_ret(cg);
  bind_label(cg, slow);
  /* len = max(size, 1 MiB) */
  e_mov_imm(cg, A64_X14, UINT64_C(0x100000));
  e_cmp_reg(cg, A64_X9, A64_X14);
  A64Label len_done = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_b_cond(cg, A64_COND_LS, len_done);
  e_mov_reg(cg, A64_X14, A64_X9);
  bind_label(cg, len_done);
  /* Preserve size (x9) and length (x14) across mmap. */
  e_sub_imm(cg, A64_SP, A64_SP, 16u, 0u);
  TRY(cg, a64_str_imm(cg->code, A64_X9, A64_SP, 0u));
  TRY(cg, a64_str_imm(cg->code, A64_X14, A64_SP, 8u));
  e_mov_imm(cg, A64_X0, 0u);
  e_mov_reg(cg, A64_X1, A64_X14);
  e_mov_imm(cg, A64_X2, 3u);
  e_mov_imm(cg, A64_X3, UINT64_C(0x22));
  e_mov_imm(cg, A64_X4, UINT64_C(0xffffffffffffffff));
  e_mov_imm(cg, A64_X5, 0u);
  e_mov_imm(cg, A64_X8, 222u);
  e_svc(cg, 0u);
  /* Linux mmap returns -errno in x0 on failure; do not turn it into a heap
   * pointer. */
  e_lsr_imm(cg, A64_X15, A64_X0, 63u);
  e_cbnz(cg, A64_X15, cg->trap_oom);
  TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_SP, 0u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X14, A64_SP, 8u));
  e_add_imm(cg, A64_SP, A64_SP, 16u, 0u);
  /* heap_cur = base + size; heap_end = base + len. */
  e_add_reg(cg, A64_X11, A64_X0, A64_X9);
  e_adrp_add_symbol(cg, A64_X10, "lang_heap_cur");
  TRY(cg, a64_str_imm(cg->code, A64_X11, A64_X10, 0u));
  e_add_reg(cg, A64_X12, A64_X0, A64_X14);
  e_adrp_add_symbol(cg, A64_X13, "lang_heap_end");
  TRY(cg, a64_str_imm(cg->code, A64_X12, A64_X13, 0u));
  e_ret(cg);
}

/* Byte copy helper: x0=dst, x1=src, x2=count.  Clobbers x9..x17. */
static void emit_rt_memcpy(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_memcpy", 0, 1);
  e_mov_reg(cg, A64_X9, A64_X0);
  e_mov_reg(cg, A64_X10, A64_X1);
  e_mov_reg(cg, A64_X11, A64_X2);
  A64Label loop = cg_new_label(cg);
  A64Label done = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  bind_label(cg, loop);
  e_cbz(cg, A64_X11, done);
  /* load byte at x10 into x14 */
  e_and_imm(cg, A64_X13, A64_X10, UINT64_C(7));
  e_lsl_imm(cg, A64_X13, A64_X13, 3u);
  e_lsr_imm(cg, A64_X14, A64_X10, 3u);
  e_lsl_imm(cg, A64_X14, A64_X14, 3u);
  TRY(cg, a64_ldr_imm(cg->code, A64_X14, A64_X14, 0u));
  e_lsr_reg(cg, A64_X14, A64_X14, A64_X13);
  e_and_imm(cg, A64_X14, A64_X14, UINT64_C(0xff));
  /* store byte into aligned word at x9 */
  e_and_imm(cg, A64_X13, A64_X9, UINT64_C(7));
  e_lsl_imm(cg, A64_X13, A64_X13, 3u);
  e_lsr_imm(cg, A64_X15, A64_X9, 3u);
  e_lsl_imm(cg, A64_X15, A64_X15, 3u);
  TRY(cg, a64_ldr_imm(cg->code, A64_X16, A64_X15, 0u));
  e_mov_imm(cg, A64_X17, UINT64_C(0xff));
  e_lsl_reg(cg, A64_X17, A64_X17, A64_X13);
  e_not(cg, A64_X17, A64_X17);
  e_and_reg(cg, A64_X16, A64_X16, A64_X17);
  e_lsl_reg(cg, A64_X14, A64_X14, A64_X13);
  e_orr_reg(cg, A64_X16, A64_X16, A64_X14);
  TRY(cg, a64_str_imm(cg->code, A64_X16, A64_X15, 0u));
  e_add_imm(cg, A64_X10, A64_X10, 1u, 0u);
  e_add_imm(cg, A64_X9, A64_X9, 1u, 0u);
  e_sub_imm(cg, A64_X11, A64_X11, 1u, 0u);
  e_b(cg, loop);
  bind_label(cg, done);
  e_ret(cg);
}

static void emit_rt_print_u64(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_print_u64", 0, 1);
  e_sub_imm(cg, A64_SP, A64_SP, 32u, 0u);
  e_add_imm(cg, A64_X9, A64_SP, 32u, 0u); /* end pointer */
  A64Label loop = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  bind_label(cg, loop);
  e_mov_imm(cg, A64_X11, 10u);
  e_udiv(cg, A64_X12, A64_X0, A64_X11); /* quotient */
  e_mul(cg, A64_X13, A64_X12, A64_X11);
  e_sub_reg(cg, A64_X14, A64_X0, A64_X13); /* remainder */
  e_add_imm(cg, A64_X14, A64_X14, 48u, 0u);
  e_sub_imm(cg, A64_X9, A64_X9, 1u, 0u);
  /* store byte x14 at [x9] via aligned RMW */
  e_and_imm(cg, A64_X15, A64_X9, UINT64_C(7));
  e_lsl_imm(cg, A64_X15, A64_X15, 3u);
  e_lsr_imm(cg, A64_X16, A64_X9, 3u);
  e_lsl_imm(cg, A64_X16, A64_X16, 3u);
  TRY(cg, a64_ldr_imm(cg->code, A64_X17, A64_X16, 0u));
  e_mov_imm(cg, A64_X13, UINT64_C(0xff));
  e_lsl_reg(cg, A64_X13, A64_X13, A64_X15);
  e_not(cg, A64_X13, A64_X13);
  e_and_reg(cg, A64_X17, A64_X17, A64_X13);
  e_lsl_reg(cg, A64_X14, A64_X14, A64_X15);
  e_orr_reg(cg, A64_X17, A64_X17, A64_X14);
  TRY(cg, a64_str_imm(cg->code, A64_X17, A64_X16, 0u));
  e_mov_reg(cg, A64_X0, A64_X12);
  e_cmp_imm(cg, A64_X0, 0u, 0u);
  e_b_cond(cg, A64_COND_NE, loop);
  /* write(1, x9, (sp+32)-x9) */
  e_add_imm(cg, A64_X2, A64_SP, 32u, 0u);
  e_sub_reg(cg, A64_X2, A64_X2, A64_X9);
  e_mov_reg(cg, A64_X1, A64_X9);
  e_mov_imm(cg, A64_X0, 1u);
  e_mov_imm(cg, A64_X8, 64u);
  e_svc(cg, 0u);
  e_add_imm(cg, A64_SP, A64_SP, 32u, 0u);
  e_ret(cg);
}

static void emit_rt_print_i64(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_print_i64", 0, 1);
  A64Label pos = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_cmp_imm(cg, A64_X0, 0u, 0u);
  e_b_cond(cg, A64_COND_GE, pos);
  e_sub_imm(cg, A64_SP, A64_SP, 16u, 0u);
  TRY(cg, a64_str_imm(cg->code, A64_X0, A64_SP, 0u));
  emit_write_literal(cg, "lang_lit_minus", 1u, 1u);
  TRY(cg, a64_ldr_imm(cg->code, A64_X0, A64_SP, 0u));
  e_add_imm(cg, A64_SP, A64_SP, 16u, 0u);
  e_neg(cg, A64_X0, A64_X0);
  bind_label(cg, pos);
  e_b_symbol(cg, "__lang_rt_print_u64");
}

static void emit_rt_print_u32(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_print_u32", 0, 1);
  emit_zext32(cg, A64_X0, A64_X0);
  e_b_symbol(cg, "__lang_rt_print_u64");
}

static void emit_rt_print_i32(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_print_i32", 0, 1);
  emit_sext32(cg, A64_X0, A64_X0);
  e_b_symbol(cg, "__lang_rt_print_i64");
}

static void emit_rt_print_bool(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_print_bool", 0, 1);
  A64Label is_false = cg_new_label(cg);
  A64Label do_write = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_cmp_imm(cg, A64_X0, 0u, 0u);
  e_b_cond(cg, A64_COND_EQ, is_false);
  e_adrp_add_symbol(cg, A64_X1, "lang_lit_true");
  e_mov_imm(cg, A64_X2, 4u);
  e_b(cg, do_write);
  bind_label(cg, is_false);
  e_adrp_add_symbol(cg, A64_X1, "lang_lit_false");
  e_mov_imm(cg, A64_X2, 5u);
  bind_label(cg, do_write);
  e_mov_imm(cg, A64_X0, 1u);
  e_mov_imm(cg, A64_X8, 64u);
  e_svc(cg, 0u);
  e_ret(cg);
}

static void emit_rt_str_eq(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_str_eq", 0, 1);
  A64Label ret0 = cg_new_label(cg);
  A64Label ret1 = cg_new_label(cg);
  A64Label loop = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X0, 0u)); /* data a */
  TRY(cg, a64_ldr_imm(cg->code, A64_X10, A64_X0, 8u)); /* len a */
  TRY(cg, a64_ldr_imm(cg->code, A64_X11, A64_X1, 0u)); /* data b */
  TRY(cg, a64_ldr_imm(cg->code, A64_X12, A64_X1, 8u)); /* len b */
  e_cmp_reg(cg, A64_X10, A64_X12);
  e_b_cond(cg, A64_COND_NE, ret0);
  e_cbz(cg, A64_X10, ret1);
  bind_label(cg, loop);
  e_and_imm(cg, A64_X14, A64_X9, UINT64_C(7));
  e_lsl_imm(cg, A64_X14, A64_X14, 3u);
  e_lsr_imm(cg, A64_X15, A64_X9, 3u);
  e_lsl_imm(cg, A64_X15, A64_X15, 3u);
  TRY(cg, a64_ldr_imm(cg->code, A64_X15, A64_X15, 0u));
  e_lsr_reg(cg, A64_X15, A64_X15, A64_X14);
  e_and_imm(cg, A64_X15, A64_X15, UINT64_C(0xff));
  e_and_imm(cg, A64_X14, A64_X11, UINT64_C(7));
  e_lsl_imm(cg, A64_X14, A64_X14, 3u);
  e_lsr_imm(cg, A64_X16, A64_X11, 3u);
  e_lsl_imm(cg, A64_X16, A64_X16, 3u);
  TRY(cg, a64_ldr_imm(cg->code, A64_X16, A64_X16, 0u));
  e_lsr_reg(cg, A64_X16, A64_X16, A64_X14);
  e_and_imm(cg, A64_X16, A64_X16, UINT64_C(0xff));
  e_cmp_reg(cg, A64_X15, A64_X16);
  e_b_cond(cg, A64_COND_NE, ret0);
  e_add_imm(cg, A64_X9, A64_X9, 1u, 0u);
  e_add_imm(cg, A64_X11, A64_X11, 1u, 0u);
  e_sub_imm(cg, A64_X10, A64_X10, 1u, 0u);
  e_cbnz(cg, A64_X10, loop);
  bind_label(cg, ret1);
  e_mov_imm(cg, A64_X0, 1u);
  e_ret(cg);
  bind_label(cg, ret0);
  e_mov_imm(cg, A64_X0, 0u);
  e_ret(cg);
}

static void emit_rt_str_cmp(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_str_cmp", 0, 1);
  A64Label loop = cg_new_label(cg);
  A64Label tail = cg_new_label(cg);
  A64Label less = cg_new_label(cg);
  A64Label greater = cg_new_label(cg);
  A64Label min_ok = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X0, 0u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X11, A64_X0, 8u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X10, A64_X1, 0u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X12, A64_X1, 8u));
  e_mov_reg(cg, A64_X13, A64_X11);
  e_cmp_reg(cg, A64_X11, A64_X12);
  e_b_cond(cg, A64_COND_LS, min_ok);
  e_mov_reg(cg, A64_X13, A64_X12);
  bind_label(cg, min_ok);
  bind_label(cg, loop);
  e_cbz(cg, A64_X13, tail);
  e_and_imm(cg, A64_X14, A64_X9, UINT64_C(7));
  e_lsl_imm(cg, A64_X14, A64_X14, 3u);
  e_lsr_imm(cg, A64_X15, A64_X9, 3u);
  e_lsl_imm(cg, A64_X15, A64_X15, 3u);
  TRY(cg, a64_ldr_imm(cg->code, A64_X15, A64_X15, 0u));
  e_lsr_reg(cg, A64_X15, A64_X15, A64_X14);
  e_and_imm(cg, A64_X15, A64_X15, UINT64_C(0xff));
  e_and_imm(cg, A64_X14, A64_X10, UINT64_C(7));
  e_lsl_imm(cg, A64_X14, A64_X14, 3u);
  e_lsr_imm(cg, A64_X16, A64_X10, 3u);
  e_lsl_imm(cg, A64_X16, A64_X16, 3u);
  TRY(cg, a64_ldr_imm(cg->code, A64_X16, A64_X16, 0u));
  e_lsr_reg(cg, A64_X16, A64_X16, A64_X14);
  e_and_imm(cg, A64_X16, A64_X16, UINT64_C(0xff));
  e_cmp_reg(cg, A64_X15, A64_X16);
  e_b_cond(cg, A64_COND_CC, less);
  e_b_cond(cg, A64_COND_HI, greater);
  e_add_imm(cg, A64_X9, A64_X9, 1u, 0u);
  e_add_imm(cg, A64_X10, A64_X10, 1u, 0u);
  e_sub_imm(cg, A64_X13, A64_X13, 1u, 0u);
  e_b(cg, loop);
  bind_label(cg, tail);
  e_cmp_reg(cg, A64_X11, A64_X12);
  e_b_cond(cg, A64_COND_CC, less);
  e_b_cond(cg, A64_COND_HI, greater);
  e_mov_imm(cg, A64_X0, 0u);
  e_ret(cg);
  bind_label(cg, less);
  e_mov_imm(cg, A64_X0, UINT64_C(0xffffffffffffffff));
  e_ret(cg);
  bind_label(cg, greater);
  e_mov_imm(cg, A64_X0, 1u);
  e_ret(cg);
}

static void emit_rt_str_concat(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_str_concat", 0, 1);
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  e_sub_imm(cg, A64_SP, A64_SP, 80u, 0u);
  /* 0: descA, 8: descB, 16: lenA, 24: lenB, 32: total,
   * 40: base, 48: dataA, 56: dataB */
  TRY(cg, a64_str_imm(cg->code, A64_X0, A64_SP, 0u));
  TRY(cg, a64_str_imm(cg->code, A64_X1, A64_SP, 8u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X0, 0u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X10, A64_X0, 8u));
  TRY(cg, a64_str_imm(cg->code, A64_X9, A64_SP, 48u));
  TRY(cg, a64_str_imm(cg->code, A64_X10, A64_SP, 16u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X11, A64_X1, 0u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X12, A64_X1, 8u));
  TRY(cg, a64_str_imm(cg->code, A64_X11, A64_SP, 56u));
  TRY(cg, a64_str_imm(cg->code, A64_X12, A64_SP, 24u));
  e_add_reg(cg, A64_X13, A64_X10, A64_X12);
  TRY(cg, a64_str_imm(cg->code, A64_X13, A64_SP, 32u));
  /* allocsize = align8(total) + 16 */
  e_add_imm(cg, A64_X0, A64_X13, 7u, 0u);
  e_lsr_imm(cg, A64_X0, A64_X0, 3u);
  e_lsl_imm(cg, A64_X0, A64_X0, 3u);
  e_add_imm(cg, A64_X0, A64_X0, 16u, 0u);
  e_bl_symbol(cg, "__lang_rt_alloc");
  TRY(cg, a64_str_imm(cg->code, A64_X0, A64_SP, 40u));
  /* descriptor: {base+16, total} */
  e_add_imm(cg, A64_X9, A64_X0, 16u, 0u);
  TRY(cg, a64_str_imm(cg->code, A64_X9, A64_X0, 0u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X10, A64_SP, 32u));
  TRY(cg, a64_str_imm(cg->code, A64_X10, A64_X0, 8u));
  /* copy A */
  TRY(cg, a64_ldr_imm(cg->code, A64_X0, A64_SP, 40u));
  e_add_imm(cg, A64_X0, A64_X0, 16u, 0u);
  TRY(cg, a64_ldr_imm(cg->code, A64_X1, A64_SP, 48u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X2, A64_SP, 16u));
  e_bl_symbol(cg, "__lang_rt_memcpy");
  /* copy B */
  TRY(cg, a64_ldr_imm(cg->code, A64_X0, A64_SP, 40u));
  e_add_imm(cg, A64_X0, A64_X0, 16u, 0u);
  TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_SP, 16u));
  e_add_reg(cg, A64_X0, A64_X0, A64_X9);
  TRY(cg, a64_ldr_imm(cg->code, A64_X1, A64_SP, 56u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X2, A64_SP, 24u));
  e_bl_symbol(cg, "__lang_rt_memcpy");
  TRY(cg, a64_ldr_imm(cg->code, A64_X0, A64_SP, 40u));
  e_add_imm(cg, A64_SP, A64_SP, 80u, 0u);
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
}

/* ---------------------------------------------------------------------- */
/* Software floating-point helpers (integer-only A64 operations)          */
/* ---------------------------------------------------------------------- */

/* unpack(bits in x0) -> x0=M(normalised, bit52 set or 0), x1=e,
 * x2=sign, x3=class (0 finite nonzero, 1 zero, 2 inf, 3 nan). */
static void emit_rt_f64_unpack(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_f64_unpack", 0, 1);
  A64Label l_not_special = cg_new_label(cg);
  A64Label l_nan = cg_new_label(cg);
  A64Label l_sub = cg_new_label(cg);
  A64Label l_normal = cg_new_label(cg);
  A64Label l_sub_loop = cg_new_label(cg);
  A64Label l_sub_done = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_lsr_imm(cg, A64_X2, A64_X0, 63u); /* sign */
  e_lsr_imm(cg, A64_X4, A64_X0, 52u);
  e_and_imm(cg, A64_X4, A64_X4, UINT64_C(0x7ff)); /* expfield */
  e_mov_imm(cg, A64_X6, F64_FRAC_MASK);
  e_and_reg(cg, A64_X5, A64_X0, A64_X6); /* frac */
  e_mov_imm(cg, A64_X6, UINT64_C(0x7ff));
  e_cmp_reg(cg, A64_X4, A64_X6);
  e_b_cond(cg, A64_COND_NE, l_not_special);
  e_cmp_imm(cg, A64_X5, 0u, 0u);
  e_b_cond(cg, A64_COND_NE, l_nan);
  /* infinity */
  e_mov_imm(cg, A64_X0, 0u);
  e_mov_imm(cg, A64_X1, 0u);
  e_mov_imm(cg, A64_X3, 2u);
  e_ret(cg);
  bind_label(cg, l_nan);
  e_mov_imm(cg, A64_X0, 0u);
  e_mov_imm(cg, A64_X1, 0u);
  e_mov_imm(cg, A64_X3, 3u);
  e_ret(cg);
  bind_label(cg, l_not_special);
  e_cmp_imm(cg, A64_X4, 0u, 0u);
  e_b_cond(cg, A64_COND_NE, l_normal);
  e_cmp_imm(cg, A64_X5, 0u, 0u);
  e_b_cond(cg, A64_COND_NE, l_sub);
  /* zero */
  e_mov_imm(cg, A64_X0, 0u);
  e_mov_imm(cg, A64_X1, 0u);
  e_mov_imm(cg, A64_X3, 1u);
  e_ret(cg);
  bind_label(cg, l_sub);
  e_mov_reg(cg, A64_X0, A64_X5);
  e_mov_imm(cg, A64_X1, (uint64_t)(int64_t)-1022);
  e_mov_imm(cg, A64_X3, 0u);
  bind_label(cg, l_sub_loop);
  e_lsr_imm(cg, A64_X6, A64_X0, 52u);
  e_and_imm(cg, A64_X6, A64_X6, UINT64_C(1));
  e_cbnz(cg, A64_X6, l_sub_done);
  e_lsl_imm(cg, A64_X0, A64_X0, 1u);
  e_sub_imm(cg, A64_X1, A64_X1, 1u, 0u);
  e_b(cg, l_sub_loop);
  bind_label(cg, l_sub_done);
  e_ret(cg);
  bind_label(cg, l_normal);
  e_mov_imm(cg, A64_X6, F64_IMPLICIT);
  e_orr_reg(cg, A64_X0, A64_X5, A64_X6);
  e_sub_imm(cg, A64_X1, A64_X4, 1023u, 0u);
  e_mov_imm(cg, A64_X3, 0u);
  e_ret(cg);
}

/* pack(x0=R scaled with top bit62, x1=unbiased exponent, x2=sign) -> bits. */
static void emit_rt_f64_pack(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_f64_pack", 0, 1);
  A64Label l_no_round = cg_new_label(cg);
  A64Label l_do_round = cg_new_label(cg);
  A64Label l_no_ovf = cg_new_label(cg);
  A64Label l_inf = cg_new_label(cg);
  A64Label l_sub = cg_new_label(cg);
  A64Label l_normal = cg_new_label(cg);
  A64Label l_sub_noround = cg_new_label(cg);
  A64Label l_sub_sign = cg_new_label(cg);
  A64Label l_frac_zero = cg_new_label(cg);
  A64Label l_add_sign = cg_new_label(cg);
  A64Label l_done = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_sub_imm(cg, A64_SP, A64_SP, 32u, 0u);
  e_str_sp(cg, A64_X2, 0u);  /* sign */
  e_str_sp(cg, A64_X1, 8u);  /* exponent */
  e_str_sp(cg, A64_X0, 16u); /* R */
  /* Round-to-nearest-even at bit 10 (10 extra bits kept). */
  e_lsr_imm(cg, A64_X3, A64_X0, 9u);
  e_and_imm(cg, A64_X3, A64_X3, UINT64_C(1)); /* guard */
  e_cbz(cg, A64_X3, l_no_round);
  e_and_imm(cg, A64_X4, A64_X0, UINT64_C(0x1ff));
  e_cbnz(cg, A64_X4, l_do_round);
  e_lsr_imm(cg, A64_X5, A64_X0, 10u);
  e_and_imm(cg, A64_X5, A64_X5, UINT64_C(1)); /* lsb */
  e_cbz(cg, A64_X5, l_no_round);
  bind_label(cg, l_do_round);
  e_add_imm(cg, A64_X0, A64_X0, 0x400u, 0u);
  bind_label(cg, l_no_round);
  e_lsr_imm(cg, A64_X0, A64_X0, 10u);
  e_lsl_imm(cg, A64_X0, A64_X0, 10u);
  /* Rounding carry can set bit 63: renormalise once. */
  e_lsr_imm(cg, A64_X3, A64_X0, 63u);
  e_cbz(cg, A64_X3, l_no_ovf);
  e_lsr_imm(cg, A64_X0, A64_X0, 1u);
  e_ldr_sp(cg, A64_X1, 8u);
  e_add_imm(cg, A64_X1, A64_X1, 1u, 0u);
  e_str_sp(cg, A64_X1, 8u);
  bind_label(cg, l_no_ovf);
  e_str_sp(cg, A64_X0, 16u);
  e_ldr_sp(cg, A64_X1, 8u);
  e_mov_imm(cg, A64_X2, 1023u);
  e_cmp_reg(cg, A64_X1, A64_X2);
  e_b_cond(cg, A64_COND_GT, l_inf);
  e_mov_imm(cg, A64_X2, (uint64_t)(int64_t)-1022);
  e_cmp_reg(cg, A64_X1, A64_X2);
  e_b_cond(cg, A64_COND_LT, l_sub);
  /* Normal result. */
  bind_label(cg, l_normal);
  e_ldr_sp(cg, A64_X0, 16u);
  e_lsr_imm(cg, A64_X0, A64_X0, 10u);
  e_mov_imm(cg, A64_X2, F64_FRAC_MASK);
  e_and_reg(cg, A64_X0, A64_X0, A64_X2);
  e_ldr_sp(cg, A64_X1, 8u);
  e_add_imm(cg, A64_X1, A64_X1, 1023u, 0u);
  e_lsl_imm(cg, A64_X1, A64_X1, 52u);
  e_orr_reg(cg, A64_X0, A64_X0, A64_X1);
  e_b(cg, l_add_sign);
  /* Subnormal/underflow: shift R right by S = -1012 - e with RNE. */
  bind_label(cg, l_sub);
  e_ldr_sp(cg, A64_X0, 16u);
  e_ldr_sp(cg, A64_X1, 8u);
  e_mov_imm(cg, A64_X2, (uint64_t)(int64_t)-1012);
  e_sub_reg(cg, A64_X2, A64_X2, A64_X1); /* S */
  e_mov_imm(cg, A64_X3, 64u);
  e_cmp_reg(cg, A64_X2, A64_X3);
  e_b_cond(cg, A64_COND_CS, l_frac_zero);
  e_sub_imm(cg, A64_X3, A64_X2, 1u, 0u); /* S-1 */
  e_lsr_reg(cg, A64_X4, A64_X0, A64_X3);
  e_and_imm(cg, A64_X4, A64_X4, UINT64_C(1)); /* guard */
  e_lsr_reg(cg, A64_X5, A64_X0, A64_X2);      /* truncated result */
  e_mov_imm(cg, A64_X6, 1u);
  e_lsl_reg(cg, A64_X6, A64_X6, A64_X3);
  e_sub_imm(cg, A64_X6, A64_X6, 1u, 0u);
  e_and_reg(cg, A64_X6, A64_X0, A64_X6);
  e_cmp_imm(cg, A64_X6, 0u, 0u);
  e_cset(cg, A64_X6, A64_COND_NE); /* stale bits nonzero */
  e_and_imm(cg, A64_X8, A64_X5, UINT64_C(1)); /* lsb */
  e_orr_reg(cg, A64_X6, A64_X6, A64_X8);
  e_and_reg(cg, A64_X6, A64_X6, A64_X4);
  e_cbz(cg, A64_X6, l_sub_noround);
  e_add_imm(cg, A64_X5, A64_X5, 1u, 0u);
  bind_label(cg, l_sub_noround);
  e_mov_reg(cg, A64_X0, A64_X5);
  e_mov_imm(cg, A64_X2, F64_IMPLICIT);
  e_cmp_reg(cg, A64_X0, A64_X2);
  e_b_cond(cg, A64_COND_CC, l_sub_sign);
  e_mov_reg(cg, A64_X0, A64_X2); /* rounded up to smallest normal */
  e_b(cg, l_add_sign);
  bind_label(cg, l_sub_sign);
  e_b(cg, l_add_sign);
  bind_label(cg, l_frac_zero);
  e_mov_imm(cg, A64_X0, 0u);
  bind_label(cg, l_add_sign);
  e_ldr_sp(cg, A64_X2, 0u);
  e_cbz(cg, A64_X2, l_done);
  e_mov_imm(cg, A64_X3, F64_SIGN);
  e_orr_reg(cg, A64_X0, A64_X0, A64_X3);
  e_b(cg, l_done);
  bind_label(cg, l_inf);
  e_mov_imm(cg, A64_X0, F64_INF);
  e_ldr_sp(cg, A64_X2, 0u);
  e_cbz(cg, A64_X2, l_done);
  e_mov_imm(cg, A64_X3, F64_SIGN);
  e_orr_reg(cg, A64_X0, A64_X0, A64_X3);
  bind_label(cg, l_done);
  e_add_imm(cg, A64_SP, A64_SP, 32u, 0u);
  e_ret(cg);
}

/* f64 comparison: x0=a, x1=b -> x0 in {-1 less, 0 equal, 1 greater,
 * 3 unordered}. */
static void emit_rt_f64_cmp(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_f64_cmp", 0, 1);
  A64Label l_nan = cg_new_label(cg);
  A64Label l_not_both_zero = cg_new_label(cg);
  A64Label l_same_sign = cg_new_label(cg);
  A64Label l_abs_less = cg_new_label(cg);
  A64Label l_abs_greater = cg_new_label(cg);
  A64Label l_ret_less = cg_new_label(cg);
  A64Label l_ret_greater = cg_new_label(cg);
  A64Label l_ret_zero = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_mov_imm(cg, A64_X2, UINT64_C(0x7fffffffffffffff));
  e_and_reg(cg, A64_X3, A64_X0, A64_X2); /* absA */
  e_and_reg(cg, A64_X4, A64_X1, A64_X2); /* absB */
  e_mov_imm(cg, A64_X5, F64_INF);
  e_cmp_reg(cg, A64_X3, A64_X5);
  e_b_cond(cg, A64_COND_HI, l_nan);
  e_cmp_reg(cg, A64_X4, A64_X5);
  e_b_cond(cg, A64_COND_HI, l_nan);
  e_cmp_imm(cg, A64_X3, 0u, 0u);
  e_b_cond(cg, A64_COND_NE, l_not_both_zero);
  e_cmp_imm(cg, A64_X4, 0u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_ret_zero);
  bind_label(cg, l_not_both_zero);
  e_lsr_imm(cg, A64_X6, A64_X0, 63u); /* signA */
  e_lsr_imm(cg, A64_X7, A64_X1, 63u); /* signB */
  e_cmp_reg(cg, A64_X6, A64_X7);
  e_b_cond(cg, A64_COND_EQ, l_same_sign);
  e_cbz(cg, A64_X6, l_ret_greater);
  e_b(cg, l_ret_less);
  bind_label(cg, l_same_sign);
  e_cmp_reg(cg, A64_X3, A64_X4);
  e_b_cond(cg, A64_COND_EQ, l_ret_zero);
  e_b_cond(cg, A64_COND_HI, l_abs_greater);
  bind_label(cg, l_abs_less);
  e_cbz(cg, A64_X6, l_ret_less);
  e_b(cg, l_ret_greater);
  bind_label(cg, l_abs_greater);
  e_cbz(cg, A64_X6, l_ret_greater);
  e_b(cg, l_ret_less);
  bind_label(cg, l_nan);
  e_mov_imm(cg, A64_X0, 3u);
  e_ret(cg);
  bind_label(cg, l_ret_less);
  e_mov_imm(cg, A64_X0, UINT64_C(0xffffffffffffffff));
  e_ret(cg);
  bind_label(cg, l_ret_greater);
  e_mov_imm(cg, A64_X0, 1u);
  e_ret(cg);
  bind_label(cg, l_ret_zero);
  e_mov_imm(cg, A64_X0, 0u);
  e_ret(cg);
}

/* unsigned 64x64 -> 128 multiply: x0=a, x1=b -> x0=low, x1=high. */
static void emit_rt_mul_wide(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_mul_wide", 0, 1);
  e_mov_imm(cg, A64_X2, UINT64_C(0xffffffff));
  e_and_reg(cg, A64_X3, A64_X0, A64_X2); /* al */
  e_lsr_imm(cg, A64_X4, A64_X0, 32u);     /* ah */
  e_and_reg(cg, A64_X5, A64_X1, A64_X2); /* bl */
  e_lsr_imm(cg, A64_X6, A64_X1, 32u);     /* bh */
  e_mul(cg, A64_X7, A64_X3, A64_X5);      /* p0 */
  e_mul(cg, A64_X8, A64_X3, A64_X6);      /* p1 */
  e_mul(cg, A64_X9, A64_X4, A64_X5);      /* p2 */
  e_mul(cg, A64_X10, A64_X4, A64_X6);     /* p3 */
  e_lsl_imm(cg, A64_X11, A64_X8, 32u);
  e_add_reg(cg, A64_X12, A64_X7, A64_X11);
  e_cmp_reg(cg, A64_X12, A64_X7);
  e_cset(cg, A64_X13, A64_COND_CC); /* carry1 */
  e_lsl_imm(cg, A64_X14, A64_X9, 32u);
  e_add_reg(cg, A64_X15, A64_X12, A64_X14);
  e_cmp_reg(cg, A64_X15, A64_X12);
  e_cset(cg, A64_X16, A64_COND_CC); /* carry2 */
  e_lsr_imm(cg, A64_X8, A64_X8, 32u);
  e_lsr_imm(cg, A64_X9, A64_X9, 32u);
  e_add_reg(cg, A64_X10, A64_X10, A64_X8);
  e_add_reg(cg, A64_X10, A64_X10, A64_X9);
  e_add_reg(cg, A64_X10, A64_X10, A64_X13);
  e_add_reg(cg, A64_X10, A64_X10, A64_X16);
  e_mov_reg(cg, A64_X0, A64_X15);
  e_mov_reg(cg, A64_X1, A64_X10);
  e_ret(cg);
}

/* f64 -> integer conversion with Lang VM cast semantics:
 * x0 = f64 bits, x1 = 0 (signed target) or 1 (unsigned target).
 * Returns the VM cast integer value (pre-narrowing) in x0.
 * NaN/infinity and values outside [-2^63, 2^64) trap R0002; signed
 * out-of-signed-range [2^63,2^64) yields INT64_MIN like x86 cvttsd2si;
 * unsigned targets map negative finite values to 0 and support [0,2^64). */
static void emit_rt_f64_to_int(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_f64_to_int", 0, 1);
  A64Label l_check_e = cg_new_label(cg);
  A64Label l_lt52 = cg_new_label(cg);
  A64Label l_mag_done = cg_new_label(cg);
  A64Label l_negative = cg_new_label(cg);
  A64Label l_neg_ok = cg_new_label(cg);
  A64Label l_positive = cg_new_label(cg);
  A64Label l_return_x9 = cg_new_label(cg);
  A64Label l_zero = cg_new_label(cg);
  A64Label l_cleanup = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  e_mov_reg(cg, A64_X17, A64_X1); /* save signed/unsigned flag */
  e_bl_symbol(cg, "__lang_rt_f64_unpack");
  /* x0=M (top bit at bit 52), x1=unbiased exponent, x2=sign, x3=class
   * (0 finite normal/subnormal, 1 zero, 2 inf, 3 nan). */
  e_cmp_imm(cg, A64_X3, 2u, 0u);
  emit_trap_if(cg, A64_COND_CS, cg->trap_cast);
  e_cbz(cg, A64_X3, l_check_e);
  e_b(cg, l_zero); /* class 1: +/-0.0 */
  bind_label(cg, l_check_e);
  e_cmp_imm(cg, A64_X1, 0u, 0u);
  e_b_cond(cg, A64_COND_LT, l_zero); /* |d| < 1 truncates to 0 */
  e_cmp_imm(cg, A64_X1, 64u, 0u);
  emit_trap_if(cg, A64_COND_GE, cg->trap_cast); /* |d| >= 2^64 */
  /* Compute magnitude = floor(M * 2^(e-52)) into x9 (e in [0,63]). */
  e_cmp_imm(cg, A64_X1, 52u, 0u);
  e_b_cond(cg, A64_COND_LT, l_lt52);
  e_sub_imm(cg, A64_X11, A64_X1, 52u, 0u);
  e_lsl_reg(cg, A64_X9, A64_X0, A64_X11);
  e_b(cg, l_mag_done);
  bind_label(cg, l_lt52);
  e_mov_imm(cg, A64_X11, 52u);
  e_sub_reg(cg, A64_X11, A64_X11, A64_X1);
  e_lsr_reg(cg, A64_X9, A64_X0, A64_X11);
  bind_label(cg, l_mag_done);
  e_cbz(cg, A64_X2, l_positive);
  bind_label(cg, l_negative);
  /* Negative: e == 63 only valid for exactly -2^63 (M == 1<<52). */
  e_cmp_imm(cg, A64_X1, 63u, 0u);
  e_b_cond(cg, A64_COND_NE, l_neg_ok);
  e_mov_imm(cg, A64_X12, UINT64_C(0x0010000000000000));
  e_cmp_reg(cg, A64_X0, A64_X12);
  emit_trap_if(cg, A64_COND_NE, cg->trap_cast);
  bind_label(cg, l_neg_ok);
  e_cbnz(cg, A64_X17, l_zero); /* unsigned target: negative -> 0 */
  e_neg(cg, A64_X9, A64_X9);
  e_b(cg, l_return_x9);
  bind_label(cg, l_positive);
  e_cbnz(cg, A64_X17, l_return_x9); /* unsigned: raw magnitude */
  e_cmp_imm(cg, A64_X1, 63u, 0u);
  e_b_cond(cg, A64_COND_NE, l_return_x9);
  /* Signed positive value in [2^63,2^64): cvttsd2si-like INT64_MIN. */
  e_mov_imm(cg, A64_X9, UINT64_C(0x8000000000000000));
  bind_label(cg, l_return_x9);
  e_mov_reg(cg, A64_X0, A64_X9);
  e_b(cg, l_cleanup);
  bind_label(cg, l_zero);
  e_mov_imm(cg, A64_X0, 0u);
  bind_label(cg, l_cleanup);
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
}

/* Round an f64 bit pattern to IEEE binary32 precision, returning the
 * widened f64 bit pattern (matches (double)(float)d in the VM).  Special
 * values keep their original bits; finite values round-to-nearest-even,
 * overflow to infinity, and underflow to binary32 subnormals/zero. */
static void emit_rt_f64_round_f32(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_f64_round_f32", 0, 1);
  A64Label l_special = cg_new_label(cg);
  A64Label l_normal = cg_new_label(cg);
  A64Label l_norm_no_round = cg_new_label(cg);
  A64Label l_norm_no_carry = cg_new_label(cg);
  A64Label l_sub_rounded = cg_new_label(cg);
  A64Label l_zero_signed = cg_new_label(cg);
  A64Label l_inf = cg_new_label(cg);
  A64Label l_bitlen = cg_new_label(cg);
  A64Label l_h_done = cg_new_label(cg);
  A64Label l_done = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  e_mov_reg(cg, A64_X16, A64_X0); /* original bits */
  e_bl_symbol(cg, "__lang_rt_f64_unpack");
  /* x0=M, x1=e, x2=sign, x3=class (0 finite, 1 zero, 2 inf, 3 nan). */
  e_cmp_imm(cg, A64_X3, 2u, 0u);
  e_b_cond(cg, A64_COND_CS, l_special);
  e_cbnz(cg, A64_X3, l_special); /* zero keeps sign/payload */
  e_mov_imm(cg, A64_X4, (uint64_t)(int64_t)-126);
  e_cmp_reg(cg, A64_X1, A64_X4);
  e_b_cond(cg, A64_COND_GE, l_normal);
  /* Binary32 subnormal range: result integer = round(M * 2^(e+97)). */
  e_mov_imm(cg, A64_X5, (uint64_t)(int64_t)-97);
  e_sub_reg(cg, A64_X5, A64_X5, A64_X1); /* s = -97 - e */
  e_mov_imm(cg, A64_X6, 53u);
  e_cmp_reg(cg, A64_X5, A64_X6);
  e_b_cond(cg, A64_COND_HI, l_zero_signed); /* shift > 53 -> 0 */
  e_lsr_reg(cg, A64_X6, A64_X0, A64_X5);    /* trunc = M >> s */
  e_sub_imm(cg, A64_X7, A64_X5, 1u, 0u);    /* s-1 */
  e_lsr_reg(cg, A64_X8, A64_X0, A64_X7);
  e_and_imm(cg, A64_X8, A64_X8, 1u); /* guard */
  e_mov_imm(cg, A64_X9, 1u);
  e_lsl_reg(cg, A64_X9, A64_X9, A64_X7);
  e_sub_imm(cg, A64_X9, A64_X9, 1u, 0u);
  e_and_reg(cg, A64_X9, A64_X0, A64_X9);
  e_cmp_imm(cg, A64_X9, 0u, 0u);
  e_cset(cg, A64_X9, A64_COND_NE); /* sticky */
  e_and_imm(cg, A64_X10, A64_X6, 1u); /* lsb */
  e_orr_reg(cg, A64_X9, A64_X9, A64_X10);
  e_and_reg(cg, A64_X9, A64_X9, A64_X8);
  e_cbz(cg, A64_X9, l_sub_rounded);
  e_add_imm(cg, A64_X6, A64_X6, 1u, 0u);
  e_b(cg, l_sub_rounded);
  /* Normal binary32 range: round M to 24 significant bits. */
  bind_label(cg, l_normal);
  e_lsr_imm(cg, A64_X6, A64_X0, 29u); /* kept 24 bits */
  e_lsr_imm(cg, A64_X8, A64_X0, 28u);
  e_and_imm(cg, A64_X8, A64_X8, 1u); /* guard */
  e_mov_imm(cg, A64_X10, UINT64_C(0x0fffffff));
  e_and_reg(cg, A64_X10, A64_X0, A64_X10);
  e_cmp_imm(cg, A64_X10, 0u, 0u);
  e_cset(cg, A64_X10, A64_COND_NE); /* sticky */
  e_and_imm(cg, A64_X11, A64_X6, 1u);
  e_orr_reg(cg, A64_X11, A64_X11, A64_X10);
  e_and_reg(cg, A64_X11, A64_X11, A64_X8);
  e_cbz(cg, A64_X11, l_norm_no_round);
  e_add_imm(cg, A64_X6, A64_X6, 1u, 0u);
  bind_label(cg, l_norm_no_round);
  e_lsr_imm(cg, A64_X10, A64_X6, 24u);
  e_cbz(cg, A64_X10, l_norm_no_carry);
  e_lsr_imm(cg, A64_X6, A64_X6, 1u);
  e_add_imm(cg, A64_X1, A64_X1, 1u, 0u);
  bind_label(cg, l_norm_no_carry);
  e_mov_imm(cg, A64_X10, 127u);
  e_cmp_reg(cg, A64_X1, A64_X10);
  e_b_cond(cg, A64_COND_GT, l_inf);
  e_lsl_imm(cg, A64_X0, A64_X6, 39u); /* sig top bit -> bit 62 */
  e_bl_symbol(cg, "__lang_rt_f64_pack");
  e_b(cg, l_done);
  bind_label(cg, l_sub_rounded);
  e_cbz(cg, A64_X6, l_zero_signed);
  /* Normalize subnormal integer sig: find h = floor(log2(sig)). */
  e_mov_imm(cg, A64_X7, 0u);
  e_mov_reg(cg, A64_X8, A64_X6);
  bind_label(cg, l_bitlen);
  e_lsr_imm(cg, A64_X8, A64_X8, 1u);
  e_cbz(cg, A64_X8, l_h_done);
  e_add_imm(cg, A64_X7, A64_X7, 1u, 0u);
  e_b(cg, l_bitlen);
  bind_label(cg, l_h_done);
  e_mov_imm(cg, A64_X8, 62u);
  e_sub_reg(cg, A64_X8, A64_X8, A64_X7);
  e_lsl_reg(cg, A64_X0, A64_X6, A64_X8);
  e_sub_imm(cg, A64_X1, A64_X7, 149u, 0u);
  e_bl_symbol(cg, "__lang_rt_f64_pack");
  e_b(cg, l_done);
  bind_label(cg, l_zero_signed);
  e_mov_imm(cg, A64_X0, 0u);
  e_cbz(cg, A64_X2, l_done);
  e_mov_imm(cg, A64_X7, F64_SIGN);
  e_orr_reg(cg, A64_X0, A64_X0, A64_X7);
  e_b(cg, l_done);
  bind_label(cg, l_inf);
  e_mov_imm(cg, A64_X0, F64_INF);
  e_cbz(cg, A64_X2, l_done);
  e_mov_imm(cg, A64_X7, F64_SIGN);
  e_orr_reg(cg, A64_X0, A64_X0, A64_X7);
  e_b(cg, l_done);
  bind_label(cg, l_special);
  e_mov_reg(cg, A64_X0, A64_X16);
  bind_label(cg, l_done);
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
}

/* unsigned i64 -> f64. */
static void emit_rt_f64_from_u64(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_f64_from_u64", 0, 1);
  A64Label l_zero = cg_new_label(cg);
  A64Label l_loop = cg_new_label(cg);
  A64Label l_done_cnt = cg_new_label(cg);
  A64Label l_le62 = cg_new_label(cg);
  A64Label l_shifted = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  e_mov_reg(cg, A64_X9, A64_X0);
  e_cbz(cg, A64_X9, l_zero);
  e_mov_imm(cg, A64_X10, 0u);
  bind_label(cg, l_loop);
  e_cbz(cg, A64_X9, l_done_cnt);
  e_lsr_imm(cg, A64_X9, A64_X9, 1u);
  e_add_imm(cg, A64_X10, A64_X10, 1u, 0u);
  e_b(cg, l_loop);
  bind_label(cg, l_done_cnt);
  /* x10 = bit length, h = x10 - 1 (x11). */
  e_sub_imm(cg, A64_X11, A64_X10, 1u, 0u);
  e_mov_imm(cg, A64_X13, 62u);
  e_cmp_reg(cg, A64_X11, A64_X13);
  e_b_cond(cg, A64_COND_LS, l_le62);
  /* h == 63: shift right 1 with sticky. */
  e_lsr_imm(cg, A64_X14, A64_X0, 1u);
  e_and_imm(cg, A64_X15, A64_X0, UINT64_C(1));
  e_orr_reg(cg, A64_X14, A64_X14, A64_X15);
  e_b(cg, l_shifted);
  bind_label(cg, l_le62);
  e_sub_reg(cg, A64_X15, A64_X13, A64_X11); /* 62 - h */
  e_lsl_reg(cg, A64_X14, A64_X0, A64_X15);
  bind_label(cg, l_shifted);
  e_mov_reg(cg, A64_X0, A64_X14);
  e_mov_reg(cg, A64_X1, A64_X11); /* exponent = h */
  e_mov_imm(cg, A64_X2, 0u);
  e_bl_symbol(cg, "__lang_rt_f64_pack");
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
  bind_label(cg, l_zero);
  e_mov_imm(cg, A64_X0, 0u);
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
}

/* signed i64 -> f64. */
static void emit_rt_f64_from_i64(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_f64_from_i64", 0, 1);
  A64Label l_pos = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  e_lsr_imm(cg, A64_X9, A64_X0, 63u);
  e_cbz(cg, A64_X9, l_pos);
  e_neg(cg, A64_X0, A64_X0);
  e_bl_symbol(cg, "__lang_rt_f64_from_u64");
  e_mov_imm(cg, A64_X9, F64_SIGN);
  e_orr_reg(cg, A64_X0, A64_X0, A64_X9);
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
  bind_label(cg, l_pos);
  e_bl_symbol(cg, "__lang_rt_f64_from_u64");
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
}

/* f64 add/sub: x0=a, x1=b, x2=flag (0 add, 1 sub) -> x0=result. */
static void emit_rt_f64_addsub(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_f64_addsub", 0, 1);
  A64Label l_flip_done = cg_new_label(cg);
  A64Label l_a_inf = cg_new_label(cg);
  A64Label l_b_inf = cg_new_label(cg);
  A64Label l_a_zero = cg_new_label(cg);
  A64Label l_b_zero = cg_new_label(cg);
  A64Label l_both_zero = cg_new_label(cg);
  A64Label l_both_inf = cg_new_label(cg);
  A64Label l_inf_sign_same = cg_new_label(cg);
  A64Label l_finite = cg_new_label(cg);
  A64Label l_ordered = cg_new_label(cg);
  A64Label l_ordered2 = cg_new_label(cg);
  A64Label l_d_far = cg_new_label(cg);
  A64Label l_shift_right = cg_new_label(cg);
  A64Label l_align_done = cg_new_label(cg);
  A64Label l_diff_signs = cg_new_label(cg);
  A64Label l_have_r = cg_new_label(cg);
  A64Label l_y_bigger = cg_new_label(cg);
  A64Label l_exact_zero = cg_new_label(cg);
  A64Label l_bit63 = cg_new_label(cg);
  A64Label l_left_loop = cg_new_label(cg);
  A64Label l_left_done = cg_new_label(cg);
  A64Label l_norm_done = cg_new_label(cg);
  A64Label l_ret_qnan = cg_new_label(cg);
  A64Label l_ret_zero = cg_new_label(cg);
  A64Label l_ret_neginf = cg_new_label(cg);
  A64Label l_ret_posinf = cg_new_label(cg);
  A64Label l_cleanup = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  e_sub_imm(cg, A64_SP, A64_SP, 112u, 0u);
  e_cbz(cg, A64_X2, l_flip_done);
  e_mov_imm(cg, A64_X9, F64_SIGN);
  e_eor_reg(cg, A64_X1, A64_X1, A64_X9);
  bind_label(cg, l_flip_done);
  e_str_sp(cg, A64_X0, 0u);
  e_str_sp(cg, A64_X1, 8u);
  e_bl_symbol(cg, "__lang_rt_f64_unpack");
  e_str_sp(cg, A64_X0, 16u);
  e_str_sp(cg, A64_X1, 24u);
  e_str_sp(cg, A64_X2, 32u);
  e_str_sp(cg, A64_X3, 40u);
  e_ldr_sp(cg, A64_X0, 8u);
  e_bl_symbol(cg, "__lang_rt_f64_unpack");
  e_str_sp(cg, A64_X0, 48u);
  e_str_sp(cg, A64_X1, 56u);
  e_str_sp(cg, A64_X2, 64u);
  e_str_sp(cg, A64_X3, 72u);
  /* NaN */
  e_ldr_sp(cg, A64_X9, 40u);
  e_cmp_imm(cg, A64_X9, 3u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_ret_qnan);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 3u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_ret_qnan);
  /* Infinities */
  e_ldr_sp(cg, A64_X9, 40u);
  e_cmp_imm(cg, A64_X9, 2u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_a_inf);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 2u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_b_inf);
  /* Zeros */
  e_ldr_sp(cg, A64_X9, 40u);
  e_cmp_imm(cg, A64_X9, 1u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_a_zero);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 1u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_b_zero);
  /* Both finite nonzero. */
  bind_label(cg, l_finite);
  e_ldr_sp(cg, A64_X9, 16u);  /* Ma */
  e_ldr_sp(cg, A64_X10, 24u); /* ea */
  e_ldr_sp(cg, A64_X11, 32u); /* sa */
  e_ldr_sp(cg, A64_X12, 48u); /* Mb */
  e_ldr_sp(cg, A64_X13, 56u); /* eb */
  e_ldr_sp(cg, A64_X14, 64u); /* sb */
  e_cmp_reg(cg, A64_X10, A64_X13);
  e_b_cond(cg, A64_COND_GE, l_ordered);
  /* Swap operands so A has the larger exponent. */
  e_mov_reg(cg, A64_X15, A64_X9);
  e_mov_reg(cg, A64_X9, A64_X12);
  e_mov_reg(cg, A64_X12, A64_X15);
  e_mov_reg(cg, A64_X15, A64_X10);
  e_mov_reg(cg, A64_X10, A64_X13);
  e_mov_reg(cg, A64_X13, A64_X15);
  e_mov_reg(cg, A64_X15, A64_X11);
  e_mov_reg(cg, A64_X11, A64_X14);
  e_mov_reg(cg, A64_X14, A64_X15);
  e_ldr_sp(cg, A64_X15, 8u);
  e_str_sp(cg, A64_X15, 80u);
  e_b(cg, l_ordered2);
  bind_label(cg, l_ordered);
  e_ldr_sp(cg, A64_X15, 0u);
  e_str_sp(cg, A64_X15, 80u);
  bind_label(cg, l_ordered2);
  e_sub_reg(cg, A64_X13, A64_X10, A64_X13); /* d */
  e_mov_imm(cg, A64_X16, 62u);
  e_cmp_reg(cg, A64_X13, A64_X16);
  e_b_cond(cg, A64_COND_GT, l_d_far);
  e_lsl_imm(cg, A64_X15, A64_X9, 10u); /* X */
  e_mov_imm(cg, A64_X16, 10u);
  e_cmp_reg(cg, A64_X13, A64_X16);
  e_b_cond(cg, A64_COND_HI, l_shift_right);
  e_sub_reg(cg, A64_X16, A64_X16, A64_X13); /* 10-d */
  e_lsl_reg(cg, A64_X17, A64_X12, A64_X16);
  e_b(cg, l_align_done);
  bind_label(cg, l_shift_right);
  e_sub_reg(cg, A64_X16, A64_X13, A64_X16); /* d-10 */
  e_lsr_reg(cg, A64_X17, A64_X12, A64_X16);
  e_mov_imm(cg, A64_X9, 1u);
  e_lsl_reg(cg, A64_X9, A64_X9, A64_X16);
  e_sub_imm(cg, A64_X9, A64_X9, 1u, 0u);
  e_and_reg(cg, A64_X9, A64_X12, A64_X9);
  e_cmp_imm(cg, A64_X9, 0u, 0u);
  e_cset(cg, A64_X9, A64_COND_NE);
  e_orr_reg(cg, A64_X17, A64_X17, A64_X9);
  bind_label(cg, l_align_done);
  e_cmp_reg(cg, A64_X11, A64_X14);
  e_b_cond(cg, A64_COND_NE, l_diff_signs);
  e_add_reg(cg, A64_X9, A64_X15, A64_X17);
  e_b(cg, l_have_r);
  bind_label(cg, l_diff_signs);
  e_cmp_reg(cg, A64_X15, A64_X17);
  e_b_cond(cg, A64_COND_EQ, l_exact_zero);
  e_b_cond(cg, A64_COND_CC, l_y_bigger);
  e_sub_reg(cg, A64_X9, A64_X15, A64_X17);
  e_b(cg, l_have_r);
  bind_label(cg, l_exact_zero);
  e_mov_imm(cg, A64_X0, 0u);
  e_b(cg, l_cleanup);
  bind_label(cg, l_y_bigger);
  e_sub_reg(cg, A64_X9, A64_X17, A64_X15);
  e_mov_reg(cg, A64_X11, A64_X14);
  bind_label(cg, l_have_r);
  e_cmp_imm(cg, A64_X9, 0u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_ret_zero);
  e_lsr_imm(cg, A64_X12, A64_X9, 63u);
  e_cbnz(cg, A64_X12, l_bit63);
  e_mov_reg(cg, A64_X12, A64_X9);
  e_mov_imm(cg, A64_X13, 0u);
  bind_label(cg, l_left_loop);
  e_lsr_imm(cg, A64_X14, A64_X12, 62u);
  e_and_imm(cg, A64_X14, A64_X14, UINT64_C(1));
  e_cbnz(cg, A64_X14, l_left_done);
  e_lsl_imm(cg, A64_X12, A64_X12, 1u);
  e_sub_imm(cg, A64_X13, A64_X13, 1u, 0u);
  e_b(cg, l_left_loop);
  bind_label(cg, l_left_done);
  e_b(cg, l_norm_done);
  bind_label(cg, l_bit63);
  e_and_imm(cg, A64_X13, A64_X9, UINT64_C(1));
  e_lsr_imm(cg, A64_X12, A64_X9, 1u);
  e_orr_reg(cg, A64_X12, A64_X12, A64_X13);
  e_mov_imm(cg, A64_X13, 1u);
  bind_label(cg, l_norm_done);
  e_add_reg(cg, A64_X1, A64_X10, A64_X13); /* e */
  e_mov_reg(cg, A64_X0, A64_X12);
  e_mov_reg(cg, A64_X2, A64_X11); /* sign */
  e_bl_symbol(cg, "__lang_rt_f64_pack");
  e_b(cg, l_cleanup);
  bind_label(cg, l_d_far);
  e_ldr_sp(cg, A64_X0, 80u);
  e_b(cg, l_cleanup);
  /* Infinities. */
  bind_label(cg, l_a_inf);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 2u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_both_inf);
  e_ldr_sp(cg, A64_X2, 32u);
  e_b(cg, l_inf_sign_same);
  bind_label(cg, l_b_inf);
  e_ldr_sp(cg, A64_X2, 64u);
  bind_label(cg, l_inf_sign_same);
  e_cbz(cg, A64_X2, l_ret_posinf);
  e_b(cg, l_ret_neginf);
  bind_label(cg, l_both_inf);
  e_ldr_sp(cg, A64_X10, 32u);
  e_ldr_sp(cg, A64_X11, 64u);
  e_cmp_reg(cg, A64_X10, A64_X11);
  e_b_cond(cg, A64_COND_NE, l_ret_qnan);
  e_cbz(cg, A64_X10, l_ret_posinf);
  e_b(cg, l_ret_neginf);
  /* Zeros. */
  bind_label(cg, l_a_zero);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 1u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_both_zero);
  e_ldr_sp(cg, A64_X0, 8u);
  e_b(cg, l_cleanup);
  bind_label(cg, l_b_zero);
  e_ldr_sp(cg, A64_X0, 0u);
  e_b(cg, l_cleanup);
  bind_label(cg, l_both_zero);
  e_ldr_sp(cg, A64_X10, 32u);
  e_ldr_sp(cg, A64_X11, 64u);
  e_and_reg(cg, A64_X10, A64_X10, A64_X11);
  e_cbz(cg, A64_X10, l_ret_zero);
  e_mov_imm(cg, A64_X0, F64_SIGN);
  e_b(cg, l_cleanup);
  bind_label(cg, l_ret_qnan);
  e_mov_imm(cg, A64_X0, F64_QNAN);
  e_b(cg, l_cleanup);
  bind_label(cg, l_ret_zero);
  e_mov_imm(cg, A64_X0, 0u);
  e_b(cg, l_cleanup);
  bind_label(cg, l_ret_neginf);
  e_mov_imm(cg, A64_X0, F64_INF | F64_SIGN);
  e_b(cg, l_cleanup);
  bind_label(cg, l_ret_posinf);
  e_mov_imm(cg, A64_X0, F64_INF);
  bind_label(cg, l_cleanup);
  e_add_imm(cg, A64_SP, A64_SP, 112u, 0u);
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
}

/* f64 multiply: x0=a, x1=b -> x0=result. */
static void emit_rt_f64_mul(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_f64_mul", 0, 1);
  A64Label l_nan = cg_new_label(cg);
  A64Label l_a_inf = cg_new_label(cg);
  A64Label l_b_inf = cg_new_label(cg);
  A64Label l_a_zero = cg_new_label(cg);
  A64Label l_b_zero = cg_new_label(cg);
  A64Label l_zero_result = cg_new_label(cg);
  A64Label l_inf_result = cg_new_label(cg);
  A64Label l_finite = cg_new_label(cg);
  A64Label l_shift43 = cg_new_label(cg);
  A64Label l_shift_done = cg_new_label(cg);
  A64Label l_cleanup = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  e_sub_imm(cg, A64_SP, A64_SP, 96u, 0u);
  e_str_sp(cg, A64_X0, 0u);
  e_str_sp(cg, A64_X1, 8u);
  e_bl_symbol(cg, "__lang_rt_f64_unpack");
  e_str_sp(cg, A64_X0, 16u);
  e_str_sp(cg, A64_X1, 24u);
  e_str_sp(cg, A64_X2, 32u);
  e_str_sp(cg, A64_X3, 40u);
  e_ldr_sp(cg, A64_X0, 8u);
  e_bl_symbol(cg, "__lang_rt_f64_unpack");
  e_str_sp(cg, A64_X0, 48u);
  e_str_sp(cg, A64_X1, 56u);
  e_str_sp(cg, A64_X2, 64u);
  e_str_sp(cg, A64_X3, 72u);
  e_ldr_sp(cg, A64_X9, 40u);
  e_cmp_imm(cg, A64_X9, 3u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_nan);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 3u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_nan);
  e_ldr_sp(cg, A64_X9, 40u);
  e_cmp_imm(cg, A64_X9, 2u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_a_inf);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 2u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_b_inf);
  e_ldr_sp(cg, A64_X9, 40u);
  e_cmp_imm(cg, A64_X9, 1u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_a_zero);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 1u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_b_zero);
  bind_label(cg, l_finite);
  e_ldr_sp(cg, A64_X0, 16u);
  e_ldr_sp(cg, A64_X1, 48u);
  e_bl_symbol(cg, "__lang_rt_mul_wide");
  e_str_sp(cg, A64_X0, 80u); /* low */
  e_str_sp(cg, A64_X1, 88u); /* high */
  e_lsr_imm(cg, A64_X9, A64_X1, 41u);
  e_and_imm(cg, A64_X9, A64_X9, UINT64_C(1));
  e_cbnz(cg, A64_X9, l_shift43);
  /* h = 104 -> shift 42, exponent adj 0 */
  e_mov_imm(cg, A64_X10, 42u);
  e_mov_imm(cg, A64_X11, 0u);
  e_b(cg, l_shift_done);
  bind_label(cg, l_shift43);
  e_mov_imm(cg, A64_X10, 43u);
  e_mov_imm(cg, A64_X11, 1u);
  bind_label(cg, l_shift_done);
  e_mov_imm(cg, A64_X12, 64u);
  e_sub_reg(cg, A64_X12, A64_X12, A64_X10); /* 64-s */
  e_lsl_reg(cg, A64_X13, A64_X1, A64_X12);
  e_ldr_sp(cg, A64_X14, 80u);
  e_lsr_reg(cg, A64_X15, A64_X14, A64_X10);
  e_orr_reg(cg, A64_X13, A64_X13, A64_X15);
  e_mov_imm(cg, A64_X16, 1u);
  e_lsl_reg(cg, A64_X16, A64_X16, A64_X10);
  e_sub_imm(cg, A64_X16, A64_X16, 1u, 0u);
  e_and_reg(cg, A64_X16, A64_X14, A64_X16);
  e_cmp_imm(cg, A64_X16, 0u, 0u);
  e_cset(cg, A64_X16, A64_COND_NE);
  e_orr_reg(cg, A64_X13, A64_X13, A64_X16); /* R with sticky bit0 */
  e_ldr_sp(cg, A64_X1, 24u);
  e_ldr_sp(cg, A64_X2, 56u);
  e_add_reg(cg, A64_X1, A64_X1, A64_X2);
  e_add_reg(cg, A64_X1, A64_X1, A64_X11); /* e = ea+eb+adj */
  e_ldr_sp(cg, A64_X2, 32u);
  e_ldr_sp(cg, A64_X3, 64u);
  e_eor_reg(cg, A64_X2, A64_X2, A64_X3);
  e_mov_reg(cg, A64_X0, A64_X13);
  e_bl_symbol(cg, "__lang_rt_f64_pack");
  e_b(cg, l_cleanup);
  bind_label(cg, l_a_inf);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 1u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_nan);
  e_b(cg, l_inf_result);
  bind_label(cg, l_b_inf);
  e_ldr_sp(cg, A64_X9, 40u);
  e_cmp_imm(cg, A64_X9, 1u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_nan);
  bind_label(cg, l_inf_result);
  e_ldr_sp(cg, A64_X2, 32u);
  e_ldr_sp(cg, A64_X3, 64u);
  e_eor_reg(cg, A64_X2, A64_X2, A64_X3);
  e_mov_imm(cg, A64_X0, F64_INF);
  e_cbz(cg, A64_X2, l_cleanup);
  e_mov_imm(cg, A64_X9, F64_SIGN);
  e_orr_reg(cg, A64_X0, A64_X0, A64_X9);
  e_b(cg, l_cleanup);
  bind_label(cg, l_a_zero);
  bind_label(cg, l_b_zero);
  bind_label(cg, l_zero_result);
  e_ldr_sp(cg, A64_X2, 32u);
  e_ldr_sp(cg, A64_X3, 64u);
  e_eor_reg(cg, A64_X2, A64_X2, A64_X3);
  e_mov_imm(cg, A64_X0, 0u);
  e_cbz(cg, A64_X2, l_cleanup);
  e_mov_imm(cg, A64_X0, F64_SIGN);
  e_b(cg, l_cleanup);
  bind_label(cg, l_nan);
  e_mov_imm(cg, A64_X0, F64_QNAN);
  bind_label(cg, l_cleanup);
  e_add_imm(cg, A64_SP, A64_SP, 96u, 0u);
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
}

/* f64 divide: x0=a, x1=b -> x0=result. */
static void emit_rt_f64_div(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_f64_div", 0, 1);
  A64Label l_nan = cg_new_label(cg);
  A64Label l_a_inf = cg_new_label(cg);
  A64Label l_b_inf = cg_new_label(cg);
  A64Label l_a_zero = cg_new_label(cg);
  A64Label l_b_zero = cg_new_label(cg);
  A64Label l_zero_result = cg_new_label(cg);
  A64Label l_inf_result = cg_new_label(cg);
  A64Label l_finite = cg_new_label(cg);
  A64Label l_no_intbit = cg_new_label(cg);
  A64Label l_div_loop = cg_new_label(cg);
  A64Label l_no_sub = cg_new_label(cg);
  A64Label l_q_norm = cg_new_label(cg);
  A64Label l_cleanup = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  e_sub_imm(cg, A64_SP, A64_SP, 112u, 0u);
  e_str_sp(cg, A64_X0, 0u);
  e_str_sp(cg, A64_X1, 8u);
  e_bl_symbol(cg, "__lang_rt_f64_unpack");
  e_str_sp(cg, A64_X0, 16u);
  e_str_sp(cg, A64_X1, 24u);
  e_str_sp(cg, A64_X2, 32u);
  e_str_sp(cg, A64_X3, 40u);
  e_ldr_sp(cg, A64_X0, 8u);
  e_bl_symbol(cg, "__lang_rt_f64_unpack");
  e_str_sp(cg, A64_X0, 48u);
  e_str_sp(cg, A64_X1, 56u);
  e_str_sp(cg, A64_X2, 64u);
  e_str_sp(cg, A64_X3, 72u);
  e_ldr_sp(cg, A64_X9, 40u);
  e_cmp_imm(cg, A64_X9, 3u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_nan);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 3u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_nan);
  e_ldr_sp(cg, A64_X9, 40u);
  e_cmp_imm(cg, A64_X9, 2u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_a_inf);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 2u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_b_inf);
  e_ldr_sp(cg, A64_X9, 40u);
  e_cmp_imm(cg, A64_X9, 1u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_a_zero);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 1u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_b_zero);
  bind_label(cg, l_finite);
  e_ldr_sp(cg, A64_X9, 16u);  /* remainder = Ma */
  e_ldr_sp(cg, A64_X12, 48u); /* Mb */
  e_mov_imm(cg, A64_X10, 0u); /* q */
  e_mov_imm(cg, A64_X14, 1u);
  e_cmp_reg(cg, A64_X9, A64_X12);
  e_b_cond(cg, A64_COND_CC, l_no_intbit);
  e_sub_reg(cg, A64_X9, A64_X9, A64_X12);
  e_mov_imm(cg, A64_X10, 1u);
  bind_label(cg, l_no_intbit);
  e_mov_imm(cg, A64_X11, 62u);
  bind_label(cg, l_div_loop);
  e_lsl_imm(cg, A64_X9, A64_X9, 1u);
  e_lsl_imm(cg, A64_X10, A64_X10, 1u);
  e_cmp_reg(cg, A64_X9, A64_X12);
  e_b_cond(cg, A64_COND_CC, l_no_sub);
  e_sub_reg(cg, A64_X9, A64_X9, A64_X12);
  e_orr_reg(cg, A64_X10, A64_X10, A64_X14);
  bind_label(cg, l_no_sub);
  e_sub_imm(cg, A64_X11, A64_X11, 1u, 0u);
  e_cbnz(cg, A64_X11, l_div_loop);
  /* q in x10 (top bit 61 or 62), remainder in x9. */
  e_ldr_sp(cg, A64_X13, 24u);
  e_ldr_sp(cg, A64_X15, 56u);
  e_sub_reg(cg, A64_X1, A64_X13, A64_X15); /* e = ea - eb */
  e_lsr_imm(cg, A64_X13, A64_X10, 62u);
  e_and_imm(cg, A64_X13, A64_X13, UINT64_C(1));
  e_cbnz(cg, A64_X13, l_q_norm);
  e_lsl_imm(cg, A64_X10, A64_X10, 1u);
  e_sub_imm(cg, A64_X1, A64_X1, 1u, 0u);
  bind_label(cg, l_q_norm);
  e_cmp_imm(cg, A64_X9, 0u, 0u);
  e_cset(cg, A64_X13, A64_COND_NE);
  e_orr_reg(cg, A64_X10, A64_X10, A64_X13);
  e_ldr_sp(cg, A64_X2, 32u);
  e_ldr_sp(cg, A64_X3, 64u);
  e_eor_reg(cg, A64_X2, A64_X2, A64_X3);
  e_mov_reg(cg, A64_X0, A64_X10);
  e_bl_symbol(cg, "__lang_rt_f64_pack");
  e_b(cg, l_cleanup);
  /* Special cases. */
  bind_label(cg, l_a_inf);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 2u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_nan);
  e_b(cg, l_inf_result);
  bind_label(cg, l_b_inf);
  e_b(cg, l_zero_result);
  bind_label(cg, l_a_zero);
  e_ldr_sp(cg, A64_X9, 72u);
  e_cmp_imm(cg, A64_X9, 1u, 0u);
  e_b_cond(cg, A64_COND_EQ, l_nan);
  e_b(cg, l_zero_result);
  bind_label(cg, l_b_zero);
  e_b(cg, l_inf_result);
  bind_label(cg, l_inf_result);
  e_ldr_sp(cg, A64_X2, 32u);
  e_ldr_sp(cg, A64_X3, 64u);
  e_eor_reg(cg, A64_X2, A64_X2, A64_X3);
  e_mov_imm(cg, A64_X0, F64_INF);
  e_cbz(cg, A64_X2, l_cleanup);
  e_mov_imm(cg, A64_X9, F64_SIGN);
  e_orr_reg(cg, A64_X0, A64_X0, A64_X9);
  e_b(cg, l_cleanup);
  bind_label(cg, l_zero_result);
  e_ldr_sp(cg, A64_X2, 32u);
  e_ldr_sp(cg, A64_X3, 64u);
  e_eor_reg(cg, A64_X2, A64_X2, A64_X3);
  e_mov_imm(cg, A64_X0, 0u);
  e_cbz(cg, A64_X2, l_cleanup);
  e_mov_imm(cg, A64_X0, F64_SIGN);
  e_b(cg, l_cleanup);
  bind_label(cg, l_nan);
  e_mov_imm(cg, A64_X0, F64_QNAN);
  bind_label(cg, l_cleanup);
  e_add_imm(cg, A64_SP, A64_SP, 112u, 0u);
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
}

static int module_uses_f64(const LangIrModule *mod) {
  for (size_t i = 0; i < mod->n_globals; i++) {
    if (mod->globals[i].type == LIR_T_F64) {
      return 1;
    }
  }
  for (size_t i = 0; i < mod->n_funcs; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    if (fn->ret_type == LIR_T_F64) {
      return 1;
    }
    for (size_t k = 0; k < fn->n_params; k++) {
      if (fn->param_types[k] == LIR_T_F64) {
        return 1;
      }
    }
    for (size_t k = 0; k < fn->n_locals; k++) {
      if (fn->locals[k].type == LIR_T_F64) {
        return 1;
      }
    }
    for (size_t k = 0; k < fn->n_instrs; k++) {
      if (fn->instrs[k].type == LIR_T_F64 ||
          fn->instrs[k].op == LIR_PUSH_F64) {
        return 1;
      }
    }
  }
  return 0;
}

static void emit_runtime_helpers(Cg *cg, const LangIrModule *mod) {
  emit_rt_init(cg, mod);
  emit_rt_alloc(cg);
  emit_rt_memcpy(cg);
  emit_rt_print_u64(cg);
  emit_rt_print_i64(cg);
  emit_rt_print_u32(cg);
  emit_rt_print_i32(cg);
  emit_rt_print_bool(cg);
  emit_rt_str_eq(cg);
  emit_rt_str_cmp(cg);
  emit_rt_str_concat(cg);
  if (module_uses_f64(mod)) {
    emit_rt_f64_unpack(cg);
    emit_rt_f64_pack(cg);
    emit_rt_f64_cmp(cg);
    emit_rt_mul_wide(cg);
    emit_rt_f64_to_int(cg);
    emit_rt_f64_round_f32(cg);
    emit_rt_f64_from_u64(cg);
    emit_rt_f64_from_i64(cg);
    emit_rt_f64_addsub(cg);
    emit_rt_f64_mul(cg);
    emit_rt_f64_div(cg);
  }
}

static void emit_trap_block(Cg *cg, A64Label label, const char *msg_symbol,
                            uint64_t msg_len, uint64_t exit_code) {
  bind_label(cg, label);
  emit_write_literal(cg, msg_symbol, msg_len, 2u);
  e_mov_imm(cg, A64_X0, exit_code);
  e_mov_imm(cg, A64_X8, 93u);
  e_svc(cg, 0u);
}

static void emit_traps(Cg *cg) {
  emit_trap_block(cg, cg->trap_r0001, "lang_msg_R0001",
                  (uint64_t)(sizeof(k_msg_r0001) - 1u), 101u);
  emit_trap_block(cg, cg->trap_r0002, "lang_msg_R0002",
                  (uint64_t)(sizeof(k_msg_r0002) - 1u), 101u);
  emit_trap_block(cg, cg->trap_cast, "lang_msg_cast_range",
                  (uint64_t)(sizeof(k_msg_cast_range) - 1u), 101u);
  emit_trap_block(cg, cg->trap_r0003, "lang_msg_R0003",
                  (uint64_t)(sizeof(k_msg_r0003) - 1u), 101u);
  emit_trap_block(cg, cg->trap_assert, "lang_msg_assert",
                  (uint64_t)(sizeof(k_msg_assert) - 1u), 1u);
  emit_trap_block(cg, cg->trap_contract, "lang_msg_contract",
                  (uint64_t)(sizeof(k_msg_contract) - 1u), 101u);
  emit_trap_block(cg, cg->trap_oom, "lang_msg_oom",
                  (uint64_t)(sizeof(k_msg_oom) - 1u), 1u);
}

static void emit_start(Cg *cg, const LangIrModule *mod, size_t main_idx) {
  (void)cg_begin_code(cg, "_start", 1, 1);
  /* Keep the stack pointer 16-byte aligned. */
  TRY(cg, a64_add_imm(cg->code, A64_X9, A64_SP, 0u, 0u));
  TRY(cg, a64_and_imm(cg->code, A64_X9, A64_X9,
                      UINT64_C(0xfffffffffffffff0)));
  TRY(cg, a64_add_imm(cg->code, A64_SP, A64_X9, 0u, 0u));
  e_bl_symbol(cg, "__lang_rt_init");
  if (mod->has_init) {
    char init_name[160];
    fn_symbol_name(mod, mod->init_func, init_name, sizeof(init_name));
    e_bl_symbol(cg, init_name);
  }
  char main_name[160];
  fn_symbol_name(mod, main_idx, main_name, sizeof(main_name));
  e_bl_symbol(cg, main_name);
  if (mod->funcs[main_idx].ret_type == LIR_T_VOID) {
    e_mov_imm(cg, A64_X0, 0u);
  }
  e_mov_imm(cg, A64_X8, 93u);
  e_svc(cg, 0u);
  A64Label halt = cg_new_label(cg);
  if (!cg->failed) {
    bind_label(cg, halt);
    e_b(cg, halt);
  }
}

/* ---------------------------------------------------------------------- */
/* Driver: build one code/data image from a module                        */
/* ---------------------------------------------------------------------- */

static void cg_free(Cg *cg) {
  if (cg->code != NULL) {
    a64_code_free(cg->code);
    cg->code = NULL;
  }
  buf_free(&cg->data);
  for (size_t i = 0; i < cg->n_dsyms; i++) {
    free(cg->dsyms[i].name);
  }
  free(cg->dsyms);
  for (size_t i = 0; i < cg->n_csyms; i++) {
    free(cg->csyms[i].name);
  }
  free(cg->csyms);
  for (size_t i = 0; i < cg->n_dfuncs; i++) {
    free(cg->dfuncs[i].name);
  }
  free(cg->dfuncs);
  free(cg->dline_rows);
  free(cg->dline_ends);
  memset(cg, 0, sizeof(*cg));
}

static int cg_find_main(const LangIrModule *mod) {
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (!mod->funcs[i].is_extern && mod->funcs[i].name != NULL &&
        strcmp(mod->funcs[i].name, "main") == 0) {
      return (int)i;
    }
  }
  return -1;
}

static int cg_build(const LangIrModule *mod, LangIrIssueList *issues,
                    Cg *cg, int need_main, int emit_startup) {
  memset(cg, 0, sizeof(*cg));
  cg->issues = issues;
  cg->source_path = mod != NULL ? mod->source_path : NULL;
  int main_idx = cg_find_main(mod);
  if ((need_main || emit_startup) && main_idx < 0) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "cannot emit direct arm64: missing main "
                            "function");
    return 1;
  }
  cg->code = a64_code_new();
  if (cg->code == NULL) {
    cg_fail(cg, "out of memory");
    return 1;
  }
  cg->trap_r0001 = cg_new_label(cg);
  cg->trap_r0002 = cg_new_label(cg);
  cg->trap_cast = cg_new_label(cg);
  cg->trap_r0003 = cg_new_label(cg);
  cg->trap_assert = cg_new_label(cg);
  cg->trap_contract = cg_new_label(cg);
  cg->trap_oom = cg_new_label(cg);
  cg_init_data(cg, mod);
  if (cg->failed) {
    goto fail;
  }
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (mod->funcs[i].is_extern) {
      continue;
    }
    emit_function(cg, mod, i);
    if (cg->failed) {
      goto fail;
    }
  }
  emit_runtime_helpers(cg, mod);
  emit_traps(cg);
  if (emit_startup) {
    emit_start(cg, mod, (size_t)main_idx);
  }
  if (cg->failed) {
    goto fail;
  }
  return 0;
fail:
  cg_free(cg);
  return 1;
}

/* ---------------------------------------------------------------------- */
/* GAS-style textual assembly writer                                      */
/* ---------------------------------------------------------------------- */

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

static void asm_emit_code_syms_at(Cg *cg, FILE *out, size_t off) {
  for (size_t i = 0; i < cg->n_csyms; i++) {
    CodeSym *cs = &cg->csyms[i];
    if (!cs->defined || cs->emitted || cs->off != off) {
      continue;
    }
    cs->emitted = 1;
    if (cs->global) {
      fprintf(out, "\t.globl %s\n", cs->name);
    }
    if (cs->is_func) {
      fprintf(out, "\t.type %s, @function\n", cs->name);
    }
    fprintf(out, "%s:\n", cs->name);
  }
}

static int cg_write_asm(Cg *cg, FILE *out) {
  char *text = a64_render_asm(cg->code);
  if (text == NULL) {
    cg_fail(cg, "failed to render assembly");
    return 1;
  }
  fputs(".text\n", out);
  const char *p = text;
  /* Skip the `.text` line produced by a64_render_asm. */
  const char *first_nl = strchr(p, '\n');
  if (first_nl != NULL) {
    p = first_nl + 1;
  }
  size_t off = 0;
  while (*p != '\0') {
    const char *nl = strchr(p, '\n');
    size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
    if (len > 0u) {
      asm_emit_code_syms_at(cg, out, off);
      (void)fwrite(p, 1, len, out);
      fputc('\n', out);
      if (p[0] == '\t') {
        off += 4u;
      }
    }
    if (nl == NULL) {
      break;
    }
    p = nl + 1;
  }
  asm_emit_code_syms_at(cg, out, off);
  a64_asm_free(text);
  /* Data section (read-only contents, no absolute relocations). */
  fputs("\t.data\n", out);
  size_t cursor = 0;
  for (size_t i = 0; i < cg->n_dsyms; i++) {
    const DataSym *ds = &cg->dsyms[i];
    if (ds->sec != DS_DATA) {
      continue;
    }
    if (ds->off > cursor) {
      asm_emit_bytes(out, cg->data.data + cursor, ds->off - cursor);
      cursor = ds->off;
    }
    fprintf(out, "\t.type %s, @object\n%s:\n", ds->name, ds->name);
  }
  if (cg->data.len > cursor) {
    asm_emit_bytes(out, cg->data.data + cursor, cg->data.len - cursor);
  }
  /* BSS symbols (zero-initialised). */
  fputs("\t.bss\n", out);
  cursor = 0;
  for (size_t i = 0; i < cg->n_dsyms; i++) {
    const DataSym *ds = &cg->dsyms[i];
    if (ds->sec != DS_BSS) {
      continue;
    }
    if (ds->off > cursor) {
      fprintf(out, "\t.zero %zu\n", ds->off - cursor);
      cursor = ds->off;
    }
    fprintf(out, "\t.type %s, @object\n%s:\n", ds->name, ds->name);
    if (ds->size > 0u) {
      fprintf(out, "\t.zero %zu\n", ds->size);
      cursor = ds->off + ds->size;
    }
  }
  if (cg->bss_len > cursor) {
    fprintf(out, "\t.zero %zu\n", cg->bss_len - cursor);
  }
  fputs("\t.section .note.GNU-stack,\"\",%progbits\n", out);
  return ferror(out) ? 1 : 0;
}

/* ---------------------------------------------------------------------- */
/* ELF64 object and executable emission via arm64.{h,c}                   */
/* ---------------------------------------------------------------------- */

/* Choose the deterministic logical source name shared by .debug_line and
 * .debug_info (relative normalized path, absolute leaf, or "input.lore"). */
static const char *cg_debug_source_name(Cg *cg, char *buf, size_t cap) {
  const char *fallback = "input.lore";
  if (cg->source_path == NULL || cg->source_path[0] == '\0' || cap == 0u ||
      dwarf_line_normalize_path == NULL) {
    return fallback;
  }
  const char *p = cg->source_path;
  int absolute = (*p == '/' || *p == '\\') ? 1 : 0;
  if (!absolute && strlen(p) < cap &&
      dwarf_line_normalize_path(p, buf, cap) == DWARF_LINE_OK) {
    return buf;
  }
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
  return fallback;
}

/* Build the deterministic .debug_line image.  For objects addresses are
 * .text-relative offsets; for executables they are final virtual addresses
 * (DIRECT_ARM64_BASE_VADDR + code file offset).  The filename policy matches
 * direct_x64: a safe relative normalized source path, otherwise the leaf of
 * an absolute path, otherwise the deterministic fallback "input.lore". */
static int cg_build_debug_line(Cg *cg, int for_exec, size_t code_file_off,
                               uint8_t **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0u;
#if defined(DIRECT_ARM64_WEAK_DWARF)
  if (dwarf_line_builder_new == NULL || dwarf_line_builder_free == NULL ||
      dwarf_line_add_file == NULL || dwarf_line_add_row == NULL ||
      dwarf_line_end_sequence == NULL || dwarf_line_build == NULL ||
      dwarf_line_free_buffer == NULL) {
    return 0; /* dwarf_line.c is not linked in this standalone driver */
  }
#endif
  DwarfLineOptions opts;
  memset(&opts, 0, sizeof(opts));
  opts.flags = DWARF_LINE_OPT_NORMALIZE_PATHS;
  DwarfLineBuilder *builder = NULL;
  int rc = dwarf_line_builder_new(&opts, &builder);
  if (rc != DWARF_LINE_OK) {
    cg_fail(cg, "failed to create DWARF line builder");
    return 1;
  }
  char rel_buf[512];
  const char *debug_file =
      cg_debug_source_name(cg, rel_buf, sizeof(rel_buf));
  uint32_t file = 0u;
  rc = dwarf_line_add_file(builder, debug_file, &file);
  if (rc != DWARF_LINE_OK) {
    dwarf_line_builder_free(builder);
    cg_fail(cg, "failed to add DWARF debug file");
    return 1;
  }
  size_t text_len = a64_code_size(cg->code);
  uint64_t base = for_exec
                      ? (uint64_t)DIRECT_ARM64_BASE_VADDR +
                            (uint64_t)code_file_off
                      : 0u;
  uint64_t text_end = base + (uint64_t)text_len;
  size_t ri = 0u;
  for (size_t seq = 0u; seq < cg->n_dline_ends; seq++) {
    size_t first = ri;
    while (ri < cg->n_dline_rows && cg->dline_rows[ri].seq == seq) {
      ri++;
    }
    if (ri == first) {
      continue;
    }
    uint64_t last_addr = 0u;
    int have_row = 0;
    for (size_t k = first; k < ri; k++) {
      const DLineRow *row = &cg->dline_rows[k];
      if (row->off >= text_len) {
        continue;
      }
      uint64_t addr = base + (uint64_t)row->off;
      if (have_row && addr <= last_addr) {
        continue;
      }
      rc = dwarf_line_add_row(builder, file, addr, row->line, row->col);
      if (rc != DWARF_LINE_OK) {
        dwarf_line_builder_free(builder);
        cg_fail(cg, "failed to record DWARF debug line row");
        return 1;
      }
      last_addr = addr;
      have_row = 1;
    }
    if (!have_row) {
      continue;
    }
    uint64_t end_addr = base + (uint64_t)cg->dline_ends[seq];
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
      continue;
    }
    rc = dwarf_line_end_sequence(builder, end_addr);
    if (rc != DWARF_LINE_OK) {
      dwarf_line_builder_free(builder);
      cg_fail(cg, "failed to close DWARF debug line sequence");
      return 1;
    }
  }
  /* Consume any rows whose sequence was not closed. */
  uint64_t leftover_last = 0u;
  int have_leftover = 0;
  while (ri < cg->n_dline_rows) {
    const DLineRow *row = &cg->dline_rows[ri++];
    if (row->off >= text_len) {
      continue;
    }
    uint64_t addr = base + (uint64_t)row->off;
    if (have_leftover && addr <= leftover_last) {
      continue;
    }
    rc = dwarf_line_add_row(builder, file, addr, row->line, row->col);
    if (rc != DWARF_LINE_OK) {
      dwarf_line_builder_free(builder);
      cg_fail(cg, "failed to record DWARF debug line row");
      return 1;
    }
    leftover_last = addr;
    have_leftover = 1;
  }
  if (have_leftover && text_end > leftover_last) {
    rc = dwarf_line_end_sequence(builder, text_end);
    if (rc != DWARF_LINE_OK) {
      dwarf_line_builder_free(builder);
      cg_fail(cg, "failed to close DWARF debug line sequence");
      return 1;
    }
  }
  rc = dwarf_line_build(builder, out_buf, out_len);
  dwarf_line_builder_free(builder);
  if (rc != DWARF_LINE_OK) {
    cg_fail(cg, "failed to build DWARF .debug_line section");
    return 1;
  }
  return 0;
}

typedef struct DwarfSections {
  uint8_t *info;
  size_t info_len;
  uint8_t *abbrev;
  size_t abbrev_len;
  uint8_t *str;
  size_t str_len;
  uint8_t *eh_frame;
  size_t eh_frame_len;
} DwarfSections;

static void dwarf_sections_free(DwarfSections *d) {
  free(d->info);
  free(d->abbrev);
  free(d->str);
  free(d->eh_frame);
  memset(d, 0, sizeof(*d));
}

static int cg_build_dwarf_sections(Cg *cg, int for_exec, size_t code_file_off,
                                   DwarfSections *out) {
  memset(out, 0, sizeof(*out));
#if defined(DIRECT_ARM64_WEAK_DWARF)
  if (dwarf_info_build == NULL) {
    return 0; /* standalone driver without dwarf_info.c */
  }
#endif
  uint64_t base = for_exec
                      ? (uint64_t)DIRECT_ARM64_BASE_VADDR +
                            (uint64_t)code_file_off
                      : 0u;
  size_t text_len = a64_code_size(cg->code);
  DwarfFuncInfo *fi = NULL;
  size_t nf = cg->n_dfuncs;
  if (nf > 0u) {
    fi = (DwarfFuncInfo *)calloc(nf, sizeof(DwarfFuncInfo));
    if (fi == NULL) {
      cg_fail(cg, "out of memory building DWARF info");
      return 1;
    }
    for (size_t i = 0u; i < nf; i++) {
      const DFunc *df = &cg->dfuncs[i];
      fi[i].name = df->name;
      fi[i].low_pc = base + (uint64_t)df->low_off;
      fi[i].high_pc = base + (uint64_t)df->high_off;
      fi[i].decl_file = 1u;
      fi[i].decl_line = df->decl_line == 0u ? 1u : df->decl_line;
      fi[i].body_pc = base + (uint64_t)df->body_off;
      fi[i].frame_size = df->frame_size;
    }
  }
  char rel_buf[512];
  const char *debug_file =
      cg_debug_source_name(cg, rel_buf, sizeof(rel_buf));
  DwarfInfoModule mod;
  memset(&mod, 0, sizeof(mod));
  mod.arch = DWARF_ARCH_AARCH64;
  mod.source_name = debug_file;
  mod.comp_dir = ".";
  mod.text_low = base;
  mod.text_high = base + (uint64_t)text_len;
  mod.funcs = fi;
  mod.n_funcs = nf;
  int rc = dwarf_info_build(&mod, &out->info, &out->info_len,
                            &out->abbrev, &out->abbrev_len, &out->str,
                            &out->str_len, &out->eh_frame,
                            &out->eh_frame_len);
  free(fi);
  if (rc != 0) {
    dwarf_sections_free(out);
    cg_fail(cg, "failed to build DWARF info/unwind sections");
    return 1;
  }
  return 0;
}

static size_t cg_collect_symbols(Cg *cg, A64Symbol **out_syms) {
  size_t total = cg->n_dsyms + cg->n_csyms;
  A64Symbol *syms = NULL;
  if (total > 0u) {
    syms = (A64Symbol *)calloc(total, sizeof(A64Symbol));
    if (syms == NULL) {
      cg_fail(cg, "out of memory");
      return 0;
    }
  }
  size_t k = 0;
  for (size_t i = 0; i < cg->n_dsyms; i++) {
    const DataSym *ds = &cg->dsyms[i];
    syms[k].name = ds->name;
    syms[k].section = ds->sec == DS_DATA ? A64_SEC_DATA : A64_SEC_BSS;
    syms[k].value = (uint64_t)ds->off;
    syms[k].size = (uint64_t)ds->size;
    syms[k].binding = A64_BIND_LOCAL;
    syms[k].type = A64_TYPE_OBJECT;
    k++;
  }
  for (size_t i = 0; i < cg->n_csyms; i++) {
    const CodeSym *cs = &cg->csyms[i];
    syms[k].name = cs->name;
    if (cs->defined) {
      syms[k].section = A64_SEC_TEXT;
      syms[k].value = (uint64_t)cs->off;
      syms[k].size = 0u;
      syms[k].binding = cs->global ? A64_BIND_GLOBAL : A64_BIND_LOCAL;
      syms[k].type = cs->is_func ? A64_TYPE_FUNC : A64_TYPE_NOTYPE;
    } else {
      syms[k].section = A64_SEC_UNDEF;
      syms[k].value = 0u;
      syms[k].size = 0u;
      syms[k].binding = A64_BIND_GLOBAL;
      syms[k].type = A64_TYPE_NOTYPE;
    }
    k++;
  }
  *out_syms = syms;
  return total;
}

static int cg_write_object(Cg *cg, uint8_t **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  uint8_t *debug_data = NULL;
  size_t debug_len = 0u;
  DwarfSections dw;
  memset(&dw, 0, sizeof(dw));
  if (cg_build_debug_line(cg, 0, 0u, &debug_data, &debug_len) != 0) {
    return 1;
  }
  if (cg_build_dwarf_sections(cg, 0, 0u, &dw) != 0) {
    if (debug_data != NULL) {
      dwarf_line_free_buffer(debug_data);
    }
    return 1;
  }
  A64Symbol *syms = NULL;
  size_t nsyms = cg_collect_symbols(cg, &syms);
  if (cg->failed) {
    free(syms);
    if (debug_data != NULL) {
      dwarf_line_free_buffer(debug_data);
    }
    dwarf_sections_free(&dw);
    return 1;
  }
  A64ObjectSpec spec;
  memset(&spec, 0, sizeof(spec));
  spec.code = cg->code;
  spec.data = cg->data.data;
  spec.data_len = cg->data.len;
  spec.bss_size = cg->bss_len;
  spec.symbols = syms;
  spec.symbol_count = nsyms;
  spec.debug_line = debug_data;
  spec.debug_line_len = debug_len;
  spec.debug_info = dw.info;
  spec.debug_info_len = dw.info_len;
  spec.debug_abbrev = dw.abbrev;
  spec.debug_abbrev_len = dw.abbrev_len;
  spec.debug_str = dw.str;
  spec.debug_str_len = dw.str_len;
  spec.eh_frame = dw.eh_frame;
  spec.eh_frame_len = dw.eh_frame_len;
  int rc = a64_emit_object(&spec, out_buf, out_len);
  free(syms);
  if (debug_data != NULL) {
    dwarf_line_free_buffer(debug_data);
  }
  dwarf_sections_free(&dw);
  if (rc != A64_OK) {
    cg_a64_fail(cg, "a64_emit_object", rc);
    return 1;
  }
  return 0;
}

static int cg_write_executable(Cg *cg, uint8_t **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  int start = cg_codesym_lookup(cg, "_start");
  if (start < 0 || !cg->csyms[start].defined) {
    cg_fail(cg, "missing _start entry symbol");
    return 1;
  }
  size_t code_off =
      a64_executable_code_offset(cg->data.len, cg->bss_len, 0);
  uint8_t *debug_data = NULL;
  size_t debug_len = 0u;
  DwarfSections dw;
  memset(&dw, 0, sizeof(dw));
  if (cg_build_debug_line(cg, 1, code_off, &debug_data, &debug_len) != 0) {
    return 1;
  }
  if (cg_build_dwarf_sections(cg, 1, code_off, &dw) != 0) {
    if (debug_data != NULL) {
      dwarf_line_free_buffer(debug_data);
    }
    return 1;
  }
  A64Symbol *syms = NULL;
  size_t nsyms = cg_collect_symbols(cg, &syms);
  if (cg->failed) {
    free(syms);
    if (debug_data != NULL) {
      dwarf_line_free_buffer(debug_data);
    }
    dwarf_sections_free(&dw);
    return 1;
  }
  A64ExecSpec spec;
  memset(&spec, 0, sizeof(spec));
  spec.code = cg->code;
  spec.data = cg->data.data;
  spec.data_len = cg->data.len;
  spec.bss_size = cg->bss_len;
  spec.symbols = syms;
  spec.symbol_count = nsyms;
  spec.entry = (uint64_t)cg->csyms[start].off;
  spec.data_writable = 0;
  spec.debug_line = debug_data;
  spec.debug_line_len = debug_len;
  spec.debug_info = dw.info;
  spec.debug_info_len = dw.info_len;
  spec.debug_abbrev = dw.abbrev;
  spec.debug_abbrev_len = dw.abbrev_len;
  spec.debug_str = dw.str;
  spec.debug_str_len = dw.str_len;
  spec.eh_frame = dw.eh_frame;
  spec.eh_frame_len = dw.eh_frame_len;
  int rc = a64_emit_executable(&spec, out_buf, out_len);
  free(syms);
  if (debug_data != NULL) {
    dwarf_line_free_buffer(debug_data);
  }
  dwarf_sections_free(&dw);
  if (rc != A64_OK) {
    cg_a64_fail(cg, "a64_emit_executable", rc);
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Public API                                                             */
/* ---------------------------------------------------------------------- */

int direct_arm64_analyze_module(const LangIrModule *mod,
                                LangIrIssueList *issues) {
  if (mod == NULL) {
    return 1;
  }
  for (size_t i = 0; i < mod->n_funcs; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    if (fn->is_extern) {
      continue;
    }
    FnAnalysis an;
    int rc = analyze_function(mod, fn, &an, issues);
    analysis_free(&an);
    if (rc != 0) {
      return 1;
    }
  }
  return 0;
}

int direct_arm64_emit_asm(const LangIrModule *mod, FILE *out,
                          LangIrIssueList *issues) {
  if (mod == NULL || out == NULL) {
    return 1;
  }
  Cg cg;
  if (cg_build(mod, issues, &cg, 1, 1) != 0) {
    return 1;
  }
  int rc = cg_write_asm(&cg, out);
  if (rc != 0 && issues != NULL) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "direct arm64 backend: failed to write assembly");
  }
  cg_free(&cg);
  return rc;
}

int direct_arm64_emit_object_ex(const LangIrModule *mod, int include_startup,
                                uint8_t **out_buf, size_t *out_len,
                                LangIrIssueList *issues) {
  if (mod == NULL || out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0;
  Cg cg;
  if (cg_build(mod, issues, &cg, include_startup ? 1 : 0,
               include_startup ? 1 : 0) != 0) {
    return 1;
  }
  int rc = cg_write_object(&cg, out_buf, out_len);
  cg_free(&cg);
  return rc;
}

int direct_arm64_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                             size_t *out_len, LangIrIssueList *issues) {
  return direct_arm64_emit_object_ex(mod, 0, out_buf, out_len, issues);
}

int direct_arm64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                                 size_t *out_len, LangIrIssueList *issues) {
  if (mod == NULL || out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0;
  Cg cg;
  if (cg_build(mod, issues, &cg, 1, 1) != 0) {
    return 1;
  }
  int rc = cg_write_executable(&cg, out_buf, out_len);
  cg_free(&cg);
  return rc;
}

void direct_arm64_free(uint8_t *buf) { free(buf); }

