/*
 * arm64_direct.c — direct Linux AArch64 backend for verified LangIrModule.
 *
 * Self-contained lowering on top of src/backend/arm64.{h,c}: instruction
 * emission through the shared A64 encoder, stack-slot lowering, raw-syscall
 * runtime helpers, custom GAS-style assembly writer, arm64 ELF object writer
 * and freestanding ELF executable writer.
 */
#include "arm64_direct.h"
#include "../ir/tailcall.h"
#include "ext_abi.h"

#include "arm64.h"
#include "vector_loop.h"

#include "../ir/ssa.h"
#include "dwarf_line.h"
#include "dwarf_info.h"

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
extern int dwarf_info_build_ex(const DwarfInfoModule *mod, unsigned flags,
                               DwarfInfoImages *out) __attribute__((weak));
extern int dwarf_line_collect_relocs(const uint8_t *line, size_t len,
                                     DwarfRelocList *out) __attribute__((weak));
extern int dwarf_bt_meta_build(const DwarfInfoModule *mod,
                               DwarfBtMeta *out) __attribute__((weak));
extern void dwarf_bt_meta_free(DwarfBtMeta *m) __attribute__((weak));
#endif

/* IEEE-754 double bit patterns used by the scalar FP lowering. */
#define F64_2P63 UINT64_C(0x43e0000000000000) /* +2^63 */
#define F64_NEG_2P63 UINT64_C(0xc3e0000000000000) /* -2^63 */
#define F64_2P64 UINT64_C(0x43f0000000000000) /* +2^64 */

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
  int global;
} DataSym;

typedef struct DataLinkReloc {
  size_t off;       /* absolute offset in .data */
  int target_code;  /* 1 = CodeSym id, 0 = DataSym id */
  int target;
  int64_t addend;
} DataLinkReloc;

typedef struct CodeSym {
  char *name;
  size_t off;
  int defined;
  int global;
  int is_func;
  int emitted;
} CodeSym;

/* Recorded start of one emitted code section (per-function/per-helper
 * ".text.<symbol>" object split). */
typedef struct CodeSecRec {
  char *name;
  size_t start;
} CodeSecRec;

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
  DwarfType ret_type;
  DwarfVarInfo *params;
  size_t n_params;
  DwarfVarInfo *locals;
  size_t n_locals;
  DwarfLexBlock *blocks;
  size_t n_blocks;
} DFunc;

typedef struct Cg {
  int shared_runtime; /* resolve alloc/print/string helpers from shared librt */
  int shadow_enabled; /* automatic shadow frames/backtraces for trapping code */
  A64Code *code;
  Buf data;
  size_t bss_len;
  DataSym *dsyms;
  size_t n_dsyms;
  size_t cap_dsyms;
  DataLinkReloc *drelocs;
  size_t n_drelocs;
  size_t cap_drelocs;
  CodeSym *csyms;
  size_t n_csyms;
  size_t cap_csyms;
  CodeSecRec *csecs;
  size_t n_csecs;
  size_t cap_csecs;
  LangIrIssueList *issues;
  int failed;
  int emit_view_traps;
  A64Label trap_r0001;
  A64Label trap_r0002;
  A64Label trap_cast;
  A64Label trap_r0003;
  A64Label trap_assert;
  A64Label trap_contract;
  A64Label trap_oom;
  A64Label trap_null;
  A64Label trap_dangling_view;
  A64Label trap_readonly_view;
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
  /* Optional DWARF type descriptor pool and IR-type -> value-type map. */
  DwarfTypePool *type_pool;
  uint32_t *type_map;
  size_t n_type_map;
  /* Conservative range-proof facts for the function being emitted. */
  const LangIrRangeProof *proof;
  const LangIrFunction *proof_fn;
  size_t proof_checks_elided;
  /* Deterministic native tail-jump receipt. */
  size_t tail_calls_native;
  /* Deterministic NEON packed-loop vectorization receipts. */
  size_t loops_vectorized;
  size_t vector_packed_elements;
  size_t vector_tail_elements;
  size_t vector_loop_bytes;
  size_t vector_reduction_loops;
  size_t vector_reduction_elements;
} Cg;

static unsigned arm_proof_bits(const Cg *cg, const LangIrInstr *in) {
  if (cg == NULL || cg->proof == NULL || cg->proof->flags == NULL ||
      cg->proof_fn == NULL || in == NULL) {
    return 0u;
  }
  size_t pos = (size_t)(in - cg->proof_fn->instrs);
  if (pos >= cg->proof_fn->n_instrs) {
    return 0u;
  }
  return (unsigned)cg->proof->flags[pos];
}

static int arm_proof_elide(Cg *cg, const LangIrInstr *in, unsigned bit) {
  if ((arm_proof_bits(cg, in) & bit) == 0u) {
    return 0;
  }
  cg->proof_checks_elided++;
  return 1;
}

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

static void free_lex_blocks(DwarfLexBlock *blocks, size_t n) {
  if (blocks == NULL) {
    return;
  }
  for (size_t i = 0u; i < n; i++) {
    free(blocks[i].vars);
    free_lex_blocks(blocks[i].children, blocks[i].n_children);
  }
  free(blocks);
}

static int clone_lex_blocks(const DwarfLexBlock *src, size_t n,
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
    dst[i].low_pc = src[i].low_pc + add;
    dst[i].high_pc = src[i].high_pc + add;
    if (src[i].n_vars > 0u && src[i].vars != NULL) {
      dst[i].vars =
          (DwarfVarInfo *)calloc(src[i].n_vars, sizeof(DwarfVarInfo));
      if (dst[i].vars == NULL) {
        free_lex_blocks(dst, n);
        return -1;
      }
      memcpy(dst[i].vars, src[i].vars,
             src[i].n_vars * sizeof(DwarfVarInfo));
      dst[i].n_vars = src[i].n_vars;
    }
    if (src[i].n_children > 0u && src[i].children != NULL) {
      if (clone_lex_blocks(src[i].children, src[i].n_children, add,
                           &dst[i].children) != 0) {
        free_lex_blocks(dst, n);
        return -1;
      }
      dst[i].n_children = src[i].n_children;
    }
  }
  *out = dst;
  return 0;
}

static void cg_add_dfunc(Cg *cg, const char *name, size_t low_off,
                         size_t high_off, uint32_t decl_line,
                         size_t body_off, uint32_t frame_size,
                         DwarfType ret_type, const DwarfVarInfo *params,
                         size_t n_params, const DwarfVarInfo *locals,
                         size_t n_locals, const DwarfLexBlock *blocks,
                         size_t n_blocks) {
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
  DwarfVarInfo *pcopy = NULL;
  DwarfVarInfo *lcopy = NULL;
  if (n_params > 0u && params != NULL) {
    pcopy = (DwarfVarInfo *)calloc(n_params, sizeof(DwarfVarInfo));
    if (pcopy == NULL) {
      free(copy);
      cg_fail(cg, "out of memory recording debug functions");
      return;
    }
    memcpy(pcopy, params, n_params * sizeof(DwarfVarInfo));
  } else {
    n_params = 0u;
  }
  if (n_locals > 0u && locals != NULL) {
    lcopy = (DwarfVarInfo *)calloc(n_locals, sizeof(DwarfVarInfo));
    if (lcopy == NULL) {
      free(copy);
      free(pcopy);
      cg_fail(cg, "out of memory recording debug functions");
      return;
    }
    memcpy(lcopy, locals, n_locals * sizeof(DwarfVarInfo));
  } else {
    n_locals = 0u;
  }
  DwarfLexBlock *bcopy = NULL;
  if (clone_lex_blocks(blocks, n_blocks, 0u, &bcopy) != 0) {
    free(copy);
    free(pcopy);
    free(lcopy);
    cg_fail(cg, "out of memory recording debug lexical blocks");
    return;
  }
  if (blocks == NULL) {
    n_blocks = 0u;
  }
  DFunc *df = &cg->dfuncs[cg->n_dfuncs++];
  df->name = copy;
  df->low_off = low_off;
  df->high_off = high_off;
  df->decl_line = decl_line;
  df->body_off = body_off;
  df->frame_size = frame_size;
  df->ret_type = ret_type;
  df->params = pcopy;
  df->n_params = n_params;
  df->locals = lcopy;
  df->n_locals = n_locals;
  df->blocks = bcopy;
  df->n_blocks = n_blocks;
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
  cg->dsyms[cg->n_dsyms].global = 0;
  cg->n_dsyms++;
  return id;
}

static void cg_add_dreloc(Cg *cg, size_t off, int target_code, int target,
                          int64_t addend) {
  if (cg->failed) {
    return;
  }
  if (cg->n_drelocs == cg->cap_drelocs) {
    size_t nc = cg->cap_drelocs == 0u ? 16u : cg->cap_drelocs * 2u;
    DataLinkReloc *grown = (DataLinkReloc *)realloc(
        cg->drelocs, nc * sizeof(DataLinkReloc));
    if (grown == NULL) {
      cg_fail(cg, "out of memory");
      return;
    }
    cg->drelocs = grown;
    cg->cap_drelocs = nc;
  }
  cg->drelocs[cg->n_drelocs].off = off;
  cg->drelocs[cg->n_drelocs].target_code = target_code;
  cg->drelocs[cg->n_drelocs].target = target;
  cg->drelocs[cg->n_drelocs].addend = addend;
  cg->n_drelocs++;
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

static void cg_record_csec(Cg *cg, const char *symbol) {
  if (cg->failed) {
    return;
  }
  const char *sym = (symbol != NULL && symbol[0] != '\0') ? symbol : "code";
  size_t n = strlen(sym);
  char *name = (char *)malloc(n + 8u);
  if (name == NULL) {
    cg_fail(cg, "out of memory recording code sections");
    return;
  }
  memcpy(name, ".text.", 6u);
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)sym[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_') {
      name[6u + i] = (char)c;
    } else {
      name[6u + i] = '_';
    }
  }
  name[6u + n] = '\0';
  if (cg->n_csecs == cg->cap_csecs) {
    size_t nc = cg->cap_csecs == 0u ? 32u : cg->cap_csecs * 2u;
    CodeSecRec *grown =
        (CodeSecRec *)realloc(cg->csecs, nc * sizeof(CodeSecRec));
    if (grown == NULL) {
      free(name);
      cg_fail(cg, "out of memory recording code sections");
      return;
    }
    cg->csecs = grown;
    cg->cap_csecs = nc;
  }
  cg->csecs[cg->n_csecs].name = name;
  cg->csecs[cg->n_csecs].start = a64_code_size(cg->code);
  cg->n_csecs++;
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
  cg_record_csec(cg, name);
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
  if (rd == rm) {
    return; /* self-move is a no-op */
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
  if (imm12 == 0u && lsl == 0u) {
    if (rd == rn) {
      return; /* add #0 to itself is a no-op */
    }
    if (rd != A64_SP && rn != A64_SP) {
      e_mov_reg(cg, rd, rn); /* add #0 is a plain move */
      return;
    }
  }
  TRY(cg, a64_add_imm(cg->code, rd, rn, imm12, lsl));
}

static void e_sub_imm(Cg *cg, A64Reg rd, A64Reg rn, uint32_t imm12,
                      unsigned lsl) {
  if (cg->failed) {
    return;
  }
  if (imm12 == 0u && lsl == 0u) {
    if (rd == rn) {
      return; /* sub #0 from itself is a no-op */
    }
    if (rd != A64_SP && rn != A64_SP) {
      e_mov_reg(cg, rd, rn); /* sub #0 is a plain move */
      return;
    }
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
  if (rn == rm) {
    e_mov_reg(cg, rd, rn); /* x & x is x */
    return;
  }
  TRY(cg, a64_and_reg(cg->code, rd, rn, rm));
}

static void e_orr_reg(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  if (rn == rm) {
    e_mov_reg(cg, rd, rn); /* x | x is x */
    return;
  }
  TRY(cg, a64_orr_reg(cg->code, rd, rn, rm));
}

static void e_eor_reg(Cg *cg, A64Reg rd, A64Reg rn, A64Reg rm) {
  if (cg->failed) {
    return;
  }
  if (rn == rm) {
    e_mov_imm(cg, rd, 0u); /* x ^ x is exactly zero */
    return;
  }
  TRY(cg, a64_eor_reg(cg->code, rd, rn, rm));
}

static void e_and_imm(Cg *cg, A64Reg rd, A64Reg rn, uint64_t imm) {
  if (cg->failed) {
    return;
  }
  if (imm == ~UINT64_C(0)) {
    e_mov_reg(cg, rd, rn); /* and #-1 is a plain move */
    return;
  }
  if (imm == 0u) {
    e_mov_imm(cg, rd, 0u); /* and #0 clears the register */
    return;
  }
  TRY(cg, a64_and_imm(cg->code, rd, rn, imm));
}

static void e_eor_imm(Cg *cg, A64Reg rd, A64Reg rn, uint64_t imm) {
  if (cg->failed) {
    return;
  }
  if (imm == 0u) {
    e_mov_reg(cg, rd, rn); /* eor #0 is a plain move */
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
  if (amount == 0u) {
    e_mov_reg(cg, rd, rn); /* lsl #0 is a plain move */
    return;
  }
  TRY(cg, a64_lsl_imm(cg->code, rd, rn, amount));
}

static void e_lsr_imm(Cg *cg, A64Reg rd, A64Reg rn, unsigned amount) {
  if (cg->failed) {
    return;
  }
  if (amount == 0u) {
    e_mov_reg(cg, rd, rn); /* lsr #0 is a plain move */
    return;
  }
  TRY(cg, a64_lsr_imm(cg->code, rd, rn, amount));
}

static void e_asr_imm(Cg *cg, A64Reg rd, A64Reg rn, unsigned amount) {
  if (cg->failed) {
    return;
  }
  if (amount == 0u) {
    e_mov_reg(cg, rd, rn); /* asr #0 is a plain move */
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

static void e_fmov_d_from_x(Cg *cg, A64DReg dd, A64Reg xn) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fmov_d_from_x(cg->code, dd, xn));
}

static void e_fmov_x_from_d(Cg *cg, A64Reg xd, A64DReg dn) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fmov_x_from_d(cg->code, xd, dn));
}

static void e_fadd(Cg *cg, A64DReg dd, A64DReg dn, A64DReg dm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fadd(cg->code, dd, dn, dm));
}

static void e_fsub(Cg *cg, A64DReg dd, A64DReg dn, A64DReg dm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fsub(cg->code, dd, dn, dm));
}

static void e_fmul(Cg *cg, A64DReg dd, A64DReg dn, A64DReg dm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fmul(cg->code, dd, dn, dm));
}

static void e_fdiv(Cg *cg, A64DReg dd, A64DReg dn, A64DReg dm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fdiv(cg->code, dd, dn, dm));
}

static void e_fneg(Cg *cg, A64DReg dd, A64DReg dn) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fneg(cg->code, dd, dn));
}

static void e_fcmp(Cg *cg, A64DReg dn, A64DReg dm) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fcmp(cg->code, dn, dm));
}

static void e_fcmp_zero(Cg *cg, A64DReg dn) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fcmp_zero(cg->code, dn));
}

static void e_fcsel(Cg *cg, A64DReg dd, A64DReg dn, A64DReg dm,
                    A64Cond cond) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fcsel(cg->code, dd, dn, dm, cond));
}

static void e_scvtf_d(Cg *cg, A64DReg dd, A64Reg xn) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_scvtf_d(cg->code, dd, xn));
}

static void e_ucvtf_d(Cg *cg, A64DReg dd, A64Reg xn) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_ucvtf_d(cg->code, dd, xn));
}

static void e_fcvtzs_x(Cg *cg, A64Reg xd, A64DReg dn) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fcvtzs_x(cg->code, xd, dn));
}

static void e_fcvtzu_x(Cg *cg, A64Reg xd, A64DReg dn) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fcvtzu_x(cg->code, xd, dn));
}

static void e_fcvt_d_from_s(Cg *cg, A64DReg dd, A64SReg sn) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fcvt_d_from_s(cg->code, dd, sn));
}

static void e_fcvt_s_from_d(Cg *cg, A64SReg sd, A64DReg dn) {
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_fcvt_s_from_d(cg->code, sd, dn));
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

/* Narrow compact-cell load into canonical 64-bit form. */
static void emit_ld_cell(Cg *cg, LangIrNativeSlot slot, A64Reg rt, A64Reg rn,
                         int64_t off) {
  if (cg->failed) {
    return;
  }
  int64_t total = off + (int64_t)slot.offset;
  if (slot.width == 8u) {
    emit_ld_off(cg, rt, rn, total);
    return;
  }
  A64Reg tmp = (rt == A64_X16 || rn == A64_X16) ? A64_X17 : A64_X16;
  if (tmp == rt || tmp == rn) {
    tmp = A64_X15;
  }
  if (slot.width == 1u) {
    if (total >= 0 && total <= 4095) {
      if (slot.is_signed != 0u) {
        TRY(cg, a64_ldrsb_imm(cg->code, rt, rn, (uint32_t)total));
      } else {
        TRY(cg, a64_ldrb_imm(cg->code, rt, rn, (uint32_t)total));
      }
      return;
    }
    emit_addr_off(cg, tmp, rn, total);
    if (slot.is_signed != 0u) {
      TRY(cg, a64_ldrsb_imm(cg->code, rt, tmp, 0u));
    } else {
      TRY(cg, a64_ldrb_imm(cg->code, rt, tmp, 0u));
    }
    return;
  }
  if (slot.width == 2u) {
    if (total >= 0 && total <= 8190 && (total & 1) == 0) {
      if (slot.is_signed != 0u) {
        TRY(cg, a64_ldrsh_imm(cg->code, rt, rn, (uint32_t)total));
      } else {
        TRY(cg, a64_ldrh_imm(cg->code, rt, rn, (uint32_t)total));
      }
      return;
    }
    emit_addr_off(cg, tmp, rn, total);
    if (slot.is_signed != 0u) {
      TRY(cg, a64_ldrsh_imm(cg->code, rt, tmp, 0u));
    } else {
      TRY(cg, a64_ldrh_imm(cg->code, rt, tmp, 0u));
    }
    return;
  }
  if (total >= 0 && total <= 16380 && (total & 3) == 0) {
    if (slot.is_signed != 0u) {
      TRY(cg, a64_ldrsw_imm(cg->code, rt, rn, (uint32_t)total));
    } else {
      TRY(cg, a64_ldr_w_imm(cg->code, rt, rn, (uint32_t)total));
    }
    return;
  }
  emit_addr_off(cg, tmp, rn, total);
  if (slot.is_signed != 0u) {
    TRY(cg, a64_ldrsw_imm(cg->code, rt, tmp, 0u));
  } else {
    TRY(cg, a64_ldr_w_imm(cg->code, rt, tmp, 0u));
  }
}

/* Narrow compact-cell store from the low bits of a canonical value. */
static void emit_st_cell(Cg *cg, LangIrNativeSlot slot, A64Reg rt, A64Reg rn,
                         int64_t off) {
  if (cg->failed) {
    return;
  }
  int64_t total = off + (int64_t)slot.offset;
  if (slot.width == 8u) {
    emit_st_off(cg, rt, rn, total);
    return;
  }
  A64Reg tmp = (rt == A64_X16 || rn == A64_X16) ? A64_X17 : A64_X16;
  if (tmp == rt || tmp == rn) {
    tmp = A64_X15;
  }
  if (slot.width == 1u) {
    if (total >= 0 && total <= 4095) {
      TRY(cg, a64_strb_imm(cg->code, rt, rn, (uint32_t)total));
      return;
    }
    emit_addr_off(cg, tmp, rn, total);
    TRY(cg, a64_strb_imm(cg->code, rt, tmp, 0u));
    return;
  }
  if (slot.width == 2u) {
    if (total >= 0 && total <= 8190 && (total & 1) == 0) {
      TRY(cg, a64_strh_imm(cg->code, rt, rn, (uint32_t)total));
      return;
    }
    emit_addr_off(cg, tmp, rn, total);
    TRY(cg, a64_strh_imm(cg->code, rt, tmp, 0u));
    return;
  }
  if (total >= 0 && total <= 16380 && (total & 3) == 0) {
    TRY(cg, a64_str_w_imm(cg->code, rt, rn, (uint32_t)total));
    return;
  }
  emit_addr_off(cg, tmp, rn, total);
  TRY(cg, a64_str_w_imm(cg->code, rt, tmp, 0u));
}

static LangIrNativeSlot emit_array_cell(LangIrNativeSlot elem, uint64_t k) {
  elem.offset = k * (uint64_t)elem.width;
  return elem;
}

/* Load/store a 64-bit scalar FP value at [rn + off]; uses x16 as scratch if
 * the offset does not fit the scaled 12-bit immediate. */
static void emit_ld_d_off(Cg *cg, A64DReg dt, A64Reg rn, int64_t off) {
  if (cg->failed) {
    return;
  }
  if (off >= 0 && off <= 32760 && (off & 7) == 0) {
    TRY(cg, a64_ldr_d_imm(cg->code, dt, rn, (uint32_t)off));
    return;
  }
  emit_addr_off(cg, A64_X16, rn, off);
  TRY(cg, a64_ldr_d_imm(cg->code, dt, A64_X16, 0u));
}

static void emit_st_d_off(Cg *cg, A64DReg dt, A64Reg rn, int64_t off) {
  if (cg->failed) {
    return;
  }
  if (off >= 0 && off <= 32760 && (off & 7) == 0) {
    TRY(cg, a64_str_d_imm(cg->code, dt, rn, (uint32_t)off));
    return;
  }
  emit_addr_off(cg, A64_X16, rn, off);
  TRY(cg, a64_str_d_imm(cg->code, dt, A64_X16, 0u));
}

static void emit_sext32(Cg *cg, A64Reg rd, A64Reg rn) {
  e_lsl_imm(cg, rd, rn, 32u);
  e_asr_imm(cg, rd, rd, 32u);
}

static void emit_zext32(Cg *cg, A64Reg rd, A64Reg rn) {
  e_lsl_imm(cg, rd, rn, 32u);
  e_lsr_imm(cg, rd, rd, 32u);
}

/* Shared-runtime entry wrappers for helpers whose ABI differs only in
 * register setup (alloc OOM check) or descriptor passing (str_len). */
static void emit_rt_alloc_call(Cg *cg) {
  if (cg->shared_runtime) {
    e_bl_symbol(cg, "lang_rt_alloc");
    e_cbz(cg, A64_X0, cg->trap_oom);
  } else {
    e_bl_symbol(cg, "__lang_rt_alloc");
  }
}

static void emit_str_len_call(Cg *cg, A64Reg desc, A64Reg result) {
  if (cg->shared_runtime) {
    e_mov_reg(cg, A64_X14, desc);
    emit_ld_off(cg, A64_X0, A64_X14, 0);
    emit_ld_off(cg, A64_X1, A64_X14, 8);
    e_bl_symbol(cg, "lang_rt_str_len");
    e_mov_reg(cg, result, A64_X0);
  } else {
    emit_ld_off(cg, result, desc, 8);
  }
  emit_zext32(cg, result, result);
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

static uint32_t fn_decl_line(const LangIrFunction *fn);
static const char *cg_debug_source_name(Cg *cg, char *buf, size_t cap);

static int module_may_trap(const LangIrModule *mod) {
  if (mod == NULL) {
    return 0;
  }
  for (size_t f = 0; f < mod->n_funcs; f++) {
    const LangIrFunction *fn = &mod->funcs[f];
    if (fn->is_extern) {
      continue;
    }
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      switch (in->op) {
        case LIR_CALL_BUILTIN:
          if (in->a == (uint32_t)LIR_B_PRINT_STR ||
              in->a == (uint32_t)LIR_B_PRINT_I32 ||
              in->a == (uint32_t)LIR_B_PRINT_I64 ||
              in->a == (uint32_t)LIR_B_PRINT_U32 ||
              in->a == (uint32_t)LIR_B_PRINT_U64 ||
              in->a == (uint32_t)LIR_B_PRINT_BOOL ||
              in->a == (uint32_t)LIR_B_PRINT_NL ||
              in->a == (uint32_t)LIR_B_EPRINT_STR ||
              in->a == (uint32_t)LIR_B_EPRINT_NL ||
              in->a == (uint32_t)LIR_B_STR_LEN) {
            break;
          }
          return 1;
        case LIR_NOP:
        case LIR_LABEL:
        case LIR_PUSH_I32:
        case LIR_PUSH_I64:
        case LIR_PUSH_U32:
        case LIR_PUSH_U64:
        case LIR_PUSH_BOOL:
        case LIR_PUSH_F64:
        case LIR_PUSH_STR:
        case LIR_FN_ADDR:
        case LIR_LOAD_LOCAL:
        case LIR_STORE_LOCAL:
        case LIR_LOAD_GLOBAL:
        case LIR_STORE_GLOBAL:
        case LIR_STR_LEN:
        case LIR_DUP:
        case LIR_POP:
        case LIR_JMP:
        case LIR_JZ:
        case LIR_JNZ:
        case LIR_RET:
        case LIR_BITAND:
        case LIR_BITOR:
        case LIR_BITXOR:
        case LIR_BITNOT:
        case LIR_EQ:
        case LIR_NE:
        case LIR_LT:
        case LIR_LE:
        case LIR_GT:
        case LIR_GE:
        case LIR_NOT:
          break;
        default:
          /* Arithmetic overflow, bounds, casts, allocs, user calls and
           * all other potentially trapping operations need backtraces. */
          return 1;
      }
    }
  }
  return 0;
}

static void cg_init_data(Cg *cg, const LangIrModule *mod) {
  for (size_t fi = 0; mod != NULL && fi < mod->n_funcs; fi++) {
    const LangIrFunction *fn = &mod->funcs[fi];
    for (size_t ii = 0; ii < fn->n_instrs; ii++) {
      LangIrOp op = fn->instrs[ii].op;
      if (op == LIR_BOX_FREE ||
          (op >= LIR_VIEW_NEW && op <= LIR_VIEW_INDEX_SET)) {
        cg->emit_view_traps = 1;
      }
    }
  }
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
  for (size_t i = 0; i < mod->n_funcs && cg->shadow_enabled; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    if (fn->is_extern) {
      continue;
    }
    const char *fname = fn->name != NULL ? fn->name : "?";
    char nm[64];
    (void)snprintf(nm, sizeof(nm), "__lang_fname_%zu", i);
    (void)cg_literal(cg, nm, fname, strlen(fname) + 1u);
    char fbuf[512];
    const char *file = cg_debug_source_name(cg, fbuf, sizeof(fbuf));
    (void)snprintf(nm, sizeof(nm), "__lang_ffile_%zu", i);
    (void)cg_literal(cg, nm, file, strlen(file) + 1u);
    (void)snprintf(nm, sizeof(nm), "__lang_frame_%zu", i);
    if (cg_bss_alloc(cg, nm, 32u, 8u) < 0) {
      return;
    }
  }
  if (!cg->shared_runtime && cg->shadow_enabled) {
    if (cg_bss_alloc(cg, "__lang_shadow_count", 8u, 8u) < 0) {
      return;
    }
    if (cg_bss_alloc(cg, "__lang_shadow_frames", 2048u, 8u) < 0) {
      return;
    }
    (void)cg_literal(cg, "__lang_bt_prefix", "  at ", 6u);
    (void)cg_literal(cg, "__lang_bt_modsep", "::", 3u);
    (void)cg_literal(cg, "__lang_bt_open", " (", 3u);
    (void)cg_literal(cg, "__lang_bt_colon", ":", 2u);
    (void)cg_literal(cg, "__lang_bt_close", ")\n", 3u);
    (void)cg_literal(cg, "__lang_bt_null", "?", 2u);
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
  (void)cg_literal(cg, "lang_msg_R0005", k_msg_null,
                   sizeof(k_msg_null) - 1u);
  if (cg->shared_runtime) {
    (void)cg_literal(cg, "lang_msg_R0007", k_rt_msg_dangling_view,
                     sizeof(k_rt_msg_dangling_view));
    (void)cg_literal(cg, "lang_msg_R0008", k_rt_msg_readonly_view,
                     sizeof(k_rt_msg_readonly_view));
  } else {
    (void)cg_literal(cg, "lang_msg_R0007", k_msg_dangling_view,
                     sizeof(k_msg_dangling_view) - 1u);
    (void)cg_literal(cg, "lang_msg_R0008", k_msg_readonly_view,
                     sizeof(k_msg_readonly_view) - 1u);
  }
  if (cg->shared_runtime) {
    (void)cg_literal(cg, "lang_code_R0002", k_code_r0002,
                     sizeof(k_code_r0002) - 1u);
    (void)cg_literal(cg, "lang_code_R0004", k_code_r0004,
                     sizeof(k_code_r0004) - 1u);
    (void)cg_literal(cg, "lang_code_R0005", k_code_r0005,
                     sizeof(k_code_r0005) - 1u);
    (void)cg_literal(cg, "lang_code_R0007", k_code_r0006,
                     sizeof(k_code_r0006));
    (void)cg_literal(cg, "lang_code_R0008", k_code_r0007,
                     sizeof(k_code_r0007));
  }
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


/* AAPCS64 argument classification for the two Lang parameter banks.  Returns
 * the number of parameters that must be passed on the stack (order kept). */
static size_t arm64_call_spill_count(const LangIrModule *mod,
                                     const LangIrFunction *callee) {
  if (callee == NULL) {
    return 0;
  }
  size_t gi = 0, fi = 0, spill = 0;
  int spilled = 0;
  for (size_t k = 0; k < callee->n_params; k++) {
    uint32_t pt = callee->param_types != NULL ? callee->param_types[k]
                                               : LIR_T_I64;
    int is_fp = pt == LIR_T_F64;
    if (spilled) {
      spill++;
      continue;
    }
    if (is_fp) {
      if (fi < 8u) {
        fi++;
      } else {
        spill++;
        spilled = 1;
      }
    } else {
      if (gi < 8u) {
        gi++;
      } else {
        spill++;
        spilled = 1;
      }
    }
  }
  (void)mod;
  return spill;
}

/* True when a parameter of this IR type is passed in the FP register bank. */
static int arm64_param_is_fp(uint32_t type) { return type == LIR_T_F64; }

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
      case LIR_FN_ADDR:
        if (in->type != LIR_T_U64 &&
            (in->type >= mod->n_types ||
             mod->types[in->type].kind != LIR_T_FN)) {
          analysis_issue(issues, fn, pos, "fn.addr requires type u64 or fn");
          rc = 1;
          type_ok = 0;
        } else if (in->a >= mod->n_funcs) {
          analysis_issue(issues, fn, pos, "function index %u out of range",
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
            (mod->types[in->type].n_fields > 0u &&
             mod->types[in->type].fields == NULL)) {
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
      case LIR_BOX_NEW:
        if (in->type >= mod->n_types || in->type == LIR_T_VOID) {
          analysis_issue(issues, fn, pos, "invalid box.new element type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "box.new") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, LIR_T_I64) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_BOX_GET:
        if (in->type >= mod->n_types || in->type == LIR_T_VOID) {
          analysis_issue(issues, fn, pos, "invalid box.get element type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                       "box.get") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, in->type) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_BOX_SET:
        if (in->type >= mod->n_types || in->type == LIR_T_VOID) {
          analysis_issue(issues, fn, pos, "invalid box.set element type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                       "box.set") != 0 ||
                   analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                       "box.set") != 0) {
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, LIR_T_I64) != 0) {
          analysis_issue(issues, fn, pos,
                         "out of memory in direct arm64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_BOX_FREE:
        if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                "box.free") != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_LADDR_LOCAL:
        if (in->a >= fn->n_locals) {
          analysis_issue(issues, fn, pos, "local index out of range");
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_LADDR_GLOBAL:
        if (in->a >= mod->n_globals) {
          analysis_issue(issues, fn, pos, "global index out of range");
          rc = 1;
          type_ok = 0;
        } else if (tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_LFIELD_ADDR:
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_STRUCT ||
            in->a >= mod->types[in->type].n_fields ||
            analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                "lfield.addr") != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_LARRAY_ADDR: {
        uint32_t idx_t = LANG_IR_NO_INDEX;
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ARRAY ||
            analysis_pop_any(fn, &cur, pos, issues, "larray.addr",
                             &idx_t) != 0 ||
            !lang_ir_type_is_integer(mod, idx_t) ||
            analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                "larray.addr") != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      }
      case LIR_PTR_LOAD:
        if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                "ptr.load") != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_PTR_STORE:
        if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                "ptr.store") != 0 ||
            analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                "ptr.store") != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_VIEW_NEW:
        if (in->type >= mod->n_types || in->type == LIR_T_VOID ||
            analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                "view.new") != 0 ||
            analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                "view.new") != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_VIEW_GET:
        if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                "view.get") != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_VIEW_SET:
        if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                "view.set") != 0 ||
            analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                "view.set") != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_VIEW_TARGET:
        if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                "view.target") != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_VIEW_INDEX_ADDR:
      case LIR_VIEW_INDEX_GET:
      case LIR_VIEW_INDEX_SET: {
        uint32_t idx_t = LANG_IR_NO_INDEX;
        int bad = 0;
        if (in->op == LIR_VIEW_INDEX_SET &&
            analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                "view.index.set") != 0) {
          bad = 1;
        }
        if (!bad && analysis_pop_any(fn, &cur, pos, issues, "view.index",
                                     &idx_t) != 0) {
          bad = 1;
        }
        if (!bad && !lang_ir_type_is_integer(mod, idx_t)) {
          bad = 1;
        }
        if (!bad && analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos,
                                        issues, "view.index") != 0) {
          bad = 1;
        }
        uint32_t push_t = in->op == LIR_VIEW_INDEX_ADDR ? LIR_T_I64
                                                        : in->type;
        if (!bad && tstate_push(&cur, push_t) != 0) {
          bad = 1;
        }
        if (bad) {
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
        int dst_ptr = in->type < mod->n_types &&
                      (mod->types[in->type].kind == LIR_T_STR ||
                       mod->types[in->type].kind == LIR_T_ARRAY ||
                       mod->types[in->type].kind == LIR_T_STRUCT ||
                       mod->types[in->type].kind == LIR_T_ENUM);
        if (in->type >= mod->n_types ||
            !(lang_ir_type_is_numeric(mod, in->type) ||
              in->type == LIR_T_BOOL || dst_ptr)) {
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
        int src_ptr = src_t < mod->n_types &&
                      (mod->types[src_t].kind == LIR_T_STR ||
                       mod->types[src_t].kind == LIR_T_ARRAY ||
                       mod->types[src_t].kind == LIR_T_STRUCT ||
                       mod->types[src_t].kind == LIR_T_ENUM);
        if (!(lang_ir_type_is_numeric(mod, src_t) || src_t == LIR_T_BOOL ||
              src_ptr)) {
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
      case LIR_CALL_INDIRECT: {
        if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
          analysis_issue(issues, fn, pos,
                         "call.indirect requires a function type");
          rc = 1;
          type_ok = 0;
          break;
        }
        const LangIrType *ft = &mod->types[in->a];
        if (in->b != ft->n_fn_params || in->type != ft->fn_ret) {
          analysis_issue(issues, fn, pos,
                         "call.indirect signature mismatch");
          rc = 1;
          type_ok = 0;
          break;
        }
        for (uint32_t k = in->b; k > 0; k--) {
          if (analysis_pop_expect(mod, fn, &cur,
                                  ft->fn_params[k - 1u], pos, issues,
                                  "call.indirect") != 0) {
            rc = 1;
            type_ok = 0;
            break;
          }
        }
        if (!type_ok) {
          break;
        }
        if (analysis_pop_expect(mod, fn, &cur, in->a, pos, issues,
                                "call.indirect") != 0) {
          rc = 1;
          type_ok = 0;
          break;
        }
        if (ft->fn_ret != LIR_T_VOID &&
            tstate_push(&cur, ft->fn_ret) != 0) {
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
   * parameter passing: x0..x7 carry integer/pointer arguments and v0..v7
   * (low 64 bits of d0..d7) carry f64 arguments; once a bank is exhausted
   * (or an argument already spilled) remaining arguments go on the stack. */
  for (size_t i = 0; i < n; i++) {
    if (out->depth[i] == SIZE_MAX || fn->instrs[i].op != LIR_CALL) {
      continue;
    }
    if (fn->instrs[i].a >= mod->n_funcs) {
      continue;
    }
    const LangIrFunction *callee = &mod->funcs[fn->instrs[i].a];
    size_t spill = arm64_call_spill_count(mod, callee);
    if (spill > out->max_spill) {
      out->max_spill = spill;
    }
  }
  for (size_t i = 0; i < n; i++) {
    if (out->depth[i] == SIZE_MAX ||
        fn->instrs[i].op != LIR_CALL_INDIRECT) {
      continue;
    }
    const LangIrInstr *in = &fn->instrs[i];
    if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
      continue;
    }
    const LangIrType *ft = &mod->types[in->a];
    size_t gi = 0, fi = 0, spill = 0;
    int spilled = 0;
    for (uint32_t k = 0; k < ft->n_fn_params; k++) {
      uint32_t pt = ft->fn_params[k];
      if (spilled) {
        spill++;
        continue;
      }
      if (pt == LIR_T_F64) {
        if (fi < 8u) {
          fi++;
        } else {
          spill++;
          spilled = 1;
        }
      } else if (gi < 8u) {
        gi++;
      } else {
        spill++;
        spilled = 1;
      }
    }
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
  if (fn->decl_line != 0u) {
    return fn->decl_line;
  }
  for (size_t i = 0u; i < fn->n_instrs; i++) {
    if (fn->instrs[i].line != 0u) {
      return fn->instrs[i].line;
    }
  }
  return 1u;
}

static DwarfTypeKind a64_ir_type_kind(LangIrTypeKind k) {
  switch (k) {
  case LIR_T_VOID:
    return DWARF_TYPE_VOID;
  case LIR_T_BOOL:
    return DWARF_TYPE_BOOL;
  case LIR_T_I32:
    return DWARF_TYPE_I32;
  case LIR_T_I64:
    return DWARF_TYPE_I64;
  case LIR_T_U32:
    return DWARF_TYPE_U32;
  case LIR_T_U64:
    return DWARF_TYPE_U64;
  case LIR_T_F64:
    return DWARF_TYPE_F64;
  case LIR_T_STR:
    return DWARF_TYPE_STR;
  case LIR_T_ARRAY:
    return DWARF_TYPE_ARRAY;
  case LIR_T_STRUCT:
    return DWARF_TYPE_STRUCT;
  case LIR_T_ENUM:
    return DWARF_TYPE_ENUM;
  default:
    return DWARF_TYPE_OPAQUE;
  }
}

/* Build a deterministic DwarfTypePool describing every IR type using the
 * runtime value layout: aggregates/strings are pointer values to 8-byte-slot
 * heap blocks (structs: 8*n_fields, arrays: 8*len, enums: tag + payloads). */
static void cg_init_type_pool(Cg *cg, const LangIrModule *mod) {
#if defined(DIRECT_ARM64_WEAK_DWARF)
  if (dwarf_type_pool_new == NULL || dwarf_type_pool_free == NULL ||
      dwarf_type_pool_alloc == NULL || dwarf_type_pool_set_pointer == NULL ||
      dwarf_type_pool_set_array == NULL || dwarf_type_pool_set_fields == NULL ||
      dwarf_type_pool_set_enum == NULL || dwarf_type_pool_set_size == NULL ||
      dwarf_type_pool_add_int == NULL) {
    return;
  }
#endif
  if (mod == NULL || mod->n_types == 0u) {
    return;
  }
  size_t n = mod->n_types;
  uint32_t *map = (uint32_t *)calloc(n, sizeof(uint32_t));
  uint32_t *desc = (uint32_t *)calloc(n, sizeof(uint32_t));
  uint32_t *aux = (uint32_t *)calloc(n, sizeof(uint32_t));
  DwarfTypePool *pool = dwarf_type_pool_new();
  if (map == NULL || desc == NULL || aux == NULL || pool == NULL) {
    free(map);
    free(desc);
    free(aux);
    if (pool != NULL) dwarf_type_pool_free(pool);
    cg_fail(cg, "out of memory building DWARF type pool");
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
      uint32_t data_ptr = dwarf_type_pool_alloc(pool, DWARF_TYPE_POINTER, NULL);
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
      DwarfTypeKind dk = a64_ir_type_kind(t->kind);
      uint32_t d = dwarf_type_pool_alloc(pool, dk, t->name);
      uint32_t vptr = dwarf_type_pool_alloc(pool, DWARF_TYPE_POINTER, NULL);
      if (d == 0u || vptr == 0u) {
        failed = 1;
        break;
      }
      desc[i] = d;
      map[i] = vptr;
      continue;
    }
    uint32_t idx = dwarf_type_pool_alloc(pool, a64_ir_type_kind(t->kind),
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
        fields = (DwarfFieldInfo *)calloc(t->n_fields,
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
        vals = (DwarfEnumValueInfo *)calloc(t->n_variants,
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
    cg_fail(cg, "failed to build DWARF type pool");
    return;
  }
  cg->type_pool = pool;
  cg->type_map = map;
  cg->n_type_map = n;
}

static DwarfType dwarf_type_for_ir(const Cg *cg, const LangIrModule *mod,
                                   uint32_t type) {
  DwarfType dt;
  memset(&dt, 0, sizeof(dt));
  dt.kind = DWARF_TYPE_NONE;
  if (mod == NULL || type == LANG_IR_NO_INDEX || (size_t)type >= mod->n_types) {
    return dt;
  }
  if (cg != NULL && cg->type_map != NULL && (size_t)type < cg->n_type_map &&
      cg->type_map[type] != 0u && mod->types[type].kind != LIR_T_VOID) {
    dt.type_index = cg->type_map[type];
  }
  switch (mod->types[type].kind) {
  case LIR_T_VOID:
    dt.kind = DWARF_TYPE_VOID;
    break;
  case LIR_T_BOOL:
    dt.kind = DWARF_TYPE_BOOL;
    break;
  case LIR_T_I32:
    dt.kind = DWARF_TYPE_I32;
    break;
  case LIR_T_I64:
    dt.kind = DWARF_TYPE_I64;
    break;
  case LIR_T_U32:
    dt.kind = DWARF_TYPE_U32;
    break;
  case LIR_T_U64:
    dt.kind = DWARF_TYPE_U64;
    break;
  case LIR_T_F64:
    dt.kind = DWARF_TYPE_F64;
    break;
  case LIR_T_STR:
    dt.kind = DWARF_TYPE_STR;
    break;
  case LIR_T_ARRAY:
    dt.kind = DWARF_TYPE_ARRAY;
    break;
  case LIR_T_STRUCT:
    dt.kind = DWARF_TYPE_STRUCT;
    dt.name = mod->types[type].name;
    break;
  case LIR_T_ENUM:
    dt.kind = DWARF_TYPE_ENUM;
    dt.name = mod->types[type].name;
    break;
  default:
    dt.kind = DWARF_TYPE_OPAQUE;
    break;
  }
  return dt;
}

static uint32_t fn_local_decl_line(const LangIrFunction *fn, uint32_t idx,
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

static DwarfType fn_param_dwarf_type(const Cg *cg, const LangIrModule *mod,
                                     const LangIrFunction *fn, size_t k) {
  if (fn->locals != NULL && k < fn->n_locals) {
    return dwarf_type_for_ir(cg, mod, fn->locals[k].type);
  }
  if (fn->param_types != NULL && k < fn->n_params) {
    return dwarf_type_for_ir(cg, mod, fn->param_types[k]);
  }
  return dwarf_type_for_ir(cg, mod, LANG_IR_NO_INDEX);
}

static DwarfType fn_local_dwarf_type(const Cg *cg, const LangIrModule *mod,
                                     const LangIrFunction *fn, size_t k) {
  if (fn->locals != NULL && k < fn->n_locals) {
    return dwarf_type_for_ir(cg, mod, fn->locals[k].type);
  }
  return dwarf_type_for_ir(cg, mod, LANG_IR_NO_INDEX);
}

static const char *fn_local_name(const LangIrFunction *fn, size_t k) {
  if (fn->locals != NULL && k < fn->n_locals) {
    return fn->locals[k].name;
  }
  return NULL;
}

/* ARM64 locals live at sp + outbytes + 8*idx; CFA = sp + 16 + framesize.
 * Express each home slot as DW_OP_fbreg relative to DW_OP_call_frame_cfa. */
static void cg_build_arm64_vars(Cg *cg, const LangIrModule *mod,
                                const LangIrFunction *fn, size_t outbytes,
                                size_t framesize, uint32_t decl_line,
                                DwarfVarInfo **out_params,
                                size_t *out_nparams,
                                DwarfVarInfo **out_locals,
                                size_t *out_nlocals) {
  *out_params = NULL;
  *out_nparams = 0u;
  *out_locals = NULL;
  *out_nlocals = 0u;
  if (framesize > (size_t)INT64_MAX - 16u) {
    cg_fail(cg, "debug frame offset overflow");
    return;
  }
  int64_t cfa_off = (int64_t)framesize + (int64_t)16u;
  size_t np = fn->n_params;
  size_t start = fn->n_params;
  size_t nl = fn->n_locals > start ? fn->n_locals - start : 0u;
  if (np > 0u) {
    DwarfVarInfo *vars =
        (DwarfVarInfo *)calloc(np, sizeof(DwarfVarInfo));
    if (vars == NULL) {
      cg_fail(cg, "out of memory recording debug variables");
      return;
    }
    for (size_t k = 0u; k < np; k++) {
      vars[k].name = fn_local_name(fn, k);
      vars[k].type = fn_param_dwarf_type(cg, mod, fn, k);
      vars[k].decl_line = decl_line;
      if (k < fn->n_locals) {
        int64_t slot = (int64_t)(outbytes + 8u * k);
        vars[k].loc.kind = DWARF_LOC_FBREG;
        vars[k].loc.offset = slot - cfa_off;
      }
    }
    *out_params = vars;
    *out_nparams = np;
  }
  if (nl > 0u) {
    DwarfVarInfo *vars =
        (DwarfVarInfo *)calloc(nl, sizeof(DwarfVarInfo));
    if (vars == NULL) {
      free(*out_params);
      *out_params = NULL;
      *out_nparams = 0u;
      cg_fail(cg, "out of memory recording debug variables");
      return;
    }
    for (size_t j = 0u; j < nl; j++) {
      size_t idx = start + j;
      vars[j].name = fn_local_name(fn, idx);
      vars[j].type = fn_local_dwarf_type(cg, mod, fn, idx);
      vars[j].decl_line =
          fn_local_decl_line(fn, (uint32_t)idx, decl_line);
      int64_t slot = (int64_t)(outbytes + 8u * idx);
      vars[j].loc.kind = DWARF_LOC_FBREG;
      vars[j].loc.offset = slot - cfa_off;
    }
    *out_locals = vars;
    *out_nlocals = nl;
  }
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

#define VIEW_FLAG_MUT 1u
#define VIEW_KIND_SHIFT 1u
#define VIEW_KIND_MASK 3u
#define VIEW_KIND_LOCAL 1u
#define VIEW_KIND_BOX 2u
#define VIEW_KIND_INHERIT 3u
#define VIEW_DESC_BYTES 32u
#define BOX_HEADER_BYTES 16u
#define BOX_CELL_MAGIC UINT64_C(0x4C4F5245424F5831)

static void emit_view_validate(FnGen *g, size_t hslot, int require_mut) {
  Cg *cg = g->cg;
  A64Label done = cg_new_label(cg);
  A64Label local_chk = cg_new_label(cg);
  A64Label box_chk = cg_new_label(cg);
  emit_load_stack(g, hslot, A64_X9);
  e_cmp_imm(cg, A64_X9, 0u, 0u);
  emit_trap_if(cg, A64_COND_EQ, cg->trap_dangling_view);
  emit_ld_off(cg, A64_X10, A64_X9, 16);
  if (require_mut) {
    e_and_imm(cg, A64_X11, A64_X10, 1u);
    e_cmp_imm(cg, A64_X11, 0u, 0u);
    emit_trap_if(cg, A64_COND_EQ, cg->trap_readonly_view);
  }
  emit_ld_off(cg, A64_X11, A64_X9, 0);
  e_cmp_imm(cg, A64_X11, 0u, 0u);
  emit_trap_if(cg, A64_COND_EQ, cg->trap_dangling_view);
  e_lsr_imm(cg, A64_X12, A64_X10, VIEW_KIND_SHIFT);
  e_and_imm(cg, A64_X12, A64_X12, VIEW_KIND_MASK);
  e_cmp_imm(cg, A64_X12, VIEW_KIND_LOCAL, 0u);
  e_b_cond(cg, A64_COND_EQ, local_chk);
  e_cmp_imm(cg, A64_X12, VIEW_KIND_BOX, 0u);
  e_b_cond(cg, A64_COND_EQ, box_chk);
  e_b(cg, done);
  bind_label(cg, local_chk);
  emit_ld_off(cg, A64_X11, A64_X9, 24);
  e_cmp_imm(cg, A64_X11, 0u, 0u);
  emit_trap_if(cg, A64_COND_EQ, cg->trap_dangling_view);
  emit_ld_off(cg, A64_X12, A64_X11, 0);
  e_cmp_imm(cg, A64_X12, 0u, 0u);
  emit_trap_if(cg, A64_COND_EQ, cg->trap_dangling_view);
  e_add_imm(cg, A64_X14, A64_SP, 0u, 0u);
  e_cmp_reg(cg, A64_X11, A64_X14);
  emit_trap_if(cg, A64_COND_CC, cg->trap_dangling_view);
  e_b(cg, done);
  bind_label(cg, box_chk);
  emit_ld_off(cg, A64_X12, A64_X9, 24);
  e_cmp_imm(cg, A64_X12, 0u, 0u);
  emit_trap_if(cg, A64_COND_EQ, cg->trap_dangling_view);
  emit_ld_off(cg, A64_X12, A64_X12, 0);
  e_mov_imm(cg, A64_X13, BOX_CELL_MAGIC);
  e_cmp_reg(cg, A64_X12, A64_X13);
  emit_trap_if(cg, A64_COND_NE, cg->trap_dangling_view);
  bind_label(cg, done);
}

/* f64 stack slots hold raw IEEE-754 bits, so they can be loaded/stored either
 * through an integer register or directly into/from a D register. */
static void emit_load_d_stack(FnGen *g, size_t idx, A64DReg r) {
  emit_ld_d_off(g->cg, r, A64_SP, (int64_t)fn_stack_off(g, idx));
}

static void emit_store_d_stack(FnGen *g, size_t idx, A64DReg r) {
  emit_st_d_off(g->cg, r, A64_SP, (int64_t)fn_stack_off(g, idx));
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

static void e_enum_mask_low(Cg *cg, A64Reg r, unsigned bits) {
  if (bits >= 64u) {
    return;
  }
  if (bits == 1u) {
    e_and_imm(cg, r, r, 1u);
  } else if (bits == 8u) {
    e_and_imm(cg, r, r, UINT64_C(0xff));
  } else if (bits == 16u) {
    e_and_imm(cg, r, r, UINT64_C(0xffff));
  } else if (bits == 32u) {
    e_lsl_imm(cg, r, r, 32u);
    e_lsr_imm(cg, r, r, 32u);
  }
}

static void e_enum_decode_payload(Cg *cg, const LangIrModule *mod,
                                  uint32_t etype, uint32_t variant,
                                  uint32_t payload, A64Reg r) {
  unsigned bits =
      lang_ir_enum_payload_width(mod, etype, variant, payload);
  if (bits == 0u) {
    bits = 32u;
  }
  if (lang_ir_enum_payload_signed(mod, etype, variant, payload)) {
    if (bits < 64u) {
      e_lsl_imm(cg, r, r, 64u - bits);
      e_asr_imm(cg, r, r, 64u - bits);
    }
  } else {
    e_enum_mask_low(cg, r, bits);
  }
}

static void e_enum_niche_tag(Cg *cg, const LangIrModule *mod,
                             uint32_t etype, A64Reg r) {
  int nullary = lang_ir_enum_niche_nullary(mod, etype);
  int payload = lang_ir_enum_niche_payload(mod, etype);
  A64Label null_lbl = cg_new_label(cg);
  A64Label done = cg_new_label(cg);
  e_cbz(cg, r, null_lbl);
  e_mov_imm(cg, r, payload >= 0 ? (uint64_t)payload : 0u);
  e_b(cg, done);
  bind_label(cg, null_lbl);
  e_mov_imm(cg, r, nullary >= 0 ? (uint64_t)nullary : 0u);
  bind_label(cg, done);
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

/* Convert the f64 bits in x9 to a 64-bit integer in x9 with hardware scalar
 * FP instructions, matching Lang VM cast semantics: NaN, infinity and values
 * outside [-2^63, 2^64) trap R0002; signed targets map [2^63, 2^64) to
 * INT64_MIN like x86 cvttsd2si; unsigned targets map negative values to 0
 * and cover the full [0, 2^64) range. */
static void emit_f64_to_int_fp(Cg *cg, int target_unsigned) {
  if (cg->failed) {
    return;
  }
  /* d0 = value, d1 = -2^63 (also the signed out-of-range result). */
  e_fmov_d_from_x(cg, A64_D0, A64_X9);
  e_fcmp(cg, A64_D0, A64_D0);
  emit_trap_if(cg, A64_COND_VS, cg->trap_cast); /* unordered (NaN) */
  e_mov_imm(cg, A64_X10, F64_NEG_2P63);
  e_fmov_d_from_x(cg, A64_D1, A64_X10);
  e_fcmp(cg, A64_D0, A64_D1);
  emit_trap_if(cg, A64_COND_MI, cg->trap_cast); /* < -2^63 */
  e_mov_imm(cg, A64_X10, F64_2P64);
  e_fmov_d_from_x(cg, A64_D2, A64_X10);
  e_fcmp(cg, A64_D0, A64_D2);
  emit_trap_if(cg, A64_COND_CS, cg->trap_cast); /* >= 2^64 */
  if (target_unsigned) {
    /* fcvtzs/fcvtzu round toward zero; fcvtzu saturates negatives to 0. */
    e_fcvtzu_x(cg, A64_X9, A64_D0);
    return;
  }
  e_mov_imm(cg, A64_X10, F64_2P63);
  e_fmov_d_from_x(cg, A64_D2, A64_X10);
  e_fcmp(cg, A64_D0, A64_D2);
  e_fcsel(cg, A64_D0, A64_D1, A64_D0, A64_COND_GE);
  e_fcvtzs_x(cg, A64_X9, A64_D0);
}

/* Round the f64 bits in x9 to binary32 precision via the FP registers. */
static void emit_f64_round_f32_fp(Cg *cg) {
  e_fmov_d_from_x(cg, A64_D0, A64_X9);
  e_fcvt_s_from_d(cg, A64_S0, A64_D0);
  e_fcvt_d_from_s(cg, A64_D0, A64_S0);
  e_fmov_x_from_d(cg, A64_X9, A64_D0);
}

/* Check that the integer in x9 fits the destination integer kind. Traps
 * R0002 "cast out of range" on failure. */
static void emit_int_cast_range_check(Cg *cg, LangTypeKind src_kind,
                                      LangTypeKind dst_kind) {
  int src_signed = lang_type_kind_is_signed_integer(src_kind);
  int dst_signed = 0;
  int64_t min_s = 0;
  uint64_t max_u = 0;
  lang_type_kind_int_bounds(dst_kind, &min_s, &max_u, &dst_signed);
  if (src_signed) {
    if (!dst_signed) {
      e_cmp_imm(cg, A64_X9, 0u, 0u);
      emit_trap_if(cg, A64_COND_MI, cg->trap_cast);
      if (max_u != UINT64_MAX && max_u <= (uint64_t)INT64_MAX) {
        e_mov_imm(cg, A64_X10, max_u);
        e_cmp_reg(cg, A64_X9, A64_X10);
        emit_trap_if(cg, A64_COND_GT, cg->trap_cast);
      }
    } else {
      e_mov_imm(cg, A64_X10, (uint64_t)min_s);
      e_cmp_reg(cg, A64_X9, A64_X10);
      emit_trap_if(cg, A64_COND_LT, cg->trap_cast);
      if (max_u != (uint64_t)INT64_MAX) {
        e_mov_imm(cg, A64_X10, max_u);
        e_cmp_reg(cg, A64_X9, A64_X10);
        emit_trap_if(cg, A64_COND_GT, cg->trap_cast);
      }
    }
  } else if (max_u != UINT64_MAX) {
    e_mov_imm(cg, A64_X10, max_u);
    e_cmp_reg(cg, A64_X9, A64_X10);
    emit_trap_if(cg, A64_COND_HI, cg->trap_cast);
  }
}

/* Emit integer conversion/cast in x9 (input and output) for source IR type
 * src_type and target described by `in`. */
static void emit_cast_value(FnGen *g, const LangIrInstr *in,
                            uint32_t src_type) {
  Cg *cg = g->cg;
  uint32_t dst_type = in->type;
  uint32_t target_kind = in->a;
  int unchecked = (in->b & LANG_IR_CAST_UNCHECKED) != 0u;
  LangTypeKind src_kind = lang_ir_cast_kind(g->mod, src_type, in->b);
  LangTypeKind dst_kind = lang_ir_cast_kind(g->mod, dst_type, target_kind);
  if (lang_type_kind_is_integer(src_kind) &&
      lang_type_kind_is_integer(dst_kind) && !unchecked &&
      !lang_integer_cast_lossless(src_kind, dst_kind)) {
    emit_int_cast_range_check(cg, src_kind, dst_kind);
  }
  int src_is_f64 = src_type == LIR_T_F64;
  int dst_is_f64 = dst_type == LIR_T_F64;
  int target_unsigned = a64_cast_target_unsigned(target_kind, dst_type);

  if (target_kind == (uint32_t)LANG_TYPE_U8 ||
      target_kind == (uint32_t)LANG_TYPE_U16 ||
      target_kind == (uint32_t)LANG_TYPE_I8 ||
      target_kind == (uint32_t)LANG_TYPE_I16) {
    if (src_is_f64) {
      emit_f64_to_int_fp(cg, target_unsigned);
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
        emit_f64_round_f32_fp(cg);
      }
      return;
    }
    int src_signed = lang_ir_type_is_signed(g->mod, src_type);
    /* scvtf/ucvtf convert the full 64-bit register; integer values are
     * already canonical in x9 (i32 sign-extended, u32/bool zero-extended). */
    if (src_type != LIR_T_BOOL && src_signed) {
      e_scvtf_d(cg, A64_D0, A64_X9);
    } else {
      e_ucvtf_d(cg, A64_D0, A64_X9);
    }
    if (f32_round) {
      e_fcvt_s_from_d(cg, A64_S0, A64_D0);
      e_fcvt_d_from_s(cg, A64_D0, A64_S0);
    }
    e_fmov_x_from_d(cg, A64_X9, A64_D0);
    return;
  }
  if (src_is_f64) {
    if (dst_type == LIR_T_BOOL) {
      /* Non-zero and ordered (NaN is false), like the x86-64 ucomisd+setne
       * pair and the VM's true-if-non-zero conversion. */
      e_fmov_d_from_x(cg, A64_D0, A64_X9);
      e_fcmp_zero(cg, A64_D0);
      e_cset(cg, A64_X9, A64_COND_NE);
      e_cset(cg, A64_X10, A64_COND_VC);
      e_and_reg(cg, A64_X9, A64_X9, A64_X10);
      return;
    }
    emit_f64_to_int_fp(cg, target_unsigned);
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
  if (in->a == 1u && (in->op == LIR_ADD || in->op == LIR_SUB)) {
    e_lsl_imm(cg, A64_X10, A64_X10, 3u);
    if (in->op == LIR_ADD) {
      e_add_reg(cg, A64_X11, A64_X9, A64_X10);
    } else {
      e_sub_reg(cg, A64_X11, A64_X9, A64_X10);
    }
    return;
  }
  uint32_t type = in->type;
  IntTypes it = int_types(mod, type);
  int is64 = it.is64;
  int is_signed = it.is_signed;
  unsigned pbits = arm_proof_bits(cg, in);
  if (cg->shared_runtime) {
    const char *sym = NULL;
    int need_trap =
        ((in->op == LIR_ADD || in->op == LIR_SUB || in->op == LIR_MUL) &&
         is_signed &&
         (pbits & LANG_IR_PROOF_NO_SIGNED_OVERFLOW) == 0u) ||
        ((in->op == LIR_DIV || in->op == LIR_MOD) &&
         ((pbits & LANG_IR_PROOF_DIV_NONZERO) == 0u ||
          (is_signed &&
           (pbits & LANG_IR_PROOF_DIV_NO_OVERFLOW) == 0u)));
    if (!need_trap) {
      /* Fall through to inline proof-elided lowering. */
    } else if (is_signed && in->op == LIR_ADD) {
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
      e_mov_reg(cg, A64_X0, A64_X9);
      e_mov_reg(cg, A64_X1, A64_X10);
      e_bl_symbol(cg, sym);
      e_mov_reg(cg, A64_X11, A64_X0);
      return;
    }
  }
  switch (in->op) {
    case LIR_ADD:
      e_add_reg(cg, A64_X11, A64_X9, A64_X10);
      if (is_signed) {
        if (is64) {
          if (!arm_proof_elide(cg, in, LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
            e_eor_reg(cg, A64_X12, A64_X9, A64_X11);
            e_eor_reg(cg, A64_X13, A64_X10, A64_X11);
            e_and_reg(cg, A64_X12, A64_X12, A64_X13);
            e_cmp_imm(cg, A64_X12, 0u, 0u);
            emit_trap_if(cg, A64_COND_MI, cg->trap_r0002);
          }
        } else {
          emit_sext32(cg, A64_X12, A64_X11);
          if (!arm_proof_elide(cg, in, LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
            e_cmp_reg(cg, A64_X12, A64_X11);
            emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
          }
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
          if (!arm_proof_elide(cg, in, LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
            e_eor_reg(cg, A64_X12, A64_X9, A64_X10);
            e_eor_reg(cg, A64_X13, A64_X9, A64_X11);
            e_and_reg(cg, A64_X12, A64_X12, A64_X13);
            e_cmp_imm(cg, A64_X12, 0u, 0u);
            emit_trap_if(cg, A64_COND_MI, cg->trap_r0002);
          }
        } else {
          emit_sext32(cg, A64_X12, A64_X11);
          if (!arm_proof_elide(cg, in, LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
            e_cmp_reg(cg, A64_X12, A64_X11);
            emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
          }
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
        if (!arm_proof_elide(cg, in, LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
          e_cmp_reg(cg, A64_X12, A64_X11);
          emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
        }
        e_mov_reg(cg, A64_X11, A64_X12);
      } else if (is_signed && is64) {
        if (!arm_proof_elide(cg, in, LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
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
        }
      } else {
        canon_result(cg, it, A64_X11);
      }
      break;
    case LIR_DIV:
    case LIR_MOD: {
      if (!arm_proof_elide(cg, in, LANG_IR_PROOF_DIV_NONZERO)) {
        e_cmp_imm(cg, A64_X10, 0u, 0u);
        emit_trap_if(cg, A64_COND_EQ, cg->trap_r0003);
      }
      if (is_signed) {
        if (!arm_proof_elide(cg, in, LANG_IR_PROOF_DIV_NO_OVERFLOW)) {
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
        }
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

/* Emit an f64 binary operation with hardware scalar FP instructions: the
 * operands are loaded from their stack slots into d0/d1 and the result is
 * stored back into the lhs slot. */
static void emit_f64_binop(FnGen *g, LangIrOp op, size_t lhs_slot,
                           size_t rhs_slot) {
  Cg *cg = g->cg;
  emit_load_d_stack(g, lhs_slot, A64_D0);
  emit_load_d_stack(g, rhs_slot, A64_D1);
  switch (op) {
    case LIR_ADD:
      e_fadd(cg, A64_D0, A64_D0, A64_D1);
      break;
    case LIR_SUB:
      e_fsub(cg, A64_D0, A64_D0, A64_D1);
      break;
    case LIR_MUL:
      e_fmul(cg, A64_D0, A64_D0, A64_D1);
      break;
    default:
      e_fdiv(cg, A64_D0, A64_D0, A64_D1);
      break;
  }
  emit_store_d_stack(g, lhs_slot, A64_D0);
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
    /* fcmp sets NZCV to equal (Z=C=1), less (N=1), greater (C=1) or
     * unordered (N=0,Z=0,C=1,V=1).  MI/LS/GT/GE are false for unordered,
     * EQ is false and NE is true, matching the x86-64 backend. */
    emit_load_d_stack(g, lhs_slot, A64_D0);
    emit_load_d_stack(g, rhs_slot, A64_D1);
    e_fcmp(cg, A64_D0, A64_D1);
    A64Cond cond = A64_COND_EQ;
    switch (in->op) {
      case LIR_EQ:
        cond = A64_COND_EQ;
        break;
      case LIR_NE:
        cond = A64_COND_NE;
        break;
      case LIR_LT:
        cond = A64_COND_MI; /* ordered less-than */
        break;
      case LIR_LE:
        cond = A64_COND_LS; /* ordered less-or-equal (C==0 || Z==1) */
        break;
      case LIR_GT:
        cond = A64_COND_GT; /* ordered greater-than */
        break;
      default:
        cond = A64_COND_GE; /* ordered greater-or-equal (N==V) */
        break;
    }
    e_cset(cg, A64_X0, cond);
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


typedef void (*ExtArmLoadArg)(void *ctx, size_t k, A64Reg r);

static int arm64_ext_call_needs_marshal(const LangIrModule *mod,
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

static void arm64_ext_st_sp(Cg *cg, A64Reg r, int64_t off, uint8_t width) {
  if (width == 1u) {
    if (off >= 0 && off <= 4095) {
      TRY(cg, a64_strb_imm(cg->code, r, A64_SP, (uint32_t)off));
    } else {
      emit_addr_off(cg, A64_X15, A64_SP, off);
      TRY(cg, a64_strb_imm(cg->code, r, A64_X15, 0u));
    }
  } else if (width == 4u) {
    if (off >= 0 && off <= 16380 && (off & 3) == 0) {
      TRY(cg, a64_str_w_imm(cg->code, r, A64_SP, (uint32_t)off));
    } else {
      emit_addr_off(cg, A64_X15, A64_SP, off);
      TRY(cg, a64_str_w_imm(cg->code, r, A64_X15, 0u));
    }
  } else {
    emit_st_off(cg, r, A64_SP, off);
  }
}

static void arm64_ext_ld_sp(Cg *cg, A64Reg r, int64_t off, uint8_t width,
                            int sign_ext) {
  if (width == 1u) {
    if (off >= 0 && off <= 4095) {
      TRY(cg, a64_ldrb_imm(cg->code, r, A64_SP, (uint32_t)off));
    } else {
      emit_addr_off(cg, A64_X15, A64_SP, off);
      TRY(cg, a64_ldrb_imm(cg->code, r, A64_X15, 0u));
    }
  } else if (width == 4u) {
    if (off >= 0 && off <= 16380 && (off & 3) == 0) {
      TRY(cg, a64_ldr_w_imm(cg->code, r, A64_SP, (uint32_t)off));
    } else {
      emit_addr_off(cg, A64_X15, A64_SP, off);
      TRY(cg, a64_ldr_w_imm(cg->code, r, A64_X15, 0u));
    }
    if (sign_ext != 0) {
      emit_sext32(cg, r, r);
    }
  } else {
    emit_ld_off(cg, r, A64_SP, off);
  }
}

static void arm64_ext_zero(Cg *cg, int64_t off, uint64_t bytes) {
  e_mov_imm(cg, A64_X9, 0u);
  uint64_t nq = (bytes + 7u) / 8u;
  for (uint64_t i = 0u; i < nq; i++) {
    emit_st_off(cg, A64_X9, A64_SP, off + (int64_t)(8u * i));
  }
}

static void arm64_ext_emit_guards(Cg *cg, const ExtAbiInfo *info,
                                  const ExtAbiLeaf *lf, int64_t rtemp,
                                  int from_c, A64Label skip) {
  for (uint32_t i = 0u; i < lf->guard_count; i++) {
    const ExtAbiGuard *g = &info->guards[lf->guard_start + i];
    if (from_c) {
      arm64_ext_ld_sp(cg, A64_X9, rtemp + (int64_t)g->c_tag_off, 4u, 0u);
    } else {
      uint32_t chain[EXT_ABI_MAX_DEPTH + 1u];
      size_t n = 0u;
      int32_t node = (int32_t)g->enum_node;
      while (node >= 0 && n < EXT_ABI_MAX_DEPTH + 1u) {
        chain[n++] = (uint32_t)node;
        node = info->nodes[(uint32_t)node].parent;
      }
      A64Reg cur = A64_X10;
      for (size_t j = n; j > 1u; j--) {
        const ExtAbiNode *child = &info->nodes[chain[j - 2u]];
        emit_ld_off(cg, A64_X11, cur, child->parent_slot_off);
        cur = A64_X11;
      }
      emit_ld_off(cg, A64_X9, cur, 0);
    }
    e_mov_imm(cg, A64_X12, g->variant);
    e_cmp_reg(cg, A64_X9, A64_X12);
    e_b_cond(cg, A64_COND_NE, skip);
  }
}

static void arm64_ext_copy_out(Cg *cg, const ExtAbiInfo *info, int64_t temp) {
  for (uint32_t i = 0u; i < info->leaf_count; i++) {
    const ExtAbiLeaf *lf = &info->leaves[i];
    A64Label skip = lf->depth > 0u || lf->guard_count > 0u
                        ? cg_new_label(cg)
                        : 0u;
    if (lf->guard_count > 0u) {
      arm64_ext_emit_guards(cg, info, lf, 0, 0, skip);
    }
    A64Reg cur = A64_X10;
    for (uint8_t d = 0u; d < lf->depth; d++) {
      emit_ld_off(cg, A64_X11, cur, lf->slot_off[d]);
      e_cbz(cg, A64_X11, skip);
      cur = A64_X11;
    }
    emit_ld_off(cg, A64_X9, cur, lf->slot_off[lf->depth]);
    arm64_ext_st_sp(cg, A64_X9, temp + (int64_t)lf->c_off, lf->width);
    if (lf->depth > 0u || lf->guard_count > 0u) {
      bind_label(cg, skip);
    }
  }
}

static void arm64_ext_copy_in(Cg *cg, const ExtAbiInfo *info, int64_t rtemp,
                              int64_t nbase) {
  for (uint32_t i = 0u; i < info->node_count; i++) {
    const ExtAbiNode *nd = &info->nodes[i];
    e_mov_imm(cg, A64_X0, nd->bytes);
    emit_rt_alloc_call(cg);
    if (nd->parent >= 0) {
      emit_ld_off(cg, A64_X10, A64_SP,
                  nbase + 8 * (int64_t)(uint32_t)nd->parent);
      emit_st_off(cg, A64_X0, A64_X10, nd->parent_slot_off);
    }
    emit_st_off(cg, A64_X0, A64_SP, nbase + 8 * (int64_t)i);
  }
  for (uint32_t i = 0u; i < info->leaf_count; i++) {
    const ExtAbiLeaf *lf = &info->leaves[i];
    A64Label skip = lf->guard_count > 0u ? cg_new_label(cg) : 0u;
    if (lf->guard_count > 0u) {
      arm64_ext_emit_guards(cg, info, lf, rtemp, 1, skip);
    }
    emit_ld_off(cg, A64_X10, A64_SP,
                nbase + 8 * (int64_t)(uint32_t)lf->node);
    arm64_ext_ld_sp(cg, A64_X9, rtemp + (int64_t)lf->c_off, lf->width,
                    lf->sign_ext);
    emit_st_off(cg, A64_X9, A64_X10, lf->slot_off[lf->depth]);
    if (lf->guard_count > 0u) {
      bind_label(cg, skip);
    }
  }
  emit_ld_off(cg, A64_X0, A64_SP, nbase);
}

typedef struct ExtArmCallCtx {
  FnGen *g;
  size_t base;
  size_t shift;
} ExtArmCallCtx;

static void arm64_load_frame_arg(void *ctx, size_t k, A64Reg r) {
  ExtArmCallCtx *c = (ExtArmCallCtx *)ctx;
  emit_ld_off(c->g->cg, r, A64_SP,
              (int64_t)(c->shift + fn_stack_off(c->g, c->base + k)));
}

static void arm64_ext_call_core(FnGen *g, const LangIrModule *mod, size_t fi,
                                size_t n, void *ctx, ExtArmLoadArg load) {
  Cg *cg = g->cg;
  const LangIrFunction *callee = &mod->funcs[fi];
  ExtAbiInfo ret_info;
  int ret_agg = lang_ext_abi_classify(mod, callee->ret_type, &ret_info);
  if (ret_info.is_agg && !ret_info.supported) {
    cg_fail(cg, "extern C aggregate return shape is not supported by the "
                "direct AArch64 ABI marshaller");
    lang_ext_abi_info_free(&ret_info);
    return;
  }
  size_t gi = 0u, fpi = 0u, stack_bytes = 0u, temp_bytes = 0u;
  for (size_t k = 0u; k < n; k++) {
    uint32_t pt = callee->param_types[k];
    ExtAbiInfo info;
    int agg = lang_ext_abi_classify(mod, pt, &info);
    if (info.is_agg && !info.supported) {
      cg_fail(cg, "extern C aggregate parameter shape is not supported by "
                  "the direct AArch64 ABI marshaller");
      lang_ext_abi_info_free(&info);
      lang_ext_abi_info_free(&ret_info);
      return;
    }
    if (agg) {
      temp_bytes += (size_t)info.stack_size;
      if (info.arm_kind == EXT_ARM_HFA) {
        if (fpi + info.hfa_count <= 8u) {
          fpi += info.hfa_count;
        } else {
          fpi = 8u;
          stack_bytes += 8u * (size_t)info.hfa_count;
        }
      } else if (info.arm_kind == EXT_ARM_REG) {
        if (gi + info.arm_gprs <= 8u) {
          gi += info.arm_gprs;
        } else {
          gi = 8u;
          stack_bytes += 8u * (size_t)info.arm_gprs;
        }
      } else {
        if (gi < 8u) {
          gi++;
        } else {
          gi = 8u;
          stack_bytes += 8u;
        }
      }
    } else if (pt == LIR_T_F64) {
      if (fpi < 8u) {
        fpi++;
      } else {
        fpi = 8u;
        stack_bytes += 8u;
      }
    } else {
      if (gi < 8u) {
        gi++;
      } else {
        gi = 8u;
        stack_bytes += 8u;
      }
    }
    lang_ext_abi_info_free(&info);
  }
  size_t tbase = stack_bytes;
  size_t rtemp = tbase + temp_bytes;
  size_t ret_bytes = ret_agg ? (size_t)ret_info.stack_size : 0u;
  size_t nbase = rtemp + ret_bytes;
  size_t node_bytes = ret_agg ? 8u * (size_t)ret_info.node_count : 0u;
  size_t scratch = (nbase + node_bytes + 15u) & ~(size_t)15u;
  emit_adjust_sp(cg, scratch, 1);
  ExtArmCallCtx *ac = (ExtArmCallCtx *)ctx;
  ac->shift = scratch;

  size_t cur_temp = tbase;
  for (size_t k = 0u; k < n; k++) {
    ExtAbiInfo info;
    if (!lang_ext_abi_classify(mod, callee->param_types[k], &info)) {
      continue;
    }
    int64_t toff = (int64_t)cur_temp;
    cur_temp += (size_t)info.stack_size;
    arm64_ext_zero(cg, toff, info.size);
    load(ctx, k, A64_X10);
    arm64_ext_copy_out(cg, &info, toff);
    lang_ext_abi_info_free(&info);
  }

  if (ret_agg && ret_info.arm_kind == EXT_ARM_INDIRECT) {
    emit_addr_off(cg, A64_X8, A64_SP, (int64_t)rtemp);
  }
  gi = 0u;
  fpi = 0u;
  size_t stack_off = 0u;
  cur_temp = tbase;
  for (size_t k = 0u; k < n; k++) {
    uint32_t pt = callee->param_types[k];
    ExtAbiInfo info;
    int agg = lang_ext_abi_classify(mod, pt, &info);
    if (agg) {
      int64_t toff = (int64_t)cur_temp;
      cur_temp += (size_t)info.stack_size;
      if (info.arm_kind == EXT_ARM_HFA) {
        if (fpi + info.hfa_count <= 8u) {
          for (uint8_t j = 0u; j < info.hfa_count; j++) {
            emit_ld_off(cg, A64_X9, A64_SP, toff + (int64_t)(8u * j));
            e_fmov_d_from_x(cg, (A64DReg)(fpi + j), A64_X9);
          }
          fpi += info.hfa_count;
        } else {
          fpi = 8u;
          for (uint8_t j = 0u; j < info.hfa_count; j++) {
            emit_ld_off(cg, A64_X9, A64_SP, toff + (int64_t)(8u * j));
            emit_st_off(cg, A64_X9, A64_SP, (int64_t)stack_off);
            stack_off += 8u;
          }
        }
      } else if (info.arm_kind == EXT_ARM_REG) {
        if (gi + info.arm_gprs <= 8u) {
          for (uint8_t j = 0u; j < info.arm_gprs; j++) {
            emit_ld_off(cg, k_arg_reg[gi + j], A64_SP,
                        toff + (int64_t)(8u * j));
          }
          gi += info.arm_gprs;
        } else {
          gi = 8u;
          for (uint8_t j = 0u; j < info.arm_gprs; j++) {
            emit_ld_off(cg, A64_X9, A64_SP, toff + (int64_t)(8u * j));
            emit_st_off(cg, A64_X9, A64_SP, (int64_t)stack_off);
            stack_off += 8u;
          }
        }
      } else {
        if (gi < 8u) {
          emit_addr_off(cg, k_arg_reg[gi], A64_SP, toff);
          gi++;
        } else {
          gi = 8u;
          emit_addr_off(cg, A64_X9, A64_SP, toff);
          emit_st_off(cg, A64_X9, A64_SP, (int64_t)stack_off);
          stack_off += 8u;
        }
      }
    } else if (pt == LIR_T_F64) {
      if (fpi < 8u) {
        load(ctx, k, A64_X9);
        e_fmov_d_from_x(cg, (A64DReg)fpi, A64_X9);
        fpi++;
      } else {
        fpi = 8u;
        load(ctx, k, A64_X9);
        emit_st_off(cg, A64_X9, A64_SP, (int64_t)stack_off);
        stack_off += 8u;
      }
    } else {
      if (gi < 8u) {
        load(ctx, k, k_arg_reg[gi]);
        gi++;
      } else {
        gi = 8u;
        load(ctx, k, A64_X9);
        emit_st_off(cg, A64_X9, A64_SP, (int64_t)stack_off);
        stack_off += 8u;
      }
    }
    lang_ext_abi_info_free(&info);
  }
  char name[160];
  fn_symbol_name(mod, fi, name, sizeof(name));
  e_bl_symbol(cg, name);
  if (ret_agg) {
    if (ret_info.arm_kind == EXT_ARM_HFA) {
      for (uint8_t j = 0u; j < ret_info.hfa_count; j++) {
        e_fmov_x_from_d(cg, A64_X9, (A64DReg)j);
        emit_st_off(cg, A64_X9, A64_SP, (int64_t)(rtemp + 8u * j));
      }
    } else if (ret_info.arm_kind == EXT_ARM_REG) {
      emit_st_off(cg, A64_X0, A64_SP, (int64_t)rtemp);
      if (ret_info.arm_gprs == 2u) {
        emit_st_off(cg, A64_X1, A64_SP, (int64_t)(rtemp + 8u));
      }
    }
    arm64_ext_copy_in(cg, &ret_info, (int64_t)rtemp, (int64_t)nbase);
  }
  emit_adjust_sp(cg, scratch, 0);
  lang_ext_abi_info_free(&ret_info);
}

static void emit_user_call(FnGen *g, const LangIrInstr *in, size_t d) {
  Cg *cg = g->cg;
  const LangIrFunction *callee = &g->mod->funcs[in->a];
  size_t n = callee->n_params;
  size_t base = d - n;
  if (arm64_ext_call_needs_marshal(g->mod, callee)) {
    ExtArmCallCtx ac;
    ac.g = g;
    ac.base = base;
    ac.shift = 0u;
    arm64_ext_call_core(g, g->mod, in->a, n, &ac, arm64_load_frame_arg);
  } else {
    size_t gi = 0;
    size_t fi = 0;
    size_t spill = 0;
    int spilled = 0;
    for (size_t k = 0; k < n; k++) {
      uint32_t pt = callee->param_types != NULL ? callee->param_types[k]
                                                 : LIR_T_I64;
      if (!spilled && arm64_param_is_fp(pt)) {
        if (fi < 8u) {
          emit_load_d_stack(g, base + k, (A64DReg)fi);
          fi++;
          continue;
        }
        spilled = 1;
      } else if (!spilled) {
        if (gi < 8u) {
          emit_load_stack(g, base + k, k_arg_reg[gi]);
          gi++;
          continue;
        }
        spilled = 1;
      }
      emit_load_stack(g, base + k, A64_X9);
      emit_st_off(cg, A64_X9, A64_SP, (int64_t)(8u * spill));
      spill++;
    }
    char name[160];
    fn_symbol_name(g->mod, in->a, name, sizeof(name));
    e_bl_symbol(cg, name);
  }
  if (callee->ret_type != LIR_T_VOID) {
    if (callee->ret_type == LIR_T_F64) {
      e_fmov_x_from_d(cg, A64_X0, A64_D0);
    }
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

static void emit_indirect_call(FnGen *g, const LangIrInstr *in, size_t d) {
  Cg *cg = g->cg;
  const LangIrType *ft = &g->mod->types[in->a];
  size_t n = (size_t)in->b;
  size_t base = d - (n + 1u);
  size_t gi = 0;
  size_t fi = 0;
  size_t spill = 0;
  int spilled = 0;
  for (size_t k = 0; k < n; k++) {
    uint32_t pt = ft->fn_params[k];
    if (!spilled && arm64_param_is_fp(pt)) {
      if (fi < 8u) {
        emit_load_d_stack(g, base + 1u + k, (A64DReg)fi);
        fi++;
        continue;
      }
      spilled = 1;
    } else if (!spilled) {
      if (gi < 8u) {
        emit_load_stack(g, base + 1u + k, k_arg_reg[gi]);
        gi++;
        continue;
      }
      spilled = 1;
    }
    emit_load_stack(g, base + 1u + k, A64_X9);
    emit_st_off(cg, A64_X9, A64_SP, (int64_t)(8u * spill));
    spill++;
  }
  emit_load_stack(g, base, A64_X16);
  TRY(cg, a64_blr(cg->code, A64_X16));
  if (ft->fn_ret != LIR_T_VOID) {
    if (ft->fn_ret == LIR_T_F64) {
      e_fmov_x_from_d(cg, A64_X0, A64_D0);
    }
    emit_store_stack(g, base, A64_X0);
  }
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
      e_bl_symbol(cg, cg->shared_runtime ? "lang_rt_print_i32"
                                         : "__lang_rt_print_i32");
      break;
    case LIR_B_PRINT_I64:
      emit_load_stack(g, base, A64_X0);
      e_bl_symbol(cg, cg->shared_runtime ? "lang_rt_print_i64"
                                         : "__lang_rt_print_i64");
      break;
    case LIR_B_PRINT_U32:
      emit_load_stack(g, base, A64_X0);
      e_bl_symbol(cg, cg->shared_runtime ? "lang_rt_print_u32"
                                         : "__lang_rt_print_u32");
      break;
    case LIR_B_PRINT_U64:
      emit_load_stack(g, base, A64_X0);
      e_bl_symbol(cg, cg->shared_runtime ? "lang_rt_print_u64"
                                         : "__lang_rt_print_u64");
      break;
    case LIR_B_PRINT_BOOL:
      emit_load_stack(g, base, A64_X0);
      e_bl_symbol(cg, cg->shared_runtime ? "lang_rt_print_bool"
                                         : "__lang_rt_print_bool");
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
      if (arm_proof_elide(cg, in, LANG_IR_PROOF_ASSERT_TRUE)) {
        break;
      }
      if (cg->shared_runtime) {
        emit_load_stack(g, base, A64_X0);
        e_bl_symbol(cg, "lang_rt_assert");
      } else {
        emit_load_stack(g, base, A64_X9);
        e_cmp_imm(cg, A64_X9, 0u, 0u);
        emit_trap_if(cg, A64_COND_EQ, cg->trap_assert);
      }
      break;
    case LIR_B_CONTRACT:
      if (arm_proof_elide(cg, in, LANG_IR_PROOF_CONTRACT_TRUE)) {
        break;
      }
      emit_load_stack(g, base, A64_X9);
      e_cmp_imm(cg, A64_X9, 0u, 0u);
      emit_trap_if(cg, A64_COND_EQ, cg->trap_contract);
      break;
    case LIR_B_STR_LEN:
      emit_load_stack(g, base, A64_X9);
      emit_str_len_call(cg, A64_X9, A64_X0);
      break;
    case LIR_B_STR_CONCAT:
      emit_load_stack(g, base, A64_X0);
      emit_load_stack(g, base + 1u, A64_X1);
      e_bl_symbol(cg, "__lang_rt_str_concat");
      break;
    default: {
      const char *sym = lang_ir_os_builtin_symbol(b);
      if (sym != NULL) {
        if (argc > 0u) {
          emit_load_stack(g, base, A64_X0);
        }
        if (argc > 1u) {
          emit_load_stack(g, base + 1u, A64_X1);
        }
        e_bl_symbol(cg, sym);
        break;
      }
      cg_fail(cg, "unsupported builtin in direct arm64 backend");
      break;
    }
  }
  if (lang_ir_builtin_ret_type(b) != LIR_T_VOID) {
    emit_store_stack(g, base, A64_X0);
  }
}

static void emit_bounds_imm(Cg *cg, A64Reg idx, uint64_t len,
                            A64Label trap) {
  if (cg->shared_runtime) {
    /* lang_rt_bounds(index, len) traps R0001 and preserves x0/x1, so the
     * caller's index register stays live. */
    e_mov_reg(cg, A64_X0, idx);
    e_mov_imm(cg, A64_X1, len);
    e_bl_symbol(cg, "lang_rt_bounds");
    return;
  }
  e_mov_imm(cg, A64_X16, len);
  e_cmp_reg(cg, idx, A64_X16);
  emit_trap_if(cg, A64_COND_CS, trap);
}

static int build_lex_blocks(const LangIrFunction *fn,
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
  /* Locals whose suffix-union live ranges are identical share one lexical
   * block instead of each producing a singleton block, keeping the nesting
   * tree compact while preserving parent/child range containment. */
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
    DwarfVarInfo *vars =
        (DwarfVarInfo *)calloc(nv, sizeof(DwarfVarInfo));
    if (node == NULL || vars == NULL) {
      free(node);
      free(vars);
      free_lex_blocks(child, 1u);
      free(lo);
      free(hi);
      free(suf_lo);
      free(suf_hi);
      return -1;
    }
    for (size_t v = 0u; v < nv; v++) {
      vars[v] = locals[first + v];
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
static void emit_frame_push(Cg *cg, size_t fi) {
  if (cg->failed || !cg->shadow_enabled) {
    return;
  }
  char nm[64];
  (void)snprintf(nm, sizeof(nm), "__lang_frame_%zu", fi);
  e_adrp_add_symbol(cg, A64_X0, nm);
  e_bl_symbol(cg, cg->shared_runtime ? "lang_rt_frame_push"
                                     : "__lang_frame_push");
}

static void emit_frame_pop(Cg *cg) {
  if (cg->failed || !cg->shadow_enabled) {
    return;
  }
  e_bl_symbol(cg, cg->shared_runtime ? "lang_rt_frame_pop"
                                     : "__lang_frame_pop");
}

/* Native tail-position direct call lowering.  Pop the shadow frame first
 * (the runtime call may clobber scratch registers), load register arguments
 * from the frame, then restore x29/x30 plus SP and branch to the callee
 * without touching x30, so the callee returns to our caller. */
static void emit_tail_user_call(FnGen *g, const LangIrInstr *in, size_t d) {
  Cg *cg = g->cg;
  const LangIrFunction *callee = &g->mod->funcs[in->a];
  size_t n = callee->n_params;
  size_t base = d - n;
  emit_frame_pop(cg);
  size_t gi = 0u;
  size_t fpi = 0u;
  for (size_t k = 0u; k < n; k++) {
    uint32_t pt = callee->param_types != NULL ? callee->param_types[k]
                                               : LIR_T_I64;
    if (pt == LIR_T_F64) {
      emit_load_stack(g, base + k, A64_X9);
      e_fmov_d_from_x(cg, (A64DReg)fpi, A64_X9);
      fpi++;
    } else {
      emit_load_stack(g, base + k, k_arg_reg[gi]);
      gi++;
    }
  }
  char name[160];
  fn_symbol_name(g->mod, in->a, name, sizeof(name));
  emit_adjust_sp(cg, g->framesize, 0);
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_b_symbol(cg, name);
  cg->tail_calls_native++;
}

/* ---------------------------------------------------------------------- */
/* Safe NEON packed loop vectorization (direct AArch64 backend)           */
/* ---------------------------------------------------------------------- */

#define VEC_VREG_ZERO 31
#define VEC_VREG_TRAP 24

#define VEC_TRY_RET(cg, expr, ret)                                           \
  do {                                                                       \
    int vec_rc_ = (expr);                                                    \
    if (vec_rc_ != A64_OK) {                                                 \
      cg_a64_fail((cg), #expr, vec_rc_);                                     \
      return (ret);                                                          \
    }                                                                        \
  } while (0)

static void arm_vec_const(Cg *cg, int vreg, uint64_t bits) {
  e_mov_imm(cg, A64_X9, bits);
  TRY(cg, a64_fmov_d_from_x(cg->code, (A64DReg)vreg, A64_X9));
  TRY(cg, a64_neon_dup_d0_2d(cg->code, (A64VReg)vreg, (A64VReg)vreg));
}

static void arm_vec_canon(Cg *cg, int vreg, uint32_t type) {
  if (type == LIR_T_I32) {
    TRY(cg, a64_neon_shl_2d(cg->code, (A64VReg)vreg, (A64VReg)vreg, 32u));
    TRY(cg, a64_neon_sshr_2d(cg->code, (A64VReg)vreg, (A64VReg)vreg, 32u));
  } else if (type == LIR_T_U32) {
    TRY(cg, a64_neon_shl_2d(cg->code, (A64VReg)vreg, (A64VReg)vreg, 32u));
    TRY(cg, a64_neon_ushr_2d(cg->code, (A64VReg)vreg, (A64VReg)vreg, 32u));
  }
}

/* Trap R0002 when either 64-bit lane of `vflag` has any nonzero bit. */
static void arm_vec_trap_if_nonzero(Cg *cg, int vflag, A64Label trap) {
  int tmp = VEC_VREG_TRAP;
  TRY(cg, a64_neon_cmeq_2d(cg->code, (A64VReg)tmp, (A64VReg)vflag,
                           (A64VReg)VEC_VREG_ZERO));
  TRY(cg, a64_neon_addp_2d(cg->code, (A64VReg)tmp, (A64VReg)tmp,
                           (A64VReg)tmp));
  TRY(cg, a64_fmov_x_from_d(cg->code, A64_X14, (A64DReg)tmp));
  e_mov_imm(cg, A64_X15, UINT64_MAX - 1u);
  e_cmp_reg(cg, A64_X14, A64_X15);
  emit_trap_if(cg, A64_COND_NE, trap);
}

static void arm_scalar_canon(Cg *cg, uint32_t type, A64Reg reg) {
  if (type == LIR_T_I32) {
    emit_sext32(cg, reg, reg);
  } else if (type == LIR_T_U32) {
    emit_zext32(cg, reg, reg);
  }
}

static int arm_vec_int_leaf(FnGen *g, const VecLoopMatch *m,
                            const VecExprNode *n, int vreg) {
  Cg *cg = g->cg;
  if (n->is_const) {
    arm_vec_const(cg, vreg, n->bits);
    return 1;
  }
  int si = vec_src_reg_index(m, n->arr_local);
  if (si < 0) {
    cg_fail(cg, "vector expression source missing");
    return 0;
  }
  VEC_TRY_RET(cg, a64_ldr_q_imm(cg->code, (A64VReg)vreg, (A64Reg)si, 0u), 0);
  return 1;
}

static int arm_scalar_int_leaf(FnGen *g, const VecLoopMatch *m,
                               const VecExprNode *n, A64Reg dst) {
  Cg *cg = g->cg;
  if (n->is_const) {
    e_mov_imm(cg, dst, n->bits);
    return 1;
  }
  int si = vec_src_reg_index(m, n->arr_local);
  if (si < 0) {
    cg_fail(cg, "vector expression source missing");
    return 0;
  }
  VEC_TRY_RET(cg, a64_ldr_imm(cg->code, dst, (A64Reg)si, 0u), 0);
  return 1;
}

static int arm_scalar_int_expr(FnGen *g, const VecLoopMatch *m, int idx,
                               int slot) {
  Cg *cg = g->cg;
  const VecExprNode *n = &m->nodes[idx];
  uint32_t t = m->elem_type;
  int is64 = t == LIR_T_I64 || t == LIR_T_U64;
  int is_signed = t == LIR_T_I32 || t == LIR_T_I64;
  if (n->left < 0) {
    return arm_scalar_int_leaf(g, m, n, A64_X5);
  }
  if (n->right < 0) {
    const VecExprNode *child = &m->nodes[n->left];
    if (child->left < 0) {
      if (!arm_scalar_int_leaf(g, m, child, A64_X5)) {
        return 0;
      }
    } else if (!arm_scalar_int_expr(g, m, n->left, slot)) {
      return 0;
    }
    if (n->op == LIR_BITNOT) {
      e_not(cg, A64_X5, A64_X5);
      arm_scalar_canon(cg, t, A64_X5);
      return 1;
    }
    if (n->op != LIR_NEG) {
      return 0;
    }
    if (is_signed) {
      if (is64) {
        e_mov_imm(cg, A64_X14, UINT64_C(0x8000000000000000));
        e_cmp_reg(cg, A64_X5, A64_X14);
        emit_trap_if(cg, A64_COND_EQ, cg->trap_r0002);
        e_neg(cg, A64_X5, A64_X5);
      } else {
        e_neg(cg, A64_X5, A64_X5);
        emit_sext32(cg, A64_X14, A64_X5);
        e_cmp_reg(cg, A64_X14, A64_X5);
        emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
        e_mov_reg(cg, A64_X5, A64_X14);
      }
    } else {
      e_neg(cg, A64_X5, A64_X5);
      arm_scalar_canon(cg, t, A64_X5);
    }
    return 1;
  }
  int is_shift = n->op == LIR_SHL || n->op == LIR_SHR;
  unsigned sh = (unsigned)(n->bits & 63u);
  const VecExprNode *ln = &m->nodes[n->left];
  const VecExprNode *rr = &m->nodes[n->right];
  int l_inner = ln->left >= 0;
  int r_inner = !is_shift && rr->left >= 0;
  if (l_inner && r_inner && slot >= VEC_SAVE_SLOTS) {
    return 0;
  }
  if (l_inner) {
    if (!arm_scalar_int_expr(g, m, n->left, slot)) {
      return 0;
    }
    if (r_inner) {
      e_mov_reg(cg, (A64Reg)(6 + slot), A64_X5);
    }
  } else if (!arm_scalar_int_leaf(g, m, ln, A64_X5)) {
    return 0;
  }
  if (is_shift) {
    if (sh != 0u) {
      if (n->op == LIR_SHL) {
        e_lsl_imm(cg, A64_X5, A64_X5, sh);
      } else if (is_signed) {
        e_asr_imm(cg, A64_X5, A64_X5, sh);
      } else {
        e_lsr_imm(cg, A64_X5, A64_X5, sh);
      }
    }
    arm_scalar_canon(cg, t, A64_X5);
    return 1;
  }
  if (r_inner) {
    if (!arm_scalar_int_expr(g, m, n->right, l_inner ? slot + 1 : slot)) {
      return 0;
    }
    e_mov_reg(cg, A64_X14, A64_X5);
    if (l_inner) {
      e_mov_reg(cg, A64_X5, (A64Reg)(6 + slot));
    }
  } else if (!arm_scalar_int_leaf(g, m, rr, A64_X14)) {
    return 0;
  }
  switch (n->op) {
    case LIR_ADD:
    case LIR_SUB:
      if (n->op == LIR_ADD) {
        e_add_reg(cg, A64_X15, A64_X5, A64_X14);
      } else {
        e_sub_reg(cg, A64_X15, A64_X5, A64_X14);
      }
      if (is_signed) {
        if (is64) {
          if (n->op == LIR_ADD) {
            e_eor_reg(cg, A64_X12, A64_X5, A64_X15);
            e_eor_reg(cg, A64_X13, A64_X14, A64_X15);
          } else {
            e_eor_reg(cg, A64_X12, A64_X5, A64_X14);
            e_eor_reg(cg, A64_X13, A64_X5, A64_X15);
          }
          e_and_reg(cg, A64_X12, A64_X12, A64_X13);
          e_cmp_imm(cg, A64_X12, 0u, 0u);
          emit_trap_if(cg, A64_COND_MI, cg->trap_r0002);
          e_mov_reg(cg, A64_X5, A64_X15);
        } else {
          emit_sext32(cg, A64_X12, A64_X15);
          e_cmp_reg(cg, A64_X12, A64_X15);
          emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
          e_mov_reg(cg, A64_X5, A64_X12);
        }
      } else {
        e_mov_reg(cg, A64_X5, A64_X15);
        arm_scalar_canon(cg, t, A64_X5);
      }
      return 1;
    case LIR_MUL:
      e_mul(cg, A64_X15, A64_X5, A64_X14);
      if (t == LIR_T_U32) {
        e_mov_reg(cg, A64_X5, A64_X15);
        arm_scalar_canon(cg, t, A64_X5);
      } else if (t == LIR_T_I32) {
        emit_sext32(cg, A64_X12, A64_X15);
        e_cmp_reg(cg, A64_X12, A64_X15);
        emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
        e_mov_reg(cg, A64_X5, A64_X12);
      } else if (t == LIR_T_U64) {
        e_mov_reg(cg, A64_X5, A64_X15);
      } else {
        A64Label skip = cg_new_label(cg);
        A64Label do_div = cg_new_label(cg);
        if (cg->failed) {
          return 0;
        }
        e_cmp_imm(cg, A64_X5, 0u, 0u);
        e_b_cond(cg, A64_COND_EQ, skip);
        e_mov_imm(cg, A64_X12, UINT64_MAX);
        e_cmp_reg(cg, A64_X5, A64_X12);
        e_b_cond(cg, A64_COND_NE, do_div);
        e_mov_imm(cg, A64_X12, UINT64_C(0x8000000000000000));
        e_cmp_reg(cg, A64_X14, A64_X12);
        emit_trap_if(cg, A64_COND_EQ, cg->trap_r0002);
        bind_label(cg, do_div);
        e_sdiv(cg, A64_X12, A64_X15, A64_X5);
        e_cmp_reg(cg, A64_X12, A64_X14);
        emit_trap_if(cg, A64_COND_NE, cg->trap_r0002);
        bind_label(cg, skip);
        e_mov_reg(cg, A64_X5, A64_X15);
      }
      return 1;
    case LIR_BITAND:
      e_and_reg(cg, A64_X5, A64_X5, A64_X14);
      arm_scalar_canon(cg, t, A64_X5);
      return 1;
    case LIR_BITOR:
      e_orr_reg(cg, A64_X5, A64_X5, A64_X14);
      arm_scalar_canon(cg, t, A64_X5);
      return 1;
    case LIR_BITXOR:
      e_eor_reg(cg, A64_X5, A64_X5, A64_X14);
      arm_scalar_canon(cg, t, A64_X5);
      return 1;
    default:
      return 0;
  }
}

static int arm_scalar_fp_expr(FnGen *g, const VecLoopMatch *m, int idx,
                              int *next_d) {
  Cg *cg = g->cg;
  const VecExprNode *n = &m->nodes[idx];
  if (n->left < 0) {
    if (*next_d >= VEC_MAX_XMM) {
      cg_fail(cg, "vector expression exceeded FP register budget");
      return -1;
    }
    int r = (*next_d)++;
    if (n->is_const) {
      e_mov_imm(cg, A64_X14, n->bits);
      VEC_TRY_RET(cg, a64_fmov_d_from_x(cg->code, (A64DReg)r, A64_X14), -1);
    } else {
      int si = vec_src_reg_index(m, n->arr_local);
      if (si < 0) {
        cg_fail(cg, "vector expression source missing");
        return -1;
      }
      VEC_TRY_RET(cg, a64_ldr_d_imm(cg->code, (A64DReg)r, (A64Reg)si, 0u),
                  -1);
    }
    return r;
  }
  int l = arm_scalar_fp_expr(g, m, n->left, next_d);
  if (l < 0) {
    return -1;
  }
  if (n->right < 0) {
    if (n->op != LIR_NEG) {
      return -1;
    }
    e_fneg(cg, (A64DReg)l, (A64DReg)l);
    *next_d = l + 1;
    return l;
  }
  int r2 = arm_scalar_fp_expr(g, m, n->right, next_d);
  if (r2 < 0) {
    return -1;
  }
  switch (n->op) {
    case LIR_ADD:
      e_fadd(cg, (A64DReg)l, (A64DReg)l, (A64DReg)r2);
      break;
    case LIR_SUB:
      e_fsub(cg, (A64DReg)l, (A64DReg)l, (A64DReg)r2);
      break;
    case LIR_MUL:
      e_fmul(cg, (A64DReg)l, (A64DReg)l, (A64DReg)r2);
      break;
    default:
      e_fdiv(cg, (A64DReg)l, (A64DReg)l, (A64DReg)r2);
      break;
  }
  *next_d = l + 1;
  return l;
}

static int arm_vec_fp_expr(FnGen *g, const VecLoopMatch *m, int idx,
                           int scalar, int *next_v) {
  Cg *cg = g->cg;
  const VecExprNode *n = &m->nodes[idx];
  if (n->left < 0) {
    if (*next_v >= VEC_MAX_XMM) {
      cg_fail(cg, "vector expression exceeded vector register budget");
      return -1;
    }
    int r = (*next_v)++;
    if (n->is_const) {
      e_mov_imm(cg, A64_X9, n->bits);
      VEC_TRY_RET(cg, a64_fmov_d_from_x(cg->code, (A64DReg)r, A64_X9), -1);
      if (!scalar) {
        VEC_TRY_RET(cg,
                    a64_neon_dup_d0_2d(cg->code, (A64VReg)r, (A64VReg)r), -1);
      }
    } else {
      int si = vec_src_reg_index(m, n->arr_local);
      if (si < 0) {
        cg_fail(cg, "vector expression source missing");
        return -1;
      }
      if (scalar) {
        VEC_TRY_RET(cg, a64_ldr_d_imm(cg->code, (A64DReg)r, (A64Reg)si, 0u),
                    -1);
      } else {
        VEC_TRY_RET(cg, a64_ldr_q_imm(cg->code, (A64VReg)r, (A64Reg)si, 0u),
                    -1);
      }
    }
    return r;
  }
  int l = arm_vec_fp_expr(g, m, n->left, scalar, next_v);
  if (l < 0) {
    return -1;
  }
  if (n->right < 0) {
    if (n->op != LIR_NEG) {
      return -1;
    }
    if (scalar) {
      e_fneg(cg, (A64DReg)l, (A64DReg)l);
    } else {
      VEC_TRY_RET(cg, a64_neon_fneg_2d(cg->code, (A64VReg)l, (A64VReg)l), -1);
    }
    *next_v = l + 1;
    return l;
  }
  int r2 = arm_vec_fp_expr(g, m, n->right, scalar, next_v);
  if (r2 < 0) {
    return -1;
  }
  if (scalar) {
    switch (n->op) {
      case LIR_ADD:
        e_fadd(cg, (A64DReg)l, (A64DReg)l, (A64DReg)r2);
        break;
      case LIR_SUB:
        e_fsub(cg, (A64DReg)l, (A64DReg)l, (A64DReg)r2);
        break;
      case LIR_MUL:
        e_fmul(cg, (A64DReg)l, (A64DReg)l, (A64DReg)r2);
        break;
      default:
        e_fdiv(cg, (A64DReg)l, (A64DReg)l, (A64DReg)r2);
        break;
    }
  } else {
    switch (n->op) {
      case LIR_ADD:
        VEC_TRY_RET(cg, a64_neon_fadd_2d(cg->code, (A64VReg)l, (A64VReg)l,
                                         (A64VReg)r2), -1);
        break;
      case LIR_SUB:
        VEC_TRY_RET(cg, a64_neon_fsub_2d(cg->code, (A64VReg)l, (A64VReg)l,
                                         (A64VReg)r2), -1);
        break;
      case LIR_MUL:
        VEC_TRY_RET(cg, a64_neon_fmul_2d(cg->code, (A64VReg)l, (A64VReg)l,
                                         (A64VReg)r2), -1);
        break;
      default:
        VEC_TRY_RET(cg, a64_neon_fdiv_2d(cg->code, (A64VReg)l, (A64VReg)l,
                                         (A64VReg)r2), -1);
        break;
    }
  }
  *next_v = l + 1;
  return l;
}

/* Evaluate an integer expression tree into vector v0 (packed) or scalar X5
 * (tail), preserving every signed-overflow trap exactly like scalar code. */
static int arm_vec_int_expr(FnGen *g, const VecLoopMatch *m, int idx,
                            int scalar, int slot) {
  Cg *cg = g->cg;
  const VecExprNode *rn = &m->nodes[idx];
  uint32_t t = m->elem_type;
  if (scalar) {
    return arm_scalar_int_expr(g, m, idx, slot);
  }
  if (rn->left < 0 || !vec_int_op_supported(t, rn->op)) {
    return 0;
  }
  if (rn->right < 0) {
    if (rn->op != LIR_NEG && rn->op != LIR_BITNOT) {
      return 0;
    }
    const VecExprNode *child = &m->nodes[rn->left];
    if (child->left < 0) {
      if (!arm_vec_int_leaf(g, m, child, 0)) {
        return 0;
      }
    } else if (!arm_vec_int_expr(g, m, rn->left, 0, slot)) {
      return 0;
    }
    if (rn->op == LIR_BITNOT) {
      VEC_TRY_RET(cg, a64_neon_not_16b(cg->code, (A64VReg)0, (A64VReg)0), 0);
      arm_vec_canon(cg, 0, t);
      return 1;
    }
    if (t == LIR_T_I32 || t == LIR_T_I64) {
      if (t == LIR_T_I64) {
        VEC_TRY_RET(cg, a64_neon_mov_16b(cg->code, (A64VReg)2, (A64VReg)0),
                    0);
        VEC_TRY_RET(cg, a64_neon_neg_2d(cg->code, (A64VReg)0, (A64VReg)0),
                    0);
        VEC_TRY_RET(cg, a64_neon_cmeq_2d(cg->code, (A64VReg)3, (A64VReg)2,
                                         (A64VReg)0), 0);
        VEC_TRY_RET(cg, a64_neon_and_16b(cg->code, (A64VReg)3, (A64VReg)3,
                                         (A64VReg)2), 0);
        arm_vec_trap_if_nonzero(cg, 3, cg->trap_r0002);
      } else {
        VEC_TRY_RET(cg, a64_neon_neg_2d(cg->code, (A64VReg)0, (A64VReg)0),
                    0);
        VEC_TRY_RET(cg, a64_neon_shl_2d(cg->code, (A64VReg)3, (A64VReg)0,
                                        32u), 0);
        VEC_TRY_RET(cg, a64_neon_sshr_2d(cg->code, (A64VReg)3, (A64VReg)3,
                                         32u), 0);
        VEC_TRY_RET(cg, a64_neon_eor_16b(cg->code, (A64VReg)4, (A64VReg)0,
                                         (A64VReg)3), 0);
        arm_vec_trap_if_nonzero(cg, 4, cg->trap_r0002);
        VEC_TRY_RET(cg, a64_neon_mov_16b(cg->code, (A64VReg)0, (A64VReg)3),
                    0);
      }
    } else {
      VEC_TRY_RET(cg, a64_neon_neg_2d(cg->code, (A64VReg)0, (A64VReg)0), 0);
      arm_vec_canon(cg, 0, t);
    }
    return 1;
  }
  const VecExprNode *ln = &m->nodes[rn->left];
  const VecExprNode *rr = &m->nodes[rn->right];
  int is_shift = rn->op == LIR_SHL || rn->op == LIR_SHR;
  unsigned sh = (unsigned)(rn->bits & 63u);
  int l_inner = ln->left >= 0;
  int r_inner = !is_shift && rr->left >= 0;
  if (l_inner && r_inner && slot >= VEC_SAVE_SLOTS) {
    return 0;
  }
  if (l_inner) {
    if (!arm_vec_int_expr(g, m, rn->left, 0, slot)) {
      return 0;
    }
    if (r_inner) {
      VEC_TRY_RET(cg, a64_neon_mov_16b(cg->code,
                                       (A64VReg)(16 + slot), (A64VReg)0), 0);
    } else {
      VEC_TRY_RET(cg, a64_neon_mov_16b(cg->code, (A64VReg)2, (A64VReg)0), 0);
    }
  } else if (!arm_vec_int_leaf(g, m, ln, 2)) {
    return 0;
  }
  if (r_inner) {
    if (!arm_vec_int_expr(g, m, rn->right, 0, l_inner ? slot + 1 : slot)) {
      return 0;
    }
    VEC_TRY_RET(cg, a64_neon_mov_16b(cg->code, (A64VReg)1, (A64VReg)0), 0);
    if (l_inner) {
      VEC_TRY_RET(cg, a64_neon_mov_16b(cg->code, (A64VReg)2,
                                       (A64VReg)(16 + slot)), 0);
    }
  } else if (!is_shift && !arm_vec_int_leaf(g, m, rr, 1)) {
    return 0;
  }
  switch (rn->op) {
    case LIR_ADD:
    case LIR_SUB:
      if (rn->op == LIR_ADD) {
        VEC_TRY_RET(cg, a64_neon_add_2d(cg->code, (A64VReg)0, (A64VReg)2,
                                        (A64VReg)1), 0);
      } else {
        VEC_TRY_RET(cg, a64_neon_sub_2d(cg->code, (A64VReg)0, (A64VReg)2,
                                        (A64VReg)1), 0);
      }
      if (t == LIR_T_I64) {
        if (rn->op == LIR_ADD) {
          VEC_TRY_RET(cg, a64_neon_eor_16b(cg->code, (A64VReg)3, (A64VReg)2,
                                           (A64VReg)0), 0);
          VEC_TRY_RET(cg, a64_neon_eor_16b(cg->code, (A64VReg)4, (A64VReg)1,
                                           (A64VReg)0), 0);
        } else {
          VEC_TRY_RET(cg, a64_neon_eor_16b(cg->code, (A64VReg)3, (A64VReg)2,
                                           (A64VReg)1), 0);
          VEC_TRY_RET(cg, a64_neon_eor_16b(cg->code, (A64VReg)4, (A64VReg)2,
                                           (A64VReg)0), 0);
        }
        VEC_TRY_RET(cg, a64_neon_and_16b(cg->code, (A64VReg)3, (A64VReg)3,
                                         (A64VReg)4), 0);
        VEC_TRY_RET(cg, a64_neon_sshr_2d(cg->code, (A64VReg)3, (A64VReg)3,
                                         63u), 0);
        arm_vec_trap_if_nonzero(cg, 3, cg->trap_r0002);
      } else if (t == LIR_T_I32) {
        VEC_TRY_RET(cg, a64_neon_shl_2d(cg->code, (A64VReg)3, (A64VReg)0,
                                        32u), 0);
        VEC_TRY_RET(cg, a64_neon_sshr_2d(cg->code, (A64VReg)3, (A64VReg)3,
                                         32u), 0);
        VEC_TRY_RET(cg, a64_neon_eor_16b(cg->code, (A64VReg)4, (A64VReg)0,
                                         (A64VReg)3), 0);
        arm_vec_trap_if_nonzero(cg, 4, cg->trap_r0002);
        VEC_TRY_RET(cg, a64_neon_mov_16b(cg->code, (A64VReg)0, (A64VReg)3),
                    0);
      } else if (t == LIR_T_U32) {
        arm_vec_canon(cg, 0, t);
      }
      break;
    case LIR_MUL:
      if (t == LIR_T_U32) {
        VEC_TRY_RET(cg, a64_neon_mul_4s(cg->code, (A64VReg)0, (A64VReg)2,
                                        (A64VReg)1), 0);
      } else if (t == LIR_T_I32) {
        VEC_TRY_RET(cg, a64_neon_uzp1_4s(cg->code, (A64VReg)3, (A64VReg)2,
                                         (A64VReg)2), 0);
        VEC_TRY_RET(cg, a64_neon_uzp1_4s(cg->code, (A64VReg)4, (A64VReg)1,
                                         (A64VReg)1), 0);
        VEC_TRY_RET(cg, a64_neon_smull_2d_2s(cg->code, (A64VReg)0,
                                             (A64VReg)3, (A64VReg)4), 0);
        VEC_TRY_RET(cg, a64_neon_shl_2d(cg->code, (A64VReg)3, (A64VReg)0,
                                        32u), 0);
        VEC_TRY_RET(cg, a64_neon_sshr_2d(cg->code, (A64VReg)3, (A64VReg)3,
                                         32u), 0);
        VEC_TRY_RET(cg, a64_neon_eor_16b(cg->code, (A64VReg)4, (A64VReg)0,
                                         (A64VReg)3), 0);
        arm_vec_trap_if_nonzero(cg, 4, cg->trap_r0002);
        VEC_TRY_RET(cg, a64_neon_mov_16b(cg->code, (A64VReg)0, (A64VReg)3),
                    0);
      } else {
        /* 64-bit multiply from four exact 32x32->64 partial products. */
        VEC_TRY_RET(cg, a64_neon_uzp1_4s(cg->code, (A64VReg)3, (A64VReg)2,
                                         (A64VReg)2), 0); /* a_lo */
        VEC_TRY_RET(cg, a64_neon_uzp2_4s(cg->code, (A64VReg)4, (A64VReg)2,
                                         (A64VReg)2), 0); /* a_hi */
        VEC_TRY_RET(cg, a64_neon_uzp1_4s(cg->code, (A64VReg)5, (A64VReg)1,
                                         (A64VReg)1), 0); /* b_lo */
        VEC_TRY_RET(cg, a64_neon_uzp2_4s(cg->code, (A64VReg)6, (A64VReg)1,
                                         (A64VReg)1), 0); /* b_hi */
        VEC_TRY_RET(cg, a64_neon_umull_2d_2s(cg->code, (A64VReg)7,
                                             (A64VReg)3, (A64VReg)5), 0);
        VEC_TRY_RET(cg, a64_neon_umull_2d_2s(cg->code, (A64VReg)8,
                                             (A64VReg)4, (A64VReg)5), 0);
        VEC_TRY_RET(cg, a64_neon_umull_2d_2s(cg->code, (A64VReg)9,
                                             (A64VReg)3, (A64VReg)6), 0);
        VEC_TRY_RET(cg, a64_neon_umull_2d_2s(cg->code, (A64VReg)10,
                                             (A64VReg)4, (A64VReg)6), 0);
        VEC_TRY_RET(cg, a64_neon_ushr_2d(cg->code, (A64VReg)11, (A64VReg)7,
                                         32u), 0);
        VEC_TRY_RET(cg, a64_neon_add_2d(cg->code, (A64VReg)8, (A64VReg)8,
                                        (A64VReg)11), 0); /* t1 */
        VEC_TRY_RET(cg, a64_neon_shl_2d(cg->code, (A64VReg)12, (A64VReg)8,
                                        32u), 0);
        VEC_TRY_RET(cg, a64_neon_ushr_2d(cg->code, (A64VReg)12, (A64VReg)12,
                                         32u), 0);
        VEC_TRY_RET(cg, a64_neon_add_2d(cg->code, (A64VReg)9, (A64VReg)9,
                                        (A64VReg)12), 0); /* t2 */
        VEC_TRY_RET(cg, a64_neon_ushr_2d(cg->code, (A64VReg)11, (A64VReg)8,
                                         32u), 0);
        VEC_TRY_RET(cg, a64_neon_add_2d(cg->code, (A64VReg)10, (A64VReg)10,
                                        (A64VReg)11), 0);
        VEC_TRY_RET(cg, a64_neon_ushr_2d(cg->code, (A64VReg)11, (A64VReg)9,
                                         32u), 0);
        VEC_TRY_RET(cg, a64_neon_add_2d(cg->code, (A64VReg)10, (A64VReg)10,
                                        (A64VReg)11), 0); /* hi */
        VEC_TRY_RET(cg, a64_neon_shl_2d(cg->code, (A64VReg)11, (A64VReg)9,
                                        32u), 0);
        VEC_TRY_RET(cg, a64_neon_shl_2d(cg->code, (A64VReg)12, (A64VReg)7,
                                        32u), 0);
        VEC_TRY_RET(cg, a64_neon_ushr_2d(cg->code, (A64VReg)12, (A64VReg)12,
                                         32u), 0);
        VEC_TRY_RET(cg, a64_neon_orr_16b(cg->code, (A64VReg)0, (A64VReg)11,
                                         (A64VReg)12), 0); /* lo */
        if (t == LIR_T_I64) {
          VEC_TRY_RET(cg, a64_neon_sshr_2d(cg->code, (A64VReg)11,
                                           (A64VReg)2, 63u), 0);
          VEC_TRY_RET(cg, a64_neon_and_16b(cg->code, (A64VReg)12,
                                           (A64VReg)11, (A64VReg)1), 0);
          VEC_TRY_RET(cg, a64_neon_sub_2d(cg->code, (A64VReg)10,
                                          (A64VReg)10, (A64VReg)12), 0);
          VEC_TRY_RET(cg, a64_neon_sshr_2d(cg->code, (A64VReg)11,
                                           (A64VReg)1, 63u), 0);
          VEC_TRY_RET(cg, a64_neon_and_16b(cg->code, (A64VReg)12,
                                           (A64VReg)11, (A64VReg)2), 0);
          VEC_TRY_RET(cg, a64_neon_sub_2d(cg->code, (A64VReg)10,
                                          (A64VReg)10, (A64VReg)12), 0);
          VEC_TRY_RET(cg, a64_neon_sshr_2d(cg->code, (A64VReg)13,
                                           (A64VReg)0, 63u), 0);
          VEC_TRY_RET(cg, a64_neon_cmeq_2d(cg->code, (A64VReg)14,
                                           (A64VReg)10, (A64VReg)13), 0);
          VEC_TRY_RET(cg, a64_neon_not_16b(cg->code, (A64VReg)15,
                                           (A64VReg)14), 0);
          arm_vec_trap_if_nonzero(cg, 15, cg->trap_r0002);
        }
      }
      break;
    case LIR_BITAND:
      VEC_TRY_RET(cg, a64_neon_and_16b(cg->code, (A64VReg)0, (A64VReg)2,
                                       (A64VReg)1), 0);
      arm_vec_canon(cg, 0, t);
      break;
    case LIR_BITOR:
      VEC_TRY_RET(cg, a64_neon_orr_16b(cg->code, (A64VReg)0, (A64VReg)2,
                                       (A64VReg)1), 0);
      arm_vec_canon(cg, 0, t);
      break;
    case LIR_BITXOR:
      VEC_TRY_RET(cg, a64_neon_eor_16b(cg->code, (A64VReg)0, (A64VReg)2,
                                       (A64VReg)1), 0);
      arm_vec_canon(cg, 0, t);
      break;
    case LIR_SHL:
      if (sh == 0u) {
        VEC_TRY_RET(cg, a64_neon_mov_16b(cg->code, (A64VReg)0, (A64VReg)2),
                    0);
      } else {
        VEC_TRY_RET(cg, a64_neon_shl_2d(cg->code, (A64VReg)0, (A64VReg)2, sh),
                    0);
      }
      arm_vec_canon(cg, 0, t);
      break;
    case LIR_SHR:
      if (sh == 0u) {
        VEC_TRY_RET(cg, a64_neon_mov_16b(cg->code, (A64VReg)0, (A64VReg)2),
                    0);
      } else if (t == LIR_T_I32 || t == LIR_T_I64) {
        VEC_TRY_RET(cg, a64_neon_sshr_2d(cg->code, (A64VReg)0, (A64VReg)2, sh),
                    0);
      } else {
        VEC_TRY_RET(cg, a64_neon_ushr_2d(cg->code, (A64VReg)0, (A64VReg)2, sh),
                    0);
        arm_vec_canon(cg, 0, t);
      }
      break;
    default:
      return 0;
  }
  return 1;
}

static void arm64_vec_scalar_minmax(Cg *cg, const VecLoopMatch *m,
                                    A64Reg dst, A64Reg cand) {
  A64Cond keep = m->reduction_is_max
                     ? (m->reduction_unsigned ? A64_COND_CS : A64_COND_GE)
                     : (m->reduction_unsigned ? A64_COND_LS : A64_COND_LE);
  A64Label skip = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_cmp_reg(cg, dst, cand);
  e_b_cond(cg, keep, skip);
  e_mov_reg(cg, dst, cand);
  bind_label(cg, skip);
}

/* Emit a packed NEON 2x64-bit integer min/max reduction with scalar
 * horizontal combine and scalar tail.  Canonical i32/u32 slots reduce with
 * signed 64-bit compare; u64 uses a sign-bit bias. */
static void arm64_emit_vec_reduction(FnGen *g, const VecLoopMatch *m) {
  Cg *cg = g->cg;
  if (!m->is_reduction || m->count < 2 || m->n_src != 1u) {
    cg_fail(cg, "packed reduction requires at least two elements");
    return;
  }
  int is_u64 = m->elem_type == LIR_T_U64;
  emit_load_local(g, m->accumulator, A64_X8);
  emit_load_local(g, m->array_local, A64_X4);
  TRY(cg, a64_neon_dup_x_2d(cg->code, (A64VReg)0, A64_X8));
  if (is_u64) {
    arm_vec_const(cg, 3, UINT64_C(0x8000000000000000));
    TRY(cg, a64_neon_eor_16b(cg->code, (A64VReg)0, (A64VReg)0,
                             (A64VReg)3));
  }
  int64_t pairs = m->count / 2;
  int64_t tail = m->count % 2;
  e_mov_imm(cg, A64_X7, (uint64_t)pairs);
  A64Label loop = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  bind_label(cg, loop);
  TRY(cg, a64_ldr_q_imm(cg->code, (A64VReg)1, A64_X4, 0u));
  if (is_u64) {
    TRY(cg, a64_neon_eor_16b(cg->code, (A64VReg)1, (A64VReg)1,
                             (A64VReg)3));
  }
  if (m->reduction_is_max) {
    TRY(cg, a64_neon_cmgt_2d(cg->code, (A64VReg)2, (A64VReg)1,
                             (A64VReg)0));
  } else {
    TRY(cg, a64_neon_cmgt_2d(cg->code, (A64VReg)2, (A64VReg)0,
                             (A64VReg)1));
  }
  TRY(cg, a64_neon_not_16b(cg->code, (A64VReg)5, (A64VReg)2));
  TRY(cg, a64_neon_and_16b(cg->code, (A64VReg)5, (A64VReg)0,
                           (A64VReg)5));
  TRY(cg, a64_neon_and_16b(cg->code, (A64VReg)1, (A64VReg)1,
                           (A64VReg)2));
  TRY(cg, a64_neon_orr_16b(cg->code, (A64VReg)0, (A64VReg)5,
                           (A64VReg)1));
  e_add_imm(cg, A64_X4, A64_X4, 16u, 0u);
  e_sub_imm(cg, A64_X7, A64_X7, 1u, 0u);
  e_cbnz(cg, A64_X7, loop);
  if (is_u64) {
    TRY(cg, a64_neon_eor_16b(cg->code, (A64VReg)0, (A64VReg)0,
                             (A64VReg)3));
  }
  TRY(cg, a64_neon_umov_d(cg->code, A64_X8, (A64VReg)0, 0u));
  TRY(cg, a64_neon_umov_d(cg->code, A64_X9, (A64VReg)0, 1u));
  arm64_vec_scalar_minmax(cg, m, A64_X8, A64_X9);
  if (tail > 0) {
    TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X4, 0u));
    arm64_vec_scalar_minmax(cg, m, A64_X8, A64_X9);
  }
  emit_store_local(g, m->accumulator, A64_X8);
  e_mov_imm(cg, A64_X9, (uint64_t)m->count);
  emit_store_local(g, m->iv, A64_X9);
}

static void arm64_emit_vec_loop(FnGen *g, const VecLoopMatch *m) {
  Cg *cg = g->cg;
  uint64_t bytes = 8u * (uint64_t)m->count;
  e_mov_imm(cg, A64_X0, bytes);
  emit_rt_alloc_call(cg);
  e_mov_reg(cg, A64_X5, A64_X0);
  for (size_t k = 0u; k < m->n_src; k++) {
    emit_load_local(g, m->src_locals[k], (A64Reg)k);
  }
  emit_store_local(g, m->out_local, A64_X5);
  e_mov_reg(cg, A64_X4, A64_X5);
  TRY(cg, a64_neon_movi_zero_2d(cg->code, (A64VReg)VEC_VREG_ZERO));
  int64_t pairs = m->pairs;
  if (pairs <= 0) {
    cg_fail(cg, "vector loop with zero pairs");
    return;
  }
  e_mov_imm(cg, A64_X7, (uint64_t)pairs);
  A64Label loop = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  bind_label(cg, loop);
  if (m->is_copy) {
    const VecExprNode *leaf = &m->nodes[m->root];
    int si = vec_src_reg_index(m, leaf->arr_local);
    if (si < 0) {
      cg_fail(cg, "vector copy source missing");
      return;
    }
    TRY(cg, a64_ldr_q_imm(cg->code, (A64VReg)0, (A64Reg)si, 0u));
  } else if (m->is_const_store) {
    arm_vec_const(cg, 0, m->nodes[m->root].bits);
  } else if (m->elem_type == LIR_T_F64) {
    int next_v = 0;
    int r = arm_vec_fp_expr(g, m, m->root, 0, &next_v);
    if (r != 0) {
      cg_fail(cg, "vector f64 root did not land in v0");
      return;
    }
  } else if (!arm_vec_int_expr(g, m, m->root, 0, 0)) {
    cg_fail(cg, "vector integer expression emission failed");
    return;
  }
  TRY(cg, a64_str_q_imm(cg->code, (A64VReg)0, A64_X4, 0u));
  e_add_imm(cg, A64_X4, A64_X4, 16u, 0u);
  for (size_t k = 0u; k < m->n_src; k++) {
    e_add_imm(cg, (A64Reg)k, (A64Reg)k, 16u, 0u);
  }
  e_sub_imm(cg, A64_X7, A64_X7, 1u, 0u);
  e_cbnz(cg, A64_X7, loop);
  if (m->tail > 0) {
    if (m->is_copy) {
      const VecExprNode *leaf = &m->nodes[m->root];
      int si = vec_src_reg_index(m, leaf->arr_local);
      if (si < 0) {
        cg_fail(cg, "vector tail source missing");
        return;
      }
      TRY(cg, a64_ldr_imm(cg->code, A64_X5, (A64Reg)si, 0u));
      TRY(cg, a64_str_imm(cg->code, A64_X5, A64_X4, 0u));
    } else if (m->is_const_store) {
      e_mov_imm(cg, A64_X5, m->nodes[m->root].bits);
      TRY(cg, a64_str_imm(cg->code, A64_X5, A64_X4, 0u));
    } else if (m->elem_type == LIR_T_F64) {
      int next_d = 0;
      int r = arm_scalar_fp_expr(g, m, m->root, &next_d);
      if (r < 0) {
        cg_fail(cg, "vector f64 tail emission failed");
        return;
      }
      TRY(cg, a64_str_d_imm(cg->code, (A64DReg)r, A64_X4, 0u));
    } else if (arm_scalar_int_expr(g, m, m->root, 0)) {
      TRY(cg, a64_str_imm(cg->code, A64_X5, A64_X4, 0u));
    } else {
      cg_fail(cg, "vector integer tail emission failed");
      return;
    }
  }
  e_mov_imm(cg, A64_X9, (uint64_t)m->count);
  emit_store_local(g, m->iv, A64_X9);
}

static void emit_function(Cg *cg, const LangIrModule *mod, size_t fi) {
  const LangIrFunction *fn = &mod->funcs[fi];
  FnGen g;
  memset(&g, 0, sizeof(g));
  g.cg = cg;
  g.mod = mod;
  g.fn = fn;
  g.n_locals = fn->n_locals;
  LangIrRangeProof proof;
  memset(&proof, 0, sizeof(proof));
  if (lang_ir_range_proof_compute(mod, fn, &proof) != 0) {
    lang_ir_range_proof_free(&proof);
    cg_fail(cg, "out of memory computing range proofs");
    return;
  }
  cg->proof = &proof;
  cg->proof_fn = fn;
  if (analyze_function(mod, fn, &g.an, cg->issues) != 0) {
    cg_fail(cg, "function analysis failed");
    return;
  }
  g.outbytes = 8u * g.an.max_spill;
  size_t total = g.outbytes + 8u * (fn->n_locals + g.an.max_depth);
  total = (total + 15u) & ~(size_t)15u;
  g.framesize = total;
  size_t *local_low = NULL;
  size_t *local_high = NULL;
  if (fn->n_locals > 0u) {
    local_low = (size_t *)calloc(fn->n_locals, sizeof(size_t));
    local_high = (size_t *)calloc(fn->n_locals, sizeof(size_t));
    if (local_low == NULL || local_high == NULL) {
      free(local_low);
      free(local_high);
      cg_fail(cg, "out of memory recording debug local ranges");
      goto cleanup;
    }
    for (size_t z = 0u; z < fn->n_locals; z++) {
      local_low[z] = SIZE_MAX;
    }
  }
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
  size_t fpi = 0;
  size_t spill = 0;
  int spilled = 0;
  for (size_t k = 0; k < fn->n_params; k++) {
    uint32_t pt = fn->param_types != NULL ? fn->param_types[k] : LIR_T_I64;
    if (!spilled && arm64_param_is_fp(pt)) {
      if (fpi < 8u) {
        e_fmov_x_from_d(cg, A64_X9, (A64DReg)fpi);
        emit_store_local(&g, (uint32_t)k, A64_X9);
        fpi++;
        continue;
      }
      spilled = 1;
    } else if (!spilled) {
      if (gi < 8u) {
        emit_store_local(&g, (uint32_t)k, k_arg_reg[gi]);
        gi++;
        continue;
      }
      spilled = 1;
    }
    emit_ld_off(cg, A64_X9, A64_SP, (int64_t)fn_incoming_off(&g, spill));
    emit_store_local(&g, (uint32_t)k, A64_X9);
    spill++;
  }
  emit_frame_push(cg, fi);
  for (size_t pos = 0; pos < fn->n_instrs && !cg->failed; pos++) {
    size_t d = g.an.depth[pos];
    if (d == SIZE_MAX) {
      continue;
    }
    const LangIrInstr *in = &fn->instrs[pos];
    size_t line_off = a64_code_size(cg->code);
    VecLoopMatch vm;
    if (vec_match_loop_full(mod, fn, pos, &vm, 0, 1, 2u)) {
      if (vm.is_reduction) {
        arm64_emit_vec_reduction(&g, &vm);
      } else {
        arm64_emit_vec_loop(&g, &vm);
      }
      if (!cg->failed) {
        cg->loops_vectorized++;
        cg->vector_packed_elements += (size_t)(2 * vm.pairs);
        cg->vector_tail_elements += (size_t)vm.tail;
        cg->vector_loop_bytes += a64_code_size(cg->code) - line_off;
        if (vm.is_reduction) {
          cg->vector_reduction_loops++;
          cg->vector_reduction_elements += (size_t)vm.count;
        }
        if (a64_code_size(cg->code) > line_off) {
          cg_record_line(cg, line_off, in->line, in->col);
        }
        if (local_low != NULL) {
          for (size_t ri = pos; ri <= vm.jmp_pos; ri++) {
            const LangIrInstr *rin = &fn->instrs[ri];
            if ((rin->op == LIR_LOAD_LOCAL || rin->op == LIR_STORE_LOCAL) &&
                rin->a < fn->n_locals) {
              if (line_off < local_low[rin->a]) {
                local_low[rin->a] = line_off;
              }
              if (a64_code_size(cg->code) > local_high[rin->a]) {
                local_high[rin->a] = a64_code_size(cg->code);
              }
            }
          }
        }
      }
      pos = vm.jmp_pos;
      if (cg->failed) {
        break;
      }
      continue;
    }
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
      case LIR_FN_ADDR: {
        if (in->a >= mod->n_funcs) {
          cg_fail(cg, "function index out of range");
          break;
        }
        char fname[160];
        fn_symbol_name(mod, in->a, fname, sizeof(fname));
        e_adrp_add_symbol(cg, A64_X9, fname);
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
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        uint64_t words = lang_ir_native_array_words(mod, in->type, count);
        uint64_t bytes = 8u * (words == 0u ? 1u : words);
        e_mov_imm(cg, A64_X0, bytes);
        emit_rt_alloc_call(cg);
        e_mov_reg(cg, A64_X9, A64_X0);
        for (uint32_t k = 0; k < count; k++) {
          emit_load_stack(&g, d - (size_t)count + (size_t)k, A64_X10);
          emit_st_cell(cg, emit_array_cell(elem, k), A64_X10, A64_X9, 0);
        }
        emit_store_stack(&g, d - (size_t)count, A64_X9);
        break;
      }
      case LIR_ARRAY_GET: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        emit_load_stack(&g, d - 2u, A64_X9);
        emit_load_stack(&g, d - 1u, A64_X10);
        if (!arm_proof_elide(cg, in, LANG_IR_PROOF_INDEX_BOUNDS)) {
          emit_bounds_imm(cg, A64_X10, len, cg->trap_r0001);
        }
        if (elem.shift > 0u) {
          e_lsl_imm(cg, A64_X10, A64_X10, elem.shift);
        }
        e_add_reg(cg, A64_X9, A64_X9, A64_X10);
        emit_ld_cell(cg, elem, A64_X9, A64_X9, 0);
        emit_store_stack(&g, d - 2u, A64_X9);
        break;
      }
      case LIR_ARRAY_SET: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        uint64_t words = lang_ir_native_array_words(mod, in->type, len);
        emit_load_stack(&g, d - 2u, A64_X10);
        if (!arm_proof_elide(cg, in, LANG_IR_PROOF_INDEX_BOUNDS)) {
          emit_bounds_imm(cg, A64_X10, len, cg->trap_r0001);
        }
        uint64_t bytes = 8u * (words == 0u ? 1u : words);
        e_mov_imm(cg, A64_X0, bytes);
        emit_rt_alloc_call(cg);
        e_mov_reg(cg, A64_X8, A64_X0);
        emit_load_stack(&g, d - 3u, A64_X9);
        e_mov_reg(cg, A64_X10, A64_X8);
        emit_copy_words(cg, A64_X10, A64_X9, words);
        emit_load_stack(&g, d - 2u, A64_X10);
        if (elem.shift > 0u) {
          e_lsl_imm(cg, A64_X10, A64_X10, elem.shift);
        }
        e_add_reg(cg, A64_X10, A64_X8, A64_X10);
        emit_load_stack(&g, d - 1u, A64_X11);
        emit_st_cell(cg, elem, A64_X11, A64_X10, 0);
        emit_store_stack(&g, d - 3u, A64_X8);
        break;
      }
      case LIR_STRUCT_NEW: {
        uint32_t count = in->a;
        uint64_t words = lang_ir_native_struct_words(mod, in->type);
        uint64_t bytes = 8u * (words == 0u ? 1u : words);
        e_mov_imm(cg, A64_X0, bytes);
        emit_rt_alloc_call(cg);
        e_mov_reg(cg, A64_X9, A64_X0);
        for (uint32_t k = 0; k < count; k++) {
          emit_load_stack(&g, d - (size_t)count + (size_t)k, A64_X10);
          emit_st_cell(cg, lang_ir_native_field(mod, in->type, k), A64_X10,
                       A64_X9, 0);
        }
        emit_store_stack(&g, d - (size_t)count, A64_X9);
        break;
      }
      case LIR_STRUCT_GET:
        emit_load_stack(&g, d - 1u, A64_X9);
        emit_ld_cell(cg, lang_ir_native_field(mod, in->type, in->a), A64_X9,
                     A64_X9, 0);
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_STRUCT_SET: {
        uint64_t words = lang_ir_native_struct_words(mod, in->type);
        uint64_t bytes = 8u * (words == 0u ? 1u : words);
        e_mov_imm(cg, A64_X0, bytes);
        emit_rt_alloc_call(cg);
        e_mov_reg(cg, A64_X8, A64_X0);
        emit_load_stack(&g, d - 2u, A64_X9);
        e_mov_reg(cg, A64_X10, A64_X8);
        emit_copy_words(cg, A64_X10, A64_X9, words);
        emit_load_stack(&g, d - 1u, A64_X11);
        emit_st_cell(cg, lang_ir_native_field(mod, in->type, in->a), A64_X11,
                     A64_X8, 0);
        emit_store_stack(&g, d - 2u, A64_X8);
        break;
      }
      case LIR_BOX_NEW: {
        e_mov_imm(cg, A64_X0, BOX_HEADER_BYTES + 8u);
        emit_rt_alloc_call(cg);
        e_mov_reg(cg, A64_X9, A64_X0);
        e_mov_imm(cg, A64_X10, BOX_CELL_MAGIC);
        emit_st_off(cg, A64_X10, A64_X9, 0);
        emit_load_stack(&g, d - 1u, A64_X10);
        emit_st_off(cg, A64_X10, A64_X9, (int64_t)BOX_HEADER_BYTES);
        e_add_imm(cg, A64_X9, A64_X9, BOX_HEADER_BYTES, 0u);
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      }
      case LIR_BOX_GET:
        emit_load_stack(&g, d - 1u, A64_X9);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_BOX_SET:
        emit_load_stack(&g, d - 2u, A64_X9);
        emit_load_stack(&g, d - 1u, A64_X10);
        TRY(cg, a64_str_imm(cg->code, A64_X10, A64_X9, 0u));
        emit_store_stack(&g, d - 2u, A64_X9);
        break;
      case LIR_BOX_FREE:
        emit_load_stack(&g, d - 1u, A64_X9);
        e_cmp_imm(cg, A64_X9, 0u, 0u);
        emit_trap_if(cg, A64_COND_EQ, cg->trap_dangling_view);
        e_sub_imm(cg, A64_X9, A64_X9, BOX_HEADER_BYTES, 0u);
        e_mov_imm(cg, A64_X10, 0u);
        emit_st_off(cg, A64_X10, A64_X9, 0);
        if (cg->shared_runtime) {
          e_mov_reg(cg, A64_X0, A64_X9);
          e_bl_symbol(cg, "lang_rt_free");
        }
        break;
      case LIR_LADDR_LOCAL:
        emit_addr_off(cg, A64_X9, A64_SP, (int64_t)fn_local_off(&g, in->a));
        emit_store_stack(&g, d, A64_X9);
        break;
      case LIR_LADDR_GLOBAL: {
        if (in->a >= mod->n_globals) {
          cg_fail(cg, "global index out of range");
          break;
        }
        char nm[64];
        (void)snprintf(nm, sizeof(nm), "lang_global_%u", (unsigned)in->a);
        e_adrp_add_symbol(cg, A64_X9, nm);
        emit_store_stack(&g, d, A64_X9);
        break;
      }
      case LIR_LFIELD_ADDR:
        emit_load_stack(&g, d - 1u, A64_X9);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        emit_addr_off(cg, A64_X9, A64_X9,
                      (int64_t)lang_ir_native_field(mod, in->type, in->a).offset);
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_LARRAY_ADDR: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        emit_load_stack(&g, d - 2u, A64_X9);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        emit_load_stack(&g, d - 1u, A64_X10);
        if (!arm_proof_elide(cg, in, LANG_IR_PROOF_INDEX_BOUNDS)) {
          emit_bounds_imm(cg, A64_X10, len, cg->trap_r0001);
        }
        if (elem.shift > 0u) {
          e_lsl_imm(cg, A64_X10, A64_X10, elem.shift);
        }
        e_add_reg(cg, A64_X9, A64_X9, A64_X10);
        emit_store_stack(&g, d - 2u, A64_X9);
        break;
      }
      case LIR_PTR_LOAD:
        emit_load_stack(&g, d - 1u, A64_X9);
        e_cbz(cg, A64_X9, cg->trap_null);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_PTR_STORE:
        emit_load_stack(&g, d - 2u, A64_X9);
        e_cbz(cg, A64_X9, cg->trap_null);
        emit_load_stack(&g, d - 1u, A64_X10);
        TRY(cg, a64_str_imm(cg->code, A64_X10, A64_X9, 0u));
        emit_store_stack(&g, d - 2u, A64_X10);
        break;
      case LIR_VIEW_NEW: {
        uint64_t kind = in->u64;
        size_t rslot = d - 2u;
        e_mov_imm(cg, A64_X0, VIEW_DESC_BYTES);
        emit_rt_alloc_call(cg);
        e_mov_reg(cg, A64_X9, A64_X0);
        emit_load_stack(&g, d - 1u, A64_X10);
        emit_st_off(cg, A64_X10, A64_X9, 0);
        e_mov_imm(cg, A64_X10, (uint64_t)in->a);
        emit_st_off(cg, A64_X10, A64_X9, 8);
        if (kind == VIEW_KIND_INHERIT) {
          emit_load_stack(&g, d - 2u, A64_X11);
          e_cmp_imm(cg, A64_X11, 0u, 0u);
          emit_trap_if(cg, A64_COND_EQ, cg->trap_dangling_view);
          emit_ld_off(cg, A64_X12, A64_X11, 16);
          e_and_imm(cg, A64_X10, A64_X12, ~UINT64_C(1));
          if (in->b != 0u) {
            e_add_imm(cg, A64_X10, A64_X10, 1u, 0u);
          }
          emit_st_off(cg, A64_X10, A64_X9, 16);
          emit_ld_off(cg, A64_X12, A64_X11, 24);
          emit_st_off(cg, A64_X12, A64_X9, 24);
        } else {
          uint64_t flags = (kind << VIEW_KIND_SHIFT) |
                           (in->b != 0u ? VIEW_FLAG_MUT : 0u);
          e_mov_imm(cg, A64_X10, flags);
          emit_st_off(cg, A64_X10, A64_X9, 16);
          if (kind == VIEW_KIND_BOX) {
            emit_load_stack(&g, d - 2u, A64_X11);
            e_cmp_imm(cg, A64_X11, 0u, 0u);
            emit_trap_if(cg, A64_COND_EQ, cg->trap_dangling_view);
            e_sub_imm(cg, A64_X11, A64_X11, BOX_HEADER_BYTES, 0u);
            emit_st_off(cg, A64_X11, A64_X9, 24);
          } else if (kind == VIEW_KIND_LOCAL) {
            emit_load_stack(&g, d - 2u, A64_X11);
            e_cmp_imm(cg, A64_X11, 0u, 0u);
            emit_trap_if(cg, A64_COND_EQ, cg->trap_dangling_view);
            emit_st_off(cg, A64_X11, A64_X9, 24);
          } else {
            e_mov_imm(cg, A64_X10, 0u);
            emit_st_off(cg, A64_X10, A64_X9, 24);
          }
        }
        emit_store_stack(&g, rslot, A64_X9);
        break;
      }
      case LIR_VIEW_GET:
        emit_view_validate(&g, d - 1u, 0);
        emit_load_stack(&g, d - 1u, A64_X9);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_VIEW_SET:
        emit_view_validate(&g, d - 2u, 1);
        emit_load_stack(&g, d - 1u, A64_X10);
        emit_load_stack(&g, d - 2u, A64_X9);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        TRY(cg, a64_str_imm(cg->code, A64_X10, A64_X9, 0u));
        emit_store_stack(&g, d - 2u, A64_X10);
        break;
      case LIR_VIEW_TARGET:
        emit_view_validate(&g, d - 1u, in->a != 0u);
        emit_load_stack(&g, d - 1u, A64_X9);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_VIEW_INDEX_ADDR:
      case LIR_VIEW_INDEX_GET:
      case LIR_VIEW_INDEX_SET: {
        size_t hslot = d - 3u;
        size_t islot = d - 2u;
        if (in->op != LIR_VIEW_INDEX_SET) {
          hslot = d - 2u;
          islot = d - 1u;
        }
        int require_mut = in->op == LIR_VIEW_INDEX_SET ||
                          (in->op == LIR_VIEW_INDEX_ADDR && in->a != 0u);
        emit_view_validate(&g, hslot, require_mut);
        emit_load_stack(&g, hslot, A64_X9);
        emit_load_stack(&g, islot, A64_X10);
        emit_ld_off(cg, A64_X11, A64_X9, 8);
        e_cmp_reg(cg, A64_X10, A64_X11);
        emit_trap_if(cg, A64_COND_CS, cg->trap_r0001);
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
        e_lsl_imm(cg, A64_X10, A64_X10, 3u);
        e_add_reg(cg, A64_X9, A64_X9, A64_X10);
        if (in->op == LIR_VIEW_INDEX_ADDR) {
          emit_store_stack(&g, hslot, A64_X9);
        } else if (in->op == LIR_VIEW_INDEX_GET) {
          TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
          emit_store_stack(&g, hslot, A64_X9);
        } else {
          emit_load_stack(&g, d - 1u, A64_X11);
          TRY(cg, a64_str_imm(cg->code, A64_X11, A64_X9, 0u));
          emit_store_stack(&g, hslot, A64_X11);
        }
        break;
      }
      case LIR_ENUM_NEW: {
        uint32_t variant = in->a;
        uint32_t payload = in->b;
        int packing = lang_ir_enum_packing(mod, in->type);
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          int pv = lang_ir_enum_niche_payload(mod, in->type);
          if ((int)variant == pv && payload == 1u) {
            emit_load_stack(&g, d - 1u, A64_X9);
          } else {
            e_mov_imm(cg, A64_X9, 0u);
          }
          emit_store_stack(&g, d - (size_t)payload, A64_X9);
          break;
        }
        if (packing != LANG_IR_ENUM_PACK_NONE) {
          unsigned tshift = lang_ir_enum_tag_shift(mod, in->type);
          uint64_t base = tshift >= 64u ? 0u
                          : ((uint64_t)variant << tshift);
          e_mov_imm(cg, A64_X9, base);
          for (uint32_t k = 0; k < payload; k++) {
            unsigned pwidth = lang_ir_enum_payload_width(
                mod, in->type, variant, k);
            if (pwidth == 0u) {
              pwidth = 32u;
            }
            unsigned pshift = lang_ir_enum_payload_shift(mod, in->type,
                                                         variant, k);
            emit_load_stack(&g, d - (size_t)payload + (size_t)k, A64_X11);
            e_enum_mask_low(cg, A64_X11, pwidth);
            if (pshift > 0u && pshift < 64u) {
              e_lsl_imm(cg, A64_X11, A64_X11, pshift);
            }
            e_orr_reg(cg, A64_X9, A64_X9, A64_X11);
          }
          emit_store_stack(&g, d - (size_t)payload, A64_X9);
          break;
        }
        uint32_t total_p = enum_total_payloads(mod, in->type);
        uint32_t prefix = enum_variant_prefix(mod, in->type, variant);
        uint64_t bytes = 8u * (uint64_t)(1u + total_p);
        e_mov_imm(cg, A64_X0, bytes);
        emit_rt_alloc_call(cg);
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
      case LIR_ENUM_TAG: {
        int packing = lang_ir_enum_packing(mod, in->type);
        emit_load_stack(&g, d - 1u, A64_X9);
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          e_enum_niche_tag(cg, mod, in->type, A64_X9);
        } else if (packing != LANG_IR_ENUM_PACK_NONE) {
          unsigned tshift = lang_ir_enum_tag_shift(mod, in->type);
          if (tshift >= 64u) {
            e_mov_imm(cg, A64_X9, 0u);
          } else if (tshift > 0u) {
            e_lsr_imm(cg, A64_X9, A64_X9, tshift);
          }
        } else {
          TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X9, 0u));
          emit_sext32(cg, A64_X9, A64_X9);
        }
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      }
      case LIR_ENUM_PAYLOAD: {
        int packing = lang_ir_enum_packing(mod, in->type);
        emit_load_stack(&g, d - 1u, A64_X9);
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          emit_store_stack(&g, d - 1u, A64_X9);
          break;
        }
        if (packing != LANG_IR_ENUM_PACK_NONE) {
          unsigned pshift = lang_ir_enum_payload_shift(mod, in->type,
                                                       in->a, in->b);
          if (pshift >= 64u) {
            e_mov_imm(cg, A64_X9, 0u);
          } else if (pshift > 0u) {
            e_lsr_imm(cg, A64_X9, A64_X9, pshift);
          }
          e_enum_decode_payload(cg, mod, in->type, in->a, in->b, A64_X9);
          emit_store_stack(&g, d - 1u, A64_X9);
          break;
        }
        uint32_t prefix = enum_variant_prefix(mod, in->type, in->a);
        emit_ld_off(cg, A64_X9, A64_X9,
                    (int64_t)(8u * (size_t)(1u + prefix + in->b)));
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      }
      case LIR_STR_LEN:
        emit_load_stack(&g, d - 1u, A64_X9);
        emit_str_len_call(cg, A64_X9, A64_X9);
        emit_store_stack(&g, d - 1u, A64_X9);
        break;
      case LIR_STR_GET: {
        emit_load_stack(&g, d - 2u, A64_X9);
        emit_load_stack(&g, d - 1u, A64_X10);
        if (!arm_proof_elide(cg, in, LANG_IR_PROOF_STR_BOUNDS)) {
          emit_ld_off(cg, A64_X11, A64_X9, 8);
          e_cmp_reg(cg, A64_X10, A64_X11);
          emit_trap_if(cg, A64_COND_CS, cg->trap_r0001);
        }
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
        if (in->type == LIR_T_F64) {
          emit_load_d_stack(&g, d - 1u, A64_D0);
          e_fneg(cg, A64_D0, A64_D0);
          emit_store_d_stack(&g, d - 1u, A64_D0);
          break;
        }
        emit_load_stack(&g, d - 1u, A64_X9);
        {
          uint32_t ty = in->type;
          IntTypes it = int_types(mod, ty);
          if (cg->shared_runtime && it.is_signed) {
            e_mov_reg(cg, A64_X0, A64_X9);
            e_bl_symbol(cg, it.is64 ? "lang_rt_neg_i64" : "lang_rt_neg_i32");
            e_mov_reg(cg, A64_X9, A64_X0);
          } else if (it.is_signed) {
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
          emit_f64_binop(&g, in->op, d - 2u, d - 1u);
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
          emit_f64_binop(&g, in->op, d - 2u, d - 1u);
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
        if (lang_ir_tail_call_eligible(g.mod, g.fn, pos,
                                       LANG_IR_TAIL_ARM64) &&
            !arm64_ext_call_needs_marshal(g.mod, &g.mod->funcs[in->a])) {
          emit_tail_user_call(&g, in, d);
        } else {
          emit_user_call(&g, in, d);
        }
        break;
      case LIR_CALL_INDIRECT:
        if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
          cg_fail(cg, "call.indirect requires a function type");
          break;
        }
        emit_indirect_call(&g, in, d);
        break;
      case LIR_CALL_BUILTIN:
        emit_builtin_call(&g, in, d);
        break;
      case LIR_RET:
        emit_frame_pop(cg);
        if (in->type == LIR_T_F64) {
          emit_load_stack(&g, d - 1u, A64_X9);
          e_fmov_d_from_x(cg, A64_D0, A64_X9);
        } else if (in->type != LIR_T_VOID) {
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
    if (!cg->failed && local_low != NULL &&
        (in->op == LIR_LOAD_LOCAL || in->op == LIR_STORE_LOCAL) &&
        in->a < fn->n_locals) {
      size_t cur = a64_code_size(cg->code);
      if (line_off < local_low[in->a]) local_low[in->a] = line_off;
      if (cur > local_high[in->a]) local_high[in->a] = cur;
    }
    if (cg->failed) {
      break;
    }
  }
  if (!cg->failed) {
    emit_frame_pop(cg);
    if (fn->ret_type == LIR_T_VOID) {
      /* leave x0 unspecified like the direct x86-64 backend */
    } else if (fn->ret_type == LIR_T_F64) {
      e_mov_imm(cg, A64_X9, 0u);
      e_fmov_d_from_x(cg, A64_D0, A64_X9);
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
    DwarfVarInfo *params = NULL;
    DwarfVarInfo *locals = NULL;
    size_t n_params = 0u, n_locals = 0u;
    cg_build_arm64_vars(cg, mod, fn, g.outbytes, g.framesize, decl_line,
                        &params, &n_params, &locals, &n_locals);
    if (!cg->failed) {
      DwarfLexBlock *blocks = NULL;
      size_t n_blocks = 0u;
      if (build_lex_blocks(fn, locals, n_locals, func_start,
                           a64_code_size(cg->code), local_low, local_high,
                           &blocks, &n_blocks) != 0) {
        cg_fail(cg, "out of memory recording debug lexical blocks");
      }
      if (!cg->failed) {
        cg_add_dfunc(cg, fn->name, func_start, a64_code_size(cg->code),
                     decl_line, body_off, frame_size,
                     dwarf_type_for_ir(cg, mod, fn->ret_type), params,
                     n_params, locals, n_locals, blocks, n_blocks);
      }
      free_lex_blocks(blocks, n_blocks);
    }
    free(params);
    free(locals);
  }
  free(local_low);
  free(local_high);
cleanup:
  cg->proof = NULL;
  cg->proof_fn = NULL;
  lang_ir_range_proof_free(&proof);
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
  for (size_t i = 0; i < mod->n_funcs && cg->shadow_enabled; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    if (fn->is_extern) {
      continue;
    }
    char fname[64];
    char ffile[64];
    char fdesc[64];
    (void)snprintf(fname, sizeof(fname), "__lang_fname_%zu", i);
    (void)snprintf(ffile, sizeof(ffile), "__lang_ffile_%zu", i);
    (void)snprintf(fdesc, sizeof(fdesc), "__lang_frame_%zu", i);
    e_adrp_add_symbol(cg, A64_X9, fname);
    e_adrp_add_symbol(cg, A64_X10, fdesc);
    TRY(cg, a64_str_imm(cg->code, A64_X9, A64_X10, 0u));
    e_adrp_add_symbol(cg, A64_X9, ffile);
    TRY(cg, a64_str_imm(cg->code, A64_X9, A64_X10, 8u));
    uint32_t line = fn_decl_line(fn);
    uint32_t col = 1u;
    for (size_t k = 0; k < fn->n_instrs; k++) {
      if (fn->instrs[k].line == line && fn->instrs[k].col != 0u) {
        col = fn->instrs[k].col;
        break;
      }
    }
    e_mov_imm(cg, A64_X11, ((uint64_t)col << 32) | (uint64_t)line);
    TRY(cg, a64_str_imm(cg->code, A64_X11, A64_X10, 24u));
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

/* Optimized copy helper: x0=dst, x1=src, x2=count.  Copies 8-byte
 * chunks (AArch64 permits unaligned normal-memory loads/stores) with a
 * byte tail.  Clobbers x9..x14. */
static void emit_rt_memcpy(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_memcpy", 0, 1);
  e_mov_reg(cg, A64_X9, A64_X0);
  e_mov_reg(cg, A64_X10, A64_X1);
  e_mov_reg(cg, A64_X11, A64_X2);
  A64Label qloop = cg_new_label(cg);
  A64Label bloop = cg_new_label(cg);
  A64Label done = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_cbz(cg, A64_X11, done);
  bind_label(cg, qloop);
  e_cmp_imm(cg, A64_X11, 8u, 0u);
  e_b_cond(cg, A64_COND_CC, bloop);
  TRY(cg, a64_ldr_imm(cg->code, A64_X14, A64_X10, 0u));
  TRY(cg, a64_str_imm(cg->code, A64_X14, A64_X9, 0u));
  e_add_imm(cg, A64_X10, A64_X10, 8u, 0u);
  e_add_imm(cg, A64_X9, A64_X9, 8u, 0u);
  e_sub_imm(cg, A64_X11, A64_X11, 8u, 0u);
  e_cbnz(cg, A64_X11, qloop);
  e_b(cg, done);
  bind_label(cg, bloop);
  TRY(cg, a64_ldrb_imm(cg->code, A64_X14, A64_X10, 0u));
  TRY(cg, a64_strb_imm(cg->code, A64_X14, A64_X9, 0u));
  e_add_imm(cg, A64_X10, A64_X10, 1u, 0u);
  e_add_imm(cg, A64_X9, A64_X9, 1u, 0u);
  e_sub_imm(cg, A64_X11, A64_X11, 1u, 0u);
  e_cbnz(cg, A64_X11, bloop);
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
  (void)cg_begin_code(cg, "__lang_rt_str_eq", 0, 2);
  A64Label ret0 = cg_new_label(cg);
  A64Label ret1 = cg_new_label(cg);
  A64Label qloop = cg_new_label(cg);
  A64Label bloop = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X0, 0u));  /* data a */
  TRY(cg, a64_ldr_imm(cg->code, A64_X10, A64_X0, 8u)); /* len a */
  TRY(cg, a64_ldr_imm(cg->code, A64_X11, A64_X1, 0u)); /* data b */
  TRY(cg, a64_ldr_imm(cg->code, A64_X12, A64_X1, 8u)); /* len b */
  e_cmp_reg(cg, A64_X10, A64_X12);
  e_b_cond(cg, A64_COND_NE, ret0);
  e_cbz(cg, A64_X10, ret1);
  e_mov_reg(cg, A64_X14, A64_X10);
  bind_label(cg, qloop);
  e_cmp_imm(cg, A64_X14, 8u, 0u);
  e_b_cond(cg, A64_COND_CC, bloop);
  TRY(cg, a64_ldr_imm(cg->code, A64_X15, A64_X9, 0u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X16, A64_X11, 0u));
  e_cmp_reg(cg, A64_X15, A64_X16);
  e_b_cond(cg, A64_COND_NE, ret0);
  e_add_imm(cg, A64_X9, A64_X9, 8u, 0u);
  e_add_imm(cg, A64_X11, A64_X11, 8u, 0u);
  e_sub_imm(cg, A64_X14, A64_X14, 8u, 0u);
  e_b(cg, qloop);
  bind_label(cg, bloop);
  e_cbz(cg, A64_X14, ret1);
  TRY(cg, a64_ldrb_imm(cg->code, A64_X15, A64_X9, 0u));
  TRY(cg, a64_ldrb_imm(cg->code, A64_X16, A64_X11, 0u));
  e_cmp_reg(cg, A64_X15, A64_X16);
  e_b_cond(cg, A64_COND_NE, ret0);
  e_add_imm(cg, A64_X9, A64_X9, 1u, 0u);
  e_add_imm(cg, A64_X11, A64_X11, 1u, 0u);
  e_sub_imm(cg, A64_X14, A64_X14, 1u, 0u);
  e_b(cg, bloop);
  bind_label(cg, ret1);
  e_mov_imm(cg, A64_X0, 1u);
  e_ret(cg);
  bind_label(cg, ret0);
  e_mov_imm(cg, A64_X0, 0u);
  e_ret(cg);
}

static void emit_rt_str_cmp(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_str_cmp", 0, 2);
  A64Label min_ok = cg_new_label(cg);
  A64Label qloop = cg_new_label(cg);
  A64Label bloop = cg_new_label(cg);
  A64Label tail = cg_new_label(cg);
  A64Label less = cg_new_label(cg);
  A64Label greater = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X0, 0u));  /* data a */
  TRY(cg, a64_ldr_imm(cg->code, A64_X10, A64_X0, 8u)); /* len a */
  TRY(cg, a64_ldr_imm(cg->code, A64_X11, A64_X1, 0u)); /* data b */
  TRY(cg, a64_ldr_imm(cg->code, A64_X12, A64_X1, 8u)); /* len b */
  e_mov_reg(cg, A64_X13, A64_X10);
  e_cmp_reg(cg, A64_X10, A64_X12);
  e_b_cond(cg, A64_COND_LS, min_ok);
  e_mov_reg(cg, A64_X13, A64_X12);
  bind_label(cg, min_ok);
  bind_label(cg, qloop);
  e_cmp_imm(cg, A64_X13, 8u, 0u);
  e_b_cond(cg, A64_COND_CC, bloop);
  TRY(cg, a64_ldr_imm(cg->code, A64_X14, A64_X9, 0u));
  TRY(cg, a64_ldr_imm(cg->code, A64_X15, A64_X11, 0u));
  e_cmp_reg(cg, A64_X14, A64_X15);
  e_b_cond(cg, A64_COND_NE, bloop);
  e_add_imm(cg, A64_X9, A64_X9, 8u, 0u);
  e_add_imm(cg, A64_X11, A64_X11, 8u, 0u);
  e_sub_imm(cg, A64_X13, A64_X13, 8u, 0u);
  e_b(cg, qloop);
  bind_label(cg, bloop);
  e_cbz(cg, A64_X13, tail);
  TRY(cg, a64_ldrb_imm(cg->code, A64_X14, A64_X9, 0u));
  TRY(cg, a64_ldrb_imm(cg->code, A64_X15, A64_X11, 0u));
  e_cmp_reg(cg, A64_X14, A64_X15);
  e_b_cond(cg, A64_COND_CC, less);
  e_b_cond(cg, A64_COND_HI, greater);
  e_add_imm(cg, A64_X9, A64_X9, 1u, 0u);
  e_add_imm(cg, A64_X11, A64_X11, 1u, 0u);
  e_sub_imm(cg, A64_X13, A64_X13, 1u, 0u);
  e_b(cg, bloop);
  bind_label(cg, tail);
  e_cmp_reg(cg, A64_X10, A64_X12);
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

/* f64 operations are lowered inline to scalar FP/SIMD instructions, so no
 * floating-point runtime helpers are emitted. */
static void emit_byte_load(Cg *cg, A64Reg dst, A64Reg addr, A64Reg t1,
                           A64Reg t2) {
  e_and_imm(cg, t1, addr, UINT64_C(7));
  e_lsl_imm(cg, t1, t1, 3u);
  e_lsr_imm(cg, t2, addr, 3u);
  e_lsl_imm(cg, t2, t2, 3u);
  TRY(cg, a64_ldr_imm(cg->code, dst, t2, 0u));
  e_lsr_reg(cg, dst, dst, t1);
  e_and_imm(cg, dst, dst, UINT64_C(0xff));
}

static void emit_byte_store(Cg *cg, A64Reg addr, A64Reg val, A64Reg t1,
                            A64Reg t2, A64Reg oldw, A64Reg mask) {
  e_and_imm(cg, t1, addr, UINT64_C(7));
  e_lsl_imm(cg, t1, t1, 3u);
  e_lsr_imm(cg, t2, addr, 3u);
  e_lsl_imm(cg, t2, t2, 3u);
  TRY(cg, a64_ldr_imm(cg->code, oldw, t2, 0u));
  e_mov_imm(cg, mask, UINT64_C(0xff));
  e_lsl_reg(cg, mask, mask, t1);
  e_not(cg, mask, mask);
  e_and_reg(cg, oldw, oldw, mask);
  e_lsl_reg(cg, val, val, t1);
  e_orr_reg(cg, oldw, oldw, val);
  TRY(cg, a64_str_imm(cg->code, oldw, t2, 0u));
}

static void emit_rt_bt_cstr(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_bt_cstr", 0, 1);
  A64Label ret = cg_new_label(cg);
  A64Label loop = cg_new_label(cg);
  A64Label have = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_cbz(cg, A64_X1, ret);
  e_mov_reg(cg, A64_X2, A64_X1);
  bind_label(cg, loop);
  emit_byte_load(cg, A64_X9, A64_X2, A64_X10, A64_X11);
  e_cbz(cg, A64_X9, have);
  e_add_imm(cg, A64_X2, A64_X2, 1u, 0u);
  e_b(cg, loop);
  bind_label(cg, have);
  e_sub_reg(cg, A64_X2, A64_X2, A64_X1);
  e_mov_imm(cg, A64_X8, 64u);
  e_svc(cg, 0u);
  bind_label(cg, ret);
  e_ret(cg);
}

static void emit_rt_bt_dec(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_bt_dec", 0, 1);
  A64Label loop = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  e_add_imm(cg, A64_X29, A64_SP, 0u, 0u);
  TRY(cg, a64_stp_pre(cg->code, A64_X19, A64_X20, A64_SP, -16));
  e_sub_imm(cg, A64_SP, A64_SP, 32u, 0u);
  e_mov_reg(cg, A64_X19, A64_X0);
  e_add_imm(cg, A64_X9, A64_SP, 32u, 0u);
  e_mov_reg(cg, A64_X10, A64_X9);
  e_mov_imm(cg, A64_X11, 10u);
  bind_label(cg, loop);
  e_udiv(cg, A64_X12, A64_X1, A64_X11);
  e_mul(cg, A64_X13, A64_X12, A64_X11);
  e_sub_reg(cg, A64_X14, A64_X1, A64_X13);
  e_add_imm(cg, A64_X14, A64_X14, 48u, 0u);
  e_sub_imm(cg, A64_X10, A64_X10, 1u, 0u);
  emit_byte_store(cg, A64_X10, A64_X14, A64_X15, A64_X16, A64_X17, A64_X20);
  e_mov_reg(cg, A64_X1, A64_X12);
  e_cbnz(cg, A64_X1, loop);
  e_mov_reg(cg, A64_X0, A64_X19);
  e_mov_reg(cg, A64_X1, A64_X10);
  e_sub_reg(cg, A64_X2, A64_X9, A64_X10);
  e_mov_imm(cg, A64_X8, 64u);
  e_svc(cg, 0u);
  e_add_imm(cg, A64_SP, A64_SP, 32u, 0u);
  TRY(cg, a64_ldp_post(cg->code, A64_X19, A64_X20, A64_SP, 16));
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
}

static void emit_inline_frame_helpers(Cg *cg) {
  /* __lang_frame_push(x0) */
  (void)cg_begin_code(cg, "__lang_frame_push", 0, 1);
  A64Label push_ret = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_cbz(cg, A64_X0, push_ret);
  e_adrp_add_symbol(cg, A64_X9, "__lang_shadow_count");
  TRY(cg, a64_ldr_imm(cg->code, A64_X10, A64_X9, 0u));
  e_mov_imm(cg, A64_X11, 2048u);
  e_cmp_reg(cg, A64_X10, A64_X11);
  e_b_cond(cg, A64_COND_CS, push_ret);
  e_adrp_add_symbol(cg, A64_X11, "__lang_shadow_frames");
  e_add_reg(cg, A64_X11, A64_X11, A64_X10);
  TRY(cg, a64_str_imm(cg->code, A64_X0, A64_X11, 0u));
  e_add_imm(cg, A64_X10, A64_X10, 8u, 0u);
  TRY(cg, a64_str_imm(cg->code, A64_X10, A64_X9, 0u));
  bind_label(cg, push_ret);
  e_ret(cg);

  /* __lang_frame_pop() */
  (void)cg_begin_code(cg, "__lang_frame_pop", 0, 1);
  A64Label pop_ret = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  e_adrp_add_symbol(cg, A64_X9, "__lang_shadow_count");
  TRY(cg, a64_ldr_imm(cg->code, A64_X10, A64_X9, 0u));
  e_cbz(cg, A64_X10, pop_ret);
  e_sub_imm(cg, A64_X10, A64_X10, 8u, 0u);
  TRY(cg, a64_str_imm(cg->code, A64_X10, A64_X9, 0u));
  bind_label(cg, pop_ret);
  e_ret(cg);

  emit_rt_bt_cstr(cg);
  emit_rt_bt_dec(cg);

  /* __lang_bt_print(x0=fd) */
  (void)cg_begin_code(cg, "__lang_bt_print", 0, 1);
  A64Label loop = cg_new_label(cg);
  A64Label done = cg_new_label(cg);
  A64Label no_mod = cg_new_label(cg);
  A64Label have_func = cg_new_label(cg);
  A64Label have_file = cg_new_label(cg);
  if (cg->failed) {
    return;
  }
  TRY(cg, a64_stp_pre(cg->code, A64_X29, A64_X30, A64_SP, -16));
  e_add_imm(cg, A64_X29, A64_SP, 0u, 0u);
  TRY(cg, a64_stp_pre(cg->code, A64_X19, A64_X20, A64_SP, -16));
  TRY(cg, a64_stp_pre(cg->code, A64_X21, A64_X22, A64_SP, -16));
  e_mov_reg(cg, A64_X19, A64_X0);
  e_adrp_add_symbol(cg, A64_X9, "__lang_shadow_count");
  TRY(cg, a64_ldr_imm(cg->code, A64_X20, A64_X9, 0u));
  e_cbz(cg, A64_X20, done);
  e_adrp_add_symbol(cg, A64_X21, "__lang_shadow_frames");
  bind_label(cg, loop);
  e_sub_imm(cg, A64_X20, A64_X20, 8u, 0u);
  e_add_reg(cg, A64_X9, A64_X21, A64_X20);
  TRY(cg, a64_ldr_imm(cg->code, A64_X22, A64_X9, 0u));
  e_mov_reg(cg, A64_X0, A64_X19);
  e_adrp_add_symbol(cg, A64_X1, "__lang_bt_prefix");
  e_bl_symbol(cg, "__lang_bt_cstr");
  TRY(cg, a64_ldr_imm(cg->code, A64_X9, A64_X22, 16u));
  e_cbz(cg, A64_X9, no_mod);
  emit_byte_load(cg, A64_X10, A64_X9, A64_X11, A64_X12);
  e_cbz(cg, A64_X10, no_mod);
  e_mov_reg(cg, A64_X0, A64_X19);
  TRY(cg, a64_ldr_imm(cg->code, A64_X1, A64_X22, 16u));
  e_bl_symbol(cg, "__lang_bt_cstr");
  e_mov_reg(cg, A64_X0, A64_X19);
  e_adrp_add_symbol(cg, A64_X1, "__lang_bt_modsep");
  e_bl_symbol(cg, "__lang_bt_cstr");
  bind_label(cg, no_mod);
  TRY(cg, a64_ldr_imm(cg->code, A64_X1, A64_X22, 0u));
  e_cbnz(cg, A64_X1, have_func);
  e_adrp_add_symbol(cg, A64_X1, "__lang_bt_null");
  bind_label(cg, have_func);
  e_mov_reg(cg, A64_X0, A64_X19);
  e_bl_symbol(cg, "__lang_bt_cstr");
  e_mov_reg(cg, A64_X0, A64_X19);
  e_adrp_add_symbol(cg, A64_X1, "__lang_bt_open");
  e_bl_symbol(cg, "__lang_bt_cstr");
  TRY(cg, a64_ldr_imm(cg->code, A64_X1, A64_X22, 8u));
  e_cbnz(cg, A64_X1, have_file);
  e_adrp_add_symbol(cg, A64_X1, "__lang_bt_null");
  bind_label(cg, have_file);
  e_mov_reg(cg, A64_X0, A64_X19);
  e_bl_symbol(cg, "__lang_bt_cstr");
  e_mov_reg(cg, A64_X0, A64_X19);
  e_adrp_add_symbol(cg, A64_X1, "__lang_bt_colon");
  e_bl_symbol(cg, "__lang_bt_cstr");
  e_mov_reg(cg, A64_X0, A64_X19);
  TRY(cg, a64_ldr_imm(cg->code, A64_X1, A64_X22, 24u));
  e_lsl_imm(cg, A64_X1, A64_X1, 32u);
  e_lsr_imm(cg, A64_X1, A64_X1, 32u);
  e_bl_symbol(cg, "__lang_bt_dec");
  e_mov_reg(cg, A64_X0, A64_X19);
  e_adrp_add_symbol(cg, A64_X1, "__lang_bt_colon");
  e_bl_symbol(cg, "__lang_bt_cstr");
  e_mov_reg(cg, A64_X0, A64_X19);
  TRY(cg, a64_ldr_imm(cg->code, A64_X1, A64_X22, 24u));
  e_lsr_imm(cg, A64_X1, A64_X1, 32u);
  e_bl_symbol(cg, "__lang_bt_dec");
  e_mov_reg(cg, A64_X0, A64_X19);
  e_adrp_add_symbol(cg, A64_X1, "__lang_bt_close");
  e_bl_symbol(cg, "__lang_bt_cstr");
  e_cbnz(cg, A64_X20, loop);
  bind_label(cg, done);
  TRY(cg, a64_ldp_post(cg->code, A64_X21, A64_X22, A64_SP, 16));
  TRY(cg, a64_ldp_post(cg->code, A64_X19, A64_X20, A64_SP, 16));
  TRY(cg, a64_ldp_post(cg->code, A64_X29, A64_X30, A64_SP, 16));
  e_ret(cg);
}

static void emit_runtime_helpers(Cg *cg, const LangIrModule *mod) {
  emit_rt_init(cg, mod);
  if (!cg->shared_runtime) {
    if (cg->shadow_enabled) {
      emit_inline_frame_helpers(cg);
    }
    emit_rt_alloc(cg);
    emit_rt_memcpy(cg);
    emit_rt_print_u64(cg);
    emit_rt_print_i64(cg);
    emit_rt_print_u32(cg);
    emit_rt_print_i32(cg);
    emit_rt_print_bool(cg);
    emit_rt_str_concat(cg);
  }
  /* Shared mode routes string equality/ordering through the runtime ABI via
   * adapter wrappers; inline mode keeps the self-contained loops. */
  if (!cg->shared_runtime) {
    emit_rt_str_eq(cg);
    emit_rt_str_cmp(cg);
  }
}

static void emit_trap_block(Cg *cg, A64Label label, const char *msg_symbol,
                            uint64_t msg_len, uint64_t exit_code) {
  bind_label(cg, label);
  emit_write_literal(cg, msg_symbol, msg_len, 2u);
  if (cg->shadow_enabled) {
    e_mov_imm(cg, A64_X0, 2u);
    e_bl_symbol(cg, "__lang_bt_print");
  }
  e_mov_imm(cg, A64_X0, exit_code);
  e_mov_imm(cg, A64_X8, 94u);
  e_svc(cg, 0u);
}

static void emit_shared_fatal_block(Cg *cg, A64Label label,
                                    const char *msg_symbol) {
  bind_label(cg, label);
  e_adrp_add_symbol(cg, A64_X0, msg_symbol);
  e_b_symbol(cg, "lang_rt_fatal");
}

static void emit_shared_trap_block(Cg *cg, A64Label label,
                                   const char *code_symbol,
                                   const char *msg_symbol) {
  bind_label(cg, label);
  e_adrp_add_symbol(cg, A64_X0, code_symbol);
  e_adrp_add_symbol(cg, A64_X1, msg_symbol);
  e_b_symbol(cg, "lang_rt_trap");
}

static void emit_traps(Cg *cg) {
  cg_record_csec(cg, "__lang_traps");
  if (cg->shared_runtime) {
    bind_label(cg, cg->trap_r0001);
    e_b_symbol(cg, "lang_rt_trap_bounds");
    bind_label(cg, cg->trap_r0002);
    e_b_symbol(cg, "lang_rt_trap_overflow");
    bind_label(cg, cg->trap_r0003);
    e_b_symbol(cg, "lang_rt_trap_divzero");
    emit_shared_fatal_block(cg, cg->trap_assert, "lang_msg_assert");
    emit_shared_fatal_block(cg, cg->trap_oom, "lang_msg_oom");
    emit_shared_trap_block(cg, cg->trap_cast, "lang_code_R0002",
                           "lang_msg_cast_range");
    emit_shared_trap_block(cg, cg->trap_contract, "lang_code_R0004",
                           "lang_msg_contract");
    emit_shared_trap_block(cg, cg->trap_null, "lang_code_R0005",
                           "lang_msg_R0005");
    if (cg->emit_view_traps) {
      emit_shared_trap_block(cg, cg->trap_dangling_view, "lang_code_R0007",
                             "lang_msg_R0007");
      emit_shared_trap_block(cg, cg->trap_readonly_view, "lang_code_R0008",
                             "lang_msg_R0008");
    }
    return;
  }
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
  emit_trap_block(cg, cg->trap_null, "lang_msg_R0005",
                  (uint64_t)(sizeof(k_msg_null) - 1u), 101u);
  if (cg->emit_view_traps) {
    emit_trap_block(cg, cg->trap_dangling_view, "lang_msg_R0007",
                    (uint64_t)(sizeof(k_msg_dangling_view) - 1u), 101u);
    emit_trap_block(cg, cg->trap_readonly_view, "lang_msg_R0008",
                    (uint64_t)(sizeof(k_msg_readonly_view) - 1u), 101u);
  }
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
  e_mov_imm(cg, A64_X8, 94u);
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
  free(cg->drelocs);
  for (size_t i = 0; i < cg->n_csyms; i++) {
    free(cg->csyms[i].name);
  }
  free(cg->csyms);
  for (size_t i = 0; i < cg->n_csecs; i++) {
    free(cg->csecs[i].name);
  }
  free(cg->csecs);
  for (size_t i = 0; i < cg->n_dfuncs; i++) {
    free(cg->dfuncs[i].name);
    free(cg->dfuncs[i].params);
    free(cg->dfuncs[i].locals);
    free_lex_blocks(cg->dfuncs[i].blocks, cg->dfuncs[i].n_blocks);
  }
  free(cg->dfuncs);
  free(cg->dline_rows);
  free(cg->dline_ends);
  if (cg->type_pool != NULL && dwarf_type_pool_free != NULL) {
    dwarf_type_pool_free(cg->type_pool);
  }
  free(cg->type_map);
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

static int cg_build_bt_meta(Cg *cg) {
  if (dwarf_bt_meta_build == NULL || cg->n_dfuncs == 0u) {
    return 0;
  }
  size_t nf = cg->n_dfuncs;
  DwarfFuncInfo *fi = (DwarfFuncInfo *)calloc(nf, sizeof(DwarfFuncInfo));
  if (fi == NULL) {
    cg_fail(cg, "out of memory building backtrace metadata");
    return 1;
  }
  for (size_t i = 0u; i < nf; i++) {
    const DFunc *df = &cg->dfuncs[i];
    fi[i].name = df->name;
    fi[i].low_pc = (uint64_t)df->low_off;
    fi[i].high_pc = (uint64_t)df->high_off;
    fi[i].decl_file = 1u;
    fi[i].decl_line = df->decl_line == 0u ? 1u : df->decl_line;
    fi[i].body_pc = (uint64_t)df->body_off;
    fi[i].frame_size = df->frame_size;
  }
  char rel_buf[512];
  const char *src = cg_debug_source_name(cg, rel_buf, sizeof(rel_buf));
  DwarfInfoModule dm;
  memset(&dm, 0, sizeof(dm));
  dm.arch = DWARF_ARCH_AARCH64;
  dm.source_name = src;
  dm.comp_dir = ".";
  dm.text_low = 0u;
  dm.text_high = (uint64_t)a64_code_size(cg->code);
  dm.funcs = fi;
  dm.n_funcs = nf;
  DwarfBtMeta bt;
  memset(&bt, 0, sizeof(bt));
  int rc = dwarf_bt_meta_build(&dm, &bt);
  free(fi);
  if (rc != 0 || bt.len > UINT32_MAX) {
    if (dwarf_bt_meta_free != NULL) dwarf_bt_meta_free(&bt);
    cg_fail(cg, "failed to build backtrace metadata");
    return 1;
  }
  while ((cg->data.len % 8u) != 0u) {
    if (buf_zeros(&cg->data, 1u) != 0) {
      if (dwarf_bt_meta_free != NULL) dwarf_bt_meta_free(&bt);
      cg_fail(cg, "out of memory");
      return 1;
    }
  }
  size_t off = cg->data.len;
  if (buf_append(&cg->data, bt.data, bt.len) != 0) {
    if (dwarf_bt_meta_free != NULL) dwarf_bt_meta_free(&bt);
    cg_fail(cg, "out of memory");
    return 1;
  }
  int ds = cg_add_dsym(cg, "__lang_bt_meta", DS_DATA, off, bt.len);
  if (ds < 0) {
    if (dwarf_bt_meta_free != NULL) dwarf_bt_meta_free(&bt);
    return 1;
  }
  cg->dsyms[ds].global = 1;
  for (size_t i = 0u; i < bt.count; i++) {
    size_t dfi = bt.func_indices[i];
    if (dfi >= cg->n_dfuncs) {
      cg_fail(cg, "backtrace metadata function index out of range");
      goto meta_fail;
    }
    size_t low = cg->dfuncs[dfi].low_off;
    int csym = -1;
    for (size_t k = 0u; k < cg->n_csyms; k++) {
      if (cg->csyms[k].defined && cg->csyms[k].is_func &&
          cg->csyms[k].off == low) {
        csym = (int)k;
        break;
      }
    }
    if (csym < 0) {
      cg_fail(cg, "backtrace metadata function symbol not found");
      goto meta_fail;
    }
    cg_add_dreloc(cg, off + bt.reloc_offsets[i], 1, csym, 0);
  }
  if (dwarf_bt_meta_free != NULL) dwarf_bt_meta_free(&bt);
  return 0;
meta_fail:
  if (dwarf_bt_meta_free != NULL) dwarf_bt_meta_free(&bt);
  return 1;
}

static int cg_build(const LangIrModule *mod, LangIrIssueList *issues,
                    Cg *cg, int need_main, int emit_startup,
                    int shared_runtime) {
  memset(cg, 0, sizeof(*cg));
  cg->issues = issues;
  cg->shared_runtime = shared_runtime;
  cg->shadow_enabled = shared_runtime ? 1 : module_may_trap(mod);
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
  cg->trap_null = cg_new_label(cg);
  cg->trap_dangling_view = cg_new_label(cg);
  cg->trap_readonly_view = cg_new_label(cg);
  cg_init_data(cg, mod);
  cg_init_type_pool(cg, mod);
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
  if (!cg->failed && cg_build_bt_meta(cg) != 0) {
    cg->failed = 1;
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
  DwarfRelocList info_relocs;
  DwarfRelocList eh_frame_relocs;
} DwarfSections;

static void dwarf_sections_free(DwarfSections *d) {
  free(d->info);
  free(d->abbrev);
  free(d->str);
  free(d->eh_frame);
  free(d->info_relocs.v);
  free(d->eh_frame_relocs.v);
  memset(d, 0, sizeof(*d));
}

static int a64_meta_relocs_from_dwarf(const DwarfRelocList *rl,
                                     A64MetaReloc **out, size_t *out_n) {
  *out = NULL;
  *out_n = 0u;
  if (rl == NULL || rl->n == 0u) {
    return 0;
  }
  A64MetaReloc *arr = (A64MetaReloc *)calloc(rl->n, sizeof(A64MetaReloc));
  if (arr == NULL) {
    return 1;
  }
  size_t n = 0u;
  for (size_t i = 0u; i < rl->n; i++) {
    uint8_t tgt = 0u;
    if (rl->v[i].target == DWARF_RELOC_TEXT) {
      tgt = 0u;
    } else if (rl->v[i].target == DWARF_RELOC_ABBREV) {
      tgt = 1u;
    } else if (rl->v[i].target == DWARF_RELOC_STR) {
      tgt = 2u;
    } else if (rl->v[i].target == DWARF_RELOC_LINE) {
      tgt = 3u;
    } else {
      free(arr);
      return 1;
    }
    arr[n].offset = rl->v[i].offset;
    arr[n].size = rl->v[i].size;
    arr[n].target = tgt;
    arr[n].addend = rl->v[i].addend;
    n++;
  }
  *out = arr;
  *out_n = n;
  return 0;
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
  DwarfLexBlock **tblocks = NULL;
  size_t nf = cg->n_dfuncs;
  if (nf > 0u) {
    fi = (DwarfFuncInfo *)calloc(nf, sizeof(DwarfFuncInfo));
    tblocks = (DwarfLexBlock **)calloc(nf, sizeof(DwarfLexBlock *));
    if (fi == NULL || tblocks == NULL) {
      free(fi);
      free(tblocks);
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
      fi[i].ret_type = df->ret_type;
      fi[i].params = df->params;
      fi[i].n_params = df->n_params;
      fi[i].locals = df->locals;
      fi[i].n_locals = df->n_locals;
      if (df->blocks != NULL && df->n_blocks > 0u) {
        if (clone_lex_blocks(df->blocks, df->n_blocks, base,
                             &tblocks[i]) != 0) {
          for (size_t k = 0u; k < i; k++) {
            free_lex_blocks(tblocks[k], cg->dfuncs[k].n_blocks);
          }
          free(tblocks);
          free(fi);
          cg_fail(cg, "out of memory translating DWARF lexical blocks");
          return 1;
        }
        fi[i].blocks = tblocks[i];
        fi[i].n_blocks = df->n_blocks;
      }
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
  mod.type_pool = cg->type_pool;
  int rc = 0;
  if (!for_exec && dwarf_info_build_ex != NULL) {
    DwarfInfoImages imgs;
    memset(&imgs, 0, sizeof(imgs));
    rc = dwarf_info_build_ex(&mod, DWARF_INFO_RELOCATABLE, &imgs);
    if (rc == 0) {
      out->info = imgs.info;
      out->info_len = imgs.info_len;
      out->abbrev = imgs.abbrev;
      out->abbrev_len = imgs.abbrev_len;
      out->str = imgs.str;
      out->str_len = imgs.str_len;
      out->eh_frame = imgs.eh_frame;
      out->eh_frame_len = imgs.eh_frame_len;
      out->info_relocs = imgs.info_relocs;
      out->eh_frame_relocs = imgs.eh_frame_relocs;
      free(imgs.loc);
      free(imgs.loc_relocs.v);
    }
  } else {
    rc = dwarf_info_build(&mod, &out->info, &out->info_len,
                          &out->abbrev, &out->abbrev_len, &out->str,
                          &out->str_len, &out->eh_frame,
                          &out->eh_frame_len);
  }
  if (tblocks != NULL) {
    for (size_t i = 0u; i < nf; i++) {
      if (tblocks[i] != NULL) {
        free_lex_blocks(tblocks[i], cg->dfuncs[i].n_blocks);
      }
    }
    free(tblocks);
  }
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
    syms[k].binding = ds->global ? A64_BIND_GLOBAL : A64_BIND_LOCAL;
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

static char *a64_split_sec_name(const char *prefix, const char *name,
                                size_t suffix) {
  const char *p = prefix != NULL ? prefix : "";
  const char *n = (name != NULL && name[0] != '\0') ? name : "obj";
  size_t plen = strlen(p);
  size_t nlen = strlen(n);
  char *out = (char *)malloc(plen + nlen + 24u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, p, plen);
  for (size_t i = 0u; i < nlen; i++) {
    unsigned char c = (unsigned char)n[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_') {
      out[plen + i] = (char)c;
    } else {
      out[plen + i] = '_';
    }
  }
  if (suffix == 0u) {
    out[plen + nlen] = '\0';
  } else {
    (void)snprintf(out + plen + nlen, 24u, "_%zu", suffix);
  }
  return out;
}

typedef struct SplitObjOut {
  A64TextSection *tsec;
  size_t n_tsec;
  A64DataSection *dsec;
  size_t n_dsec;
  char **dnames;
  size_t n_dnames;
} SplitObjOut;

static void split_obj_out_free(SplitObjOut *so) {
  if (so == NULL) {
    return;
  }
  free(so->tsec);
  free(so->dsec);
  for (size_t i = 0u; i < so->n_dnames; i++) {
    free(so->dnames[i]);
  }
  free(so->dnames);
  memset(so, 0, sizeof(*so));
}

static void split_obj_out_build(Cg *cg, SplitObjOut *so) {
  memset(so, 0, sizeof(*so));
  size_t text_len = a64_code_size(cg->code);
  if (cg->n_csecs > 0u) {
    A64TextSection *ts =
        (A64TextSection *)calloc(cg->n_csecs + 1u, sizeof(A64TextSection));
    if (ts == NULL) {
      cg_fail(cg, "out of memory building code sections");
      return;
    }
    size_t n = 0u;
    if (cg->csecs[0].start > 0u) {
      ts[n].name = ".text.__head";
      ts[n].start = 0u;
      ts[n].end = cg->csecs[0].start;
      ts[n].align = 4u;
      n++;
    }
    for (size_t i = 0u; i < cg->n_csecs; i++) {
      size_t start = cg->csecs[i].start;
      size_t end = (i + 1u < cg->n_csecs) ? cg->csecs[i + 1u].start
                                          : text_len;
      if (end <= start) {
        continue;
      }
      ts[n].name = cg->csecs[i].name;
      ts[n].start = start;
      ts[n].end = end;
      ts[n].align = 4u;
      n++;
    }
    so->tsec = ts;
    so->n_tsec = n;
  }
  /* Per-constant sections in ascending data-offset order. */
  size_t nd = 0u;
  for (size_t i = 0u; i < cg->n_dsyms; i++) {
    if (cg->dsyms[i].sec == DS_DATA && cg->dsyms[i].size > 0u) {
      nd++;
    }
  }
  if (nd == 0u) {
    return;
  }
  size_t *order = (size_t *)calloc(nd, sizeof(size_t));
  char **names = (char **)calloc(nd, sizeof(char *));
  A64DataSection *ds =
      (A64DataSection *)calloc(nd, sizeof(A64DataSection));
  if (order == NULL || names == NULL || ds == NULL) {
    free(order);
    free(names);
    free(ds);
    cg_fail(cg, "out of memory building data sections");
    return;
  }
  size_t k = 0u;
  for (size_t i = 0u; i < cg->n_dsyms; i++) {
    if (cg->dsyms[i].sec == DS_DATA && cg->dsyms[i].size > 0u) {
      order[k++] = i;
    }
  }
  for (size_t i = 1u; i < nd; i++) {
    size_t v = order[i];
    size_t j = i;
    while (j > 0u && (cg->dsyms[order[j - 1u]].off > cg->dsyms[v].off ||
                      (cg->dsyms[order[j - 1u]].off == cg->dsyms[v].off &&
                       order[j - 1u] > v))) {
      order[j] = order[j - 1u];
      j--;
    }
    order[j] = v;
  }
  so->dnames = names;
  so->n_dnames = nd;
  so->dsec = ds;
  so->n_dsec = 0u;
  for (size_t i = 0u; i < nd; i++) {
    const DataSym *sym = &cg->dsyms[order[i]];
    int writable = strcmp(sym->name, "__lang_bt_meta") == 0;
    for (size_t r = 0u; r < cg->n_drelocs && !writable; r++) {
      size_t roff = cg->drelocs[r].off;
      if (roff + 8u > sym->off && roff < sym->off + sym->size) {
        writable = 1;
      }
    }
    char *nm = NULL;
    for (size_t suffix = 0u;; suffix++) {
      nm = a64_split_sec_name(writable ? ".data." : ".rodata.", sym->name,
                              suffix);
      if (nm == NULL) {
        break;
      }
      int clash = 0;
      if (strcmp(nm, ".bss") == 0) {
        clash = 1;
      }
      for (size_t p2 = 0u; p2 < so->n_dsec && !clash; p2++) {
        if (strcmp(so->dsec[p2].name, nm) == 0) {
          clash = 1;
        }
      }
      for (size_t p2 = 0u; p2 < so->n_tsec && !clash; p2++) {
        if (strcmp(so->tsec[p2].name, nm) == 0) {
          clash = 1;
        }
      }
      if (!clash) {
        break;
      }
      free(nm);
      nm = NULL;
      if (suffix > cg->n_dsyms + 8u) {
        break;
      }
    }
    if (nm == NULL) {
      cg_fail(cg, "out of memory naming data sections");
      break;
    }
    names[i] = nm;
    ds[i].name = nm;
    ds[i].writable = writable;
    ds[i].offset = sym->off;
    ds[i].size = sym->size;
    ds[i].align = 8u;
    so->n_dsec = i + 1u;
  }
  free(order);
  if (cg->failed) {
    split_obj_out_free(so);
  }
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
  A64DataReloc *drel = NULL;
  if (cg->n_drelocs > 0u) {
    drel = (A64DataReloc *)calloc(cg->n_drelocs, sizeof(A64DataReloc));
    if (drel == NULL) {
      free(syms);
      if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
      dwarf_sections_free(&dw);
      cg_fail(cg, "out of memory");
      return 1;
    }
    for (size_t i = 0u; i < cg->n_drelocs; i++) {
      const DataLinkReloc *r = &cg->drelocs[i];
      drel[i].offset = (uint64_t)r->off;
      drel[i].symbol_index = (size_t)r->target +
                             (r->target_code ? cg->n_dsyms : 0u);
      if (drel[i].symbol_index >= nsyms) {
        free(drel);
        free(syms);
        if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
        dwarf_sections_free(&dw);
        cg_fail(cg, "data relocation symbol out of range");
        return 1;
      }
      drel[i].addend = r->addend;
    }
  }
  SplitObjOut split;
  split_obj_out_build(cg, &split);
  if (cg->failed) {
    split_obj_out_free(&split);
    free(drel);
    free(syms);
    if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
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
  spec.data_relocs = drel;
  spec.data_reloc_count = cg->n_drelocs;
  spec.text_sections = split.tsec;
  spec.text_section_count = split.n_tsec;
  spec.data_sections = split.dsec;
  spec.data_section_count = split.n_dsec;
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
  DwarfRelocList line_relocs;
  memset(&line_relocs, 0, sizeof(line_relocs));
  if (debug_len > 0u &&
      (dwarf_line_collect_relocs == NULL ||
       dwarf_line_collect_relocs(debug_data, debug_len, &line_relocs) != 0)) {
    cg_fail(cg, "failed to collect .debug_line relocations");
    free(line_relocs.v);
    split_obj_out_free(&split);
    free(drel);
    free(syms);
    if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
    dwarf_sections_free(&dw);
    return 1;
  }
  size_t n_mr_line = 0u, n_mr_info = 0u, n_mr_eh = 0u;
  A64MetaReloc *mr_line = NULL, *mr_info = NULL, *mr_eh = NULL;
  if (a64_meta_relocs_from_dwarf(&line_relocs, &mr_line, &n_mr_line) != 0 ||
      a64_meta_relocs_from_dwarf(&dw.info_relocs, &mr_info, &n_mr_info) != 0 ||
      a64_meta_relocs_from_dwarf(&dw.eh_frame_relocs, &mr_eh, &n_mr_eh) != 0) {
    cg_fail(cg, "failed to prepare AArch64 DWARF relocations");
    free(mr_eh);
    free(mr_info);
    free(mr_line);
    free(line_relocs.v);
    split_obj_out_free(&split);
    free(drel);
    free(syms);
    if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
    dwarf_sections_free(&dw);
    return 1;
  }
  spec.debug_line_relocs = mr_line;
  spec.debug_line_reloc_count = n_mr_line;
  spec.debug_info_relocs = mr_info;
  spec.debug_info_reloc_count = n_mr_info;
  spec.eh_frame_relocs = mr_eh;
  spec.eh_frame_reloc_count = n_mr_eh;
  int rc = a64_emit_object(&spec, out_buf, out_len);
  free(mr_eh);
  free(mr_info);
  free(mr_line);
  free(line_relocs.v);
  split_obj_out_free(&split);
  free(drel);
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
  A64DataReloc *drel = NULL;
  if (cg->n_drelocs > 0u) {
    drel = (A64DataReloc *)calloc(cg->n_drelocs, sizeof(A64DataReloc));
    if (drel == NULL) {
      free(syms);
      if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
      dwarf_sections_free(&dw);
      cg_fail(cg, "out of memory");
      return 1;
    }
    for (size_t i = 0u; i < cg->n_drelocs; i++) {
      const DataLinkReloc *r = &cg->drelocs[i];
      drel[i].offset = (uint64_t)r->off;
      drel[i].symbol_index = (size_t)r->target +
                             (r->target_code ? cg->n_dsyms : 0u);
      if (drel[i].symbol_index >= nsyms) {
        free(drel);
        free(syms);
        if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
        dwarf_sections_free(&dw);
        cg_fail(cg, "data relocation symbol out of range");
        return 1;
      }
      drel[i].addend = r->addend;
    }
  }
  A64ExecSpec spec;
  memset(&spec, 0, sizeof(spec));
  spec.code = cg->code;
  spec.data = cg->data.data;
  spec.data_len = cg->data.len;
  spec.bss_size = cg->bss_len;
  spec.symbols = syms;
  spec.symbol_count = nsyms;
  spec.data_relocs = drel;
  spec.data_reloc_count = cg->n_drelocs;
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
  free(drel);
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
  if (cg_build(mod, issues, &cg, 1, 1, 0) != 0) {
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
               include_startup ? 1 : 0, 0) != 0) {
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

int direct_arm64_emit_object_runtime(const LangIrModule *mod,
                                     int include_startup,
                                     int shared_runtime, uint8_t **out_buf,
                                     size_t *out_len,
                                     LangIrIssueList *issues) {
  if (mod == NULL || out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0;
  Cg cg;
  if (cg_build(mod, issues, &cg, include_startup ? 1 : 0,
               include_startup ? 1 : 0, shared_runtime ? 1 : 0) != 0) {
    return 1;
  }
  int rc = cg_write_object(&cg, out_buf, out_len);
  cg_free(&cg);
  return rc;
}

int direct_arm64_emit_executable_stats(const LangIrModule *mod,
                                       uint8_t **out_buf, size_t *out_len,
                                       LangIrIssueList *issues,
                                       DirectArm64Stats *stats) {
  if (stats != NULL) {
    memset(stats, 0, sizeof(*stats));
  }
  if (mod == NULL || out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0;
  Cg cg;
  if (cg_build(mod, issues, &cg, 1, 1, 0) != 0) {
    return 1;
  }
  int rc = cg_write_executable(&cg, out_buf, out_len);
  if (stats != NULL && rc == 0) {
    stats->tail_calls_native = cg.tail_calls_native;
    stats->loops_vectorized = cg.loops_vectorized;
    stats->vector_packed_elements = cg.vector_packed_elements;
    stats->vector_tail_elements = cg.vector_tail_elements;
    stats->vector_loop_bytes = cg.vector_loop_bytes;
    stats->vector_reduction_loops = cg.vector_reduction_loops;
    stats->vector_reduction_elements = cg.vector_reduction_elements;
  }
  cg_free(&cg);
  return rc;
}

int direct_arm64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                                 size_t *out_len, LangIrIssueList *issues) {
  return direct_arm64_emit_executable_stats(mod, out_buf, out_len, issues,
                                            NULL);
}

void direct_arm64_free(uint8_t *buf) { free(buf); }

