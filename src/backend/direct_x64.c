/*
 * direct_x64.c — direct x86-64 Linux backend for verified LangIrModule.
 *
 * Self-contained: compact x86-64 encoder, SSA/linear-scan register-allocated
 * lowering (with a stack-slot fallback), raw-syscall runtime helpers,
 * GAS-style textual assembly writer, ELF64 relocatable object writer,
 * freestanding ELF64 executable writer and deterministic DWARF v4
 * `.debug_line` emission from LangIrInstr line/column metadata.
 */
#include "direct_x64.h"
#include "vector_loop.h"
#include "../ir/ssa.h"
#include "dwarf_line.h"
#include "dwarf_info.h"
#include "size_pass.h"
#include "ext_abi.h"
#include "../ir/tailcall.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The standalone IR test drivers link direct_x64.c without dwarf_line.c.
 * Weak declarations let those links succeed while the full compiler (which
 * includes dwarf_line.c) uses the real deterministic line-table builder. */
#if defined(__GNUC__)
#define DIRECT_X64_WEAK_DWARF 1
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
extern int dwarf_eh_frame_hdr_build(const uint8_t *eh_frame,
                                    size_t eh_frame_len,
                                    uint64_t eh_frame_vaddr,
                                    uint64_t hdr_vaddr,
                                    uint8_t **out_buf,
                                    size_t *out_len) __attribute__((weak));
extern int dwarf_bt_meta_build(const DwarfInfoModule *mod,
                               DwarfBtMeta *out) __attribute__((weak));
extern void dwarf_bt_meta_free(DwarfBtMeta *m) __attribute__((weak));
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
/* Standalone direct-backend drivers/tests may link direct_x64.c without
 * size_pass.c; weak references let the min-size emitter fall back cleanly. */
extern int size_pass_run(const SpInput *input, SpResult *out)
    __attribute__((weak));
extern void size_pass_result_init(SpResult *result)
    __attribute__((weak));
extern void size_pass_result_free(SpResult *result)
    __attribute__((weak));
#endif

/* ---------------------------------------------------------------------- */
/* Small growable buffers and diagnostics                                 */
/* ---------------------------------------------------------------------- */

typedef struct Buf {
  uint8_t *data;
  size_t len;
  size_t cap;
  int oom; /* sticky allocation-failure flag for oversized writers */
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
  if (extra > (size_t)-1 - b->len) {
    b->oom = 1;
    return -1;
  }
  if (extra <= b->cap - b->len) {
    return 0;
  }
  size_t want = b->cap == 0 ? 256u : b->cap;
  while (want < b->len + extra) {
    if (want > (size_t)-1 / 2u) {
      b->oom = 1;
      return -1;
    }
    want *= 2u;
  }
  uint8_t *grown = (uint8_t *)realloc(b->data, want);
  if (grown == NULL) {
    b->oom = 1;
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

static int buf_u8(Buf *b, uint8_t v) {
  return buf_append(b, &v, 1u);
}

static int buf_u16(Buf *b, uint16_t v) {
  uint8_t t[2];
  t[0] = (uint8_t)(v & 0xffu);
  t[1] = (uint8_t)((v >> 8) & 0xffu);
  return buf_append(b, t, 2u);
}

static int buf_u32(Buf *b, uint32_t v) {
  uint8_t t[4];
  t[0] = (uint8_t)(v & 0xffu);
  t[1] = (uint8_t)((v >> 8) & 0xffu);
  t[2] = (uint8_t)((v >> 16) & 0xffu);
  t[3] = (uint8_t)((v >> 24) & 0xffu);
  return buf_append(b, t, 4u);
}

static int buf_u64(Buf *b, uint64_t v) {
  uint8_t t[8];
  for (int i = 0; i < 8; i++) {
    t[i] = (uint8_t)((v >> (8 * i)) & 0xffu);
  }
  return buf_append(b, t, 8u);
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
  for (int i = 0; i < 8; i++) {
    b->data[off + (size_t)i] = (uint8_t)((v >> (8 * i)) & 0xffu);
  }
}

/* ---------------------------------------------------------------------- */
/* Data sections, symbols, labels, code symbols and fixups                */
/* ---------------------------------------------------------------------- */

typedef enum {
  SEC_RODATA = 0,
  SEC_DATA = 1,
  SEC_BSS = 2,
  SEC_COUNT = 3
} DataSection;

typedef struct DataSym {
  char *name;
  int sec;
  size_t off;
  size_t size;
  size_t align;
  int global;
} DataSym;

typedef struct DataReloc {
  int sec;
  size_t off;
  int target;
  int target_code; /* 1: target is a CodeSym id, 0: DataSym id */
  int64_t addend;
} DataReloc;

typedef struct CodeSym {
  char *name;
  size_t off;
  int defined;
  int global;
  int is_func;
} CodeSym;

typedef enum FixKind {
  FIX_LABEL = 0,
  FIX_CSYM,
  FIX_RIP_DSYM
} FixKind;

typedef struct Fixup {
  int kind;
  size_t off; /* offset within code buffer of the 32-bit field */
  int id;
  int64_t addend;
} Fixup;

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
  uint32_t *saved_regs;
  size_t n_saved;
} DFunc;

/* One emitted code segment.  Every function (and each runtime helper, trap
 * block and the startup stub) is emitted contiguously in the flat code
 * buffer and recorded as a separate ELF `.text.<sanitized>` section for
 * object output, so the linker can garbage-collect and ICF-fold individual
 * functions. */
typedef struct CodeSeg {
  char *name;    /* primary symbol/label name (owned) */
  char *secname; /* ".text.<sanitized>" (owned) */
  size_t start;
  int csym;      /* primary CodeSym id, or -1 for trap blocks */
  int align;
} CodeSeg;

/* Runtime x86-64 CPU feature probing (baseline-safe CPUID/XGETBV only; no
 * compiler -mavx2 flags or auto-vectorized probe code are required). */
static int x64_runtime_has_avx2(void) {
#if (defined(__x86_64__) || defined(__i386__)) && \
    (defined(__GNUC__) || defined(__clang__))
  uint32_t eax = 0u;
  uint32_t ebx = 0u;
  uint32_t ecx = 0u;
  uint32_t edx = 0u;
  __asm__ __volatile__("cpuid"
                       : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                       : "a"(0u), "c"(0u));
  uint32_t max_leaf = eax;
  if (max_leaf < 7u) {
    return 0;
  }
  eax = 1u;
  ecx = 0u;
  __asm__ __volatile__("cpuid"
                       : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                       : "a"(1u), "c"(0u));
  /* OSXSAVE (bit 27) and AVX (bit 28) must both be advertised. */
  if ((ecx & (1u << 27)) == 0u || (ecx & (1u << 28)) == 0u) {
    return 0;
  }
  uint32_t xcr0_lo = 0u;
  uint32_t xcr0_hi = 0u;
  __asm__ __volatile__("xgetbv"
                       : "=a"(xcr0_lo), "=d"(xcr0_hi)
                       : "c"(0u));
  (void)xcr0_hi;
  /* XCR0.SSE (bit 1) and XCR0.AVX (bit 2) must both be enabled. */
  if ((xcr0_lo & 0x6u) != 0x6u) {
    return 0;
  }
  eax = 7u;
  ecx = 0u;
  __asm__ __volatile__("cpuid"
                       : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                       : "a"(7u), "c"(0u));
  /* CPUID.(EAX=7,ECX=0):EBX.AVX2 = bit 5. */
  return (ebx & (1u << 5)) != 0u ? 1 : 0;
#else
  return 0;
#endif
}

typedef struct Cg {
  int shared_runtime; /* call shared librt ABI helpers instead of inline ones */
  int emit_view_traps;
  int need_str_concat;
  int need_str_eq;
  int need_str_cmp;
  int size_mode;      /* -Oz size-oriented instruction selection peepholes */
  size_t isel_peepholes;
  size_t isel_peephole_saved_bytes;
  Buf code;
  Buf text;
  Buf secs[SEC_COUNT];
  DataSym *dsyms;
  size_t n_dsyms;
  size_t cap_dsyms;
  DataReloc *drelocs;
  size_t n_drelocs;
  size_t cap_drelocs;
  CodeSym *csyms;
  size_t n_csyms;
  size_t cap_csyms;
  Fixup *fixups;
  size_t n_fixups;
  size_t cap_fixups;
  size_t *label_off;
  size_t n_labels;
  size_t cap_labels;
  LangIrIssueList *issues;
  int failed;
  /* Well-known data symbol ids. */
  int *str_data;
  int *str_desc;
  int *global_sym;
  size_t n_strings;
  size_t n_globals;
  int ds_heap_cur;
  int ds_heap_end;
  int ds_nl;
  int ds_minus;
  int ds_true;
  int ds_false;
  int ds_msg_r0001;
  int ds_msg_r0002;
  int ds_msg_cast_range;
  int ds_msg_r0003;
  int ds_msg_assert;
  int ds_msg_contract;
  int ds_msg_oom;
  int ds_msg_null;
  int ds_code_r0002;
  int ds_code_r0004;
  int ds_code_r0005;
  int ds_code_r0006;
  int ds_code_r0007;
  int ds_msg_dangling_view;
  int ds_msg_readonly_view;
  size_t len_nl;
  size_t len_true;
  size_t len_false;
  size_t len_r0001;
  size_t len_r0002;
  size_t len_cast_range;
  size_t len_r0003;
  size_t len_assert;
  size_t len_contract;
  size_t len_oom;
  size_t len_null;
  size_t len_dangling_view;
  size_t len_readonly_view;
  /* Count of provably redundant checks elided using IR constant facts. */
  size_t proof_checks_elided;
  /* Deterministic native tail-jump receipt (CALL; RET sites lowered to a
   * frame-teardown jump in the stack or SSA path). */
  size_t tail_calls_native;
  /* Deterministic safe vectorization receipts. */
  int use_avx2; /* host CPUID/override selected AVX2 packed lowering */
  size_t loops_vectorized;
  size_t vector_packed_elements;
  size_t vector_tail_elements;
  size_t vector_loop_bytes;
  size_t vector_avx2_loops;
  size_t vector_avx2_packed_elements;
  size_t vector_avx2_loop_bytes;
  size_t vector_reduction_loops;
  size_t vector_reduction_elements;
  /* Reserved code labels for traps. */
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
  /* Automatic shadow-frame descriptors and inline frame-stack state. */
  int shadow_enabled;
  int cur_shadow;
  unsigned char *shadow_fn;
  int *frame_desc;
  size_t n_frame_desc;
  int ds_shadow_count;
  int ds_shadow_frames;
  int ds_bt_prefix;
  int ds_bt_modsep;
  int ds_bt_open;
  int ds_bt_colon;
  int ds_bt_close;
  int ds_bt_null;
  /* Data section base offsets in the merged executable data segment. */
  size_t sec_base[SEC_COUNT];
  /* DWARF .debug_line source rows, recorded as code is emitted. */
  struct DLineRow *dline_rows;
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
  /* Emitted code segments (per-function sections for object output). */
  CodeSeg *csegs;
  size_t n_csegs;
  size_t cap_csegs;
} Cg;

static void cg_fail(Cg *cg, const char *msg) {
  if (!cg->failed) {
    cg->failed = 1;
    if (cg->issues != NULL) {
      (void)lang_ir_issue_add(cg->issues, "E0000", NULL, SIZE_MAX,
                              "direct x64 backend: %s", msg);
    }
  }
}

/* Resolve the packed-loop ISA: runtime CPUID detection by default, or an
 * explicit LANG_X64_VECTOR_ISA override (auto|sse2|avx2) for reproducible
 * baseline builds and fallback testing. Unsupported/invalid requests fail
 * closed with E0000 instead of emitting instructions the target cannot run. */
static int x64_select_vector_isa(Cg *cg) {
  const char *env = getenv("LANG_X64_VECTOR_ISA");
  int hw = x64_runtime_has_avx2();
  if (env == NULL || strcmp(env, "auto") == 0) {
    cg->use_avx2 = hw;
    return 0;
  }
  if (strcmp(env, "sse2") == 0) {
    cg->use_avx2 = 0;
    return 0;
  }
  if (strcmp(env, "avx2") == 0) {
    if (!hw) {
      cg_fail(cg, "LANG_X64_VECTOR_ISA=avx2 requested but CPU/OS lacks AVX2");
      return 1;
    }
    cg->use_avx2 = 1;
    return 0;
  }
  cg_fail(cg, "invalid LANG_X64_VECTOR_ISA (expected auto|sse2|avx2)");
  return 1;
}

static void cg_textf(Cg *cg, const char *fmt, ...) {
  if (cg->failed) {
    return;
  }
  char tmp[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n < 0) {
    cg_fail(cg, "text formatting failed");
    return;
  }
  if ((size_t)n < sizeof(tmp)) {
    if (buf_append(&cg->text, tmp, (size_t)n) != 0) {
      cg_fail(cg, "out of memory");
    }
    return;
  }
  char *big = (char *)malloc((size_t)n + 1u);
  if (big == NULL) {
    cg_fail(cg, "out of memory");
    return;
  }
  va_start(ap, fmt);
  (void)vsnprintf(big, (size_t)n + 1u, fmt, ap);
  va_end(ap);
  if (buf_append(&cg->text, big, (size_t)n) != 0) {
    cg_fail(cg, "out of memory");
  }
  free(big);
}

static int cg_add_dsym(Cg *cg, const char *name, int sec, size_t off,
                       size_t size, size_t align) {
  if (cg->failed) {
    return -1;
  }
  if (cg->n_dsyms == cg->cap_dsyms) {
    size_t nc = cg->cap_dsyms == 0 ? 32u : cg->cap_dsyms * 2u;
    DataSym *grown =
        (DataSym *)realloc(cg->dsyms, nc * sizeof(DataSym));
    if (grown == NULL) {
      cg_fail(cg, "out of memory");
      return -1;
    }
    cg->dsyms = grown;
    cg->cap_dsyms = nc;
  }
  char *copy = (char *)malloc(strlen(name) + 1u);
  if (copy == NULL) {
    cg_fail(cg, "out of memory");
    return -1;
  }
  strcpy(copy, name);
  int id = (int)cg->n_dsyms;
  cg->dsyms[cg->n_dsyms].name = copy;
  cg->dsyms[cg->n_dsyms].sec = sec;
  cg->dsyms[cg->n_dsyms].off = off;
  cg->dsyms[cg->n_dsyms].size = size;
  cg->dsyms[cg->n_dsyms].align = align == 0u ? 1u : align;
  cg->dsyms[cg->n_dsyms].global = 0;
  cg->n_dsyms++;
  return id;
}

static int cg_data_alloc(Cg *cg, int sec, size_t size, size_t align,
                         const char *name) {
  if (cg->failed) {
    return -1;
  }
  Buf *b = &cg->secs[sec];
  if (align > 1u) {
    size_t rem = b->len % align;
    if (rem != 0u) {
      if (buf_zeros(b, align - rem) != 0) {
        cg_fail(cg, "out of memory");
        return -1;
      }
    }
  }
  size_t off = b->len;
  if (buf_zeros(b, size) != 0) {
    cg_fail(cg, "out of memory");
    return -1;
  }
  return cg_add_dsym(cg, name, sec, off, size, align);
}

static void cg_data_put(Cg *cg, int sec, size_t off, const void *data,
                        size_t n) {
  if (cg->failed || n == 0) {
    return;
  }
  Buf *b = &cg->secs[sec];
  if (off + n > b->len) {
    cg_fail(cg, "internal data patch out of range");
    return;
  }
  memcpy(b->data + off, data, n);
}

static void cg_data_patch64(Cg *cg, int sec, size_t off, uint64_t v) {
  uint8_t t[8];
  for (int i = 0; i < 8; i++) {
    t[i] = (uint8_t)((v >> (8 * i)) & 0xffu);
  }
  cg_data_put(cg, sec, off, t, 8u);
}

static void cg_add_dreloc(Cg *cg, int sec, size_t off, int target,
                          int64_t addend) {
  if (cg->failed) {
    return;
  }
  if (cg->n_drelocs == cg->cap_drelocs) {
    size_t nc = cg->cap_drelocs == 0 ? 16u : cg->cap_drelocs * 2u;
    DataReloc *grown =
        (DataReloc *)realloc(cg->drelocs, nc * sizeof(DataReloc));
    if (grown == NULL) {
      cg_fail(cg, "out of memory");
      return;
    }
    cg->drelocs = grown;
    cg->cap_drelocs = nc;
  }
  cg->drelocs[cg->n_drelocs].sec = sec;
  cg->drelocs[cg->n_drelocs].off = off;
  cg->drelocs[cg->n_drelocs].target = target;
  cg->drelocs[cg->n_drelocs].target_code = 0;
  cg->drelocs[cg->n_drelocs].addend = addend;
  cg->n_drelocs++;
}

static void cg_add_dreloc_code(Cg *cg, int sec, size_t off, int target,
                               int64_t addend) {
  if (cg->failed) {
    return;
  }
  cg_add_dreloc(cg, sec, off, target, addend);
  if (!cg->failed && cg->n_drelocs > 0u) {
    cg->drelocs[cg->n_drelocs - 1u].target_code = 1;
  }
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
    CodeSym *grown =
        (CodeSym *)realloc(cg->csyms, nc * sizeof(CodeSym));
    if (grown == NULL) {
      cg_fail(cg, "out of memory");
      return -1;
    }
    cg->csyms = grown;
    cg->cap_csyms = nc;
  }
  char *copy = (char *)malloc(strlen(name) + 1u);
  if (copy == NULL) {
    cg_fail(cg, "out of memory");
    return -1;
  }
  strcpy(copy, name);
  int id = (int)cg->n_csyms;
  cg->csyms[cg->n_csyms].name = copy;
  cg->csyms[cg->n_csyms].off = SIZE_MAX;
  cg->csyms[cg->n_csyms].defined = 0;
  cg->csyms[cg->n_csyms].global = 0;
  cg->csyms[cg->n_csyms].is_func = 0;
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
  cg->csyms[id].off = cg->code.len;
  cg->csyms[id].defined = 1;
  cg->csyms[id].global = global;
  cg->csyms[id].is_func = is_func;
}

static char *cg_strdup(const char *s) {
  if (s == NULL) {
    s = "";
  }
  size_t n = strlen(s) + 1u;
  char *p = (char *)malloc(n);
  if (p != NULL) {
    memcpy(p, s, n);
  }
  return p;
}

/* Record the start of a new code segment in the flat code buffer.  The
 * segment extends to the next segment start (or the final code length), and
 * its `.text.<sanitized>` section name is unique per primary symbol. */
static void cg_code_seg_add(Cg *cg, const char *name, int csym) {
  if (cg->failed) {
    return;
  }
  if (cg->n_csegs == cg->cap_csegs) {
    size_t nc = cg->cap_csegs == 0 ? 32u : cg->cap_csegs * 2u;
    CodeSeg *grown =
        (CodeSeg *)realloc(cg->csegs, nc * sizeof(CodeSeg));
    if (grown == NULL) {
      cg_fail(cg, "out of memory recording code segments");
      return;
    }
    cg->csegs = grown;
    cg->cap_csegs = nc;
  }
  const char *src = name != NULL ? name : "seg";
  size_t n = strlen(src);
  char *secname = (char *)malloc(sizeof(".text.") + n + 16u);
  char *symname = cg_strdup(src);
  if (secname == NULL || symname == NULL) {
    free(secname);
    free(symname);
    cg_fail(cg, "out of memory recording code segments");
    return;
  }
  size_t pos = 0;
  memcpy(secname, ".text.", 6u);
  pos = 6u;
  if (n == 0u) {
    secname[pos++] = 'f';
  }
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)src[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_') {
      secname[pos++] = (char)c;
    } else {
      secname[pos++] = '_';
    }
  }
  secname[pos] = '\0';
  /* Guard against a sanitized collision by appending the segment index. */
  int clash = 0;
  for (size_t i = 0; i < cg->n_csegs; i++) {
    if (strcmp(cg->csegs[i].secname, secname) == 0) {
      clash = 1;
      break;
    }
  }
  if (clash != 0) {
    pos += (size_t)snprintf(secname + pos, 16u, "_%zu", cg->n_csegs);
  }
  CodeSeg *seg = &cg->csegs[cg->n_csegs++];
  seg->name = symname;
  seg->secname = secname;
  seg->start = cg->code.len;
  seg->csym = csym;
  seg->align = 16;
}

static int cg_begin_code(Cg *cg, const char *name, int global, int is_func) {
  int id = cg_codesym_get(cg, name);
  if (cg->failed) {
    return -1;
  }
  if (global) {
    cg_textf(cg, "\t.globl %s\n", name);
  }
  if (is_func) {
    cg_textf(cg, "\t.type %s, @function\n", name);
  }
  cg_textf(cg, "%s:\n", name);
  cg_codesym_define(cg, id, global, is_func);
  cg_code_seg_add(cg, name, id);
  return id;
}

static size_t cg_code_seg_end(const Cg *cg, size_t idx) {
  if (idx + 1u < cg->n_csegs) {
    return cg->csegs[idx + 1u].start;
  }
  return cg->code.len;
}

/* Locate the code segment containing absolute flat-code offset `off`. */
static int cg_code_seg_for_off(const Cg *cg, size_t off, size_t *local) {
  for (size_t i = 0; i < cg->n_csegs; i++) {
    size_t start = cg->csegs[i].start;
    size_t end = cg_code_seg_end(cg, i);
    if (off >= start && off < end) {
      if (local != NULL) {
        *local = off - start;
      }
      return (int)i;
    }
  }
  return -1;
}

static size_t cg_label_new(Cg *cg) {
  if (cg->failed) {
    return 0;
  }
  if (cg->n_labels == cg->cap_labels) {
    size_t nc = cg->cap_labels == 0 ? 64u : cg->cap_labels * 2u;
    size_t *grown =
        (size_t *)realloc(cg->label_off, nc * sizeof(size_t));
    if (grown == NULL) {
      cg_fail(cg, "out of memory");
      return 0;
    }
    cg->label_off = grown;
    cg->cap_labels = nc;
  }
  size_t id = cg->n_labels++;
  cg->label_off[id] = SIZE_MAX;
  return id;
}

static void cg_label_def(Cg *cg, size_t id) {
  if (cg->failed || id >= cg->n_labels) {
    return;
  }
  cg->label_off[id] = cg->code.len;
  cg_textf(cg, ".L%zu:\n", id);
}

static void cg_add_fixup(Cg *cg, int kind, size_t off, int id,
                         int64_t addend) {
  if (cg->failed) {
    return;
  }
  if (cg->n_fixups == cg->cap_fixups) {
    size_t nc = cg->cap_fixups == 0 ? 64u : cg->cap_fixups * 2u;
    Fixup *grown = (Fixup *)realloc(cg->fixups, nc * sizeof(Fixup));
    if (grown == NULL) {
      cg_fail(cg, "out of memory");
      return;
    }
    cg->fixups = grown;
    cg->cap_fixups = nc;
  }
  cg->fixups[cg->n_fixups].kind = kind;
  cg->fixups[cg->n_fixups].off = off;
  cg->fixups[cg->n_fixups].id = id;
  cg->fixups[cg->n_fixups].addend = addend;
  cg->n_fixups++;
}

/* ---------------------------------------------------------------------- */
/* DWARF .debug_line row collection                                       */
/* ---------------------------------------------------------------------- */

typedef struct DLineRow {
  size_t off; /* offset within .text */
  uint32_t line;
  uint32_t col;
  size_t seq; /* per-function sequence ordinal */
} DLineRow;

/* Record that the code emitted at [off, cg->code.len) corresponds to source
 * line/col of the current function.  Callers only invoke this after an
 * instruction actually emitted bytes, so zero-code instructions (labels,
 * nops, stack pops) never create rows and row addresses are strictly inside
 * the emitted text. */
static void cg_record_line(Cg *cg, size_t off, uint32_t line, uint32_t col) {
  if (cg->failed || line == 0u || off >= cg->code.len) {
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
  cg->dline_ends[cg->n_dline_ends++] = cg->code.len;
}

/* Choose the deterministic logical source name shared by .debug_line and
 * .debug_info: safe relative normalized path, otherwise the leaf of an
 * absolute path, otherwise the fixed fallback "input.lore". */
static const char *cg_debug_source_name(Cg *cg, char *buf, size_t cap) {
  const char *fallback = "input.lore";
  if (cg->source_path == NULL || cg->source_path[0] == '\0' || cap == 0u) {
    return fallback;
  }
  const char *p = cg->source_path;
  int absolute = (*p == '/' || *p == '\\') ? 1 : 0;
  if (dwarf_line_normalize_path == NULL) {
    return fallback;
  }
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
 * .text-relative offsets; for executables they are final virtual addresses. */
static int cg_build_debug_line(Cg *cg, int for_exec, size_t code_file_off,
                               uint8_t **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0u;
#if defined(DIRECT_X64_WEAK_DWARF)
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
  /* Same logical source name policy as .debug_info so decl_file in the
   * subprogram DIEs matches file index 1 in .debug_line. */
  char rel_buf[512];
  const char *debug_file = cg_debug_source_name(cg, rel_buf, sizeof(rel_buf));
  uint32_t file = 0u;
  rc = dwarf_line_add_file(builder, debug_file, &file);
  if (rc != DWARF_LINE_OK) {
    dwarf_line_builder_free(builder);
    cg_fail(cg, "failed to add DWARF debug file");
    return 1;
  }
  uint64_t base = for_exec
                      ? (uint64_t)DIRECT_X64_BASE_VADDR +
                            (uint64_t)code_file_off
                      : 0u;
  uint64_t text_end = base + (uint64_t)cg->code.len;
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
      if (row->off >= cg->code.len) {
        continue; /* clamp: never emit rows past the text end */
      }
      uint64_t addr = base + (uint64_t)row->off;
      if (have_row && addr <= last_addr) {
        continue; /* drop duplicate/backwards addresses */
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
      continue; /* no valid end address inside .text; skip sequence */
    }
    rc = dwarf_line_end_sequence(builder, end_addr);
    if (rc != DWARF_LINE_OK) {
      dwarf_line_builder_free(builder);
      cg_fail(cg, "failed to close DWARF debug line sequence");
      return 1;
    }
  }
  /* Consume any rows whose sequence was not closed (e.g. failed path). */
  uint64_t leftover_last = 0u;
  int have_leftover = 0;
  while (ri < cg->n_dline_rows) {
    const DLineRow *row = &cg->dline_rows[ri++];
    if (row->off >= cg->code.len) {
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
  uint8_t *loc;
  size_t loc_len;
  DwarfRelocList info_relocs;
  DwarfRelocList eh_frame_relocs;
  DwarfRelocList loc_relocs;
} DwarfSections;

static void dwarf_sections_free(DwarfSections *d) {
  free(d->info);
  free(d->abbrev);
  free(d->str);
  free(d->eh_frame);
  free(d->loc);
  free(d->info_relocs.v);
  free(d->eh_frame_relocs.v);
  free(d->loc_relocs.v);
  memset(d, 0, sizeof(*d));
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
                         size_t n_blocks, const uint32_t *saved_regs,
                         size_t n_saved) {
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
  char *copy = (char *)malloc(strlen(src) + 1u);
  if (copy == NULL) {
    cg_fail(cg, "out of memory recording debug functions");
    return;
  }
  memcpy(copy, src, strlen(src) + 1u);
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
  } else {
    n_blocks = (blocks != NULL) ? n_blocks : 0u;
  }
  uint32_t *scopy = NULL;
  if (n_saved > 0u && saved_regs != NULL) {
    scopy = (uint32_t *)calloc(n_saved, sizeof(uint32_t));
    if (scopy == NULL) {
      free(copy);
      free(pcopy);
      free(lcopy);
      free_lex_blocks(bcopy, n_blocks);
      cg_fail(cg, "out of memory recording debug saved registers");
      return;
    }
    memcpy(scopy, saved_regs, n_saved * sizeof(uint32_t));
  } else {
    n_saved = 0u;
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
  df->saved_regs = scopy;
  df->n_saved = n_saved;
}

/* Build deterministic .debug_info/.debug_abbrev/.debug_str/.eh_frame images
 * from the recorded source functions.  Addresses follow the same object
 * (.text-relative) vs executable (final virtual) policy as .debug_line. */
static int cg_build_dwarf_sections(Cg *cg, int for_exec, size_t code_file_off,
                                   DwarfSections *out) {
  memset(out, 0, sizeof(*out));
#if defined(DIRECT_X64_WEAK_DWARF)
  if (dwarf_info_build == NULL) {
    return 0; /* standalone driver without dwarf_info.c */
  }
#endif
  uint64_t base = for_exec
                      ? (uint64_t)DIRECT_X64_BASE_VADDR +
                            (uint64_t)code_file_off
                      : 0u;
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
            free_lex_blocks(tblocks[k], df->n_blocks);
          }
          free(tblocks);
          free(fi);
          cg_fail(cg, "out of memory translating DWARF lexical blocks");
          return 1;
        }
        fi[i].blocks = tblocks[i];
        fi[i].n_blocks = df->n_blocks;
      }
      fi[i].saved_regs = df->saved_regs;
      fi[i].n_saved = df->n_saved;
    }
  }
  char rel_buf[512];
  const char *debug_file = cg_debug_source_name(cg, rel_buf, sizeof(rel_buf));
  DwarfInfoModule mod;
  memset(&mod, 0, sizeof(mod));
  mod.arch = DWARF_ARCH_X86_64;
  mod.source_name = debug_file;
  mod.comp_dir = ".";
  mod.text_low = base;
  mod.text_high = base + (uint64_t)cg->code.len;
  mod.funcs = fi;
  mod.n_funcs = nf;
  mod.type_pool = cg->type_pool;
  int rc = 0;
  if (!for_exec && dwarf_info_build_ex != NULL) {
    DwarfInfoImages imgs;
    memset(&imgs, 0, sizeof(imgs));
    rc = dwarf_info_build_ex(&mod,
                             DWARF_INFO_RELOCATABLE | DWARF_INFO_LOC_LISTS,
                             &imgs);
    if (rc == 0) {
      out->info = imgs.info;
      out->info_len = imgs.info_len;
      out->abbrev = imgs.abbrev;
      out->abbrev_len = imgs.abbrev_len;
      out->str = imgs.str;
      out->str_len = imgs.str_len;
      out->eh_frame = imgs.eh_frame;
      out->eh_frame_len = imgs.eh_frame_len;
      out->loc = imgs.loc;
      out->loc_len = imgs.loc_len;
      out->info_relocs = imgs.info_relocs;
      out->eh_frame_relocs = imgs.eh_frame_relocs;
      out->loc_relocs = imgs.loc_relocs;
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

/* ---------------------------------------------------------------------- */
/* Compact x86-64 encoder (binary + AT&T textual assembly side by side)   */
/* ---------------------------------------------------------------------- */

typedef enum {
  RAX = 0,
  RCX = 1,
  RDX = 2,
  RBX = 3,
  RSP = 4,
  RBP = 5,
  RSI = 6,
  RDI = 7,
  R8 = 8,
  R9 = 9,
  R10 = 10,
  R11 = 11,
  R12 = 12,
  R13 = 13,
  R14 = 14,
  R15 = 15
} Reg;

static const char *const k_reg64[16] = {
    "%rax", "%rcx", "%rdx", "%rbx", "%rsp", "%rbp", "%rsi", "%rdi",
    "%r8",  "%r9",  "%r10", "%r11", "%r12", "%r13", "%r14", "%r15"};
static const char *const k_reg32[16] = {
    "%eax", "%ecx", "%edx", "%ebx", "%esp", "%ebp", "%esi", "%edi",
    "%r8d", "%r9d", "%r10d", "%r11d", "%r12d", "%r13d", "%r14d", "%r15d"};
static const char *const k_reg8[16] = {
    "%al",  "%cl",  "%dl",  "%bl",  "%spl", "%bpl", "%sil", "%dil",
    "%r8b", "%r9b", "%r10b", "%r11b", "%r12b", "%r13b", "%r14b", "%r15b"};
static const char *const k_reg16[16] = {
    "%ax",   "%cx",   "%dx",   "%bx",   "%sp",   "%bp",   "%si",   "%di",
    "%r8w",  "%r9w",  "%r10w", "%r11w", "%r12w", "%r13w", "%r14w", "%r15w"};
static const char *const k_xmm[16] = {
    "%xmm0",  "%xmm1",  "%xmm2",  "%xmm3",  "%xmm4",  "%xmm5",
    "%xmm6",  "%xmm7",  "%xmm8",  "%xmm9",  "%xmm10", "%xmm11",
    "%xmm12", "%xmm13", "%xmm14", "%xmm15"};
static const char *const k_ymm[16] = {
    "%ymm0",  "%ymm1",  "%ymm2",  "%ymm3",  "%ymm4",  "%ymm5",
    "%ymm6",  "%ymm7",  "%ymm8",  "%ymm9",  "%ymm10", "%ymm11",
    "%ymm12", "%ymm13", "%ymm14", "%ymm15"};

/* x86 condition codes. */
typedef enum {
  CC_O = 0,
  CC_NO = 1,
  CC_B = 2,
  CC_AE = 3,
  CC_E = 4,
  CC_NE = 5,
  CC_BE = 6,
  CC_A = 7,
  CC_S = 8,
  CC_NS = 9,
  CC_P = 10,
  CC_NP = 11,
  CC_L = 12,
  CC_GE = 13,
  CC_LE = 14,
  CC_G = 15
} Cc;

static const char *const k_cc_name[16] = {
    "o", "no", "b", "ae", "e", "ne", "be", "a",
    "s", "ns", "p", "np", "l", "ge", "le", "g"};

/* ALU extensions for reg/imm group. */
typedef enum {
  ALU_ADD = 0,
  ALU_OR = 1,
  ALU_AND = 4,
  ALU_SUB = 5,
  ALU_XOR = 6,
  ALU_CMP = 7
} Alu;

typedef enum { SH_SHL = 4, SH_SHR = 5, SH_SAR = 7 } ShiftOp;

static void emit8(Cg *cg, uint8_t b) {
  if (cg->failed) {
    return;
  }
  if (buf_u8(&cg->code, b) != 0) {
    cg_fail(cg, "out of memory");
  }
}

static void emit32(Cg *cg, uint32_t v) {
  if (cg->failed) {
    return;
  }
  if (buf_u32(&cg->code, v) != 0) {
    cg_fail(cg, "out of memory");
  }
}

static void emit_rex(Cg *cg, int w, int r, int x, int b, int force) {
  uint8_t rex = (uint8_t)(0x40 | (w ? 8 : 0) | (((r >> 3) & 1) << 2) |
                          (((x >> 3) & 1) << 1) | ((b >> 3) & 1));
  if (rex != 0x40 || force) {
    emit8(cg, rex);
  }
}

static void emit_modrm_reg(Cg *cg, int regf, int rm) {
  emit8(cg, (uint8_t)(0xC0 | ((regf & 7) << 3) | (rm & 7)));
}

static void emit_modrm_mem(Cg *cg, int regf, Reg base, int32_t disp) {
  int rm = (int)base & 7;
  int mod;
  if (disp == 0 && rm != 5) {
    mod = 0;
  } else if (disp >= -128 && disp <= 127) {
    mod = 1;
  } else {
    mod = 2;
  }
  emit8(cg, (uint8_t)((mod << 6) | ((regf & 7) << 3) | rm));
  if (rm == 4) {
    emit8(cg, 0x24u); /* SIB: base=rsp/r12, no index */
  }
  if (mod == 1) {
    emit8(cg, (uint8_t)(disp & 0xff));
  } else if (mod == 2) {
    emit32(cg, (uint32_t)disp);
  }
}

static void fmt_mem(char *out, size_t cap, Reg base, int32_t disp) {
  if (disp == 0) {
    (void)snprintf(out, cap, "(%s)", k_reg64[base]);
  } else {
    (void)snprintf(out, cap, "%d(%s)", (int)disp, k_reg64[base]);
  }
}

/* movq reg, reg */
static void x_mov_rr(Cg *cg, Reg dst, Reg src) {
  if (cg->size_mode && dst == src) {
    cg->isel_peepholes++;
    cg->isel_peephole_saved_bytes += 3u;
    return; /* self-move is a no-op (flags unaffected) */
  }
  emit_rex(cg, 1, (int)src, 0, (int)dst, 0);
  emit8(cg, 0x89u);
  emit_modrm_reg(cg, (int)src, (int)dst);
  cg_textf(cg, "\tmovq %s, %s\n", k_reg64[src], k_reg64[dst]);
}

/* movl reg, reg (zero-extends to 64 bits) */
static void x_mov_rr32(Cg *cg, Reg dst, Reg src) {
  emit_rex(cg, 0, (int)src, 0, (int)dst, 0);
  emit8(cg, 0x89u);
  emit_modrm_reg(cg, (int)src, (int)dst);
  cg_textf(cg, "\tmovl %s, %s\n", k_reg32[src], k_reg32[dst]);
}

/* movabsq $imm64, reg, with exact value-preserving shorter encodings:
 * - non-negative 32-bit values use movl $imm32, r32 (zero-extends to 64
 *   bits, 5-6 bytes instead of 10);
 * - negative values representable in int32 use movq $imm32, r64 (sign-
 *   extends to 64 bits, 7 bytes instead of 10).
 * The int32 check compares the sign-extended low word back to the original
 * 64-bit value so values with all-ones high bits but a non-negative low
 * word are never mis-encoded. */
static void x_mov_imm64(Cg *cg, Reg dst, uint64_t imm) {
  if (imm <= UINT32_MAX) {
    size_t before = cg->code.len;
    emit_rex(cg, 0, 0, 0, (int)dst, 0);
    emit8(cg, (uint8_t)(0xB8u + ((unsigned)dst & 7u)));
    emit32(cg, (uint32_t)imm);
    size_t after = cg->code.len;
    if (cg->size_mode && after >= before && after - before < 10u) {
      cg->isel_peepholes++;
      cg->isel_peephole_saved_bytes += 10u - (after - before);
    }
    cg_textf(cg, "\tmovl $0x%x, %s\n", (unsigned)(uint32_t)imm,
             k_reg32[dst]);
    return;
  }
  if ((uint64_t)(int64_t)(int32_t)imm == imm) {
    size_t before = cg->code.len;
    emit_rex(cg, 1, 0, 0, (int)dst, 0);
    emit8(cg, 0xC7u);
    emit_modrm_reg(cg, 0, (int)dst);
    emit32(cg, (uint32_t)imm);
    size_t after = cg->code.len;
    if (cg->size_mode && after > before && after - before < 10u) {
      cg->isel_peepholes++;
      cg->isel_peephole_saved_bytes += 10u - (after - before);
    }
    cg_textf(cg, "\tmovq $%d, %s\n", (int)(int32_t)imm, k_reg64[dst]);
    return;
  }
  emit_rex(cg, 1, 0, 0, (int)dst, 0);
  emit8(cg, (uint8_t)(0xB8u + ((unsigned)dst & 7u)));
  for (int i = 0; i < 2; i++) {
    emit32(cg, (uint32_t)((imm >> (32 * i)) & 0xffffffffu));
  }
  cg_textf(cg, "\tmovabsq $0x%llx, %s\n", (unsigned long long)imm,
           k_reg64[dst]);
}

/* movl $imm32, reg32 (zero-extends to 64 bits) */
static void x_mov_imm32(Cg *cg, Reg dst, uint32_t imm) {
  emit_rex(cg, 0, 0, 0, (int)dst, 0);
  emit8(cg, (uint8_t)(0xB8u + ((unsigned)dst & 7u)));
  emit32(cg, imm);
  cg_textf(cg, "\tmovl $0x%x, %s\n", (unsigned)imm, k_reg32[dst]);
}

/* movq disp(base), dst */
static void x_mov_rm(Cg *cg, Reg dst, Reg base, int32_t disp) {
  emit_rex(cg, 1, (int)dst, 0, (int)base, 0);
  emit8(cg, 0x8Bu);
  emit_modrm_mem(cg, (int)dst, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovq %s, %s\n", m, k_reg64[dst]);
}

/* movq src, disp(base) */
static void x_mov_mr(Cg *cg, Reg base, int32_t disp, Reg src) {
  emit_rex(cg, 1, (int)src, 0, (int)base, 0);
  emit8(cg, 0x89u);
  emit_modrm_mem(cg, (int)src, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovq %s, %s\n", k_reg64[src], m);
}

/* movb src8, disp(base) */
static void x_mov_mr8(Cg *cg, Reg base, int32_t disp, Reg src) {
  int force = (int)src >= 4 || (int)base >= 8;
  emit_rex(cg, 0, (int)src, 0, (int)base, force);
  emit8(cg, 0x88u);
  emit_modrm_mem(cg, (int)src, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovb %s, %s\n", k_reg8[src], m);
}

/* movzbl disp(base), dst32 */
static void x_movzx_rm8(Cg *cg, Reg dst, Reg base, int32_t disp) {
  int force = (int)dst >= 8 || (int)base >= 8;
  emit_rex(cg, 0, (int)dst, 0, (int)base, force);
  emit8(cg, 0x0Fu);
  emit8(cg, 0xB6u);
  emit_modrm_mem(cg, (int)dst, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovzbl %s, %s\n", m, k_reg32[dst]);
}

/* movzbl src8, dst32 */
static void x_movzx_rr8(Cg *cg, Reg dst, Reg src) {
  int force = (int)dst >= 8 || (int)src >= 4;
  emit_rex(cg, 0, (int)dst, 0, (int)src, force);
  emit8(cg, 0x0Fu);
  emit8(cg, 0xB6u);
  emit_modrm_reg(cg, (int)dst, (int)src);
  cg_textf(cg, "\tmovzbl %s, %s\n", k_reg8[src], k_reg32[dst]);
}

/* movslq src32, dst64 */
static void x_movsxd(Cg *cg, Reg dst, Reg src) {
  emit_rex(cg, 1, (int)dst, 0, (int)src, 0);
  emit8(cg, 0x63u);
  emit_modrm_reg(cg, (int)dst, (int)src);
  cg_textf(cg, "\tmovslq %s, %s\n", k_reg32[src], k_reg64[dst]);
}

/* movslq disp(base), dst64 */
static void x_movsxd_rm(Cg *cg, Reg dst, Reg base, int32_t disp) {
  emit_rex(cg, 1, (int)dst, 0, (int)base, 0);
  emit8(cg, 0x63u);
  emit_modrm_mem(cg, (int)dst, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovslq %s, %s\n", m, k_reg64[dst]);
}

/* movl disp(base), dst32 (zero-extends to 64 bits) */
static void x_mov_rm32(Cg *cg, Reg dst, Reg base, int32_t disp) {
  emit_rex(cg, 0, (int)dst, 0, (int)base, 0);
  emit8(cg, 0x8Bu);
  emit_modrm_mem(cg, (int)dst, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovl %s, %s\n", m, k_reg32[dst]);
}

/* movl src32, disp(base) */
static void x_mov_mr32(Cg *cg, Reg base, int32_t disp, Reg src) {
  emit_rex(cg, 0, (int)src, 0, (int)base, 0);
  emit8(cg, 0x89u);
  emit_modrm_mem(cg, (int)src, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovl %s, %s\n", k_reg32[src], m);
}

/* movw src16, disp(base) */
static void x_mov_mr16(Cg *cg, Reg base, int32_t disp, Reg src) {
  int force = (int)src >= 4 || (int)base >= 8;
  emit8(cg, 0x66u);
  emit_rex(cg, 0, (int)src, 0, (int)base, force);
  emit8(cg, 0x89u);
  emit_modrm_mem(cg, (int)src, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovw %s, %s\n", k_reg16[src], m);
}

/* movzwl disp(base), dst32 */
static void x_movzx_rm16(Cg *cg, Reg dst, Reg base, int32_t disp) {
  int force = (int)dst >= 8 || (int)base >= 8;
  emit_rex(cg, 0, (int)dst, 0, (int)base, force);
  emit8(cg, 0x0Fu);
  emit8(cg, 0xB7u);
  emit_modrm_mem(cg, (int)dst, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovzwl %s, %s\n", m, k_reg32[dst]);
}

/* movswq disp(base), dst64 */
static void x_movsx_rm16(Cg *cg, Reg dst, Reg base, int32_t disp) {
  emit_rex(cg, 1, (int)dst, 0, (int)base, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0xBFu);
  emit_modrm_mem(cg, (int)dst, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovswq %s, %s\n", m, k_reg64[dst]);
}

/* movsbq disp(base), dst64 */
static void x_movsx_rm8(Cg *cg, Reg dst, Reg base, int32_t disp) {
  emit_rex(cg, 1, (int)dst, 0, (int)base, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0xBEu);
  emit_modrm_mem(cg, (int)dst, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovsbq %s, %s\n", m, k_reg64[dst]);
}

/* Load/store one native heap-cell slot at base + slot.offset. Loads restore
 * the canonical 64-bit operand value. */
static void x_load_cell(Cg *cg, LangIrNativeSlot slot, Reg dst, Reg base) {
  int32_t disp = (int32_t)slot.offset;
  if (slot.width == 8u) {
    x_mov_rm(cg, dst, base, disp);
  } else if (slot.width == 1u) {
    if (slot.is_signed != 0u) {
      x_movsx_rm8(cg, dst, base, disp);
    } else {
      x_movzx_rm8(cg, dst, base, disp);
    }
  } else if (slot.width == 2u) {
    if (slot.is_signed != 0u) {
      x_movsx_rm16(cg, dst, base, disp);
    } else {
      x_movzx_rm16(cg, dst, base, disp);
    }
  } else if (slot.is_signed != 0u) {
    x_movsxd_rm(cg, dst, base, disp);
  } else {
    x_mov_rm32(cg, dst, base, disp);
  }
}

static void x_store_cell(Cg *cg, LangIrNativeSlot slot, Reg base, Reg src) {
  int32_t disp = (int32_t)slot.offset;
  if (slot.width == 8u) {
    x_mov_mr(cg, base, disp, src);
  } else if (slot.width == 1u) {
    x_mov_mr8(cg, base, disp, src);
  } else if (slot.width == 2u) {
    x_mov_mr16(cg, base, disp, src);
  } else {
    x_mov_mr32(cg, base, disp, src);
  }
}

/* Slot of array element `k` relative to the start of the cell. */
static LangIrNativeSlot array_slot_at(LangIrNativeSlot elem, uint64_t k) {
  elem.offset = k * (uint64_t)elem.width;
  return elem;
}

/* leaq disp(base), dst */
static void x_lea(Cg *cg, Reg dst, Reg base, int32_t disp) {
  emit_rex(cg, 1, (int)dst, 0, (int)base, 0);
  emit8(cg, 0x8Du);
  emit_modrm_mem(cg, (int)dst, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tleaq %s, %s\n", m, k_reg64[dst]);
}

/* leaq dsym(%rip), dst; text uses dsym name. */
static void x_lea_rip(Cg *cg, Reg dst, int dsym, int64_t addend) {
  if (cg->failed || dsym < 0 || (size_t)dsym >= cg->n_dsyms) {
    cg_fail(cg, "invalid data symbol reference");
    return;
  }
  emit_rex(cg, 1, (int)dst, 0, 0, 0);
  emit8(cg, 0x8Du);
  /* mod=00, rm=101 => RIP-relative, no SIB. */
  emit8(cg, (uint8_t)(((unsigned)dst & 7u) << 3) | 0x05u);
  size_t off = cg->code.len;
  emit32(cg, 0);
  cg_add_fixup(cg, FIX_RIP_DSYM, off, dsym, addend);
  if (addend != 0) {
    cg_textf(cg, "\tleaq %s%+lld(%%rip), %s\n", cg->dsyms[dsym].name,
             (long long)addend, k_reg64[dst]);
  } else {
    cg_textf(cg, "\tleaq %s(%%rip), %s\n", cg->dsyms[dsym].name,
             k_reg64[dst]);
  }
}

/* ALU reg, reg: dst = dst op src (or compare dst - src). */
static void x_alu_rr(Cg *cg, Alu op, int is64, Reg dst, Reg src) {
  uint8_t opcode;
  const char *mn;
  switch (op) {
    case ALU_ADD:
      opcode = 0x01u;
      mn = "add";
      break;
    case ALU_OR:
      opcode = 0x09u;
      mn = "or";
      break;
    case ALU_AND:
      opcode = 0x21u;
      mn = "and";
      break;
    case ALU_SUB:
      opcode = 0x29u;
      mn = "sub";
      break;
    case ALU_XOR:
      opcode = 0x31u;
      mn = "xor";
      break;
    default:
      opcode = 0x39u;
      mn = "cmp";
      break;
  }
  emit_rex(cg, is64 ? 1 : 0, (int)src, 0, (int)dst, 0);
  emit8(cg, opcode);
  emit_modrm_reg(cg, (int)src, (int)dst);
  if (is64) {
    cg_textf(cg, "\t%sq %s, %s\n", mn, k_reg64[src], k_reg64[dst]);
  } else {
    cg_textf(cg, "\t%sl %s, %s\n", mn, k_reg32[src], k_reg32[dst]);
  }
}

static void x_test_rr(Cg *cg, int is64, Reg dst, Reg src);

/* ALU imm32, reg (sign-extended imm8 form in -Oz size mode when it fits;
 * `cmp reg, 0` becomes the shorter `test reg, reg`, whose flags are
 * identical for all consumers: ZF/SF/PF from the value, CF=OF=0). */
static void x_alu_imm(Cg *cg, Alu op, int is64, Reg dst, int32_t imm) {
  if (cg->size_mode && op == ALU_CMP && imm == 0) {
    size_t before = cg->code.len;
    x_test_rr(cg, is64, dst, dst);
    size_t after = cg->code.len;
    size_t baseline = 3u + (is64 ? 1u : 0u);
    if (after >= before && after - before < baseline) {
      cg->isel_peepholes++;
      cg->isel_peephole_saved_bytes += baseline - (after - before);
    }
    return;
  }
  int use_imm8 = cg->size_mode && imm >= -128 && imm <= 127;
  emit_rex(cg, is64 ? 1 : 0, 0, 0, (int)dst, 0);
  if (use_imm8) {
    emit8(cg, 0x83u);
    emit_modrm_reg(cg, (int)op, (int)dst);
    emit8(cg, (uint8_t)(int8_t)imm);
    cg->isel_peepholes++;
    cg->isel_peephole_saved_bytes += 3u;
  } else {
    emit8(cg, 0x81u);
    emit_modrm_reg(cg, (int)op, (int)dst);
    emit32(cg, (uint32_t)imm);
  }
  const char *mn = op == ALU_ADD   ? "add"
                   : op == ALU_OR  ? "or"
                   : op == ALU_AND ? "and"
                   : op == ALU_SUB ? "sub"
                   : op == ALU_XOR ? "xor"
                                   : "cmp";
  if (is64) {
    cg_textf(cg, "\t%sq $%d, %s\n", mn, (int)imm, k_reg64[dst]);
  } else {
    cg_textf(cg, "\t%sl $%d, %s\n", mn, (int)imm, k_reg32[dst]);
  }
}

/* test reg, reg */
static void x_test_rr(Cg *cg, int is64, Reg dst, Reg src) {
  emit_rex(cg, is64 ? 1 : 0, (int)src, 0, (int)dst, 0);
  emit8(cg, 0x85u);
  emit_modrm_reg(cg, (int)src, (int)dst);
  if (is64) {
    cg_textf(cg, "\ttestq %s, %s\n", k_reg64[src], k_reg64[dst]);
  } else {
    cg_textf(cg, "\ttestl %s, %s\n", k_reg32[src], k_reg32[dst]);
  }
}

/* imul src, dst */
static void x_imul_rr(Cg *cg, int is64, Reg dst, Reg src) {
  emit_rex(cg, is64 ? 1 : 0, (int)dst, 0, (int)src, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0xAFu);
  emit_modrm_reg(cg, (int)dst, (int)src);
  if (is64) {
    cg_textf(cg, "\timulq %s, %s\n", k_reg64[src], k_reg64[dst]);
  } else {
    cg_textf(cg, "\timull %s, %s\n", k_reg32[src], k_reg32[dst]);
  }
}

/* not / neg */
static void x_unary(Cg *cg, int ext, int is64, Reg dst, const char *mn) {
  emit_rex(cg, is64 ? 1 : 0, 0, 0, (int)dst, 0);
  emit8(cg, 0xF7u);
  emit_modrm_reg(cg, ext, (int)dst);
  if (is64) {
    cg_textf(cg, "\t%sq %s\n", mn, k_reg64[dst]);
  } else {
    cg_textf(cg, "\t%sl %s\n", mn, k_reg32[dst]);
  }
}

/* idiv/div reg */
static void x_div_rr(Cg *cg, int is64, int is_signed, Reg divisor) {
  emit_rex(cg, is64 ? 1 : 0, 0, 0, (int)divisor, 0);
  emit8(cg, 0xF7u);
  emit_modrm_reg(cg, is_signed ? 7 : 6, (int)divisor);
  if (is_signed) {
    cg_textf(cg, "\t%s %s\n", is64 ? "idivq" : "idivl",
             is64 ? k_reg64[divisor] : k_reg32[divisor]);
  } else {
    cg_textf(cg, "\t%s %s\n", is64 ? "divq" : "divl",
             is64 ? k_reg64[divisor] : k_reg32[divisor]);
  }
}

/* shift by CL */
static void x_shift_cl(Cg *cg, ShiftOp op, int is64, Reg dst) {
  emit_rex(cg, is64 ? 1 : 0, 0, 0, (int)dst, 0);
  emit8(cg, 0xD3u);
  emit_modrm_reg(cg, (int)op, (int)dst);
  const char *mn = op == SH_SHL ? "shl" : (op == SH_SHR ? "shr" : "sar");
  if (is64) {
    cg_textf(cg, "\t%sq %%cl, %s\n", mn, k_reg64[dst]);
  } else {
    cg_textf(cg, "\t%sl %%cl, %s\n", mn, k_reg32[dst]);
  }
}

/* shift by imm8 (implicit count 1 form in -Oz size mode; count 0 is a
 * no-op that leaves flags unchanged on x86, so it is elided entirely). */
static void x_shift_imm(Cg *cg, ShiftOp op, int is64, Reg dst,
                        uint8_t imm) {
  if (cg->size_mode && imm == 0u) {
    cg->isel_peepholes++;
    cg->isel_peephole_saved_bytes += 4u;
    return;
  }
  emit_rex(cg, is64 ? 1 : 0, 0, 0, (int)dst, 0);
  if (cg->size_mode && imm == 1u) {
    emit8(cg, 0xD1u);
    emit_modrm_reg(cg, (int)op, (int)dst);
    cg->isel_peepholes++;
    cg->isel_peephole_saved_bytes += 1u;
  } else {
    emit8(cg, 0xC1u);
    emit_modrm_reg(cg, (int)op, (int)dst);
    emit8(cg, imm);
  }
  const char *mn = op == SH_SHL ? "shl" : (op == SH_SHR ? "shr" : "sar");
  if (is64) {
    cg_textf(cg, "\t%sq $%u, %s\n", mn, (unsigned)imm, k_reg64[dst]);
  } else {
    cg_textf(cg, "\t%sl $%u, %s\n", mn, (unsigned)imm, k_reg32[dst]);
  }
}

/* setcc reg8 */
static void x_setcc(Cg *cg, Cc cc, Reg dst) {
  int force = (int)dst >= 4;
  emit_rex(cg, 0, 0, 0, (int)dst, force);
  emit8(cg, 0x0Fu);
  emit8(cg, (uint8_t)(0x90u + (unsigned)cc));
  emit_modrm_reg(cg, 0, (int)dst);
  cg_textf(cg, "\tset%s %s\n", k_cc_name[cc], k_reg8[dst]);
}

/* jmp/jcc rel32 to local label */
static void x_jmp_label(Cg *cg, size_t label) {
  emit8(cg, 0xE9u);
  size_t off = cg->code.len;
  emit32(cg, 0);
  cg_add_fixup(cg, FIX_LABEL, off, (int)label, 0);
  cg_textf(cg, "\tjmp .L%zu\n", label);
}

static void x_jcc_label(Cg *cg, Cc cc, size_t label) {
  emit8(cg, 0x0Fu);
  emit8(cg, (uint8_t)(0x80u + (unsigned)cc));
  size_t off = cg->code.len;
  emit32(cg, 0);
  cg_add_fixup(cg, FIX_LABEL, off, (int)label, 0);
  cg_textf(cg, "\tj%s .L%zu\n", k_cc_name[cc], label);
}

/* leaq sym(%rip), dst */
static void x_lea_csym(Cg *cg, Reg dst, const char *name) {
  int id = cg_codesym_get(cg, name);
  if (cg->failed) {
    return;
  }
  emit_rex(cg, 1, (int)dst, 0, 0, 0);
  emit8(cg, 0x8Du);
  emit8(cg, (uint8_t)(((unsigned)dst & 7u) << 3) | 0x05u);
  size_t off = cg->code.len;
  emit32(cg, 0);
  cg_add_fixup(cg, FIX_CSYM, off, id, 0);
  cg_textf(cg, "\tleaq %s(%%rip), %s\n", name, k_reg64[dst]);
}

/* call symbol */
static void x_call_name(Cg *cg, const char *name) {
  int id = cg_codesym_get(cg, name);
  if (cg->failed) {
    return;
  }
  emit8(cg, 0xE8u);
  size_t off = cg->code.len;
  emit32(cg, 0);
  cg_add_fixup(cg, FIX_CSYM, off, id, 0);
  cg_textf(cg, "\tcall %s\n", name);
}

/* call *reg (64-bit indirect call) */
static void x_call_rr(Cg *cg, Reg r) {
  if (cg->failed) {
    return;
  }
  if ((unsigned)r >= 8u) {
    emit8(cg, 0x41u);
  }
  emit8(cg, 0xFFu);
  emit8(cg, (uint8_t)(0xD0u | ((unsigned)r & 7u)));
  cg_textf(cg, "\tcall *%s\n", k_reg64[r]);
}

/* tail-jump to symbol */
static void x_jmp_name(Cg *cg, const char *name) {
  int id = cg_codesym_get(cg, name);
  if (cg->failed) {
    return;
  }
  emit8(cg, 0xE9u);
  size_t off = cg->code.len;
  emit32(cg, 0);
  cg_add_fixup(cg, FIX_CSYM, off, id, 0);
  cg_textf(cg, "\tjmp %s\n", name);
}

/* Shared-runtime entry call for the inline allocator helper: in shared mode
 * call lang_rt_alloc directly and preserve the inline helper's trap-on-OOM
 * contract (lang_rt_alloc returns NULL on allocation failure). */
static void x_emit_alloc_call(Cg *cg) {
  if (cg->shared_runtime) {
    x_call_name(cg, "lang_rt_alloc");
    x_test_rr(cg, 1, RAX, RAX);
    x_jcc_label(cg, CC_E, cg->lbl_trap_oom);
  } else {
    x_call_name(cg, "__lang_rt_alloc");
  }
}

/* str_len in shared mode calls lang_rt_str_len with the descriptor's
 * {data,len} pair by value, matching the shared ABI. */
static void x_emit_str_len_call(Cg *cg, Reg desc) {
  if (cg->shared_runtime) {
    x_mov_rm(cg, RDI, desc, 0);
    x_mov_rm(cg, RSI, desc, 8);
    x_call_name(cg, "lang_rt_str_len");
    x_mov_rr32(cg, RAX, RAX);
  } else {
    x_mov_rm(cg, RAX, desc, 8);
    x_mov_rr32(cg, RAX, RAX);
  }
}

static void x_ret(Cg *cg) {
  emit8(cg, 0xC3u);
  cg_textf(cg, "\tret\n");
}

static void x_push(Cg *cg, Reg r) {
  emit_rex(cg, 0, 0, 0, (int)r, 0);
  emit8(cg, (uint8_t)(0x50u + ((unsigned)r & 7u)));
  cg_textf(cg, "\tpushq %s\n", k_reg64[r]);
}

static void x_pop(Cg *cg, Reg r) {
  emit_rex(cg, 0, 0, 0, (int)r, 0);
  emit8(cg, (uint8_t)(0x58u + ((unsigned)r & 7u)));
  cg_textf(cg, "\tpopq %s\n", k_reg64[r]);
}

static void x_syscall(Cg *cg) {
  emit8(cg, 0x0Fu);
  emit8(cg, 0x05u);
  cg_textf(cg, "\tsyscall\n");
}

static void x_rep_movsb(Cg *cg) {
  emit8(cg, 0xF3u);
  emit8(cg, 0xA4u);
  cg_textf(cg, "\trep movsb\n");
}

/* SSE2 moves/conversions.  All helpers accept the full XMM0..XMM15 set
 * and set REX.R/REX.B from the extended register numbers. */
static int xmm_valid(Cg *cg, int xmm) {
  if (xmm < 0 || xmm >= 16) {
    cg_fail(cg, "invalid XMM register index");
    return 0;
  }
  return 1;
}

static void x_movq_gpr_xmm(Cg *cg, Reg gpr, int xmm) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  emit8(cg, 0x66u);
  emit_rex(cg, 1, xmm, 0, (int)gpr, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0x6Eu);
  emit_modrm_reg(cg, xmm & 15, (int)gpr & 15);
  cg_textf(cg, "\tmovq %s, %s\n", k_reg64[gpr], k_xmm[xmm]);
}

static void x_movq_xmm_gpr(Cg *cg, int xmm, Reg gpr) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  emit8(cg, 0x66u);
  emit_rex(cg, 1, xmm, 0, (int)gpr, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0x7Eu);
  emit_modrm_reg(cg, xmm & 15, (int)gpr & 15);
  cg_textf(cg, "\tmovq %s, %s\n", k_xmm[xmm], k_reg64[gpr]);
}

static void x_sse_arith(Cg *cg, uint8_t opcode, const char *mn, int dst,
                        int src) {
  if (!xmm_valid(cg, dst) || !xmm_valid(cg, src)) {
    return;
  }
  emit8(cg, 0xF2u);
  emit_rex(cg, 0, dst, 0, src, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, opcode);
  emit_modrm_reg(cg, dst & 15, src & 15);
  cg_textf(cg, "\t%s %s, %s\n", mn, k_xmm[src], k_xmm[dst]);
}

static void x_ucomisd(Cg *cg, int lhs, int rhs) {
  if (!xmm_valid(cg, lhs) || !xmm_valid(cg, rhs)) {
    return;
  }
  emit8(cg, 0x66u);
  emit_rex(cg, 0, lhs, 0, rhs, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0x2Eu);
  emit_modrm_reg(cg, lhs & 15, rhs & 15);
  cg_textf(cg, "\tucomisd %s, %s\n", k_xmm[rhs], k_xmm[lhs]);
}

/* cvtsi2sd: signed int (gpr) -> f64 (xmm). gpr64 selects 64-bit source. */
static void x_cvtsi2sd(Cg *cg, int xmm, Reg gpr, int gpr64) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  emit8(cg, 0xF2u);
  emit_rex(cg, gpr64 ? 1 : 0, xmm, 0, (int)gpr, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0x2Au);
  emit_modrm_reg(cg, xmm & 15, (int)gpr & 15);
  cg_textf(cg, "\tcvtsi2s%s %s, %s\n", gpr64 ? "dq" : "dl",
           gpr64 ? k_reg64[gpr] : k_reg32[gpr], k_xmm[xmm]);
}

/* cvttsd2si: f64 (xmm) -> signed int (gpr). gpr64 selects 64-bit dest. */
static void x_cvttsd2si(Cg *cg, Reg gpr, int gpr64, int xmm) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  emit8(cg, 0xF2u);
  emit_rex(cg, gpr64 ? 1 : 0, (int)gpr, 0, xmm, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0x2Cu);
  emit_modrm_reg(cg, (int)gpr & 15, xmm & 15);
  cg_textf(cg, "\tcvttsd2s%s %s, %s\n", gpr64 ? "iq" : "il", k_xmm[xmm],
           gpr64 ? k_reg64[gpr] : k_reg32[gpr]);
}

/* Scalar float/double conversions (dst/src xmm). */
static void x_sse_cvt(Cg *cg, uint8_t prefix, uint8_t opcode,
                      const char *mn, int dst, int src) {
  if (!xmm_valid(cg, dst) || !xmm_valid(cg, src)) {
    return;
  }
  emit8(cg, prefix);
  emit_rex(cg, 0, dst, 0, src, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, opcode);
  emit_modrm_reg(cg, dst & 15, src & 15);
  cg_textf(cg, "\t%s %s, %s\n", mn, k_xmm[src], k_xmm[dst]);
}

static void x_cvtsd2ss(Cg *cg, int dst, int src) {
  x_sse_cvt(cg, 0xF2u, 0x5Au, "cvtsd2ss", dst, src);
}

static void x_cvtss2sd(Cg *cg, int dst, int src) {
  x_sse_cvt(cg, 0xF3u, 0x5Au, "cvtss2sd", dst, src);
}

/* SSE2 packed / 128-bit helpers used by the safe vector loop fast path. */
static void x_movdqu_load(Cg *cg, int xmm, Reg base, int32_t disp) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  emit8(cg, 0xF3u);
  emit_rex(cg, 0, xmm, 0, (int)base, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0x6Fu);
  emit_modrm_mem(cg, xmm & 15, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovdqu %s, %s\n", m, k_xmm[xmm]);
}

static void x_movdqu_store(Cg *cg, Reg base, int32_t disp, int xmm) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  emit8(cg, 0xF3u);
  emit_rex(cg, 0, xmm, 0, (int)base, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0x7Fu);
  emit_modrm_mem(cg, xmm & 15, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovdqu %s, %s\n", k_xmm[xmm], m);
}

static void x_movq_load_mem(Cg *cg, int xmm, Reg base, int32_t disp) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  emit8(cg, 0xF3u);
  emit_rex(cg, 0, xmm, 0, (int)base, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0x7Eu);
  emit_modrm_mem(cg, xmm & 15, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovq %s, %s\n", m, k_xmm[xmm]);
}

static void x_movq_store_mem(Cg *cg, Reg base, int32_t disp, int xmm) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  emit8(cg, 0x66u);
  emit_rex(cg, 0, xmm, 0, (int)base, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0xD6u);
  emit_modrm_mem(cg, xmm & 15, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tmovq %s, %s\n", k_xmm[xmm], m);
}

/* Packed double arithmetic: 66 [REX] 0F opcode /r (dst = dst op src). */
static void x_sse_packed_fp(Cg *cg, uint8_t opcode, const char *mn, int dst,
                            int src) {
  if (!xmm_valid(cg, dst) || !xmm_valid(cg, src)) {
    return;
  }
  emit8(cg, 0x66u);
  emit_rex(cg, 0, dst, 0, src, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, opcode);
  emit_modrm_reg(cg, dst & 15, src & 15);
  cg_textf(cg, "\t%s %s, %s\n", mn, k_xmm[src], k_xmm[dst]);
}

/* Packed 128-bit integer/bitwise op: 66 [REX] 0F opcode /r. */
static void x_sse_packed_int(Cg *cg, uint8_t opcode, const char *mn, int dst,
                             int src) {
  x_sse_packed_fp(cg, opcode, mn, dst, src);
}

static void x_movapd(Cg *cg, int dst, int src) {
  x_sse_packed_fp(cg, 0x28u, "movapd", dst, src);
}

/* Packed 128-bit immediate shift: 66 [REX] 0F opcode /ext ib (opcode 0x73
 * for psllq/psrlq, 0x72 for psrad). */
static void x_sse_shift_imm_op(Cg *cg, uint8_t opcode, int ext, const char *mn,
                               int xmm, uint8_t imm) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  emit8(cg, 0x66u);
  emit_rex(cg, 0, 0, 0, xmm, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, opcode);
  emit_modrm_reg(cg, ext, xmm & 15);
  emit8(cg, imm);
  cg_textf(cg, "\t%s $%u, %s\n", mn, (unsigned)imm, k_xmm[xmm]);
}

static void x_unpcklpd(Cg *cg, int dst, int src) {
  x_sse_packed_fp(cg, 0x14u, "unpcklpd", dst, src);
}

static void x_movmskpd(Cg *cg, Reg gpr, int xmm) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  emit8(cg, 0x66u);
  emit_rex(cg, 1, (int)gpr, 0, xmm, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0x50u);
  emit_modrm_reg(cg, (int)gpr & 15, xmm & 15);
  cg_textf(cg, "\tmovmskpd %s, %s\n", k_xmm[xmm], k_reg64[gpr]);
}

/* pshufd imm8, src, dst: 66 [REX] 0F 70 /r ib */
static void x_pshufd(Cg *cg, int dst, int src, uint8_t imm) {
  if (!xmm_valid(cg, dst) || !xmm_valid(cg, src)) {
    return;
  }
  emit8(cg, 0x66u);
  emit_rex(cg, 0, dst, 0, src, 0);
  emit8(cg, 0x0Fu);
  emit8(cg, 0x70u);
  emit_modrm_reg(cg, dst & 15, src & 15);
  emit8(cg, imm);
  cg_textf(cg, "\tpshufd $%u, %s, %s\n", (unsigned)imm, k_xmm[src],
           k_xmm[dst]);
}


/* AVX/AVX2 VEX-encoded 256-bit helpers used by the safe packed-loop path.
 * All instructions are emitted as explicit 3-byte VEX prefixes so extended
 * YMM registers and maps 0F/0F38 are encoded uniformly and deterministically. */
static void x_vex3(Cg *cg, int map, int w, int pp, int l, int vvvv,
                   int reg, int x, int b) {
  emit8(cg, 0xC4u);
  emit8(cg, (uint8_t)(((((reg >> 3) & 1) ^ 1) << 7) |
                      ((((x >> 3) & 1) ^ 1) << 6) |
                      ((((b >> 3) & 1) ^ 1) << 5) | (map & 0x1f)));
  emit8(cg, (uint8_t)(((w & 1) << 7) | (((~vvvv) & 0x0f) << 3) |
                      ((l & 1) << 2) | (pp & 3)));
}

static void x_avx_rr3(Cg *cg, int map, int w, int pp, uint8_t opcode,
                      const char *mn, int dst, int src1, int src2) {
  if (!xmm_valid(cg, dst) || !xmm_valid(cg, src1) ||
      !xmm_valid(cg, src2)) {
    return;
  }
  x_vex3(cg, map, w, pp, 1, src1, dst, 0, src2);
  emit8(cg, opcode);
  emit_modrm_reg(cg, dst & 15, src2 & 15);
  cg_textf(cg, "\t%s %s, %s, %s\n", mn, k_ymm[src2], k_ymm[src1],
           k_ymm[dst]);
}

static void x_avx_rr3_imm(Cg *cg, int map, int w, int pp, uint8_t opcode,
                          const char *mn, int dst, int src1, int src2,
                          uint8_t imm) {
  if (!xmm_valid(cg, dst) || !xmm_valid(cg, src1) ||
      !xmm_valid(cg, src2)) {
    return;
  }
  x_vex3(cg, map, w, pp, 1, src1, dst, 0, src2);
  emit8(cg, opcode);
  emit_modrm_reg(cg, dst & 15, src2 & 15);
  emit8(cg, imm);
  cg_textf(cg, "\t%s $%u, %s, %s, %s\n", mn, (unsigned)imm, k_ymm[src2],
           k_ymm[src1], k_ymm[dst]);
}

static void x_avx_rr2(Cg *cg, int map, int w, int pp, uint8_t opcode,
                      const char *mn, int dst, int src) {
  if (!xmm_valid(cg, dst) || !xmm_valid(cg, src)) {
    return;
  }
  x_vex3(cg, map, w, pp, 1, 0, dst, 0, src);
  emit8(cg, opcode);
  emit_modrm_reg(cg, dst & 15, src & 15);
  cg_textf(cg, "\t%s %s, %s\n", mn, k_ymm[src], k_ymm[dst]);
}

static void x_avx_load256(Cg *cg, int ymm, Reg base, int32_t disp) {
  if (!xmm_valid(cg, ymm)) {
    return;
  }
  x_vex3(cg, 1, 0, 2, 1, 0, ymm, 0, (int)base);
  emit8(cg, 0x6Fu);
  emit_modrm_mem(cg, ymm & 15, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tvmovdqu %s, %s\n", m, k_ymm[ymm]);
}

static void x_avx_store256(Cg *cg, Reg base, int32_t disp, int ymm) {
  if (!xmm_valid(cg, ymm)) {
    return;
  }
  x_vex3(cg, 1, 0, 2, 1, 0, ymm, 0, (int)base);
  emit8(cg, 0x7Fu);
  emit_modrm_mem(cg, ymm & 15, base, disp);
  char m[48];
  fmt_mem(m, sizeof(m), base, disp);
  cg_textf(cg, "\tvmovdqu %s, %s\n", k_ymm[ymm], m);
}

static void x_avx_movq_gpr_xmm(Cg *cg, Reg gpr, int xmm) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  x_vex3(cg, 1, 1, 1, 0, 0, xmm, 0, (int)gpr);
  emit8(cg, 0x6Eu);
  emit_modrm_reg(cg, xmm & 15, (int)gpr & 15);
  cg_textf(cg, "\tvmovq %s, %s\n", k_reg64[gpr], k_xmm[xmm]);
}

static void x_avx_movq_xmm_gpr(Cg *cg, int xmm, Reg gpr) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  x_vex3(cg, 1, 1, 1, 0, 0, xmm, 0, (int)gpr);
  emit8(cg, 0x7Eu);
  emit_modrm_reg(cg, xmm & 15, (int)gpr & 15);
  cg_textf(cg, "\tvmovq %s, %s\n", k_xmm[xmm], k_reg64[gpr]);
}

static void x_avx_extract128(Cg *cg, int dst_xmm, int src_ymm, uint8_t imm) {
  if (!xmm_valid(cg, dst_xmm) || !xmm_valid(cg, src_ymm)) {
    return;
  }
  x_vex3(cg, 3, 0, 1, 1, 0, src_ymm, 0, dst_xmm);
  emit8(cg, 0x39u);
  emit_modrm_reg(cg, src_ymm, dst_xmm);
  emit8(cg, imm);
  cg_textf(cg, "\tvextracti128 $%u, %s, %s\n", (unsigned)imm,
           k_ymm[src_ymm], k_xmm[dst_xmm]);
}

static void x_avx_extractq(Cg *cg, Reg gpr, int xmm, uint8_t imm) {
  if (!xmm_valid(cg, xmm)) {
    return;
  }
  x_vex3(cg, 3, 1, 1, 0, 0, xmm, 0, (int)gpr);
  emit8(cg, 0x16u);
  emit_modrm_reg(cg, xmm, (int)gpr);
  emit8(cg, imm);
  cg_textf(cg, "\tvpextrq $%u, %s, %s\n", (unsigned)imm, k_xmm[xmm],
           k_reg64[gpr]);
}

static void x_avx_pbroadcastq(Cg *cg, int dst, int src) {
  if (!xmm_valid(cg, dst) || !xmm_valid(cg, src)) {
    return;
  }
  x_vex3(cg, 2, 0, 1, 1, 0, dst, 0, src);
  emit8(cg, 0x59u);
  emit_modrm_reg(cg, dst & 15, src & 15);
  cg_textf(cg, "\tvpbroadcastq %s, %s\n", k_xmm[src], k_ymm[dst]);
}

static void x_avx_shift_imm(Cg *cg, uint8_t opcode, int ext, const char *mn,
                            int ymm, uint8_t imm) {
  if (!xmm_valid(cg, ymm)) {
    return;
  }
  /* Immediate AVX2 shifts use VEX.vvvv as the non-destructive destination
   * and ModRM.reg as the opcode extension; ModRM.rm is the source. */
  x_vex3(cg, 1, 0, 1, 1, ymm, ext, 0, ymm);
  emit8(cg, opcode);
  emit_modrm_reg(cg, ext & 7, ymm & 15);
  emit8(cg, imm);
  cg_textf(cg, "\t%s $%u, %s\n", mn, (unsigned)imm, k_ymm[ymm]);
}

static void x_avx_pshufd(Cg *cg, int dst, int src, uint8_t imm) {
  if (!xmm_valid(cg, dst) || !xmm_valid(cg, src)) {
    return;
  }
  x_vex3(cg, 1, 0, 1, 1, 0, dst, 0, src);
  emit8(cg, 0x70u);
  emit_modrm_reg(cg, dst & 15, src & 15);
  emit8(cg, imm);
  cg_textf(cg, "\tvpshufd $%u, %s, %s\n", (unsigned)imm, k_ymm[src],
           k_ymm[dst]);
}

static void x_avx_movmskpd(Cg *cg, Reg gpr, int ymm) {
  if (!xmm_valid(cg, ymm)) {
    return;
  }
  x_vex3(cg, 1, 0, 1, 1, 0, (int)gpr, 0, ymm);
  emit8(cg, 0x50u);
  emit_modrm_reg(cg, (int)gpr & 15, ymm & 15);
  cg_textf(cg, "\tvmovmskpd %s, %s\n", k_ymm[ymm], k_reg32[gpr]);
}

/* End of encoder core. */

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
  size_t sz = len == 0 ? 1u : len;
  int id = cg_data_alloc(cg, SEC_RODATA, sz, 1u, name);
  if (id >= 0 && len > 0) {
    cg_data_put(cg, SEC_RODATA, cg->dsyms[id].off, bytes, len);
  }
  return id;
}

static uint32_t fn_decl_line(const LangIrFunction *fn);
static const char *cg_debug_source_name(Cg *cg, char *buf, size_t cap);

static int function_may_trap(const LangIrFunction *fn) {
  if (fn == NULL || fn->is_extern) {
    return 0;
  }
  {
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
          return 1;
      }
    }
  }
  return 0;
}

static void cg_init_data(Cg *cg, const LangIrModule *mod) {
  cg->source_path = mod != NULL ? mod->source_path : NULL;
  for (size_t fi = 0; mod != NULL && fi < mod->n_funcs; fi++) {
    const LangIrFunction *fn = &mod->funcs[fi];
    for (size_t ii = 0; ii < fn->n_instrs; ii++) {
      LangIrOp op = fn->instrs[ii].op;
      if (op == LIR_BOX_FREE ||
          (op >= LIR_VIEW_NEW && op <= LIR_VIEW_INDEX_SET)) {
        cg->emit_view_traps = 1;
      }
      if (op == LIR_ADD && fn->instrs[ii].type == LIR_T_STR) {
        cg->need_str_concat = 1;
      } else if (op == LIR_CALL_BUILTIN &&
                 fn->instrs[ii].a == (uint32_t)LIR_B_STR_CONCAT) {
        cg->need_str_concat = 1;
      } else if (fn->instrs[ii].type == LIR_T_STR) {
        if (op == LIR_EQ || op == LIR_NE) {
          cg->need_str_eq = 1;
        } else if (op == LIR_LT || op == LIR_LE || op == LIR_GT ||
                   op == LIR_GE) {
          cg->need_str_cmp = 1;
        }
      }
    }
  }
  cg->n_strings = mod->n_strings;
  cg->n_globals = mod->n_globals;
  cg->str_data = (int *)malloc((mod->n_strings == 0 ? 1u : mod->n_strings) *
                               sizeof(int));
  cg->str_desc = (int *)malloc((mod->n_strings == 0 ? 1u : mod->n_strings) *
                               sizeof(int));
  cg->global_sym =
      (int *)malloc((mod->n_globals == 0 ? 1u : mod->n_globals) *
                    sizeof(int));
  if (cg->str_data == NULL || cg->str_desc == NULL ||
      cg->global_sym == NULL) {
    cg_fail(cg, "out of memory");
    return;
  }
  for (size_t i = 0; i < mod->n_strings; i++) {
    char nm[64];
    const LangIrString *s = &mod->strings[i];
    (void)snprintf(nm, sizeof(nm), "lang_str_data_%zu", i);
    int d = cg_literal(cg, nm, (const char *)s->data, s->len);
    (void)snprintf(nm, sizeof(nm), "lang_str_desc_%zu", i);
    /* Static string descriptors ({data pointer, length}) are immutable.
     * The size profile emits them in RODATA so read-only-only programs
     * (such as hello) share the R+X segment and need no R+W page. */
    int desc_sec = cg->size_mode ? SEC_RODATA : SEC_DATA;
    int desc = cg_data_alloc(cg, desc_sec, 16u, 8u, nm);
    if (d < 0 || desc < 0) {
      return;
    }
    cg->str_data[i] = d;
    cg->str_desc[i] = desc;
    cg_add_dreloc(cg, desc_sec, cg->dsyms[desc].off, d, 0);
    cg_data_patch64(cg, desc_sec, cg->dsyms[desc].off + 8u,
                    (uint64_t)s->len);
  }
  for (size_t i = 0; i < mod->n_globals; i++) {
    char nm[64];
    (void)snprintf(nm, sizeof(nm), "lang_global_%zu", i);
    int id = cg_data_alloc(cg, SEC_BSS, 8u, 8u, nm);
    if (id < 0) {
      return;
    }
    cg->global_sym[i] = id;
  }
  cg->ds_heap_cur = cg_data_alloc(cg, SEC_BSS, 8u, 8u, "lang_heap_cur");
  cg->ds_heap_end = cg_data_alloc(cg, SEC_BSS, 8u, 8u, "lang_heap_end");
  cg->ds_nl = cg_literal(cg, "lang_lit_nl", "\n", 1u);
  cg->len_nl = 1u;
  cg->ds_minus = cg_literal(cg, "lang_lit_minus", "-", 1u);
  cg->ds_true = cg_literal(cg, "lang_lit_true", "true", 4u);
  cg->len_true = 4u;
  cg->ds_false = cg_literal(cg, "lang_lit_false", "false", 5u);
  cg->len_false = 5u;
  cg->ds_msg_r0001 =
      cg_literal(cg, "lang_msg_R0001", k_msg_r0001, sizeof(k_msg_r0001) - 1u);
  cg->len_r0001 = sizeof(k_msg_r0001) - 1u;
  cg->ds_msg_r0002 =
      cg_literal(cg, "lang_msg_R0002", k_msg_r0002, sizeof(k_msg_r0002) - 1u);
  cg->len_r0002 = sizeof(k_msg_r0002) - 1u;
  cg->ds_msg_cast_range =
      cg_literal(cg, "lang_msg_cast_range", k_msg_cast_range,
                 sizeof(k_msg_cast_range) - 1u);
  cg->len_cast_range = sizeof(k_msg_cast_range) - 1u;
  cg->ds_msg_r0003 =
      cg_literal(cg, "lang_msg_R0003", k_msg_r0003, sizeof(k_msg_r0003) - 1u);
  cg->len_r0003 = sizeof(k_msg_r0003) - 1u;
  cg->ds_msg_assert =
      cg_literal(cg, "lang_msg_assert", k_msg_assert, sizeof(k_msg_assert) - 1u);
  cg->len_assert = sizeof(k_msg_assert) - 1u;
  cg->ds_msg_contract = cg_literal(cg, "lang_msg_contract", k_msg_contract,
                                   sizeof(k_msg_contract) - 1u);
  cg->len_contract = sizeof(k_msg_contract) - 1u;
  cg->ds_msg_oom = cg_literal(cg, "lang_msg_oom", k_msg_oom,
                              sizeof(k_msg_oom) - 1u);
  cg->len_oom = sizeof(k_msg_oom) - 1u;
  cg->ds_msg_null = cg_literal(cg, "lang_msg_R0005", k_msg_null,
                               sizeof(k_msg_null) - 1u);
  cg->len_null = sizeof(k_msg_null) - 1u;
  if (cg->shared_runtime) {
    cg->ds_msg_dangling_view = cg_literal(
        cg, "lang_msg_R0007", k_rt_msg_dangling_view,
        sizeof(k_rt_msg_dangling_view));
    cg->len_dangling_view = sizeof(k_rt_msg_dangling_view);
    cg->ds_msg_readonly_view = cg_literal(
        cg, "lang_msg_R0008", k_rt_msg_readonly_view,
        sizeof(k_rt_msg_readonly_view));
    cg->len_readonly_view = sizeof(k_rt_msg_readonly_view);
  } else {
    cg->ds_msg_dangling_view = cg_literal(
        cg, "lang_msg_R0007", k_msg_dangling_view,
        sizeof(k_msg_dangling_view) - 1u);
    cg->len_dangling_view = sizeof(k_msg_dangling_view) - 1u;
    cg->ds_msg_readonly_view = cg_literal(
        cg, "lang_msg_R0008", k_msg_readonly_view,
        sizeof(k_msg_readonly_view) - 1u);
    cg->len_readonly_view = sizeof(k_msg_readonly_view) - 1u;
  }
  if (cg->shared_runtime) {
    cg->ds_code_r0002 = cg_literal(cg, "lang_code_R0002", k_code_r0002,
                                   sizeof(k_code_r0002) - 1u);
    cg->ds_code_r0004 = cg_literal(cg, "lang_code_R0004", k_code_r0004,
                                   sizeof(k_code_r0004) - 1u);
    cg->ds_code_r0005 = cg_literal(cg, "lang_code_R0005", k_code_r0005,
                                   sizeof(k_code_r0005) - 1u);
    cg->ds_code_r0006 = cg_literal(cg, "lang_code_R0007", k_code_r0006,
                                   sizeof(k_code_r0006));
    cg->ds_code_r0007 = cg_literal(cg, "lang_code_R0008", k_code_r0007,
                                   sizeof(k_code_r0007));
  }
  /* Per-function shadow-frame descriptors.  Strings live in .rodata and the
   * descriptor pointer fields are resolved by the object/executable writer. */
  cg->n_frame_desc = mod->n_funcs;
  cg->frame_desc = (int *)calloc(mod->n_funcs == 0u ? 1u : mod->n_funcs,
                                 sizeof(int));
  cg->shadow_fn = (unsigned char *)calloc(mod->n_funcs == 0u ? 1u : mod->n_funcs,
                                          1u);
  if (cg->frame_desc == NULL || cg->shadow_fn == NULL) {
    cg_fail(cg, "out of memory");
    return;
  }
  cg->shadow_enabled = 0;
  for (size_t i = 0; i < mod->n_funcs; i++) {
    cg->frame_desc[i] = -1;
    cg->shadow_fn[i] = (unsigned char)(cg->shared_runtime ||
                         function_may_trap(&mod->funcs[i]));
    if (cg->shadow_fn[i]) {
      cg->shadow_enabled = 1;
    }
  }
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (!cg->shadow_fn[i]) {
      continue;
    }
    const LangIrFunction *fn = &mod->funcs[i];
    if (fn->is_extern) {
      continue;
    }
    const char *fname = fn->name != NULL ? fn->name : "?";
    char nm[64];
    (void)snprintf(nm, sizeof(nm), "__lang_fname_%zu", i);
    int flit = cg_literal(cg, nm, fname, strlen(fname) + 1u);
    char fbuf[512];
    const char *file = cg_debug_source_name(cg, fbuf, sizeof(fbuf));
    (void)snprintf(nm, sizeof(nm), "__lang_ffile_%zu", i);
    int fl = cg_literal(cg, nm, file, strlen(file) + 1u);
    (void)snprintf(nm, sizeof(nm), "__lang_frame_%zu", i);
    int desc = cg_data_alloc(cg, SEC_DATA, 40u, 8u, nm);
    if (flit < 0 || fl < 0 || desc < 0) {
      return;
    }
    cg->frame_desc[i] = desc;
    size_t off = cg->dsyms[desc].off;
    cg_add_dreloc(cg, SEC_DATA, off, flit, 0);
    cg_add_dreloc(cg, SEC_DATA, off + 8u, fl, 0);
    uint32_t line = fn_decl_line(fn);
    uint32_t col = 1u;
    for (size_t k = 0; k < fn->n_instrs; k++) {
      if (fn->instrs[k].line == line && fn->instrs[k].col != 0u) {
        col = fn->instrs[k].col;
        break;
      }
    }
    cg_data_patch64(cg, SEC_DATA, off + 24u,
                    ((uint64_t)col << 32) | (uint64_t)line);
  }
  if (!cg->shared_runtime && cg->shadow_enabled) {
    cg->ds_shadow_count =
        cg_data_alloc(cg, SEC_BSS, 8u, 8u, "__lang_shadow_count");
    cg->ds_shadow_frames =
        cg_data_alloc(cg, SEC_BSS, 2048u, 8u, "__lang_shadow_frames");
    cg->ds_bt_prefix = cg_literal(cg, "__lang_bt_prefix", "  at ", 6u);
    cg->ds_bt_modsep = cg_literal(cg, "__lang_bt_modsep", "::", 3u);
    cg->ds_bt_open = cg_literal(cg, "__lang_bt_open", " (", 3u);
    cg->ds_bt_colon = cg_literal(cg, "__lang_bt_colon", ":", 2u);
    cg->ds_bt_close = cg_literal(cg, "__lang_bt_close", ")\n", 3u);
    cg->ds_bt_null = cg_literal(cg, "__lang_bt_null", "?", 2u);
  }
  cg->lbl_trap_r0001 = cg_label_new(cg);
  cg->lbl_trap_r0002 = cg_label_new(cg);
  cg->lbl_trap_cast = cg_label_new(cg);
  cg->lbl_trap_r0003 = cg_label_new(cg);
  cg->lbl_trap_assert = cg_label_new(cg);
  cg->lbl_trap_contract = cg_label_new(cg);
  cg->lbl_trap_oom = cg_label_new(cg);
  cg->lbl_trap_null = cg_label_new(cg);
  cg->lbl_trap_dangling_view = cg_label_new(cg);
  cg->lbl_trap_readonly_view = cg_label_new(cg);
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
                   "out of memory in direct x64 analysis");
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
                     "out of memory in direct x64 analysis");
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
                   "out of memory in direct x64 analysis");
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
                     "out of memory in direct x64 analysis");
    }
  }
  while (rc == 0 && qhead < qlen) {
    size_t pos = queue[qhead++];
    TState cur;
    memset(&cur, 0, sizeof(cur));
    if (tstate_copy(&cur, &states[pos]) != 0) {
      analysis_issue(issues, fn, pos,
                     "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
          analysis_issue(issues, fn, pos,
                         "out of memory in direct x64 analysis");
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
          analysis_issue(issues, fn, pos,
                         "out of memory in direct x64 analysis");
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_LFIELD_ADDR:
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_STRUCT ||
            in->a >= mod->types[in->type].n_fields) {
          analysis_issue(issues, fn, pos, "invalid lfield.addr");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                       "lfield.addr") != 0 ||
                   tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
          type_ok = 0;
        }
        break;
      case LIR_LARRAY_ADDR: {
        uint32_t idx_t = LANG_IR_NO_INDEX;
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ARRAY) {
          analysis_issue(issues, fn, pos, "invalid larray.addr");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_any(fn, &cur, pos, issues, "larray.addr",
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
        if (in->type >= mod->n_types || in->type == LIR_T_VOID) {
          analysis_issue(issues, fn, pos, "invalid view.new type");
          rc = 1;
          type_ok = 0;
        } else if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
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
        if (!bad && analysis_pop_any(fn, &cur, pos, issues,
                                     "view.index", &idx_t) != 0) {
          bad = 1;
        }
        if (!bad && !lang_ir_type_is_integer(mod, idx_t)) {
          analysis_issue(issues, fn, pos, "view index must be an integer");
          bad = 1;
        }
        if (!bad && analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos,
                                        issues, "view.index") != 0) {
          bad = 1;
        }
        uint32_t push_t =
            in->op == LIR_VIEW_INDEX_ADDR ? LIR_T_I64 : in->type;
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
        analysis_issue(issues, fn, pos, "unsupported opcode %d in direct x64 analysis",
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                         "out of memory in direct x64 analysis");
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
                     "malformed function in direct x64 analysis");
    }
    return 1;
  }
  /* Compute maximum outgoing stack arguments for user calls. */
  for (size_t i = 0; i < n; i++) {
    if (out->depth[i] == SIZE_MAX || fn->instrs[i].op != LIR_CALL) {
      continue;
    }
    if (fn->instrs[i].a >= mod->n_funcs) {
      continue;
    }
    const LangIrFunction *callee = &mod->funcs[fn->instrs[i].a];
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
    if (out->depth[i] == SIZE_MAX ||
        fn->instrs[i].op != LIR_CALL_INDIRECT) {
      continue;
    }
    const LangIrInstr *in = &fn->instrs[i];
    if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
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
/* Code generation helpers                                                */
/* ---------------------------------------------------------------------- */

static const Reg k_arg_gpr[6] = {RDI, RSI, RDX, RCX, R8, R9};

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

/* Prefer the IR function declaration line; fall back to the first real
 * instruction line and then line 1 for empty/synthetic bodies. */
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

static DwarfTypeKind x64_ir_type_kind(LangIrTypeKind k) {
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
 * heap blocks (structs: 8*n_fields, arrays: 8*len, enums: tag + payloads).
 * Under the compact layout, struct fields use their packed byte offsets. */
static void cg_init_type_pool(Cg *cg, const LangIrModule *mod) {
#if defined(DIRECT_X64_WEAK_DWARF)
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
      DwarfTypeKind dk = x64_ir_type_kind(t->kind);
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
    uint32_t idx = dwarf_type_pool_alloc(pool, x64_ir_type_kind(t->kind),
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

static DwarfLoc dwarf_loc_fbreg(int64_t offset) {
  DwarfLoc loc;
  memset(&loc, 0, sizeof(loc));
  loc.kind = DWARF_LOC_FBREG;
  loc.offset = offset;
  return loc;
}

/* Stack-slot lowering keeps every local at rbp-8*(idx+1); with the dwarf
 * frame base defined as CFA = rbp+16, that is DW_OP_fbreg -(8*idx+24). */
static void cg_build_stack_vars(Cg *cg, const LangIrModule *mod,
                                const LangIrFunction *fn, uint32_t decl_line,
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
        vars[k].loc = dwarf_loc_fbreg(
            -(int64_t)(8u * (k + 1u)) - (int64_t)16u);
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
      vars[j].decl_line = fn_local_decl_line(fn, (uint32_t)idx, decl_line);
      vars[j].loc =
          dwarf_loc_fbreg(-(int64_t)(8u * (idx + 1u)) - (int64_t)16u);
    }
    *out_locals = vars;
    *out_nlocals = nl;
  }
}

static unsigned x64_proof_bits(const LangIrRangeProof *proof, size_t pos) {
  if (proof == NULL || pos >= proof->n_instrs || proof->flags == NULL) {
    return 0u;
  }
  return (unsigned)proof->flags[pos];
}

static int x64_proof_has(const LangIrRangeProof *proof, size_t pos,
                         unsigned bit) {
  return (x64_proof_bits(proof, pos) & bit) != 0u;
}

typedef struct FnGen {
  Cg *cg;
  const LangIrModule *mod;
  const LangIrFunction *fn;
  const LangIrRangeProof *proof;
  FnAnalysis an;
  size_t n_locals;
  int32_t framesize;
  size_t epi_label;
  size_t *ulabels;
  unsigned char *ulabel_def;
} FnGen;

static int32_t fn_local_off(const FnGen *g, uint32_t idx) {
  (void)g;
  return -(int32_t)(8u * (size_t)(idx + 1u));
}

static int32_t fn_slot_off(const FnGen *g, size_t idx) {
  return -(int32_t)(8u * (g->n_locals + 1u + idx));
}

static void emit_load_slot(FnGen *g, size_t idx, Reg r) {
  x_mov_rm(g->cg, r, RBP, fn_slot_off(g, idx));
}

static void emit_store_slot(FnGen *g, size_t idx, Reg r) {
  x_mov_mr(g->cg, RBP, fn_slot_off(g, idx), r);
}

static void emit_write_fd_literal(FnGen *g, int dsym, size_t len, int fd) {
  Cg *cg = g->cg;
  x_lea_rip(cg, RSI, dsym, 0);
  x_mov_imm32(cg, RDX, (uint32_t)len);
  x_mov_imm32(cg, RDI, (uint32_t)fd);
  x_mov_imm32(cg, RAX, 1u);
  x_syscall(cg);
}

static void emit_write_fd_str(FnGen *g, size_t slot, int fd) {
  Cg *cg = g->cg;
  emit_load_slot(g, slot, RAX);
  x_mov_rm(cg, RDX, RAX, 8);  /* len */
  x_mov_rm(cg, RSI, RAX, 0);  /* data */
  x_mov_imm32(cg, RDI, (uint32_t)fd);
  x_mov_imm32(cg, RAX, 1u);
  x_syscall(cg);
}

/* Bounds check: index in RAX (unsigned) against len in RDX. */
static void emit_bounds_check_rdx(Cg *cg) {
  if (cg->shared_runtime) {
    x_mov_rr(cg, RDI, RAX);
    x_mov_rr(cg, RSI, RDX);
    x_call_name(cg, "lang_rt_bounds");
    /* lang_rt_bounds preserves its argument registers; keep the index in
     * RAX for the caller's addressing sequence. */
    x_mov_rr(cg, RAX, RDI);
    return;
  }
  x_alu_rr(cg, ALU_CMP, 1, RAX, RDX);
  x_jcc_label(cg, CC_AE, cg->lbl_trap_r0001);
}

static void emit_bounds_check_imm(Cg *cg, uint64_t len) {
  x_mov_imm64(cg, RDX, len);
  emit_bounds_check_rdx(cg);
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

/* Validate a view descriptor handle stored in hslot.  Traps R0007 for a
 * null/dangling/expired view (including a freed Box or a view of a dead
 * stack frame) and R0008 when a write requires a mutable view. */
static void emit_view_validate(FnGen *g, size_t hslot, int require_mut) {
  Cg *cg = g->cg;
  size_t done = cg_label_new(cg);
  size_t local_chk = cg_label_new(cg);
  size_t box_chk = cg_label_new(cg);
  emit_load_slot(g, hslot, RAX);
  x_test_rr(cg, 1, RAX, RAX);
  x_jcc_label(cg, CC_E, cg->lbl_trap_dangling_view);
  x_mov_rm(cg, RCX, RAX, 16);
  if (require_mut) {
    x_alu_imm(cg, ALU_AND, 1, RCX, 1);
    x_test_rr(cg, 1, RCX, RCX);
    x_jcc_label(cg, CC_E, cg->lbl_trap_readonly_view);
    x_mov_rm(cg, RCX, RAX, 16);
  }
  x_mov_rm(cg, RDX, RAX, 0);
  x_test_rr(cg, 1, RDX, RDX);
  x_jcc_label(cg, CC_E, cg->lbl_trap_dangling_view);
  x_mov_rr(cg, R8, RCX);
  x_shift_imm(cg, SH_SHR, 1, R8, VIEW_KIND_SHIFT);
  x_alu_imm(cg, ALU_AND, 1, R8, VIEW_KIND_MASK);
  x_alu_imm(cg, ALU_CMP, 1, R8, VIEW_KIND_LOCAL);
  x_jcc_label(cg, CC_E, local_chk);
  x_alu_imm(cg, ALU_CMP, 1, R8, VIEW_KIND_BOX);
  x_jcc_label(cg, CC_E, box_chk);
  x_jmp_label(cg, done);
  cg_label_def(cg, local_chk);
  /* A stack-owned view records the address of this frame's live owner
   * token; it must stay in-frame and that token must still be live. */
  x_mov_rm(cg, RDX, RAX, 24);
  x_test_rr(cg, 1, RDX, RDX);
  x_jcc_label(cg, CC_E, cg->lbl_trap_dangling_view);
  x_mov_rm(cg, R8, RDX, 0);
  x_test_rr(cg, 1, R8, R8);
  x_jcc_label(cg, CC_E, cg->lbl_trap_dangling_view);
  x_alu_rr(cg, ALU_CMP, 1, RDX, RSP);
  x_jcc_label(cg, CC_B, cg->lbl_trap_dangling_view);
  x_jmp_label(cg, done);
  cg_label_def(cg, box_chk);
  x_mov_rm(cg, R8, RAX, 24);
  x_test_rr(cg, 1, R8, R8);
  x_jcc_label(cg, CC_E, cg->lbl_trap_dangling_view);
  x_mov_rm(cg, R8, R8, 0);
  x_mov_imm64(cg, R9, BOX_CELL_MAGIC);
  x_alu_rr(cg, ALU_CMP, 1, R8, R9);
  x_jcc_label(cg, CC_NE, cg->lbl_trap_dangling_view);
  cg_label_def(cg, done);
}

static void emit_cqto(Cg *cg, int is64) {
  if (is64) {
    emit_rex(cg, 1, 0, 0, 0, 0);
    emit8(cg, 0x99u);
    cg_textf(cg, "\tcqto\n");
  } else {
    emit8(cg, 0x99u);
    cg_textf(cg, "\tcltd\n");
  }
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

static void x_enum_mask_low(Cg *cg, Reg r, unsigned bits) {
  if (bits >= 64u) {
    return;
  }
  if (bits == 1u) {
    x_alu_imm(cg, ALU_AND, 1, r, 1);
  } else if (bits == 32u) {
    x_mov_rr32(cg, r, r);
  } else if (bits < 31u) {
    x_alu_imm(cg, ALU_AND, 1, r, (int32_t)((UINT64_C(1) << bits) - 1u));
  }
}

static void x_enum_sign_extend(Cg *cg, Reg r, unsigned bits) {
  if (bits >= 64u || bits == 0u) {
    return;
  }
  x_shift_imm(cg, SH_SHL, 1, r, (uint8_t)(64u - bits));
  x_shift_imm(cg, SH_SAR, 1, r, (uint8_t)(64u - bits));
}

static void x_enum_decode_payload_reg(Cg *cg, const LangIrModule *mod,
                                      uint32_t etype, uint32_t variant,
                                      uint32_t payload, Reg r) {
  unsigned bits =
      lang_ir_enum_payload_width(mod, etype, variant, payload);
  if (bits == 0u) {
    bits = 32u;
  }
  if (lang_ir_enum_payload_signed(mod, etype, variant, payload)) {
    x_enum_sign_extend(cg, r, bits);
  } else {
    x_enum_mask_low(cg, r, bits);
  }
}

static void x_enum_niche_tag(Cg *cg, const LangIrModule *mod,
                             uint32_t etype) {
  int nullary = lang_ir_enum_niche_nullary(mod, etype);
  int payload = lang_ir_enum_niche_payload(mod, etype);
  size_t lbl_nz = cg_label_new(cg);
  size_t lbl_done = cg_label_new(cg);
  x_test_rr(cg, 1, RAX, RAX);
  x_jcc_label(cg, CC_NE, lbl_nz);
  x_mov_imm64(cg, RAX, nullary >= 0 ? (uint64_t)nullary : 0u);
  x_jmp_label(cg, lbl_done);
  cg_label_def(cg, lbl_nz);
  x_mov_imm64(cg, RAX, payload >= 0 ? (uint64_t)payload : 0u);
  cg_label_def(cg, lbl_done);
}

/* Trap R0002 unless the f64 in xmm0 is finite and in the VM's cast range
 * [-2^63, 2^64).  NaN is rejected via UCOMISD parity; after that all
 * comparisons are ordered. */
static void emit_f64_cast_range_check(Cg *cg) {
  x_ucomisd(cg, 0, 0);
  x_jcc_label(cg, CC_P, cg->lbl_trap_cast);
  x_mov_imm64(cg, RCX, UINT64_C(0xC3E0000000000000)); /* -2^63 */
  x_movq_gpr_xmm(cg, RCX, 1);
  x_ucomisd(cg, 0, 1);
  x_jcc_label(cg, CC_B, cg->lbl_trap_cast);
  x_mov_imm64(cg, RCX, UINT64_C(0x43F0000000000000)); /* 2^64 */
  x_movq_gpr_xmm(cg, RCX, 1);
  x_ucomisd(cg, 0, 1);
  x_jcc_label(cg, CC_AE, cg->lbl_trap_cast);
}

/* Convert the f64 in xmm0 to an integer in RAX following Lang VM cast
 * semantics: NaN/inf/out-of-range trap R0002; signed targets truncate
 * toward zero (out-of-signed-range in [2^63,2^64) yields INT64_MIN like
 * cvttsd2si); unsigned targets map negative values to 0 and support the
 * full [0,2^64) range.  Narrow target masks/sign-extension are applied by
 * the caller. */
static void emit_f64_cast_to_int(Cg *cg, int target_unsigned) {
  emit_f64_cast_range_check(cg);
  if (!target_unsigned) {
    x_cvttsd2si(cg, RAX, 1, 0);
    return;
  }
  size_t lbl_nonneg = cg_label_new(cg);
  size_t lbl_big = cg_label_new(cg);
  size_t lbl_done = cg_label_new(cg);
  x_mov_imm64(cg, RCX, 0u); /* +0.0 */
  x_movq_gpr_xmm(cg, RCX, 1);
  x_ucomisd(cg, 0, 1);
  x_jcc_label(cg, CC_AE, lbl_nonneg);
  x_alu_rr(cg, ALU_XOR, 0, RAX, RAX);
  x_jmp_label(cg, lbl_done);
  cg_label_def(cg, lbl_nonneg);
  x_mov_imm64(cg, RCX, UINT64_C(0x43E0000000000000)); /* 2^63 */
  x_movq_gpr_xmm(cg, RCX, 1);
  x_ucomisd(cg, 0, 1);
  x_jcc_label(cg, CC_AE, lbl_big);
  x_cvttsd2si(cg, RAX, 1, 0);
  x_jmp_label(cg, lbl_done);
  cg_label_def(cg, lbl_big);
  x_sse_arith(cg, 0x5Cu, "subsd", 0, 1);
  x_cvttsd2si(cg, RAX, 1, 0);
  x_mov_imm64(cg, RCX, UINT64_C(0x8000000000000000));
  x_alu_rr(cg, ALU_ADD, 1, RAX, RCX);
  cg_label_def(cg, lbl_done);
}

static void emit_round_f32_xmm0(Cg *cg) {
  x_cvtsd2ss(cg, 0, 0);
  x_cvtss2sd(cg, 0, 0);
}

static int cast_target_unsigned(uint32_t target_kind, uint32_t dst_type) {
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

/* Check that the integer in RAX fits the destination integer kind. Traps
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
      x_test_rr(cg, 1, RAX, RAX);
      x_jcc_label(cg, CC_S, cg->lbl_trap_cast);
      if (max_u != UINT64_MAX && max_u <= (uint64_t)INT64_MAX) {
        x_mov_imm64(cg, RCX, max_u);
        x_alu_rr(cg, ALU_CMP, 1, RAX, RCX);
        x_jcc_label(cg, CC_G, cg->lbl_trap_cast);
      }
    } else {
      x_mov_imm64(cg, RCX, (uint64_t)min_s);
      x_alu_rr(cg, ALU_CMP, 1, RAX, RCX);
      x_jcc_label(cg, CC_L, cg->lbl_trap_cast);
      if (max_u != (uint64_t)INT64_MAX) {
        x_mov_imm64(cg, RCX, max_u);
        x_alu_rr(cg, ALU_CMP, 1, RAX, RCX);
        x_jcc_label(cg, CC_G, cg->lbl_trap_cast);
      }
    }
  } else if (max_u != UINT64_MAX) {
    x_mov_imm64(cg, RCX, max_u);
    x_alu_rr(cg, ALU_CMP, 1, RAX, RCX);
    x_jcc_label(cg, CC_A, cg->lbl_trap_cast);
  }
}

/* Emit integer conversion/cast in RAX (input and output) for source IR type
 * src_type and destination type/target kind. */
static void emit_cast_core(Cg *cg, const LangIrModule *mod,
                           uint32_t dst_type, uint32_t target_kind,
                           uint32_t src_type, uint32_t cast_b) {
  int unchecked = (cast_b & LANG_IR_CAST_UNCHECKED) != 0u;
  LangTypeKind src_kind = lang_ir_cast_kind(mod, src_type, cast_b);
  LangTypeKind dst_kind = lang_ir_cast_kind(mod, dst_type, target_kind);
  if (lang_type_kind_is_integer(src_kind) &&
      lang_type_kind_is_integer(dst_kind) && !unchecked &&
      !lang_integer_cast_lossless(src_kind, dst_kind)) {
    emit_int_cast_range_check(cg, src_kind, dst_kind);
  }
  int src_is_f64 = src_type == LIR_T_F64;
  int dst_is_f64 = dst_type == LIR_T_F64;
  int narrow = target_kind == (uint32_t)LANG_TYPE_U8 ||
               target_kind == (uint32_t)LANG_TYPE_U16 ||
               target_kind == (uint32_t)LANG_TYPE_I8 ||
               target_kind == (uint32_t)LANG_TYPE_I16;
  int target_unsigned = cast_target_unsigned(target_kind, dst_type);
  int f32_round = dst_is_f64 && target_kind == (uint32_t)LANG_TYPE_F32;

  if (narrow) {
    if (src_is_f64) {
      x_movq_gpr_xmm(cg, RAX, 0);
      emit_f64_cast_to_int(cg, target_unsigned);
    }
    if (target_kind == (uint32_t)LANG_TYPE_U8) {
      x_alu_imm(cg, ALU_AND, 1, RAX, 0xff);
    } else if (target_kind == (uint32_t)LANG_TYPE_U16) {
      x_alu_imm(cg, ALU_AND, 1, RAX, 0xffff);
    } else if (target_kind == (uint32_t)LANG_TYPE_I8) {
      x_shift_imm(cg, SH_SHL, 1, RAX, 56u);
      x_shift_imm(cg, SH_SAR, 1, RAX, 56u);
    } else {
      x_shift_imm(cg, SH_SHL, 1, RAX, 48u);
      x_shift_imm(cg, SH_SAR, 1, RAX, 48u);
    }
    return;
  }
  if (src_type == dst_type && !f32_round) {
    return;
  }
  if (dst_is_f64) {
    if (src_is_f64) {
      if (f32_round) {
        x_movq_gpr_xmm(cg, RAX, 0);
        emit_round_f32_xmm0(cg);
        x_movq_xmm_gpr(cg, 0, RAX);
      }
      return;
    }
    int src_signed = lang_ir_type_is_signed(mod, src_type);
    if (src_type == LIR_T_U64) {
      size_t lbl_neg = cg_label_new(cg);
      size_t lbl_done = cg_label_new(cg);
      x_test_rr(cg, 1, RAX, RAX);
      x_jcc_label(cg, CC_NS, lbl_neg); /* reuse label as "positive" path */
      x_mov_rr(cg, RCX, RAX);
      x_alu_imm(cg, ALU_AND, 1, RCX, 1);
      x_shift_imm(cg, SH_SHR, 1, RAX, 1u);
      x_alu_rr(cg, ALU_OR, 1, RAX, RCX);
      x_cvtsi2sd(cg, 0, RAX, 1);
      x_sse_arith(cg, 0x58u, "addsd", 0, 0);
      x_jmp_label(cg, lbl_done);
      cg_label_def(cg, lbl_neg);
      x_cvtsi2sd(cg, 0, RAX, 1);
      cg_label_def(cg, lbl_done);
    } else if (src_signed && (src_type == LIR_T_I32)) {
      x_cvtsi2sd(cg, 0, RAX, 0);
    } else if (src_type == LIR_T_BOOL || src_type == LIR_T_U32 ||
               src_type == LIR_T_I64) {
      x_cvtsi2sd(cg, 0, RAX, 1);
    } else {
      x_cvtsi2sd(cg, 0, RAX, 1);
    }
    if (f32_round) {
      emit_round_f32_xmm0(cg);
    }
    x_movq_xmm_gpr(cg, 0, RAX);
    return;
  }
  /* Destination is integer or bool. */
  if (src_is_f64) {
    if (dst_type == LIR_T_BOOL) {
      x_movq_gpr_xmm(cg, RAX, 0);
      x_mov_imm64(cg, RCX, 0);
      x_movq_gpr_xmm(cg, RCX, 1);
      x_ucomisd(cg, 0, 1);
      x_setcc(cg, CC_NE, RAX);
      x_movzx_rr8(cg, RAX, RAX);
      return;
    }
    x_movq_gpr_xmm(cg, RAX, 0);
    emit_f64_cast_to_int(cg, target_unsigned);
    if (dst_type == LIR_T_I32) {
      x_movsxd(cg, RAX, RAX);
    } else if (dst_type == LIR_T_U32) {
      x_mov_rr32(cg, RAX, RAX);
    }
    return;
  }
  if (dst_type == LIR_T_BOOL) {
    x_test_rr(cg, 1, RAX, RAX);
    x_setcc(cg, CC_NE, RAX);
    x_movzx_rr8(cg, RAX, RAX);
  } else if (dst_type == LIR_T_I32) {
    x_movsxd(cg, RAX, RAX);
  } else if (dst_type == LIR_T_U32) {
    x_mov_rr32(cg, RAX, RAX);
  }
}

static void emit_cast_value(FnGen *g, const LangIrInstr *in,
                            uint32_t src_type) {
  emit_cast_core(g->cg, g->mod, in->type, in->a, src_type, in->b);
}

/* Integer binary operation with lhs in RAX, rhs in RCX, result in RAX.
 * skip_divzero/skip_overflow elide checks proven impossible by IR constant
 * facts; the arithmetic operation itself is unchanged. */
static void emit_int_binop_core_flags(Cg *cg, const LangIrModule *mod,
                                      LangIrOp op, uint32_t type,
                                      int skip_divzero, int skip_overflow) {
  int is64 = type == LIR_T_I64 || type == LIR_T_U64;
  int is_signed = lang_ir_type_is_signed(mod, type);
  if (cg->shared_runtime) {
    /* Checked arithmetic and division route through the shared ABI helpers
     * when their semantics match the inline guards exactly (signed
     * add/sub/mul/neg trap on overflow; div/mod trap on zero/overflow). */
    const char *sym = NULL;
    if (is_signed && op == LIR_ADD) {
      sym = is64 ? "lang_rt_add_i64" : "lang_rt_add_i32";
    } else if (is_signed && op == LIR_SUB) {
      sym = is64 ? "lang_rt_sub_i64" : "lang_rt_sub_i32";
    } else if (is_signed && op == LIR_MUL) {
      sym = is64 ? "lang_rt_mul_i64" : "lang_rt_mul_i32";
    } else if (op == LIR_DIV) {
      sym = is_signed ? (is64 ? "lang_rt_div_i64" : "lang_rt_div_i32")
                      : (is64 ? "lang_rt_div_u64" : "lang_rt_div_u32");
    } else if (op == LIR_MOD) {
      sym = is_signed ? (is64 ? "lang_rt_mod_i64" : "lang_rt_mod_i32")
                      : (is64 ? "lang_rt_mod_u64" : "lang_rt_mod_u32");
    }
    if (sym != NULL) {
      x_mov_rr(cg, RDI, RAX);
      x_mov_rr(cg, RSI, RCX);
      x_call_name(cg, sym);
      return;
    }
  }
  switch (op) {
    case LIR_ADD:
    case LIR_SUB:
      x_alu_rr(cg, op == LIR_ADD ? ALU_ADD : ALU_SUB, is64, RAX, RCX);
      if (is_signed) {
        if (!skip_overflow) {
          x_jcc_label(cg, CC_O, cg->lbl_trap_r0002);
        } else if (cg != NULL) {
          cg->proof_checks_elided++;
        }
      }
      if (!is64 && is_signed) {
        x_movsxd(cg, RAX, RAX);
      }
      break;
    case LIR_MUL:
      x_imul_rr(cg, is64, RAX, RCX);
      if (is_signed) {
        if (!skip_overflow) {
          x_jcc_label(cg, CC_O, cg->lbl_trap_r0002);
        } else if (cg != NULL) {
          cg->proof_checks_elided++;
        }
      }
      if (!is64 && is_signed) {
        x_movsxd(cg, RAX, RAX);
      }
      break;
    case LIR_DIV:
    case LIR_MOD: {
      if (!skip_divzero) {
        x_test_rr(cg, 1, RCX, RCX);
        x_jcc_label(cg, CC_E, cg->lbl_trap_r0003);
      } else if (cg != NULL) {
        cg->proof_checks_elided++;
      }
      if (is_signed) {
        if (!skip_overflow) {
          size_t lbl_ok = cg_label_new(cg);
          uint64_t minv = is64 ? (uint64_t)INT64_MIN
                               : (uint64_t)(int64_t)INT32_MIN;
          x_mov_imm64(cg, RDX, minv);
          x_alu_rr(cg, ALU_CMP, 1, RAX, RDX);
          x_jcc_label(cg, CC_NE, lbl_ok);
          x_alu_imm(cg, ALU_CMP, 1, RCX, -1);
          x_jcc_label(cg, CC_NE, lbl_ok);
          x_jmp_label(cg, cg->lbl_trap_r0002);
          cg_label_def(cg, lbl_ok);
        } else if (cg != NULL) {
          cg->proof_checks_elided++;
        }
        emit_cqto(cg, is64);
        x_div_rr(cg, is64, 1, RCX);
      } else {
        x_alu_rr(cg, ALU_XOR, 0, RDX, RDX);
        x_div_rr(cg, is64, 0, RCX);
      }
      if (op == LIR_MOD) {
        if (is64) {
          x_mov_rr(cg, RAX, RDX);
        } else {
          x_mov_rr32(cg, RAX, RDX);
        }
      }
      if (!is64 && is_signed) {
        x_movsxd(cg, RAX, RAX);
      }
      break;
    }
    case LIR_BITAND:
    case LIR_BITOR:
    case LIR_BITXOR:
      x_alu_rr(cg, op == LIR_BITAND ? ALU_AND
                   : (op == LIR_BITOR ? ALU_OR : ALU_XOR),
               is64, RAX, RCX);
      if (!is64 && is_signed) {
        x_movsxd(cg, RAX, RAX);
      }
      break;
    case LIR_SHL:
    case LIR_SHR: {
      /* Shifts trap R0002 when the shift count is >= the operand width
       * (including negative counts seen as large unsigned values). */
      x_alu_imm(cg, ALU_CMP, is64, RCX, is64 ? 64 : 32);
      x_jcc_label(cg, CC_AE, cg->lbl_trap_r0002);
      if (op == LIR_SHL) {
        x_shift_cl(cg, SH_SHL, is64, RAX);
      } else {
        x_shift_cl(cg, is_signed ? SH_SAR : SH_SHR, is64, RAX);
      }
      if (!is64 && is_signed) {
        x_movsxd(cg, RAX, RAX);
      }
      break;
    }
    default:
      break;
  }
}

static void emit_int_binop_core(Cg *cg, const LangIrModule *mod,
                                LangIrOp op, uint32_t type) {
  emit_int_binop_core_flags(cg, mod, op, type, 0, 0);
}

static void emit_int_binop(FnGen *g, const LangIrInstr *in, size_t pos,
                           size_t lhs_slot, size_t rhs_slot,
                           size_t res_slot) {
  Cg *cg = g->cg;
  emit_load_slot(g, lhs_slot, RAX);
  emit_load_slot(g, rhs_slot, RCX);
  if (in->a == 1u && (in->op == LIR_ADD || in->op == LIR_SUB)) {
    /* Raw pointer arithmetic: scale element index by 8-byte native slots. */
    x_shift_imm(cg, SH_SHL, 1, RCX, 3u);
    x_alu_rr(cg, in->op == LIR_ADD ? ALU_ADD : ALU_SUB, 1, RAX, RCX);
    emit_store_slot(g, res_slot, RAX);
    return;
  }
  unsigned pbits = x64_proof_bits(g->proof, pos);
  int skip_zero = 0;
  int skip_overflow = 0;
  if (in->op == LIR_ADD || in->op == LIR_SUB || in->op == LIR_MUL) {
    skip_overflow =
        (pbits & LANG_IR_PROOF_NO_SIGNED_OVERFLOW) != 0u;
  } else if (in->op == LIR_DIV || in->op == LIR_MOD) {
    skip_zero = (pbits & LANG_IR_PROOF_DIV_NONZERO) != 0u;
    skip_overflow = (pbits & LANG_IR_PROOF_DIV_NO_OVERFLOW) != 0u;
  }
  emit_int_binop_core_flags(cg, g->mod, in->op, in->type, skip_zero,
                            skip_overflow);
  emit_store_slot(g, res_slot, RAX);
}

/* f64 binary operation with lhs bits in RAX, rhs bits in RCX. */
static void emit_f64_binop_core(Cg *cg, LangIrOp op) {
  x_movq_gpr_xmm(cg, RAX, 0);
  x_movq_gpr_xmm(cg, RCX, 1);
  uint8_t opcode = 0x58u;
  const char *mn = "addsd";
  switch (op) {
    case LIR_ADD:
      opcode = 0x58u;
      mn = "addsd";
      break;
    case LIR_SUB:
      opcode = 0x5Cu;
      mn = "subsd";
      break;
    case LIR_MUL:
      opcode = 0x59u;
      mn = "mulsd";
      break;
    default:
      opcode = 0x5Eu;
      mn = "divsd";
      break;
  }
  x_sse_arith(cg, opcode, mn, 0, 1);
  x_movq_xmm_gpr(cg, 0, RAX);
}

static void emit_f64_binop(FnGen *g, LangIrOp op, size_t lhs_slot,
                           size_t rhs_slot, size_t res_slot) {
  Cg *cg = g->cg;
  emit_load_slot(g, lhs_slot, RAX);
  emit_load_slot(g, rhs_slot, RCX);
  emit_f64_binop_core(cg, op);
  emit_store_slot(g, res_slot, RAX);
}

/* Comparison: for STR operands, lhs is in RDI and rhs in RSI; for all other
 * types lhs is in RAX and rhs in RCX.  Result bool is left in RAX. */
static void emit_compare_core(Cg *cg, const LangIrModule *mod, LangIrOp op,
                              uint32_t type) {
  if (type == LIR_T_STR) {
    if (op == LIR_EQ || op == LIR_NE) {
      x_call_name(cg, "__lang_rt_str_eq");
      if (op == LIR_NE) {
        x_alu_imm(cg, ALU_XOR, 0, RAX, 1);
      }
    } else {
      x_call_name(cg, "__lang_rt_str_cmp");
      x_alu_imm(cg, ALU_CMP, 1, RAX, 0);
      Cc cc = CC_L;
      if (op == LIR_LT) {
        cc = CC_L;
      } else if (op == LIR_LE) {
        cc = CC_LE;
      } else if (op == LIR_GT) {
        cc = CC_G;
      } else {
        cc = CC_GE;
      }
      x_setcc(cg, cc, RAX);
      x_movzx_rr8(cg, RAX, RAX);
    }
    return;
  }
  if (type == LIR_T_F64) {
    x_movq_gpr_xmm(cg, RAX, 0);
    x_movq_gpr_xmm(cg, RCX, 1);
    x_ucomisd(cg, 0, 1);
    switch (op) {
      case LIR_EQ:
        x_setcc(cg, CC_E, RAX);
        x_setcc(cg, CC_NP, RCX);
        x_movzx_rr8(cg, RAX, RAX);
        x_movzx_rr8(cg, RCX, RCX);
        x_alu_rr(cg, ALU_AND, 0, RAX, RCX);
        break;
      case LIR_NE:
        x_setcc(cg, CC_NE, RAX);
        x_setcc(cg, CC_P, RCX);
        x_movzx_rr8(cg, RAX, RAX);
        x_movzx_rr8(cg, RCX, RCX);
        x_alu_rr(cg, ALU_OR, 0, RAX, RCX);
        break;
      case LIR_LT:
        x_setcc(cg, CC_B, RAX);
        x_setcc(cg, CC_NP, RCX);
        x_movzx_rr8(cg, RAX, RAX);
        x_movzx_rr8(cg, RCX, RCX);
        x_alu_rr(cg, ALU_AND, 0, RAX, RCX);
        break;
      case LIR_LE:
        x_setcc(cg, CC_BE, RAX);
        x_setcc(cg, CC_NP, RCX);
        x_movzx_rr8(cg, RAX, RAX);
        x_movzx_rr8(cg, RCX, RCX);
        x_alu_rr(cg, ALU_AND, 0, RAX, RCX);
        break;
      case LIR_GT:
        x_setcc(cg, CC_A, RAX);
        x_movzx_rr8(cg, RAX, RAX);
        break;
      default:
        x_setcc(cg, CC_AE, RAX);
        x_movzx_rr8(cg, RAX, RAX);
        break;
    }
    return;
  }
  int is64 = type == LIR_T_I64 || type == LIR_T_U64;
  int is_signed = lang_ir_type_is_signed(mod, type);
  x_alu_rr(cg, ALU_CMP, is64, RAX, RCX);
  Cc cc = CC_E;
  switch (op) {
    case LIR_EQ:
      cc = CC_E;
      break;
    case LIR_NE:
      cc = CC_NE;
      break;
    case LIR_LT:
      cc = is_signed ? CC_L : CC_B;
      break;
    case LIR_LE:
      cc = is_signed ? CC_LE : CC_BE;
      break;
    case LIR_GT:
      cc = is_signed ? CC_G : CC_A;
      break;
    default:
      cc = is_signed ? CC_GE : CC_AE;
      break;
  }
  x_setcc(cg, cc, RAX);
  x_movzx_rr8(cg, RAX, RAX);
}

static void emit_compare(FnGen *g, const LangIrInstr *in, size_t lhs_slot,
                         size_t rhs_slot, size_t res_slot) {
  Cg *cg = g->cg;
  uint32_t type = in->type;
  if (type == LIR_T_STR) {
    emit_load_slot(g, lhs_slot, RDI);
    emit_load_slot(g, rhs_slot, RSI);
  } else {
    emit_load_slot(g, lhs_slot, RAX);
    emit_load_slot(g, rhs_slot, RCX);
  }
  emit_compare_core(cg, g->mod, in->op, type);
  emit_store_slot(g, res_slot, RAX);
}


typedef void (*ExtX64LoadArg)(void *ctx, size_t k, Reg r);

static int x64_ext_call_needs_marshal(const LangIrModule *mod,
                                      const LangIrFunction *callee) {
  if (mod == NULL || callee == NULL || !callee->is_extern) {
    return 0;
  }
  ExtAbiInfo info;
  if (lang_ext_abi_is_agg(mod, callee->ret_type)) {
    return 1;
  }
  for (size_t k = 0u; k < callee->n_params; k++) {
    if (lang_ext_abi_is_agg(mod, callee->param_types[k])) {
      (void)info;
      return 1;
    }
  }
  return 0;
}

static void x64_ext_call_core(Cg *cg, const LangIrModule *mod, size_t fi,
                              size_t n, void *ctx, ExtX64LoadArg load);

typedef struct ExtX64StackCtx {
  FnGen *g;
  size_t base;
} ExtX64StackCtx;

static void x64_load_stack_arg(void *ctx, size_t k, Reg r) {
  ExtX64StackCtx *c = (ExtX64StackCtx *)ctx;
  emit_load_slot(c->g, c->base + k, r);
}

static void emit_user_call(FnGen *g, const LangIrInstr *in, size_t d) {
  Cg *cg = g->cg;
  const LangIrFunction *callee = &g->mod->funcs[in->a];
  size_t n = callee->n_params;
  size_t base = d - n;
  if (x64_ext_call_needs_marshal(g->mod, callee)) {
    ExtX64StackCtx xc;
    xc.g = g;
    xc.base = base;
    x64_ext_call_core(cg, g->mod, in->a, n, &xc, x64_load_stack_arg);
  } else {
    size_t gi = 0;
    size_t xi = 0;
    size_t spill = 0;
    for (size_t k = 0; k < n; k++) {
      uint32_t pt = callee->param_types[k];
      if (pt == LIR_T_F64) {
        if (xi < 8u) {
          emit_load_slot(g, base + k, RAX);
          x_movq_gpr_xmm(cg, RAX, (int)xi);
          xi++;
        } else {
          emit_load_slot(g, base + k, RAX);
          x_mov_mr(cg, RSP, (int32_t)(8u * spill), RAX);
          spill++;
        }
      } else {
        if (gi < 6u) {
          emit_load_slot(g, base + k, k_arg_gpr[gi]);
          gi++;
        } else {
          emit_load_slot(g, base + k, RAX);
          x_mov_mr(cg, RSP, (int32_t)(8u * spill), RAX);
          spill++;
        }
      }
    }
    char name[160];
    fn_symbol_name(g->mod, in->a, name, sizeof(name));
    x_call_name(cg, name);
  }
  if (callee->ret_type != LIR_T_VOID) {
    if (callee->ret_type == LIR_T_F64) {
      x_movq_xmm_gpr(cg, 0, RAX);
    }
    emit_store_slot(g, base, RAX);
  }
}

static void emit_indirect_call(FnGen *g, const LangIrInstr *in, size_t d) {
  Cg *cg = g->cg;
  const LangIrType *ft = &g->mod->types[in->a];
  size_t n = (size_t)in->b;
  size_t base = d - (n + 1u);
  size_t gi = 0;
  size_t xi = 0;
  size_t spill = 0;
  for (size_t k = 0; k < n; k++) {
    uint32_t pt = ft->fn_params[k];
    if (pt == LIR_T_F64) {
      if (xi < 8u) {
        emit_load_slot(g, base + 1u + k, RAX);
        x_movq_gpr_xmm(cg, RAX, (int)xi);
        xi++;
      } else {
        emit_load_slot(g, base + 1u + k, RAX);
        x_mov_mr(cg, RSP, (int32_t)(8u * spill), RAX);
        spill++;
      }
    } else {
      if (gi < 6u) {
        emit_load_slot(g, base + 1u + k, k_arg_gpr[gi]);
        gi++;
      } else {
        emit_load_slot(g, base + 1u + k, RAX);
        x_mov_mr(cg, RSP, (int32_t)(8u * spill), RAX);
        spill++;
      }
    }
  }
  emit_load_slot(g, base, R11);
  x_call_rr(cg, R11);
  if (ft->fn_ret != LIR_T_VOID) {
    if (ft->fn_ret == LIR_T_F64) {
      x_movq_xmm_gpr(cg, 0, RAX);
    }
    emit_store_slot(g, base, RAX);
  }
}

static void emit_builtin_call(FnGen *g, const LangIrInstr *in, size_t pos,
                              size_t d) {
  Cg *cg = g->cg;
  unsigned b = in->a;
  size_t argc = (size_t)in->b;
  size_t base = d - argc;
  switch (b) {
    case LIR_B_PRINT_STR:
      emit_write_fd_str(g, base, 1);
      break;
    case LIR_B_PRINT_I32:
      emit_load_slot(g, base, RDI);
      x_call_name(cg, cg->shared_runtime ? "lang_rt_print_i32"
                                         : "__lang_rt_print_i32");
      break;
    case LIR_B_PRINT_I64:
      emit_load_slot(g, base, RDI);
      x_call_name(cg, cg->shared_runtime ? "lang_rt_print_i64"
                                         : "__lang_rt_print_i64");
      break;
    case LIR_B_PRINT_U32:
      emit_load_slot(g, base, RDI);
      x_call_name(cg, cg->shared_runtime ? "lang_rt_print_u32"
                                         : "__lang_rt_print_u32");
      break;
    case LIR_B_PRINT_U64:
      emit_load_slot(g, base, RDI);
      x_call_name(cg, cg->shared_runtime ? "lang_rt_print_u64"
                                         : "__lang_rt_print_u64");
      break;
    case LIR_B_PRINT_BOOL:
      emit_load_slot(g, base, RDI);
      x_call_name(cg, cg->shared_runtime ? "lang_rt_print_bool"
                                         : "__lang_rt_print_bool");
      break;
    case LIR_B_PRINT_NL:
      emit_write_fd_literal(g, cg->ds_nl, cg->len_nl, 1);
      break;
    case LIR_B_EPRINT_STR:
      emit_write_fd_str(g, base, 2);
      break;
    case LIR_B_EPRINT_NL:
      emit_write_fd_literal(g, cg->ds_nl, cg->len_nl, 2);
      break;
    case LIR_B_ASSERT:
      if (x64_proof_has(g->proof, pos, LANG_IR_PROOF_ASSERT_TRUE)) {
        cg->proof_checks_elided++;
        break;
      }
      if (cg->shared_runtime) {
        emit_load_slot(g, base, RDI);
        x_call_name(cg, "lang_rt_assert");
      } else {
        emit_load_slot(g, base, RAX);
        x_test_rr(cg, 1, RAX, RAX);
        x_jcc_label(cg, CC_E, cg->lbl_trap_assert);
      }
      break;
    case LIR_B_CONTRACT:
      if (x64_proof_has(g->proof, pos, LANG_IR_PROOF_CONTRACT_TRUE)) {
        cg->proof_checks_elided++;
        break;
      }
      emit_load_slot(g, base, RAX);
      x_test_rr(cg, 1, RAX, RAX);
      x_jcc_label(cg, CC_E, cg->lbl_trap_contract);
      break;
    case LIR_B_STR_LEN:
      emit_load_slot(g, base, RAX);
      x_emit_str_len_call(cg, RAX);
      break;
    case LIR_B_STR_CONCAT:
      emit_load_slot(g, base, RDI);
      emit_load_slot(g, base + 1u, RSI);
      x_call_name(cg, "__lang_rt_str_concat");
      break;
    default: {
      const char *sym = lang_ir_os_builtin_symbol(b);
      if (sym != NULL) {
        if (argc > 0u) {
          emit_load_slot(g, base, RDI);
        }
        if (argc > 1u) {
          emit_load_slot(g, base + 1u, RSI);
        }
        x_call_name(cg, sym);
        break;
      }
      cg_fail(cg, "unsupported builtin in direct x64 backend");
      break;
    }
  }
  if (lang_ir_builtin_ret_type(b) != LIR_T_VOID) {
    emit_store_slot(g, base, RAX);
  }
}

/* ---------------------------------------------------------------------- */
/* Safe SSE2 packed loop vectorization (direct x86-64 backend)            */
/* ---------------------------------------------------------------------- */

/* Recognized loops are canonical counted loops over fixed-size array locals:
 *
 *   i = 0; while i < N { A[i] = expr; i = i + 1; }   (K = 1)
 *
 * where N is a literal i32 matching every referenced array length and every
 * array access is indexed by the induction variable itself.  The IR
 * optimizer's 2x partial unroll (K = 2) is also recognized when N is even:
 * its two identical bodies correspond to the two packed lanes.
 *
 * `expr` is either a pure element copy or a straight-line tree of
 * f64 add/sub/mul/div (SSE2 packed double) or of i32/u32/i64/u64
 * add/sub/mul, bitwise ops and constant shifts, with packed signed-overflow
 * detection at every signed add/sub/mul node (movmskpd -> R0002).
 * Floating-point reductions are deliberately not recognized: two-lane
 * accumulation would change evaluation order (see docs/vectorize.md).
 * Everything else falls back to the ordinary scalar lowering.  Each
 * vectorized loop allocates one fresh result array, reads all sources from
 * the original snapshot, writes packed pairs with movdqu, and handles the
 * remaining odd element with a scalar tail.  Because each iteration reads
 * its own index before writing a fresh result array, original snapshots are
 * semantically identical to sequential updates even when array locals alias;
 * no source array is mutated in place.  Loops with trapping arithmetic that
 * cannot be proven in bounds are rejected before emission. */


/* ISA-neutral packed-loop helpers: emit legacy SSE2 (2x64-bit lanes) or
 * VEX/AVX2 (4x64-bit lanes) instructions from the same expression walker. */
static size_t vec_lane_stride(int avx2) { return avx2 ? 32u : 16u; }

static void vec_vname(char *buf, size_t cap, const char *mn) {
  (void)snprintf(buf, cap, "v%s", mn);
}

static void vec_copy_reg(Cg *cg, int avx2, int dst, int src) {
  if (avx2) {
    x_avx_rr2(cg, 1, 0, 1, 0x28u, "vmovapd", dst, src);
  } else {
    x_movapd(cg, dst, src);
  }
}

static void vec_packed_int(Cg *cg, int avx2, uint8_t opcode, const char *mn,
                           int dst, int src) {
  if (avx2) {
    char vmn[24];
    vec_vname(vmn, sizeof(vmn), mn);
    x_avx_rr3(cg, 1, 0, 1, opcode, vmn, dst, dst, src);
  } else {
    x_sse_packed_int(cg, opcode, mn, dst, src);
  }
}

static void vec_packed_fp(Cg *cg, int avx2, uint8_t opcode, const char *mn,
                          int dst, int src) {
  vec_packed_int(cg, avx2, opcode, mn, dst, src);
}

static void vec_shift_imm(Cg *cg, int avx2, uint8_t opcode, int ext,
                          const char *mn, int reg, uint8_t imm) {
  if (avx2) {
    char vmn[24];
    vec_vname(vmn, sizeof(vmn), mn);
    x_avx_shift_imm(cg, opcode, ext, vmn, reg, imm);
  } else {
    x_sse_shift_imm_op(cg, opcode, ext, mn, reg, imm);
  }
}

static void vec_pshufd(Cg *cg, int avx2, int dst, int src, uint8_t imm) {
  if (avx2) {
    x_avx_pshufd(cg, dst, src, imm);
  } else {
    x_pshufd(cg, dst, src, imm);
  }
}

static void vec_load_lanes(Cg *cg, int avx2, int reg, Reg base,
                           int32_t disp) {
  if (avx2) {
    x_avx_load256(cg, reg, base, disp);
  } else {
    x_movdqu_load(cg, reg, base, disp);
  }
}

static void vec_store_lanes(Cg *cg, int avx2, Reg base, int32_t disp,
                            int reg) {
  if (avx2) {
    x_avx_store256(cg, base, disp, reg);
  } else {
    x_movdqu_store(cg, base, disp, reg);
  }
}

static void vec_broadcast_const(Cg *cg, int avx2, int reg, uint64_t bits) {
  x_mov_imm64(cg, R8, bits);
  if (avx2) {
    x_avx_movq_gpr_xmm(cg, R8, reg);
    x_avx_pbroadcastq(cg, reg, reg);
  } else {
    x_movq_gpr_xmm(cg, R8, reg);
    x_unpcklpd(cg, reg, reg);
  }
}

static void vec_movmskpd(Cg *cg, int avx2, Reg gpr, int reg) {
  if (avx2) {
    x_avx_movmskpd(cg, gpr, reg);
  } else {
    x_movmskpd(cg, gpr, reg);
  }
}

/* Emit a packed OR scalar f64 expression.  In vector mode leaf loads use
 * movdqu and constants are broadcast with unpcklpd.  Returns the XMM register
 * holding the result, or -1 on failure. */
static int vec_emit_fp_expr(Cg *cg, int avx2, const VecLoopMatch *m,
                            const VecExprNode *nodes, int idx,
                            const Reg *src_regs, int *next_xmm, int scalar,
                            int disp) {
  if (idx < 0) {
    return -1;
  }
  const VecExprNode *n = &nodes[idx];
  if (n->left < 0) {
    if (*next_xmm >= VEC_MAX_XMM) {
      cg_fail(cg, "vector expression exceeded XMM budget");
      return -1;
    }
    int r = (*next_xmm)++;
    if (n->is_const) {
      if (scalar) {
        x_mov_imm64(cg, R8, n->bits);
        x_movq_gpr_xmm(cg, R8, r);
      } else {
        vec_broadcast_const(cg, avx2, r, n->bits);
      }
      return r;
    }
    int si = vec_src_reg_index(m, n->arr_local);
    if (si < 0) {
      cg_fail(cg, "vector expression source missing");
      return -1;
    }
    if (scalar) {
      x_movq_load_mem(cg, r, src_regs[si], disp);
    } else {
      vec_load_lanes(cg, avx2, r, src_regs[si], disp);
    }
    return r;
  }
  int l = vec_emit_fp_expr(cg, avx2, m, nodes, n->left, src_regs, next_xmm, scalar,
                           disp);
  if (l < 0) {
    return -1;
  }
  if (n->right < 0) {
    if (n->op != LIR_NEG || *next_xmm >= VEC_MAX_XMM) {
      cg_fail(cg, "vector f64 unary expression emission failed");
      return -1;
    }
    int mask = (*next_xmm)++;
    if (scalar) {
      x_mov_imm64(cg, R8, 0x8000000000000000ULL);
      x_movq_gpr_xmm(cg, R8, mask);
      vec_packed_int(cg, avx2, 0xEFu, "pxor", l, mask);
    } else {
      vec_broadcast_const(cg, avx2, mask, 0x8000000000000000ULL);
      vec_packed_int(cg, avx2, 0xEFu, "pxor", l, mask);
    }
    *next_xmm = l + 1;
    return l;
  }
  int r = vec_emit_fp_expr(cg, avx2, m, nodes, n->right, src_regs, next_xmm, scalar,
                           disp);
  if (r < 0) {
    return -1;
  }
  uint8_t opcode = 0x58u;
  const char *mn = "add";
  switch (n->op) {
    case LIR_ADD:
      opcode = 0x58u;
      mn = "add";
      break;
    case LIR_SUB:
      opcode = 0x5Cu;
      mn = "sub";
      break;
    case LIR_MUL:
      opcode = 0x59u;
      mn = "mul";
      break;
    default:
      opcode = 0x5Eu;
      mn = "div";
      break;
  }
  if (scalar) {
    const char *smn = n->op == LIR_ADD   ? "addsd"
                      : n->op == LIR_SUB ? "subsd"
                      : n->op == LIR_MUL ? "mulsd"
                                         : "divsd";
    x_sse_arith(cg, opcode, smn, l, r);
  } else {
    const char *pmn = n->op == LIR_ADD   ? "addpd"
                      : n->op == LIR_SUB ? "subpd"
                      : n->op == LIR_MUL ? "mulpd"
                                         : "divpd";
    vec_packed_fp(cg, avx2, opcode, pmn, l, r);
  }
  (void)mn;
  *next_xmm = l + 1;
  return l;
}

static int vec_emit_int_leaf(Cg *cg, int avx2, const VecLoopMatch *m,
                             const VecExprNode *n, const Reg *src_regs,
                             int xmm, int scalar_gpr, Reg gpr) {
  if (scalar_gpr) {
    if (n->is_const) {
      x_mov_imm64(cg, gpr, n->bits);
      return 1;
    }
    int si = vec_src_reg_index(m, n->arr_local);
    if (si < 0) {
      return 0;
    }
    x_mov_rm(cg, gpr, src_regs[si], 0);
    return 1;
  }
  if (n->is_const) {
    vec_broadcast_const(cg, avx2, xmm, n->bits);
    return 1;
  }
  int si = vec_src_reg_index(m, n->arr_local);
  if (si < 0) {
    return 0;
  }
  vec_load_lanes(cg, avx2, xmm, src_regs[si], 0);
  return 1;
}

/* Broadcast a 64-bit lane mask into both lanes of `xmm`. */
static void vec_load_lane_mask(Cg *cg, int avx2, int xmm,
                               uint64_t bits) {
  vec_broadcast_const(cg, avx2, xmm, bits);
}

/* Normalize the two 64-bit lanes of `xmm` to hold canonical sub-word
 * element values: i32 sign-extended (xmm6 = low-32 mask, xmm7 = high-32
 * mask), u32 zero-extended (xmm6 = low-32 mask).  This keeps the packed
 * arithmetic independent of unused upper bits left by a 32-bit producer. */
static void vec_norm_subword(Cg *cg, int avx2, int xmm, int is_signed) {
  if (!is_signed) {
    vec_packed_int(cg, avx2, 0xDBu, "pand", xmm, 6);
    return;
  }
  /* Broadcast bit 31 of each lane's low dword over the high dword. */
  vec_pshufd(cg, avx2, 5, xmm, 0xA0u);
  vec_shift_imm(cg, avx2, 0x72u, 4, "psrad", 5, 31u);
  vec_packed_int(cg, avx2, 0xDBu, "pand", xmm, 6);
  vec_packed_int(cg, avx2, 0xDBu, "pand", 5, 7);
  vec_packed_int(cg, avx2, 0xEBu, "por", xmm, 5);
}

/* dst = per-lane 64-bit sign mask of src (all ones iff bit 63 is set).
 * pshufd $0xF5 selects dwords (1,1,3,3); psrad $31 spreads their sign. */
static void vec_sign_mask64(Cg *cg, int avx2, int dst, int src) {
  vec_pshufd(cg, avx2, dst, src, 0xF5u);
  vec_shift_imm(cg, avx2, 0x72u, 4, "psrad", dst, 31u);
}

/* Packed checked i64 multiply.  In: xmm0 = xmm2 = a, xmm1 = b.
 * Out: xmm0 = low 64 bits per lane; traps R0002 if either lane overflows.
 * Clobbers xmm3..xmm6.
 *
 * The unsigned 128-bit product is built from four exact 32x32->64 partial
 * products; neither intermediate sum can carry out of 64 bits:
 *   t1 = a_hi*b_lo + (a_lo*b_lo >> 32)
 *   t2 = a_lo*b_hi + (t1 & 0xFFFFFFFF)
 *   hi = a_hi*b_hi + (t1 >> 32) + (t2 >> 32)
 *   lo = (t2 << 32) | (a_lo*b_lo & 0xFFFFFFFF)
 * The signed high half is hi - (a<0 ? b : 0) - (b<0 ? a : 0), and the
 * product fits i64 iff that equals the sign extension of lo, which is
 * exactly the condition under which scalar imulq leaves OF clear. */
static void vec_emit_i64_mul_checked(Cg *cg, int avx2) {
  vec_copy_reg(cg, avx2, 3, 2);
  vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 3, 32u);      /* a_hi */
  vec_copy_reg(cg, avx2, 4, 1);
  vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 4, 32u);      /* b_hi */
  vec_copy_reg(cg, avx2, 5, 3);
  vec_packed_int(cg, avx2, 0xF4u, "pmuludq", 5, 4); /* a_hi*b_hi */
  vec_packed_int(cg, avx2, 0xF4u, "pmuludq", 3, 1); /* a_hi*b_lo */
  vec_packed_int(cg, avx2, 0xF4u, "pmuludq", 4, 2); /* a_lo*b_hi */
  vec_packed_int(cg, avx2, 0xF4u, "pmuludq", 0, 1); /* a_lo*b_lo */
  /* xmm3 = t1 */
  vec_copy_reg(cg, avx2, 6, 0);
  vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 6, 32u);
  vec_packed_int(cg, avx2, 0xD4u, "paddq", 3, 6);
  /* hi += t1 >> 32 */
  vec_copy_reg(cg, avx2, 6, 3);
  vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 6, 32u);
  vec_packed_int(cg, avx2, 0xD4u, "paddq", 5, 6);
  /* xmm4 = t2 */
  vec_shift_imm(cg, avx2, 0x73u, 6, "psllq", 3, 32u);
  vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 3, 32u);
  vec_packed_int(cg, avx2, 0xD4u, "paddq", 4, 3);
  /* hi += t2 >> 32 */
  vec_copy_reg(cg, avx2, 3, 4);
  vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 3, 32u);
  vec_packed_int(cg, avx2, 0xD4u, "paddq", 5, 3);
  /* xmm0 = lo */
  vec_shift_imm(cg, avx2, 0x73u, 6, "psllq", 4, 32u);
  vec_shift_imm(cg, avx2, 0x73u, 6, "psllq", 0, 32u);
  vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 0, 32u);
  vec_packed_int(cg, avx2, 0xEBu, "por", 0, 4);
  /* Unsigned high half -> signed high half. */
  vec_sign_mask64(cg, avx2, 3, 2);
  vec_packed_int(cg, avx2, 0xDBu, "pand", 3, 1);
  vec_packed_int(cg, avx2, 0xFBu, "psubq", 5, 3);
  vec_sign_mask64(cg, avx2, 3, 1);
  vec_packed_int(cg, avx2, 0xDBu, "pand", 3, 2);
  vec_packed_int(cg, avx2, 0xFBu, "psubq", 5, 3);
  /* Both dwords of (hi ^ sign(lo)) must be zero in both lanes. */
  vec_sign_mask64(cg, avx2, 3, 0);
  vec_packed_int(cg, avx2, 0xEFu, "pxor", 5, 3);
  vec_packed_int(cg, avx2, 0xEFu, "pxor", 3, 3);
  vec_packed_int(cg, avx2, 0x76u, "pcmpeqd", 5, 3);
  vec_pshufd(cg, avx2, 4, 5, 0xB1u);
  vec_packed_int(cg, avx2, 0xDBu, "pand", 5, 4);
  vec_movmskpd(cg, avx2, R8, 5);
  x_alu_imm(cg, ALU_CMP, 0, R8, avx2 ? 0x0F : 3);
  x_jcc_label(cg, CC_NE, cg->lbl_trap_r0002);
}

/* Emit the integer expression tree rooted at node `idx`: packed result in
 * xmm0, or the scalar tail variant when `scalar` is set (result in R8).
 * Operands are evaluated left to right; when both are inner nodes the left
 * result waits in xmm(8+slot).  Every node yields canonical lanes (i32
 * sign-extended, u32 zero-extended).  Signed add/sub/mul trap R0002 on any
 * lane overflow at every node; unsigned ops wrap exactly.  The caller stores
 * the root result. */
static int vec_emit_int_expr(Cg *cg, int avx2, const VecLoopMatch *m, int idx,
                             int scalar, int slot) {
  const VecExprNode *rn = &m->nodes[idx];
  uint32_t t = m->elem_type;
  if (t == LIR_T_BOOL && m->root >= 0) {
    t = m->nodes[m->root].operand_type;
  }
  int is64 = t == LIR_T_I64 || t == LIR_T_U64;
  int is_signed = t == LIR_T_I32 || t == LIR_T_I64;
  if (m->is_copy || (t != LIR_T_I64 && t != LIR_T_U64 && t != LIR_T_I32 &&
                     t != LIR_T_U32)) {
    return 0;
  }
  if (rn->left < 0 || !vec_int_op_supported(t, rn->op)) {
    return 0;
  }
  if (rn->right < 0) {
    if (rn->op != LIR_NEG && rn->op != LIR_BITNOT) {
      return 0;
    }
    Reg unary_src[VEC_MAX_SOURCES];
    static const Reg k_unary_src[VEC_MAX_SOURCES] = {RCX, RDX, RSI, RDI};
    for (size_t k = 0u; k < VEC_MAX_SOURCES; k++) {
      unary_src[k] = k_unary_src[k];
    }
    const VecExprNode *child = &m->nodes[rn->left];
    int child_leaf = child->left < 0;
    if (scalar) {
      if (child_leaf) {
        if (!vec_emit_int_leaf(cg, avx2, m, child, unary_src, 0, 1, R8)) {
          return 0;
        }
      } else if (!vec_emit_int_expr(cg, avx2, m, rn->left, 1, slot)) {
        return 0;
      }
      if (rn->op == LIR_NEG) {
        x_unary(cg, 3, is64, R8, "neg");
        if (is_signed) {
          x_jcc_label(cg, CC_O, cg->lbl_trap_r0002);
        }
        if (!is64 && is_signed) {
          x_movsxd(cg, R8, R8);
        }
      } else {
        x_unary(cg, 2, is64, R8, "not");
        if (!is64 && is_signed) {
          x_movsxd(cg, R8, R8);
        }
      }
      return 1;
    }
    if (child_leaf) {
      if (!vec_emit_int_leaf(cg, avx2, m, child, unary_src, 0, 0, RAX)) {
        return 0;
      }
      if ((t == LIR_T_I32 || t == LIR_T_U32) && !child->is_const) {
        vec_norm_subword(cg, avx2, 0, is_signed);
      }
    } else if (!vec_emit_int_expr(cg, avx2, m, rn->left, 0, slot)) {
      return 0;
    }
    if (rn->op == LIR_BITNOT) {
      vec_packed_int(cg, avx2, 0x76u, "pcmpeqd", 3, 3);
      vec_packed_int(cg, avx2, 0xEFu, "pxor", 0, 3);
    } else {
      vec_copy_reg(cg, avx2, 2, 0);
      vec_packed_int(cg, avx2, 0xEFu, "pxor", 0, 0);
      vec_packed_int(cg, avx2, 0xFBu, "psubq", 0, 2);
      if (is_signed) {
        /* Overflow iff operand and result share the lane sign bit (only
         * INT_MIN). */
        vec_copy_reg(cg, avx2, 3, 2);
        vec_packed_int(cg, avx2, 0xDBu, "pand", 3, 0);
        if (!is64) {
          vec_shift_imm(cg, avx2, 0x73u, 6, "psllq", 3, 32u);
        }
        vec_movmskpd(cg, avx2, R8, 3);
        x_test_rr(cg, 0, R8, R8);
        x_jcc_label(cg, CC_NE, cg->lbl_trap_r0002);
      }
    }
    if (t == LIR_T_I32) {
      vec_norm_subword(cg, avx2, 0, 1);
    } else if (t == LIR_T_U32) {
      vec_packed_int(cg, avx2, 0xDBu, "pand", 0, 6);
    }
    return 1;
  }
  const VecExprNode *ln = &m->nodes[rn->left];
  const VecExprNode *rr = &m->nodes[rn->right];
  int is_shift = rn->op == LIR_SHL || rn->op == LIR_SHR;
  uint32_t sh = (uint32_t)(rn->bits & 63u);
  if (is_shift && !rr->is_const) {
    return 0;
  }
  int l_inner = ln->left >= 0;
  int r_inner = !is_shift && rr->left >= 0;
  if (l_inner && r_inner && slot >= VEC_SAVE_SLOTS) {
    return 0;
  }
  /* Source array pointers live in RCX/RDX/RSI/RDI for both the packed loop
   * and the scalar tail (which runs after them, at the advanced cursors). */
  Reg src_regs[VEC_MAX_SOURCES];
  static const Reg k_src[VEC_MAX_SOURCES] = {RCX, RDX, RSI, RDI};
  for (size_t k = 0u; k < VEC_MAX_SOURCES; k++) {
    src_regs[k] = k_src[k];
  }
  if (scalar) {
    /* lhs -> R8, rhs -> R9. */
    if (l_inner) {
      if (!vec_emit_int_expr(cg, avx2, m, rn->left, 1, slot)) {
        return 0;
      }
      if (r_inner) {
        x_movq_gpr_xmm(cg, R8, VEC_SAVE_XMM + slot);
      }
    }
    if (r_inner) {
      if (!vec_emit_int_expr(cg, avx2, m, rn->right, 1,
                             l_inner ? slot + 1 : slot)) {
        return 0;
      }
      x_mov_rr(cg, R9, R8);
      if (l_inner) {
        x_movq_xmm_gpr(cg, VEC_SAVE_XMM + slot, R8);
      }
    }
    if (!l_inner && !vec_emit_int_leaf(cg, avx2, m, ln, src_regs, 0, 1, R8)) {
      return 0;
    }
    if (is_shift) {
      ShiftOp sop = rn->op == LIR_SHL ? SH_SHL
                                       : (is_signed ? SH_SAR : SH_SHR);
      x_shift_imm(cg, sop, is64, R8, (uint8_t)sh);
      if (!is64 && is_signed) {
        x_movsxd(cg, R8, R8);
      }
      return 1;
    }
    if (!r_inner && !vec_emit_int_leaf(cg, avx2, m, rr, src_regs, 0, 1, R9)) {
      return 0;
    }
    switch (rn->op) {
      case LIR_ADD:
      case LIR_SUB:
        x_alu_rr(cg, rn->op == LIR_ADD ? ALU_ADD : ALU_SUB, is64, R8, R9);
        if (is_signed) {
          x_jcc_label(cg, CC_O, cg->lbl_trap_r0002);
        }
        if (!is64 && is_signed) {
          x_movsxd(cg, R8, R8);
        }
        break;
      case LIR_MUL:
        if (t == LIR_T_U32) {
          x_imul_rr(cg, 0, R8, R9);
        } else if (t == LIR_T_I32) {
          x_imul_rr(cg, 0, R8, R9);
          x_jcc_label(cg, CC_O, cg->lbl_trap_r0002);
          x_movsxd(cg, R8, R8);
        } else {
          x_imul_rr(cg, 1, R8, R9);
          if (is_signed) {
            x_jcc_label(cg, CC_O, cg->lbl_trap_r0002);
          }
        }
        break;
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
        x_alu_rr(cg, rn->op == LIR_BITAND  ? ALU_AND
                     : rn->op == LIR_BITOR ? ALU_OR
                                           : ALU_XOR,
                 is64, R8, R9);
        if (!is64 && is_signed) {
          x_movsxd(cg, R8, R8);
        }
        break;
      default:
        return 0;
    }
    return 1;
  }
  int subword = t == LIR_T_I32 || t == LIR_T_U32;
  int need_mask = subword;
  /* lhs -> xmm2, rhs -> xmm1.  Inner results are already canonical lanes. */
  if (l_inner) {
    if (!vec_emit_int_expr(cg, avx2, m, rn->left, 0, slot)) {
      return 0;
    }
    if (r_inner) {
      vec_copy_reg(cg, avx2, VEC_SAVE_XMM + slot, 0);
    } else {
      vec_copy_reg(cg, avx2, 2, 0);
    }
  }
  if (r_inner) {
    if (!vec_emit_int_expr(cg, avx2, m, rn->right, 0, l_inner ? slot + 1 : slot)) {
      return 0;
    }
    vec_copy_reg(cg, avx2, 1, 0);
    if (l_inner) {
      vec_copy_reg(cg, avx2, 2, VEC_SAVE_XMM + slot);
    }
  }
  if (!l_inner) {
    if (!vec_emit_int_leaf(cg, avx2, m, ln, src_regs, 2, 0, RAX)) {
      return 0;
    }
    if (subword && !ln->is_const) {
      vec_norm_subword(cg, avx2, 2, is_signed);
    }
  }
  if (!is_shift && !r_inner) {
    if (!vec_emit_int_leaf(cg, avx2, m, rr, src_regs, 1, 0, RAX)) {
      return 0;
    }
    if (subword && !rr->is_const) {
      vec_norm_subword(cg, avx2, 1, is_signed);
    }
  }
  vec_copy_reg(cg, avx2, 0, 2);
  int checked = is_signed && (rn->op == LIR_ADD || rn->op == LIR_SUB);
  int mask_result = need_mask &&
                    (rn->op == LIR_ADD || rn->op == LIR_SUB ||
                     (rn->op == LIR_MUL && !is_signed) ||
                     (is_shift && !is_signed) ||
                     (rn->op == LIR_SHL && is_signed));
  switch (rn->op) {
    case LIR_ADD:
    case LIR_SUB:
      if (rn->op == LIR_ADD) {
        vec_packed_int(cg, avx2, 0xD4u, "paddq", 0, 1);
      } else {
        vec_packed_int(cg, avx2, 0xFBu, "psubq", 0, 1);
      }
      if (checked) {
        /* Overflow iff the sign bit of the 32/64-bit result differs from the
         * common operand sign: ((lhs ^ res) & (rhs ^ res)) [add] or
         * ((lhs ^ rhs) & (lhs ^ res)) [sub]. */
        vec_copy_reg(cg, avx2, 3, 2);
        if (rn->op == LIR_ADD) {
          vec_packed_int(cg, avx2, 0xEFu, "pxor", 3, 0);
          vec_copy_reg(cg, avx2, 4, 1);
          vec_packed_int(cg, avx2, 0xEFu, "pxor", 4, 0);
        } else {
          vec_packed_int(cg, avx2, 0xEFu, "pxor", 3, 1);
          vec_copy_reg(cg, avx2, 4, 2);
          vec_packed_int(cg, avx2, 0xEFu, "pxor", 4, 0);
        }
        vec_packed_int(cg, avx2, 0xDBu, "pand", 3, 4);
        if (!is64) {
          /* Move bit 31 of each lane to bit 63 for movmskpd. */
          vec_shift_imm(cg, avx2, 0x73u, 6, "psllq", 3, 32u);
        }
        vec_movmskpd(cg, avx2, R8, 3);
        x_test_rr(cg, 0, R8, R8);
        x_jcc_label(cg, CC_NE, cg->lbl_trap_r0002);
      }
      break;
    case LIR_MUL:
      if (t == LIR_T_U32) {
        /* Low 32 bits of the unsigned 32x32 product per lane. */
        vec_packed_int(cg, avx2, 0xF4u, "pmuludq", 0, 1);
      } else if (t == LIR_T_U64) {
        /* Low 64 bits of each unsigned 64x64 lane product, wrapping modulo
         * 2^64:
         *   a*b = a_lo*b_lo + ((a_hi*b_lo + a_lo*b_hi) << 32)  (mod 2^64)
         * pmuludq multiplies the low 32 bits of each 64-bit lane, so the
         * three partial products are exact unsigned 32x32->64 terms and
         * only the low 32 bits of the cross sum survive the <<32. */
        vec_copy_reg(cg, avx2, 3, 0);
        vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 3, 32u);   /* a_hi */
        vec_copy_reg(cg, avx2, 4, 1);
        vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 4, 32u);   /* b_hi */
        vec_packed_int(cg, avx2, 0xF4u, "pmuludq", 0, 1); /* a_lo*b_lo */
        vec_packed_int(cg, avx2, 0xF4u, "pmuludq", 3, 1); /* a_hi*b_lo */
        vec_packed_int(cg, avx2, 0xF4u, "pmuludq", 2, 4); /* a_lo*b_hi */
        vec_packed_int(cg, avx2, 0xD4u, "paddq", 3, 2);
        vec_shift_imm(cg, avx2, 0x73u, 6, "psllq", 3, 32u);
        vec_packed_int(cg, avx2, 0xD4u, "paddq", 0, 3);
      } else if (t == LIR_T_I32) {
        /* Signed 32x32->64 product per lane from the unsigned low-word
         * product pmuludq plus two correction terms:
         *   (a*b)_s = low*low - (a<0 ? low_b<<32 : 0)
         *                       - (b<0 ? low_a<<32 : 0).
         * a<0/b<0 masks come from psrad $31 on the canonical sign-extended
         * slots.  The product overflows i32 iff it differs from the
         * sign-extension of its low 32 bits, checked with pcmpeqd. */
        vec_packed_int(cg, avx2, 0xF4u, "pmuludq", 0, 1);
        vec_copy_reg(cg, avx2, 3, 2);
        vec_shift_imm(cg, avx2, 0x72u, 4, "psrad", 3, 31u);
        vec_copy_reg(cg, avx2, 4, 1);
        vec_packed_int(cg, avx2, 0xDBu, "pand", 4, 6);
        vec_shift_imm(cg, avx2, 0x73u, 6, "psllq", 4, 32u);
        vec_packed_int(cg, avx2, 0xDBu, "pand", 3, 4);
        vec_packed_int(cg, avx2, 0xFBu, "psubq", 0, 3);
        vec_copy_reg(cg, avx2, 3, 1);
        vec_shift_imm(cg, avx2, 0x72u, 4, "psrad", 3, 31u);
        vec_copy_reg(cg, avx2, 4, 2);
        vec_packed_int(cg, avx2, 0xDBu, "pand", 4, 6);
        vec_shift_imm(cg, avx2, 0x73u, 6, "psllq", 4, 32u);
        vec_packed_int(cg, avx2, 0xDBu, "pand", 3, 4);
        vec_packed_int(cg, avx2, 0xFBu, "psubq", 0, 3);
        /* Canonical sign-extended low 32 bits into xmm3. */
        vec_copy_reg(cg, avx2, 3, 0);
        vec_packed_int(cg, avx2, 0xDBu, "pand", 3, 6);
        vec_copy_reg(cg, avx2, 4, 0);
        vec_shift_imm(cg, avx2, 0x72u, 4, "psrad", 4, 31u);
        vec_pshufd(cg, avx2, 4, 4, 0xA0u);
        vec_packed_int(cg, avx2, 0xDBu, "pand", 4, 7);
        vec_packed_int(cg, avx2, 0xEBu, "por", 3, 4);
        /* q = product ^ canonical; fold both dwords of each lane. */
        vec_copy_reg(cg, avx2, 4, 0);
        vec_packed_int(cg, avx2, 0xEFu, "pxor", 4, 3);
        vec_pshufd(cg, avx2, 5, 4, 0xB1u);
        vec_packed_int(cg, avx2, 0xEBu, "por", 4, 5);
        vec_packed_int(cg, avx2, 0xEFu, "pxor", 5, 5);
        vec_packed_int(cg, avx2, 0x76u, "pcmpeqd", 4, 5);
        vec_movmskpd(cg, avx2, R8, 4);
        x_alu_imm(cg, ALU_CMP, 0, R8, avx2 ? 0x0F : 3);
        x_jcc_label(cg, CC_NE, cg->lbl_trap_r0002);
        vec_copy_reg(cg, avx2, 0, 3);
      } else if (t == LIR_T_I64) {
        vec_emit_i64_mul_checked(cg, avx2);
      } else {
        return 0;
      }
      break;
    case LIR_BITAND:
      vec_packed_int(cg, avx2, 0xDBu, "pand", 0, 1);
      break;
    case LIR_BITOR:
      vec_packed_int(cg, avx2, 0xEBu, "por", 0, 1);
      break;
    case LIR_BITXOR:
      vec_packed_int(cg, avx2, 0xEFu, "pxor", 0, 1);
      break;
    case LIR_SHL:
      if (sh != 0u) {
        vec_shift_imm(cg, avx2, 0x73u, 6, "psllq", 0, (uint8_t)sh);
      }
      break;
    case LIR_SHR:
      if (is_signed && !is64) {
        /* psrad on canonical sign-extended 32-bit slots: the low dword
         * becomes sar32(x) and the high dword stays the sign mask, so the
         * 64-bit lane already holds the canonical sign-extended result. */
        if (sh != 0u) {
          vec_shift_imm(cg, avx2, 0x72u, 4, "psrad", 0, (uint8_t)sh);
        }
      } else if (is_signed) {
        /* Arithmetic 64-bit shift: logical shift plus a per-lane sign mask
         * (see vec_sign_mask64); psllq keeps the mask's top sh bits and por
         * fills the shifted-in sign bits. */
        if (sh != 0u) {
          vec_sign_mask64(cg, avx2, 3, 0);
          vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 0, (uint8_t)sh);
          vec_shift_imm(cg, avx2, 0x73u, 6, "psllq", 3, (uint8_t)(64u - sh));
          vec_packed_int(cg, avx2, 0xEBu, "por", 0, 3);
        }
      } else {
        vec_shift_imm(cg, avx2, 0x73u, 2, "psrlq", 0, (uint8_t)sh);
      }
      break;
    default:
      return 0;
  }
  if (mask_result) {
    vec_packed_int(cg, avx2, 0xDBu, "pand", 0, 6);
    if (is_signed) {
      vec_norm_subword(cg, avx2, 0, 1);
    }
  }
  return 1;
}

/* Emit a scalar (tail) comparison root into R8 as canonical bool 0/1. */
static int vec_emit_compare_scalar(Cg *cg, int avx2, const VecLoopMatch *m,
                                   const Reg *src_regs, int32_t disp) {
  const VecExprNode *rn = &m->nodes[m->root];
  uint32_t t = rn->operand_type;
  if (t == LIR_T_F64) {
    int next = 0;
    int l = vec_emit_fp_expr(cg, avx2, m, m->nodes, rn->left, src_regs,
                             &next, 1, disp);
    if (l != 0) {
      return 0;
    }
    x_movapd(cg, 8, 0);
    next = 0;
    int r = vec_emit_fp_expr(cg, avx2, m, m->nodes, rn->right, src_regs,
                             &next, 1, disp);
    if (r != 0) {
      return 0;
    }
    x_movapd(cg, 1, 0);
    x_movapd(cg, 0, 8);
    x_ucomisd(cg, 0, 1);
    switch (rn->op) {
      case LIR_EQ:
        x_setcc(cg, CC_E, R8);
        x_setcc(cg, CC_NP, R9);
        x_movzx_rr8(cg, R8, R8);
        x_movzx_rr8(cg, R9, R9);
        x_alu_rr(cg, ALU_AND, 0, R8, R9);
        break;
      case LIR_NE:
        x_setcc(cg, CC_NE, R8);
        x_setcc(cg, CC_P, R9);
        x_movzx_rr8(cg, R8, R8);
        x_movzx_rr8(cg, R9, R9);
        x_alu_rr(cg, ALU_OR, 0, R8, R9);
        break;
      case LIR_LT:
        x_setcc(cg, CC_B, R8);
        x_setcc(cg, CC_NP, R9);
        x_movzx_rr8(cg, R8, R8);
        x_movzx_rr8(cg, R9, R9);
        x_alu_rr(cg, ALU_AND, 0, R8, R9);
        break;
      case LIR_LE:
        x_setcc(cg, CC_BE, R8);
        x_setcc(cg, CC_NP, R9);
        x_movzx_rr8(cg, R8, R8);
        x_movzx_rr8(cg, R9, R9);
        x_alu_rr(cg, ALU_AND, 0, R8, R9);
        break;
      case LIR_GT:
        x_setcc(cg, CC_A, R8);
        x_movzx_rr8(cg, R8, R8);
        break;
      default:
        x_setcc(cg, CC_AE, R8);
        x_movzx_rr8(cg, R8, R8);
        break;
    }
    return 1;
  }
  int is64 = t == LIR_T_I64 || t == LIR_T_U64;
  int is_signed = t == LIR_T_I32 || t == LIR_T_I64;
  const VecExprNode *ln = &m->nodes[rn->left];
  const VecExprNode *rrn = &m->nodes[rn->right];
  if (ln->left < 0) {
    if (!vec_emit_int_leaf(cg, avx2, m, ln, src_regs, 0, 1, R8)) {
      return 0;
    }
  } else if (!vec_emit_int_expr(cg, avx2, m, rn->left, 1, 0)) {
    return 0;
  }
  /* Integer scalar expressions only use xmm8..xmm15 for save slots. */
  x_movq_gpr_xmm(cg, R8, 7);
  if (rrn->left < 0) {
    if (!vec_emit_int_leaf(cg, avx2, m, rrn, src_regs, 0, 1, R8)) {
      return 0;
    }
  } else if (!vec_emit_int_expr(cg, avx2, m, rn->right, 1, 0)) {
    return 0;
  }
  x_mov_rr(cg, R9, R8);
  x_movq_xmm_gpr(cg, 7, R8);
  x_alu_rr(cg, ALU_CMP, is64, R8, R9);
  Cc cc = CC_E;
  switch (rn->op) {
    case LIR_EQ:
      cc = CC_E;
      break;
    case LIR_NE:
      cc = CC_NE;
      break;
    case LIR_LT:
      cc = is_signed ? CC_L : CC_B;
      break;
    case LIR_LE:
      cc = is_signed ? CC_LE : CC_BE;
      break;
    case LIR_GT:
      cc = is_signed ? CC_G : CC_A;
      break;
    default:
      cc = is_signed ? CC_GE : CC_AE;
      break;
  }
  x_setcc(cg, cc, R8);
  x_movzx_rr8(cg, R8, R8);
  return 1;
}

/* Emit an AVX2 packed comparison root (4x64-bit lanes) into ymm0 as
 * canonical bool 0/1 lanes.  Operand trees are evaluated by the same checked
 * expression walkers, so trapping arithmetic inside comparison operands keeps
 * R0002 semantics. */
static int vec_emit_compare_vec(Cg *cg, const VecLoopMatch *m,
                                const Reg *src_regs) {
  const VecExprNode *rn = &m->nodes[m->root];
  uint32_t t = rn->operand_type;
  uint8_t pred = 0x00u;
  if (t == LIR_T_F64) {
    int next = 0;
    int l = vec_emit_fp_expr(cg, 1, m, m->nodes, rn->left, src_regs, &next,
                             0, 0);
    if (l != 0) {
      return 0;
    }
    int r = vec_emit_fp_expr(cg, 1, m, m->nodes, rn->right, src_regs, &next,
                             0, 0);
    if (r < 0) {
      return 0;
    }
    switch (rn->op) {
      case LIR_EQ:
        pred = 0x00u; /* EQ_OQ */
        break;
      case LIR_NE:
        pred = 0x04u; /* NEQ_UQ */
        break;
      case LIR_LT:
        pred = 0x11u; /* LT_OQ */
        break;
      case LIR_LE:
        pred = 0x12u; /* LE_OQ */
        break;
      case LIR_GT:
        pred = 0x1Eu; /* GT_OQ */
        break;
      default:
        pred = 0x1Du; /* GE_OQ */
        break;
    }
    x_avx_rr3_imm(cg, 1, 0, 1, 0xC2u, "vcmppd", 0, 0, r, pred);
    vec_shift_imm(cg, 1, 0x73u, 2, "psrlq", 0, 63u);
    return 1;
  }
  const VecExprNode *ln = &m->nodes[rn->left];
  const VecExprNode *rr = &m->nodes[rn->right];
  int l_inner = ln->left >= 0;
  int r_inner = rr->left >= 0;
  int is_signed = t == LIR_T_I32 || t == LIR_T_I64;
  int subword = t == LIR_T_I32 || t == LIR_T_U32;
  if (l_inner) {
    if (!vec_emit_int_expr(cg, 1, m, rn->left, 0, 0)) {
      return 0;
    }
    if (r_inner) {
      vec_copy_reg(cg, 1, VEC_SAVE_XMM, 0);
    } else {
      vec_copy_reg(cg, 1, 2, 0);
    }
  }
  if (r_inner) {
    if (!vec_emit_int_expr(cg, 1, m, rn->right, 0,
                           l_inner ? 1 : 0)) {
      return 0;
    }
    vec_copy_reg(cg, 1, 1, 0);
    if (l_inner) {
      vec_copy_reg(cg, 1, 2, VEC_SAVE_XMM);
    }
  }
  if (!l_inner) {
    if (!vec_emit_int_leaf(cg, 1, m, ln, src_regs, 2, 0, RAX)) {
      return 0;
    }
    if (subword && !ln->is_const) {
      vec_norm_subword(cg, 1, 2, is_signed);
    }
  }
  if (!r_inner) {
    if (!vec_emit_int_leaf(cg, 1, m, rr, src_regs, 1, 0, RAX)) {
      return 0;
    }
    if (subword && !rr->is_const) {
      vec_norm_subword(cg, 1, 1, is_signed);
    }
  }
  int need_bias = t == LIR_T_U64 &&
                  (rn->op == LIR_LT || rn->op == LIR_LE ||
                   rn->op == LIR_GT || rn->op == LIR_GE);
  if (need_bias) {
    vec_broadcast_const(cg, 1, 3, 0x8000000000000000ULL);
    vec_packed_int(cg, 1, 0xEFu, "pxor", 2, 3);
    vec_packed_int(cg, 1, 0xEFu, "pxor", 1, 3);
  }
  int cmp_op = rn->op;
  if (cmp_op == LIR_GE) {
    /* a >= b  <=>  !(b > a). */
    cmp_op = LIR_GT;
    x_avx_rr3(cg, 2, 0, 1, 0x37u, "vpcmpgtq", 0, 1, 2);
  } else if (cmp_op == LIR_LE) {
    /* a <= b  <=>  !(a > b). */
    cmp_op = LIR_LT;
    x_avx_rr3(cg, 2, 0, 1, 0x37u, "vpcmpgtq", 0, 2, 1);
  } else if (cmp_op == LIR_GT) {
    x_avx_rr3(cg, 2, 0, 1, 0x37u, "vpcmpgtq", 0, 2, 1);
  } else if (cmp_op == LIR_LT) {
    x_avx_rr3(cg, 2, 0, 1, 0x37u, "vpcmpgtq", 0, 1, 2);
  } else {
    x_avx_rr3(cg, 2, 0, 1, 0x29u, "vpcmpeqq", 0, 2, 1);
  }
  if (rn->op == LIR_NE || rn->op == LIR_GE || rn->op == LIR_LE) {
    vec_packed_int(cg, 1, 0x76u, "pcmpeqd", 3, 3);
    vec_packed_int(cg, 1, 0xEFu, "pxor", 0, 3);
  }
  vec_shift_imm(cg, 1, 0x73u, 2, "psrlq", 0, 63u);
  return 1;
}

/* Emit one matched loop as packed code (SSE2 2-lane or AVX2 4-lane) with a
 * generic scalar tail loop covering 0..lanes-1 remaining elements. */
static void vec_emit_loop(FnGen *g, const VecLoopMatch *m, int avx2,
                          int64_t groups, int64_t tail) {
  Cg *cg = g->cg;
  static const Reg k_src_regs[VEC_MAX_SOURCES] = {RCX, RDX, RSI, RDI};
  Reg src_regs[VEC_MAX_SOURCES];
  for (size_t k = 0u; k < VEC_MAX_SOURCES; k++) {
    src_regs[k] = k_src_regs[k];
  }
  /* Allocate one fresh result array. */
  uint64_t bytes = 8u * (uint64_t)m->count;
  x_mov_imm64(cg, RDI, bytes);
  x_emit_alloc_call(cg);
  /* Load original source array pointers from locals (before the output
   * local is rewritten to the fresh result array). */
  for (size_t k = 0u; k < m->n_src; k++) {
    x_mov_rm(cg, src_regs[k], RBP, fn_local_off(g, m->src_locals[k]));
  }
  /* Publish the fresh output array pointer immediately; the packed loop
   * advances RAX as a cursor while the local keeps the base pointer. */
  x_mov_mr(cg, RBP, fn_local_off(g, m->out_local), RAX);

  if (groups <= 0) {
    cg_fail(cg, "vector loop with zero groups");
    return;
  }
  size_t stride = vec_lane_stride(avx2);
  uint32_t work_type = m->elem_type;
  if (m->elem_type == LIR_T_BOOL && m->root >= 0) {
    work_type = m->nodes[m->root].operand_type;
  }
  if (!m->is_copy && !m->is_const_store &&
      (work_type == LIR_T_I32 || work_type == LIR_T_U32)) {
    vec_load_lane_mask(cg, avx2, 6, 0x00000000FFFFFFFFULL);
    if (work_type == LIR_T_I32) {
      vec_load_lane_mask(cg, avx2, 7, 0xFFFFFFFF00000000ULL);
    }
  }
  x_mov_imm64(cg, R11, (uint64_t)groups);
  size_t loop_lbl = cg_label_new(cg);
  cg_label_def(cg, loop_lbl);
  if (m->is_copy) {
    const VecExprNode *leaf = &m->nodes[m->root];
    int si = vec_src_reg_index(m, leaf->arr_local);
    if (si < 0) {
      cg_fail(cg, "vector copy source missing");
      return;
    }
    vec_load_lanes(cg, avx2, 0, src_regs[si], 0);
    vec_store_lanes(cg, avx2, RAX, 0, 0);
  } else if (m->is_const_store) {
    vec_broadcast_const(cg, avx2, 0, m->nodes[m->root].bits);
    vec_store_lanes(cg, avx2, RAX, 0, 0);
  } else if (m->elem_type == LIR_T_F64) {
    int next_xmm = 0;
    int r = vec_emit_fp_expr(cg, avx2, m, m->nodes, m->root, src_regs,
                             &next_xmm, 0, 0);
    if (r != 0) {
      cg_fail(cg, "vector f64 root did not land in xmm0/ymm0");
      return;
    }
    vec_store_lanes(cg, avx2, RAX, 0, 0);
  } else if (m->elem_type == LIR_T_BOOL) {
    if (!avx2 || !vec_emit_compare_vec(cg, m, src_regs)) {
      cg_fail(cg, "vector compare emission failed");
      return;
    }
    vec_store_lanes(cg, avx2, RAX, 0, 0);
  } else {
    if (m->elem_type != m->nodes[m->root].type ||
        !vec_emit_int_expr(cg, avx2, m, m->root, 0, 0)) {
      cg_fail(cg, "vector integer expression emission failed");
      return;
    }
    vec_store_lanes(cg, avx2, RAX, 0, 0);
  }
  x_alu_imm(cg, ALU_ADD, 1, RAX, (int32_t)stride);
  for (size_t k = 0u; k < m->n_src; k++) {
    x_alu_imm(cg, ALU_ADD, 1, src_regs[k], (int32_t)stride);
  }
  x_alu_imm(cg, ALU_SUB, 1, R11, 1);
  x_jcc_label(cg, CC_NE, loop_lbl);

  if (tail > 0) {
    /* Generic scalar tail loop for the remaining `tail` elements.  The
     * packed loop left every source cursor and RAX at the first tail slot. */
    x_mov_rr(cg, R10, RAX);
    x_mov_imm64(cg, R11, (uint64_t)tail);
    size_t tail_lbl = cg_label_new(cg);
    cg_label_def(cg, tail_lbl);
    if (m->is_copy) {
      const VecExprNode *leaf = &m->nodes[m->root];
      int si = vec_src_reg_index(m, leaf->arr_local);
      if (si < 0) {
        cg_fail(cg, "vector tail source missing");
        return;
      }
      x_mov_rm(cg, R8, src_regs[si], 0);
      x_mov_mr(cg, R10, 0, R8);
    } else if (m->is_const_store) {
      x_mov_imm64(cg, R8, m->nodes[m->root].bits);
      x_mov_mr(cg, R10, 0, R8);
    } else if (m->elem_type == LIR_T_F64) {
      int next_xmm = 0;
      int r = vec_emit_fp_expr(cg, avx2, m, m->nodes, m->root, src_regs,
                               &next_xmm, 1, 0);
      if (r != 0) {
        cg_fail(cg, "vector f64 tail did not land in xmm0");
        return;
      }
      x_movq_store_mem(cg, R10, 0, 0);
    } else if (m->elem_type == LIR_T_BOOL) {
      if (!avx2 || !vec_emit_compare_scalar(cg, avx2, m, src_regs, 0)) {
        cg_fail(cg, "vector compare tail emission failed");
        return;
      }
      x_mov_mr(cg, R10, 0, R8);
    } else {
      if (!vec_emit_int_expr(cg, avx2, m, m->root, 1, 0)) {
        cg_fail(cg, "vector integer tail emission failed");
        return;
      }
      x_mov_mr(cg, R10, 0, R8);
    }
    x_alu_imm(cg, ALU_ADD, 1, R10, 8);
    for (size_t k = 0u; k < m->n_src; k++) {
      x_alu_imm(cg, ALU_ADD, 1, src_regs[k], 8);
    }
    x_alu_imm(cg, ALU_SUB, 1, R11, 1);
    x_jcc_label(cg, CC_NE, tail_lbl);
  }
  /* Materialize the canonical post-loop induction value i == N. */
  x_mov_imm64(cg, RAX, (uint64_t)m->count);
  x_mov_mr(cg, RBP, fn_local_off(g, m->iv), RAX);
}

/* Emit a packed AVX2 integer min/max reduction loop with scalar horizontal
 * combine and scalar tail.  All lanes hold canonical 64-bit values (i32
 * sign-extended, u32 zero-extended); signed/unsigned comparisons therefore
 * reduce to signed 64-bit compare, with a sign-bit bias for u64. */
static void vec_emit_reduction_loop(FnGen *g, const VecLoopMatch *m) {
  Cg *cg = g->cg;
  if (!cg->use_avx2 || m->count < 4 || m->n_src != 1u) {
    cg_fail(cg, "packed reduction requires AVX2 and at least four elements");
    return;
  }
  uint32_t t = m->elem_type;
  int is_u64 = t == LIR_T_U64;
  int is_max = m->reduction_is_max;
  int is_signed = !m->reduction_unsigned;
  const Reg base = RCX;
  x_mov_rm(cg, R8, RBP, fn_local_off(g, m->accumulator));
  x_mov_rm(cg, base, RBP, fn_local_off(g, m->array_local));
  x_avx_movq_gpr_xmm(cg, R8, 0);
  x_avx_pbroadcastq(cg, 0, 0);
  if (is_u64) {
    vec_broadcast_const(cg, 1, 4, 0x8000000000000000ULL);
    vec_packed_int(cg, 1, 0xEFu, "pxor", 0, 4);
  }
  int64_t groups = m->count / 4;
  int64_t tail = m->count % 4;
  x_mov_imm64(cg, R11, (uint64_t)groups);
  size_t loop_lbl = cg_label_new(cg);
  cg_label_def(cg, loop_lbl);
  vec_load_lanes(cg, 1, 1, base, 0);
  if (is_u64) {
    vec_packed_int(cg, 1, 0xEFu, "pxor", 1, 4);
  }
  if (is_max) {
    x_avx_rr3(cg, 2, 0, 1, 0x37u, "vpcmpgtq", 2, 1, 0);
  } else {
    x_avx_rr3(cg, 2, 0, 1, 0x37u, "vpcmpgtq", 2, 0, 1);
  }
  x_avx_rr3(cg, 1, 0, 1, 0xDFu, "vpandn", 3, 2, 0);
  vec_packed_int(cg, 1, 0xDBu, "pand", 1, 2);
  vec_packed_int(cg, 1, 0xEBu, "por", 3, 1);
  vec_copy_reg(cg, 1, 0, 3);
  x_alu_imm(cg, ALU_ADD, 1, base, 32);
  x_alu_imm(cg, ALU_SUB, 1, R11, 1);
  x_jcc_label(cg, CC_NE, loop_lbl);
  if (is_u64) {
    vec_packed_int(cg, 1, 0xEFu, "pxor", 0, 4);
  }
  x_avx_extract128(cg, 2, 0, 1);
  x_avx_movq_xmm_gpr(cg, 0, R8);
  x_avx_extractq(cg, R9, 0, 1);
  Cc keep = is_max ? (is_signed ? CC_GE : CC_AE)
                   : (is_signed ? CC_LE : CC_BE);
  size_t skip = cg_label_new(cg);
  x_alu_rr(cg, ALU_CMP, 1, R8, R9);
  x_jcc_label(cg, keep, skip);
  x_mov_rr(cg, R8, R9);
  cg_label_def(cg, skip);
  x_avx_movq_xmm_gpr(cg, 2, R9);
  skip = cg_label_new(cg);
  x_alu_rr(cg, ALU_CMP, 1, R8, R9);
  x_jcc_label(cg, keep, skip);
  x_mov_rr(cg, R8, R9);
  cg_label_def(cg, skip);
  x_avx_extractq(cg, R9, 2, 1);
  skip = cg_label_new(cg);
  x_alu_rr(cg, ALU_CMP, 1, R8, R9);
  x_jcc_label(cg, keep, skip);
  x_mov_rr(cg, R8, R9);
  cg_label_def(cg, skip);
  if (tail > 0) {
    x_mov_imm64(cg, R11, (uint64_t)tail);
    size_t tail_lbl = cg_label_new(cg);
    cg_label_def(cg, tail_lbl);
    x_mov_rm(cg, R9, base, 0);
    skip = cg_label_new(cg);
    x_alu_rr(cg, ALU_CMP, 1, R8, R9);
    x_jcc_label(cg, keep, skip);
    x_mov_rr(cg, R8, R9);
    cg_label_def(cg, skip);
    x_alu_imm(cg, ALU_ADD, 1, base, 8);
    x_alu_imm(cg, ALU_SUB, 1, R11, 1);
    x_jcc_label(cg, CC_NE, tail_lbl);
  }
  x_mov_mr(cg, RBP, fn_local_off(g, m->accumulator), R8);
  x_mov_imm64(cg, RAX, (uint64_t)m->count);
  x_mov_mr(cg, RBP, fn_local_off(g, m->iv), RAX);
}

static void emit_frame_push(Cg *cg, size_t fi) {
  cg->cur_shadow = 0;
  if (cg->failed || !cg->shadow_enabled || fi >= cg->n_frame_desc ||
      cg->frame_desc[fi] < 0) {
    return;
  }
  cg->cur_shadow = 1;
  x_lea_rip(cg, RDI, cg->frame_desc[fi], 0);
  x_call_name(cg, cg->shared_runtime ? "lang_rt_frame_push"
                                     : "__lang_frame_push");
}

static void emit_frame_pop(Cg *cg) {
  if (cg->failed || !cg->cur_shadow) {
    return;
  }
  x_call_name(cg, cg->shared_runtime ? "lang_rt_frame_pop"
                                     : "__lang_frame_pop");
}

/* Native tail-position direct call lowering for the stack-slot path.  The
 * caller has already popped its shadow frame above; load arguments from the
 * current frame slots into ABI registers, then tear down the frame and jump
 * to the callee so the callee's RET returns directly to our caller.  Only
 * register-only scalar signatures reach here (see tailcall.h), and the
 * caller's return type equals the callee's. */
static void emit_tail_user_call(FnGen *g, const LangIrInstr *in, size_t d) {
  Cg *cg = g->cg;
  const LangIrFunction *callee = &g->mod->funcs[in->a];
  size_t n = callee->n_params;
  size_t base = d - n;
  emit_frame_pop(cg);
  size_t gi = 0u;
  size_t xi = 0u;
  for (size_t k = 0u; k < n; k++) {
    uint32_t pt = callee->param_types[k];
    if (pt == LIR_T_F64) {
      emit_load_slot(g, base + k, RAX);
      x_movq_gpr_xmm(cg, RAX, (int)xi);
      xi++;
    } else {
      emit_load_slot(g, base + k, k_arg_gpr[gi]);
      gi++;
    }
  }
  char name[160];
  fn_symbol_name(g->mod, in->a, name, sizeof(name));
  x_mov_rr(cg, RSP, RBP);
  x_pop(cg, RBP);
  x_jmp_name(cg, name);
  cg->tail_calls_native++;
}

static void emit_function_stack(Cg *cg, const LangIrModule *mod, size_t fi,
                                size_t **out_low, size_t **out_high) {
  const LangIrFunction *fn = &mod->funcs[fi];
  if (out_low != NULL) *out_low = NULL;
  if (out_high != NULL) *out_high = NULL;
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
  LangIrRangeProof proof;
  memset(&proof, 0, sizeof(proof));
  if (lang_ir_range_proof_compute(mod, fn, &proof) != 0) {
    lang_ir_range_proof_free(&proof);
    cg_fail(cg, "out of memory computing range proofs");
    analysis_free(&g.an);
    return;
  }
  g.proof = &proof;
  size_t *local_low = NULL;
  size_t *local_high = NULL;
  if (fn->n_locals > 0u) {
    local_low = (size_t *)calloc(fn->n_locals, sizeof(size_t));
    local_high = (size_t *)calloc(fn->n_locals, sizeof(size_t));
    if (local_low == NULL || local_high == NULL) {
      free(local_low);
      free(local_high);
      cg_fail(cg, "out of memory recording debug local ranges");
      return;
    }
    for (size_t k = 0u; k < fn->n_locals; k++) {
      local_low[k] = SIZE_MAX;
    }
  }
  if (out_low != NULL) *out_low = local_low;
  if (out_high != NULL) *out_high = local_high;
  if (fn->n_locals > SIZE_MAX - g.an.max_depth ||
      fn->n_locals + g.an.max_depth > SIZE_MAX / 8u ||
      g.an.max_spill > SIZE_MAX / 8u) {
    cg_fail(cg, "frame size overflow");
    goto cleanup;
  }
  size_t region = 8u * (fn->n_locals + g.an.max_depth);
  size_t outsz = 8u * g.an.max_spill;
  if (region > SIZE_MAX - outsz || region + outsz > SIZE_MAX - 15u) {
    cg_fail(cg, "frame size overflow");
    goto cleanup;
  }
  size_t total = region + outsz;
  total = (total + 15u) & ~(size_t)15u;
  if (total > (size_t)INT32_MAX) {
    cg_fail(cg, "frame size overflow");
    goto cleanup;
  }
  g.framesize = (int32_t)total;
  g.epi_label = cg_label_new(cg);
  size_t nl = fn->n_labels == 0 ? 1u : (size_t)fn->n_labels;
  g.ulabels = (size_t *)calloc(nl, sizeof(size_t));
  g.ulabel_def = (unsigned char *)calloc(nl, 1u);
  if (g.ulabels == NULL || g.ulabel_def == NULL) {
    cg_fail(cg, "out of memory");
    goto cleanup;
  }
  for (uint32_t l = 0; l < fn->n_labels; l++) {
    g.ulabels[l] = cg_label_new(cg);
  }
  char sym[160];
  fn_symbol_name(mod, fi, sym, sizeof(sym));
  (void)cg_begin_code(cg, sym, 1, 1);
  x_push(cg, RBP);
  x_mov_rr(cg, RBP, RSP);
  if (g.framesize > 0) {
    x_alu_imm(cg, ALU_SUB, 1, RSP, g.framesize);
  }
  size_t gi = 0;
  size_t xi = 0;
  size_t spill = 0;
  for (size_t k = 0; k < fn->n_params; k++) {
    int32_t ldisp = fn_local_off(&g, (uint32_t)k);
    if (fn->param_types[k] == LIR_T_F64) {
      if (xi < 8u) {
        x_movq_xmm_gpr(cg, (int)xi, RAX);
        x_mov_mr(cg, RBP, ldisp, RAX);
        xi++;
      } else {
        x_mov_rm(cg, RAX, RBP, (int32_t)(16u + 8u * spill));
        x_mov_mr(cg, RBP, ldisp, RAX);
        spill++;
      }
    } else {
      if (gi < 6u) {
        x_mov_mr(cg, RBP, ldisp, k_arg_gpr[gi]);
        gi++;
      } else {
        x_mov_rm(cg, RAX, RBP, (int32_t)(16u + 8u * spill));
        x_mov_mr(cg, RBP, ldisp, RAX);
        spill++;
      }
    }
  }
  emit_frame_push(cg, fi);
  for (size_t pos = 0; pos < fn->n_instrs; pos++) {
    size_t d = g.an.depth[pos];
    if (d == SIZE_MAX) {
      continue;
    }
    const LangIrInstr *in = &fn->instrs[pos];
    size_t line_off = cg->code.len;
    VecLoopMatch vm;
    if (vec_match_loop_full(mod, fn, pos, &vm, cg->use_avx2,
                            cg->use_avx2, 4u)) {
      int use_avx = cg->use_avx2 && vm.count >= 4;
      int64_t groups = use_avx ? vm.count / 4 : vm.pairs;
      int64_t tail = use_avx ? vm.count % 4 : vm.tail;
      if (vm.is_reduction) {
        vec_emit_reduction_loop(&g, &vm);
      } else {
        vec_emit_loop(&g, &vm, use_avx, groups, tail);
      }
      if (!cg->failed) {
        size_t packed = (size_t)((use_avx ? 4 : 2) * groups);
        size_t loop_bytes = cg->code.len - line_off;
        cg->loops_vectorized++;
        cg->vector_packed_elements += packed;
        cg->vector_tail_elements += (size_t)tail;
        cg->vector_loop_bytes += loop_bytes;
        if (vm.is_reduction) {
          cg->vector_reduction_loops++;
          cg->vector_reduction_elements += (size_t)vm.count;
        }
        if (use_avx) {
          cg->vector_avx2_loops++;
          cg->vector_avx2_packed_elements += packed;
          cg->vector_avx2_loop_bytes += loop_bytes;
        }
        if (cg->code.len > line_off) {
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
              if (cg->code.len > local_high[rin->a]) {
                local_high[rin->a] = cg->code.len;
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
          cg_label_def(cg, g.ulabels[in->a]);
        }
        break;
      case LIR_PUSH_I32: {
        int64_t v = (int64_t)(int32_t)in->i64;
        x_mov_imm64(cg, RAX, (uint64_t)v);
        emit_store_slot(&g, d, RAX);
        break;
      }
      case LIR_PUSH_I64:
        x_mov_imm64(cg, RAX, (uint64_t)in->i64);
        emit_store_slot(&g, d, RAX);
        break;
      case LIR_PUSH_U32:
        x_mov_imm64(cg, RAX, (uint64_t)(uint32_t)in->u64);
        emit_store_slot(&g, d, RAX);
        break;
      case LIR_PUSH_U64:
        x_mov_imm64(cg, RAX, (uint64_t)in->u64);
        emit_store_slot(&g, d, RAX);
        break;
      case LIR_PUSH_BOOL:
        x_mov_imm64(cg, RAX, in->u64 != 0u ? 1u : 0u);
        emit_store_slot(&g, d, RAX);
        break;
      case LIR_PUSH_F64: {
        uint64_t bits = 0;
        memcpy(&bits, &in->f64, sizeof(bits));
        x_mov_imm64(cg, RAX, bits);
        emit_store_slot(&g, d, RAX);
        break;
      }
      case LIR_PUSH_STR:
        if (in->a >= mod->n_strings) {
          cg_fail(cg, "string index out of range");
          break;
        }
        x_lea_rip(cg, RAX, cg->str_desc[in->a], 0);
        emit_store_slot(&g, d, RAX);
        break;
      case LIR_FN_ADDR: {
        char fname[160];
        if (in->a >= mod->n_funcs) {
          cg_fail(cg, "function index out of range");
          break;
        }
        fn_symbol_name(mod, in->a, fname, sizeof(fname));
        x_lea_csym(cg, RAX, fname);
        emit_store_slot(&g, d, RAX);
        break;
      }
      case LIR_LOAD_LOCAL:
        x_mov_rm(cg, RAX, RBP, fn_local_off(&g, in->a));
        emit_store_slot(&g, d, RAX);
        break;
      case LIR_STORE_LOCAL:
        emit_load_slot(&g, d - 1u, RAX);
        x_mov_mr(cg, RBP, fn_local_off(&g, in->a), RAX);
        break;
      case LIR_LOAD_GLOBAL:
        if (in->a >= mod->n_globals) {
          cg_fail(cg, "global index out of range");
          break;
        }
        x_lea_rip(cg, RCX, cg->global_sym[in->a], 0);
        x_mov_rm(cg, RAX, RCX, 0);
        emit_store_slot(&g, d, RAX);
        break;
      case LIR_STORE_GLOBAL:
        if (in->a >= mod->n_globals) {
          cg_fail(cg, "global index out of range");
          break;
        }
        x_lea_rip(cg, RCX, cg->global_sym[in->a], 0);
        emit_load_slot(&g, d - 1u, RAX);
        x_mov_mr(cg, RCX, 0, RAX);
        break;
      case LIR_ARRAY_NEW: {
        uint32_t count = in->a;
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        uint64_t words = lang_ir_native_array_words(mod, in->type, count);
        x_mov_imm64(cg, RDI, 8u * (words == 0u ? 1u : words));
        x_emit_alloc_call(cg);
        x_mov_rr(cg, R8, RAX);
        for (uint32_t k = 0; k < count; k++) {
          emit_load_slot(&g, d - (size_t)count + (size_t)k, RAX);
          x_store_cell(cg, array_slot_at(elem, k), R8, RAX);
        }
        emit_store_slot(&g, d - (size_t)count, R8);
        break;
      }
      case LIR_ARRAY_GET: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        emit_load_slot(&g, d - 2u, RCX);
        emit_load_slot(&g, d - 1u, RAX);
        if (x64_proof_has(g.proof, pos, LANG_IR_PROOF_INDEX_BOUNDS)) {
          cg->proof_checks_elided++;
        } else {
          emit_bounds_check_imm(cg, len);
        }
        if (elem.shift > 0u) {
          x_shift_imm(cg, SH_SHL, 1, RAX, elem.shift);
        }
        x_alu_rr(cg, ALU_ADD, 1, RAX, RCX);
        x_load_cell(cg, elem, RAX, RAX);
        emit_store_slot(&g, d - 2u, RAX);
        break;
      }
      case LIR_ARRAY_SET: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        uint64_t words = lang_ir_native_array_words(mod, in->type, len);
        emit_load_slot(&g, d - 2u, RAX);
        if (x64_proof_has(g.proof, pos, LANG_IR_PROOF_INDEX_BOUNDS)) {
          cg->proof_checks_elided++;
        } else {
          emit_bounds_check_imm(cg, len);
        }
        x_mov_imm64(cg, RDI, 8u * (words == 0u ? 1u : words));
        x_emit_alloc_call(cg);
        x_mov_rr(cg, R8, RAX);
        emit_load_slot(&g, d - 3u, RCX);
        for (uint64_t k = 0; k < words; k++) {
          x_mov_rm(cg, RAX, RCX, (int32_t)(8u * (size_t)k));
          x_mov_mr(cg, R8, (int32_t)(8u * (size_t)k), RAX);
        }
        emit_load_slot(&g, d - 2u, RAX);
        if (elem.shift > 0u) {
          x_shift_imm(cg, SH_SHL, 1, RAX, elem.shift);
        }
        x_alu_rr(cg, ALU_ADD, 1, RAX, R8);
        emit_load_slot(&g, d - 1u, RDX);
        x_store_cell(cg, elem, RAX, RDX);
        emit_store_slot(&g, d - 3u, R8);
        break;
      }
      case LIR_STRUCT_NEW: {
        uint32_t count = in->a;
        uint64_t words = lang_ir_native_struct_words(mod, in->type);
        x_mov_imm64(cg, RDI, 8u * (words == 0u ? 1u : words));
        x_emit_alloc_call(cg);
        x_mov_rr(cg, R8, RAX);
        for (uint32_t k = 0; k < count; k++) {
          emit_load_slot(&g, d - (size_t)count + (size_t)k, RAX);
          x_store_cell(cg, lang_ir_native_field(mod, in->type, k), R8, RAX);
        }
        emit_store_slot(&g, d - (size_t)count, R8);
        break;
      }
      case LIR_STRUCT_GET:
        emit_load_slot(&g, d - 1u, RAX);
        x_load_cell(cg, lang_ir_native_field(mod, in->type, in->a), RAX, RAX);
        emit_store_slot(&g, d - 1u, RAX);
        break;
      case LIR_STRUCT_SET: {
        uint64_t words = lang_ir_native_struct_words(mod, in->type);
        x_mov_imm64(cg, RDI, 8u * (words == 0u ? 1u : words));
        x_emit_alloc_call(cg);
        x_mov_rr(cg, R8, RAX);
        emit_load_slot(&g, d - 2u, RCX);
        for (uint64_t k = 0; k < words; k++) {
          x_mov_rm(cg, RAX, RCX, (int32_t)(8u * (size_t)k));
          x_mov_mr(cg, R8, (int32_t)(8u * (size_t)k), RAX);
        }
        emit_load_slot(&g, d - 1u, RDX);
        x_store_cell(cg, lang_ir_native_field(mod, in->type, in->a), R8, RDX);
        emit_store_slot(&g, d - 2u, R8);
        break;
      }
      case LIR_BOX_NEW: {
        x_mov_imm64(cg, RDI, BOX_HEADER_BYTES + 8u);
        x_emit_alloc_call(cg);
        x_mov_rr(cg, R8, RAX);
        x_mov_imm64(cg, RAX, BOX_CELL_MAGIC);
        x_mov_mr(cg, R8, 0, RAX);
        emit_load_slot(&g, d - 1u, RAX);
        x_mov_mr(cg, R8, (int32_t)BOX_HEADER_BYTES, RAX);
        x_lea(cg, RAX, R8, (int32_t)BOX_HEADER_BYTES);
        emit_store_slot(&g, d - 1u, RAX);
        break;
      }
      case LIR_BOX_GET:
        emit_load_slot(&g, d - 1u, RAX);
        x_mov_rm(cg, RAX, RAX, 0);
        emit_store_slot(&g, d - 1u, RAX);
        break;
      case LIR_BOX_SET:
        emit_load_slot(&g, d - 2u, RAX);
        emit_load_slot(&g, d - 1u, RDX);
        x_mov_mr(cg, RAX, 0, RDX);
        emit_store_slot(&g, d - 2u, RAX);
        break;
      case LIR_BOX_FREE: {
        emit_load_slot(&g, d - 1u, RAX);
        x_test_rr(cg, 1, RAX, RAX);
        x_jcc_label(cg, CC_E, cg->lbl_trap_dangling_view);
        x_alu_rr(cg, ALU_XOR, 1, RDX, RDX);
        x_mov_mr(cg, RAX, -(int32_t)BOX_HEADER_BYTES, RDX);
        if (cg->shared_runtime) {
          x_mov_rr(cg, RDI, RAX);
          x_alu_imm(cg, ALU_SUB, 1, RDI, BOX_HEADER_BYTES);
          x_call_name(cg, "lang_rt_free");
        }
        break;
      }
      case LIR_LADDR_LOCAL:
        x_lea(cg, RAX, RBP, fn_local_off(&g, in->a));
        emit_store_slot(&g, d, RAX);
        break;
      case LIR_LADDR_GLOBAL:
        if (in->a >= mod->n_globals) {
          cg_fail(cg, "global index out of range");
          break;
        }
        x_lea_rip(cg, RAX, cg->global_sym[in->a], 0);
        emit_store_slot(&g, d, RAX);
        break;
      case LIR_LFIELD_ADDR:
        emit_load_slot(&g, d - 1u, RAX);
        x_mov_rm(cg, RAX, RAX, 0);
        x_lea(cg, RAX, RAX,
              (int32_t)lang_ir_native_field(mod, in->type, in->a).offset);
        emit_store_slot(&g, d - 1u, RAX);
        break;
      case LIR_LARRAY_ADDR: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        emit_load_slot(&g, d - 2u, RCX);
        x_mov_rm(cg, RCX, RCX, 0);
        emit_load_slot(&g, d - 1u, RAX);
        if (x64_proof_has(g.proof, pos, LANG_IR_PROOF_INDEX_BOUNDS)) {
          cg->proof_checks_elided++;
        } else {
          emit_bounds_check_imm(cg, len);
        }
        x_shift_imm(cg, SH_SHL, 1, RAX, 3u);
        x_alu_rr(cg, ALU_ADD, 1, RAX, RCX);
        emit_store_slot(&g, d - 2u, RAX);
        break;
      }
      case LIR_PTR_LOAD:
        emit_load_slot(&g, d - 1u, RAX);
        x_test_rr(cg, 1, RAX, RAX);
        x_jcc_label(cg, CC_E, cg->lbl_trap_null);
        x_mov_rm(cg, RAX, RAX, 0);
        emit_store_slot(&g, d - 1u, RAX);
        break;
      case LIR_PTR_STORE:
        emit_load_slot(&g, d - 2u, RAX);
        x_test_rr(cg, 1, RAX, RAX);
        x_jcc_label(cg, CC_E, cg->lbl_trap_null);
        emit_load_slot(&g, d - 1u, RDX);
        x_mov_mr(cg, RAX, 0, RDX);
        emit_store_slot(&g, d - 2u, RDX);
        break;
      case LIR_VIEW_NEW: {
        uint64_t kind = in->u64;
        x_mov_imm64(cg, RDI, VIEW_DESC_BYTES);
        x_emit_alloc_call(cg);
        x_mov_rr(cg, R8, RAX);
        emit_load_slot(&g, d - 1u, RCX);
        x_mov_mr(cg, R8, 0, RCX);
        x_mov_imm64(cg, RCX, (uint64_t)in->a);
        x_mov_mr(cg, R8, 8, RCX);
        if (kind == VIEW_KIND_INHERIT) {
          emit_load_slot(&g, d - 2u, RCX);
          x_test_rr(cg, 1, RCX, RCX);
          x_jcc_label(cg, CC_E, cg->lbl_trap_dangling_view);
          x_mov_rm(cg, RDX, RCX, 16);
          x_alu_imm(cg, ALU_AND, 1, RDX, (int32_t)~VIEW_FLAG_MUT);
          if (in->b != 0u) {
            x_alu_imm(cg, ALU_OR, 1, RDX, VIEW_FLAG_MUT);
          }
          x_mov_mr(cg, R8, 16, RDX);
          x_mov_rm(cg, RDX, RCX, 24);
          x_mov_mr(cg, R8, 24, RDX);
        } else {
          uint64_t flags = (kind << VIEW_KIND_SHIFT) |
                           (in->b != 0u ? VIEW_FLAG_MUT : 0u);
          x_mov_imm64(cg, RCX, flags);
          x_mov_mr(cg, R8, 16, RCX);
          if (kind == VIEW_KIND_BOX) {
            emit_load_slot(&g, d - 2u, RCX);
            x_test_rr(cg, 1, RCX, RCX);
            x_jcc_label(cg, CC_E, cg->lbl_trap_dangling_view);
            x_alu_imm(cg, ALU_SUB, 1, RCX, BOX_HEADER_BYTES);
            x_mov_mr(cg, R8, 24, RCX);
          } else if (kind == VIEW_KIND_LOCAL) {
            emit_load_slot(&g, d - 2u, RCX);
            x_test_rr(cg, 1, RCX, RCX);
            x_jcc_label(cg, CC_E, cg->lbl_trap_dangling_view);
            x_mov_mr(cg, R8, 24, RCX);
          } else {
            x_alu_rr(cg, ALU_XOR, 1, RCX, RCX);
            x_mov_mr(cg, R8, 24, RCX);
          }
        }
        emit_store_slot(&g, d - 2u, R8);
        break;
      }
      case LIR_VIEW_GET:
        emit_view_validate(&g, d - 1u, 0);
        emit_load_slot(&g, d - 1u, RAX);
        x_mov_rm(cg, RAX, RAX, 0);
        x_mov_rm(cg, RAX, RAX, 0);
        emit_store_slot(&g, d - 1u, RAX);
        break;
      case LIR_VIEW_SET:
        emit_view_validate(&g, d - 2u, 1);
        emit_load_slot(&g, d - 1u, RAX);
        emit_load_slot(&g, d - 2u, RCX);
        x_mov_rm(cg, RCX, RCX, 0);
        x_mov_mr(cg, RCX, 0, RAX);
        emit_store_slot(&g, d - 2u, RAX);
        break;
      case LIR_VIEW_TARGET:
        emit_view_validate(&g, d - 1u, in->a != 0u);
        emit_load_slot(&g, d - 1u, RAX);
        x_mov_rm(cg, RAX, RAX, 0);
        emit_store_slot(&g, d - 1u, RAX);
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
        emit_load_slot(&g, islot, RAX);
        emit_load_slot(&g, hslot, RCX);
        x_mov_rm(cg, RDX, RCX, 8);
        emit_bounds_check_rdx(cg);
        emit_load_slot(&g, hslot, RCX);
        x_mov_rm(cg, RCX, RCX, 0);
        x_mov_rm(cg, RCX, RCX, 0);
        x_shift_imm(cg, SH_SHL, 1, RAX, 3u);
        x_alu_rr(cg, ALU_ADD, 1, RAX, RCX);
        if (in->op == LIR_VIEW_INDEX_ADDR) {
          emit_store_slot(&g, hslot, RAX);
        } else if (in->op == LIR_VIEW_INDEX_GET) {
          x_mov_rm(cg, RAX, RAX, 0);
          emit_store_slot(&g, hslot, RAX);
        } else {
          emit_load_slot(&g, d - 1u, RDX);
          x_mov_mr(cg, RAX, 0, RDX);
          emit_store_slot(&g, hslot, RDX);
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
            emit_load_slot(&g, d - 1u, RAX);
          } else {
            x_mov_imm64(cg, RAX, 0u);
          }
          emit_store_slot(&g, d - (size_t)payload, RAX);
          break;
        }
        if (packing != LANG_IR_ENUM_PACK_NONE) {
          unsigned tshift = lang_ir_enum_tag_shift(mod, in->type);
          uint64_t base = tshift >= 64u ? 0u
                          : ((uint64_t)variant << tshift);
          x_mov_imm64(cg, RAX, base);
          for (uint32_t k = 0; k < payload; k++) {
            unsigned pwidth = lang_ir_enum_payload_width(
                mod, in->type, variant, k);
            if (pwidth == 0u) {
              pwidth = 32u;
            }
            unsigned pshift = lang_ir_enum_payload_shift(mod, in->type,
                                                         variant, k);
            emit_load_slot(&g, d - (size_t)payload + (size_t)k, RCX);
            x_enum_mask_low(cg, RCX, pwidth);
            if (pshift > 0u && pshift < 64u) {
              x_shift_imm(cg, SH_SHL, 1, RCX, (uint8_t)pshift);
            }
            x_alu_rr(cg, ALU_OR, 1, RAX, RCX);
          }
          emit_store_slot(&g, d - (size_t)payload, RAX);
          break;
        }
        uint32_t total_p = enum_total_payloads(mod, in->type);
        uint32_t prefix = enum_variant_prefix(mod, in->type, variant);
        uint64_t bytes = 8u * (uint64_t)(1u + total_p);
        x_mov_imm64(cg, RDI, bytes);
        x_emit_alloc_call(cg);
        x_mov_rr(cg, R8, RAX);
        x_mov_imm64(cg, RAX, (uint64_t)variant);
        x_mov_mr(cg, R8, 0, RAX);
        for (uint32_t k = 0; k < payload; k++) {
          emit_load_slot(&g, d - (size_t)payload + (size_t)k, RAX);
          x_mov_mr(cg, R8, (int32_t)(8u * (size_t)(1u + prefix + k)), RAX);
        }
        emit_store_slot(&g, d - (size_t)payload, R8);
        break;
      }
      case LIR_ENUM_TAG: {
        int packing = lang_ir_enum_packing(mod, in->type);
        emit_load_slot(&g, d - 1u, RAX);
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          x_enum_niche_tag(cg, mod, in->type);
        } else if (packing != LANG_IR_ENUM_PACK_NONE) {
          unsigned tshift = lang_ir_enum_tag_shift(mod, in->type);
          if (tshift >= 64u) {
            x_mov_imm64(cg, RAX, 0u);
          } else if (tshift > 0u) {
            x_shift_imm(cg, SH_SHR, 1, RAX, (uint8_t)tshift);
          }
        } else {
          x_mov_rm(cg, RAX, RAX, 0);
          x_movsxd(cg, RAX, RAX);
        }
        emit_store_slot(&g, d - 1u, RAX);
        break;
      }
      case LIR_ENUM_PAYLOAD: {
        int packing = lang_ir_enum_packing(mod, in->type);
        emit_load_slot(&g, d - 1u, RAX);
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          emit_store_slot(&g, d - 1u, RAX);
          break;
        }
        if (packing != LANG_IR_ENUM_PACK_NONE) {
          unsigned pshift = lang_ir_enum_payload_shift(mod, in->type,
                                                       in->a, in->b);
          if (pshift > 0u && pshift < 64u) {
            x_shift_imm(cg, SH_SHR, 1, RAX, (uint8_t)pshift);
          } else if (pshift >= 64u) {
            x_mov_imm64(cg, RAX, 0u);
          }
          x_enum_decode_payload_reg(cg, mod, in->type, in->a, in->b, RAX);
          emit_store_slot(&g, d - 1u, RAX);
          break;
        }
        uint32_t prefix = enum_variant_prefix(mod, in->type, in->a);
        x_mov_rm(cg, RAX, RAX,
                 (int32_t)(8u * (size_t)(1u + prefix + in->b)));
        emit_store_slot(&g, d - 1u, RAX);
        break;
      }
      case LIR_STR_LEN:
        emit_load_slot(&g, d - 1u, RAX);
        x_emit_str_len_call(cg, RAX);
        emit_store_slot(&g, d - 1u, RAX);
        break;
      case LIR_STR_GET:
        emit_load_slot(&g, d - 2u, RCX);
        emit_load_slot(&g, d - 1u, RAX);
        if (x64_proof_has(g.proof, pos, LANG_IR_PROOF_STR_BOUNDS)) {
          cg->proof_checks_elided++;
        } else {
          x_mov_rm(cg, RDX, RCX, 8);
          emit_bounds_check_rdx(cg);
        }
        x_mov_rm(cg, RCX, RCX, 0);
        x_alu_rr(cg, ALU_ADD, 1, RAX, RCX);
        x_movzx_rm8(cg, RAX, RAX, 0);
        emit_store_slot(&g, d - 2u, RAX);
        break;
      case LIR_CAST: {
        uint32_t src_type = g.an.top[pos];
        emit_load_slot(&g, d - 1u, RAX);
        emit_cast_value(&g, in, src_type);
        emit_store_slot(&g, d - 1u, RAX);
        break;
      }
      case LIR_NEG:
        emit_load_slot(&g, d - 1u, RAX);
        if (in->type == LIR_T_F64) {
          x_mov_imm64(cg, RCX, 0x8000000000000000ULL);
          x_alu_rr(cg, ALU_XOR, 1, RAX, RCX);
        } else {
          uint32_t ty = in->type;
          int is64 = ty == LIR_T_I64 || ty == LIR_T_U64;
          int is_signed = lang_ir_type_is_signed(mod, ty);
          if (cg->shared_runtime && is_signed) {
            x_mov_rr(cg, RDI, RAX);
            x_call_name(cg, is64 ? "lang_rt_neg_i64" : "lang_rt_neg_i32");
          } else {
            x_unary(cg, 3, is64, RAX, "neg");
            if (is_signed) {
              if (x64_proof_has(g.proof, pos,
                                LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
                cg->proof_checks_elided++;
              } else {
                x_jcc_label(cg, CC_O, cg->lbl_trap_r0002);
              }
            }
            if (!is64 && is_signed) {
              x_movsxd(cg, RAX, RAX);
            }
          }
        }
        emit_store_slot(&g, d - 1u, RAX);
        break;
      case LIR_NOT:
        emit_load_slot(&g, d - 1u, RAX);
        x_alu_imm(cg, ALU_XOR, 0, RAX, 1);
        emit_store_slot(&g, d - 1u, RAX);
        break;
      case LIR_BITNOT: {
        uint32_t ty = in->type;
        int is64 = ty == LIR_T_I64 || ty == LIR_T_U64;
        int is_signed = lang_ir_type_is_signed(mod, ty);
        emit_load_slot(&g, d - 1u, RAX);
        x_unary(cg, 2, is64, RAX, "not");
        if (!is64 && is_signed) {
          x_movsxd(cg, RAX, RAX);
        }
        emit_store_slot(&g, d - 1u, RAX);
        break;
      }
      case LIR_ADD:
        if (in->type == LIR_T_STR) {
          emit_load_slot(&g, d - 2u, RDI);
          emit_load_slot(&g, d - 1u, RSI);
          x_call_name(cg, "__lang_rt_str_concat");
          emit_store_slot(&g, d - 2u, RAX);
        } else if (in->type == LIR_T_F64) {
          emit_f64_binop(&g, LIR_ADD, d - 2u, d - 1u, d - 2u);
        } else {
          emit_int_binop(&g, in, pos, d - 2u, d - 1u, d - 2u);
        }
        break;
      case LIR_SUB:
      case LIR_MUL:
      case LIR_DIV:
        if (in->type == LIR_T_F64) {
          emit_f64_binop(&g, in->op, d - 2u, d - 1u, d - 2u);
        } else {
          emit_int_binop(&g, in, pos, d - 2u, d - 1u, d - 2u);
        }
        break;
      case LIR_MOD:
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR:
        emit_int_binop(&g, in, pos, d - 2u, d - 1u, d - 2u);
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
        emit_load_slot(&g, d - 1u, RAX);
        emit_store_slot(&g, d, RAX);
        break;
      case LIR_POP:
        break;
      case LIR_JMP:
        if (in->a >= fn->n_labels) {
          cg_fail(cg, "jump label out of range");
          break;
        }
        x_jmp_label(cg, g.ulabels[in->a]);
        break;
      case LIR_JZ:
      case LIR_JNZ:
        if (in->a >= fn->n_labels) {
          cg_fail(cg, "branch label out of range");
          break;
        }
        emit_load_slot(&g, d - 1u, RAX);
        x_test_rr(cg, 1, RAX, RAX);
        x_jcc_label(cg, in->op == LIR_JZ ? CC_E : CC_NE, g.ulabels[in->a]);
        break;
      case LIR_CALL:
        if (lang_ir_tail_call_eligible(g.mod, g.fn, pos,
                                       LANG_IR_TAIL_X64) &&
            !x64_ext_call_needs_marshal(g.mod, &g.mod->funcs[in->a])) {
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
        emit_builtin_call(&g, in, pos, d);
        break;
      case LIR_RET:
        emit_frame_pop(cg);
        if (in->type != LIR_T_VOID) {
          emit_load_slot(&g, d - 1u, RAX);
          if (in->type == LIR_T_F64) {
            x_movq_gpr_xmm(cg, RAX, 0);
          }
        }
        x_jmp_label(cg, g.epi_label);
        break;
      default:
        cg_fail(cg, "unsupported instruction in direct x64 backend");
        break;
    }
    if (!cg->failed && cg->code.len > line_off) {
      cg_record_line(cg, line_off, in->line, in->col);
    }
    if (!cg->failed && local_low != NULL &&
        (in->op == LIR_LOAD_LOCAL || in->op == LIR_STORE_LOCAL) &&
        in->a < fn->n_locals) {
      if (line_off < local_low[in->a]) {
        local_low[in->a] = line_off;
      }
      if (cg->code.len > local_high[in->a]) {
        local_high[in->a] = cg->code.len;
      }
    }
    if (cg->failed) {
      break;
    }
  }
  if (!cg->failed) {
    /* Default fallthrough return value (0 / 0.0). */
    emit_frame_pop(cg);
    if (fn->ret_type == LIR_T_F64) {
      x_alu_rr(cg, ALU_XOR, 0, RAX, RAX);
      x_movq_gpr_xmm(cg, RAX, 0);
    } else if (fn->ret_type != LIR_T_VOID) {
      x_alu_rr(cg, ALU_XOR, 0, RAX, RAX);
    }
    cg_label_def(cg, g.epi_label);
    x_mov_rr(cg, RSP, RBP);
    x_pop(cg, RBP);
    x_ret(cg);
  }
cleanup:
  free(g.ulabels);
  free(g.ulabel_def);
  analysis_free(&g.an);
  if (g.proof != NULL) {
    lang_ir_range_proof_free(&proof);
  }
}

/* ---------------------------------------------------------------------- */
/* SSA / linear-scan register-allocated lowering                          */
/* ---------------------------------------------------------------------- */

/* The shared linear-scan allocator has no "reserved registers" option, so
 * this pass reserves the caller-saved GPRs and all XMM registers with
 * synthetic full-function live intervals before running it.  Real values
 * then land in the SysV callee-saved GPRs (rbx, r12-r15), which survive
 * calls to user functions and runtime helpers, or in allocator spill slots. */
#define SSA_RESERVED_GPR 9u
#define SSA_RESERVED_XMM 16u
#define SSA_RESERVED_TOTAL (SSA_RESERVED_GPR + SSA_RESERVED_XMM)

typedef struct SsaFnPlan {
  LangSsaFunction sf;
  int has_sf;
  LangIrRangeProof proof;
  uint32_t n_vregs;
  int32_t *vreg_reg; /* physical Reg or -1 when spilled */
  size_t *vreg_off;  /* spill slot byte offset from spill area base */
  Reg saved[8];
  size_t n_saved;
  size_t save_bytes;
  size_t spill_bytes;
  size_t max_out_stack;
  size_t edge_bytes;
  size_t out_bytes;
  size_t debug_base;
  size_t debug_bytes;
  size_t frame_bytes;
  size_t max_phis;
  uint32_t *cfg_to_ssa;
  size_t n_cfg_blocks;
  uint32_t *label_to_ssa;
  size_t n_labels;
  size_t *block_labels;
  size_t body_off;
  size_t *local_low;
  size_t *local_high;
} SsaFnPlan;

static void ssa_plan_free(SsaFnPlan *p) {
  if (p == NULL) {
    return;
  }
  if (p->has_sf) {
    lang_ssa_function_free(&p->sf);
  }
  lang_ir_range_proof_free(&p->proof);
  free(p->vreg_reg);
  free(p->vreg_off);
  free(p->cfg_to_ssa);
  free(p->label_to_ssa);
  free(p->block_labels);
  free(p->local_low);
  free(p->local_high);
  memset(p, 0, sizeof(*p));
}

static int ssa_reg_is_safe(uint32_t reg) {
  return reg == (uint32_t)LANG_SSA_X64_RBX ||
         reg == (uint32_t)LANG_SSA_X64_R12 ||
         reg == (uint32_t)LANG_SSA_X64_R13 ||
         reg == (uint32_t)LANG_SSA_X64_R14 ||
         reg == (uint32_t)LANG_SSA_X64_R15;
}

/* Run lang_ssa_allocate_registers() on a shadow copy of the SSA function
 * whose virtual registers are shifted by SSA_RESERVED_TOTAL and prefixed by
 * synthetic long-lived dummy values that occupy the caller-saved registers. */
static int ssa_alloc_with_reserved(const LangSsaFunction *sf,
                                   const LangSsaLiveness *lv,
                                   LangSsaRegAlloc *ra) {
  uint32_t n_real = (uint32_t)sf->n_vregs;
  uint32_t n_total = n_real + SSA_RESERVED_TOTAL;
  uint32_t n_blocks = (uint32_t)sf->n_blocks;
  uint32_t n_instrs = (uint32_t)sf->n_instrs;
  LangSsaVReg *vregs =
      (LangSsaVReg *)calloc((size_t)n_total, sizeof(LangSsaVReg));
  LangSsaInstr *instrs = NULL;
  LangSsaPhi *phis = NULL;
  LangSsaRegSet *live_in =
      (LangSsaRegSet *)calloc((size_t)n_blocks, sizeof(LangSsaRegSet));
  LangSsaRegSet *live_out =
      (LangSsaRegSet *)calloc((size_t)n_blocks, sizeof(LangSsaRegSet));
  int failed = 0;
  if (vregs == NULL || live_in == NULL || live_out == NULL) {
    failed = 1;
  }
  if (!failed && n_instrs > 0u) {
    instrs = (LangSsaInstr *)calloc((size_t)n_instrs, sizeof(LangSsaInstr));
    if (instrs == NULL) {
      failed = 1;
    }
  }
  if (!failed && sf->n_phis > 0u) {
    phis = (LangSsaPhi *)calloc(sf->n_phis, sizeof(LangSsaPhi));
    if (phis == NULL) {
      failed = 1;
    }
  }
  if (!failed) {
    for (uint32_t d = 0u; d < SSA_RESERVED_GPR; d++) {
      LangSsaVReg *vr = &vregs[d];
      vr->id = d;
      vr->type = LIR_T_I64;
      vr->kind = LANG_SSA_VALUE_PHI;
      vr->local = LANG_SSA_NONE;
      vr->def_block = 0u;
      vr->def_instr = LANG_SSA_NONE;
      vr->def_phi = LANG_SSA_NONE;
      vr->size_bytes = 8u;
    }
    for (uint32_t d = SSA_RESERVED_GPR; d < SSA_RESERVED_TOTAL; d++) {
      LangSsaVReg *vr = &vregs[d];
      vr->id = d;
      vr->type = LIR_T_F64;
      vr->kind = LANG_SSA_VALUE_PHI;
      vr->local = LANG_SSA_NONE;
      vr->def_block = 0u;
      vr->def_instr = LANG_SSA_NONE;
      vr->def_phi = LANG_SSA_NONE;
      vr->size_bytes = 8u;
    }
    for (uint32_t v = 0u; v < n_real; v++) {
      vregs[SSA_RESERVED_TOTAL + v] = sf->vregs[v];
      vregs[SSA_RESERVED_TOTAL + v].id = SSA_RESERVED_TOTAL + v;
    }
  }
  if (!failed) {
    for (uint32_t i = 0u; i < n_instrs; i++) {
      instrs[i] = sf->instrs[i];
      if (instrs[i].dest != LANG_SSA_NONE) {
        instrs[i].dest += SSA_RESERVED_TOTAL;
      }
      if (instrs[i].n_uses > 0u) {
        uint32_t *uses =
            (uint32_t *)malloc(instrs[i].n_uses * sizeof(uint32_t));
        if (uses == NULL) {
          instrs[i].uses = NULL;
          instrs[i].n_uses = 0u;
          failed = 1;
          break;
        }
        for (size_t u = 0u; u < sf->instrs[i].n_uses; u++) {
          uint32_t ov = sf->instrs[i].uses[u];
          uses[u] = ov == LANG_SSA_NONE ? LANG_SSA_NONE
                                        : ov + SSA_RESERVED_TOTAL;
        }
        instrs[i].uses = uses;
      } else {
        instrs[i].uses = NULL;
      }
    }
  }
  if (!failed) {
    for (size_t p = 0u; p < sf->n_phis; p++) {
      phis[p] = sf->phis[p];
      if (phis[p].dest != LANG_SSA_NONE) {
        phis[p].dest += SSA_RESERVED_TOTAL;
      }
      phis[p].preds = NULL;
      phis[p].operands = NULL;
      if (sf->phis[p].n_args > 0u) {
        phis[p].preds =
            (uint32_t *)malloc(sf->phis[p].n_args * sizeof(uint32_t));
        phis[p].operands =
            (uint32_t *)malloc(sf->phis[p].n_args * sizeof(uint32_t));
        if (phis[p].preds == NULL || phis[p].operands == NULL) {
          failed = 1;
          break;
        }
        for (size_t a = 0u; a < sf->phis[p].n_args; a++) {
          phis[p].preds[a] = sf->phis[p].preds[a];
          uint32_t ov = sf->phis[p].operands[a];
          phis[p].operands[a] =
              ov == LANG_SSA_NONE ? LANG_SSA_NONE
                                  : ov + SSA_RESERVED_TOTAL;
        }
      }
    }
  }
  if (!failed) {
    for (uint32_t b = 0u; b < n_blocks; b++) {
      size_t in_count = lv->live_in[b].count;
      size_t out_count = lv->live_out[b].count;
      live_in[b].count = in_count + SSA_RESERVED_TOTAL;
      live_out[b].count = out_count + SSA_RESERVED_TOTAL;
      live_in[b].items =
          (uint32_t *)malloc(live_in[b].count * sizeof(uint32_t));
      live_out[b].items =
          (uint32_t *)malloc(live_out[b].count * sizeof(uint32_t));
      if (live_in[b].items == NULL || live_out[b].items == NULL) {
        failed = 1;
        break;
      }
      for (uint32_t d = 0u; d < SSA_RESERVED_TOTAL; d++) {
        live_in[b].items[d] = d;
        live_out[b].items[d] = d;
      }
      for (size_t k = 0u; k < in_count; k++) {
        live_in[b].items[SSA_RESERVED_TOTAL + k] =
            lv->live_in[b].items[k] + SSA_RESERVED_TOTAL;
      }
      for (size_t k = 0u; k < out_count; k++) {
        live_out[b].items[SSA_RESERVED_TOTAL + k] =
            lv->live_out[b].items[k] + SSA_RESERVED_TOTAL;
      }
    }
  }
  if (!failed) {
    LangSsaFunction shadow;
    memset(&shadow, 0, sizeof(shadow));
    shadow.func_index = sf->func_index;
    shadow.return_type = sf->return_type;
    shadow.blocks = sf->blocks;
    shadow.n_blocks = sf->n_blocks;
    shadow.instrs = instrs;
    shadow.n_instrs = sf->n_instrs;
    shadow.phis = phis;
    shadow.n_phis = sf->n_phis;
    shadow.vregs = vregs;
    shadow.n_vregs = (size_t)n_total;
    shadow.entry_block = sf->entry_block;
    LangSsaLiveness tmp_lv;
    memset(&tmp_lv, 0, sizeof(tmp_lv));
    tmp_lv.n_blocks = n_blocks;
    tmp_lv.n_instrs = n_instrs;
    tmp_lv.n_vregs = n_total;
    tmp_lv.live_in = live_in;
    tmp_lv.live_out = live_out;
    LangIrIssueList tmp_issues;
    lang_ir_issues_init(&tmp_issues);
    int arc = lang_ssa_allocate_registers(&shadow, &tmp_lv, NULL, ra,
                                          &tmp_issues);
    lang_ir_issues_free(&tmp_issues);
    if (arc != 0) {
      failed = 1;
    }
  }
  /* Free the shadow graph; ownership of the original SSA stays with sf. */
  if (instrs != NULL) {
    for (uint32_t i = 0u; i < n_instrs; i++) {
      free(instrs[i].uses);
    }
    free(instrs);
  }
  if (phis != NULL) {
    for (size_t p = 0u; p < sf->n_phis; p++) {
      free(phis[p].preds);
      free(phis[p].operands);
    }
    free(phis);
  }
  if (live_in != NULL) {
    for (uint32_t b = 0u; b < n_blocks; b++) {
      free(live_in[b].items);
    }
    free(live_in);
  }
  if (live_out != NULL) {
    for (uint32_t b = 0u; b < n_blocks; b++) {
      free(live_out[b].items);
    }
    free(live_out);
  }
  free(vregs);
  return failed;
}

static int ssa_opcode_supported(LangIrOp op) {
  switch (op) {
    case LIR_PUSH_I32:
    case LIR_PUSH_I64:
    case LIR_PUSH_U32:
    case LIR_PUSH_U64:
    case LIR_PUSH_BOOL:
    case LIR_PUSH_F64:
    case LIR_PUSH_STR:
    case LIR_FN_ADDR:
    case LIR_LOAD_GLOBAL:
    case LIR_STORE_GLOBAL:
    case LIR_ARRAY_NEW:
    case LIR_ARRAY_GET:
    case LIR_ARRAY_SET:
    case LIR_STRUCT_NEW:
    case LIR_STRUCT_GET:
    case LIR_STRUCT_SET:
    case LIR_ENUM_NEW:
    case LIR_ENUM_TAG:
    case LIR_ENUM_PAYLOAD:
    case LIR_STR_LEN:
    case LIR_STR_GET:
    case LIR_CAST:
    case LIR_NEG:
    case LIR_NOT:
    case LIR_BITNOT:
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
    case LIR_JMP:
    case LIR_JZ:
    case LIR_JNZ:
    case LIR_CALL:
    case LIR_CALL_BUILTIN:
    case LIR_CALL_INDIRECT:
    case LIR_RET:
      return 1;
    default:
      return 0;
  }
}

static int ssa_instr_shape_ok(const LangIrModule *mod,
                              const LangSsaFunction *sf,
                              const LangSsaInstr *in) {
  if (!ssa_opcode_supported(in->op)) {
    return 0;
  }
  if (in->dest != LANG_SSA_NONE && (size_t)in->dest >= sf->n_vregs) {
    return 0;
  }
  if (in->n_uses > 0u && in->uses == NULL) {
    return 0;
  }
  for (size_t u = 0u; u < in->n_uses; u++) {
    if (in->uses[u] >= sf->n_vregs) {
      return 0;
    }
  }
  switch (in->op) {
    case LIR_PUSH_I32:
    case LIR_PUSH_I64:
    case LIR_PUSH_U32:
    case LIR_PUSH_U64:
    case LIR_PUSH_BOOL:
    case LIR_PUSH_F64:
    case LIR_PUSH_STR:
    case LIR_FN_ADDR:
    case LIR_LOAD_GLOBAL:
      return in->n_uses == 0u && in->dest != LANG_SSA_NONE;
    case LIR_STORE_GLOBAL:
      return in->n_uses == 1u && in->dest == LANG_SSA_NONE;
    case LIR_ARRAY_NEW:
    case LIR_STRUCT_NEW:
      return in->n_uses == (size_t)in->a && in->dest != LANG_SSA_NONE;
    case LIR_ENUM_NEW:
      return in->n_uses == (size_t)in->b && in->dest != LANG_SSA_NONE;
    case LIR_ARRAY_GET:
    case LIR_STR_GET:
      return in->n_uses == 2u && in->dest != LANG_SSA_NONE;
    case LIR_ARRAY_SET:
      return in->n_uses == 3u && in->dest != LANG_SSA_NONE;
    case LIR_STRUCT_SET:
      return in->n_uses == 2u && in->dest != LANG_SSA_NONE;
    case LIR_STRUCT_GET:
    case LIR_ENUM_TAG:
    case LIR_ENUM_PAYLOAD:
    case LIR_STR_LEN:
    case LIR_CAST:
    case LIR_NEG:
    case LIR_NOT:
    case LIR_BITNOT:
      return in->n_uses == 1u && in->dest != LANG_SSA_NONE;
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
      return in->n_uses == 2u && in->dest != LANG_SSA_NONE;
    case LIR_JMP:
      return in->n_uses == 0u && in->dest == LANG_SSA_NONE;
    case LIR_JZ:
    case LIR_JNZ:
      return in->n_uses == 1u && in->dest == LANG_SSA_NONE;
    case LIR_RET:
      if (in->type == LIR_T_VOID) {
        return in->n_uses == 0u && in->dest == LANG_SSA_NONE;
      }
      return in->n_uses == 1u && in->dest == LANG_SSA_NONE;
    case LIR_CALL: {
      if (in->a >= mod->n_funcs) {
        return 0;
      }
      const LangIrFunction *callee = &mod->funcs[in->a];
      int has_res = callee->ret_type != LIR_T_VOID;
      if (in->n_uses != callee->n_params) {
        return 0;
      }
      if (has_res != (in->dest != LANG_SSA_NONE)) {
        return 0;
      }
      return 1;
    }
    case LIR_CALL_BUILTIN: {
      if (in->a >= (uint32_t)LIR_B_COUNT) {
        return 0;
      }
      int has_res = lang_ir_builtin_ret_type(in->a) != LIR_T_VOID;
      if (in->n_uses != (size_t)in->b) {
        return 0;
      }
      if (has_res != (in->dest != LANG_SSA_NONE)) {
        return 0;
      }
      return 1;
    }
    case LIR_CALL_INDIRECT: {
      if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
        return 0;
      }
      const LangIrType *ft = &mod->types[in->a];
      int has_res = ft->fn_ret != LIR_T_VOID;
      if (in->n_uses != (size_t)in->b + 1u) {
        return 0;
      }
      if (has_res != (in->dest != LANG_SSA_NONE)) {
        return 0;
      }
      return 1;
    }
    default:
      return 0;
  }
}

typedef enum {
  SSA_PLAN_OK = 0,
  SSA_PLAN_UNSUPPORTED = 1,
  SSA_PLAN_ERROR = -1
} SsaPlanResult;

static void ssa_issue_copy(LangIrIssueList *dst, const LangIrIssueList *src) {
  if (dst == NULL || src == NULL) {
    return;
  }
  for (size_t i = 0; i < src->count; i++) {
    const LangIrIssue *it = &src->items[i];
    (void)lang_ir_issue_add(dst, it->code,
                            it->function[0] != '\0' ? it->function : NULL,
                            it->instr, "%s", it->message);
  }
}

static SsaPlanResult ssa_plan_malformed(LangIrIssueList *issues,
                                        const LangIrFunction *fn,
                                        const char *msg) {
  if (issues != NULL) {
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "malformed IR in SSA direct x64 lowering: %s",
                            msg);
  }
  return SSA_PLAN_ERROR;
}

static SsaPlanResult ssa_plan_prepare(const LangIrModule *mod, size_t fi,
                                      SsaFnPlan *plan,
                                      LangIrIssueList *issues) {
  memset(plan, 0, sizeof(*plan));
  const LangIrFunction *fn = &mod->funcs[fi];
  for (size_t i = 0; i < fn->n_instrs; i++) {
    LangIrOp op = fn->instrs[i].op;
    if (op == LIR_BOX_NEW || op == LIR_BOX_GET || op == LIR_BOX_SET ||
        op == LIR_BOX_FREE || op >= LIR_LADDR_LOCAL ||
        op == LIR_VIEW_INDEX_SET) {
      return SSA_PLAN_UNSUPPORTED;
    }
  }
  LangIrIssueList tmp_issues;
  lang_ir_issues_init(&tmp_issues);
  if (lang_ssa_convert_function(mod, fi, &plan->sf, &tmp_issues) != 0) {
    int had_issue = tmp_issues.count > 0u;
    ssa_issue_copy(issues, &tmp_issues);
    lang_ir_issues_free(&tmp_issues);
    ssa_plan_free(plan);
    if (!had_issue) {
      return ssa_plan_malformed(issues, fn, "SSA conversion rejected IR");
    }
    return SSA_PLAN_ERROR;
  }
  plan->has_sf = 1;
  if (plan->sf.n_blocks == 0u || plan->sf.n_instrs == 0u) {
    /* Empty bodies are legal IR but have no SSA blocks to lower. */
    lang_ir_issues_free(&tmp_issues);
    ssa_plan_free(plan);
    return SSA_PLAN_UNSUPPORTED;
  }
  if (lang_ir_range_proof_compute(mod, fn, &plan->proof) != 0) {
    lang_ir_issues_free(&tmp_issues);
    ssa_plan_free(plan);
    return ssa_plan_malformed(issues, fn, "out of memory computing range proofs");
  }
  if (plan->sf.entry_block >= plan->sf.n_blocks) {
    lang_ir_issues_free(&tmp_issues);
    ssa_plan_free(plan);
    return ssa_plan_malformed(issues, fn, "SSA entry block out of range");
  }
  if (plan->sf.blocks[plan->sf.entry_block].n_preds > 0u) {
    /* Entry-block loop headers (e.g. a function whose first statement is a
     * while loop) need a synthetic preheader; use the stack lowering path
     * until SSA construction splits the entry block. */
    lang_ir_issues_free(&tmp_issues);
    ssa_plan_free(plan);
    return SSA_PLAN_UNSUPPORTED;
  }
  LangSsaLiveness lv;
  memset(&lv, 0, sizeof(lv));
  if (lang_ssa_liveness_compute(&plan->sf, &lv, &tmp_issues) != 0) {
    int had_issue = tmp_issues.count > 0u;
    ssa_issue_copy(issues, &tmp_issues);
    lang_ir_issues_free(&tmp_issues);
    lang_ssa_liveness_free(&lv);
    ssa_plan_free(plan);
    if (!had_issue) {
      return ssa_plan_malformed(issues, fn, "SSA liveness computation failed");
    }
    return SSA_PLAN_ERROR;
  }
  LangSsaRegAlloc ra;
  memset(&ra, 0, sizeof(ra));
  if (ssa_alloc_with_reserved(&plan->sf, &lv, &ra) != 0) {
    lang_ir_issues_free(&tmp_issues);
    lang_ssa_liveness_free(&lv);
    lang_ssa_regalloc_free(&ra);
    ssa_plan_free(plan);
    return ssa_plan_malformed(issues, fn,
                              "SSA register allocation failed");
  }
  lang_ir_issues_free(&tmp_issues);
  const LangSsaFunction *sf = &plan->sf;
  plan->n_vregs = (uint32_t)sf->n_vregs;
  plan->vreg_reg =
      (int32_t *)malloc((size_t)plan->n_vregs * sizeof(int32_t));
  plan->vreg_off =
      (size_t *)calloc((size_t)plan->n_vregs, sizeof(size_t));
  if (plan->vreg_reg == NULL || plan->vreg_off == NULL) {
    lang_ssa_liveness_free(&lv);
    lang_ssa_regalloc_free(&ra);
    ssa_plan_free(plan);
    return ssa_plan_malformed(issues, fn, "out of memory lowering SSA");
  }
  size_t next_spill = ra.spill_frame_bytes;
  for (uint32_t v = 0u; v < plan->n_vregs; v++) {
    uint32_t shifted = v + SSA_RESERVED_TOTAL;
    uint32_t reg = shifted < ra.n_vregs ? ra.vreg_reg[shifted]
                                        : LANG_SSA_NONE;
    if (ssa_reg_is_safe(reg)) {
      plan->vreg_reg[v] = (int32_t)reg;
      plan->vreg_off[v] = 0u;
    } else {
      uint32_t sp = shifted < ra.n_vregs ? ra.vreg_spill[shifted]
                                         : LANG_SSA_NONE;
      size_t off = 0u;
      if (sp != LANG_SSA_NONE && (size_t)sp < ra.n_spills) {
        off = ra.spills[(size_t)sp].offset;
      } else {
        off = next_spill;
        next_spill += 8u;
      }
      plan->vreg_reg[v] = -1;
      plan->vreg_off[v] = off;
    }
  }
  plan->spill_bytes = next_spill;
  lang_ssa_liveness_free(&lv);
  lang_ssa_regalloc_free(&ra);

  static const uint32_t k_save_order[5] = {
      LANG_SSA_X64_RBX, LANG_SSA_X64_R12, LANG_SSA_X64_R13,
      LANG_SSA_X64_R14, LANG_SSA_X64_R15};
  for (size_t s = 0u; s < 5u; s++) {
    int used = 0;
    for (uint32_t v = 0u; v < plan->n_vregs; v++) {
      if (plan->vreg_reg[v] == (int32_t)k_save_order[s]) {
        used = 1;
        break;
      }
    }
    if (used) {
      plan->saved[plan->n_saved++] = (Reg)k_save_order[s];
    }
  }
  plan->save_bytes = 8u * plan->n_saved;

  plan->max_phis = 0u;
  for (size_t b = 0u; b < sf->n_blocks; b++) {
    if (sf->blocks[b].n_phis > plan->max_phis) {
      plan->max_phis = sf->blocks[b].n_phis;
    }
  }
  plan->max_out_stack = 0u;
  for (size_t i = 0u; i < sf->n_instrs; i++) {
    const LangSsaInstr *in = &sf->instrs[i];
    if (!ssa_instr_shape_ok(mod, sf, in)) {
      ssa_plan_free(plan);
      return ssa_plan_malformed(issues, fn,
                                "SSA instruction operands/types are invalid");
    }
    if (in->op == LIR_CALL) {
      if (in->a >= mod->n_funcs) {
        ssa_plan_free(plan);
        return ssa_plan_malformed(issues, fn,
                                  "SSA call target index out of range");
      }
      const LangIrFunction *callee = &mod->funcs[in->a];
      size_t gi = 0u;
      size_t xi = 0u;
      size_t spill = 0u;
      for (size_t k = 0u; k < callee->n_params; k++) {
        if (callee->param_types[k] == LIR_T_F64) {
          if (xi < 8u) {
            xi++;
          } else {
            spill++;
          }
        } else if (gi < 6u) {
          gi++;
        } else {
          spill++;
        }
      }
      if (spill > plan->max_out_stack) {
        plan->max_out_stack = spill;
      }
    }
  }
  plan->edge_bytes = 8u * plan->max_phis;
  plan->out_bytes = 8u * plan->max_out_stack;
  plan->debug_base = plan->save_bytes + plan->spill_bytes + plan->edge_bytes;
  if (fn->n_locals > (SIZE_MAX - plan->debug_base) / 8u) {
    ssa_plan_free(plan);
    return ssa_plan_malformed(issues, fn, "SSA frame size overflow");
  }
  plan->debug_bytes = 8u * fn->n_locals;
  if (plan->debug_base > SIZE_MAX - plan->debug_bytes ||
      plan->debug_base + plan->debug_bytes > SIZE_MAX - plan->out_bytes) {
    ssa_plan_free(plan);
    return ssa_plan_malformed(issues, fn, "SSA frame size overflow");
  }
  size_t total = plan->debug_base + plan->debug_bytes + plan->out_bytes;
  if (total > (size_t)INT32_MAX - 15u) {
    ssa_plan_free(plan);
    return ssa_plan_malformed(issues, fn, "SSA frame size overflow");
  }
  plan->frame_bytes = (total + 15u) & ~(size_t)15u;

  size_t n_cfg = sf->cfg.n_blocks;
  plan->n_cfg_blocks = n_cfg;
  plan->cfg_to_ssa = (uint32_t *)malloc(
      (n_cfg == 0u ? 1u : n_cfg) * sizeof(uint32_t));
  if (plan->cfg_to_ssa == NULL) {
    ssa_plan_free(plan);
    return ssa_plan_malformed(issues, fn, "out of memory lowering SSA");
  }
  for (size_t c = 0u; c < n_cfg; c++) {
    plan->cfg_to_ssa[c] = LANG_SSA_NONE;
  }
  for (size_t b = 0u; b < sf->n_blocks; b++) {
    uint32_t cfg_id = sf->blocks[b].cfg_block;
    if ((size_t)cfg_id >= n_cfg) {
      ssa_plan_free(plan);
      return ssa_plan_malformed(issues, fn,
                                "SSA block references invalid CFG block");
    }
    plan->cfg_to_ssa[cfg_id] = (uint32_t)b;
  }
  size_t nl = fn->n_labels;
  plan->n_labels = nl;
  plan->label_to_ssa = (uint32_t *)malloc(
      (nl == 0u ? 1u : nl) * sizeof(uint32_t));
  if (plan->label_to_ssa == NULL) {
    ssa_plan_free(plan);
    return ssa_plan_malformed(issues, fn, "out of memory lowering SSA");
  }
  for (size_t l = 0u; l < nl; l++) {
    plan->label_to_ssa[l] = LANG_SSA_NONE;
  }
  for (size_t c = 0u; c < n_cfg; c++) {
    uint32_t ssa_idx = plan->cfg_to_ssa[c];
    if (ssa_idx == LANG_SSA_NONE) {
      continue;
    }
    const LangSsaCfgBlock *cb = &sf->cfg.blocks[c];
    for (size_t pos = cb->start; pos < cb->end && pos < fn->n_instrs;
         pos++) {
      const LangIrInstr *orig = &fn->instrs[pos];
      if (orig->op == LIR_LABEL && (size_t)orig->a < nl) {
        plan->label_to_ssa[orig->a] = ssa_idx;
      }
    }
  }
  plan->block_labels = (size_t *)calloc(
      sf->n_blocks == 0u ? 1u : sf->n_blocks, sizeof(size_t));
  if (plan->block_labels == NULL) {
    ssa_plan_free(plan);
    return ssa_plan_malformed(issues, fn, "out of memory lowering SSA");
  }
  /* Validate block layouts and branch targets before emitting any code. */
  for (size_t b = 0u; b < sf->n_blocks; b++) {
    const LangSsaBlock *blk = &sf->blocks[b];
    if ((size_t)blk->first_instr + blk->n_instrs > sf->n_instrs) {
      ssa_plan_free(plan);
      return ssa_plan_malformed(issues, fn,
                                "SSA block instruction range out of bounds");
    }
    for (size_t e = 0u; e < blk->n_succs; e++) {
      if ((size_t)blk->succs[e] >= sf->n_blocks) {
        ssa_plan_free(plan);
        return ssa_plan_malformed(issues, fn,
                                  "SSA block successor out of range");
      }
    }
  }
  for (size_t i = 0u; i < sf->n_instrs; i++) {
    const LangSsaInstr *in = &sf->instrs[i];
    if (in->op == LIR_JMP || in->op == LIR_JZ || in->op == LIR_JNZ) {
      if ((size_t)in->a >= nl ||
          plan->label_to_ssa[in->a] == LANG_SSA_NONE) {
        ssa_plan_free(plan);
        return ssa_plan_malformed(issues, fn,
                                  "SSA branch target label is unresolved");
      }
    }
  }
  return SSA_PLAN_OK;
}

static void ssa_load_vreg(const SsaFnPlan *p, Cg *cg, uint32_t v,
                          Reg dst) {
  if ((size_t)v >= p->n_vregs) {
    cg_fail(cg, "invalid SSA virtual register use");
    return;
  }
  int32_t reg = p->vreg_reg[v];
  if (reg >= 0) {
    if ((Reg)reg != dst) {
      x_mov_rr(cg, dst, (Reg)reg);
    }
    return;
  }
  int32_t disp =
      -(int32_t)(p->save_bytes + p->vreg_off[v] + 8u);
  x_mov_rm(cg, dst, RBP, disp);
}

static void ssa_store_vreg(const SsaFnPlan *p, Cg *cg, uint32_t v,
                           Reg src) {
  if ((size_t)v >= p->n_vregs) {
    cg_fail(cg, "invalid SSA virtual register definition");
    return;
  }
  int32_t reg = p->vreg_reg[v];
  if (reg >= 0) {
    if ((Reg)reg != src) {
      x_mov_rr(cg, (Reg)reg, src);
    }
    return;
  }
  int32_t disp =
      -(int32_t)(p->save_bytes + p->vreg_off[v] + 8u);
  x_mov_mr(cg, RBP, disp, src);
}

static int32_t ssa_edge_temp_disp(const SsaFnPlan *p, size_t idx) {
  return -(int32_t)(p->save_bytes + p->spill_bytes +
                    8u * (idx + 1u));
}

static size_t ssa_phi_pred_index(const LangSsaPhi *phi, uint32_t pred) {
  for (size_t a = 0u; a < phi->n_args; a++) {
    if (phi->preds[a] == pred) {
      return a;
    }
  }
  return SIZE_MAX;
}

static void ssa_emit_edge_copies(Cg *cg, const SsaFnPlan *p,
                                 uint32_t pred, uint32_t succ) {
  const LangSsaBlock *sb = &p->sf.blocks[succ];
  if (sb->n_phis == 0u) {
    return;
  }
  size_t idx = 0u;
  for (size_t k = 0u; k < sb->n_phis; k++) {
    uint32_t pidx = sb->phis[k];
    if ((size_t)pidx >= p->sf.n_phis) {
      cg_fail(cg, "invalid SSA phi index");
      return;
    }
    const LangSsaPhi *phi = &p->sf.phis[pidx];
    size_t a = ssa_phi_pred_index(phi, pred);
    if (a == SIZE_MAX) {
      cg_fail(cg, "SSA phi missing predecessor edge");
      return;
    }
    ssa_load_vreg(p, cg, phi->operands[a], RAX);
    x_mov_mr(cg, RBP, ssa_edge_temp_disp(p, idx), RAX);
    idx++;
  }
  idx = 0u;
  for (size_t k = 0u; k < sb->n_phis; k++) {
    uint32_t pidx = sb->phis[k];
    const LangSsaPhi *phi = &p->sf.phis[pidx];
    if (phi->dest == LANG_SSA_NONE) {
      cg_fail(cg, "SSA phi has no destination register");
      return;
    }
    x_mov_rm(cg, RAX, RBP, ssa_edge_temp_disp(p, idx));
    ssa_store_vreg(p, cg, phi->dest, RAX);
    idx++;
  }
}

static void ssa_emit_write_fd_str(Cg *cg, const SsaFnPlan *p, uint32_t v,
                                  int fd) {
  ssa_load_vreg(p, cg, v, RAX);
  x_mov_rm(cg, RDX, RAX, 8);
  x_mov_rm(cg, RSI, RAX, 0);
  x_mov_imm32(cg, RDI, (uint32_t)fd);
  x_mov_imm32(cg, RAX, 1u);
  x_syscall(cg);
}

static void ssa_emit_write_fd_literal(Cg *cg, int dsym, size_t len, int fd) {
  x_lea_rip(cg, RSI, dsym, 0);
  x_mov_imm32(cg, RDX, (uint32_t)len);
  x_mov_imm32(cg, RDI, (uint32_t)fd);
  x_mov_imm32(cg, RAX, 1u);
  x_syscall(cg);
}

/* Return the single defining SSA instruction for vreg `v`, or NULL when it
 * is a parameter/phi/no definition. */
static const LangSsaInstr *ssa_vreg_def(const LangSsaFunction *sf,
                                        uint32_t v) {
  if (sf == NULL || v >= sf->n_vregs) {
    return NULL;
  }
  uint32_t di = sf->vregs[v].def_instr;
  if (di == LANG_SSA_NONE || (size_t)di >= sf->n_instrs) {
    return NULL;
  }
  return &sf->instrs[di];
}

/* Constant integer/literal facts for an SSA vreg. Returns 1 only for literal
 * push definitions; out_signed selects the signedness of the stored bits. */
static int ssa_vreg_int_const(const LangSsaFunction *sf, uint32_t v,
                              int64_t *out_i, uint64_t *out_u,
                              int *out_signed) {
  const LangSsaInstr *d = ssa_vreg_def(sf, v);
  if (d == NULL) {
    return 0;
  }
  switch (d->op) {
    case LIR_PUSH_I32:
      if (out_i != NULL) *out_i = (int64_t)(int32_t)d->i64;
      if (out_u != NULL) *out_u = (uint64_t)(int64_t)(int32_t)d->i64;
      if (out_signed != NULL) *out_signed = 1;
      return 1;
    case LIR_PUSH_I64:
      if (out_i != NULL) *out_i = d->i64;
      if (out_u != NULL) *out_u = (uint64_t)d->i64;
      if (out_signed != NULL) *out_signed = 1;
      return 1;
    case LIR_PUSH_U32:
      if (out_u != NULL) *out_u = (uint64_t)(uint32_t)d->u64;
      if (out_i != NULL) *out_i = (int64_t)(uint64_t)(uint32_t)d->u64;
      if (out_signed != NULL) *out_signed = 0;
      return 1;
    case LIR_PUSH_U64:
      if (out_u != NULL) *out_u = d->u64;
      if (out_i != NULL) *out_i = (int64_t)d->u64;
      if (out_signed != NULL) *out_signed = 0;
      return 1;
    default:
      return 0;
  }
}

/* Conservative integer range/constant analysis for SSA vregs. Ranges are
 * derived only from literal definitions and safe arithmetic/bitwise facts
 * (masking, shifts, bounded add/sub/mul, acyclic phi joins). Every proof
 * below is fail-closed: an unknown or cyclic value yields valid == 0 and the
 * corresponding runtime check stays emitted. */
typedef struct SsaRange {
  int valid;
  int is_unsigned;
  int64_t slo;
  int64_t shi;
  uint64_t ulo;
  uint64_t uhi;
} SsaRange;

static SsaRange ssa_range_unknown(void) {
  SsaRange r;
  memset(&r, 0, sizeof(r));
  return r;
}

static SsaRange ssa_range_signed(int64_t lo, int64_t hi) {
  SsaRange r;
  memset(&r, 0, sizeof(r));
  r.valid = 1;
  r.is_unsigned = 0;
  r.slo = lo;
  r.shi = hi;
  return r;
}

static SsaRange ssa_range_unsigned(uint64_t lo, uint64_t hi) {
  SsaRange r;
  memset(&r, 0, sizeof(r));
  r.valid = 1;
  r.is_unsigned = 1;
  r.ulo = lo;
  r.uhi = hi;
  return r;
}

static int ssa_int_type_domain(uint32_t t, int *is_unsigned) {
  switch (t) {
    case LIR_T_I32:
    case LIR_T_I64:
      *is_unsigned = 0;
      return 1;
    case LIR_T_U32:
    case LIR_T_U64:
    case LIR_T_BOOL:
      *is_unsigned = 1;
      return 1;
    default:
      return 0;
  }
}

static int ssa_i64_add_ovf(int64_t a, int64_t b, int64_t *r) {
#if defined(__GNUC__)
  return __builtin_add_overflow(a, b, r);
#else
  if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) {
    return 1;
  }
  *r = a + b;
  return 0;
#endif
}

static int ssa_i64_sub_ovf(int64_t a, int64_t b, int64_t *r) {
#if defined(__GNUC__)
  return __builtin_sub_overflow(a, b, r);
#else
  if ((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b)) {
    return 1;
  }
  *r = a - b;
  return 0;
#endif
}

static int ssa_i64_mul_ovf(int64_t a, int64_t b, int64_t *r) {
#if defined(__GNUC__)
  return __builtin_mul_overflow(a, b, r);
#else
  (void)a;
  (void)b;
  (void)r;
  return 1;
#endif
}

static int ssa_u64_add_ovf(uint64_t a, uint64_t b, uint64_t *r) {
#if defined(__GNUC__)
  return __builtin_add_overflow(a, b, r);
#else
  if (a > UINT64_MAX - b) {
    return 1;
  }
  *r = a + b;
  return 0;
#endif
}

static int ssa_u64_mul_ovf(uint64_t a, uint64_t b, uint64_t *r) {
#if defined(__GNUC__)
  return __builtin_mul_overflow(a, b, r);
#else
  (void)a;
  (void)b;
  (void)r;
  return 1;
#endif
}

static int ssa_range_fits_type(uint32_t t, const SsaRange *r) {
  if (!r->valid) {
    return 0;
  }
  if (!r->is_unsigned) {
    if (t == LIR_T_I32) {
      return r->slo >= INT32_MIN && r->shi <= INT32_MAX;
    }
    return t == LIR_T_I64 || t == LIR_T_I32;
  }
  if (t == LIR_T_U32) {
    return r->uhi <= UINT32_MAX;
  }
  if (t == LIR_T_BOOL) {
    return r->uhi <= 1u;
  }
  return t == LIR_T_U64 || t == LIR_T_U32 || t == LIR_T_BOOL;
}

static int ssa_range_binop(LangIrOp op, uint32_t t, const SsaRange *a,
                           const SsaRange *b, SsaRange *out) {
  int is_u = 0;
  if (!ssa_int_type_domain(t, &is_u) || !a->valid || !b->valid ||
      a->is_unsigned != is_u || b->is_unsigned != is_u) {
    return 0;
  }
  SsaRange r;
  memset(&r, 0, sizeof(r));
  if (!is_u) {
    if (op == LIR_ADD) {
      int64_t lo = 0;
      int64_t hi = 0;
      if (ssa_i64_add_ovf(a->slo, b->slo, &lo) ||
          ssa_i64_add_ovf(a->shi, b->shi, &hi)) {
        return 0;
      }
      r = ssa_range_signed(lo, hi);
    } else if (op == LIR_SUB) {
      int64_t lo = 0;
      int64_t hi = 0;
      if (ssa_i64_sub_ovf(a->slo, b->shi, &lo) ||
          ssa_i64_sub_ovf(a->shi, b->slo, &hi)) {
        return 0;
      }
      r = ssa_range_signed(lo, hi);
    } else if (op == LIR_MUL) {
      int64_t c[4];
      int64_t lo = 0;
      int64_t hi = 0;
      if (ssa_i64_mul_ovf(a->slo, b->slo, &c[0]) ||
          ssa_i64_mul_ovf(a->slo, b->shi, &c[1]) ||
          ssa_i64_mul_ovf(a->shi, b->slo, &c[2]) ||
          ssa_i64_mul_ovf(a->shi, b->shi, &c[3])) {
        return 0;
      }
      lo = c[0];
      hi = c[0];
      for (int k = 1; k < 4; k++) {
        if (c[k] < lo) lo = c[k];
        if (c[k] > hi) hi = c[k];
      }
      r = ssa_range_signed(lo, hi);
    } else {
      return 0;
    }
  } else {
    if (op == LIR_ADD) {
      uint64_t lo = 0;
      uint64_t hi = 0;
      if (ssa_u64_add_ovf(a->ulo, b->ulo, &lo) ||
          ssa_u64_add_ovf(a->uhi, b->uhi, &hi)) {
        return 0;
      }
      r = ssa_range_unsigned(lo, hi);
    } else if (op == LIR_SUB) {
      if (a->ulo < b->uhi) {
        return 0;
      }
      r = ssa_range_unsigned(a->ulo - b->uhi, a->uhi - b->ulo);
    } else if (op == LIR_MUL) {
      uint64_t lo = 0;
      uint64_t hi = 0;
      if (ssa_u64_mul_ovf(a->ulo, b->ulo, &lo) ||
          ssa_u64_mul_ovf(a->uhi, b->uhi, &hi)) {
        return 0;
      }
      r = ssa_range_unsigned(lo, hi);
    } else {
      return 0;
    }
  }
  if (!ssa_range_fits_type(t, &r)) {
    return 0;
  }
  *out = r;
  return 1;
}

static SsaRange ssa_vreg_range_rec(const LangSsaFunction *sf, uint32_t v,
                                   int depth);

static int ssa_range_const_operand(const LangSsaFunction *sf, uint32_t v,
                                   uint32_t op_type, int want_unsigned,
                                   uint64_t *out_u, int64_t *out_s) {
  int64_t iv = 0;
  uint64_t uv = 0;
  int is_signed = 0;
  if (!ssa_vreg_int_const(sf, v, &iv, &uv, &is_signed)) {
    return 0;
  }
  if (want_unsigned) {
    if (is_signed) {
      return 0;
    }
    if (op_type == LIR_T_U32) {
      uv = (uint64_t)(uint32_t)uv;
    } else if (op_type == LIR_T_BOOL) {
      uv = uv != 0u ? 1u : 0u;
    }
    if (out_u != NULL) *out_u = uv;
    return 1;
  }
  if (!is_signed) {
    return 0;
  }
  if (op_type == LIR_T_I32) {
    iv = (int64_t)(int32_t)iv;
  }
  if (out_s != NULL) *out_s = iv;
  return 1;
}

static SsaRange ssa_vreg_range_rec(const LangSsaFunction *sf, uint32_t v,
                                   int depth) {
  if (sf == NULL || depth <= 0 || v >= sf->n_vregs) {
    return ssa_range_unknown();
  }
  uint32_t vt = sf->vregs[v].type;
  int domain_u = 0;
  if (!ssa_int_type_domain(vt, &domain_u)) {
    return ssa_range_unknown();
  }
  const LangSsaVReg *vr = &sf->vregs[v];
  if (vr->kind == LANG_SSA_VALUE_PHI) {
    if (vr->def_phi == LANG_SSA_NONE || (size_t)vr->def_phi >= sf->n_phis) {
      return ssa_range_unknown();
    }
    const LangSsaPhi *ph = &sf->phis[vr->def_phi];
    if (ph->n_args == 0u) {
      return ssa_range_unknown();
    }
    SsaRange acc = ssa_range_unknown();
    for (size_t k = 0; k < ph->n_args; k++) {
      SsaRange r = ssa_vreg_range_rec(sf, ph->operands[k], depth - 1);
      if (!r.valid || r.is_unsigned != domain_u) {
        return ssa_range_unknown();
      }
      if (!acc.valid) {
        acc = r;
      } else if (domain_u) {
        if (r.ulo < acc.ulo) acc.ulo = r.ulo;
        if (r.uhi > acc.uhi) acc.uhi = r.uhi;
      } else {
        if (r.slo < acc.slo) acc.slo = r.slo;
        if (r.shi > acc.shi) acc.shi = r.shi;
      }
    }
    return acc;
  }
  const LangSsaInstr *d = ssa_vreg_def(sf, v);
  if (d == NULL) {
    return ssa_range_unknown();
  }
  switch (d->op) {
    case LIR_PUSH_I32:
      if (domain_u) return ssa_range_unknown();
      return ssa_range_signed((int64_t)(int32_t)d->i64,
                              (int64_t)(int32_t)d->i64);
    case LIR_PUSH_I64:
      if (domain_u) return ssa_range_unknown();
      return ssa_range_signed(d->i64, d->i64);
    case LIR_PUSH_U32:
      if (!domain_u) return ssa_range_unknown();
      return ssa_range_unsigned((uint64_t)(uint32_t)d->u64,
                                (uint64_t)(uint32_t)d->u64);
    case LIR_PUSH_U64:
      if (!domain_u) return ssa_range_unknown();
      return ssa_range_unsigned(d->u64, d->u64);
    case LIR_PUSH_BOOL:
      if (vt != LIR_T_BOOL) return ssa_range_unknown();
      return ssa_range_unsigned(d->u64 != 0u ? 1u : 0u,
                                d->u64 != 0u ? 1u : 0u);
    case LIR_ADD:
    case LIR_SUB:
    case LIR_MUL: {
      if (d->n_uses != 2u) {
        return ssa_range_unknown();
      }
      SsaRange a = ssa_vreg_range_rec(sf, d->uses[0], depth - 1);
      SsaRange b = ssa_vreg_range_rec(sf, d->uses[1], depth - 1);
      SsaRange out;
      if (ssa_range_binop(d->op, d->type, &a, &b, &out)) {
        return out;
      }
      return ssa_range_unknown();
    }
    case LIR_BITAND: {
      if (d->n_uses != 2u) {
        return ssa_range_unknown();
      }
      uint32_t t = d->type;
      if (!domain_u) {
        for (int k = 0; k < 2; k++) {
          int64_t mask = 0;
          uint32_t cv = d->uses[k];
          uint32_t ov = d->uses[1 - k];
          if (ssa_range_const_operand(sf, cv, t, 0, NULL, &mask) &&
              mask >= 0) {
            SsaRange other =
                ssa_vreg_range_rec(sf, ov, depth - 1);
            int64_t hi = mask;
            if (other.valid && !other.is_unsigned && other.slo >= 0 &&
                other.shi < hi) {
              hi = other.shi;
            }
            return ssa_range_signed(0, hi);
          }
        }
        return ssa_range_unknown();
      }
      for (int k = 0; k < 2; k++) {
        uint64_t mask = 0;
        uint32_t cv = d->uses[k];
        uint32_t ov = d->uses[1 - k];
        if (ssa_range_const_operand(sf, cv, t, 1, &mask, NULL)) {
          SsaRange other = ssa_vreg_range_rec(sf, ov, depth - 1);
          uint64_t hi = mask;
          if (other.valid && other.is_unsigned && other.uhi < hi) {
            hi = other.uhi;
          }
          return ssa_range_unsigned(0, hi);
        }
      }
      return ssa_range_unknown();
    }
    case LIR_SHR: {
      if (d->n_uses != 2u) {
        return ssa_range_unknown();
      }
      uint64_t sh = 0;
      if (!ssa_range_const_operand(sf, d->uses[1], d->type, 1, &sh, NULL)) {
        return ssa_range_unknown();
      }
      uint64_t width = d->type == LIR_T_U64 ? 64u : 32u;
      if (sh >= width) {
        return ssa_range_unknown();
      }
      if (domain_u) {
        SsaRange a = ssa_vreg_range_rec(sf, d->uses[0], depth - 1);
        if (!a.valid || !a.is_unsigned) return ssa_range_unknown();
        return ssa_range_unsigned(a.ulo >> sh, a.uhi >> sh);
      }
      SsaRange a = ssa_vreg_range_rec(sf, d->uses[0], depth - 1);
      if (!a.valid || a.is_unsigned || a.slo < 0) {
        return ssa_range_unknown();
      }
      return ssa_range_signed(a.slo >> sh, a.shi >> sh);
    }
    case LIR_SHL: {
      if (!domain_u || d->n_uses != 2u) {
        return ssa_range_unknown();
      }
      uint64_t sh = 0;
      uint64_t width = d->type == LIR_T_U64 ? 64u : 32u;
      uint64_t max = d->type == LIR_T_U64 ? UINT64_MAX : (uint64_t)UINT32_MAX;
      if (!ssa_range_const_operand(sf, d->uses[1], d->type, 1, &sh, NULL) ||
          sh >= width || sh >= 64u) {
        return ssa_range_unknown();
      }
      SsaRange a = ssa_vreg_range_rec(sf, d->uses[0], depth - 1);
      if (!a.valid || !a.is_unsigned || a.uhi > (max >> sh)) {
        return ssa_range_unknown();
      }
      return ssa_range_unsigned(a.ulo << sh, a.uhi << sh);
    }
    case LIR_DIV:
    case LIR_MOD: {
      if (d->n_uses != 2u) {
        return ssa_range_unknown();
      }
      if (d->op == LIR_MOD && domain_u) {
        uint64_t dv = 0;
        if (ssa_range_const_operand(sf, d->uses[1], d->type, 1, &dv, NULL) &&
            dv != 0u) {
          return ssa_range_unsigned(0, dv - 1u);
        }
      }
      if (d->op == LIR_DIV && domain_u) {
        uint64_t dv = 0;
        SsaRange a = ssa_vreg_range_rec(sf, d->uses[0], depth - 1);
        if (ssa_range_const_operand(sf, d->uses[1], d->type, 1, &dv, NULL) &&
            dv != 0u && a.valid && a.is_unsigned) {
          return ssa_range_unsigned(a.ulo / dv, a.uhi / dv);
        }
      }
      return ssa_range_unknown();
    }
    case LIR_NEG: {
      if (domain_u || d->n_uses != 1u) {
        return ssa_range_unknown();
      }
      SsaRange a = ssa_vreg_range_rec(sf, d->uses[0], depth - 1);
      if (!a.valid || a.is_unsigned || a.slo == INT64_MIN) {
        return ssa_range_unknown();
      }
      int64_t lo = 0;
      int64_t hi = 0;
      if (ssa_i64_sub_ovf(0, a.shi, &lo) ||
          ssa_i64_sub_ovf(0, a.slo, &hi)) {
        return ssa_range_unknown();
      }
      SsaRange r = ssa_range_signed(lo, hi);
      return ssa_range_fits_type(d->type, &r) ? r : ssa_range_unknown();
    }
    case LIR_NOT:
    case LIR_EQ:
    case LIR_NE:
    case LIR_LT:
    case LIR_LE:
    case LIR_GT:
    case LIR_GE:
      if (vt == LIR_T_BOOL) {
        return ssa_range_unsigned(0, 1);
      }
      return ssa_range_unknown();
    default:
      return ssa_range_unknown();
  }
}

static SsaRange ssa_vreg_range(const LangSsaFunction *sf, uint32_t v) {
  return ssa_vreg_range_rec(sf, v, 8);
}

/* True when SSA vreg `idx` is provably inside [0,len) using constant or range
 * facts. */
static int ssa_index_in_bounds(const LangSsaFunction *sf, uint32_t idx,
                               uint64_t len) {
  SsaRange r = ssa_vreg_range(sf, idx);
  if (!r.valid) {
    return 0;
  }
  if (r.is_unsigned) {
    return r.uhi < len;
  }
  if (r.slo < 0) {
    return 0;
  }
  return (uint64_t)r.shi < len;
}

static int ssa_vreg_nonzero(const LangSsaFunction *sf, uint32_t v) {
  SsaRange r = ssa_vreg_range(sf, v);
  if (!r.valid) {
    return 0;
  }
  if (r.is_unsigned) {
    return r.ulo > 0u;
  }
  return r.slo > 0 || r.shi < 0;
}

static int ssa_vreg_excludes_min_signed(const LangSsaFunction *sf, uint32_t v,
                                        uint32_t t) {
  SsaRange r = ssa_vreg_range(sf, v);
  if (!r.valid || r.is_unsigned) {
    return 0;
  }
  int64_t minv = t == LIR_T_I64 ? INT64_MIN : (int64_t)INT32_MIN;
  return r.slo > minv;
}

static int ssa_vreg_excludes_minus_one(const LangSsaFunction *sf, uint32_t v) {
  SsaRange r = ssa_vreg_range(sf, v);
  if (!r.valid || r.is_unsigned) {
    return 0;
  }
  return r.shi < -1 || r.slo > -1;
}

static int ssa_vreg_no_signed_overflow(const LangSsaFunction *sf,
                                       LangIrOp op, uint32_t t, uint32_t a,
                                       uint32_t b) {
  if (t != LIR_T_I32 && t != LIR_T_I64) {
    return 0;
  }
  SsaRange ra = ssa_vreg_range(sf, a);
  SsaRange rb = ssa_vreg_range(sf, b);
  SsaRange out;
  return ssa_range_binop(op, t, &ra, &rb, &out);
}

static int ssa_vreg_div_no_signed_overflow(const LangSsaFunction *sf,
                                           uint32_t t, uint32_t num,
                                           uint32_t den) {
  if (t != LIR_T_I32 && t != LIR_T_I64) {
    return 0;
  }
  return ssa_vreg_excludes_minus_one(sf, den) ||
         ssa_vreg_excludes_min_signed(sf, num, t);
}

/* True when SSA vreg `v` is PUSH_STR with a valid module string index and
 * `idx` is a literal inside its byte length. */
static int ssa_str_index_in_bounds(const LangIrModule *mod,
                                   const LangSsaFunction *sf, uint32_t strv,
                                   uint32_t idxv, uint64_t *out_len) {
  const LangSsaInstr *d = ssa_vreg_def(sf, strv);
  if (d == NULL || d->op != LIR_PUSH_STR ||
      (size_t)d->a >= mod->n_strings) {
    return 0;
  }
  uint64_t len = (uint64_t)mod->strings[d->a].len;
  if (out_len != NULL) {
    *out_len = len;
  }
  return ssa_index_in_bounds(sf, idxv, len);
}

/* Constant-true bool vreg proof for assert/contract elision. */
static int ssa_bool_const_true(const LangSsaFunction *sf, uint32_t v) {
  const LangSsaInstr *d = ssa_vreg_def(sf, v);
  return d != NULL && d->op == LIR_PUSH_BOOL && d->u64 != 0u;
}


static void x64_ext_zero(Cg *cg, int32_t disp, uint64_t bytes) {
  x_alu_rr(cg, ALU_XOR, 0, RAX, RAX);
  uint64_t nq = (bytes + 7u) / 8u;
  for (uint64_t i = 0u; i < nq; i++) {
    x_mov_mr(cg, RSP, disp + (int32_t)(8u * i), RAX);
  }
}

static void x64_ext_emit_guards(Cg *cg, const ExtAbiInfo *info,
                                const ExtAbiLeaf *lf, int32_t rtemp,
                                int from_c, size_t skip) {
  for (uint32_t i = 0u; i < lf->guard_count; i++) {
    const ExtAbiGuard *g = &info->guards[lf->guard_start + i];
    if (from_c) {
      x_mov_rm32(cg, RAX, RSP, rtemp + (int32_t)g->c_tag_off);
    } else {
      uint32_t chain[EXT_ABI_MAX_DEPTH + 1u];
      size_t n = 0u;
      int32_t node = (int32_t)g->enum_node;
      while (node >= 0 && n < EXT_ABI_MAX_DEPTH + 1u) {
        chain[n++] = (uint32_t)node;
        node = info->nodes[(uint32_t)node].parent;
      }
      Reg cur = R10;
      for (size_t j = n; j > 1u; j--) {
        const ExtAbiNode *child = &info->nodes[chain[j - 2u]];
        x_mov_rm(cg, R11, cur, (int32_t)child->parent_slot_off);
        cur = R11;
      }
      x_mov_rm32(cg, RAX, cur, 0);
    }
    x_mov_imm64(cg, RCX, (uint64_t)g->variant);
    x_alu_rr(cg, ALU_CMP, 1, RAX, RCX);
    x_jcc_label(cg, CC_NE, skip);
  }
}

static void x64_ext_copy_out(Cg *cg, const ExtAbiInfo *info, int32_t temp) {
  for (uint32_t i = 0u; i < info->leaf_count; i++) {
    const ExtAbiLeaf *lf = &info->leaves[i];
    size_t skip = lf->depth > 0u || lf->guard_count > 0u
                      ? cg_label_new(cg)
                      : 0u;
    if (lf->guard_count > 0u) {
      x64_ext_emit_guards(cg, info, lf, 0, 0, skip);
    }
    Reg cur = R10;
    for (uint8_t d = 0u; d < lf->depth; d++) {
      x_mov_rm(cg, R11, cur, (int32_t)lf->slot_off[d]);
      x_test_rr(cg, 1, R11, R11);
      x_jcc_label(cg, CC_E, skip);
      cur = R11;
    }
    x_mov_rm(cg, RAX, cur, (int32_t)lf->slot_off[lf->depth]);
    int32_t dst = temp + (int32_t)lf->c_off;
    if (lf->width == 1u) {
      x_mov_mr8(cg, RSP, dst, RAX);
    } else if (lf->width == 4u) {
      x_mov_mr32(cg, RSP, dst, RAX);
    } else {
      x_mov_mr(cg, RSP, dst, RAX);
    }
    if (lf->depth > 0u || lf->guard_count > 0u) {
      cg_label_def(cg, skip);
    }
  }
}

static void x64_ext_copy_in(Cg *cg, const ExtAbiInfo *info, int32_t rtemp,
                            int32_t nbase) {
  for (uint32_t i = 0u; i < info->node_count; i++) {
    const ExtAbiNode *nd = &info->nodes[i];
    x_mov_imm64(cg, RDI, nd->bytes);
    x_emit_alloc_call(cg);
    if (nd->parent >= 0) {
      x_mov_rm(cg, R10, RSP,
               nbase + (int32_t)(8u * (uint32_t)nd->parent));
      x_mov_mr(cg, R10, (int32_t)nd->parent_slot_off, RAX);
    }
    x_mov_mr(cg, RSP, nbase + (int32_t)(8u * i), RAX);
  }
  for (uint32_t i = 0u; i < info->leaf_count; i++) {
    const ExtAbiLeaf *lf = &info->leaves[i];
    size_t skip = lf->guard_count > 0u ? cg_label_new(cg) : 0u;
    if (lf->guard_count > 0u) {
      x64_ext_emit_guards(cg, info, lf, rtemp, 1, skip);
    }
    x_mov_rm(cg, R10, RSP, nbase + (int32_t)(8u * (uint32_t)lf->node));
    int32_t src = rtemp + (int32_t)lf->c_off;
    if (lf->width == 1u) {
      x_movzx_rm8(cg, RAX, RSP, src);
    } else if (lf->width == 4u) {
      x_mov_rm32(cg, RAX, RSP, src);
      if (lf->sign_ext != 0u) {
        x_movsxd(cg, RAX, RAX);
      }
    } else {
      x_mov_rm(cg, RAX, RSP, src);
    }
    x_mov_mr(cg, R10, (int32_t)lf->slot_off[lf->depth], RAX);
    if (lf->guard_count > 0u) {
      cg_label_def(cg, skip);
    }
  }
  x_mov_rm(cg, RAX, RSP, nbase);
}

static void x64_ext_call_core(Cg *cg, const LangIrModule *mod, size_t fi,
                              size_t n, void *ctx, ExtX64LoadArg load) {
  const LangIrFunction *callee = &mod->funcs[fi];
  ExtAbiInfo ret_info;
  int ret_agg = lang_ext_abi_classify(mod, callee->ret_type, &ret_info);
  if (ret_info.is_agg && !ret_info.supported) {
    cg_fail(cg, "extern C aggregate return shape is not supported by the "
                "direct x86-64 ABI marshaller");
    lang_ext_abi_info_free(&ret_info);
    return;
  }
  int ret_sret = ret_agg && ret_info.x64_kind == EXT_X64_MEM;
  size_t gi = ret_sret ? 1u : 0u;
  size_t xi = 0u, stack_bytes = 0u, temp_bytes = 0u;
  for (size_t k = 0u; k < n; k++) {
    uint32_t pt = callee->param_types[k];
    ExtAbiInfo info;
    int agg = lang_ext_abi_classify(mod, pt, &info);
    if (info.is_agg && !info.supported) {
      cg_fail(cg, "extern C aggregate parameter shape is not supported by "
                  "the direct x86-64 ABI marshaller");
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
      if (xi < 8u) {
        xi++;
      } else {
        stack_bytes += 8u;
      }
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
    cg_fail(cg, "extern C scratch frame overflow");
    lang_ext_abi_info_free(&ret_info);
    return;
  }
  x_alu_imm(cg, ALU_SUB, 1, RSP, (int32_t)scratch);

  size_t cur_temp = tbase;
  for (size_t k = 0u; k < n; k++) {
    ExtAbiInfo info;
    if (!lang_ext_abi_classify(mod, callee->param_types[k], &info)) {
      continue;
    }
    int32_t toff = (int32_t)cur_temp;
    cur_temp += (size_t)info.stack_size;
    x64_ext_zero(cg, toff, info.size);
    load(ctx, k, R10);
    x64_ext_copy_out(cg, &info, toff);
    lang_ext_abi_info_free(&info);
  }

  if (ret_sret) {
    x_lea(cg, RDI, RSP, (int32_t)rtemp);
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
          x_mov_rm(cg, RAX, RSP, toff + (int32_t)(8u * q));
          x_mov_mr(cg, RSP, (int32_t)(stack_off + 8u * q), RAX);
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
              x_mov_rm(cg, RAX, RSP, eoff);
              x_movq_gpr_xmm(cg, RAX, (int)xi);
              xi++;
            } else {
              x_mov_rm(cg, k_arg_gpr[gi], RSP, eoff);
              gi++;
            }
          }
        } else {
          size_t nq = (size_t)(info.stack_size / 8u);
          for (size_t q = 0u; q < nq; q++) {
            x_mov_rm(cg, RAX, RSP, toff + (int32_t)(8u * q));
            x_mov_mr(cg, RSP, (int32_t)(stack_off + 8u * q), RAX);
          }
          stack_off += (size_t)info.stack_size;
        }
      }
    } else if (pt == LIR_T_F64) {
      if (xi < 8u) {
        load(ctx, k, RAX);
        x_movq_gpr_xmm(cg, RAX, (int)xi);
        xi++;
      } else {
        load(ctx, k, RAX);
        x_mov_mr(cg, RSP, (int32_t)stack_off, RAX);
        stack_off += 8u;
      }
    } else if (gi < 6u) {
      load(ctx, k, k_arg_gpr[gi]);
      gi++;
    } else {
      load(ctx, k, RAX);
      x_mov_mr(cg, RSP, (int32_t)stack_off, RAX);
      stack_off += 8u;
    }
    lang_ext_abi_info_free(&info);
  }
  char name[160];
  fn_symbol_name(mod, fi, name, sizeof(name));
  x_call_name(cg, name);
  if (ret_agg) {
    if (ret_info.x64_kind == EXT_X64_REG) {
      size_t rg = 0u, rx = 0u;
      for (uint8_t e = 0u; e < ret_info.eb_count; e++) {
        if (ret_info.eb[e] == (uint8_t)EXT_EB_INT) {
          x_mov_mr(cg, RSP, (int32_t)(rtemp + 8u * e), rg == 0u ? RAX : RDX);
          rg++;
        }
      }
      for (uint8_t e = 0u; e < ret_info.eb_count; e++) {
        if (ret_info.eb[e] == (uint8_t)EXT_EB_SSE) {
          x_movq_xmm_gpr(cg, (int)rx, RAX);
          x_mov_mr(cg, RSP, (int32_t)(rtemp + 8u * e), RAX);
          rx++;
        }
      }
    }
    x64_ext_copy_in(cg, &ret_info, (int32_t)rtemp, (int32_t)nbase);
  }
  x_alu_imm(cg, ALU_ADD, 1, RSP, (int32_t)scratch);
  lang_ext_abi_info_free(&ret_info);
}

typedef struct ExtX64SsaCtx {
  Cg *cg;
  const SsaFnPlan *p;
  const LangSsaInstr *in;
} ExtX64SsaCtx;

static void x64_load_ssa_arg(void *ctx, size_t k, Reg r) {
  ExtX64SsaCtx *c = (ExtX64SsaCtx *)ctx;
  ssa_load_vreg(c->p, c->cg, c->in->uses[k], r);
}

static int ssa_tail_call_eligible(const LangIrModule *mod,
                                   const LangIrFunction *fn,
                                   const LangSsaFunction *sf,
                                   const LangSsaBlock *blk, size_t k,
                                   const LangSsaInstr *in) {
  if (in->op != LIR_CALL || in->src_instr >= fn->n_instrs ||
      !lang_ir_tail_call_eligible(mod, fn, in->src_instr,
                                  LANG_IR_TAIL_X64) ||
      in->a >= mod->n_funcs ||
      x64_ext_call_needs_marshal(mod, &mod->funcs[in->a])) {
    return 0;
  }
  if (k + 1u >= blk->n_instrs) {
    return 0;
  }
  const LangSsaInstr *next = &sf->instrs[blk->first_instr + k + 1u];
  if (next->op != LIR_RET) {
    return 0;
  }
  if (in->type == LIR_T_VOID) {
    return next->n_uses == 0u;
  }
  return next->n_uses == 1u && in->dest != LANG_SSA_NONE &&
         next->uses[0] == in->dest;
}

static void ssa_emit_tail_user_call(Cg *cg, const LangIrModule *mod,
                                    const SsaFnPlan *p,
                                    const LangSsaInstr *in) {
  const LangIrFunction *callee = &mod->funcs[in->a];
  size_t n = callee->n_params;
  emit_frame_pop(cg);
  size_t gi = 0u;
  size_t xi = 0u;
  for (size_t k = 0u; k < n; k++) {
    uint32_t v = in->uses[k];
    uint32_t pt = callee->param_types[k];
    if (pt == LIR_T_F64) {
      ssa_load_vreg(p, cg, v, RAX);
      x_movq_gpr_xmm(cg, RAX, (int)xi);
      xi++;
    } else {
      ssa_load_vreg(p, cg, v, k_arg_gpr[gi]);
      gi++;
    }
  }
  for (size_t s = 0u; s < p->n_saved; s++) {
    x_mov_rm(cg, p->saved[s], RBP, -(int32_t)(8u * (s + 1u)));
  }
  char name[160];
  fn_symbol_name(mod, in->a, name, sizeof(name));
  x_mov_rr(cg, RSP, RBP);
  x_pop(cg, RBP);
  x_jmp_name(cg, name);
  cg->tail_calls_native++;
}

static void ssa_emit_user_call(Cg *cg, const LangIrModule *mod,
                               const SsaFnPlan *p,
                               const LangSsaInstr *in) {
  if (in->a >= mod->n_funcs) {
    cg_fail(cg, "call function index out of range");
    return;
  }
  const LangIrFunction *callee = &mod->funcs[in->a];
  size_t n = callee->n_params;
  if (n != in->n_uses) {
    cg_fail(cg, "SSA call argument count mismatch");
    return;
  }
  if (x64_ext_call_needs_marshal(mod, callee)) {
    ExtX64SsaCtx sc;
    sc.cg = cg;
    sc.p = p;
    sc.in = in;
    x64_ext_call_core(cg, mod, in->a, n, &sc, x64_load_ssa_arg);
  } else {
    size_t gi = 0u;
    size_t xi = 0u;
    size_t spill = 0u;
    for (size_t k = 0u; k < n; k++) {
      uint32_t v = in->uses[k];
      uint32_t pt = callee->param_types[k];
      if (pt == LIR_T_F64) {
        if (xi < 8u) {
          ssa_load_vreg(p, cg, v, RAX);
          x_movq_gpr_xmm(cg, RAX, (int)xi);
          xi++;
        } else {
          ssa_load_vreg(p, cg, v, RAX);
          x_mov_mr(cg, RSP, (int32_t)(8u * spill), RAX);
          spill++;
        }
      } else {
        if (gi < 6u) {
          ssa_load_vreg(p, cg, v, k_arg_gpr[gi]);
          gi++;
        } else {
          ssa_load_vreg(p, cg, v, RAX);
          x_mov_mr(cg, RSP, (int32_t)(8u * spill), RAX);
          spill++;
        }
      }
    }
    char name[160];
    fn_symbol_name(mod, in->a, name, sizeof(name));
    x_call_name(cg, name);
  }
  if (callee->ret_type != LIR_T_VOID) {
    if (callee->ret_type == LIR_T_F64) {
      x_movq_xmm_gpr(cg, 0, RAX);
    }
    if (in->dest == LANG_SSA_NONE) {
      cg_fail(cg, "SSA call missing result destination");
      return;
    }
    ssa_store_vreg(p, cg, in->dest, RAX);
  }
}

static void ssa_emit_indirect_call(Cg *cg, const LangIrModule *mod,
                                   const SsaFnPlan *p,
                                   const LangSsaInstr *in) {
  if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
    cg_fail(cg, "SSA call.indirect requires a function type");
    return;
  }
  const LangIrType *ft = &mod->types[in->a];
  size_t n = (size_t)in->b;
  if (n + 1u != in->n_uses) {
    cg_fail(cg, "SSA indirect call argument count mismatch");
    return;
  }
  size_t gi = 0u;
  size_t xi = 0u;
  size_t spill = 0u;
  for (size_t k = 0u; k < n; k++) {
    uint32_t v = in->uses[k + 1u];
    uint32_t pt = ft->fn_params[k];
    if (pt == LIR_T_F64) {
      if (xi < 8u) {
        ssa_load_vreg(p, cg, v, RAX);
        x_movq_gpr_xmm(cg, RAX, (int)xi);
        xi++;
      } else {
        ssa_load_vreg(p, cg, v, RAX);
        x_mov_mr(cg, RSP, (int32_t)(8u * spill), RAX);
        spill++;
      }
    } else {
      if (gi < 6u) {
        ssa_load_vreg(p, cg, v, k_arg_gpr[gi]);
        gi++;
      } else {
        ssa_load_vreg(p, cg, v, RAX);
        x_mov_mr(cg, RSP, (int32_t)(8u * spill), RAX);
        spill++;
      }
    }
  }
  ssa_load_vreg(p, cg, in->uses[0], R11);
  x_call_rr(cg, R11);
  if (ft->fn_ret != LIR_T_VOID) {
    if (ft->fn_ret == LIR_T_F64) {
      x_movq_xmm_gpr(cg, 0, RAX);
    }
    if (in->dest == LANG_SSA_NONE) {
      cg_fail(cg, "SSA indirect call missing result destination");
      return;
    }
    ssa_store_vreg(p, cg, in->dest, RAX);
  }
}

static void ssa_emit_builtin_call(Cg *cg, const SsaFnPlan *p,
                                  const LangSsaInstr *in) {
  unsigned b = in->a;
  size_t argc = (size_t)in->b;
  if (argc != in->n_uses) {
    cg_fail(cg, "SSA builtin argument count mismatch");
    return;
  }
  uint32_t u0 = argc > 0u ? in->uses[0] : LANG_SSA_NONE;
  switch (b) {
    case LIR_B_PRINT_STR:
      ssa_emit_write_fd_str(cg, p, u0, 1);
      break;
    case LIR_B_PRINT_I32:
      ssa_load_vreg(p, cg, u0, RDI);
      x_call_name(cg, cg->shared_runtime ? "lang_rt_print_i32"
                                         : "__lang_rt_print_i32");
      break;
    case LIR_B_PRINT_I64:
      ssa_load_vreg(p, cg, u0, RDI);
      x_call_name(cg, cg->shared_runtime ? "lang_rt_print_i64"
                                         : "__lang_rt_print_i64");
      break;
    case LIR_B_PRINT_U32:
      ssa_load_vreg(p, cg, u0, RDI);
      x_call_name(cg, cg->shared_runtime ? "lang_rt_print_u32"
                                         : "__lang_rt_print_u32");
      break;
    case LIR_B_PRINT_U64:
      ssa_load_vreg(p, cg, u0, RDI);
      x_call_name(cg, cg->shared_runtime ? "lang_rt_print_u64"
                                         : "__lang_rt_print_u64");
      break;
    case LIR_B_PRINT_BOOL:
      ssa_load_vreg(p, cg, u0, RDI);
      x_call_name(cg, cg->shared_runtime ? "lang_rt_print_bool"
                                         : "__lang_rt_print_bool");
      break;
    case LIR_B_PRINT_NL:
      ssa_emit_write_fd_literal(cg, cg->ds_nl, cg->len_nl, 1);
      break;
    case LIR_B_EPRINT_STR:
      ssa_emit_write_fd_str(cg, p, u0, 2);
      break;
    case LIR_B_EPRINT_NL:
      ssa_emit_write_fd_literal(cg, cg->ds_nl, cg->len_nl, 2);
      break;
    case LIR_B_ASSERT:
      if (ssa_bool_const_true(&p->sf, u0) ||
          x64_proof_has(&p->proof, in->src_instr,
                        LANG_IR_PROOF_ASSERT_TRUE)) {
        cg->proof_checks_elided++;
        break;
      }
      if (cg->shared_runtime) {
        ssa_load_vreg(p, cg, u0, RDI);
        x_call_name(cg, "lang_rt_assert");
      } else {
        ssa_load_vreg(p, cg, u0, RAX);
        x_test_rr(cg, 1, RAX, RAX);
        x_jcc_label(cg, CC_E, cg->lbl_trap_assert);
      }
      break;
    case LIR_B_CONTRACT:
      if (ssa_bool_const_true(&p->sf, u0) ||
          x64_proof_has(&p->proof, in->src_instr,
                        LANG_IR_PROOF_CONTRACT_TRUE)) {
        cg->proof_checks_elided++;
        break;
      }
      ssa_load_vreg(p, cg, u0, RAX);
      x_test_rr(cg, 1, RAX, RAX);
      x_jcc_label(cg, CC_E, cg->lbl_trap_contract);
      break;
    case LIR_B_STR_LEN:
      ssa_load_vreg(p, cg, u0, RAX);
      x_emit_str_len_call(cg, RAX);
      break;
    case LIR_B_STR_CONCAT:
      ssa_load_vreg(p, cg, in->uses[0], RDI);
      ssa_load_vreg(p, cg, in->uses[1], RSI);
      x_call_name(cg, "__lang_rt_str_concat");
      break;
    default: {
      const char *sym = lang_ir_os_builtin_symbol(b);
      if (sym != NULL) {
        if (argc > 0u) {
          ssa_load_vreg(p, cg, in->uses[0], RDI);
        }
        if (argc > 1u) {
          ssa_load_vreg(p, cg, in->uses[1], RSI);
        }
        x_call_name(cg, sym);
        break;
      }
      cg_fail(cg, "unsupported builtin in SSA direct x64 lowering");
      return;
    }
  }
  if (lang_ir_builtin_ret_type(b) != LIR_T_VOID) {
    if (in->dest == LANG_SSA_NONE) {
      cg_fail(cg, "SSA builtin missing result destination");
      return;
    }
    ssa_store_vreg(p, cg, in->dest, RAX);
  }
}

/* Strength-reduce an integer multiply whose one operand is a positive
 * power-of-two constant into a shift.  Unsigned wrapping multiplies are exact
 * for any width; signed multiplies are only rewritten when the existing range
 * proof shows the signed result cannot overflow (so no `jo` trap is lost). */
static int ssa_try_mul_pow2(Cg *cg, const LangIrModule *mod,
                            const SsaFnPlan *p, const LangSsaInstr *in,
                            uint32_t u0, uint32_t u1) {
  uint32_t ty = in->type;
  int is64 = ty == LIR_T_I64 || ty == LIR_T_U64;
  int is_signed = lang_ir_type_is_signed(mod, ty);
  uint64_t factor = 0u;
  uint32_t regv = LANG_SSA_NONE;
  int64_t ci = 0;
  uint64_t cu = 0;
  int cs = 0;
  if (ssa_vreg_int_const(&p->sf, u1, &ci, &cu, &cs)) {
    regv = u0;
  } else if (ssa_vreg_int_const(&p->sf, u0, &ci, &cu, &cs)) {
    regv = u1;
  } else {
    return 0;
  }
  if (regv == LANG_SSA_NONE) {
    return 0;
  }
  if (cs) {
    if (ty == LIR_T_I32) {
      ci = (int64_t)(int32_t)ci;
    }
    if (ci <= 0) {
      return 0;
    }
    factor = (uint64_t)ci;
  } else {
    factor = ty == LIR_T_U32 ? (uint64_t)(uint32_t)cu : cu;
    if (factor == 0u) {
      return 0;
    }
  }
  uint32_t width = is64 ? 64u : 32u;
  if ((factor & (factor - 1u)) != 0u) {
    return 0;
  }
  uint32_t k = 0u;
  while ((factor >> k) > 1u) {
    k++;
  }
  if (k >= width) {
    return 0;
  }
  if (is_signed &&
      !ssa_vreg_no_signed_overflow(&p->sf, LIR_MUL, ty, u0, u1) &&
      !x64_proof_has(&p->proof, in->src_instr,
                     LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
    return 0;
  }
  if (is_signed) {
    cg->proof_checks_elided++;
  }
  size_t before = cg->code.len;
  ssa_load_vreg(p, cg, regv, RAX);
  if (k > 0u) {
    x_shift_imm(cg, SH_SHL, is64, RAX, (uint8_t)k);
  }
  if (!is64 && is_signed) {
    x_movsxd(cg, RAX, RAX);
  }
  size_t actual = cg->code.len - before;
  /* Compared with mov imm64 (10) + imul (4) + jo (6) + movsxd (3). */
  size_t baseline = 20u + (is_signed && !is64 ? 3u : 0u);
  if (cg->size_mode && baseline > actual) {
    cg->isel_peepholes++;
    cg->isel_peephole_saved_bytes += baseline - actual;
  }
  return 1;
}

/* -Oz identity binary-op peephole: +0, -0, |0, ^0, &0, &-1, |-1, ^x/x-x,
 * *0, *1, /1, %1, shifts by 0, and same-operand folds are value-preserving
 * and cannot trap for canonical integer types.  The kept operand is loaded
 * into RAX (or a constant materialized); the caller stores it to the
 * destination. */
static int ssa_try_identity_binop(Cg *cg, const SsaFnPlan *p,
                                  const LangSsaInstr *in, uint32_t u0,
                                  uint32_t u1) {
  if (!cg->size_mode) {
    return 0;
  }
  int64_t lv = 0;
  int64_t rv = 0;
  uint64_t lu = 0;
  uint64_t ru = 0;
  int hl = ssa_vreg_int_const(&p->sf, u0, &lv, &lu, NULL);
  int hr = ssa_vreg_int_const(&p->sf, u1, &rv, &ru, NULL);
  uint32_t keep = LANG_SSA_NONE;
  int make_zero = 0;
  int make_const = 0;
  uint64_t const_bits = 0u;
  int is64 = in->type == LIR_T_I64 || in->type == LIR_T_U64;
  uint64_t width_mask = is64 ? ~0ULL : 0xffffffffULL;
  int l_allones = hl && (lu & width_mask) == width_mask;
  int r_allones = hr && (ru & width_mask) == width_mask;
  size_t saved = 4u;
  switch (in->op) {
    case LIR_ADD:
      if (hr && rv == 0) {
        keep = u0;
      } else if (hl && lv == 0) {
        keep = u1;
      }
      break;
    case LIR_SUB:
      if (hr && rv == 0) {
        keep = u0;
      } else if (u0 == u1) {
        /* x - x is exactly 0 for canonical integers and cannot overflow. */
        make_zero = 1;
      }
      break;
    case LIR_BITAND:
      if (hr && rv == 0) {
        keep = u0;
      } else if (hl && lv == 0) {
        keep = u1;
      } else if (r_allones) {
        keep = u0;
      } else if (l_allones) {
        keep = u1;
      } else if (u0 == u1) {
        keep = u0;
      }
      break;
    case LIR_BITOR:
      if (hr && rv == 0) {
        keep = u0;
      } else if (hl && lv == 0) {
        keep = u1;
      } else if (r_allones || l_allones) {
        /* x | -1 is the canonical all-ones value of the result type. */
        if (in->type == LIR_T_U32) {
          make_const = 1;
          const_bits = 0xffffffffULL;
        } else {
          make_zero = 0;
          make_const = 1;
          const_bits = ~0ULL;
        }
      } else if (u0 == u1) {
        keep = u0;
      }
      break;
    case LIR_BITXOR:
      if (hr && rv == 0) {
        keep = u0;
      } else if (hl && lv == 0) {
        keep = u1;
      } else if (u0 == u1) {
        make_zero = 1;
      }
      break;
    case LIR_MUL:
      if (hr && rv == 1) {
        keep = u0;
      } else if (hl && lv == 1) {
        keep = u1;
      } else if ((hr && rv == 0) || (hl && lv == 0)) {
        /* Multiplying by zero yields zero without trapping, even for the
         * minimum signed value. */
        make_zero = 1;
      }
      break;
    case LIR_DIV:
      /* x / 1 is value-preserving for every canonical integer type and
       * cannot trigger the div-by-zero or MIN/-1 overflow traps. */
      if (hr && ru == 1u) {
        keep = u0;
      }
      break;
    case LIR_MOD:
      /* x % 1 is exactly zero (divisor is nonzero, so no trap). */
      if (hr && ru == 1u) {
        make_zero = 1;
      }
      break;
    case LIR_SHL:
    case LIR_SHR:
      if (hr && rv == 0) {
        keep = u0;
      }
      saved = 3u;
      break;
    default:
      return 0;
  }
  if (keep == LANG_SSA_NONE && !make_zero && !make_const) {
    return 0;
  }
  if (make_const) {
    x_mov_imm64(cg, RAX, const_bits);
  } else if (make_zero) {
    x_alu_rr(cg, ALU_XOR, 0, RAX, RAX);
  } else {
    ssa_load_vreg(p, cg, keep, RAX);
  }
  cg->isel_peepholes++;
  cg->isel_peephole_saved_bytes += saved;
  return 1;
}

static void ssa_emit_value_instr(Cg *cg, const LangIrModule *mod,
                                 const SsaFnPlan *p,
                                 const LangSsaInstr *in) {
  const LangSsaFunction *sf = &p->sf;
  uint32_t u0 = in->n_uses > 0u ? in->uses[0] : LANG_SSA_NONE;
  uint32_t u1 = in->n_uses > 1u ? in->uses[1] : LANG_SSA_NONE;
  uint32_t u2 = in->n_uses > 2u ? in->uses[2] : LANG_SSA_NONE;
  switch (in->op) {
    case LIR_PUSH_I32:
      x_mov_imm64(cg, RAX, (uint64_t)(int64_t)(int32_t)in->i64);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_PUSH_I64:
      x_mov_imm64(cg, RAX, (uint64_t)in->i64);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_PUSH_U64:
      x_mov_imm64(cg, RAX, in->u64);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_PUSH_U32:
      x_mov_imm64(cg, RAX, (uint64_t)(uint32_t)in->u64);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_PUSH_BOOL:
      x_mov_imm64(cg, RAX, in->u64 != 0u ? 1u : 0u);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_PUSH_F64: {
      uint64_t bits = 0u;
      memcpy(&bits, &in->f64, sizeof(bits));
      x_mov_imm64(cg, RAX, bits);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    }
    case LIR_PUSH_STR:
      if (in->a >= mod->n_strings) {
        cg_fail(cg, "string index out of range");
        return;
      }
      x_lea_rip(cg, RAX, cg->str_desc[in->a], 0);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_FN_ADDR: {
      char fname[160];
      if (in->a >= mod->n_funcs) {
        cg_fail(cg, "function index out of range");
        return;
      }
      fn_symbol_name(mod, in->a, fname, sizeof(fname));
      x_lea_csym(cg, RAX, fname);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    }
    case LIR_LOAD_GLOBAL:
      if (in->a >= mod->n_globals) {
        cg_fail(cg, "global index out of range");
        return;
      }
      x_lea_rip(cg, RCX, cg->global_sym[in->a], 0);
      x_mov_rm(cg, RAX, RCX, 0);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_STORE_GLOBAL:
      if (in->a >= mod->n_globals) {
        cg_fail(cg, "global index out of range");
        return;
      }
      x_lea_rip(cg, RCX, cg->global_sym[in->a], 0);
      ssa_load_vreg(p, cg, u0, RAX);
      x_mov_mr(cg, RCX, 0, RAX);
      break;
    case LIR_ARRAY_NEW: {
      uint32_t count = in->a;
      LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
      uint64_t words = lang_ir_native_array_words(mod, in->type, count);
      x_mov_imm64(cg, RDI, 8u * (words == 0u ? 1u : words));
      x_emit_alloc_call(cg);
      x_mov_rr(cg, R8, RAX);
      for (uint32_t k = 0u; k < count; k++) {
        ssa_load_vreg(p, cg, in->uses[k], RAX);
        x_store_cell(cg, array_slot_at(elem, k), R8, RAX);
      }
      ssa_store_vreg(p, cg, in->dest, R8);
      break;
    }
    case LIR_ARRAY_GET: {
      const LangIrType *t = &mod->types[in->type];
      uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
      LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
      ssa_load_vreg(p, cg, u0, RCX);
      ssa_load_vreg(p, cg, u1, RAX);
      if (ssa_index_in_bounds(&p->sf, u1, len) ||
          x64_proof_has(&p->proof, in->src_instr,
                        LANG_IR_PROOF_INDEX_BOUNDS)) {
        cg->proof_checks_elided++;
      } else {
        emit_bounds_check_imm(cg, len);
      }
      if (elem.shift > 0u) {
        x_shift_imm(cg, SH_SHL, 1, RAX, elem.shift);
      }
      x_alu_rr(cg, ALU_ADD, 1, RAX, RCX);
      x_load_cell(cg, elem, RAX, RAX);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    }
    case LIR_ARRAY_SET: {
      const LangIrType *t = &mod->types[in->type];
      uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
      ssa_load_vreg(p, cg, u1, RAX);
      if (ssa_index_in_bounds(&p->sf, u1, len) ||
          x64_proof_has(&p->proof, in->src_instr,
                        LANG_IR_PROOF_INDEX_BOUNDS)) {
        cg->proof_checks_elided++;
      } else {
        emit_bounds_check_imm(cg, len);
      }
      LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
      uint64_t words = lang_ir_native_array_words(mod, in->type, len);
      x_mov_imm64(cg, RDI, 8u * (words == 0u ? 1u : words));
      x_emit_alloc_call(cg);
      x_mov_rr(cg, R8, RAX);
      ssa_load_vreg(p, cg, u0, RCX);
      for (uint64_t k = 0u; k < words; k++) {
        x_mov_rm(cg, RAX, RCX, (int32_t)(8u * (size_t)k));
        x_mov_mr(cg, R8, (int32_t)(8u * (size_t)k), RAX);
      }
      ssa_load_vreg(p, cg, u1, RAX);
      if (elem.shift > 0u) {
        x_shift_imm(cg, SH_SHL, 1, RAX, elem.shift);
      }
      x_alu_rr(cg, ALU_ADD, 1, RAX, R8);
      ssa_load_vreg(p, cg, u2, RDX);
      x_store_cell(cg, elem, RAX, RDX);
      ssa_store_vreg(p, cg, in->dest, R8);
      break;
    }
    case LIR_STRUCT_NEW: {
      uint32_t count = in->a;
      uint64_t words = lang_ir_native_struct_words(mod, in->type);
      x_mov_imm64(cg, RDI, 8u * (words == 0u ? 1u : words));
      x_emit_alloc_call(cg);
      x_mov_rr(cg, R8, RAX);
      for (uint32_t k = 0u; k < count; k++) {
        ssa_load_vreg(p, cg, in->uses[k], RAX);
        x_store_cell(cg, lang_ir_native_field(mod, in->type, k), R8, RAX);
      }
      ssa_store_vreg(p, cg, in->dest, R8);
      break;
    }
    case LIR_STRUCT_GET:
      ssa_load_vreg(p, cg, u0, RAX);
      x_load_cell(cg, lang_ir_native_field(mod, in->type, in->a), RAX, RAX);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_STRUCT_SET: {
      uint64_t words = lang_ir_native_struct_words(mod, in->type);
      x_mov_imm64(cg, RDI, 8u * (words == 0u ? 1u : words));
      x_emit_alloc_call(cg);
      x_mov_rr(cg, R8, RAX);
      ssa_load_vreg(p, cg, u0, RCX);
      for (uint64_t k = 0u; k < words; k++) {
        x_mov_rm(cg, RAX, RCX, (int32_t)(8u * (size_t)k));
        x_mov_mr(cg, R8, (int32_t)(8u * (size_t)k), RAX);
      }
      ssa_load_vreg(p, cg, u1, RDX);
      x_store_cell(cg, lang_ir_native_field(mod, in->type, in->a), R8, RDX);
      ssa_store_vreg(p, cg, in->dest, R8);
      break;
    }
    case LIR_ENUM_NEW: {
      uint32_t variant = in->a;
      uint32_t payload = in->b;
      int packing = lang_ir_enum_packing(mod, in->type);
      if (packing == LANG_IR_ENUM_PACK_NICHE64) {
        int pv = lang_ir_enum_niche_payload(mod, in->type);
        if ((int)variant == pv && payload == 1u) {
          ssa_load_vreg(p, cg, in->uses[0], RAX);
        } else {
          x_mov_imm64(cg, RAX, 0u);
        }
        ssa_store_vreg(p, cg, in->dest, RAX);
        break;
      }
      if (packing != LANG_IR_ENUM_PACK_NONE) {
        unsigned tshift = lang_ir_enum_tag_shift(mod, in->type);
        uint64_t base = tshift >= 64u ? 0u
                        : ((uint64_t)variant << tshift);
        x_mov_imm64(cg, RAX, base);
        for (uint32_t k = 0; k < payload; k++) {
          unsigned pwidth = lang_ir_enum_payload_width(
              mod, in->type, variant, k);
          if (pwidth == 0u) {
            pwidth = 32u;
          }
          unsigned pshift = lang_ir_enum_payload_shift(mod, in->type,
                                                       variant, k);
          ssa_load_vreg(p, cg, in->uses[k], RCX);
          x_enum_mask_low(cg, RCX, pwidth);
          if (pshift > 0u && pshift < 64u) {
            x_shift_imm(cg, SH_SHL, 1, RCX, (uint8_t)pshift);
          }
          x_alu_rr(cg, ALU_OR, 1, RAX, RCX);
        }
        ssa_store_vreg(p, cg, in->dest, RAX);
        break;
      }
      uint32_t total_p = enum_total_payloads(mod, in->type);
      uint32_t prefix = enum_variant_prefix(mod, in->type, variant);
      uint64_t bytes = 8u * (uint64_t)(1u + total_p);
      x_mov_imm64(cg, RDI, bytes);
      x_emit_alloc_call(cg);
      x_mov_rr(cg, R8, RAX);
      x_mov_imm64(cg, RAX, (uint64_t)variant);
      x_mov_mr(cg, R8, 0, RAX);
      for (uint32_t k = 0u; k < payload; k++) {
        ssa_load_vreg(p, cg, in->uses[k], RAX);
        x_mov_mr(cg, R8, (int32_t)(8u * (size_t)(1u + prefix + k)), RAX);
      }
      ssa_store_vreg(p, cg, in->dest, R8);
      break;
    }
    case LIR_ENUM_TAG: {
      int packing = lang_ir_enum_packing(mod, in->type);
      ssa_load_vreg(p, cg, u0, RAX);
      if (packing == LANG_IR_ENUM_PACK_NICHE64) {
        x_enum_niche_tag(cg, mod, in->type);
      } else if (packing != LANG_IR_ENUM_PACK_NONE) {
        unsigned tshift = lang_ir_enum_tag_shift(mod, in->type);
        if (tshift >= 64u) {
          x_mov_imm64(cg, RAX, 0u);
        } else if (tshift > 0u) {
          x_shift_imm(cg, SH_SHR, 1, RAX, (uint8_t)tshift);
        }
      } else {
        x_mov_rm(cg, RAX, RAX, 0);
        x_movsxd(cg, RAX, RAX);
      }
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    }
    case LIR_ENUM_PAYLOAD: {
      int packing = lang_ir_enum_packing(mod, in->type);
      ssa_load_vreg(p, cg, u0, RAX);
      if (packing == LANG_IR_ENUM_PACK_NICHE64) {
        ssa_store_vreg(p, cg, in->dest, RAX);
        break;
      }
      if (packing != LANG_IR_ENUM_PACK_NONE) {
        unsigned pshift = lang_ir_enum_payload_shift(mod, in->type,
                                                     in->a, in->b);
        if (pshift > 0u && pshift < 64u) {
          x_shift_imm(cg, SH_SHR, 1, RAX, (uint8_t)pshift);
        } else if (pshift >= 64u) {
          x_mov_imm64(cg, RAX, 0u);
        }
        x_enum_decode_payload_reg(cg, mod, in->type, in->a, in->b, RAX);
        ssa_store_vreg(p, cg, in->dest, RAX);
        break;
      }
      uint32_t prefix = enum_variant_prefix(mod, in->type, in->a);
      x_mov_rm(cg, RAX, RAX,
               (int32_t)(8u * (size_t)(1u + prefix + in->b)));
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    }
    case LIR_STR_LEN:
      ssa_load_vreg(p, cg, u0, RAX);
      x_emit_str_len_call(cg, RAX);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_STR_GET:
      ssa_load_vreg(p, cg, u0, RCX);
      ssa_load_vreg(p, cg, u1, RAX);
      if (ssa_str_index_in_bounds(mod, &p->sf, u0, u1, NULL) ||
          x64_proof_has(&p->proof, in->src_instr,
                        LANG_IR_PROOF_STR_BOUNDS)) {
        cg->proof_checks_elided++;
      } else {
        x_mov_rm(cg, RDX, RCX, 8);
        emit_bounds_check_rdx(cg);
      }
      x_mov_rm(cg, RCX, RCX, 0);
      x_alu_rr(cg, ALU_ADD, 1, RAX, RCX);
      x_movzx_rm8(cg, RAX, RAX, 0);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_CAST:
      ssa_load_vreg(p, cg, u0, RAX);
      emit_cast_core(cg, mod, in->type, in->a, sf->vregs[u0].type, in->b);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_NEG:
      ssa_load_vreg(p, cg, u0, RAX);
      if (in->type == LIR_T_F64) {
        x_mov_imm64(cg, RCX, 0x8000000000000000ULL);
        x_alu_rr(cg, ALU_XOR, 1, RAX, RCX);
      } else {
        uint32_t ty = in->type;
        int is64 = ty == LIR_T_I64 || ty == LIR_T_U64;
        int is_signed = lang_ir_type_is_signed(mod, ty);
        if (cg->shared_runtime && is_signed) {
          x_mov_rr(cg, RDI, RAX);
          x_call_name(cg, is64 ? "lang_rt_neg_i64" : "lang_rt_neg_i32");
        } else {
          x_unary(cg, 3, is64, RAX, "neg");
          if (is_signed) {
            if (x64_proof_has(&p->proof, in->src_instr,
                              LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
              cg->proof_checks_elided++;
            } else {
              x_jcc_label(cg, CC_O, cg->lbl_trap_r0002);
            }
          }
          if (!is64 && is_signed) {
            x_movsxd(cg, RAX, RAX);
          }
        }
      }
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_NOT:
      ssa_load_vreg(p, cg, u0, RAX);
      x_alu_imm(cg, ALU_XOR, 0, RAX, 1);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_BITNOT: {
      uint32_t ty = in->type;
      int is64 = ty == LIR_T_I64 || ty == LIR_T_U64;
      int is_signed = lang_ir_type_is_signed(mod, ty);
      ssa_load_vreg(p, cg, u0, RAX);
      x_unary(cg, 2, is64, RAX, "not");
      if (!is64 && is_signed) {
        x_movsxd(cg, RAX, RAX);
      }
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    }
    case LIR_ADD:
      if (in->type == LIR_T_STR) {
        ssa_load_vreg(p, cg, u0, RDI);
        ssa_load_vreg(p, cg, u1, RSI);
        x_call_name(cg, "__lang_rt_str_concat");
      } else if (in->type == LIR_T_F64) {
        ssa_load_vreg(p, cg, u0, RAX);
        ssa_load_vreg(p, cg, u1, RCX);
        emit_f64_binop_core(cg, LIR_ADD);
      } else if (ssa_try_identity_binop(cg, p, in, u0, u1)) {
        /* -Oz identity add folded */
      } else {
        ssa_load_vreg(p, cg, u0, RAX);
        ssa_load_vreg(p, cg, u1, RCX);
        int64_t li = 0;
        int64_t ri = 0;
        int have_l = ssa_vreg_int_const(&p->sf, u0, &li, NULL, NULL);
        int have_r = ssa_vreg_int_const(&p->sf, u1, &ri, NULL, NULL);
        int skip_ovf = (have_l && li == 0) || (have_r && ri == 0) ||
                       ssa_vreg_no_signed_overflow(&p->sf, LIR_ADD, in->type,
                                                   u0, u1) ||
                       x64_proof_has(&p->proof, in->src_instr,
                                     LANG_IR_PROOF_NO_SIGNED_OVERFLOW);
        emit_int_binop_core_flags(cg, mod, LIR_ADD, in->type, 0, skip_ovf);
      }
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_SUB:
    case LIR_MUL:
    case LIR_DIV:
      if (in->type == LIR_T_F64) {
        ssa_load_vreg(p, cg, u0, RAX);
        ssa_load_vreg(p, cg, u1, RCX);
        emit_f64_binop_core(cg, in->op);
      } else if (ssa_try_identity_binop(cg, p, in, u0, u1)) {
        /* -Oz identity sub/mul/div folded */
      } else if (in->op == LIR_MUL &&
                 ssa_try_mul_pow2(cg, mod, p, in, u0, u1)) {
        /* strength-reduced to a shift */
      } else {
        ssa_load_vreg(p, cg, u0, RAX);
        ssa_load_vreg(p, cg, u1, RCX);
        int skip_zero = 0;
        int skip_ovf = 0;
        if (in->op == LIR_DIV) {
          int64_t ri = 0;
          uint64_t ru = 0;
          int rs = 0;
          if (ssa_vreg_int_const(&p->sf, u1, &ri, &ru, &rs)) {
            if (ru != 0u) {
              skip_zero = 1;
              if (rs && lang_ir_type_is_signed(mod, in->type) && ri != -1) {
                skip_ovf = 1;
              } else if (rs && lang_ir_type_is_signed(mod, in->type) &&
                         ri == -1) {
                int64_t li = 0;
                int ls = 0;
                if (ssa_vreg_int_const(&p->sf, u0, &li, NULL, &ls) &&
                    ls) {
                  int64_t minv = in->type == LIR_T_I64
                                     ? INT64_MIN
                                     : (int64_t)INT32_MIN;
                  if (li != minv) {
                    skip_ovf = 1;
                  }
                }
              }
            }
          }
          if (!skip_zero &&
              (ssa_vreg_nonzero(&p->sf, u1) ||
               x64_proof_has(&p->proof, in->src_instr,
                             LANG_IR_PROOF_DIV_NONZERO))) {
            skip_zero = 1;
          }
          if (!skip_ovf &&
              (ssa_vreg_div_no_signed_overflow(&p->sf, in->type, u0, u1) ||
               x64_proof_has(&p->proof, in->src_instr,
                             LANG_IR_PROOF_DIV_NO_OVERFLOW))) {
            skip_ovf = 1;
          }
        } else if (in->op == LIR_MUL) {
          int64_t li = 0;
          int64_t ri = 0;
          int have_l = ssa_vreg_int_const(&p->sf, u0, &li, NULL, NULL);
          int have_r = ssa_vreg_int_const(&p->sf, u1, &ri, NULL, NULL);
          skip_ovf = (have_l && (li == 0 || li == 1)) ||
                     (have_r && (ri == 0 || ri == 1)) ||
                     ssa_vreg_no_signed_overflow(&p->sf, LIR_MUL, in->type,
                                                 u0, u1) ||
                     x64_proof_has(&p->proof, in->src_instr,
                                   LANG_IR_PROOF_NO_SIGNED_OVERFLOW);
        } else {
          int64_t ri = 0;
          if (ssa_vreg_int_const(&p->sf, u1, &ri, NULL, NULL) && ri == 0) {
            skip_ovf = 1;
          } else if (ssa_vreg_no_signed_overflow(&p->sf, LIR_SUB, in->type,
                                                 u0, u1) ||
                     x64_proof_has(&p->proof, in->src_instr,
                                   LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
            skip_ovf = 1;
          }
        }
        emit_int_binop_core_flags(cg, mod, in->op, in->type, skip_zero,
                                  skip_ovf);
      }
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_MOD:
    case LIR_BITAND:
    case LIR_BITOR:
    case LIR_BITXOR:
    case LIR_SHL:
    case LIR_SHR:
      if (ssa_try_identity_binop(cg, p, in, u0, u1)) {
        ssa_store_vreg(p, cg, in->dest, RAX);
        break;
      }
      ssa_load_vreg(p, cg, u0, RAX);
      ssa_load_vreg(p, cg, u1, RCX);
      if (in->op == LIR_MOD) {
        uint64_t ru = 0;
        int rs = 0;
        int skip_zero = 0;
        int skip_ovf = 0;
        if (ssa_vreg_int_const(&p->sf, u1, NULL, &ru, &rs) && ru != 0u) {
          skip_zero = 1;
          if (rs && lang_ir_type_is_signed(mod, in->type)) {
            int64_t ri = (int64_t)ru;
            if (ri != -1) {
              skip_ovf = 1;
            } else {
              int64_t li = 0;
              int ls = 0;
              if (ssa_vreg_int_const(&p->sf, u0, &li, NULL, &ls) && ls) {
                int64_t minv = in->type == LIR_T_I64 ? INT64_MIN
                                                     : (int64_t)INT32_MIN;
                if (li != minv) {
                  skip_ovf = 1;
                }
              }
            }
          }
        }
        if (!skip_zero &&
            (ssa_vreg_nonzero(&p->sf, u1) ||
             x64_proof_has(&p->proof, in->src_instr,
                           LANG_IR_PROOF_DIV_NONZERO))) {
          skip_zero = 1;
        }
        if (!skip_ovf &&
            (ssa_vreg_div_no_signed_overflow(&p->sf, in->type, u0, u1) ||
             x64_proof_has(&p->proof, in->src_instr,
                           LANG_IR_PROOF_DIV_NO_OVERFLOW))) {
          skip_ovf = 1;
        }
        emit_int_binop_core_flags(cg, mod, LIR_MOD, in->type, skip_zero,
                                  skip_ovf);
      } else {
        emit_int_binop_core(cg, mod, in->op, in->type);
      }
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_EQ:
    case LIR_NE:
    case LIR_LT:
    case LIR_LE:
    case LIR_GT:
    case LIR_GE:
      if (in->type == LIR_T_STR) {
        ssa_load_vreg(p, cg, u0, RDI);
        ssa_load_vreg(p, cg, u1, RSI);
      } else {
        ssa_load_vreg(p, cg, u0, RAX);
        ssa_load_vreg(p, cg, u1, RCX);
      }
      emit_compare_core(cg, mod, in->op, in->type);
      ssa_store_vreg(p, cg, in->dest, RAX);
      break;
    case LIR_CALL:
      ssa_emit_user_call(cg, mod, p, in);
      break;
    case LIR_CALL_INDIRECT:
      ssa_emit_indirect_call(cg, mod, p, in);
      break;
    case LIR_CALL_BUILTIN:
      ssa_emit_builtin_call(cg, p, in);
      break;
    default:
      cg_fail(cg, "unsupported instruction in SSA direct x64 lowering");
      break;
  }
}

/* After an SSA value instruction, materialize any source-level local
 * stores that immediately follow its originating IR instruction into the
 * dedicated debug home slots addressed by DW_AT_location. */
static void ssa_emit_debug_stores(Cg *cg, const LangIrFunction *fn,
                                  const SsaFnPlan *p, const LangSsaBlock *blk,
                                  size_t k, const LangSsaInstr *in) {
  if (cg->failed || in->dest == LANG_SSA_NONE || fn->n_locals == 0u) {
    return;
  }
  const LangSsaFunction *sf = &p->sf;
  size_t block_n = blk->n_instrs;
  for (size_t j = k + 1u; j < block_n; j++) {
    const LangSsaInstr *next = &sf->instrs[(size_t)blk->first_instr + j];
    if (next->src_instr == in->src_instr) {
      return; /* a later SSA instruction completes this source instr */
    }
    if (next->src_instr > in->src_instr) {
      break;
    }
  }
  size_t block_end = fn->n_instrs;
  if ((size_t)blk->cfg_block < sf->cfg.n_blocks) {
    const LangSsaCfgBlock *cb = &sf->cfg.blocks[blk->cfg_block];
    if (cb->end < block_end) {
      block_end = cb->end;
    }
  }
  size_t start = (size_t)in->src_instr + 1u;
  size_t stop = block_end;
  for (size_t j = k + 1u; j < block_n; j++) {
    const LangSsaInstr *next = &sf->instrs[(size_t)blk->first_instr + j];
    if (next->src_instr > in->src_instr) {
      if ((size_t)next->src_instr < stop) {
        stop = (size_t)next->src_instr;
      }
      break;
    }
  }
  for (size_t pos = start; pos < stop && pos < fn->n_instrs; pos++) {
    const LangIrInstr *orig = &fn->instrs[pos];
    if (orig->op != LIR_STORE_LOCAL || orig->a >= fn->n_locals) {
      continue;
    }
    ssa_load_vreg(p, cg, in->dest, RAX);
    size_t store_off = cg->code.len;
    int64_t disp =
        -(int64_t)(p->debug_base + 8u * ((size_t)orig->a + 1u));
    x_mov_mr(cg, RBP, (int32_t)disp, RAX);
    if (p->local_low != NULL && p->local_high != NULL &&
        orig->a < fn->n_locals) {
      size_t a = orig->a;
      if (store_off < p->local_low[a]) p->local_low[a] = store_off;
      if (cg->code.len > p->local_high[a]) p->local_high[a] = cg->code.len;
    }
  }
}

static void emit_function_ssa(Cg *cg, const LangIrModule *mod, size_t fi,
                              SsaFnPlan *p) {
  const LangIrFunction *fn = &mod->funcs[fi];
  const LangSsaFunction *sf = &p->sf;
  if (fn->n_locals > 0u && p->local_low == NULL) {
    p->local_low = (size_t *)calloc(fn->n_locals, sizeof(size_t));
    p->local_high = (size_t *)calloc(fn->n_locals, sizeof(size_t));
    if (p->local_low == NULL || p->local_high == NULL) {
      cg_fail(cg, "out of memory recording debug local ranges");
      return;
    }
    for (size_t k = 0u; k < fn->n_locals; k++) {
      p->local_low[k] = SIZE_MAX;
    }
  }
  for (size_t b = 0u; b < sf->n_blocks; b++) {
    p->block_labels[b] = cg_label_new(cg);
  }
  size_t epi_label = cg_label_new(cg);
  size_t default_label = cg_label_new(cg);
  char sym[160];
  fn_symbol_name(mod, fi, sym, sizeof(sym));
  (void)cg_begin_code(cg, sym, 1, 1);
  x_push(cg, RBP);
  x_mov_rr(cg, RBP, RSP);
  if (p->frame_bytes > 0u) {
    x_alu_imm(cg, ALU_SUB, 1, RSP, (int32_t)p->frame_bytes);
  }
  for (size_t s = 0u; s < p->n_saved; s++) {
    x_mov_mr(cg, RBP, -(int32_t)(8u * (s + 1u)), p->saved[s]);
  }
  p->body_off = cg->code.len;
  /* Initialize parameter virtual registers from the SysV call frame. */
  size_t gi = 0u;
  size_t xi = 0u;
  size_t spill = 0u;
  for (size_t k = 0u; k < fn->n_params; k++) {
    uint32_t pv = LANG_SSA_NONE;
    for (size_t v = 0u; v < sf->n_vregs; v++) {
      if (sf->vregs[v].kind == LANG_SSA_VALUE_PARAM &&
          sf->vregs[v].local == (uint32_t)k) {
        pv = (uint32_t)v;
        break;
      }
    }
    if (pv == LANG_SSA_NONE) {
      cg_fail(cg, "missing SSA parameter virtual register");
      return;
    }
    if (fn->param_types[k] == LIR_T_F64) {
      if (xi < 8u) {
        x_movq_xmm_gpr(cg, (int)xi, RAX);
        xi++;
      } else {
        x_mov_rm(cg, RAX, RBP, (int32_t)(16u + 8u * spill));
        spill++;
      }
    } else if (gi < 6u) {
      x_mov_rr(cg, RAX, k_arg_gpr[gi]);
      gi++;
    } else {
      x_mov_rm(cg, RAX, RBP, (int32_t)(16u + 8u * spill));
      spill++;
    }
    ssa_store_vreg(p, cg, pv, RAX);
    if (k < fn->n_locals) {
      int64_t disp =
          -(int64_t)(p->debug_base + 8u * (k + 1u));
      x_mov_mr(cg, RBP, (int32_t)disp, RAX);
    }
  }
  emit_frame_push(cg, fi);
  for (size_t b = 0u; b < sf->n_blocks && !cg->failed; b++) {
    const LangSsaBlock *blk = &sf->blocks[b];
    cg_label_def(cg, p->block_labels[b]);
    int terminated = 0;
    for (size_t k = 0u; k < blk->n_instrs; k++) {
      size_t ii = (size_t)blk->first_instr + k;
      if (ii >= sf->n_instrs) {
        cg_fail(cg, "SSA block instruction range invalid");
        break;
      }
      const LangSsaInstr *in = &sf->instrs[ii];
      size_t line_off = cg->code.len;
      if (in->op == LIR_JMP) {
        if ((size_t)in->a >= p->n_labels ||
            p->label_to_ssa[in->a] == LANG_SSA_NONE) {
          cg_fail(cg, "SSA jump label unresolved");
          break;
        }
        uint32_t target = p->label_to_ssa[in->a];
        ssa_emit_edge_copies(cg, p, (uint32_t)b, target);
        x_jmp_label(cg, p->block_labels[target]);
        terminated = 1;
      } else if (in->op == LIR_JZ || in->op == LIR_JNZ) {
        if ((size_t)in->a >= p->n_labels ||
            p->label_to_ssa[in->a] == LANG_SSA_NONE) {
          cg_fail(cg, "SSA branch label unresolved");
          break;
        }
        uint32_t taken = p->label_to_ssa[in->a];
        uint32_t fcfg = blk->cfg_block + 1u;
        uint32_t fall = fcfg < p->n_cfg_blocks
                            ? p->cfg_to_ssa[fcfg]
                            : LANG_SSA_NONE;
        size_t edge_label = cg_label_new(cg);
        ssa_load_vreg(p, cg, in->uses[0], RAX);
        x_test_rr(cg, 1, RAX, RAX);
        x_jcc_label(cg, in->op == LIR_JZ ? CC_E : CC_NE, edge_label);
        if (fall != LANG_SSA_NONE) {
          ssa_emit_edge_copies(cg, p, (uint32_t)b, fall);
          x_jmp_label(cg, p->block_labels[fall]);
        } else {
          x_jmp_label(cg, default_label);
        }
        cg_label_def(cg, edge_label);
        ssa_emit_edge_copies(cg, p, (uint32_t)b, taken);
        x_jmp_label(cg, p->block_labels[taken]);
        terminated = 1;
      } else if (in->op == LIR_CALL &&
                 ssa_tail_call_eligible(mod, fn, &p->sf, blk, k, in)) {
        ssa_emit_tail_user_call(cg, mod, p, in);
        terminated = 1;
        break;
      } else if (in->op == LIR_RET) {
        emit_frame_pop(cg);
        if (in->type != LIR_T_VOID) {
          ssa_load_vreg(p, cg, in->uses[0], RAX);
          if (in->type == LIR_T_F64) {
            x_movq_gpr_xmm(cg, RAX, 0);
          }
        }
        x_jmp_label(cg, epi_label);
        terminated = 1;
      } else {
        ssa_emit_value_instr(cg, mod, p, in);
        ssa_emit_debug_stores(cg, fn, p, blk, k, in);
      }
      if (!cg->failed && cg->code.len > line_off) {
        cg_record_line(cg, line_off, in->line, in->col);
      }
      if (!cg->failed && p->local_low != NULL &&
          in->src_instr < fn->n_instrs) {
        const LangIrInstr *orig = &fn->instrs[in->src_instr];
        if ((orig->op == LIR_LOAD_LOCAL || orig->op == LIR_STORE_LOCAL) &&
            orig->a < fn->n_locals) {
          size_t a = orig->a;
          if (line_off < p->local_low[a]) {
            p->local_low[a] = line_off;
          }
          if (cg->code.len > p->local_high[a]) {
            p->local_high[a] = cg->code.len;
          }
        }
      }
      if (cg->failed) {
        break;
      }
    }
    if (cg->failed) {
      break;
    }
    if (!terminated) {
      uint32_t fcfg = blk->cfg_block + 1u;
      uint32_t fall = fcfg < p->n_cfg_blocks
                          ? p->cfg_to_ssa[fcfg]
                          : LANG_SSA_NONE;
      if (fall != LANG_SSA_NONE) {
        ssa_emit_edge_copies(cg, p, (uint32_t)b, fall);
        x_jmp_label(cg, p->block_labels[fall]);
      } else {
        x_jmp_label(cg, default_label);
      }
    }
  }
  if (cg->failed) {
    return;
  }
  cg_label_def(cg, default_label);
  emit_frame_pop(cg);
  if (fn->ret_type == LIR_T_F64) {
    x_alu_rr(cg, ALU_XOR, 0, RAX, RAX);
    x_movq_gpr_xmm(cg, RAX, 0);
  } else if (fn->ret_type != LIR_T_VOID) {
    x_alu_rr(cg, ALU_XOR, 0, RAX, RAX);
  }
  cg_label_def(cg, epi_label);
  for (size_t s = 0u; s < p->n_saved; s++) {
    x_mov_rm(cg, p->saved[s], RBP, -(int32_t)(8u * (s + 1u)));
  }
  x_mov_rr(cg, RSP, RBP);
  x_pop(cg, RBP);
  x_ret(cg);
}

static void cg_build_ssa_vars(Cg *cg, const LangIrModule *mod,
                              const LangIrFunction *fn, const SsaFnPlan *plan,
                              uint32_t decl_line, DwarfVarInfo **out_params,
                              size_t *out_nparams, DwarfVarInfo **out_locals,
                              size_t *out_nlocals) {
  *out_params = NULL;
  *out_nparams = 0u;
  *out_locals = NULL;
  *out_nlocals = 0u;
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
        vars[k].loc = dwarf_loc_fbreg(
            -(int64_t)(plan->debug_base + 8u * (k + 1u)) - (int64_t)16u);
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
      vars[j].decl_line = fn_local_decl_line(fn, (uint32_t)idx, decl_line);
      vars[j].loc = dwarf_loc_fbreg(
          -(int64_t)(plan->debug_base + 8u * (idx + 1u)) - (int64_t)16u);
    }
    *out_locals = vars;
    *out_nlocals = nl;
  }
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
   * tree compact while preserving parent/child range containment and
   * matching the direct AArch64 scope layout. */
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

static uint32_t x64_dwarf_reg(Reg r) {
  switch (r) {
  case RAX: return 0u;
  case RDX: return 1u;
  case RCX: return 2u;
  case RBX: return 3u;
  case RSI: return 4u;
  case RDI: return 5u;
  case RBP: return 6u;
  case RSP: return 7u;
  default: return (uint32_t)r;
  }
}

static void emit_function(Cg *cg, const LangIrModule *mod, size_t fi) {
  const LangIrFunction *fn = &mod->funcs[fi];
  uint32_t decl_line = fn_decl_line(fn);
  size_t start_off = cg->code.len;
  SsaFnPlan plan;
  memset(&plan, 0, sizeof(plan));
  SsaPlanResult sr;
  if (vec_function_has_loop_full(mod, fn, cg->use_avx2, cg->use_avx2, 4u)) {
    /* The safe vector loop fast path lives in the linear stack lowering. */
    sr = SSA_PLAN_UNSUPPORTED;
  } else {
    sr = ssa_plan_prepare(mod, fi, &plan, cg->issues);
  }
  if (sr == SSA_PLAN_OK) {
    emit_function_ssa(cg, mod, fi, &plan);
    cg_end_debug_sequence(cg);
    DwarfVarInfo *params = NULL;
    DwarfVarInfo *locals = NULL;
    size_t n_params = 0u, n_locals = 0u;
    if (!cg->failed) {
      cg_build_ssa_vars(cg, mod, fn, &plan, decl_line, &params, &n_params,
                        &locals, &n_locals);
    }
    if (!cg->failed) {
      DwarfLexBlock *blocks = NULL;
      size_t n_blocks = 0u;
      uint32_t *saved = NULL;
      size_t n_saved = 0u;
      if (build_lex_blocks(fn, locals, n_locals, start_off, cg->code.len,
                           plan.local_low, plan.local_high, &blocks,
                           &n_blocks) != 0) {
        cg_fail(cg, "out of memory recording debug lexical blocks");
      }
      if (!cg->failed && plan.n_saved > 0u) {
        saved = (uint32_t *)calloc(plan.n_saved, sizeof(uint32_t));
        if (saved == NULL) {
          cg_fail(cg, "out of memory recording debug saved registers");
        } else {
          for (size_t r = 0u; r < plan.n_saved; r++) {
            saved[r] = x64_dwarf_reg(plan.saved[r]);
          }
          n_saved = plan.n_saved;
        }
      }
      size_t body_off = plan.body_off >= start_off &&
                                plan.body_off <= cg->code.len
                            ? plan.body_off
                            : start_off;
      if (!cg->failed) {
        cg_add_dfunc(cg, fn->name, start_off, cg->code.len, decl_line,
                     body_off, 0u, dwarf_type_for_ir(cg, mod, fn->ret_type),
                     params, n_params, locals, n_locals, blocks, n_blocks,
                     saved, n_saved);
      }
      free_lex_blocks(blocks, n_blocks);
      free(saved);
    }
    free(params);
    free(locals);
    ssa_plan_free(&plan);
    return;
  }
  if (sr == SSA_PLAN_ERROR) {
    if (!cg->failed) {
      cg_fail(cg, "malformed IR rejected by SSA lowering");
    }
    return;
  }
  /* Fallback to the stack-slot lowering only for valid IR shapes that SSA
   * cannot represent (currently empty bodies and entry-block loop headers).
   * The fallback analyzer validates stack depth/types and fails closed. */
  size_t *local_low = NULL;
  size_t *local_high = NULL;
  emit_function_stack(cg, mod, fi, &local_low, &local_high);
  cg_end_debug_sequence(cg);
  if (!cg->failed) {
    DwarfVarInfo *params = NULL;
    DwarfVarInfo *locals = NULL;
    size_t n_params = 0u, n_locals = 0u;
    cg_build_stack_vars(cg, mod, fn, decl_line, &params, &n_params, &locals,
                        &n_locals);
    if (!cg->failed) {
      DwarfLexBlock *blocks = NULL;
      size_t n_blocks = 0u;
      if (build_lex_blocks(fn, locals, n_locals, start_off, cg->code.len,
                           local_low, local_high, &blocks, &n_blocks) != 0) {
        cg_fail(cg, "out of memory recording debug lexical blocks");
      }
      if (!cg->failed) {
        cg_add_dfunc(cg, fn->name, start_off, cg->code.len, decl_line,
                     start_off, 0u, dwarf_type_for_ir(cg, mod, fn->ret_type),
                     params, n_params, locals, n_locals, blocks, n_blocks,
                     NULL, 0u);
      }
      free_lex_blocks(blocks, n_blocks);
    }
    free(params);
    free(locals);
  }
  free(local_low);
  free(local_high);
}

static void emit_rt_alloc(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_alloc", 0, 1);
  /* Reject sizes whose 8-byte rounding would wrap (rdi > SIZE_MAX - 7). */
  x_alu_imm(cg, ALU_CMP, 1, RDI, -8);
  x_jcc_label(cg, CC_A, cg->lbl_trap_oom);
  x_mov_rr(cg, RAX, RDI);
  x_alu_imm(cg, ALU_ADD, 1, RAX, 7);
  x_alu_imm(cg, ALU_AND, 1, RAX, -8);
  x_lea_rip(cg, RCX, cg->ds_heap_cur, 0);
  x_mov_rm(cg, RDX, RCX, 0);
  x_test_rr(cg, 1, RDX, RDX);
  size_t slow = cg_label_new(cg);
  x_jcc_label(cg, CC_E, slow);
  x_mov_rr(cg, RSI, RDX);
  x_alu_rr(cg, ALU_ADD, 1, RSI, RAX);
  /* Guard heap_cur + size overflow before the bump-pointer range test. */
  x_alu_rr(cg, ALU_CMP, 1, RSI, RDX);
  x_jcc_label(cg, CC_B, cg->lbl_trap_oom);
  x_lea_rip(cg, R9, cg->ds_heap_end, 0);
  x_mov_rm(cg, R10, R9, 0);
  x_alu_rr(cg, ALU_CMP, 1, RSI, R10);
  x_jcc_label(cg, CC_A, slow);
  x_mov_mr(cg, RCX, 0, RSI);
  x_mov_rr(cg, RAX, RDX);
  x_ret(cg);
  cg_label_def(cg, slow);
  x_mov_rr(cg, RSI, RAX);
  x_alu_imm(cg, ALU_CMP, 1, RSI, 0x100000);
  size_t mmap_lbl = cg_label_new(cg);
  x_jcc_label(cg, CC_AE, mmap_lbl);
  x_mov_imm32(cg, RSI, 0x100000u);
  cg_label_def(cg, mmap_lbl);
  x_push(cg, RAX); /* aligned allocation size */
  x_push(cg, RSI); /* mmap length */
  x_alu_rr(cg, ALU_XOR, 0, RDI, RDI);
  x_mov_imm32(cg, RDX, 3u);
  x_mov_imm32(cg, R10, 0x22u);
  x_mov_imm64(cg, R8, 0xffffffffffffffffULL);
  x_alu_rr(cg, ALU_XOR, 0, R9, R9);
  x_mov_imm32(cg, RAX, 9u);
  x_syscall(cg);
  /* Linux returns -errno in [-4095, -1]; treat that whole unsigned range as
   * an allocation failure and trap with the out-of-memory diagnostic. */
  x_alu_imm(cg, ALU_CMP, 1, RAX, -4095);
  x_jcc_label(cg, CC_AE, cg->lbl_trap_oom);
  x_pop(cg, RCX); /* mmap length */
  x_pop(cg, RDX); /* aligned allocation size */
  x_mov_rr(cg, RSI, RAX);
  x_alu_rr(cg, ALU_ADD, 1, RSI, RDX);
  x_lea_rip(cg, RDX, cg->ds_heap_cur, 0);
  x_mov_mr(cg, RDX, 0, RSI);
  x_mov_rr(cg, RSI, RAX);
  x_alu_rr(cg, ALU_ADD, 1, RSI, RCX);
  x_lea_rip(cg, RDX, cg->ds_heap_end, 0);
  x_mov_mr(cg, RDX, 0, RSI);
  x_ret(cg);
}

static void emit_rt_print_u64(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_print_u64", 0, 1);
  x_alu_imm(cg, ALU_SUB, 1, RSP, 40);
  x_mov_rr(cg, RAX, RDI);
  x_lea(cg, RSI, RSP, 40);
  x_mov_imm32(cg, RCX, 10u);
  size_t loop = cg_label_new(cg);
  cg_label_def(cg, loop);
  x_alu_rr(cg, ALU_XOR, 0, RDX, RDX);
  x_div_rr(cg, 1, 0, RCX);
  x_alu_imm(cg, ALU_ADD, 1, RDX, 48);
  x_alu_imm(cg, ALU_SUB, 1, RSI, 1);
  x_mov_mr8(cg, RSI, 0, RDX);
  x_test_rr(cg, 1, RAX, RAX);
  x_jcc_label(cg, CC_NE, loop);
  x_lea(cg, RDX, RSP, 40);
  x_alu_rr(cg, ALU_SUB, 1, RDX, RSI);
  x_mov_imm32(cg, RDI, 1u);
  x_mov_imm32(cg, RAX, 1u);
  x_syscall(cg);
  x_alu_imm(cg, ALU_ADD, 1, RSP, 40);
  x_ret(cg);
}

static void emit_rt_print_i64(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_print_i64", 0, 1);
  x_test_rr(cg, 1, RDI, RDI);
  size_t pos = cg_label_new(cg);
  x_jcc_label(cg, CC_NS, pos);
  x_push(cg, RDI);
  x_lea_rip(cg, RSI, cg->ds_minus, 0);
  x_mov_imm32(cg, RDX, 1u);
  x_mov_imm32(cg, RDI, 1u);
  x_mov_imm32(cg, RAX, 1u);
  x_syscall(cg);
  x_pop(cg, RDI);
  x_unary(cg, 3, 1, RDI, "neg");
  /* Tail-jump so the callee sees the SysV entry alignment (rsp%16 == 8). */
  x_jmp_name(cg, "__lang_rt_print_u64");
  cg_label_def(cg, pos);
  x_jmp_name(cg, "__lang_rt_print_u64");
}

static void emit_rt_print_u32(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_print_u32", 0, 1);
  x_mov_rr32(cg, RDI, RDI);
  x_call_name(cg, "__lang_rt_print_u64");
  x_ret(cg);
}

static void emit_rt_print_i32(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_print_i32", 0, 1);
  x_movsxd(cg, RDI, RDI);
  x_jmp_name(cg, "__lang_rt_print_i64");
}

static void emit_rt_print_bool(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_print_bool", 0, 1);
  x_test_rr(cg, 1, RDI, RDI);
  size_t is_false = cg_label_new(cg);
  size_t do_write = cg_label_new(cg);
  x_jcc_label(cg, CC_E, is_false);
  x_lea_rip(cg, RSI, cg->ds_true, 0);
  x_mov_imm32(cg, RDX, (uint32_t)cg->len_true);
  x_jmp_label(cg, do_write);
  cg_label_def(cg, is_false);
  x_lea_rip(cg, RSI, cg->ds_false, 0);
  x_mov_imm32(cg, RDX, (uint32_t)cg->len_false);
  cg_label_def(cg, do_write);
  x_mov_imm32(cg, RDI, 1u);
  x_mov_imm32(cg, RAX, 1u);
  x_syscall(cg);
  x_ret(cg);
}

static void emit_rt_str_eq(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_str_eq", 0, 2);
  size_t ret0 = cg_label_new(cg);
  size_t ret1 = cg_label_new(cg);
  size_t qloop = cg_label_new(cg);
  size_t bloop = cg_label_new(cg);
  x_mov_rm(cg, R10, RDI, 8);
  x_mov_rm(cg, R11, RSI, 8);
  x_alu_rr(cg, ALU_CMP, 1, R10, R11);
  x_jcc_label(cg, CC_NE, ret0);
  x_mov_rm(cg, R8, RDI, 0);
  x_mov_rm(cg, R9, RSI, 0);
  x_test_rr(cg, 1, R10, R10);
  x_jcc_label(cg, CC_E, ret1);
  cg_label_def(cg, qloop);
  x_alu_imm(cg, ALU_CMP, 1, R10, 8);
  x_jcc_label(cg, CC_B, bloop);
  x_mov_rm(cg, RAX, R8, 0);
  x_mov_rm(cg, R11, R9, 0);
  x_alu_rr(cg, ALU_CMP, 1, RAX, R11);
  x_jcc_label(cg, CC_NE, ret0);
  x_alu_imm(cg, ALU_ADD, 1, R8, 8);
  x_alu_imm(cg, ALU_ADD, 1, R9, 8);
  x_alu_imm(cg, ALU_SUB, 1, R10, 8);
  x_jmp_label(cg, qloop);
  cg_label_def(cg, bloop);
  x_test_rr(cg, 1, R10, R10);
  x_jcc_label(cg, CC_E, ret1);
  x_movzx_rm8(cg, RAX, R8, 0);
  x_movzx_rm8(cg, R11, R9, 0);
  x_alu_rr(cg, ALU_CMP, 0, RAX, R11);
  x_jcc_label(cg, CC_NE, ret0);
  x_alu_imm(cg, ALU_ADD, 1, R8, 1);
  x_alu_imm(cg, ALU_ADD, 1, R9, 1);
  x_alu_imm(cg, ALU_SUB, 1, R10, 1);
  x_test_rr(cg, 1, R10, R10);
  x_jcc_label(cg, CC_NE, bloop);
  cg_label_def(cg, ret1);
  x_mov_imm32(cg, RAX, 1u);
  x_ret(cg);
  cg_label_def(cg, ret0);
  x_alu_rr(cg, ALU_XOR, 0, RAX, RAX);
  x_ret(cg);
}

static void emit_rt_str_cmp(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_str_cmp", 0, 2);
  size_t min_ok = cg_label_new(cg);
  size_t qloop = cg_label_new(cg);
  size_t bloop = cg_label_new(cg);
  size_t tail = cg_label_new(cg);
  size_t less = cg_label_new(cg);
  size_t greater = cg_label_new(cg);
  size_t done = cg_label_new(cg);
  x_mov_rm(cg, R10, RDI, 8); /* len a */
  x_mov_rm(cg, R11, RSI, 8); /* len b */
  x_mov_rm(cg, R8, RDI, 0);  /* data a */
  x_mov_rm(cg, R9, RSI, 0);  /* data b */
  x_mov_rr(cg, RCX, R10);
  x_alu_rr(cg, ALU_CMP, 1, RCX, R11);
  x_jcc_label(cg, CC_BE, min_ok);
  x_mov_rr(cg, RCX, R11);
  cg_label_def(cg, min_ok);
  x_test_rr(cg, 1, RCX, RCX);
  x_jcc_label(cg, CC_E, tail);
  cg_label_def(cg, qloop);
  x_alu_imm(cg, ALU_CMP, 1, RCX, 8);
  x_jcc_label(cg, CC_B, bloop);
  x_mov_rm(cg, RAX, R8, 0);
  x_mov_rm(cg, RDX, R9, 0);
  x_alu_rr(cg, ALU_CMP, 1, RAX, RDX);
  x_jcc_label(cg, CC_NE, bloop);
  x_alu_imm(cg, ALU_ADD, 1, R8, 8);
  x_alu_imm(cg, ALU_ADD, 1, R9, 8);
  x_alu_imm(cg, ALU_SUB, 1, RCX, 8);
  x_jmp_label(cg, qloop);
  cg_label_def(cg, bloop);
  x_test_rr(cg, 1, RCX, RCX);
  x_jcc_label(cg, CC_E, tail);
  x_movzx_rm8(cg, RAX, R8, 0);
  x_movzx_rm8(cg, RDX, R9, 0);
  x_alu_rr(cg, ALU_CMP, 0, RAX, RDX);
  x_jcc_label(cg, CC_B, less);
  x_jcc_label(cg, CC_A, greater);
  x_alu_imm(cg, ALU_ADD, 1, R8, 1);
  x_alu_imm(cg, ALU_ADD, 1, R9, 1);
  x_alu_imm(cg, ALU_SUB, 1, RCX, 1);
  x_jmp_label(cg, bloop);
  cg_label_def(cg, tail);
  x_alu_rr(cg, ALU_CMP, 1, R10, R11);
  x_jcc_label(cg, CC_B, less);
  x_jcc_label(cg, CC_A, greater);
  x_alu_rr(cg, ALU_XOR, 0, RAX, RAX);
  x_jmp_label(cg, done);
  cg_label_def(cg, less);
  x_mov_imm64(cg, RAX, 0xffffffffffffffffULL);
  x_jmp_label(cg, done);
  cg_label_def(cg, greater);
  x_mov_imm32(cg, RAX, 1u);
  cg_label_def(cg, done);
  x_ret(cg);
}

static void emit_rt_str_concat(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_rt_str_concat", 0, 1);
  x_push(cg, RBP);
  x_mov_rr(cg, RBP, RSP);
  x_alu_imm(cg, ALU_SUB, 1, RSP, 32);
  x_mov_mr(cg, RBP, -8, RDI);
  x_mov_mr(cg, RBP, -16, RSI);
  x_mov_rm(cg, RAX, RDI, 8);
  x_mov_rm(cg, RCX, RSI, 8);
  x_mov_rr(cg, RDX, RAX);
  x_alu_rr(cg, ALU_ADD, 1, RDX, RCX);
  x_mov_mr(cg, RBP, -24, RDX);
  x_mov_rr(cg, RDI, RDX);
  x_alu_imm(cg, ALU_ADD, 1, RDI, 7);
  x_alu_imm(cg, ALU_AND, 1, RDI, -8);
  x_alu_imm(cg, ALU_ADD, 1, RDI, 16);
  x_call_name(cg, "__lang_rt_alloc");
  x_mov_mr(cg, RBP, -32, RAX);
  x_mov_rr(cg, RCX, RAX);
  x_alu_imm(cg, ALU_ADD, 1, RCX, 16);
  x_mov_mr(cg, RAX, 0, RCX);
  x_mov_rm(cg, RDX, RBP, -24);
  x_mov_mr(cg, RAX, 8, RDX);
  x_mov_rm(cg, RDI, RBP, -32);
  x_alu_imm(cg, ALU_ADD, 1, RDI, 16);
  x_mov_rm(cg, R8, RBP, -8);
  x_mov_rm(cg, RSI, R8, 0);
  x_mov_rm(cg, RCX, R8, 8);
  x_rep_movsb(cg);
  x_mov_rm(cg, R8, RBP, -16);
  x_mov_rm(cg, RSI, R8, 0);
  x_mov_rm(cg, RCX, R8, 8);
  x_rep_movsb(cg);
  x_mov_rm(cg, RAX, RBP, -32);
  x_mov_rr(cg, RSP, RBP);
  x_pop(cg, RBP);
  x_ret(cg);
}

static void emit_inline_bt_cstr(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_bt_cstr", 0, 1);
  size_t ret = cg_label_new(cg);
  size_t loop = cg_label_new(cg);
  size_t have = cg_label_new(cg);
  x_test_rr(cg, 1, RSI, RSI);
  x_jcc_label(cg, CC_E, ret);
  x_mov_rr(cg, RDX, RSI);
  cg_label_def(cg, loop);
  x_movzx_rm8(cg, RAX, RDX, 0);
  x_test_rr(cg, 0, RAX, RAX);
  x_jcc_label(cg, CC_E, have);
  x_alu_imm(cg, ALU_ADD, 1, RDX, 1);
  x_jmp_label(cg, loop);
  cg_label_def(cg, have);
  x_alu_rr(cg, ALU_SUB, 1, RDX, RSI);
  x_mov_imm32(cg, RAX, 1u);
  x_syscall(cg);
  cg_label_def(cg, ret);
  x_ret(cg);
}

static void emit_inline_bt_dec(Cg *cg) {
  (void)cg_begin_code(cg, "__lang_bt_dec", 0, 1);
  size_t loop = cg_label_new(cg);
  x_push(cg, RBX);
  x_push(cg, R12);
  x_push(cg, R13);
  x_alu_imm(cg, ALU_SUB, 1, RSP, 32);
  x_mov_rr32(cg, R12, RDI);
  x_mov_rr(cg, RAX, RSI);
  x_lea(cg, R13, RSP, 32);
  x_mov_rr(cg, RBX, R13);
  x_mov_imm32(cg, RCX, 10u);
  cg_label_def(cg, loop);
  x_alu_rr(cg, ALU_XOR, 0, RDX, RDX);
  x_div_rr(cg, 1, 0, RCX);
  x_alu_imm(cg, ALU_ADD, 1, RDX, 48);
  x_alu_imm(cg, ALU_SUB, 1, RBX, 1);
  x_mov_mr8(cg, RBX, 0, RDX);
  x_test_rr(cg, 1, RAX, RAX);
  x_jcc_label(cg, CC_NE, loop);
  x_mov_rr32(cg, RDI, R12);
  x_mov_rr(cg, RSI, RBX);
  x_mov_rr(cg, RDX, R13);
  x_alu_rr(cg, ALU_SUB, 1, RDX, RBX);
  x_mov_imm32(cg, RAX, 1u);
  x_syscall(cg);
  x_alu_imm(cg, ALU_ADD, 1, RSP, 32);
  x_pop(cg, R13);
  x_pop(cg, R12);
  x_pop(cg, RBX);
  x_ret(cg);
}

static void emit_inline_frame_helpers(Cg *cg) {
  /* __lang_frame_push(rdi) */
  (void)cg_begin_code(cg, "__lang_frame_push", 0, 1);
  size_t push_ret = cg_label_new(cg);
  x_test_rr(cg, 1, RDI, RDI);
  x_jcc_label(cg, CC_E, push_ret);
  x_lea_rip(cg, RCX, cg->ds_shadow_count, 0);
  x_mov_rm(cg, RAX, RCX, 0);
  x_alu_imm(cg, ALU_CMP, 1, RAX, 256);
  x_jcc_label(cg, CC_AE, push_ret);
  x_lea_rip(cg, RDX, cg->ds_shadow_frames, 0);
  x_mov_rr(cg, R8, RAX);
  x_shift_imm(cg, SH_SHL, 1, R8, 3u);
  x_alu_rr(cg, ALU_ADD, 1, RDX, R8);
  x_mov_mr(cg, RDX, 0, RDI);
  x_alu_imm(cg, ALU_ADD, 1, RAX, 1);
  x_mov_mr(cg, RCX, 0, RAX);
  cg_label_def(cg, push_ret);
  x_ret(cg);

  /* __lang_frame_pop() */
  (void)cg_begin_code(cg, "__lang_frame_pop", 0, 1);
  size_t pop_ret = cg_label_new(cg);
  x_lea_rip(cg, RCX, cg->ds_shadow_count, 0);
  x_mov_rm(cg, RAX, RCX, 0);
  x_test_rr(cg, 1, RAX, RAX);
  x_jcc_label(cg, CC_E, pop_ret);
  x_alu_imm(cg, ALU_SUB, 1, RAX, 1);
  x_mov_mr(cg, RCX, 0, RAX);
  cg_label_def(cg, pop_ret);
  x_ret(cg);

  emit_inline_bt_cstr(cg);
  emit_inline_bt_dec(cg);

  /* __lang_bt_print(edi=fd): print shadow frames innermost-first. */
  (void)cg_begin_code(cg, "__lang_bt_print", 0, 1);
  size_t lloop = cg_label_new(cg);
  size_t ldone = cg_label_new(cg);
  size_t lno_mod = cg_label_new(cg);
  size_t lhave_func = cg_label_new(cg);
  size_t lhave_file = cg_label_new(cg);
  x_push(cg, RBP);
  x_mov_rr(cg, RBP, RSP);
  x_push(cg, RBX);
  x_push(cg, R12);
  x_push(cg, R13);
  x_push(cg, R14);
  x_push(cg, R15);
  x_alu_imm(cg, ALU_SUB, 1, RSP, 8);
  x_mov_rr32(cg, R12, RDI);
  x_lea_rip(cg, R13, cg->ds_shadow_count, 0);
  x_mov_rm(cg, RBX, R13, 0);
  x_test_rr(cg, 1, RBX, RBX);
  x_jcc_label(cg, CC_E, ldone);
  x_lea_rip(cg, R14, cg->ds_shadow_frames, 0);
  cg_label_def(cg, lloop);
  x_alu_imm(cg, ALU_SUB, 1, RBX, 1);
  x_mov_rr(cg, R15, RBX);
  x_shift_imm(cg, SH_SHL, 1, R15, 3u);
  x_alu_rr(cg, ALU_ADD, 1, R15, R14);
  x_mov_rm(cg, R15, R15, 0);
  x_mov_rr32(cg, RDI, R12);
  x_lea_rip(cg, RSI, cg->ds_bt_prefix, 0);
  x_call_name(cg, "__lang_bt_cstr");
  x_mov_rm(cg, RAX, R15, 16);
  x_test_rr(cg, 1, RAX, RAX);
  x_jcc_label(cg, CC_E, lno_mod);
  x_movzx_rm8(cg, RAX, RAX, 0);
  x_test_rr(cg, 0, RAX, RAX);
  x_jcc_label(cg, CC_E, lno_mod);
  x_mov_rr32(cg, RDI, R12);
  x_mov_rm(cg, RSI, R15, 16);
  x_call_name(cg, "__lang_bt_cstr");
  x_mov_rr32(cg, RDI, R12);
  x_lea_rip(cg, RSI, cg->ds_bt_modsep, 0);
  x_call_name(cg, "__lang_bt_cstr");
  cg_label_def(cg, lno_mod);
  x_mov_rm(cg, RSI, R15, 0);
  x_test_rr(cg, 1, RSI, RSI);
  x_jcc_label(cg, CC_NE, lhave_func);
  x_lea_rip(cg, RSI, cg->ds_bt_null, 0);
  cg_label_def(cg, lhave_func);
  x_mov_rr32(cg, RDI, R12);
  x_call_name(cg, "__lang_bt_cstr");
  x_mov_rr32(cg, RDI, R12);
  x_lea_rip(cg, RSI, cg->ds_bt_open, 0);
  x_call_name(cg, "__lang_bt_cstr");
  x_mov_rm(cg, RSI, R15, 8);
  x_test_rr(cg, 1, RSI, RSI);
  x_jcc_label(cg, CC_NE, lhave_file);
  x_lea_rip(cg, RSI, cg->ds_bt_null, 0);
  cg_label_def(cg, lhave_file);
  x_mov_rr32(cg, RDI, R12);
  x_call_name(cg, "__lang_bt_cstr");
  x_mov_rr32(cg, RDI, R12);
  x_lea_rip(cg, RSI, cg->ds_bt_colon, 0);
  x_call_name(cg, "__lang_bt_cstr");
  x_mov_rr32(cg, RDI, R12);
  x_mov_rm(cg, RSI, R15, 24);
  x_mov_rr32(cg, RSI, RSI);
  x_call_name(cg, "__lang_bt_dec");
  x_mov_rr32(cg, RDI, R12);
  x_lea_rip(cg, RSI, cg->ds_bt_colon, 0);
  x_call_name(cg, "__lang_bt_cstr");
  x_mov_rr32(cg, RDI, R12);
  x_mov_rm(cg, RSI, R15, 28);
  x_mov_rr32(cg, RSI, RSI);
  x_call_name(cg, "__lang_bt_dec");
  x_mov_rr32(cg, RDI, R12);
  x_lea_rip(cg, RSI, cg->ds_bt_close, 0);
  x_call_name(cg, "__lang_bt_cstr");
  x_test_rr(cg, 1, RBX, RBX);
  x_jcc_label(cg, CC_NE, lloop);
  cg_label_def(cg, ldone);
  x_alu_imm(cg, ALU_ADD, 1, RSP, 8);
  x_pop(cg, R15);
  x_pop(cg, R14);
  x_pop(cg, R13);
  x_pop(cg, R12);
  x_pop(cg, RBX);
  x_pop(cg, RBP);
  x_ret(cg);
}

static void emit_runtime_helpers(Cg *cg) {
  if (!cg->shared_runtime) {
    if (cg->shadow_enabled) {
      emit_inline_frame_helpers(cg);
    }
    emit_rt_alloc(cg);
    emit_rt_print_u64(cg);
    emit_rt_print_i64(cg);
    emit_rt_print_u32(cg);
    emit_rt_print_i32(cg);
    emit_rt_print_bool(cg);
    if (cg->need_str_concat) {
      emit_rt_str_concat(cg);
    }
  }
  /* Shared mode routes string equality/ordering through the runtime ABI via
   * adapter wrappers; inline mode keeps the self-contained loops. */
  if (!cg->shared_runtime) {
    if (cg->need_str_eq) {
      emit_rt_str_eq(cg);
    }
    if (cg->need_str_cmp) {
      emit_rt_str_cmp(cg);
    }
  }
}

static void emit_trap_block(Cg *cg, size_t label, int dsym, size_t len,
                            int exit_code) {
  cg_label_def(cg, label);
  x_lea_rip(cg, RSI, dsym, 0);
  x_mov_imm32(cg, RDX, (uint32_t)len);
  x_mov_imm32(cg, RDI, 2u);
  x_mov_imm32(cg, RAX, 1u);
  x_syscall(cg);
  if (cg->shadow_enabled) {
    x_mov_imm32(cg, RDI, 2u);
    x_call_name(cg, "__lang_bt_print");
  }
  x_mov_imm32(cg, RAX, 231u);
  x_mov_imm32(cg, RDI, (uint32_t)exit_code);
  x_syscall(cg);
}

static void emit_shared_fatal_block(Cg *cg, size_t label, int msg_sym) {
  cg_label_def(cg, label);
  x_lea_rip(cg, RDI, msg_sym, 0);
  x_jmp_name(cg, "lang_rt_fatal");
}

static void emit_shared_trap_block(Cg *cg, size_t label, int code_sym,
                                   int msg_sym) {
  cg_label_def(cg, label);
  x_lea_rip(cg, RDI, code_sym, 0);
  x_lea_rip(cg, RSI, msg_sym, 0);
  x_jmp_name(cg, "lang_rt_trap");
}

static void emit_traps(Cg *cg) {
  struct {
    const char *name;
    size_t label;
    int dsym;
    size_t len;
    int code;
  } traps[10] = {
      {"lang_trap_r0001", cg->lbl_trap_r0001, cg->ds_msg_r0001,
       cg->len_r0001, 101},
      {"lang_trap_r0002", cg->lbl_trap_r0002, cg->ds_msg_r0002,
       cg->len_r0002, 101},
      {"lang_trap_cast", cg->lbl_trap_cast, cg->ds_msg_cast_range,
       cg->len_cast_range, 101},
      {"lang_trap_r0003", cg->lbl_trap_r0003, cg->ds_msg_r0003,
       cg->len_r0003, 101},
      {"lang_trap_assert", cg->lbl_trap_assert, cg->ds_msg_assert,
       cg->len_assert, 1},
      {"lang_trap_contract", cg->lbl_trap_contract, cg->ds_msg_contract,
       cg->len_contract, 101},
      {"lang_trap_oom", cg->lbl_trap_oom, cg->ds_msg_oom, cg->len_oom, 1},
      {"lang_trap_null", cg->lbl_trap_null, cg->ds_msg_null, cg->len_null, 101},
      {"lang_trap_dangling_view", cg->lbl_trap_dangling_view,
       cg->ds_msg_dangling_view, cg->len_dangling_view, 101},
      {"lang_trap_readonly_view", cg->lbl_trap_readonly_view,
       cg->ds_msg_readonly_view, cg->len_readonly_view, 101},
  };
  size_t n_traps = cg->emit_view_traps ? 10u : 8u;
  for (size_t i = 0; i < n_traps; i++) {
    cg_code_seg_add(cg, traps[i].name, -1);
    if (!cg->shared_runtime) {
      emit_trap_block(cg, traps[i].label, traps[i].dsym, traps[i].len,
                      traps[i].code);
      continue;
    }
    /* Shared runtime traps/asserts: route each trap block to the matching
     * ABI entry point (R0001/R0002/R0003, assertion/OOM fatal, and generic
     * lang_rt_trap for the ABI-unspecified cast/contract diagnostics). */
    if (traps[i].label == cg->lbl_trap_r0001) {
      cg_label_def(cg, traps[i].label);
      x_jmp_name(cg, "lang_rt_trap_bounds");
    } else if (traps[i].label == cg->lbl_trap_r0002) {
      cg_label_def(cg, traps[i].label);
      x_jmp_name(cg, "lang_rt_trap_overflow");
    } else if (traps[i].label == cg->lbl_trap_r0003) {
      cg_label_def(cg, traps[i].label);
      x_jmp_name(cg, "lang_rt_trap_divzero");
    } else if (traps[i].label == cg->lbl_trap_assert) {
      emit_shared_fatal_block(cg, traps[i].label, traps[i].dsym);
    } else if (traps[i].label == cg->lbl_trap_oom) {
      emit_shared_fatal_block(cg, traps[i].label, traps[i].dsym);
    } else if (traps[i].label == cg->lbl_trap_cast) {
      emit_shared_trap_block(cg, traps[i].label, cg->ds_code_r0002,
                             traps[i].dsym);
    } else if (traps[i].label == cg->lbl_trap_null) {
      emit_shared_trap_block(cg, traps[i].label, cg->ds_code_r0005,
                             traps[i].dsym);
    } else if (traps[i].label == cg->lbl_trap_dangling_view) {
      emit_shared_trap_block(cg, traps[i].label, cg->ds_code_r0006,
                             traps[i].dsym);
    } else if (traps[i].label == cg->lbl_trap_readonly_view) {
      emit_shared_trap_block(cg, traps[i].label, cg->ds_code_r0007,
                             traps[i].dsym);
    } else {
      emit_shared_trap_block(cg, traps[i].label, cg->ds_code_r0004,
                             traps[i].dsym);
    }
  }
}

static void emit_start(Cg *cg, const LangIrModule *mod, size_t main_idx) {
  (void)cg_begin_code(cg, "_start", 1, 1);
  x_alu_rr(cg, ALU_XOR, 0, RBP, RBP);
  x_alu_imm(cg, ALU_AND, 1, RSP, -16);
  if (mod->has_init) {
    char init_name[160];
    fn_symbol_name(mod, mod->init_func, init_name, sizeof(init_name));
    x_call_name(cg, init_name);
  }
  char main_name[160];
  fn_symbol_name(mod, main_idx, main_name, sizeof(main_name));
  x_call_name(cg, main_name);
  if (mod->funcs[main_idx].ret_type == LIR_T_VOID) {
    x_alu_rr(cg, ALU_XOR, 0, RDI, RDI);
  } else {
    x_mov_rr32(cg, RDI, RAX);
  }
  x_mov_imm32(cg, RAX, 231u);
  x_syscall(cg);
}

/* ---------------------------------------------------------------------- */
/* Driver: build one code/data image from a module                        */
/* ---------------------------------------------------------------------- */

static void cg_free(Cg *cg) {
  buf_free(&cg->code);
  buf_free(&cg->text);
  for (int i = 0; i < SEC_COUNT; i++) {
    buf_free(&cg->secs[i]);
  }
  for (size_t i = 0; i < cg->n_dsyms; i++) {
    free(cg->dsyms[i].name);
  }
  free(cg->dsyms);
  free(cg->drelocs);
  for (size_t i = 0; i < cg->n_csyms; i++) {
    free(cg->csyms[i].name);
  }
  free(cg->csyms);
  for (size_t i = 0; i < cg->n_dfuncs; i++) {
    free(cg->dfuncs[i].name);
    free(cg->dfuncs[i].params);
    free(cg->dfuncs[i].locals);
    free_lex_blocks(cg->dfuncs[i].blocks, cg->dfuncs[i].n_blocks);
    free(cg->dfuncs[i].saved_regs);
  }
  free(cg->dfuncs);
  for (size_t i = 0; i < cg->n_csegs; i++) {
    free(cg->csegs[i].name);
    free(cg->csegs[i].secname);
  }
  free(cg->csegs);
  free(cg->fixups);
  free(cg->label_off);
  free(cg->str_data);
  free(cg->str_desc);
  free(cg->global_sym);
  free(cg->dline_rows);
  free(cg->dline_ends);
  free(cg->frame_desc);
  free(cg->shadow_fn);
  if (cg->type_pool != NULL && dwarf_type_pool_free != NULL) {
    dwarf_type_pool_free(cg->type_pool);
  }
  free(cg->type_map);
  memset(cg, 0, sizeof(*cg));
}

static size_t align_up(size_t v, size_t a) {
  if (a == 0) {
    return v;
  }
  size_t rem = v % a;
  return rem == 0 ? v : v + (a - rem);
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

/* Build code/data for `mod`.  `need_main` requires a non-extern main and
 * `emit_startup` emits the strong `_start` entry sequence (which also
 * requires main).  Objects pass 0/0 so library modules without main are
 * accepted and no startup symbol is injected by default.  `shared_runtime`
 * suppresses the inline alloc/print/string helpers whose ABI is provided by
 * the linked shared librt adapter object. */
/* Build the runtime backtrace metadata table (`__lang_bt_meta`) from the
 * recorded source functions: symbol ranges, names/locations and the same
 * DWARF CFI instruction streams as .eh_frame.  Entry starts are code-symbol
 * relocations so object/PIE/shared links resolve them correctly. */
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
    fi[i].frame_size = 0u;
    fi[i].saved_regs = df->saved_regs;
    fi[i].n_saved = df->n_saved;
  }
  char rel_buf[512];
  const char *src = cg_debug_source_name(cg, rel_buf, sizeof(rel_buf));
  DwarfInfoModule dm;
  memset(&dm, 0, sizeof(dm));
  dm.arch = DWARF_ARCH_X86_64;
  dm.source_name = src;
  dm.comp_dir = ".";
  dm.text_low = 0u;
  dm.text_high = (uint64_t)cg->code.len;
  dm.funcs = fi;
  dm.n_funcs = nf;
  DwarfBtMeta bt;
  memset(&bt, 0, sizeof(bt));
  int rc = dwarf_bt_meta_build(&dm, &bt);
  free(fi);
  if (rc != 0 || bt.len > UINT32_MAX) {
    if (dwarf_bt_meta_free != NULL) {
      dwarf_bt_meta_free(&bt);
    }
    cg_fail(cg, "failed to build backtrace metadata");
    return 1;
  }
  int ds = cg_data_alloc(cg, SEC_DATA, bt.len, 8u, "__lang_bt_meta");
  if (ds < 0 || cg->failed) {
    if (dwarf_bt_meta_free != NULL) dwarf_bt_meta_free(&bt);
    return 1;
  }
  cg->dsyms[ds].global = 1;
  size_t base_off = cg->dsyms[ds].off;
  cg_data_put(cg, SEC_DATA, base_off, bt.data, bt.len);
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
    cg_add_dreloc_code(cg, SEC_DATA, base_off + bt.reloc_offsets[i], csym,
                       0);
  }
  if (dwarf_bt_meta_free != NULL) {
    dwarf_bt_meta_free(&bt);
  }
  return 0;
meta_fail:
  if (dwarf_bt_meta_free != NULL) {
    dwarf_bt_meta_free(&bt);
  }
  return 1;
}

static int cg_build(const LangIrModule *mod, LangIrIssueList *issues,
                    Cg *cg, int need_main, int emit_startup,
                    int shared_runtime, int size_mode) {
  memset(cg, 0, sizeof(*cg));
  cg->issues = issues;
  cg->shared_runtime = shared_runtime;
  cg->size_mode = size_mode;
  if (x64_select_vector_isa(cg) != 0) {
    return 1;
  }
  int main_idx = cg_find_main(mod);
  if ((need_main || emit_startup) && main_idx < 0) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "cannot emit direct x64: missing main "
                            "function");
    return 1;
  }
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
  emit_runtime_helpers(cg);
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

static void cg_compute_sec_bases(Cg *cg) {
  cg->sec_base[SEC_RODATA] = 0u;
  cg->sec_base[SEC_DATA] = align_up(cg->secs[SEC_RODATA].len, 8u);
  cg->sec_base[SEC_BSS] =
      align_up(cg->sec_base[SEC_DATA] + cg->secs[SEC_DATA].len, 8u);
}

/* Resolve code-relative and RIP-relative fixups.  For objects (for_exec=0)
 * only code-local references are patched; data references stay zero and are
 * emitted as relocations. */
static int cg_resolve_code(Cg *cg, int for_exec, size_t code_file_off,
                           size_t data_file_off) {
  for (size_t i = 0; i < cg->n_fixups; i++) {
    const Fixup *f = &cg->fixups[i];
    if (f->kind == FIX_LABEL) {
      if (f->id < 0 || (size_t)f->id >= cg->n_labels ||
          cg->label_off[f->id] == SIZE_MAX) {
        cg_fail(cg, "unresolved internal label");
        return 1;
      }
      int64_t disp = (int64_t)cg->label_off[f->id] -
                     ((int64_t)f->off + 4) + f->addend;
      if (disp < INT32_MIN || disp > INT32_MAX) {
        cg_fail(cg, "branch out of range");
        return 1;
      }
      buf_patch32(&cg->code, f->off, (uint32_t)(int32_t)disp);
    } else if (f->kind == FIX_CSYM) {
      if (f->id < 0 || (size_t)f->id >= cg->n_csyms) {
        cg_fail(cg, "invalid code symbol fixup");
        return 1;
      }
      const CodeSym *cs = &cg->csyms[f->id];
      if (!cs->defined) {
        if (for_exec) {
          cg_fail(cg, "unresolved external function in executable");
          return 1;
        }
        continue; /* object: leave zero for relocation */
      }
      int64_t disp =
          (int64_t)cs->off - ((int64_t)f->off + 4) + f->addend;
      if (disp < INT32_MIN || disp > INT32_MAX) {
        cg_fail(cg, "call out of range");
        return 1;
      }
      buf_patch32(&cg->code, f->off, (uint32_t)(int32_t)disp);
    } else if (f->kind == FIX_RIP_DSYM) {
      if (!for_exec) {
        continue; /* object: leave zero for relocation */
      }
      if (f->id < 0 || (size_t)f->id >= cg->n_dsyms) {
        cg_fail(cg, "invalid data fixup");
        return 1;
      }
      const DataSym *ds = &cg->dsyms[f->id];
      int64_t target = (int64_t)data_file_off +
                       (int64_t)cg->sec_base[ds->sec] + (int64_t)ds->off +
                       f->addend;
      int64_t next_ip = (int64_t)code_file_off + (int64_t)f->off + 4;
      int64_t disp = target - next_ip;
      if (disp < INT32_MIN || disp > INT32_MAX) {
        cg_fail(cg, "RIP-relative data reference out of range");
        return 1;
      }
      buf_patch32(&cg->code, f->off, (uint32_t)(int32_t)disp);
    }
  }
  return 0;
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

static size_t asm_next_reloc(const Cg *cg, int sec, size_t from,
                              size_t to) {
  size_t best = SIZE_MAX;
  for (size_t ri = 0; ri < cg->n_drelocs; ri++) {
    const DataReloc *dr = &cg->drelocs[ri];
    if (dr->sec != sec || dr->off < from || dr->off >= to) {
      continue;
    }
    if (best == SIZE_MAX || dr->off < best) {
      best = dr->off;
    }
  }
  return best;
}

/* Emit [from, to) as raw bytes/zero-quad relocations, splitting at every
 * relocation offset (not only chunk-aligned symbol starts). */
static void asm_emit_data_range(Cg *cg, FILE *out, int sec, size_t from,
                                size_t to) {
  size_t at = from;
  size_t section_len = cg->secs[sec].len;
  while (at < to) {
    size_t rel = asm_next_reloc(cg, sec, at, to);
    if (rel == at) {
      if (at + 8u > to || at + 8u > section_len) {
        cg_fail(cg, "data relocation out of range in assembly output");
        return;
      }
      size_t reloc_idx = SIZE_MAX;
      for (size_t ri = 0; ri < cg->n_drelocs; ri++) {
        const DataReloc *dr = &cg->drelocs[ri];
        if (dr->sec == sec && dr->off == at) {
          reloc_idx = ri;
          break;
        }
      }
      if (reloc_idx == SIZE_MAX) {
        cg_fail(cg, "internal data relocation lookup failed");
        return;
      }
      const DataReloc *dr = &cg->drelocs[reloc_idx];
      const char *tname = NULL;
      if (dr->target_code) {
        if (dr->target < 0 || (size_t)dr->target >= cg->n_csyms) {
          cg_fail(cg, "data relocation target out of range");
          return;
        }
        tname = cg->csyms[dr->target].name;
      } else {
        if (dr->target < 0 || (size_t)dr->target >= cg->n_dsyms) {
          cg_fail(cg, "data relocation target out of range");
          return;
        }
        tname = cg->dsyms[dr->target].name;
      }
      if (dr->addend != 0) {
        fprintf(out, "\t.quad %s%+lld\n", tname,
                (long long)dr->addend);
      } else {
        fprintf(out, "\t.quad %s\n", tname);
      }
      at += 8u;
      continue;
    }
    size_t stop = (rel != SIZE_MAX && rel < to) ? rel : to;
    size_t chunk = stop - at;
    if (chunk > 16u) {
      chunk = 16u;
    }
    asm_emit_bytes(out, cg->secs[sec].data + at, chunk);
    at += chunk;
  }
}

static void asm_emit_data_section(Cg *cg, FILE *out, int sec,
                                  const char *secname) {
  fprintf(out, "\t.section %s\n", secname);
  size_t section_len = cg->secs[sec].len;
  size_t cursor = 0;
  for (size_t si = 0; si < cg->n_dsyms; si++) {
    const DataSym *ds = &cg->dsyms[si];
    if (ds->sec != sec) {
      continue;
    }
    if (ds->off > cursor) {
      if (sec == SEC_BSS) {
        fprintf(out, "\t.zero %zu\n", ds->off - cursor);
      } else {
        asm_emit_data_range(cg, out, sec, cursor, ds->off);
        if (cg->failed) {
          return;
        }
      }
      cursor = ds->off;
    }
    fprintf(out, "%s:\n", ds->name);
    if (sec == SEC_BSS) {
      if (ds->size > 0) {
        fprintf(out, "\t.zero %zu\n", ds->size);
      }
      cursor = ds->off + ds->size;
      continue;
    }
    asm_emit_data_range(cg, out, sec, ds->off, ds->off + ds->size);
    if (cg->failed) {
      return;
    }
    cursor = ds->off + ds->size;
  }
  if (cursor < section_len) {
    if (sec == SEC_BSS) {
      fprintf(out, "\t.zero %zu\n", section_len - cursor);
    } else {
      asm_emit_data_range(cg, out, sec, cursor, section_len);
    }
  }
}

static int cg_write_asm(Cg *cg, FILE *out) {
  fputs("\t.text\n", out);
  if (cg->text.len > 0) {
    (void)fwrite(cg->text.data, 1, cg->text.len, out);
  }
  asm_emit_data_section(cg, out, SEC_RODATA, ".rodata");
  asm_emit_data_section(cg, out, SEC_DATA, ".data");
  asm_emit_data_section(cg, out, SEC_BSS, ".bss");
  fputs("\t.section .note.GNU-stack,\"\",@progbits\n", out);
  if (cg->failed) {
    if (cg->issues != NULL) {
      (void)lang_ir_issue_add(cg->issues, "E0000", NULL, SIZE_MAX,
                              "direct x64 backend: failed to emit assembly");
    }
    return 1;
  }
  return ferror(out) ? 1 : 0;
}

/* ---------------------------------------------------------------------- */
/* ELF64 relocatable object writer                                        */
/* ---------------------------------------------------------------------- */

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

enum {
  O_NULL = 0,
  O_TEXT,
  O_RODATA,
  O_DATA,
  O_BSS,
  O_RELA_TEXT,
  O_RELA_DATA,
  O_SYMTAB,
  O_STRTAB,
  O_SHSTRTAB,
  O_NOTE,
  O_DEBUG_LINE,
  O_DEBUG_INFO,
  O_DEBUG_ABBREV,
  O_DEBUG_STR,
  O_EH_FRAME,
  O_SECCOUNT
};

typedef struct ObjSymEntry {
  uint32_t name;
  uint8_t info;
  uint8_t other;
  uint16_t shndx;
  uint64_t value;
  uint64_t size;
} ObjSymEntry;

typedef struct ObjSyms {
  ObjSymEntry *v;
  size_t n;
  size_t cap;
  Buf str;
} ObjSyms;

static uint32_t strtab_add(Buf *str, const char *s) {
  uint32_t off = (uint32_t)str->len;
  if (s == NULL) {
    return 0;
  }
  if (buf_append(str, s, strlen(s) + 1u) != 0) {
    return 0;
  }
  return off;
}

static int objsyms_add(ObjSyms *st, uint32_t name, uint8_t bind,
                       uint8_t type, uint16_t shndx, uint64_t value,
                       uint64_t size) {
  if (st->n == st->cap) {
    size_t nc = st->cap == 0 ? 32u : st->cap * 2u;
    ObjSymEntry *grown =
        (ObjSymEntry *)realloc(st->v, nc * sizeof(ObjSymEntry));
    if (grown == NULL) {
      return -1;
    }
    st->v = grown;
    st->cap = nc;
  }
  ObjSymEntry *e = &st->v[st->n];
  e->name = name;
  e->info = (uint8_t)(((unsigned)bind << 4) | ((unsigned)type & 0xfu));
  e->other = 0;
  e->shndx = shndx;
  e->value = value;
  e->size = size;
  return (int)st->n++;
}

static size_t place_section(Buf *out, const uint8_t *data, size_t len,
                            size_t align) {
  if (out->oom) {
    return 0;
  }
  size_t target = align_up(out->len, align);
  if (target > out->len) {
    if (buf_zeros(out, target - out->len) != 0) {
      return 0;
    }
  }
  size_t off = out->len;
  if (len > 0 && data != NULL) {
    if (buf_append(out, data, len) != 0) {
      return 0;
    }
  }
  return off;
}

static void write_shdr(Buf *out, size_t at, uint32_t name, uint32_t type,
                       uint64_t flags, uint64_t off, uint64_t size,
                       uint32_t link, uint32_t info, uint64_t align,
                       uint64_t entsize) {
  buf_patch32(out, at + 0u, name);
  buf_patch32(out, at + 4u, type);
  buf_patch64(out, at + 8u, flags);
  buf_patch64(out, at + 16u, 0u);
  buf_patch64(out, at + 24u, off);
  buf_patch64(out, at + 32u, size);
  buf_patch32(out, at + 40u, link);
  buf_patch32(out, at + 44u, info);
  buf_patch64(out, at + 48u, align);
  buf_patch64(out, at + 56u, entsize);
}

/* ELF relocation types used by direct object sections. */
enum {
  OBJ_R_X86_64_64 = 1u,
  OBJ_R_X86_64_PC32 = 2u,
  OBJ_R_X86_64_PLT32 = 4u
};

typedef struct ObjReloc {
  size_t off;    /* offset within the source section */
  int sym_kind;  /* 0 = text segment section symbol, 1 = dsym, 2 = csym */
  int sym_id;
  uint32_t type;
  int64_t addend;
} ObjReloc;

typedef struct ObjRelocList {
  ObjReloc *v;
  size_t n;
  size_t cap;
} ObjRelocList;

static int obj_reloc_add(ObjRelocList *l, size_t off, int sym_kind,
                         int sym_id, uint32_t type, int64_t addend) {
  if (l->n == l->cap) {
    size_t nc = l->cap == 0 ? 16u : l->cap * 2u;
    ObjReloc *grown = (ObjReloc *)realloc(l->v, nc * sizeof(ObjReloc));
    if (grown == NULL) {
      return -1;
    }
    l->v = grown;
    l->cap = nc;
  }
  ObjReloc *r = &l->v[l->n++];
  r->off = off;
  r->sym_kind = sym_kind;
  r->sym_id = sym_id;
  r->type = type;
  r->addend = addend;
  return 0;
}

typedef struct ObjSecOut {
  char *name;
  uint32_t type;
  uint64_t flags;
  uint64_t align;
  uint64_t entsize;
  uint32_t link;
  uint32_t info;
  Buf content;
  uint64_t size; /* logical size (content length, or .bss size) */
  int is_nobits;
} ObjSecOut;

static char *obj_section_name(const char *prefix, const char *name) {
  const char *p = prefix != NULL ? prefix : "";
  const char *n = name != NULL ? name : "obj";
  size_t plen = strlen(p);
  size_t nlen = strlen(n);
  char *out = (char *)malloc(plen + nlen + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, p, plen);
  for (size_t i = 0; i < nlen; i++) {
    unsigned char c = (unsigned char)n[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_') {
      out[plen + i] = (char)c;
    } else {
      out[plen + i] = '_';
    }
  }
  out[plen + nlen] = '\0';
  return out;
}

static char *obj_rela_name(const char *target) {
  const char *t = target != NULL ? target : "";
  size_t n = strlen(t) + sizeof(".rela.");
  char *out = (char *)malloc(n);
  if (out == NULL) {
    return NULL;
  }
  if (t[0] == '.') {
    (void)snprintf(out, n, ".rela%s", t);
  } else {
    (void)snprintf(out, n, ".rela.%s", t);
  }
  return out;
}

static int obj_sec_set_name(ObjSecOut *sec, char *owned) {
  if (owned == NULL) {
    return -1;
  }
  sec->name = owned;
  return 0;
}

/* Write one direct object section as a standalone ELF section. */
static int cg_write_object(Cg *cg, uint8_t **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  if (cg->code.oom || cg->text.oom || cg->secs[SEC_RODATA].oom ||
      cg->secs[SEC_DATA].oom || cg->secs[SEC_BSS].oom) {
    cg_fail(cg, "out of memory emitting ELF object");
    return 1;
  }
  int rc = 0;
  size_t nseg = cg->n_csegs;
  size_t nd = cg->n_dsyms;
  size_t ncs = cg->n_csyms;
  ObjRelocList *seg_rel = (ObjRelocList *)calloc(
      nseg == 0 ? 1u : nseg, sizeof(ObjRelocList));
  ObjRelocList *dsym_rel = (ObjRelocList *)calloc(
      nd == 0 ? 1u : nd, sizeof(ObjRelocList));
  int *seg_sec = (int *)calloc(nseg == 0 ? 1u : nseg, sizeof(int));
  int *dsym_sec = (int *)calloc(nd == 0 ? 1u : nd, sizeof(int));
  int *seg_rela = (int *)calloc(nseg == 0 ? 1u : nseg, sizeof(int));
  int *dsym_rela = (int *)calloc(nd == 0 ? 1u : nd, sizeof(int));
  int *seg_secsym = (int *)calloc(nseg == 0 ? 1u : nseg, sizeof(int));
  int *dsym_sym = (int *)calloc(nd == 0 ? 1u : nd, sizeof(int));
  int *csym_sym = (int *)calloc(ncs == 0 ? 1u : ncs, sizeof(int));
  ObjSecOut *sec = NULL;
  uint64_t *sec_off = NULL;
  uint32_t *shname = NULL;
  ObjSyms st;
  memset(&st, 0, sizeof(st));
  uint8_t *debug_data = NULL;
  size_t debug_len = 0u;
  DwarfSections dw;
  memset(&dw, 0, sizeof(dw));
  if (seg_rel == NULL || dsym_rel == NULL || seg_sec == NULL ||
      dsym_sec == NULL || seg_rela == NULL || dsym_rela == NULL ||
      seg_secsym == NULL || dsym_sym == NULL || csym_sym == NULL) {
    cg_fail(cg, "out of memory emitting ELF object");
    rc = 1;
    goto done;
  }
  for (size_t i = 0; i < nseg; i++) {
    seg_rela[i] = -1;
    seg_secsym[i] = -1;
  }
  for (size_t i = 0; i < nd; i++) {
    dsym_rela[i] = -1;
    dsym_sym[i] = -1;
  }
  for (size_t i = 0; i < ncs; i++) {
    csym_sym[i] = -1;
  }

  /* Map code fixups to per-segment relocations.  Every cross-section and
   * internal control-flow reference becomes an ELF relocation so the linker
   * can move/fold sections independently; executable emission still patches
   * the flat buffers directly. */
  for (size_t i = 0; i < cg->n_fixups && rc == 0; i++) {
    const Fixup *f = &cg->fixups[i];
    size_t local = 0;
    int sseg = cg_code_seg_for_off(cg, f->off, &local);
    if (sseg < 0) {
      cg_fail(cg, "fixup outside emitted code segments");
      rc = 1;
      break;
    }
    size_t send = cg_code_seg_end(cg, (size_t)sseg);
    size_t sstart = cg->csegs[sseg].start;
    if (f->off < sstart || send - f->off < 4u) {
      cg_fail(cg, "fixup relocation field out of range");
      rc = 1;
      break;
    }
    if (f->kind == FIX_LABEL) {
      if (f->id < 0 || (size_t)f->id >= cg->n_labels ||
          cg->label_off[f->id] == SIZE_MAX) {
        cg_fail(cg, "unresolved internal label");
        rc = 1;
        break;
      }
      size_t toff = cg->label_off[f->id];
      size_t tlocal = 0;
      int tseg = cg_code_seg_for_off(cg, toff, &tlocal);
      if (tseg < 0) {
        cg_fail(cg, "internal label outside emitted code segments");
        rc = 1;
        break;
      }
      int64_t addend = (int64_t)tlocal - 4 + f->addend;
      if (obj_reloc_add(&seg_rel[sseg], local, 0, tseg,
                        OBJ_R_X86_64_PC32, addend) != 0) {
        cg_fail(cg, "out of memory emitting ELF object");
        rc = 1;
      }
    } else if (f->kind == FIX_CSYM) {
      if (f->id < 0 || (size_t)f->id >= cg->n_csyms) {
        cg_fail(cg, "invalid code symbol fixup");
        rc = 1;
        break;
      }
      const CodeSym *cs = &cg->csyms[f->id];
      if (!cs->defined) {
        if (obj_reloc_add(&seg_rel[sseg], local, 2, f->id,
                          OBJ_R_X86_64_PLT32, f->addend - 4) != 0) {
          cg_fail(cg, "out of memory emitting ELF object");
          rc = 1;
        }
      } else {
        size_t tlocal = 0;
        int tseg = cg_code_seg_for_off(cg, cs->off, &tlocal);
        if (tseg < 0) {
          cg_fail(cg, "code symbol outside emitted code segments");
          rc = 1;
          break;
        }
        int64_t addend = (int64_t)tlocal - 4 + f->addend;
        if (obj_reloc_add(&seg_rel[sseg], local, 2, f->id,
                          OBJ_R_X86_64_PLT32, addend) != 0) {
          cg_fail(cg, "out of memory emitting ELF object");
          rc = 1;
        }
      }
    } else if (f->kind == FIX_RIP_DSYM) {
      if (f->id < 0 || (size_t)f->id >= cg->n_dsyms) {
        cg_fail(cg, "invalid data fixup");
        rc = 1;
        break;
      }
      if (obj_reloc_add(&seg_rel[sseg], local, 1, f->id,
                        OBJ_R_X86_64_PC32, f->addend - 4) != 0) {
        cg_fail(cg, "out of memory emitting ELF object");
        rc = 1;
      }
    }
  }

  /* Map data relocations to the owning per-constant data section. */
  for (size_t i = 0; i < cg->n_drelocs && rc == 0; i++) {
    const DataReloc *dr = &cg->drelocs[i];
    if (dr->target_code) {
      if (dr->target < 0 || (size_t)dr->target >= ncs) {
        cg_fail(cg, "data relocation target out of range");
        rc = 1;
        break;
      }
    } else if (dr->target < 0 || (size_t)dr->target >= nd) {
      cg_fail(cg, "data relocation target out of range");
      rc = 1;
      break;
    }
    int owner = -1;
    for (size_t d = 0; d < nd; d++) {
      const DataSym *ds = &cg->dsyms[d];
      if (ds->sec != dr->sec) {
        continue;
      }
      if (dr->off >= ds->off && dr->off - ds->off <= ds->size &&
          ds->size - (dr->off - ds->off) >= 8u) {
        owner = (int)d;
        break;
      }
    }
    if (owner < 0) {
      cg_fail(cg, "data relocation outside data symbol");
      rc = 1;
      break;
    }
    size_t local = dr->off - cg->dsyms[owner].off;
    if (obj_reloc_add(&dsym_rel[owner], local,
                      dr->target_code ? 2 : 1, dr->target,
                      OBJ_R_X86_64_64, dr->addend) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }

  /* Build DWARF/unwind sections and collect their relocation sites before
   * assigning section indices. */
  DwarfRelocList line_relocs;
  memset(&line_relocs, 0, sizeof(line_relocs));
  if (rc == 0 && !cg->failed) {
    if (cg_build_debug_line(cg, 0, 0u, &debug_data, &debug_len) != 0) {
      rc = 1;
    } else if (debug_len > 0u) {
      if (dwarf_line_collect_relocs == NULL ||
          dwarf_line_collect_relocs(debug_data, debug_len, &line_relocs) != 0) {
        cg_fail(cg, "failed to collect .debug_line relocations");
        rc = 1;
      }
    }
  }
  if (rc == 0 && !cg->failed) {
    if (cg_build_dwarf_sections(cg, 0, 0u, &dw) != 0) {
      rc = 1;
    }
  }

  /* Assign section indices. */
  size_t nsec = 1u;
  int next = 1;
  for (size_t i = 0; i < nseg; i++) {
    seg_sec[i] = next++;
  }
  for (size_t i = 0; i < nd; i++) {
    if (cg->dsyms[i].sec == SEC_RODATA) {
      dsym_sec[i] = next++;
    } else if (cg->dsyms[i].sec == SEC_DATA) {
      dsym_sec[i] = next++;
    }
  }
  int bss_idx = next++;
  for (size_t i = 0; i < nd; i++) {
    if (cg->dsyms[i].sec == SEC_BSS) {
      dsym_sec[i] = bss_idx;
    }
  }
  for (size_t i = 0; i < nseg; i++) {
    if (seg_rel[i].n > 0u) {
      seg_rela[i] = next++;
    }
  }
  for (size_t i = 0; i < nd; i++) {
    if (dsym_rel[i].n > 0u) {
      dsym_rela[i] = next++;
    }
  }
  int symtab_idx = next++;
  int strtab_idx = next++;
  int shstr_idx = next++;
  int note_idx = next++;
  int debug_line_idx = next++;
  int info_idx = next++;
  int abbrev_idx = next++;
  int debug_str_idx = next++;
  int eh_idx = next++;
  int loc_idx = dw.loc_len > 0u ? next++ : -1;
  int rela_line_idx = line_relocs.n > 0u ? next++ : -1;
  int rela_info_idx = dw.info_relocs.n > 0u ? next++ : -1;
  int rela_eh_idx = dw.eh_frame_relocs.n > 0u ? next++ : -1;
  int rela_loc_idx = (loc_idx >= 0 && dw.loc_relocs.n > 0u) ? next++ : -1;
  nsec = (size_t)next;
  if (nsec > 65535u) {
    cg_fail(cg, "too many ELF object sections");
    rc = 1;
    goto done;
  }
  sec = (ObjSecOut *)calloc(nsec, sizeof(ObjSecOut));
  sec_off = (uint64_t *)calloc(nsec, sizeof(uint64_t));
  shname = (uint32_t *)calloc(nsec, sizeof(uint32_t));
  if (sec == NULL || sec_off == NULL || shname == NULL) {
    cg_fail(cg, "out of memory emitting ELF object");
    rc = 1;
    goto done;
  }
  sec[symtab_idx].align = 8u;
  sec[symtab_idx].entsize = 24u;
  sec[symtab_idx].type = 2u;
  sec[symtab_idx].link = (uint32_t)strtab_idx;
  sec[strtab_idx].align = 1u;
  sec[strtab_idx].type = 3u;
  sec[shstr_idx].align = 1u;
  sec[shstr_idx].type = 3u;
  sec[note_idx].align = 1u;
  sec[note_idx].type = 1u;
  sec[note_idx].size = 0u;
  sec[debug_line_idx].align = 1u;
  sec[debug_line_idx].type = 1u;
  sec[info_idx].align = 1u;
  sec[info_idx].type = 1u;
  sec[abbrev_idx].align = 1u;
  sec[abbrev_idx].type = 1u;
  sec[debug_str_idx].align = 1u;
  sec[debug_str_idx].type = 1u;
  sec[eh_idx].align = 8u;
  sec[eh_idx].type = 1u;
  if (loc_idx >= 0) {
    sec[loc_idx].align = 1u;
    sec[loc_idx].type = 1u;
  }
  if (rela_line_idx >= 0) {
    sec[rela_line_idx].type = 4u;
    sec[rela_line_idx].flags = 0x40u;
    sec[rela_line_idx].align = 8u;
    sec[rela_line_idx].entsize = 24u;
    sec[rela_line_idx].link = (uint32_t)symtab_idx;
    sec[rela_line_idx].info = (uint32_t)debug_line_idx;
  }
  if (rela_info_idx >= 0) {
    sec[rela_info_idx].type = 4u;
    sec[rela_info_idx].flags = 0x40u;
    sec[rela_info_idx].align = 8u;
    sec[rela_info_idx].entsize = 24u;
    sec[rela_info_idx].link = (uint32_t)symtab_idx;
    sec[rela_info_idx].info = (uint32_t)info_idx;
  }
  if (rela_eh_idx >= 0) {
    sec[rela_eh_idx].type = 4u;
    sec[rela_eh_idx].flags = 0x40u;
    sec[rela_eh_idx].align = 8u;
    sec[rela_eh_idx].entsize = 24u;
    sec[rela_eh_idx].link = (uint32_t)symtab_idx;
    sec[rela_eh_idx].info = (uint32_t)eh_idx;
  }
  if (rela_loc_idx >= 0) {
    sec[rela_loc_idx].type = 4u;
    sec[rela_loc_idx].flags = 0x40u;
    sec[rela_loc_idx].align = 8u;
    sec[rela_loc_idx].entsize = 24u;
    sec[rela_loc_idx].link = (uint32_t)symtab_idx;
    sec[rela_loc_idx].info = (uint32_t)loc_idx;
  }
  if (obj_sec_set_name(&sec[symtab_idx], cg_strdup(".symtab")) != 0 ||
      obj_sec_set_name(&sec[strtab_idx], cg_strdup(".strtab")) != 0 ||
      obj_sec_set_name(&sec[shstr_idx], cg_strdup(".shstrtab")) != 0 ||
      obj_sec_set_name(&sec[note_idx], cg_strdup(".note.GNU-stack")) != 0 ||
      obj_sec_set_name(&sec[debug_line_idx], cg_strdup(".debug_line")) != 0 ||
      obj_sec_set_name(&sec[info_idx], cg_strdup(".debug_info")) != 0 ||
      obj_sec_set_name(&sec[abbrev_idx], cg_strdup(".debug_abbrev")) != 0 ||
      obj_sec_set_name(&sec[debug_str_idx], cg_strdup(".debug_str")) != 0 ||
      obj_sec_set_name(&sec[eh_idx], cg_strdup(".eh_frame")) != 0 ||
      (loc_idx >= 0 &&
       obj_sec_set_name(&sec[loc_idx], cg_strdup(".debug_loc")) != 0) ||
      (rela_line_idx >= 0 &&
       obj_sec_set_name(&sec[rela_line_idx], cg_strdup(".rela.debug_line")) != 0) ||
      (rela_info_idx >= 0 &&
       obj_sec_set_name(&sec[rela_info_idx], cg_strdup(".rela.debug_info")) != 0) ||
      (rela_eh_idx >= 0 &&
       obj_sec_set_name(&sec[rela_eh_idx], cg_strdup(".rela.eh_frame")) != 0) ||
      (rela_loc_idx >= 0 &&
       obj_sec_set_name(&sec[rela_loc_idx], cg_strdup(".rela.debug_loc")) != 0)) {
    cg_fail(cg, "out of memory emitting ELF object");
    rc = 1;
    goto done;
  }

  /* Text sections: one per emitted function/helper/trap-startup segment. */
  for (size_t i = 0; i < nseg && rc == 0; i++) {
    const CodeSeg *seg = &cg->csegs[i];
    size_t end = cg_code_seg_end(cg, i);
    size_t len = end - seg->start;
    if (seg->start > cg->code.len || end > cg->code.len) {
      cg_fail(cg, "internal code segment range invalid");
      rc = 1;
      break;
    }
    ObjSecOut *os = &sec[seg_sec[i]];
    os->type = 1u;
    os->flags = 0x6u;
    os->align = (uint64_t)(seg->align > 0 ? seg->align : 16);
    if (obj_sec_set_name(os, cg_strdup(seg->secname)) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
      break;
    }
    if (len > 0u &&
        buf_append(&os->content, cg->code.data + seg->start, len) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
      break;
    }
    os->size = (uint64_t)len;
  }
  /* Per-constant rodata and data sections. */
  for (size_t i = 0; i < nd && rc == 0; i++) {
    const DataSym *ds = &cg->dsyms[i];
    if (ds->sec == SEC_RODATA || ds->sec == SEC_DATA) {
      int oidx = dsym_sec[i];
      ObjSecOut *os = &sec[oidx];
      int is_ro = ds->sec == SEC_RODATA;
      os->type = 1u;
      os->flags = is_ro ? 0x2u : 0x3u;
      os->align = is_ro ? 1u : 8u;
      if (obj_sec_set_name(
              os, obj_section_name(is_ro ? ".rodata." : ".data.",
                                   ds->name)) != 0) {
        cg_fail(cg, "out of memory emitting ELF object");
        rc = 1;
        break;
      }
      const Buf *src = &cg->secs[ds->sec];
      if (ds->off > src->len || ds->size > src->len - ds->off) {
        cg_fail(cg, "internal data symbol range invalid");
        rc = 1;
        break;
      }
      if (ds->size > 0u &&
          buf_append(&os->content, src->data + ds->off, ds->size) != 0) {
        cg_fail(cg, "out of memory emitting ELF object");
        rc = 1;
        break;
      }
      os->size = (uint64_t)ds->size;
    }
  }
  if (rc == 0) {
    ObjSecOut *os = &sec[bss_idx];
    os->type = 8u;
    os->flags = 0x3u;
    os->align = 8u;
    os->is_nobits = 1;
    os->size = (uint64_t)cg->secs[SEC_BSS].len;
    if (obj_sec_set_name(os, cg_strdup(".bss")) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }
  /* Relocation sections: names, target info, and content after symbols. */
  for (size_t i = 0; i < nseg && rc == 0; i++) {
    if (seg_rela[i] < 0) {
      continue;
    }
    ObjSecOut *os = &sec[seg_rela[i]];
    os->type = 4u;
    os->flags = 0x40u;
    os->align = 8u;
    os->entsize = 24u;
    os->link = (uint32_t)symtab_idx;
    os->info = (uint32_t)seg_sec[i];
    if (obj_sec_set_name(os, obj_rela_name(sec[seg_sec[i]].name)) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }
  for (size_t i = 0; i < nd && rc == 0; i++) {
    if (dsym_rela[i] < 0) {
      continue;
    }
    ObjSecOut *os = &sec[dsym_rela[i]];
    os->type = 4u;
    os->flags = 0x40u;
    os->align = 8u;
    os->entsize = 24u;
    os->link = (uint32_t)symtab_idx;
    os->info = (uint32_t)dsym_sec[i];
    if (obj_sec_set_name(os, obj_rela_name(sec[dsym_sec[i]].name)) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }

  /* Symbol table: local section symbols for text sections, locals, then
   * globals.  Every data/function symbol names its own split section. */
  if (rc == 0) {
    if (buf_u8(&st.str, 0) != 0 ||
        objsyms_add(&st, 0, 0, 0, 0, 0, 0) < 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }
  for (size_t i = 0; i < nseg && rc == 0; i++) {
    seg_secsym[i] = objsyms_add(&st, 0, 0, 3,
                                (uint16_t)seg_sec[i], 0, 0);
    if (seg_secsym[i] < 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }
  int dbg_secsym[DWARF_RELOC_TARGET_COUNT];
  for (int k = 0; k < DWARF_RELOC_TARGET_COUNT; k++) {
    dbg_secsym[k] = -1;
  }
  if (rc == 0) {
    dbg_secsym[DWARF_RELOC_ABBREV] =
        objsyms_add(&st, 0, 0, 3, (uint16_t)abbrev_idx, 0, 0);
    dbg_secsym[DWARF_RELOC_STR] =
        objsyms_add(&st, 0, 0, 3, (uint16_t)debug_str_idx, 0, 0);
    dbg_secsym[DWARF_RELOC_LINE] =
        objsyms_add(&st, 0, 0, 3, (uint16_t)debug_line_idx, 0, 0);
    if (loc_idx >= 0) {
      dbg_secsym[DWARF_RELOC_LOC] =
          objsyms_add(&st, 0, 0, 3, (uint16_t)loc_idx, 0, 0);
    }
    if (dbg_secsym[DWARF_RELOC_ABBREV] < 0 ||
        dbg_secsym[DWARF_RELOC_STR] < 0 ||
        dbg_secsym[DWARF_RELOC_LINE] < 0 ||
        (loc_idx >= 0 && dbg_secsym[DWARF_RELOC_LOC] < 0)) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }
  for (size_t i = 0; i < nd && rc == 0; i++) {
    const DataSym *ds = &cg->dsyms[i];
    if (ds->global) {
      continue;
    }
    uint32_t name = strtab_add(&st.str, ds->name);
    uint64_t value = ds->sec == SEC_BSS ? (uint64_t)ds->off : 0u;
    dsym_sym[i] = objsyms_add(&st, name, 0, 1, (uint16_t)dsym_sec[i],
                              value, (uint64_t)ds->size);
    if (dsym_sym[i] < 0 || st.str.oom) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }
  for (size_t i = 0; i < ncs && rc == 0; i++) {
    const CodeSym *cs = &cg->csyms[i];
    if (!cs->defined || cs->global) {
      continue;
    }
    size_t local = 0;
    int seg = cg_code_seg_for_off(cg, cs->off, &local);
    if (seg < 0) {
      cg_fail(cg, "local code symbol outside emitted segments");
      rc = 1;
      break;
    }
    uint32_t name = strtab_add(&st.str, cs->name);
    csym_sym[i] = objsyms_add(&st, name, 0,
                              cs->is_func ? 2u : 0u,
                              (uint16_t)seg_sec[seg], (uint64_t)local, 0u);
    if (csym_sym[i] < 0 || st.str.oom) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }
  uint32_t first_global = (uint32_t)st.n;
  sec[symtab_idx].info = first_global;
  for (size_t i = 0; i < nd && rc == 0; i++) {
    const DataSym *ds = &cg->dsyms[i];
    if (!ds->global) {
      continue;
    }
    uint32_t name = strtab_add(&st.str, ds->name);
    uint64_t value = ds->sec == SEC_BSS ? (uint64_t)ds->off : 0u;
    dsym_sym[i] = objsyms_add(&st, name, 1, 1, (uint16_t)dsym_sec[i],
                              value, (uint64_t)ds->size);
    if (dsym_sym[i] < 0 || st.str.oom) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }
  for (size_t i = 0; i < ncs && rc == 0; i++) {
    const CodeSym *cs = &cg->csyms[i];
    if (cs->defined) {
      if (!cs->global) {
        continue;
      }
      size_t local = 0;
      int seg = cg_code_seg_for_off(cg, cs->off, &local);
      if (seg < 0) {
        cg_fail(cg, "global code symbol outside emitted segments");
        rc = 1;
        break;
      }
      uint32_t name = strtab_add(&st.str, cs->name);
      csym_sym[i] = objsyms_add(&st, name, 1, 2, (uint16_t)seg_sec[seg],
                                (uint64_t)local, 0u);
    } else {
      uint32_t name = strtab_add(&st.str, cs->name);
      csym_sym[i] = objsyms_add(&st, name, 1, 0, 0u, 0u, 0u);
    }
    if (csym_sym[i] < 0 || st.str.oom) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }
  Buf symtab;
  memset(&symtab, 0, sizeof(symtab));
  if (rc == 0) {
    for (size_t i = 0; i < st.n && rc == 0; i++) {
      const ObjSymEntry *e = &st.v[i];
      if (buf_u32(&symtab, e->name) != 0 ||
          buf_u8(&symtab, e->info) != 0 ||
          buf_u8(&symtab, e->other) != 0 ||
          buf_u16(&symtab, e->shndx) != 0 ||
          buf_u64(&symtab, e->value) != 0 ||
          buf_u64(&symtab, e->size) != 0) {
        cg_fail(cg, "out of memory emitting ELF object");
        rc = 1;
      }
    }
    if (rc == 0) {
      sec[symtab_idx].content = symtab;
      memset(&symtab, 0, sizeof(symtab));
    }
  }
  buf_free(&symtab);

  /* Encode relocation sections now that symbol indices are known. */
  for (size_t i = 0; i < nseg && rc == 0; i++) {
    if (seg_rela[i] < 0) {
      continue;
    }
    Buf rb;
    memset(&rb, 0, sizeof(rb));
    for (size_t k = 0; k < seg_rel[i].n && !rb.oom; k++) {
      const ObjReloc *r = &seg_rel[i].v[k];
      int sym = -1;
      if (r->sym_kind == 0 && (size_t)r->sym_id < nseg) {
        sym = seg_secsym[r->sym_id];
      } else if (r->sym_kind == 1 && (size_t)r->sym_id < nd) {
        sym = dsym_sym[r->sym_id];
      } else if (r->sym_kind == 2 && (size_t)r->sym_id < ncs) {
        sym = csym_sym[r->sym_id];
      }
      if (sym < 0) {
        cg_fail(cg, "unresolved object relocation symbol");
        rc = 1;
        break;
      }
      uint64_t info = ((uint64_t)(uint32_t)sym << 32) | (uint64_t)r->type;
      if (buf_u64(&rb, (uint64_t)r->off) != 0 ||
          buf_u64(&rb, info) != 0 ||
          buf_u64(&rb, (uint64_t)r->addend) != 0) {
        cg_fail(cg, "out of memory emitting ELF object");
        rc = 1;
      }
    }
    if (rc == 0 && rb.oom) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
    if (rc == 0) {
      sec[seg_rela[i]].content = rb;
      sec[seg_rela[i]].size = (uint64_t)rb.len;
      memset(&rb, 0, sizeof(rb));
    }
    buf_free(&rb);
  }
  for (size_t i = 0; i < nd && rc == 0; i++) {
    if (dsym_rela[i] < 0) {
      continue;
    }
    Buf rb;
    memset(&rb, 0, sizeof(rb));
    for (size_t k = 0; k < dsym_rel[i].n && !rb.oom; k++) {
      const ObjReloc *r = &dsym_rel[i].v[k];
      int sym = -1;
      if (r->sym_kind == 1 && (size_t)r->sym_id < nd) {
        sym = dsym_sym[r->sym_id];
      } else if (r->sym_kind == 2 && (size_t)r->sym_id < ncs) {
        sym = csym_sym[r->sym_id];
      }
      if (sym < 0) {
        cg_fail(cg, "unresolved object data relocation symbol");
        rc = 1;
        break;
      }
      uint64_t info = ((uint64_t)(uint32_t)sym << 32) | (uint64_t)r->type;
      if (buf_u64(&rb, (uint64_t)r->off) != 0 ||
          buf_u64(&rb, info) != 0 ||
          buf_u64(&rb, (uint64_t)r->addend) != 0) {
        cg_fail(cg, "out of memory emitting ELF object");
        rc = 1;
      }
    }
    if (rc == 0 && rb.oom) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
    if (rc == 0) {
      sec[dsym_rela[i]].content = rb;
      sec[dsym_rela[i]].size = (uint64_t)rb.len;
      memset(&rb, 0, sizeof(rb));
    }
    buf_free(&rb);
  }

  /* Emit DWARF/unwind section contents and their .rela.* tables. */
  if (rc == 0) {
    if (debug_len > 0u &&
        buf_append(&sec[debug_line_idx].content, debug_data,
                   debug_len) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
    if (rc == 0 && dw.info_len > 0u &&
        buf_append(&sec[info_idx].content, dw.info, dw.info_len) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
    if (rc == 0 && dw.abbrev_len > 0u &&
        buf_append(&sec[abbrev_idx].content, dw.abbrev,
                   dw.abbrev_len) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
    if (rc == 0 && dw.str_len > 0u &&
        buf_append(&sec[debug_str_idx].content, dw.str, dw.str_len) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
    if (rc == 0 && dw.eh_frame_len > 0u &&
        buf_append(&sec[eh_idx].content, dw.eh_frame,
                   dw.eh_frame_len) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
    if (rc == 0 && loc_idx >= 0 && dw.loc_len > 0u &&
        buf_append(&sec[loc_idx].content, dw.loc, dw.loc_len) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
  }
  {
    const DwarfRelocList *lists[4] = {
        &line_relocs, &dw.info_relocs, &dw.eh_frame_relocs, &dw.loc_relocs
    };
    int ridxs[4] = { rela_line_idx, rela_info_idx, rela_eh_idx, rela_loc_idx };
    for (int li = 0; li < 4 && rc == 0; li++) {
      if (ridxs[li] < 0 || lists[li]->n == 0u) {
        continue;
      }
      Buf rb;
      memset(&rb, 0, sizeof(rb));
      for (size_t k = 0; k < lists[li]->n && !rb.oom; k++) {
        const DwarfReloc *dr = &lists[li]->v[k];
        int sym = -1;
        int64_t addend = (int64_t)dr->addend;
        if (dr->target == DWARF_RELOC_TEXT) {
          size_t local = 0u;
          int sidx = cg_code_seg_for_off(cg, (size_t)dr->addend, &local);
          if (sidx < 0 && nseg > 0u && dr->addend == (uint64_t)cg->code.len) {
            sidx = (int)(nseg - 1u);
            local = cg_code_seg_end(cg, (size_t)sidx) - cg->csegs[sidx].start;
          }
          if (sidx >= 0) {
            sym = seg_secsym[sidx];
            addend = (int64_t)local;
          }
        } else if ((int)dr->target >= 0 &&
                   dr->target < DWARF_RELOC_TARGET_COUNT) {
          sym = dbg_secsym[dr->target];
        }
        if (sym < 0) {
          continue;
        }
        uint32_t rtype = dr->size == 4u ? 10u /* R_X86_64_32 */
                                        : OBJ_R_X86_64_64;
        uint64_t info = ((uint64_t)(uint32_t)sym << 32) | (uint64_t)rtype;
        if (buf_u64(&rb, (uint64_t)dr->offset) != 0 ||
            buf_u64(&rb, info) != 0 ||
            buf_u64(&rb, (uint64_t)addend) != 0) {
          cg_fail(cg, "out of memory emitting DWARF relocations");
          rc = 1;
        }
      }
      if (rc == 0 && rb.oom) {
        cg_fail(cg, "out of memory emitting DWARF relocations");
        rc = 1;
      }
      if (rc == 0) {
        sec[ridxs[li]].content = rb;
        sec[ridxs[li]].size = (uint64_t)rb.len;
        memset(&rb, 0, sizeof(rb));
      }
      buf_free(&rb);
    }
  }
  free(line_relocs.v);
  line_relocs.v = NULL;
  line_relocs.n = 0u;
  if (debug_data != NULL) {
    dwarf_line_free_buffer(debug_data);
    debug_data = NULL;
  }
  dwarf_sections_free(&dw);

  if (rc == 0) {
    sec[strtab_idx].content = st.str;
    memset(&st.str, 0, sizeof(st.str));
    sec[strtab_idx].size = (uint64_t)sec[strtab_idx].content.len;
    if (rc == 0) {
      Buf shstr;
      memset(&shstr, 0, sizeof(shstr));
      if (buf_u8(&shstr, 0) != 0) {
        cg_fail(cg, "out of memory emitting ELF object");
        rc = 1;
      }
      for (size_t i = 1; i < nsec && rc == 0; i++) {
        shname[i] = strtab_add(&shstr, sec[i].name);
        if (shstr.oom) {
          cg_fail(cg, "out of memory emitting ELF object");
          rc = 1;
        }
      }
      if (rc == 0) {
        sec[shstr_idx].content = shstr;
        sec[shstr_idx].size = (uint64_t)shstr.len;
        memset(&shstr, 0, sizeof(shstr));
      }
      buf_free(&shstr);
    }
    for (size_t i = 1; i < nsec && rc == 0; i++) {
      if (!sec[i].is_nobits) {
        sec[i].size = (uint64_t)sec[i].content.len;
      }
    }
  }

  if (rc == 0) {
    Buf out;
    memset(&out, 0, sizeof(out));
    if (buf_zeros(&out, 64u) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
    for (size_t i = 1; i < nsec && rc == 0; i++) {
      size_t align = (size_t)(sec[i].align == 0 ? 1u : sec[i].align);
      size_t target = align_up(out.len, align);
      if (target > out.len) {
        if (buf_zeros(&out, target - out.len) != 0) {
          cg_fail(cg, "out of memory emitting ELF object");
          rc = 1;
          break;
        }
      }
      sec_off[i] = (uint64_t)target;
      if (!sec[i].is_nobits && sec[i].content.len > 0u) {
        if (buf_append(&out, sec[i].content.data,
                       sec[i].content.len) != 0) {
          cg_fail(cg, "out of memory emitting ELF object");
          rc = 1;
          break;
        }
      }
    }
    size_t shoff = align_up(out.len, 8u);
    if (rc == 0) {
      if (shoff > out.len && buf_zeros(&out, shoff - out.len) != 0) {
        cg_fail(cg, "out of memory emitting ELF object");
        rc = 1;
      }
    }
    if (rc == 0 && nsec > SIZE_MAX / 64u) {
      cg_fail(cg, "internal ELF object layout failure");
      rc = 1;
    }
    if (rc == 0 && buf_zeros(&out, nsec * 64u) != 0) {
      cg_fail(cg, "out of memory emitting ELF object");
      rc = 1;
    }
    if (rc == 0) {
      for (size_t i = 1; i < nsec; i++) {
        write_shdr(&out, shoff + i * 64u, shname[i], sec[i].type,
                   sec[i].flags, sec_off[i], sec[i].size, sec[i].link,
                   sec[i].info, sec[i].align, sec[i].entsize);
      }
      if (out.oom || cg->failed || out.len < 64u ||
          shoff > out.len || out.len - shoff < nsec * 64u) {
        cg_fail(cg, "out of memory emitting ELF object");
        rc = 1;
      } else {
        static const uint8_t hdr[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0,
                                        0,    0,   0,   0,   0, 0, 0, 0};
        memcpy(out.data, hdr, sizeof(hdr));
        buf_patch16(&out, 16u, 1u);
        buf_patch16(&out, 18u, 62u);
        buf_patch32(&out, 20u, 1u);
        buf_patch64(&out, 24u, 0u);
        buf_patch64(&out, 32u, 0u);
        buf_patch64(&out, 40u, (uint64_t)shoff);
        buf_patch32(&out, 48u, 0u);
        buf_patch16(&out, 52u, 64u);
        buf_patch16(&out, 54u, 0u);
        buf_patch16(&out, 56u, 0u);
        buf_patch16(&out, 58u, 64u);
        buf_patch16(&out, 60u, (uint16_t)nsec);
        buf_patch16(&out, 62u, (uint16_t)shstr_idx);
        *out_buf = out.data;
        *out_len = out.len;
        memset(&out, 0, sizeof(out));
      }
    }
    buf_free(&out);
  }

done:
  if (debug_data != NULL) {
    dwarf_line_free_buffer(debug_data);
  }
  dwarf_sections_free(&dw);
  if (sec != NULL) {
    for (size_t i = 0; i < nsec; i++) {
      free(sec[i].name);
      buf_free(&sec[i].content);
    }
  }
  free(sec);
  free(sec_off);
  free(shname);
  if (seg_rel != NULL) {
    for (size_t i = 0; i < nseg; i++) {
      free(seg_rel[i].v);
    }
  }
  if (dsym_rel != NULL) {
    for (size_t i = 0; i < nd; i++) {
      free(dsym_rel[i].v);
    }
  }
  free(seg_rel);
  free(dsym_rel);
  free(seg_sec);
  free(dsym_sec);
  free(seg_rela);
  free(dsym_rela);
  free(seg_secsym);
  free(dsym_sym);
  free(csym_sym);
  free(st.v);
  buf_free(&st.str);
  if (rc != 0) {
    cg_fail(cg, "failed to emit ELF object");
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Direct ELF64 executable writer                                         */
/* ---------------------------------------------------------------------- */

static int cg_write_executable(Cg *cg, uint8_t **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  cg_compute_sec_bases(cg);
  size_t code_off = 64u + 2u * 56u; /* ELF header + 2 program headers */
  size_t code_len = cg->code.len;
  size_t data_off = align_up(code_off + code_len, 0x1000u);
  if (cg_resolve_code(cg, 1, code_off, data_off) != 0) {
    return 1;
  }
  if (cg->code.oom || cg->text.oom || cg->secs[SEC_RODATA].oom ||
      cg->secs[SEC_DATA].oom || cg->secs[SEC_BSS].oom) {
    cg_fail(cg, "out of memory emitting ELF executable");
    return 1;
  }
  uint64_t data_vaddr = (uint64_t)DIRECT_X64_BASE_VADDR + (uint64_t)data_off;
  for (size_t i = 0; i < cg->n_drelocs; i++) {
    const DataReloc *dr = &cg->drelocs[i];
    uint64_t addr = 0;
    if (dr->target_code) {
      if (dr->target < 0 || (size_t)dr->target >= cg->n_csyms) {
        cg_fail(cg, "data relocation target out of range");
        return 1;
      }
      addr = (uint64_t)DIRECT_X64_BASE_VADDR + (uint64_t)code_off +
             (uint64_t)cg->csyms[dr->target].off +
             (uint64_t)dr->addend;
    } else {
      const DataSym *ts = &cg->dsyms[dr->target];
      addr = data_vaddr + (uint64_t)cg->sec_base[ts->sec] +
             (uint64_t)ts->off + (uint64_t)dr->addend;
    }
    if (dr->off + 8u > cg->secs[dr->sec].len) {
      cg_fail(cg, "data relocation out of range");
      return 1;
    }
    buf_patch64(&cg->secs[dr->sec], dr->off, addr);
  }
  if (cg->secs[SEC_RODATA].oom || cg->secs[SEC_DATA].oom ||
      cg->secs[SEC_BSS].oom) {
    cg_fail(cg, "out of memory emitting ELF executable");
    return 1;
  }
  size_t total_data = align_up(cg->sec_base[SEC_BSS] +
                                  cg->secs[SEC_BSS].len,
                              8u);
  Buf img;
  memset(&img, 0, sizeof(img));
  if (buf_zeros(&img, total_data) != 0) {
    cg_fail(cg, "out of memory writing ELF executable");
    buf_free(&img);
    return 1;
  }
  if (cg->secs[SEC_RODATA].len > 0) {
    memcpy(img.data + cg->sec_base[SEC_RODATA],
           cg->secs[SEC_RODATA].data, cg->secs[SEC_RODATA].len);
  }
  if (cg->secs[SEC_DATA].len > 0) {
    memcpy(img.data + cg->sec_base[SEC_DATA], cg->secs[SEC_DATA].data,
           cg->secs[SEC_DATA].len);
  }
  int start = cg_codesym_lookup(cg, "_start");
  if (start < 0 || !cg->csyms[start].defined) {
    cg_fail(cg, "missing _start entry symbol");
    buf_free(&img);
    return 1;
  }
  uint64_t entry = (uint64_t)DIRECT_X64_BASE_VADDR + (uint64_t)code_off +
                   (uint64_t)cg->csyms[start].off;
  Buf out;
  memset(&out, 0, sizeof(out));
  (void)buf_zeros(&out, code_off);
  (void)buf_append(&out, cg->code.data, cg->code.len);
  if (!out.oom && out.len < data_off) {
    (void)buf_zeros(&out, data_off - out.len);
  }
  if (!out.oom) {
    (void)buf_append(&out, img.data, img.len);
  }
  buf_free(&img);
  if (out.oom || cg->failed) {
    if (out.oom) {
      cg_fail(cg, "out of memory writing ELF executable");
    }
    free(out.data);
    return 1;
  }
  uint8_t *debug_data = NULL;
  size_t debug_len = 0u;
  DwarfSections dw;
  memset(&dw, 0, sizeof(dw));
  uint64_t shoff = 0u;
  uint16_t shnum = 0u;
  uint16_t shstrndx = 0u;
  if (cg_build_debug_line(cg, 1, code_off, &debug_data, &debug_len) != 0) {
    free(out.data);
    return 1;
  }
  if (cg_build_dwarf_sections(cg, 1, code_off, &dw) != 0) {
    if (debug_data != NULL) {
      dwarf_line_free_buffer(debug_data);
    }
    free(out.data);
    return 1;
  }
  if (debug_len > 0u || dw.info_len > 0u || dw.eh_frame_len > 0u) {
    uint64_t base = (uint64_t)DIRECT_X64_BASE_VADDR;
    size_t debug_off = place_section(&out, debug_data, debug_len, 1u);
    size_t info_off = place_section(&out, dw.info, dw.info_len, 1u);
    size_t abbrev_off =
        place_section(&out, dw.abbrev, dw.abbrev_len, 1u);
    size_t str_off = place_section(&out, dw.str, dw.str_len, 1u);
    size_t eh_off =
        place_section(&out, dw.eh_frame, dw.eh_frame_len, 8u);
    uint8_t *hdr_data = NULL;
    size_t hdr_len = 0u;
    size_t hdr_off = 0u;
    int have_hdr = 0;
    if (dw.eh_frame_len > 0u && dwarf_info_build != NULL) {
      if (dwarf_eh_frame_hdr_build == NULL) {
        cg_fail(cg, "failed to build .eh_frame_hdr section");
      } else {
        hdr_off = align_up(out.len, 8u);
        uint64_t eh_vaddr = base + (uint64_t)eh_off;
        uint64_t hdr_vaddr = base + (uint64_t)hdr_off;
        if (dwarf_eh_frame_hdr_build(dw.eh_frame, dw.eh_frame_len, eh_vaddr,
                                     hdr_vaddr, &hdr_data, &hdr_len) != 0 ||
            hdr_data == NULL) {
          cg_fail(cg, "failed to build .eh_frame_hdr section");
        } else {
          size_t placed = place_section(&out, hdr_data, hdr_len, 8u);
          free(hdr_data);
          hdr_data = NULL;
          if (placed != hdr_off) {
            cg_fail(cg, "internal .eh_frame_hdr layout mismatch");
          } else {
            have_hdr = 1;
          }
        }
      }
    }
    Buf shstr;
    memset(&shstr, 0, sizeof(shstr));
    (void)buf_u8(&shstr, 0);
    uint32_t n_text = strtab_add(&shstr, ".text");
    uint32_t n_rodata = strtab_add(&shstr, ".rodata");
    uint32_t n_data = strtab_add(&shstr, ".data");
    uint32_t n_bss = strtab_add(&shstr, ".bss");
    uint32_t n_debug = strtab_add(&shstr, ".debug_line");
    uint32_t n_info = strtab_add(&shstr, ".debug_info");
    uint32_t n_abbrev = strtab_add(&shstr, ".debug_abbrev");
    uint32_t n_str = strtab_add(&shstr, ".debug_str");
    uint32_t n_eh = strtab_add(&shstr, ".eh_frame");
    uint32_t n_hdr = strtab_add(&shstr, ".eh_frame_hdr");
    uint32_t n_shstr = strtab_add(&shstr, ".shstrtab");
    if (shstr.oom) {
      cg_fail(cg, "out of memory writing ELF executable");
    }
    size_t shstr_off = place_section(&out, shstr.data, shstr.len, 1u);
    shoff = align_up(out.len, 8u);
    if (shoff > out.len) {
      (void)buf_zeros(&out, shoff - out.len);
    }
    uint16_t shstr_index = have_hdr ? 11u : 10u;
    shnum = (uint16_t)(shstr_index + 1u);
    shstrndx = shstr_index;
    (void)buf_zeros(&out, (size_t)shnum * 64u);
    write_shdr(&out, shoff + 1u * 64u, n_text, 1u, 6u, code_off, code_len,
               0u, 0u, 16u, 0u);
    write_shdr(&out, shoff + 2u * 64u, n_rodata, 1u, 2u,
               data_off + cg->sec_base[SEC_RODATA],
               cg->secs[SEC_RODATA].len, 0u, 0u, 8u, 0u);
    write_shdr(&out, shoff + 3u * 64u, n_data, 1u, 3u,
               data_off + cg->sec_base[SEC_DATA],
               cg->secs[SEC_DATA].len, 0u, 0u, 8u, 0u);
    write_shdr(&out, shoff + 4u * 64u, n_bss, 8u, 3u,
               data_off + cg->sec_base[SEC_BSS],
               cg->secs[SEC_BSS].len, 0u, 0u, 8u, 0u);
    write_shdr(&out, shoff + 5u * 64u, n_debug, 1u, 0u, debug_off,
               debug_len, 0u, 0u, 1u, 0u);
    write_shdr(&out, shoff + 6u * 64u, n_info, 1u, 0u, info_off,
               dw.info_len, 0u, 0u, 1u, 0u);
    write_shdr(&out, shoff + 7u * 64u, n_abbrev, 1u, 0u, abbrev_off,
               dw.abbrev_len, 0u, 0u, 1u, 0u);
    write_shdr(&out, shoff + 8u * 64u, n_str, 1u, 0u, str_off,
               dw.str_len, 0u, 0u, 1u, 0u);
    write_shdr(&out, shoff + 9u * 64u, n_eh, 1u, 0u, eh_off,
               dw.eh_frame_len, 0u, 0u, 8u, 0u);
    if (have_hdr) {
      write_shdr(&out, shoff + 10u * 64u, n_hdr, 1u, 0u, hdr_off, hdr_len, 0u,
                 0u, 8u, 0u);
    }
    write_shdr(&out, shoff + (size_t)shstr_index * 64u, n_shstr, 3u, 0u,
               shstr_off, shstr.len, 0u, 0u, 1u, 0u);
    /* Populate section virtual addresses after write_shdr. */
    buf_patch64(&out, shoff + 1u * 64u + 16u, base + (uint64_t)code_off);
    buf_patch64(&out, shoff + 2u * 64u + 16u,
                base + (uint64_t)(data_off + cg->sec_base[SEC_RODATA]));
    buf_patch64(&out, shoff + 3u * 64u + 16u,
                base + (uint64_t)(data_off + cg->sec_base[SEC_DATA]));
    buf_patch64(&out, shoff + 4u * 64u + 16u,
                base + (uint64_t)(data_off + cg->sec_base[SEC_BSS]));
    buf_patch64(&out, shoff + 9u * 64u + 16u, base + (uint64_t)eh_off);
    if (have_hdr) {
      buf_patch64(&out, shoff + 10u * 64u + 16u,
                  base + (uint64_t)hdr_off);
    }
    buf_free(&shstr);
  }
  if (debug_data != NULL) {
    dwarf_line_free_buffer(debug_data);
  }
  dwarf_sections_free(&dw);
  if (out.oom) {
    cg_fail(cg, "out of memory writing ELF executable");
  }
  if (cg->failed || out.oom || out.len < code_off) {
    free(out.data);
    return 1;
  }
  static const uint8_t hdr[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0,
                                  0,    0,   0,   0,   0, 0, 0, 0};
  memcpy(out.data, hdr, sizeof(hdr));
  buf_patch16(&out, 16u, 2u);  /* ET_EXEC */
  buf_patch16(&out, 18u, 62u); /* EM_X86_64 */
  buf_patch32(&out, 20u, 1u);
  buf_patch64(&out, 24u, entry);
  buf_patch64(&out, 32u, 64u); /* e_phoff */
  buf_patch64(&out, 40u, 0u);
  buf_patch32(&out, 48u, 0u);
  buf_patch16(&out, 52u, 64u);
  buf_patch16(&out, 54u, 56u);
  buf_patch16(&out, 56u, 2u);
  buf_patch16(&out, 58u, 0u);
  buf_patch16(&out, 60u, 0u);
  buf_patch16(&out, 62u, 0u);
  if (shnum != 0u) {
    buf_patch64(&out, 40u, shoff);
    buf_patch16(&out, 58u, 64u); /* e_shentsize */
    buf_patch16(&out, 60u, shnum);
    buf_patch16(&out, 62u, shstrndx);
  }
  /* Program header 0: R+X code segment starting at file offset 0. */
  size_t ph0 = 64u;
  buf_patch32(&out, ph0 + 0u, 1u);  /* PT_LOAD */
  buf_patch32(&out, ph0 + 4u, 5u);  /* PF_R | PF_X */
  buf_patch64(&out, ph0 + 8u, 0u);
  buf_patch64(&out, ph0 + 16u, (uint64_t)DIRECT_X64_BASE_VADDR);
  buf_patch64(&out, ph0 + 24u, (uint64_t)DIRECT_X64_BASE_VADDR);
  buf_patch64(&out, ph0 + 32u, (uint64_t)(code_off + code_len));
  buf_patch64(&out, ph0 + 40u, (uint64_t)(code_off + code_len));
  buf_patch64(&out, ph0 + 48u, 0x1000u);
  /* Program header 1: R+W data segment, page aligned. */
  size_t ph1 = 64u + 56u;
  buf_patch32(&out, ph1 + 0u, 1u);
  buf_patch32(&out, ph1 + 4u, 6u); /* PF_R | PF_W */
  buf_patch64(&out, ph1 + 8u, (uint64_t)data_off);
  buf_patch64(&out, ph1 + 16u, data_vaddr);
  buf_patch64(&out, ph1 + 24u, data_vaddr);
  buf_patch64(&out, ph1 + 32u, (uint64_t)total_data);
  buf_patch64(&out, ph1 + 40u, (uint64_t)total_data);
  buf_patch64(&out, ph1 + 48u, 0x1000u);
  if (cg->failed || out.oom) {
    if (out.oom) {
      cg_fail(cg, "out of memory writing ELF executable");
    }
    free(out.data);
    return 1;
  }
  *out_buf = out.data;
  *out_len = out.len;
  return 0;
}

/* Encode a deterministic SysV probe function that exercises the SSE2
 * encoder across XMM0..XMM15.  High XMM registers use REX.R (ModRM.reg) and
 * REX.B (ModRM.rm), so the probe mixes XMM8..15 with XMM0..7 sentinels and
 * both GPR extension bits; wrong REX wiring yields a different result. */
static uint64_t probe_f64_bits(double v) {
  uint64_t bits = 0;
  memcpy(&bits, &v, sizeof(bits));
  return bits;
}

int direct_x64_encode_xmm_high_probe(uint8_t **out_buf, size_t *out_len,
                                     LangIrIssueList *issues) {
  if (out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0u;
  Cg cg;
  memset(&cg, 0, sizeof(cg));
  cg.issues = issues;
  static const Reg load_gpr[8] = {RAX, RCX, RDX, RSI, RDI, R8, R9, R10};
  static const double high_vals[8] = {10.0, 9.0, 20.0, 4.0,
                                      7.0,  3.0, 30.0, 5.0};
  static const double low_vals[8] = {2.0,   4.0,   8.0,   16.0,
                                     32.0,  64.0,  128.0, 256.0};
  /* Load XMM8..15 first, then XMM0..7 sentinels.  If REX extension bits were
   * dropped the high loads would alias XMM0..7 and the sentinels below would
   * overwrite them. */
  for (int i = 0; i < 8; i++) {
    x_mov_imm64(&cg, load_gpr[i], probe_f64_bits(high_vals[i]));
    x_movq_gpr_xmm(&cg, load_gpr[i], 8 + i);
  }
  for (int i = 0; i < 8; i++) {
    Reg g = (i % 2 == 0) ? R11 : RAX;
    x_mov_imm64(&cg, g, probe_f64_bits(low_vals[i]));
    x_movq_gpr_xmm(&cg, g, i);
  }
  /* Mixed high/low arithmetic: high XMM destination, low source. */
  x_sse_arith(&cg, 0x58u, "addsd", 8, 0);  /* 10 + 2 = 12 */
  x_sse_arith(&cg, 0x5Cu, "subsd", 9, 1);  /* 9 - 4 = 5 */
  x_sse_arith(&cg, 0x59u, "mulsd", 10, 2); /* 20 * 8 = 160 */
  x_sse_arith(&cg, 0x5Eu, "divsd", 11, 3); /* 4 / 16 = 0.25 */
  x_sse_arith(&cg, 0x58u, "addsd", 12, 4); /* 7 + 32 = 39 */
  x_sse_arith(&cg, 0x5Cu, "subsd", 13, 5); /* 3 - 64 = -61 */
  x_sse_arith(&cg, 0x59u, "mulsd", 14, 6); /* 30 * 128 = 3840 */
  x_sse_arith(&cg, 0x5Eu, "divsd", 15, 7); /* 5 / 256 = 0.01953125 */
  /* High/high arithmetic (both REX.R and REX.B set). */
  x_sse_arith(&cg, 0x58u, "addsd", 8, 9);   /* 17 */
  x_sse_arith(&cg, 0x58u, "addsd", 10, 11); /* 160.25 */
  x_sse_arith(&cg, 0x58u, "addsd", 12, 13); /* -22 */
  x_sse_arith(&cg, 0x58u, "addsd", 14, 15); /* 3840.01953125 */
  x_sse_arith(&cg, 0x58u, "addsd", 8, 10);  /* 177.25 */
  x_sse_arith(&cg, 0x58u, "addsd", 12, 14); /* 3818.01953125 */
  x_sse_arith(&cg, 0x58u, "addsd", 8, 12);  /* 3995.26953125 */
  /* High/high cvtsd2ss / cvtss2sd round trip (value is exact in f32). */
  x_cvtsd2ss(&cg, 14, 15);
  x_cvtss2sd(&cg, 15, 14);
  x_sse_arith(&cg, 0x58u, "addsd", 8, 15); /* 3995.2890625 */
  /* Truncate to integer via XMM8 (REX.B), then compare against 3995.0
   * built via cvtsi2sd into XMM13 (REX.R). */
  x_cvttsd2si(&cg, RDX, 1, 8);
  x_cvtsi2sd(&cg, 13, RDX, 1);
  x_ucomisd(&cg, 13, 8);
  x_setcc(&cg, CC_B, RAX);
  x_movzx_rr8(&cg, RAX, RAX);
  x_shift_imm(&cg, SH_SHL, 1, RAX, 12);
  /* movq XMM15 -> R11 (both REX.R and REX.B) and compare exact bits. */
  x_movq_xmm_gpr(&cg, 15, R11);
  x_mov_imm64(&cg, RSI, UINT64_C(0x3F94000000000000));
  x_alu_rr(&cg, ALU_CMP, 1, R11, RSI);
  x_setcc(&cg, CC_E, RCX);
  x_movzx_rr8(&cg, RCX, RCX);
  x_shift_imm(&cg, SH_SHL, 1, RCX, 13);
  x_alu_rr(&cg, ALU_OR, 1, RAX, RCX);
  x_alu_rr(&cg, ALU_OR, 1, RAX, RDX);
  x_ret(&cg);
  if (cg.failed || cg.code.len == 0u) {
    cg_free(&cg);
    return 1;
  }
  uint8_t *out = (uint8_t *)malloc(cg.code.len);
  if (out == NULL) {
    cg_fail(&cg, "out of memory encoding XMM probe");
    cg_free(&cg);
    return 1;
  }
  memcpy(out, cg.code.data, cg.code.len);
  *out_buf = out;
  *out_len = cg.code.len;
  cg_free(&cg);
  return 0;
}

int direct_x64_analyze_module(const LangIrModule *mod,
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

/* ---------------------------------------------------------------------- */
/* Section-level `--min-size` executable lowering (size_pass-backed)      */
/* ---------------------------------------------------------------------- */

static void min_size_stats_fill(const SpResult *res,
                                size_t proof_checks_elided,
                                size_t tail_calls_native,
                                size_t isel_peepholes,
                                size_t isel_peephole_saved_bytes,
                                size_t loops_vectorized,
                                size_t vector_packed_elements,
                                size_t vector_tail_elements,
                                size_t vector_loop_bytes,
                                size_t vector_avx2_loops,
                                size_t vector_avx2_packed_elements,
                                size_t vector_avx2_loop_bytes,
                                size_t vector_reduction_loops,
                                size_t vector_reduction_elements,
                                DirectX64SizeStats *st) {
  if (st == NULL || res == NULL) {
    return;
  }
  const SpSizeReport *r = &res->report;
  memset(st, 0, sizeof(*st));
  st->input_functions = r->input_function_count;
  st->output_functions = r->output_function_count;
  st->dead_functions = r->dead_function_count;
  st->folded_functions = r->folded_function_count;
  st->input_constants = r->input_constant_count;
  st->output_constants = r->output_constant_count;
  st->dead_constants = r->dead_constant_count;
  st->merged_constants = r->merged_constant_count;
  st->input_code_bytes = r->input_code_bytes;
  st->input_data_bytes = r->input_data_bytes;
  st->live_code_bytes = r->live_code_bytes;
  st->live_data_bytes = r->live_data_bytes;
  st->dead_bytes = r->dead_bytes;
  st->icf_saved_bytes = r->icf_saved_bytes;
  st->merged_saved_bytes = r->merged_saved_bytes;
  st->gross_saved_bytes = r->gross_saved_bytes;
  st->output_code_bytes = r->output_code_bytes;
  st->output_rodata_bytes = r->output_rodata_bytes;
  st->output_data_bytes = r->output_data_bytes;
  st->output_payload_bytes = r->output_payload_bytes;
  st->output_image_bytes = r->output_image_bytes;
  st->proof_checks_elided = proof_checks_elided;
  st->tail_calls_native = tail_calls_native;
  st->isel_peepholes = isel_peepholes;
  st->isel_peephole_saved_bytes = isel_peephole_saved_bytes;
  st->loops_vectorized = loops_vectorized;
  st->vector_packed_elements = vector_packed_elements;
  st->vector_tail_elements = vector_tail_elements;
  st->vector_loop_bytes = vector_loop_bytes;
  st->vector_avx2_loops = vector_avx2_loops;
  st->vector_avx2_packed_elements = vector_avx2_packed_elements;
  st->vector_avx2_loop_bytes = vector_avx2_loop_bytes;
  st->vector_reduction_loops = vector_reduction_loops;
  st->vector_reduction_elements = vector_reduction_elements;
  for (size_t i = 0; i < res->function_count; i++) {
    const SpOutputFunction *of = &res->functions[i];
    if (of->name != NULL && strncmp(of->name, "lang_trap_", 10u) == 0) {
      st->outlined_trap_functions++;
      if (of->size <= SIZE_MAX - st->outlined_trap_bytes) {
        st->outlined_trap_bytes += of->size;
      }
    }
  }
}

/* Translate one direct code fixup into a size_pass PC32 relocation. */
static int min_fixup_reloc(Cg *cg, const Fixup *f, int *out_seg,
                           SpReloc *out) {
  size_t local = 0;
  int sseg = cg_code_seg_for_off(cg, f->off, &local);
  if (sseg < 0) {
    cg_fail(cg, "fixup outside emitted code segments");
    return 1;
  }
  size_t start = cg->csegs[sseg].start;
  size_t end = cg_code_seg_end(cg, (size_t)sseg);
  if (f->off < start || end - f->off < 4u) {
    cg_fail(cg, "fixup relocation field out of range");
    return 1;
  }
  SpReloc rel;
  memset(&rel, 0, sizeof(rel));
  rel.offset = local;
  rel.kind = SP_RELOC_PC32;
  if (f->kind == FIX_LABEL) {
    if (f->id < 0 || (size_t)f->id >= cg->n_labels ||
        cg->label_off[f->id] == SIZE_MAX) {
      cg_fail(cg, "unresolved internal label");
      return 1;
    }
    size_t toff = cg->label_off[f->id];
    size_t tlocal = 0;
    int tseg = cg_code_seg_for_off(cg, toff, &tlocal);
    if (tseg < 0) {
      cg_fail(cg, "internal label outside emitted code segments");
      return 1;
    }
    rel.target_kind = SP_TARGET_FUNCTION;
    rel.target_index = (uint32_t)tseg;
    rel.addend = (int64_t)tlocal - 4 + f->addend;
  } else if (f->kind == FIX_CSYM) {
    if (f->id < 0 || (size_t)f->id >= cg->n_csyms) {
      cg_fail(cg, "invalid code symbol fixup");
      return 1;
    }
    const CodeSym *cs = &cg->csyms[f->id];
    if (!cs->defined) {
      cg_fail(cg, "unresolved external function in executable");
      return 1;
    }
    size_t tlocal = 0;
    int tseg = cg_code_seg_for_off(cg, cs->off, &tlocal);
    if (tseg < 0) {
      cg_fail(cg, "code symbol outside emitted code segments");
      return 1;
    }
    rel.target_kind = SP_TARGET_FUNCTION;
    rel.target_index = (uint32_t)tseg;
    rel.addend = (int64_t)tlocal - 4 + f->addend;
  } else if (f->kind == FIX_RIP_DSYM) {
    if (f->id < 0 || (size_t)f->id >= cg->n_dsyms) {
      cg_fail(cg, "invalid data fixup");
      return 1;
    }
    rel.target_kind = SP_TARGET_CONSTANT;
    rel.target_index = (uint32_t)f->id;
    rel.addend = f->addend - 4;
  } else {
    cg_fail(cg, "unsupported direct fixup kind");
    return 1;
  }
  *out_seg = sseg;
  if (out != NULL) {
    *out = rel;
  }
  return 0;
}

static int min_apply_relocs(Buf *out, const SpReloc *rels, size_t count,
                            uint64_t item_vaddr, uint64_t base,
                            const uint64_t *fv, size_t nf,
                            const uint64_t *cv, size_t nc) {
  for (size_t i = 0; i < count; i++) {
    const SpReloc *r = &rels[i];
    uint64_t target = 0;
    if (r->target_kind == SP_TARGET_FUNCTION) {
      if ((size_t)r->target_index >= nf) {
        return 1;
      }
      target = fv[r->target_index];
    } else if (r->target_kind == SP_TARGET_CONSTANT) {
      if ((size_t)r->target_index >= nc) {
        return 1;
      }
      target = cv[r->target_index];
    } else {
      return 1;
    }
    if (item_vaddr < base) {
      return 1;
    }
    uint64_t place = item_vaddr + (uint64_t)r->offset;
    if (place < base) {
      return 1;
    }
    size_t foff = (size_t)(place - base);
    if (r->kind == SP_RELOC_PC32) {
      int64_t disp = (int64_t)target + r->addend - (int64_t)place;
      if (disp < INT32_MIN || disp > INT32_MAX) {
        return 1;
      }
      if (foff > out->len || out->len - foff < 4u) {
        return 1;
      }
      buf_patch32(out, foff, (uint32_t)(int32_t)disp);
    } else if (r->kind == SP_RELOC_ABS64) {
      uint64_t v = target + (uint64_t)r->addend;
      if (foff > out->len || out->len - foff < 8u) {
        return 1;
      }
      buf_patch64(out, foff, v);
    } else if (r->kind == SP_RELOC_ABS32) {
      uint64_t v = target + (uint64_t)r->addend;
      if (v > UINT32_MAX || foff > out->len || out->len - foff < 4u) {
        return 1;
      }
      buf_patch32(out, foff, (uint32_t)v);
    } else {
      return 1;
    }
    if (out->oom) {
      return 1;
    }
  }
  return 0;
}

int direct_x64_emit_executable_min_size_ex(const LangIrModule *mod,
                                           uint8_t **out_buf,
                                           size_t *out_len,
                                           LangIrIssueList *issues,
                                           DirectX64SizeStats *stats) {
  if (out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0u;
  if (stats != NULL) {
    memset(stats, 0, sizeof(*stats));
  }
  if (mod == NULL) {
    return 1;
  }
#if defined(__GNUC__)
  if (size_pass_run == NULL || size_pass_result_init == NULL ||
      size_pass_result_free == NULL) {
    return direct_x64_emit_executable(mod, out_buf, out_len, issues);
  }
#endif
  Cg cg;
  if (cg_build(mod, issues, &cg, 1, 1, 0, 1) != 0) {
    return 1;
  }
  int rc = 1;
  size_t nseg = cg.n_csegs;
  size_t nd = cg.n_dsyms;
  SpSection secs[3];
  memset(secs, 0, sizeof(secs));
  secs[0].name = "text";
  secs[0].kind = SP_SECTION_CODE;
  secs[0].alignment = 16u;
  secs[0].flags = 0u;
  secs[1].name = "rodata";
  secs[1].kind = SP_SECTION_RODATA;
  secs[1].alignment = 1u;
  secs[1].flags = 0u;
  secs[2].name = "data";
  secs[2].kind = SP_SECTION_DATA;
  secs[2].alignment = 8u;
  secs[2].flags = 0u;
  SpFunction *funcs = (SpFunction *)calloc(nseg == 0 ? 1u : nseg,
                                           sizeof(SpFunction));
  SpConstant *consts = (SpConstant *)calloc(nd == 0 ? 1u : nd,
                                            sizeof(SpConstant));
  uint8_t **owned = (uint8_t **)calloc(nd == 0 ? 1u : nd, sizeof(uint8_t *));
  size_t *fcnt = (size_t *)calloc(nseg == 0 ? 1u : nseg, sizeof(size_t));
  size_t *fstart = (size_t *)calloc(nseg + 1u, sizeof(size_t));
  size_t *fcursor = (size_t *)calloc(nseg == 0 ? 1u : nseg, sizeof(size_t));
  size_t *ccnt = (size_t *)calloc(nd == 0 ? 1u : nd, sizeof(size_t));
  size_t *cstart = (size_t *)calloc(nd + 1u, sizeof(size_t));
  size_t *ccursor = (size_t *)calloc(nd == 0 ? 1u : nd, sizeof(size_t));
  SpReloc *frel = NULL;
  SpReloc *crel = NULL;
  size_t *sec_base = NULL;
  uint64_t *fv = NULL;
  uint64_t *cv = NULL;
  Buf out;
  memset(&out, 0, sizeof(out));
  SpResult res;
  int res_ready = 0;
  if (funcs == NULL || consts == NULL || owned == NULL || fcnt == NULL ||
      fstart == NULL || fcursor == NULL || ccnt == NULL || cstart == NULL ||
      ccursor == NULL) {
    cg_fail(&cg, "out of memory emitting size-pass executable");
    goto min_done;
  }
  if (nseg > (size_t)SP_NO_INDEX - 1u || nd > (size_t)SP_NO_INDEX - 1u) {
    cg_fail(&cg, "too many direct sections for size pass");
    goto min_done;
  }
  /* Validate and count code fixups. */
  for (size_t i = 0; i < cg.n_fixups; i++) {
    int sseg = -1;
    if (min_fixup_reloc(&cg, &cg.fixups[i], &sseg, NULL) != 0) {
      goto min_done;
    }
    if (sseg < 0 || (size_t)sseg >= nseg) {
      cg_fail(&cg, "fixup segment index out of range");
      goto min_done;
    }
    fcnt[sseg]++;
  }
  size_t total_frel = 0u;
  for (size_t i = 0; i < nseg; i++) {
    fstart[i] = total_frel;
    if (fcnt[i] > SIZE_MAX - total_frel) {
      cg_fail(&cg, "relocation count overflow");
      goto min_done;
    }
    total_frel += fcnt[i];
  }
  fstart[nseg] = total_frel;
  if (total_frel > 0u) {
    frel = (SpReloc *)calloc(total_frel, sizeof(SpReloc));
    if (frel == NULL) {
      cg_fail(&cg, "out of memory emitting size-pass executable");
      goto min_done;
    }
  }
  for (size_t i = 0; i < cg.n_fixups; i++) {
    int sseg = -1;
    SpReloc rel;
    memset(&rel, 0, sizeof(rel));
    if (min_fixup_reloc(&cg, &cg.fixups[i], &sseg, &rel) != 0) {
      goto min_done;
    }
    size_t idx = fstart[sseg] + fcursor[sseg]++;
    frel[idx] = rel;
  }
  /* Validate and count data relocations. */
  for (size_t i = 0; i < cg.n_drelocs; i++) {
    const DataReloc *dr = &cg.drelocs[i];
    if (dr->target_code) {
      if (dr->target < 0 || (size_t)dr->target >= cg.n_csyms) {
        cg_fail(&cg, "data relocation target out of range");
        goto min_done;
      }
    } else if (dr->target < 0 || (size_t)dr->target >= nd) {
      cg_fail(&cg, "data relocation target out of range");
      goto min_done;
    }
    int owner = -1;
    for (size_t d = 0; d < nd; d++) {
      const DataSym *ds = &cg.dsyms[d];
      if (ds->sec != dr->sec) {
        continue;
      }
      if (dr->off >= ds->off && dr->off - ds->off <= ds->size &&
          ds->size - (dr->off - ds->off) >= 8u) {
        owner = (int)d;
        break;
      }
    }
    if (owner < 0) {
      cg_fail(&cg, "data relocation outside data symbol");
      goto min_done;
    }
    ccnt[owner]++;
  }
  size_t total_crel = 0u;
  for (size_t i = 0; i < nd; i++) {
    cstart[i] = total_crel;
    if (ccnt[i] > SIZE_MAX - total_crel) {
      cg_fail(&cg, "data relocation count overflow");
      goto min_done;
    }
    total_crel += ccnt[i];
  }
  cstart[nd] = total_crel;
  if (total_crel > 0u) {
    crel = (SpReloc *)calloc(total_crel, sizeof(SpReloc));
    if (crel == NULL) {
      cg_fail(&cg, "out of memory emitting size-pass executable");
      goto min_done;
    }
  }
  for (size_t i = 0; i < cg.n_drelocs; i++) {
    const DataReloc *dr = &cg.drelocs[i];
    int owner = -1;
    for (size_t d = 0; d < nd; d++) {
      const DataSym *ds = &cg.dsyms[d];
      if (ds->sec != dr->sec) {
        continue;
      }
      if (dr->off >= ds->off && dr->off - ds->off <= ds->size &&
          ds->size - (dr->off - ds->off) >= 8u) {
        owner = (int)d;
        break;
      }
    }
    if (owner < 0) {
      cg_fail(&cg, "data relocation outside data symbol");
      goto min_done;
    }
    size_t idx = cstart[owner] + ccursor[owner]++;
    SpReloc *r = &crel[idx];
    memset(r, 0, sizeof(*r));
    r->offset = dr->off - cg.dsyms[owner].off;
    r->kind = SP_RELOC_ABS64;
    if (dr->target_code) {
      const CodeSym *cs = &cg.csyms[dr->target];
      size_t tlocal = 0;
      int tseg = cg_code_seg_for_off(&cg, cs->off, &tlocal);
      if (tseg < 0) {
        cg_fail(&cg, "data relocation code target outside segments");
        goto min_done;
      }
      r->target_kind = SP_TARGET_FUNCTION;
      r->target_index = (uint32_t)tseg;
      r->addend = (int64_t)tlocal + dr->addend;
    } else {
      r->target_kind = SP_TARGET_CONSTANT;
      r->target_index = (uint32_t)dr->target;
      r->addend = dr->addend;
    }
  }

  /* Populate the size_pass function model. */
  for (size_t i = 0; i < nseg; i++) {
    const CodeSeg *seg = &cg.csegs[i];
    size_t end = cg_code_seg_end(&cg, i);
    if (seg->start > cg.code.len || end > cg.code.len ||
        end < seg->start) {
      cg_fail(&cg, "internal code segment range invalid");
      goto min_done;
    }
    funcs[i].name = seg->name;
    funcs[i].section = 0u;
    funcs[i].code = cg.code.data + seg->start;
    funcs[i].code_len = end - seg->start;
    funcs[i].alignment = 1u;
    if (fcnt[i] > 0u) {
      funcs[i].relocs = &frel[fstart[i]];
      funcs[i].reloc_count = fcnt[i];
    }
  }
  /* Populate the size_pass constant model. */
  for (size_t i = 0; i < nd; i++) {
    const DataSym *ds = &cg.dsyms[i];
    const Buf *src = &cg.secs[ds->sec];
    SpConstant *c = &consts[i];
    c->name = ds->name;
    c->section = ds->sec == SEC_RODATA ? 1u : 2u;
    c->kind = ds->sec == SEC_RODATA ? SP_CONST_STRING : SP_CONST_BLOB;
    c->alignment = ds->align > UINT32_MAX ? UINT32_MAX
                                           : (uint32_t)ds->align;
    if (ds->off > src->len || ds->size > src->len - ds->off) {
      cg_fail(&cg, "internal data symbol range invalid");
      goto min_done;
    }
    if (ds->sec == SEC_BSS) {
      /* Mutable zero-initialized storage must never merge with another
       * zero-initialized constant: append a unique 4-byte tag after the
       * actual zero bytes (unreachable to generated code). */
      size_t len = ds->size + 4u;
      uint8_t *buf = (uint8_t *)calloc(len == 0 ? 1u : len, 1u);
      if (buf == NULL) {
        cg_fail(&cg, "out of memory emitting size-pass executable");
        goto min_done;
      }
      uint32_t tag = (uint32_t)(i + 1u);
      for (unsigned k = 0; k < 4u; k++) {
        buf[ds->size + k] = (uint8_t)((tag >> (8u * k)) & 0xffu);
      }
      owned[i] = buf;
      c->data = buf;
      c->len = len;
    } else {
      c->data = ds->size > 0u ? src->data + ds->off : NULL;
      c->len = ds->size;
    }
    if (ccnt[i] > 0u) {
      c->relocs = &crel[cstart[i]];
      c->reloc_count = ccnt[i];
    }
  }
  int start_csym = cg_codesym_lookup(&cg, "_start");
  if (start_csym < 0 || !cg.csyms[start_csym].defined) {
    cg_fail(&cg, "missing _start entry symbol");
    goto min_done;
  }
  size_t entry_local = 0;
  int entry_seg =
      cg_code_seg_for_off(&cg, cg.csyms[start_csym].off, &entry_local);
  if (entry_seg < 0) {
    cg_fail(&cg, "missing _start entry segment");
    goto min_done;
  }
  SpInput input;
  memset(&input, 0, sizeof(input));
  input.sections = secs;
  input.section_count = 3u;
  input.functions = funcs;
  input.function_count = nseg;
  input.constants = consts;
  input.constant_count = nd;
  input.symbols = NULL;
  input.symbol_count = 0u;
  input.entry_function = (uint32_t)entry_seg;

  size_pass_result_init(&res);
  res_ready = 1;
  int sp = size_pass_run(&input, &res);
  if (sp != SP_OK) {
    if (sp == SP_ERR_NOMEM) {
      cg_fail(&cg, "out of memory in section size pass");
    } else {
      cg_fail(&cg, "section size pass rejected direct model");
    }
    goto min_done;
  }
  if (res.report.input_function_count == 0u) {
    cg_fail(&cg, "section size pass produced no functions");
    goto min_done;
  }
  if (res.entry_output_function == SP_NO_INDEX ||
      (size_t)res.entry_output_function >= res.function_count) {
    cg_fail(&cg, "section size pass removed entry function");
    goto min_done;
  }
  int code_o = -1;
  int rodata_o = -1;
  int data_o = -1;
  for (size_t i = 0; i < res.section_count; i++) {
    if (res.sections[i].kind == SP_SECTION_CODE && code_o < 0) {
      code_o = (int)i;
    } else if (res.sections[i].kind == SP_SECTION_RODATA && rodata_o < 0) {
      rodata_o = (int)i;
    } else if (res.sections[i].kind == SP_SECTION_DATA && data_o < 0) {
      data_o = (int)i;
    }
  }
  if (code_o < 0) {
    cg_fail(&cg, "section size pass produced no code section");
    goto min_done;
  }
  const SpOutputSection *code_os = &res.sections[code_o];
  if (code_os->offset != 0u) {
    cg_fail(&cg, "unexpected code section offset from size pass");
    goto min_done;
  }
  size_t phnum = data_o >= 0 ? 2u : 1u;
  size_t hdr_end = 64u + phnum * 56u;
  size_t code_align = code_os->alignment == 0u ? 1u
                                               : (size_t)code_os->alignment;
  /* section offsets are aligned relative to image offset 0; align the
   * common file base to every R+X section's alignment so shifting by
   * code_file_base preserves each item's required alignment. */
  size_t file_align = code_align;
  if (rodata_o >= 0) {
    size_t ro_align = res.sections[rodata_o].alignment == 0u
                          ? 1u
                          : (size_t)res.sections[rodata_o].alignment;
    if (ro_align > file_align) {
      file_align = ro_align;
    }
  }
  size_t code_file_base = align_up(hdr_end, file_align);
  if (code_file_base < hdr_end) {
    cg_fail(&cg, "executable layout overflow");
    goto min_done;
  }
  size_t code_seg_end = code_file_base + (size_t)code_os->size;
  int sections_count = (int)res.section_count;
  sec_base = (size_t *)calloc(res.section_count == 0u ? 1u :
                              res.section_count, sizeof(size_t));
  fv = (uint64_t *)calloc(res.function_count == 0u ? 1u :
                          res.function_count, sizeof(uint64_t));
  cv = (uint64_t *)calloc(res.constant_count == 0u ? 1u :
                          res.constant_count, sizeof(uint64_t));
  if (sec_base == NULL || fv == NULL || cv == NULL) {
    cg_fail(&cg, "out of memory emitting size-pass executable");
    goto min_done;
  }
  sec_base[code_o] = code_file_base;
  if (rodata_o >= 0) {
    const SpOutputSection *ros = &res.sections[rodata_o];
    if (ros->offset < code_os->offset) {
      cg_fail(&cg, "invalid section order from size pass");
      goto min_done;
    }
    size_t rel = (size_t)(ros->offset - code_os->offset);
    if (code_file_base > SIZE_MAX - rel) {
      cg_fail(&cg, "executable layout overflow");
      goto min_done;
    }
    sec_base[rodata_o] = code_file_base + rel;
    if (ros->size > SIZE_MAX - sec_base[rodata_o]) {
      cg_fail(&cg, "executable layout overflow");
      goto min_done;
    }
    code_seg_end = sec_base[rodata_o] + (size_t)ros->size;
  }
  size_t data_file_base = 0u;
  size_t total_len = code_seg_end;
  if (data_o >= 0) {
    const SpOutputSection *dos = &res.sections[data_o];
    size_t data_align = dos->alignment == 0u ? 0x1000u
                                             : (size_t)dos->alignment;
    if (data_align < 0x1000u) {
      data_align = 0x1000u;
    }
    data_file_base = align_up(code_seg_end, data_align);
    if (data_file_base < code_seg_end) {
      cg_fail(&cg, "executable layout overflow");
      goto min_done;
    }
    sec_base[data_o] = data_file_base;
    if (dos->size > SIZE_MAX - data_file_base) {
      cg_fail(&cg, "executable layout overflow");
      goto min_done;
    }
    total_len = data_file_base + (size_t)dos->size;
  }
  if (total_len < hdr_end) {
    total_len = hdr_end;
  }
  if (buf_zeros(&out, total_len) != 0) {
    cg_fail(&cg, "out of memory emitting size-pass executable");
    goto min_done;
  }
  for (int si = 0; si < sections_count; si++) {
    if (si != code_o && si != rodata_o && si != data_o) {
      continue;
    }
    const SpOutputSection *os = &res.sections[si];
    if (sec_base[si] > out.len ||
        (size_t)os->size > out.len - sec_base[si]) {
      cg_fail(&cg, "section size pass layout exceeds image");
      goto min_done;
    }
  }
  for (size_t fi = 0; fi < res.function_count; fi++) {
    const SpOutputFunction *of = &res.functions[fi];
    if (of->output_section >= res.section_count ||
        of->input_index >= nseg ||
        funcs[of->input_index].code_len != of->size) {
      cg_fail(&cg, "section size pass function layout invalid");
      goto min_done;
    }
    const SpOutputSection *os = &res.sections[of->output_section];
    if (of->offset > (size_t)os->size ||
        of->size > (size_t)os->size - of->offset) {
      cg_fail(&cg, "section size pass function offset invalid");
      goto min_done;
    }
    size_t foff = sec_base[of->output_section] + of->offset;
    if (foff > out.len || of->size > out.len - foff) {
      cg_fail(&cg, "section size pass function image invalid");
      goto min_done;
    }
    if (of->size > 0u) {
      memcpy(out.data + foff, funcs[of->input_index].code, of->size);
    }
    fv[fi] = (uint64_t)DIRECT_X64_BASE_VADDR + (uint64_t)foff;
  }
  for (size_t ci = 0; ci < res.constant_count; ci++) {
    const SpOutputConstant *oc = &res.constants[ci];
    if (oc->output_section >= res.section_count ||
        oc->input_index >= nd || consts[oc->input_index].len != oc->size) {
      cg_fail(&cg, "section size pass constant layout invalid");
      goto min_done;
    }
    const SpOutputSection *os = &res.sections[oc->output_section];
    if (oc->offset > (size_t)os->size ||
        oc->size > (size_t)os->size - oc->offset) {
      cg_fail(&cg, "section size pass constant offset invalid");
      goto min_done;
    }
    size_t coff = sec_base[oc->output_section] + oc->offset;
    if (coff > out.len || oc->size > out.len - coff) {
      cg_fail(&cg, "section size pass constant image invalid");
      goto min_done;
    }
    if (oc->size > 0u) {
      memcpy(out.data + coff, consts[oc->input_index].data, oc->size);
    }
    cv[ci] = (uint64_t)DIRECT_X64_BASE_VADDR + (uint64_t)coff;
  }
  for (size_t fi = 0; fi < res.function_count; fi++) {
    const SpOutputFunction *of = &res.functions[fi];
    if (of->reloc_count > 0u &&
        min_apply_relocs(&out, of->relocs, of->reloc_count, fv[fi],
                         (uint64_t)DIRECT_X64_BASE_VADDR, fv,
                         res.function_count, cv, res.constant_count) != 0) {
      cg_fail(&cg, "section size pass function relocation failed");
      goto min_done;
    }
  }
  for (size_t ci = 0; ci < res.constant_count; ci++) {
    const SpOutputConstant *oc = &res.constants[ci];
    if (oc->reloc_count > 0u &&
        min_apply_relocs(&out, oc->relocs, oc->reloc_count, cv[ci],
                         (uint64_t)DIRECT_X64_BASE_VADDR, fv,
                         res.function_count, cv, res.constant_count) != 0) {
      cg_fail(&cg, "section size pass constant relocation failed");
      goto min_done;
    }
  }
  uint64_t entry = fv[res.entry_output_function];
  static const uint8_t hdr[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0,
                                  0,    0,   0,   0,   0, 0, 0, 0};
  memcpy(out.data, hdr, sizeof(hdr));
  buf_patch16(&out, 16u, 2u);  /* ET_EXEC */
  buf_patch16(&out, 18u, 62u); /* EM_X86_64 */
  buf_patch32(&out, 20u, 1u);
  buf_patch64(&out, 24u, entry);
  buf_patch64(&out, 32u, 64u);
  buf_patch64(&out, 40u, 0u);
  buf_patch32(&out, 48u, 0u);
  buf_patch16(&out, 52u, 64u);
  buf_patch16(&out, 54u, 56u);
  buf_patch16(&out, 56u, (uint16_t)phnum);
  buf_patch16(&out, 58u, 0u);
  buf_patch16(&out, 60u, 0u);
  buf_patch16(&out, 62u, 0u);
  size_t ph0 = 64u;
  buf_patch32(&out, ph0 + 0u, 1u);
  buf_patch32(&out, ph0 + 4u, 5u);
  buf_patch64(&out, ph0 + 8u, 0u);
  buf_patch64(&out, ph0 + 16u, (uint64_t)DIRECT_X64_BASE_VADDR);
  buf_patch64(&out, ph0 + 24u, (uint64_t)DIRECT_X64_BASE_VADDR);
  buf_patch64(&out, ph0 + 32u, (uint64_t)code_seg_end);
  buf_patch64(&out, ph0 + 40u, (uint64_t)code_seg_end);
  buf_patch64(&out, ph0 + 48u, 0x1000u);
  if (data_o >= 0) {
    const SpOutputSection *dos = &res.sections[data_o];
    size_t ph1 = 64u + 56u;
    buf_patch32(&out, ph1 + 0u, 1u);
    buf_patch32(&out, ph1 + 4u, 6u);
    buf_patch64(&out, ph1 + 8u, (uint64_t)data_file_base);
    buf_patch64(&out, ph1 + 16u,
                (uint64_t)DIRECT_X64_BASE_VADDR +
                    (uint64_t)data_file_base);
    buf_patch64(&out, ph1 + 24u,
                (uint64_t)DIRECT_X64_BASE_VADDR +
                    (uint64_t)data_file_base);
    buf_patch64(&out, ph1 + 32u, (uint64_t)dos->size);
    buf_patch64(&out, ph1 + 40u, (uint64_t)dos->size);
    buf_patch64(&out, ph1 + 48u, 0x1000u);
  }
  if (out.oom || cg.failed) {
    cg_fail(&cg, "failed to emit size-pass executable");
    goto min_done;
  }
  if (stats != NULL) {
    min_size_stats_fill(&res, cg.proof_checks_elided, cg.tail_calls_native,
                        cg.isel_peepholes,
                        cg.isel_peephole_saved_bytes, cg.loops_vectorized,
                        cg.vector_packed_elements, cg.vector_tail_elements,
                        cg.vector_loop_bytes, cg.vector_avx2_loops,
                        cg.vector_avx2_packed_elements,
                        cg.vector_avx2_loop_bytes, cg.vector_reduction_loops,
                        cg.vector_reduction_elements, stats);
  }
  *out_buf = out.data;
  *out_len = out.len;
  memset(&out, 0, sizeof(out));
  rc = 0;

min_done:
  buf_free(&out);
  if (res_ready) {
    size_pass_result_free(&res);
  }
  if (owned != NULL) {
    for (size_t i = 0; i < nd; i++) {
      free(owned[i]);
    }
  }
  free(owned);
  free(funcs);
  free(consts);
  free(fcnt);
  free(fstart);
  free(fcursor);
  free(ccnt);
  free(cstart);
  free(ccursor);
  free(frel);
  free(crel);
  free(sec_base);
  free(fv);
  free(cv);
  if (rc != 0) {
    if (!cg.failed) {
      cg_fail(&cg, "failed to emit size-pass executable");
    }
  }
  cg_free(&cg);
  return rc;
}

int direct_x64_emit_executable_min_size(const LangIrModule *mod,
                                        uint8_t **out_buf, size_t *out_len,
                                        LangIrIssueList *issues) {
  return direct_x64_emit_executable_min_size_ex(mod, out_buf, out_len,
                                                issues, NULL);
}

/* ---------------------------------------------------------------------- */
/* Public API                                                             */
/* ---------------------------------------------------------------------- */

int direct_x64_emit_asm(const LangIrModule *mod, FILE *out,
                        LangIrIssueList *issues) {
  if (mod == NULL || out == NULL) {
    return 1;
  }
  Cg cg;
  if (cg_build(mod, issues, &cg, 1, 1, 0, 0) != 0) {
    return 1;
  }
  int rc = cg_write_asm(&cg, out);
  if (rc != 0 && issues != NULL) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "direct x64 backend: failed to write assembly");
  }
  cg_free(&cg);
  return rc;
}

int direct_x64_emit_object_ex(const LangIrModule *mod, int include_startup,
                              uint8_t **out_buf, size_t *out_len,
                              LangIrIssueList *issues) {
  if (mod == NULL || out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0;
  Cg cg;
  if (cg_build(mod, issues, &cg, include_startup ? 1 : 0,
               include_startup ? 1 : 0, 0, 0) != 0) {
    return 1;
  }
  int rc = cg_write_object(&cg, out_buf, out_len);
  cg_free(&cg);
  return rc;
}

int direct_x64_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                           size_t *out_len, LangIrIssueList *issues) {
  return direct_x64_emit_object_ex(mod, 0, out_buf, out_len, issues);
}

int direct_x64_emit_object_runtime(const LangIrModule *mod,
                                   int include_startup, int shared_runtime,
                                   uint8_t **out_buf, size_t *out_len,
                                   LangIrIssueList *issues) {
  if (mod == NULL || out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0;
  Cg cg;
  if (cg_build(mod, issues, &cg, include_startup ? 1 : 0,
               include_startup ? 1 : 0, shared_runtime ? 1 : 0, 0) != 0) {
    return 1;
  }
  int rc = cg_write_object(&cg, out_buf, out_len);
  cg_free(&cg);
  return rc;
}

int direct_x64_emit_executable_stats(const LangIrModule *mod,
                                     uint8_t **out_buf, size_t *out_len,
                                     LangIrIssueList *issues,
                                     DirectX64SizeStats *stats) {
  if (stats != NULL) {
    memset(stats, 0, sizeof(*stats));
  }
  if (mod == NULL || out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0;
  Cg cg;
  if (cg_build(mod, issues, &cg, 1, 1, 0, 0) != 0) {
    return 1;
  }
  int rc = cg_write_executable(&cg, out_buf, out_len);
  if (rc == 0 && stats != NULL) {
    stats->proof_checks_elided = cg.proof_checks_elided;
    stats->tail_calls_native = cg.tail_calls_native;
    stats->isel_peepholes = cg.isel_peepholes;
    stats->isel_peephole_saved_bytes = cg.isel_peephole_saved_bytes;
    stats->loops_vectorized = cg.loops_vectorized;
    stats->vector_packed_elements = cg.vector_packed_elements;
    stats->vector_tail_elements = cg.vector_tail_elements;
    stats->vector_loop_bytes = cg.vector_loop_bytes;
    stats->vector_avx2_loops = cg.vector_avx2_loops;
    stats->vector_avx2_packed_elements = cg.vector_avx2_packed_elements;
    stats->vector_avx2_loop_bytes = cg.vector_avx2_loop_bytes;
    stats->vector_reduction_loops = cg.vector_reduction_loops;
    stats->vector_reduction_elements = cg.vector_reduction_elements;
  }
  cg_free(&cg);
  return rc;
}

int direct_x64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                               size_t *out_len, LangIrIssueList *issues) {
  return direct_x64_emit_executable_stats(mod, out_buf, out_len, issues,
                                          NULL);
}

void direct_x64_free(uint8_t *buf) {
  free(buf);
}

