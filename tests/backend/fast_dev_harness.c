/* Test harness for the copy-and-patch fast development x86-64 backend.
 *
 * Usage:
 *   fast_dev_harness emit-fast   <in.lore> <out> [opt]
 *   fast_dev_harness emit-direct <in.lore> <out> [opt]
 *   fast_dev_harness emit-both   <in.lore> <fast-out> <direct-out> [opt]
 *   fast_dev_harness stats       <in.lore> [opt]
 *   fast_dev_harness templates
 *   fast_dev_harness oom-sweep   <in.lore> [max-iters]  (test-hooks build)
 *   fast_dev_harness alloc-overflow <wrap|mmap> <out>
 *   fast_dev_harness debug-edge <out>
 */
#include "backend/direct_x64.h"
#include "backend/fast_dev.h"
#include "frontend/diag.h"
#include "frontend/frontend.h"
#include "frontend/loader.h"
#include "ir/ir.h"
#include "ir/optimize.h"
#include "ir/verify.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
  lang_ir_module_set_source_path(irm, path);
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

static int emit_fast(LangIrModule *irm, const char *path) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  FastDevResult res;
  int rc = fast_dev_emit_result(irm, &res, &issues);
  if (rc == 0) {
    rc = write_file(path, res.image, res.len);
    fast_dev_free(res.image);
  }
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
  }
  lang_ir_issues_free(&issues);
  return rc;
}

static int emit_fast_compact(LangIrModule *irm, const char *path) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  FastDevResult res;
  int rc = fast_dev_emit_compact_result(irm, &res, &issues);
  if (rc == 0) {
    rc = write_file(path, res.image, res.len);
    fast_dev_free(res.image);
  }
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
  }
  lang_ir_issues_free(&issues);
  return rc;
}

static int emit_direct(LangIrModule *irm, const char *path) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int rc = direct_x64_emit_executable(irm, &buf, &len, &issues);
  if (rc == 0) {
    rc = write_file(path, buf, len);
  }
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
  }
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);
  return rc;
}

static int emit_fast_obj(LangIrModule *irm, const char *path,
                         int include_startup) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int rc = fast_dev_emit_object_ex(irm, include_startup, &buf, &len,
                                   &issues);
  if (rc == 0) {
    rc = write_file(path, buf, len);
  }
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
  }
  fast_dev_free(buf);
  lang_ir_issues_free(&issues);
  return rc;
}

static int emit_fast_asm(LangIrModule *irm, const char *path) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    fprintf(stderr, "harness: cannot create '%s'\n", path);
    lang_ir_issues_free(&issues);
    return 1;
  }
  int rc = fast_dev_emit_asm(irm, f, &issues);
  if (fclose(f) != 0 && rc == 0) {
    rc = 1;
  }
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
  }
  lang_ir_issues_free(&issues);
  return rc;
}

static int print_stats(LangIrModule *irm, const char *path, int compact) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  FastDevResult res;
  int rc = compact ? fast_dev_emit_compact_result(irm, &res, &issues)
                   : fast_dev_emit_result(irm, &res, &issues);
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    return rc;
  }
  printf("templates=%zu\n", fast_dev_template_count());
  printf("template_copies=%zu\n", res.stats.template_copies);
  printf("patched_sites=%zu\n", res.stats.patched_sites);
  printf("code_bytes=%zu\n", res.stats.code_bytes);
  printf("rodata_bytes=%zu\n", res.stats.rodata_bytes);
  printf("data_bytes=%zu\n", res.stats.data_bytes);
  printf("bss_bytes=%zu\n", res.stats.bss_bytes);
  printf("image_bytes=%zu\n", res.stats.image_bytes);
  printf("functions=%zu\n", res.stats.functions);
  printf("labels=%zu\n", res.stats.labels);
  printf("call_sites=%zu\n", res.stats.call_sites);
  printf("trap_sites=%zu\n", res.stats.trap_sites);
  printf("debug_line_bytes=%zu\n", res.stats.debug_line_bytes);
  printf("debug_info_bytes=%zu\n", res.stats.debug_info_bytes);
  printf("debug_abbrev_bytes=%zu\n", res.stats.debug_abbrev_bytes);
  printf("debug_str_bytes=%zu\n", res.stats.debug_str_bytes);
  printf("debug_loc_bytes=%zu\n", res.stats.debug_loc_bytes);
  printf("eh_frame_bytes=%zu\n", res.stats.eh_frame_bytes);
  printf("debug_rows=%zu\n", res.stats.debug_rows);
  printf("accumulator_writes=%zu\n", res.stats.accumulator_writes);
  printf("accumulator_reads=%zu\n", res.stats.accumulator_reads);
  printf("peephole_immediates=%zu\n", res.stats.peephole_immediates);
  printf("fused_compare_branches=%zu\n", res.stats.fused_compare_branches);
  printf("fused_load_op_stores=%zu\n", res.stats.fused_load_op_stores);
  printf("fused_local_copies=%zu\n", res.stats.fused_local_copies);
  printf("fused_mem_compare_branches=%zu\n",
         res.stats.fused_mem_compare_branches);
  printf("fused_local_ops=%zu\n", res.stats.fused_local_ops);
  printf("fused_local_loads=%zu\n", res.stats.fused_local_loads);
  printf("fused_compare_sets=%zu\n", res.stats.fused_compare_sets);
  printf("extra_register_writes=%zu\n", res.stats.extra_register_writes);
  printf("extra_register_reads=%zu\n", res.stats.extra_register_reads);
  printf("extra_register_spills=%zu\n", res.stats.extra_register_spills);
  printf("callee_register_writes=%zu\n",
         res.stats.callee_register_writes);
  printf("callee_register_reads=%zu\n", res.stats.callee_register_reads);
  printf("callee_register_preserves=%zu\n",
         res.stats.callee_register_preserves);
  printf("callee_register_spills=%zu\n",
         res.stats.callee_register_spills);
  printf("rematerialized_constants=%zu\n",
         res.stats.rematerialized_constants);
  printf("rematerialized_reads=%zu\n", res.stats.rematerialized_reads);
  printf("rematerialized_local_pins=%zu\n",
         res.stats.rematerialized_local_pins);
  printf("branch_register_retains=%zu\n", res.stats.branch_register_retains);
  printf("global_loads_forwarded=%zu\n", res.stats.global_loads_forwarded);
  printf("slot_stores=%zu\n", res.stats.slot_stores);
  printf("slot_loads=%zu\n", res.stats.slot_loads);
  printf("slot_stores_elided=%zu\n", res.stats.slot_stores_elided);
  printf("proof_checks_elided=%zu\n", res.stats.proof_checks_elided);
  printf("local_register_pins=%zu\n", res.stats.local_register_pins);
  printf("local_register_loads=%zu\n", res.stats.local_register_loads);
  printf("local_register_stores=%zu\n", res.stats.local_register_stores);
  printf("local_register_spills=%zu\n", res.stats.local_register_spills);
  printf("local_register_reloads=%zu\n", res.stats.local_register_reloads);
  printf("local_register_graph_nodes=%zu\n",
         res.stats.local_register_graph_nodes);
  printf("local_register_graph_edges=%zu\n",
         res.stats.local_register_graph_edges);
  printf("local_register_coalesces=%zu\n", res.stats.local_register_coalesces);
  printf("local_register_spill_candidates=%zu\n",
         res.stats.local_register_spill_candidates);
  printf("local_register_moves_elided=%zu\n",
         res.stats.local_register_moves_elided);
  printf("compact_image=%zu\n", res.stats.compact_image);
  printf("entry_vaddr=%zu\n", res.entry_vaddr);
  printf("code_offset=%zu\n", res.code_offset);
  printf("rodata_offset=%zu\n", res.rodata_offset);
  printf("data_offset=%zu\n", res.data_offset);
  fast_dev_free(res.image);
  lang_ir_issues_free(&issues);
  return 0;
}

#ifdef FAST_DEV_ENABLE_TEST_HOOKS
static int run_oom_sweep(LangIrModule *irm, const char *path, size_t max_n) {
  size_t failures = 0u;
  for (size_t n = 0u; n < max_n; n++) {
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    FastDevResult res;
    memset(&res, 0x5a, sizeof(res));
    fast_dev_test_fail_alloc_after(n);
    int rc = fast_dev_emit_result(irm, &res, &issues);
    fast_dev_test_fail_alloc_after(SIZE_MAX);
    if (rc == 0) {
      if (res.image == NULL || res.len < 64u ||
          memcmp(res.image, "\x7f" "ELF", 4) != 0) {
        fprintf(stderr, "oom-sweep: successful result malformed at n=%zu\n", n);
        fast_dev_free(res.image);
        lang_ir_issues_free(&issues);
        return 1;
      }
      fast_dev_free(res.image);
      printf("success_at=%zu failures=%zu\n", n, failures);
      lang_ir_issues_free(&issues);
      return 0;
    }
    if (res.image != NULL || res.len != 0u || res.entry_vaddr != 0u ||
        res.stats.image_bytes != 0u) {
      fprintf(stderr,
              "oom-sweep: failed emission left result fields at n=%zu\n", n);
      fast_dev_free(res.image);
      lang_ir_issues_free(&issues);
      return 1;
    }
    if (issues.count == 0u) {
      fprintf(stderr, "oom-sweep: failure at n=%zu had no diagnostics\n", n);
      lang_ir_issues_free(&issues);
      return 1;
    }
    int has_oom = 0;
    for (size_t i = 0u; i < issues.count; i++) {
      if (strstr(issues.items[i].message, "out of memory") != NULL) {
        has_oom = 1;
      }
    }
    if (!has_oom) {
      fprintf(stderr,
              "oom-sweep: failure at n=%zu missing out-of-memory diagnostic: "
              "%s\n",
              n, issues.items[0].message);
      lang_ir_issues_free(&issues);
      return 1;
    }
    if (n == 0u) {
      uint8_t *ob = (uint8_t *)&n;
      size_t ol = 123u;
      LangIrIssueList issues2;
      lang_ir_issues_init(&issues2);
      fast_dev_test_fail_alloc_after(0u);
      int rc2 = fast_dev_emit_executable(irm, &ob, &ol, &issues2);
      fast_dev_test_fail_alloc_after(SIZE_MAX);
      if (rc2 == 0 || ob != NULL || ol != 0u || issues2.count == 0u) {
        fprintf(stderr,
                "oom-sweep: emit_executable failure path did not clear "
                "outputs at n=0\n");
        lang_ir_issues_free(&issues2);
        lang_ir_issues_free(&issues);
        return 1;
      }
      lang_ir_issues_free(&issues2);
    }
    failures++;
    lang_ir_issues_free(&issues);
  }
  fprintf(stderr, "oom-sweep: %s exceeded %zu allocations without success\n",
          path, max_n);
  return 1;
}

static int run_oom_sweep_obj(LangIrModule *irm, const char *path,
                             size_t max_n) {
  size_t failures = 0u;
  for (size_t n = 0u; n < max_n; n++) {
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    uint8_t *buf = (uint8_t *)&n;
    size_t len = 123u;
    fast_dev_test_fail_alloc_after(n);
    int rc = fast_dev_emit_object(irm, &buf, &len, &issues);
    fast_dev_test_fail_alloc_after(SIZE_MAX);
    if (rc == 0) {
      if (buf == NULL || len < 64u ||
          memcmp(buf, "\x7f" "ELF", 4) != 0) {
        fprintf(stderr, "oom-sweep-obj: successful object malformed at "
                        "n=%zu\n", n);
        fast_dev_free(buf);
        lang_ir_issues_free(&issues);
        return 1;
      }
      fast_dev_free(buf);
      printf("success_at=%zu failures=%zu\n", n, failures);
      lang_ir_issues_free(&issues);
      return 0;
    }
    if (buf != NULL || len != 0u) {
      fprintf(stderr,
              "oom-sweep-obj: failed emission left outputs at n=%zu\n", n);
      fast_dev_free(buf);
      lang_ir_issues_free(&issues);
      return 1;
    }
    if (issues.count == 0u) {
      fprintf(stderr, "oom-sweep-obj: failure at n=%zu had no diagnostics\n",
              n);
      lang_ir_issues_free(&issues);
      return 1;
    }
    int has_oom = 0;
    for (size_t i = 0u; i < issues.count; i++) {
      if (strstr(issues.items[i].message, "out of memory") != NULL) {
        has_oom = 1;
      }
    }
    if (!has_oom) {
      fprintf(stderr,
              "oom-sweep-obj: failure at n=%zu missing out-of-memory "
              "diagnostic: %s\n",
              n, issues.items[0].message);
      lang_ir_issues_free(&issues);
      return 1;
    }
    failures++;
    lang_ir_issues_free(&issues);
  }
  fprintf(stderr,
          "oom-sweep-obj: %s exceeded %zu allocations without success\n",
          path, max_n);
  return 1;
}
#endif

static char *fdharness_strdup(const char *s) {
  size_t n = strlen(s) + 1u;
  char *p = (char *)malloc(n);
  if (p != NULL) {
    memcpy(p, s, n);
  }
  return p;
}

/* Valid module whose trailing reachable instructions (POP/LABEL/NOP) emit
 * no code and whose post-RET unreachable tail is also zero-code, exercising
 * fast-dev debug-line row collection and sequence-end clamping. */
static LangIrModule *build_debug_edge_module(void) {
  LangIrModule *m = (LangIrModule *)calloc(1, sizeof(*m));
  if (m == NULL) {
    return NULL;
  }
  m->cap_types = 16u;
  m->types = (LangIrType *)calloc(m->cap_types, sizeof(LangIrType));
  m->cap_funcs = 1u;
  m->funcs = (LangIrFunction *)calloc(1u, sizeof(LangIrFunction));
  if (m->types == NULL || m->funcs == NULL) {
    lang_ir_module_free(m);
    return NULL;
  }
  for (unsigned i = 0; i < LANG_IR_PRIM_COUNT; i++) {
    m->types[i].kind = (LangIrTypeKind)i;
    m->types[i].elem = LANG_IR_NO_INDEX;
    m->types[i].len = 0;
  }
  m->n_types = LANG_IR_PRIM_COUNT;
  m->cap_globals = 1u;
  m->globals = (LangIrGlobal *)calloc(1u, sizeof(LangIrGlobal));
  if (m->globals == NULL) {
    lang_ir_module_free(m);
    return NULL;
  }
  m->globals[0].name = fdharness_strdup("dbg_global");
  m->globals[0].type = LIR_T_I32;
  if (m->globals[0].name == NULL) {
    lang_ir_module_free(m);
    return NULL;
  }
  m->n_globals = 1u;
  m->n_funcs = 1u;
  LangIrFunction *fn = &m->funcs[0];
  fn->name = fdharness_strdup("main");
  fn->ret_type = LIR_T_I32;
  fn->n_labels = 2u;
  fn->n_instrs = 9u;
  fn->instrs = (LangIrInstr *)calloc(fn->n_instrs, sizeof(LangIrInstr));
  if (fn->name == NULL || fn->instrs == NULL) {
    lang_ir_module_free(m);
    return NULL;
  }
  for (size_t i = 0; i < fn->n_instrs; i++) {
    fn->instrs[i].op = LIR_NOP;
    fn->instrs[i].type = LANG_IR_NO_INDEX;
    fn->instrs[i].line = 1u;
    fn->instrs[i].col = 1u;
  }
  LangIrInstr *in = fn->instrs;
  /* A code-emitting load on line 10 followed by a zero-code POP on line 11;
   * constant-only pushes may stay virtual and emit no code at all. */
  in[0].op = LIR_LOAD_GLOBAL;
  in[0].type = LIR_T_I32;
  in[0].a = 0u;
  in[0].line = 10u;
  in[1].op = LIR_POP;
  in[1].line = 11u;
  in[2].op = LIR_LABEL;
  in[2].a = 0u;
  in[2].line = 12u;
  in[3].op = LIR_NOP;
  in[3].line = 13u;
  in[4].op = LIR_PUSH_I32;
  in[4].type = LIR_T_I32;
  in[4].i64 = 0;
  in[4].line = 14u;
  in[5].op = LIR_RET;
  in[5].type = LIR_T_I32;
  in[5].line = 14u;
  in[6].op = LIR_LABEL;
  in[6].a = 1u;
  in[6].line = 90u;
  in[7].op = LIR_NOP;
  in[7].line = 91u;
  in[8].op = LIR_NOP;
  in[8].line = 92u;
  return m;
}

static int run_debug_edge(const char *out_path) {
  LangIrModule *m = build_debug_edge_module();
  if (m == NULL) {
    fprintf(stderr, "fast_dev_harness: out of memory building debug-edge IR\n");
    return 1;
  }
  lang_ir_module_set_source_path(m, "samples/../src/debug_edge.lore");
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  FastDevResult res;
  int rc = fast_dev_emit_result(m, &res, &issues);
  if (rc == 0) {
    rc = write_file(out_path, res.image, res.len);
  } else {
    lang_ir_issues_print(stderr, &issues, "debug-edge.lore", 0);
  }
  fast_dev_free(res.image);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
  return rc;
}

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
  alloc->name = fdharness_strdup("__lang_rt_alloc");
  alloc->param_types = (uint32_t *)calloc(1u, sizeof(uint32_t));
  alloc->is_extern = 1;
  alloc->ret_type = LIR_T_I64;
  alloc->n_params = 1u;
  LangIrFunction *main_fn = &m->funcs[1];
  main_fn->name = fdharness_strdup("main");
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
  int rc = fast_dev_emit_executable(m, &buf, &len, &issues);
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, "alloc-overflow.lore", 0);
  } else {
    rc = write_file(out_path, buf, len);
  }
  fast_dev_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
  return rc;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: fast_dev_harness templates | "
                    "stats <in.lore> [opt] | stats-compact <in.lore> [opt] | "
                    "emit-fast <in.lore> <out> [opt] | "
                    "emit-fast-compact <in.lore> <out> [opt] | "
                    "emit-direct <in.lore> <out> [opt] | "
                    "emit-both <in.lore> <fast-out> <direct-out> [opt] | "
                    "emit-fast-obj <in.lore> <out> [opt] | "
                    "emit-fast-obj-startup <in.lore> <out> [opt] | "
                    "emit-fast-asm <in.lore> <out> [opt] | "
                    "oom-sweep <in.lore> [max-iters] | "
                    "oom-sweep-obj <in.lore> [max-iters] | "
                    "alloc-overflow <wrap|mmap> <out> | "
                    "debug-edge <out>\n");
    return 2;
  }
  const char *cmd = argv[1];
  if (strcmp(cmd, "templates") == 0) {
    size_t n = fast_dev_template_count();
    for (size_t i = 0; i < n; i++) {
      const char *name = NULL;
      const uint8_t *bytes = NULL;
      size_t len = 0;
      if (fast_dev_template_info(i, &name, &bytes, &len) != 0 || name == NULL ||
          bytes == NULL) {
        fprintf(stderr, "harness: bad template %zu\n", i);
        return 1;
      }
      printf("%zu %s %zu", i, name, len);
      for (size_t k = 0; k < len; k++) {
        printf(" %02x", (unsigned)bytes[k]);
      }
      printf("\n");
    }
    return 0;
  }
  if (argc < 3) {
    fprintf(stderr, "harness: missing input path\n");
    return 2;
  }
  const char *in = argv[2];
  int opt = 0;
  if (strcmp(cmd, "debug-edge") == 0) {
    return run_debug_edge(argv[2]);
  }
  if (strcmp(cmd, "alloc-overflow") == 0) {
    if (argc < 4) {
      return 2;
    }
    return run_alloc_overflow(argv[2], argv[3]);
  }
  if (strcmp(cmd, "oom-sweep") == 0 || strcmp(cmd, "oom-sweep-obj") == 0) {
#ifdef FAST_DEV_ENABLE_TEST_HOOKS
    size_t max_n = argc >= 4 ? (size_t)strtoull(argv[3], NULL, 10) : 100000u;
    LangIrModule *irm = NULL;
    int rc = compile_ir(in, 0, &irm);
    if (rc != 0) {
      return rc;
    }
    if (strcmp(cmd, "oom-sweep-obj") == 0) {
      rc = run_oom_sweep_obj(irm, in, max_n);
    } else {
      rc = run_oom_sweep(irm, in, max_n);
    }
    lang_ir_module_free(irm);
    return rc;
#else
    fprintf(stderr, "fast_dev_harness: oom-sweep requires "
                    "-DFAST_DEV_ENABLE_TEST_HOOKS\n");
    return 2;
#endif
  }
  if (strcmp(cmd, "stats") == 0 || strcmp(cmd, "stats-compact") == 0) {
    if (argc >= 4) {
      opt = atoi(argv[3]);
    }
    LangIrModule *irm = NULL;
    int rc = compile_ir(in, opt, &irm);
    if (rc != 0) {
      return rc;
    }
    rc = print_stats(irm, in, strcmp(cmd, "stats-compact") == 0);
    lang_ir_module_free(irm);
    return rc;
  }
  if (strcmp(cmd, "emit-both") == 0) {
    if (argc < 5) {
      return 2;
    }
    if (argc >= 6) {
      opt = atoi(argv[5]);
    }
    LangIrModule *irm = NULL;
    int rc = compile_ir(in, opt, &irm);
    if (rc != 0) {
      return rc;
    }
    rc = emit_fast(irm, argv[3]);
    if (rc == 0) {
      rc = emit_direct(irm, argv[4]);
    }
    lang_ir_module_free(irm);
    return rc;
  }
  if (strcmp(cmd, "emit-fast") == 0 || strcmp(cmd, "emit-fast-compact") == 0 ||
      strcmp(cmd, "emit-direct") == 0 ||
      strcmp(cmd, "emit-fast-obj") == 0 ||
      strcmp(cmd, "emit-fast-obj-startup") == 0 ||
      strcmp(cmd, "emit-fast-asm") == 0) {
    if (argc < 4) {
      return 2;
    }
    if (argc >= 5) {
      opt = atoi(argv[4]);
    }
    LangIrModule *irm = NULL;
    int rc = compile_ir(in, opt, &irm);
    if (rc != 0) {
      return rc;
    }
    if (strcmp(cmd, "emit-fast") == 0) {
      rc = emit_fast(irm, argv[3]);
    } else if (strcmp(cmd, "emit-fast-compact") == 0) {
      rc = emit_fast_compact(irm, argv[3]);
    } else if (strcmp(cmd, "emit-direct") == 0) {
      rc = emit_direct(irm, argv[3]);
    } else if (strcmp(cmd, "emit-fast-obj") == 0) {
      rc = emit_fast_obj(irm, argv[3], 0);
    } else if (strcmp(cmd, "emit-fast-obj-startup") == 0) {
      rc = emit_fast_obj(irm, argv[3], 1);
    } else {
      rc = emit_fast_asm(irm, argv[3]);
    }
    lang_ir_module_free(irm);
    return rc;
  }
  fprintf(stderr, "harness: unknown command '%s'\n", cmd);
  return 2;
}
