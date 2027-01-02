/* Test harness for the direct RV64I backend.
 *
 * Usage:
 *   riscv64_direct_harness emit-ir  <in.lore> [opt]
 *   riscv64_direct_harness emit-asm <in.lore> [opt]
 *   riscv64_direct_harness emit-obj <in.lore> <out.o> [opt]
 *   riscv64_direct_harness emit-exe <in.lore> <out> [opt]
 *   riscv64_direct_harness analyze <malformed-case>
 *   riscv64_direct_harness malformed <malformed-case>
 */
#include "backend/riscv64_direct.h"
#include "frontend/frontend.h"
#include "frontend/loader.h"
#include "ir/ir.h"
#include "ir/optimize.h"
#include "ir/verify.h"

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
  if (read_file(path, &src, &src_len) != 0) return 2;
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

static char *synth_strdup(const char *s) {
  size_t n = strlen(s) + 1u;
  char *p = (char *)malloc(n);
  if (p != NULL) memcpy(p, s, n);
  return p;
}

static LangIrModule *synth_new_module(const char *fn_name, uint32_t ret_type,
                                      size_t n_labels, size_t n_instrs) {
  LangIrModule *m = (LangIrModule *)calloc(1, sizeof(*m));
  if (m == NULL) return NULL;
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
    fn->instrs[i].line = 1;
    fn->instrs[i].col = 1;
  }
  return m;
}

static void synth_set(LangIrModule *m, size_t i, LangIrOp op, uint32_t type,
                      uint32_t a) {
  LangIrInstr *in = &m->funcs[0].instrs[i];
  in->op = op;
  in->type = type;
  in->a = a;
}

static LangIrModule *build_malformed_module(const char *name) {
  if (name == NULL) return NULL;
  if (strcmp(name, "underflow") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_POP, LANG_IR_NO_INDEX, 0);
    synth_set(m, 1, LIR_PUSH_I32, LIR_T_I32, 0);
    m->funcs[0].instrs[1].i64 = 7;
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  if (strcmp(name, "type-mismatch") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 4);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_PUSH_I32, LIR_T_I32, 0);
    m->funcs[0].instrs[0].i64 = 1;
    synth_set(m, 1, LIR_PUSH_I32, LIR_T_I32, 0);
    m->funcs[0].instrs[1].i64 = 2;
    synth_set(m, 2, LIR_ADD, LIR_T_I64, 0);
    synth_set(m, 3, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  if (strcmp(name, "bad-call") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 4);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_PUSH_I32, LIR_T_I32, 0);
    m->funcs[0].instrs[0].i64 = 1;
    synth_set(m, 1, LIR_CALL, LIR_T_I32, 99u);
    m->funcs[0].instrs[1].b = 1u;
    synth_set(m, 2, LIR_PUSH_I32, LIR_T_I32, 0);
    m->funcs[0].instrs[2].i64 = 0;
    synth_set(m, 3, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  if (strcmp(name, "bad-builtin") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_CALL_BUILTIN, LIR_T_VOID, 999u);
    synth_set(m, 1, LIR_PUSH_I32, LIR_T_I32, 0);
    m->funcs[0].instrs[1].i64 = 0;
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  if (strcmp(name, "bad-label") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_JMP, LANG_IR_NO_INDEX, 0);
    synth_set(m, 1, LIR_PUSH_I32, LIR_T_I32, 0);
    m->funcs[0].instrs[1].i64 = 0;
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  if (strcmp(name, "duplicate-label") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 1, 4);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_LABEL, LANG_IR_NO_INDEX, 0);
    synth_set(m, 1, LIR_LABEL, LANG_IR_NO_INDEX, 0);
    synth_set(m, 2, LIR_PUSH_I32, LIR_T_I32, 0);
    m->funcs[0].instrs[2].i64 = 0;
    synth_set(m, 3, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  if (strcmp(name, "bad-local") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_LOAD_LOCAL, LIR_T_I32, 5u);
    synth_set(m, 1, LIR_POP, LANG_IR_NO_INDEX, 0);
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  if (strcmp(name, "bad-global") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_LOAD_GLOBAL, LIR_T_I32, 3u);
    synth_set(m, 1, LIR_POP, LANG_IR_NO_INDEX, 0);
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  if (strcmp(name, "bad-string") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_PUSH_STR, LIR_T_STR, 2u);
    synth_set(m, 1, LIR_POP, LANG_IR_NO_INDEX, 0);
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  if (strcmp(name, "unsupported-array") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_ARRAY_NEW, LIR_T_I32, 0);
    synth_set(m, 1, LIR_POP, LANG_IR_NO_INDEX, 0);
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  if (strcmp(name, "unsupported-f64") == 0) {
    LangIrModule *m = synth_new_module("main", LIR_T_I32, 0, 3);
    if (m == NULL) return NULL;
    synth_set(m, 0, LIR_CALL_BUILTIN, LIR_T_VOID, 999u);
    synth_set(m, 1, LIR_PUSH_I32, LIR_T_I32, 0);
    m->funcs[0].instrs[1].i64 = 0;
    synth_set(m, 2, LIR_RET, LIR_T_I32, 0);
    return m;
  }
  return NULL;
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr,
            "usage: riscv64_direct_harness emit-ir|emit-asm <in> [opt] | "
            "emit-obj|emit-exe <in> <out> [opt] | analyze|malformed <case>\n");
    return 2;
  }
  const char *cmd = argv[1];
  if (strcmp(cmd, "analyze") == 0 || strcmp(cmd, "malformed") == 0) {
    LangIrModule *m = build_malformed_module(argv[2]);
    if (m == NULL) {
      fprintf(stderr, "harness: unknown malformed case '%s'\n", argv[2]);
      return 2;
    }
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    int rc;
    if (strcmp(cmd, "analyze") == 0) {
      rc = direct_riscv64_analyze_module(m, &issues);
      printf("rc=%d issues=%zu\n", rc, issues.count);
    } else {
      uint8_t *buf = NULL;
      size_t len = 0;
      rc = direct_riscv64_emit_object(m, &buf, &len, &issues);
      if (rc == 0 || buf != NULL || len != 0) {
        direct_riscv64_free(buf);
        rc = 2;
      } else {
        rc = 1;
      }
      uint8_t *ebuf = NULL;
      size_t elen = 0;
      int erc = direct_riscv64_emit_executable(m, &ebuf, &elen, &issues);
      if (erc == 0 || ebuf != NULL || elen != 0) {
        direct_riscv64_free(ebuf);
        rc = 2;
      }
    }
    if (rc != 0) lang_ir_issues_print(stderr, &issues, "synthetic.lore", 0);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(m);
    return rc != 0 ? 1 : 0;
  }
  const char *in = argv[2];
  int opt = 0;
  const char *out_path = NULL;
  if (strcmp(cmd, "emit-ir") == 0 || strcmp(cmd, "emit-asm") == 0) {
    if (argc >= 4) opt = atoi(argv[3]);
  } else if (strcmp(cmd, "emit-obj") == 0 || strcmp(cmd, "emit-exe") == 0) {
    if (argc < 4) return 2;
    out_path = argv[3];
    if (argc >= 5) opt = atoi(argv[4]);
  } else {
    fprintf(stderr, "harness: unknown command '%s'\n", cmd);
    return 2;
  }
  LangIrModule *irm = NULL;
  int rc = compile_ir(in, opt, &irm);
  if (rc != 0) return rc;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int erc = 0;
  if (strcmp(cmd, "emit-ir") == 0) {
    erc = lang_ir_emit_text(irm, stdout) != 0 ? 1 : 0;
  } else if (strcmp(cmd, "emit-asm") == 0) {
    erc = direct_riscv64_emit_asm(irm, stdout, &issues);
  } else if (strcmp(cmd, "emit-obj") == 0) {
    uint8_t *buf = NULL;
    size_t len = 0;
    erc = direct_riscv64_emit_object(irm, &buf, &len, &issues);
    if (erc == 0) erc = write_file(out_path, buf, len);
    direct_riscv64_free(buf);
  } else {
    uint8_t *buf = NULL;
    size_t len = 0;
    erc = direct_riscv64_emit_executable(irm, &buf, &len, &issues);
    if (erc == 0) erc = write_file(out_path, buf, len);
    direct_riscv64_free(buf);
  }
  if (erc != 0) lang_ir_issues_print(stderr, &issues, in, 0);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc != 0 ? 1 : 0;
}
