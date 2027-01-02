/* Test harness for the direct x86-64 backend.
 *
 * Usage:
 *   direct_harness emit-ir  <in.lore> [opt]
 *   direct_harness emit-asm <in.lore> [opt]
 *   direct_harness emit-obj <in.lore> <out.o> [opt]
 *   direct_harness emit-exe <in.lore> <out> [opt]
 *   direct_harness xmm-high-probe
 *   direct_harness analyze <malformed-case>
 *   direct_harness malformed <malformed-case>
 *   direct_harness debug-edge-obj <out.o>
 *   direct_harness debug-edge-exe <out>
 *   direct_harness alloc-overflow <wrap|mmap> <out>
 */
#include "backend/direct_x64.h"
#include "frontend/frontend.h"
#include "frontend/loader.h"
#include "ir/ir.h"
#include "ir/optimize.h"
#include "ir/verify.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
#endif

static int read_file(const char *path, char **out, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    fprintf(stderr, "harness: cannot open '%s'\n", path);
    return 1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return 1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return 1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return 1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return 1;
  }
  if (len > 0 && fread(buf, 1, len, f) != len) {
    free(buf);
    fclose(f);
    return 1;
  }
  fclose(f);
  buf[len] = '\0';
  *out = buf;
  *out_len = len;
  return 0;
}

static int write_file(const char *path, const uint8_t *data, size_t len) {
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    fprintf(stderr, "harness: cannot create '%s'\n", path);
    return 1;
  }
  if (len > 0 && fwrite(data, 1, len, f) != len) {
    fclose(f);
    return 1;
  }
  return fclose(f) == 0 ? 0 : 1;
}

static int compile_ir(const char *path, int opt, LangIrModule **out_ir) {
  *out_ir = NULL;
  char *src = NULL;
  size_t src_len = 0;
  if (read_file(path, &src, &src_len) != 0) {
    return 2;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  if (lang_program_load_source(path, src, src_len, &prog, &diag) != 0) {
    lang_diag_render_human(stderr, &diag, src, src_len);
    free(src);
    return 1;
  }
  LangModule *mod = lang_program_module(prog);
  if (lang_ir_inject_builtins(mod) != 0) {
    fprintf(stderr, "harness: failed to inject builtins\n");
    lang_program_free(prog);
    free(src);
    return 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    lang_diag_render_human(stderr, &diag, src, src_len);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  if (lang_ir_lower_module(mod, src, src_len, &irm, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  lang_program_free(prog);
  free(src);
  lang_ir_issues_init(&issues);
  if (lang_ir_verify_module(irm, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return 1;
  }
  if (opt >= 1) {
    if (lang_ir_optimize_module(irm, opt, &issues) != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  lang_ir_issues_free(&issues);
  *out_ir = irm;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Synthetic IR builder for analyzer/debug-line edge cases                */
/* ---------------------------------------------------------------------- */

static char *synth_strdup(const char *s) {
  size_t n = strlen(s) + 1u;
  char *p = (char *)malloc(n);
  if (p != NULL) {
    memcpy(p, s, n);
  }
  return p;
}

static LangIrModule *synth_new_module(const char *fn_name, uint32_t ret_type,
                                      size_t n_labels, size_t n_instrs) {
  LangIrModule *m = (LangIrModule *)calloc(1, sizeof(*m));
  if (m == NULL) {
    return NULL;
  }
  m->cap_types = 16u;
  m->types = (LangIrType *)calloc(m->cap_types, sizeof(LangIrType));
  m->cap_funcs = 1u;
  m->funcs = (LangIrFunction *)calloc(1u, sizeof(LangIrFunction));
  if (m->types == NULL || m->funcs == NULL) {
    free(m->types);
    free(m->funcs);
    free(m);
    return NULL;
  }
  for (unsigned i = 0; i < LANG_IR_PRIM_COUNT; i++) {
    m->types[i].kind = (LangIrTypeKind)i;
    m->types[i].elem = LANG_IR_NO_INDEX;
    m->types[i].len = 0;
  }
  m->n_types = LANG_IR_PRIM_COUNT;
  m->n_funcs = 1u;
  LangIrFunction *fn = &m->funcs[0];
  fn->name = synth_strdup(fn_name);
  fn->instrs = (LangIrInstr *)calloc(n_instrs == 0 ? 1u : n_instrs,
                                     sizeof(LangIrInstr));
  if (fn->name == NULL || fn->instrs == NULL) {
    free(fn->name);
    free(fn->instrs);
    free(m->funcs);
    free(m->types);
    free(m);
    return NULL;
  }
  fn->is_extern = 0;
  fn->ret_type = ret_type;
  fn->n_labels = (uint32_t)n_labels;
  fn->n_instrs = n_instrs;
  for (size_t i = 0; i < n_instrs; i++) {
    fn->instrs[i].op = LIR_NOP;
    fn->instrs[i].type = LANG_IR_NO_INDEX;
    fn->instrs[i].a = 0;
    fn->instrs[i].b = 0;
    fn->instrs[i].line = 1;
    fn->instrs[i].col = 1;
  }
  return m;
}

static void synth_set(LangIrModule *m, size_t i, LangIrOp op, uint32_t type,
                      uint32_t a, uint64_t line) {
  LangIrInstr *in = &m->funcs[0].instrs[i];
  in->op = op;
  in->type = type;
  in->a = a;
  in->line = (uint32_t)line;
  in->col = 1u;
}

/* Build malformed modules covering the direct stack analyzer's fail-closed
 * diagnostics: stack underflow, operand type mismatch, bad call target, bad
 * builtin, out-of-range/unresolved/duplicate labels. */
static LangIrModule *build_malformed_module(const char *name) {
  if (name == NULL) {
    return NULL;
  }
  if (strcmp(name, "underflow") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) {
      return NULL;
    }
    synth_set(m, 0, LIR_POP, LANG_IR_NO_INDEX, 0, 1);
    synth_set(m, 1, LIR_PUSH_I32, LIR_T_I32, 0, 2);
    m->funcs[0].instrs[1].i64 = 7;
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0, 2);
    return m;
  }
  if (strcmp(name, "type-mismatch") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 4);
    if (m == NULL) {
      return NULL;
    }
    synth_set(m, 0, LIR_PUSH_I32, LIR_T_I32, 0, 1);
    m->funcs[0].instrs[0].i64 = 1;
    synth_set(m, 1, LIR_PUSH_I32, LIR_T_I32, 0, 1);
    m->funcs[0].instrs[1].i64 = 2;
    synth_set(m, 2, LIR_ADD, LIR_T_F64, 0, 1);
    synth_set(m, 3, LIR_RET, LIR_T_I32, 0, 1);
    m->funcs[0].instrs[3].i64 = 0;
    return m;
  }
  if (strcmp(name, "bad-call") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 4);
    if (m == NULL) {
      return NULL;
    }
    synth_set(m, 0, LIR_PUSH_I32, LIR_T_I32, 0, 1);
    m->funcs[0].instrs[0].i64 = 1;
    synth_set(m, 1, LIR_CALL, LIR_T_I32, 99u, 1);
    m->funcs[0].instrs[1].b = 1u;
    synth_set(m, 2, LIR_PUSH_I32, LIR_T_I32, 0, 2);
    synth_set(m, 3, LIR_RET, LIR_T_I32, 0, 2);
    return m;
  }
  if (strcmp(name, "bad-builtin") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) {
      return NULL;
    }
    synth_set(m, 0, LIR_CALL_BUILTIN, LIR_T_VOID, 999u, 1);
    synth_set(m, 1, LIR_PUSH_I32, LIR_T_I32, 0, 2);
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0, 2);
    return m;
  }
  if (strcmp(name, "bad-label") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) {
      return NULL;
    }
    synth_set(m, 0, LIR_JMP, LANG_IR_NO_INDEX, 0u, 1);
    synth_set(m, 1, LIR_PUSH_I32, LIR_T_I32, 0, 2);
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0, 2);
    return m;
  }
  if (strcmp(name, "unresolved-label") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 1, 3);
    if (m == NULL) {
      return NULL;
    }
    synth_set(m, 0, LIR_JMP, LANG_IR_NO_INDEX, 0u, 1);
    synth_set(m, 1, LIR_PUSH_I32, LIR_T_I32, 0, 2);
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0, 2);
    return m;
  }
  if (strcmp(name, "duplicate-label") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 1, 4);
    if (m == NULL) {
      return NULL;
    }
    synth_set(m, 0, LIR_LABEL, LANG_IR_NO_INDEX, 0u, 1);
    synth_set(m, 1, LIR_LABEL, LANG_IR_NO_INDEX, 0u, 2);
    synth_set(m, 2, LIR_PUSH_I32, LIR_T_I32, 0, 3);
    synth_set(m, 3, LIR_RET, LIR_T_I32, 0, 3);
    return m;
  }
  return NULL;
}

/* Valid module whose trailing reachable instructions (POP/LABEL/NOP) emit
 * no code and whose post-RET unreachable tail is also zero-code, exercising
 * debug-line row collection and sequence-end clamping. */
static LangIrModule *build_debug_edge_module(void) {
  LangIrModule *m = synth_new_module("main", LIR_T_I32, 2, 9);
  if (m == NULL) {
    return NULL;
  }
  synth_set(m, 0, LIR_PUSH_I32, LIR_T_I32, 0, 10);
  m->funcs[0].instrs[0].i64 = 7;
  synth_set(m, 1, LIR_POP, LANG_IR_NO_INDEX, 0, 11);
  synth_set(m, 2, LIR_LABEL, LANG_IR_NO_INDEX, 0, 12);
  synth_set(m, 3, LIR_NOP, LANG_IR_NO_INDEX, 0, 13);
  synth_set(m, 4, LIR_PUSH_I32, LIR_T_I32, 0, 14);
  m->funcs[0].instrs[4].i64 = 0;
  synth_set(m, 5, LIR_RET, LIR_T_I32, 0, 14);
  /* Unreachable zero-code tail after RET (label/push/pop/nop). */
  synth_set(m, 6, LIR_LABEL, LANG_IR_NO_INDEX, 1, 90);
  synth_set(m, 7, LIR_NOP, LANG_IR_NO_INDEX, 0, 91);
  synth_set(m, 8, LIR_NOP, LANG_IR_NO_INDEX, 0, 92);
  return m;
}

/* Synthetic executable that calls the runtime allocator __lang_rt_alloc
 * with a size that either wraps the +7/-8 alignment ("wrap") or exceeds any
 * possible mapping ("mmap"), exercising the runtime OOM trap path. */
static LangIrModule *build_alloc_case_module(const char *kind) {
  int wrap = kind != NULL && strcmp(kind, "wrap") == 0;
  if (!wrap && (kind == NULL || strcmp(kind, "mmap") != 0)) {
    return NULL;
  }
  LangIrModule *m = (LangIrModule *)calloc(1, sizeof(*m));
  if (m == NULL) {
    return NULL;
  }
  m->cap_types = 16u;
  m->types = (LangIrType *)calloc(m->cap_types, sizeof(LangIrType));
  m->cap_funcs = 2u;
  m->funcs = (LangIrFunction *)calloc(2u, sizeof(LangIrFunction));
  if (m->types == NULL || m->funcs == NULL) {
    free(m->types);
    free(m->funcs);
    free(m);
    return NULL;
  }
  for (unsigned i = 0; i < LANG_IR_PRIM_COUNT; i++) {
    m->types[i].kind = (LangIrTypeKind)i;
    m->types[i].elem = LANG_IR_NO_INDEX;
    m->types[i].len = 0;
  }
  m->n_types = LANG_IR_PRIM_COUNT;
  m->n_funcs = 2u;
  LangIrFunction *alloc = &m->funcs[0];
  alloc->name = synth_strdup("__lang_rt_alloc");
  alloc->param_types = (uint32_t *)calloc(1u, sizeof(uint32_t));
  alloc->is_extern = 1;
  alloc->ret_type = LIR_T_I64;
  alloc->n_params = 1u;
  LangIrFunction *main_fn = &m->funcs[1];
  main_fn->name = synth_strdup("main");
  main_fn->ret_type = LIR_T_I32;
  main_fn->n_instrs = 5u;
  main_fn->instrs = (LangIrInstr *)calloc(5u, sizeof(LangIrInstr));
  if (alloc->name == NULL || alloc->param_types == NULL ||
      main_fn->name == NULL || main_fn->instrs == NULL) {
    lang_ir_module_free(m);
    return NULL;
  }
  alloc->param_types[0] = LIR_T_I64;
  for (size_t i = 0; i < main_fn->n_instrs; i++) {
    main_fn->instrs[i].op = LIR_NOP;
    main_fn->instrs[i].type = LANG_IR_NO_INDEX;
    main_fn->instrs[i].line = 1;
    main_fn->instrs[i].col = 1;
  }
  LangIrInstr *in = main_fn->instrs;
  in[0].op = LIR_PUSH_I64;
  in[0].type = LIR_T_I64;
  in[0].i64 = wrap ? INT64_C(-1) : INT64_MAX;
  in[1].op = LIR_CALL;
  in[1].type = LIR_T_I64;
  in[1].a = 0u;
  in[1].b = 1u;
  in[2].op = LIR_POP;
  in[3].op = LIR_PUSH_I32;
  in[3].type = LIR_T_I32;
  in[3].i64 = 0;
  in[4].op = LIR_RET;
  in[4].type = LIR_T_I32;
  return m;
}

static int run_alloc_overflow(const char *kind, const char *out_path) {
  LangIrModule *m = build_alloc_case_module(kind);
  if (m == NULL) {
    fprintf(stderr, "harness: invalid alloc-overflow case '%s'\n",
            kind != NULL ? kind : "(null)");
    return 2;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int rc = direct_x64_emit_executable(m, &buf, &len, &issues);
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, "alloc-overflow.lore", 0);
  } else {
    rc = write_file(out_path, buf, len);
  }
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
  return rc;
}

static int run_xmm_high_probe(void) {
  uint8_t *buf = NULL;
  size_t len = 0;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int rc = direct_x64_encode_xmm_high_probe(&buf, &len, &issues);
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, "<xmm-probe>", 0);
    lang_ir_issues_free(&issues);
    return 1;
  }
  lang_ir_issues_free(&issues);
#if defined(__linux__) && defined(__x86_64__) && defined(MAP_ANONYMOUS)
  void *mem = mmap(NULL, len, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mem == MAP_FAILED) {
    fprintf(stderr, "harness: mmap failed for probe\n");
    direct_x64_free(buf);
    return 1;
  }
  memcpy(mem, buf, len);
  direct_x64_free(buf);
  if (mprotect(mem, len, PROT_READ | PROT_EXEC) != 0) {
    fprintf(stderr, "harness: mprotect failed for probe\n");
    (void)munmap(mem, len);
    return 1;
  }
  union {
    void *ptr;
    uint64_t (*fn)(void);
  } call;
  memset(&call, 0, sizeof(call));
  call.ptr = mem;
  uint64_t result = call.fn();
  if (munmap(mem, len) != 0) {
    fprintf(stderr, "harness: munmap failed for probe\n");
    return 1;
  }
  printf("%llx\n", (unsigned long long)result);
  return 0;
#else
  fprintf(stderr, "harness: xmm-high-probe requires Linux x86-64 mmap\n");
  direct_x64_free(buf);
  return 2;
#endif
}

static int run_analyze(const char *name) {
  LangIrModule *m = build_malformed_module(name);
  if (m == NULL) {
    fprintf(stderr, "harness: unknown malformed case '%s'\n", name);
    return 2;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int rc = direct_x64_analyze_module(m, &issues);
  printf("rc=%d issues=%zu\n", rc, issues.count);
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, "synthetic.lore", 0);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
  return rc != 0 ? 1 : 0;
}

static int run_malformed(const char *name) {
  LangIrModule *m = build_malformed_module(name);
  if (m == NULL) {
    fprintf(stderr, "harness: unknown malformed case '%s'\n", name);
    return 2;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int rc = direct_x64_emit_object(m, &buf, &len, &issues);
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, "synthetic.lore", 0);
  }
  if (rc == 0 || buf != NULL || len != 0) {
    fprintf(stderr, "harness: malformed case '%s' was not rejected cleanly\n",
            name);
    direct_x64_free(buf);
    rc = 2;
  } else {
    rc = 1;
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
  return rc;
}

/* Synthetic module with a dead function plus two machine-identical functions
 * and a main that sums them (exit code 14), for section GC/ICF tests. */
static LangIrModule *build_section_module(void) {
  LangIrModule *m = (LangIrModule *)calloc(1, sizeof(*m));
  if (m == NULL) {
    return NULL;
  }
  m->cap_types = 16u;
  m->types = (LangIrType *)calloc(m->cap_types, sizeof(LangIrType));
  m->cap_funcs = 4u;
  m->funcs = (LangIrFunction *)calloc(4u, sizeof(LangIrFunction));
  if (m->types == NULL || m->funcs == NULL) {
    free(m->types);
    free(m->funcs);
    free(m);
    return NULL;
  }
  for (unsigned i = 0; i < LANG_IR_PRIM_COUNT; i++) {
    m->types[i].kind = (LangIrTypeKind)i;
    m->types[i].elem = LANG_IR_NO_INDEX;
  }
  m->n_types = LANG_IR_PRIM_COUNT;
  m->n_funcs = 4u;
  static const char *const names[4] = {"dead_fn", "dup_a", "dup_b", "main"};
  static const size_t nins[4] = {2u, 2u, 2u, 4u};
  for (size_t f = 0; f < 4u; f++) {
    LangIrFunction *fn = &m->funcs[f];
    fn->name = synth_strdup(names[f]);
    fn->instrs = (LangIrInstr *)calloc(nins[f], sizeof(LangIrInstr));
    if (fn->name == NULL || fn->instrs == NULL) {
      lang_ir_module_free(m);
      return NULL;
    }
    fn->ret_type = LIR_T_I32;
    fn->n_instrs = nins[f];
    for (size_t i = 0; i < nins[f]; i++) {
      fn->instrs[i].op = LIR_NOP;
      fn->instrs[i].type = LANG_IR_NO_INDEX;
      fn->instrs[i].line = 1u;
      fn->instrs[i].col = 1u;
    }
  }
  m->funcs[0].instrs[0].op = LIR_PUSH_I32;
  m->funcs[0].instrs[0].type = LIR_T_I32;
  m->funcs[0].instrs[0].i64 = 99;
  m->funcs[0].instrs[1].op = LIR_RET;
  m->funcs[0].instrs[1].type = LIR_T_I32;
  for (size_t f = 1u; f <= 2u; f++) {
    m->funcs[f].instrs[0].op = LIR_PUSH_I32;
    m->funcs[f].instrs[0].type = LIR_T_I32;
    m->funcs[f].instrs[0].i64 = 7;
    m->funcs[f].instrs[1].op = LIR_RET;
    m->funcs[f].instrs[1].type = LIR_T_I32;
  }
  LangIrInstr *mi = m->funcs[3].instrs;
  mi[0].op = LIR_CALL;
  mi[0].type = LIR_T_I32;
  mi[0].a = 1u;
  mi[0].b = 0u;
  mi[1].op = LIR_CALL;
  mi[1].type = LIR_T_I32;
  mi[1].a = 2u;
  mi[1].b = 0u;
  mi[2].op = LIR_ADD;
  mi[2].type = LIR_T_I32;
  mi[3].op = LIR_RET;
  mi[3].type = LIR_T_I32;
  return m;
}

static void print_size_stats(const DirectX64SizeStats *st) {
  printf("input_functions=%zu output_functions=%zu dead_functions=%zu "
         "folded_functions=%zu input_constants=%zu output_constants=%zu "
         "dead_constants=%zu merged_constants=%zu input_code_bytes=%zu "
         "input_data_bytes=%zu live_code_bytes=%zu live_data_bytes=%zu "
         "dead_bytes=%zu icf_saved_bytes=%zu merged_saved_bytes=%zu "
         "gross_saved_bytes=%zu output_code_bytes=%zu "
         "output_rodata_bytes=%zu output_data_bytes=%zu "
         "output_payload_bytes=%zu output_image_bytes=%zu "
         "outlined_trap_functions=%zu outlined_trap_bytes=%zu "
         "proof_checks_elided=%zu isel_peepholes=%zu "
         "isel_peephole_saved_bytes=%zu loops_vectorized=%zu "
         "vector_packed_elements=%zu vector_tail_elements=%zu "
         "vector_loop_bytes=%zu vector_avx2_loops=%zu "
         "vector_avx2_packed_elements=%zu vector_avx2_loop_bytes=%zu "
         "vector_reduction_loops=%zu vector_reduction_elements=%zu\n",
         st->input_functions, st->output_functions, st->dead_functions,
         st->folded_functions, st->input_constants, st->output_constants,
         st->dead_constants, st->merged_constants, st->input_code_bytes,
         st->input_data_bytes, st->live_code_bytes, st->live_data_bytes,
         st->dead_bytes, st->icf_saved_bytes, st->merged_saved_bytes,
         st->gross_saved_bytes, st->output_code_bytes,
         st->output_rodata_bytes, st->output_data_bytes,
         st->output_payload_bytes, st->output_image_bytes,
         st->outlined_trap_functions, st->outlined_trap_bytes,
         st->proof_checks_elided, st->isel_peepholes,
         st->isel_peephole_saved_bytes, st->loops_vectorized,
         st->vector_packed_elements, st->vector_tail_elements,
         st->vector_loop_bytes, st->vector_avx2_loops,
         st->vector_avx2_packed_elements, st->vector_avx2_loop_bytes,
         st->vector_reduction_loops, st->vector_reduction_elements);
}

static int run_section_synth(const char *out_path, int as_exe, int as_min,
                             int show_stats) {
  LangIrModule *m = build_section_module();
  if (m == NULL) {
    fprintf(stderr, "harness: out of memory building section module\n");
    return 1;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  DirectX64SizeStats st;
  memset(&st, 0, sizeof(st));
  int rc;
  if (as_exe) {
    rc = as_min ? direct_x64_emit_executable_min_size_ex(
                      m, &buf, &len, &issues, &st)
                : direct_x64_emit_executable(m, &buf, &len, &issues);
  } else {
    rc = direct_x64_emit_object(m, &buf, &len, &issues);
  }
  if (rc == 0) {
    rc = write_file(out_path, buf, len);
    if (rc == 0 && show_stats) {
      print_size_stats(&st);
    }
  } else {
    lang_ir_issues_print(stderr, &issues, "section-synthetic.lore", 0);
  }
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
  return rc;
}

static int run_debug_edge(const char *out_path, int as_exe) {
  LangIrModule *m = build_debug_edge_module();
  if (m == NULL) {
    fprintf(stderr, "harness: out of memory building debug-edge IR\n");
    return 1;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int rc = as_exe ? direct_x64_emit_executable(m, &buf, &len, &issues)
                  : direct_x64_emit_object(m, &buf, &len, &issues);
  if (rc == 0) {
    rc = write_file(out_path, buf, len);
  } else {
    lang_ir_issues_print(stderr, &issues, "debug-edge.lore", 0);
  }
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
  return rc;
}

static int run_concrete(const char *cmd, const char *in, int opt,
                        const char *out_path) {
  LangIrModule *irm = NULL;
  int rc = compile_ir(in, opt, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int erc = 0;
  if (strcmp(cmd, "emit-ir") == 0) {
    erc = lang_ir_emit_text(irm, stdout) != 0 ? 1 : 0;
  } else if (strcmp(cmd, "emit-asm") == 0) {
    erc = direct_x64_emit_asm(irm, stdout, &issues);
  } else if (strcmp(cmd, "emit-obj") == 0) {
    uint8_t *buf = NULL;
    size_t len = 0;
    erc = direct_x64_emit_object(irm, &buf, &len, &issues);
    if (erc == 0) {
      erc = write_file(out_path, buf, len);
    }
    direct_x64_free(buf);
  } else if (strcmp(cmd, "emit-exe-min") == 0) {
    uint8_t *buf = NULL;
    size_t len = 0;
    DirectX64SizeStats st;
    memset(&st, 0, sizeof(st));
    erc = direct_x64_emit_executable_min_size_ex(irm, &buf, &len,
                                                  &issues, &st);
    if (erc == 0) {
      erc = write_file(out_path, buf, len);
      if (erc == 0 && getenv("DIRECT_MINSIZE_STATS") != NULL) {
        print_size_stats(&st);
      }
    }
    direct_x64_free(buf);
  } else if (strcmp(cmd, "emit-exe-stats") == 0) {
    uint8_t *buf = NULL;
    size_t len = 0;
    DirectX64SizeStats st;
    memset(&st, 0, sizeof(st));
    erc = direct_x64_emit_executable_stats(irm, &buf, &len, &issues, &st);
    if (erc == 0) {
      erc = write_file(out_path, buf, len);
      if (erc == 0) {
        print_size_stats(&st);
      }
    }
    direct_x64_free(buf);
  } else {
    uint8_t *buf = NULL;
    size_t len = 0;
    erc = direct_x64_emit_executable(irm, &buf, &len, &issues);
    if (erc == 0) {
      erc = write_file(out_path, buf, len);
    }
    direct_x64_free(buf);
  }
  if (erc != 0) {
    lang_ir_issues_print(stderr, &issues, in, 0);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc != 0 ? 1 : 0;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr,
            "usage: direct_harness emit-ir|emit-asm <in> [opt] | "
            "emit-obj|emit-exe|emit-exe-min|emit-exe-stats <in> <out> [opt] | "
            "emit-sections-obj|emit-sections-exe|emit-sections-exe-min <out> | "
            "xmm-high-probe | analyze|malformed <case> | "
            "debug-edge-obj|debug-edge-exe <out> | "
            "alloc-overflow <wrap|mmap> <out>\n");
    return 2;
  }
  const char *cmd = argv[1];
  if (strcmp(cmd, "xmm-high-probe") == 0) {
    return run_xmm_high_probe();
  }
  if (strcmp(cmd, "analyze") == 0) {
    if (argc < 3) {
      return 2;
    }
    return run_analyze(argv[2]);
  }
  if (strcmp(cmd, "malformed") == 0) {
    if (argc < 3) {
      return 2;
    }
    return run_malformed(argv[2]);
  }
  if (strcmp(cmd, "debug-edge-obj") == 0 ||
      strcmp(cmd, "debug-edge-exe") == 0) {
    if (argc < 3) {
      return 2;
    }
    return run_debug_edge(argv[2], cmd[11] == 'e' ? 1 : 0);
  }
  if (strcmp(cmd, "emit-sections-obj") == 0 ||
      strcmp(cmd, "emit-sections-exe") == 0 ||
      strcmp(cmd, "emit-sections-exe-min") == 0) {
    if (argc < 3) {
      return 2;
    }
    int as_exe = strcmp(cmd, "emit-sections-obj") != 0;
    int as_min = strcmp(cmd, "emit-sections-exe-min") == 0;
    return run_section_synth(argv[2], as_exe, as_min, as_min);
  }
  if (strcmp(cmd, "alloc-overflow") == 0) {
    if (argc < 4) {
      return 2;
    }
    return run_alloc_overflow(argv[2], argv[3]);
  }
  if (argc < 3) {
    fprintf(stderr,
            "usage: direct_harness emit-ir|emit-asm <in> [opt] | "
            "emit-obj|emit-exe <in> <out> [opt] | xmm-high-probe | "
            "analyze|malformed <case> | debug-edge-obj|debug-edge-exe <out> | "
            "alloc-overflow <wrap|mmap> <out>\n");
    return 2;
  }
  const char *in = argv[2];
  int opt = 0;
  const char *out_path = NULL;
  if (strcmp(cmd, "emit-ir") == 0 || strcmp(cmd, "emit-asm") == 0) {
    if (argc >= 4) {
      opt = atoi(argv[3]);
    }
    return run_concrete(cmd, in, opt, NULL);
  }
  if (strcmp(cmd, "emit-obj") == 0 || strcmp(cmd, "emit-exe") == 0 ||
      strcmp(cmd, "emit-exe-min") == 0 ||
      strcmp(cmd, "emit-exe-stats") == 0) {
    if (argc < 4) {
      return 2;
    }
    out_path = argv[3];
    if (argc >= 5) {
      opt = atoi(argv[4]);
    }
    return run_concrete(cmd, in, opt, out_path);
  }
  fprintf(stderr, "harness: unknown command '%s'\n", cmd);
  return 2;
}
