/* Unit tests for the deterministic IR-level `--min-size` pass
 * (src/ir/min_size.c).
 *
 * Covers reachability/GC, dead-global store rewriting, dead/duplicate string
 * handling, identical function folding including recursive clones, main
 * representative preservation, verifier validity, determinism, idempotence,
 * stats invariants and fail-closed validation.
 */
#include "frontend/ast.h"
#include "frontend/diag.h"
#include "frontend/frontend.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "ir/ir.h"
#include "ir/min_size.h"
#include "ir/verify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                           \
  do {                                                                        \
    g_checks++;                                                               \
    if (!(cond)) {                                                            \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
    }                                                                         \
  } while (0)

static int lower_source(const char *src, LangIrModule **out_ir) {
  *out_ir = NULL;
  const char *path = "<min_size_test>";
  size_t len = strlen(src);
  LangDiag diag;
  lang_diag_init(&diag);
  LangModule *mod = NULL;
  if (lang_parse_source(path, src, len, &mod, &diag) != 0) {
    fprintf(stderr, "parse failed: %s [%s]\n", diag.message, diag.code);
    return 1;
  }
  if (lang_ir_inject_builtins(mod) != 0) {
    fprintf(stderr, "inject builtins failed\n");
    lang_module_free(mod);
    return 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    fprintf(stderr, "check failed: %s [%s]\n", diag.message, diag.code);
    lang_module_free(mod);
    return 1;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = lang_ir_lower_module(mod, src, len, &irm, &issues);
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
  }
  lang_ir_issues_free(&issues);
  lang_module_free(mod);
  if (rc != 0) {
    return 1;
  }
  lang_ir_issues_init(&issues);
  if (lang_ir_verify_module(irm, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return 1;
  }
  lang_ir_issues_free(&issues);
  *out_ir = irm;
  return 0;
}

static char *emit_ir_to_string(const LangIrModule *m, size_t *out_len) {
  char *buf = NULL;
  size_t len = 0;
  FILE *f = open_memstream(&buf, &len);
  if (f == NULL) {
    return NULL;
  }
  if (lang_ir_emit_text(m, f) != 0) {
    fclose(f);
    free(buf);
    return NULL;
  }
  if (fclose(f) != 0) {
    free(buf);
    return NULL;
  }
  if (out_len != NULL) {
    *out_len = len;
  }
  return buf;
}

static int find_function_named(const LangIrModule *m, const char *name) {
  for (size_t i = 0; i < m->n_funcs; i++) {
    if (m->funcs[i].name != NULL && strcmp(m->funcs[i].name, name) == 0) {
      return (int)i;
    }
  }
  return -1;
}

static int has_function_named(const LangIrModule *m, const char *name) {
  return find_function_named(m, name) >= 0;
}

/* Replace the first argc-0 i32 call to `callee` in main with push.i32 0,
 * keeping the stack shape valid. This models an unreachable dead chain that
 * survives into IR (e.g. before interprocedural GC). */
static int detach_main_call(LangIrModule *m, const char *callee) {
  int main_idx = find_function_named(m, "main");
  int callee_idx = find_function_named(m, callee);
  if (main_idx < 0 || callee_idx < 0) {
    return 0;
  }
  LangIrFunction *fn = &m->funcs[(size_t)main_idx];
  for (size_t i = 0; i < fn->n_instrs; i++) {
    LangIrInstr *in = &fn->instrs[i];
    if (in->op == LIR_CALL && (size_t)in->a == (size_t)callee_idx &&
        in->b == 0u && in->type == LIR_T_I32) {
      uint32_t line = in->line;
      uint32_t col = in->col;
      memset(in, 0, sizeof(*in));
      in->op = LIR_PUSH_I32;
      in->type = LIR_T_I32;
      in->i64 = 0;
      in->a = LANG_IR_NO_INDEX;
      in->line = line;
      in->col = col;
      return 1;
    }
  }
  return 0;
}

static int has_string_data(const LangIrModule *m, const char *data,
                           size_t len) {
  for (size_t i = 0; i < m->n_strings; i++) {
    if (m->strings[i].len == len &&
        (len == 0 ||
         (m->strings[i].data != NULL &&
          memcmp(m->strings[i].data, data, len) == 0))) {
      return 1;
    }
  }
  return 0;
}

static int find_instr(const LangIrModule *m, size_t fi, LangIrOp op,
                      size_t *out_pos) {
  if (fi >= m->n_funcs) {
    return 0;
  }
  const LangIrFunction *fn = &m->funcs[fi];
  for (size_t i = 0; i < fn->n_instrs; i++) {
    if (fn->instrs[i].op == op) {
      *out_pos = i;
      return 1;
    }
  }
  return 0;
}

static int count_op(const LangIrModule *m, LangIrOp op) {
  size_t count = 0;
  for (size_t fi = 0; fi < m->n_funcs; fi++) {
    const LangIrFunction *fn = &m->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      if (fn->instrs[i].op == op) {
        count++;
      }
    }
  }
  return (int)count;
}

static int append_string_copy(LangIrModule *m, uint32_t src,
                              uint32_t *out_index) {
  if ((size_t)src >= m->n_strings) {
    return 1;
  }
  const LangIrString *s = &m->strings[src];
  size_t src_len = s->len;
  size_t alloc_len = src_len == 0u ? 1u : src_len;
  unsigned char *copy = (unsigned char *)malloc(alloc_len);
  if (copy == NULL) {
    return 1;
  }
  if (src_len > 0u) {
    memcpy(copy, s->data, src_len);
  } else {
    copy[0] = 0u;
  }
  size_t old_n = m->n_strings;
  LangIrString *grown = (LangIrString *)realloc(
      m->strings, (old_n + 1u) * sizeof(LangIrString));
  if (grown == NULL) {
    free(copy);
    return 1;
  }
  m->strings = grown;
  m->strings[old_n].data = copy;
  m->strings[old_n].len = src_len;
  m->n_strings = old_n + 1u;
  m->cap_strings = old_n + 1u;
  *out_index = (uint32_t)old_n;
  return 0;
}

static int append_raw_string(LangIrModule *m, const char *data, size_t len,
                             uint32_t *out_index) {
  size_t alloc_len = len == 0u ? 1u : len;
  unsigned char *copy = (unsigned char *)malloc(alloc_len);
  if (copy == NULL) {
    return 1;
  }
  if (len > 0u) {
    memcpy(copy, data, len);
  } else {
    copy[0] = 0u;
  }
  size_t old_n = m->n_strings;
  LangIrString *grown = (LangIrString *)realloc(
      m->strings, (old_n + 1u) * sizeof(LangIrString));
  if (grown == NULL) {
    free(copy);
    return 1;
  }
  m->strings = grown;
  m->strings[old_n].data = copy;
  m->strings[old_n].len = len;
  m->n_strings = old_n + 1u;
  m->cap_strings = old_n + 1u;
  *out_index = (uint32_t)old_n;
  return 0;
}

static void check_stats_invariants(const LangIrMinSizeStats *st) {
  CHECK(st->functions_removed == st->functions_before - st->functions_after);
  CHECK(st->functions_removed == st->functions_dead + st->functions_folded);
  CHECK(st->globals_removed == st->globals_before - st->globals_after);
  CHECK(st->strings_removed == st->strings_before - st->strings_after);
  CHECK(st->strings_removed == st->strings_dead + st->strings_deduped);
  CHECK(st->types_removed == st->types_before - st->types_after);
  CHECK(st->types_after >= LANG_IR_PRIM_COUNT);
  CHECK(st->locals_removed == st->locals_before - st->locals_after);
  if (st->instrs_after >= st->instrs_before) {
    CHECK(st->instrs_added == st->instrs_after - st->instrs_before);
    CHECK(st->instrs_removed == 0u);
  } else {
    CHECK(st->instrs_added == 0u);
    CHECK(st->instrs_removed == st->instrs_before - st->instrs_after);
  }
}

static char *dup_cstr(const char *s) {
  size_t n = strlen(s) + 1u;
  char *copy = (char *)malloc(n);
  if (copy != NULL) {
    memcpy(copy, s, n);
  }
  return copy;
}

/* Insert an unused non-parameter local at `pos` (>= n_params) and shift all
 * existing local references at/after it so the function stays valid. */
static int insert_unused_local(LangIrModule *m, size_t fi, size_t pos,
                               const char *name, uint32_t type) {
  if (fi >= m->n_funcs) {
    return 1;
  }
  LangIrFunction *fn = &m->funcs[fi];
  if (pos < fn->n_params || pos > fn->n_locals) {
    return 1;
  }
  char *copy = dup_cstr(name);
  if (copy == NULL) {
    return 1;
  }
  size_t old_n = fn->n_locals;
  LangIrLocal *grown = (LangIrLocal *)realloc(
      fn->locals, (old_n + 1u) * sizeof(LangIrLocal));
  if (grown == NULL) {
    free(copy);
    return 1;
  }
  fn->locals = grown;
  if (pos < old_n) {
    memmove(&fn->locals[pos + 1u], &fn->locals[pos],
            (old_n - pos) * sizeof(LangIrLocal));
  }
  fn->locals[pos].name = copy;
  fn->locals[pos].type = type;
  fn->n_locals = old_n + 1u;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    LangIrInstr *in = &fn->instrs[i];
    if ((in->op == LIR_LOAD_LOCAL || in->op == LIR_STORE_LOCAL) &&
        (size_t)in->a >= pos) {
      in->a++;
    }
  }
  return 0;
}

/* Insert an unreferenced struct type at `pos` (>= primitive count) and shift
 * every existing type reference at/after it. */
static int insert_unused_struct_type(LangIrModule *m, size_t pos,
                                     const char *name) {
  if (pos < LANG_IR_PRIM_COUNT || pos > m->n_types) {
    return 1;
  }
  char *tname = dup_cstr(name);
  LangIrField *fields =
      (LangIrField *)calloc(1u, sizeof(LangIrField));
  char *fname = dup_cstr("x");
  if (tname == NULL || fields == NULL || fname == NULL) {
    free(tname);
    free(fields);
    free(fname);
    return 1;
  }
  fields[0].name = fname;
  fields[0].type = LIR_T_I32;
  if (m->n_types == m->cap_types) {
    size_t nc = m->cap_types == 0u ? 16u : m->cap_types * 2u;
    LangIrType *grown =
        (LangIrType *)realloc(m->types, nc * sizeof(LangIrType));
    if (grown == NULL) {
      free(tname);
      free(fields[0].name);
      free(fields);
      return 1;
    }
    m->types = grown;
    m->cap_types = nc;
  }
  size_t old_n = m->n_types;
  if (pos < old_n) {
    memmove(&m->types[pos + 1u], &m->types[pos],
            (old_n - pos) * sizeof(LangIrType));
  }
  LangIrType *nt = &m->types[pos];
  memset(nt, 0, sizeof(*nt));
  nt->kind = LIR_T_STRUCT;
  nt->elem = LANG_IR_NO_INDEX;
  nt->name = tname;
  nt->fields = fields;
  nt->n_fields = 1u;
  m->n_types = old_n + 1u;
  for (size_t i = 0; i < m->n_types; i++) {
    if (i == pos) {
      continue;
    }
    LangIrType *t = &m->types[i];
    if (t->kind == LIR_T_ARRAY) {
      if ((size_t)t->elem >= pos) {
        t->elem++;
      }
    } else if (t->kind == LIR_T_STRUCT) {
      for (uint32_t f = 0; f < t->n_fields; f++) {
        if ((size_t)t->fields[f].type >= pos) {
          t->fields[f].type++;
        }
      }
    } else if (t->kind == LIR_T_ENUM) {
      for (uint32_t v = 0; v < t->n_variants; v++) {
        for (uint32_t pi = 0; pi < t->variants[v].n_payload; pi++) {
          if ((size_t)t->variants[v].payload_types[pi] >= pos) {
            t->variants[v].payload_types[pi]++;
          }
        }
      }
    }
  }
  for (size_t g = 0; g < m->n_globals; g++) {
    if ((size_t)m->globals[g].type >= pos) {
      m->globals[g].type++;
    }
  }
  for (size_t fi = 0; fi < m->n_funcs; fi++) {
    LangIrFunction *fn = &m->funcs[fi];
    if ((size_t)fn->ret_type >= pos) {
      fn->ret_type++;
    }
    for (size_t p = 0; p < fn->n_params; p++) {
      if ((size_t)fn->param_types[p] >= pos) {
        fn->param_types[p]++;
      }
    }
    for (size_t l = 0; l < fn->n_locals; l++) {
      if ((size_t)fn->locals[l].type >= pos) {
        fn->locals[l].type++;
      }
    }
    for (size_t ii = 0; ii < fn->n_instrs; ii++) {
      LangIrInstr *in = &fn->instrs[ii];
      if (in->type != LANG_IR_NO_INDEX && (size_t)in->type >= pos) {
        in->type++;
      }
    }
  }
  return 0;
}

static int append_unused_array_type(LangIrModule *m, uint32_t elem,
                                    int64_t len) {
  if (m->n_types == m->cap_types) {
    size_t nc = m->cap_types == 0u ? 16u : m->cap_types * 2u;
    LangIrType *grown =
        (LangIrType *)realloc(m->types, nc * sizeof(LangIrType));
    if (grown == NULL) {
      return 1;
    }
    m->types = grown;
    m->cap_types = nc;
  }
  LangIrType *nt = &m->types[m->n_types];
  memset(nt, 0, sizeof(*nt));
  nt->kind = LIR_T_ARRAY;
  nt->elem = elem;
  nt->len = len;
  nt->name = NULL;
  m->n_types++;
  return 0;
}

static int insert_instrs(LangIrModule *m, size_t fi, size_t pos,
                         const LangIrInstr *seq, size_t count) {
  if (fi >= m->n_funcs || count == 0u) {
    return 1;
  }
  LangIrFunction *fn = &m->funcs[fi];
  if (pos > fn->n_instrs) {
    return 1;
  }
  size_t old_n = fn->n_instrs;
  LangIrInstr *grown = (LangIrInstr *)realloc(
      fn->instrs, (old_n + count) * sizeof(LangIrInstr));
  if (grown == NULL) {
    return 1;
  }
  fn->instrs = grown;
  if (pos < old_n) {
    memmove(&fn->instrs[pos + count], &fn->instrs[pos],
            (old_n - pos) * sizeof(LangIrInstr));
  }
  memcpy(&fn->instrs[pos], seq, count * sizeof(LangIrInstr));
  fn->n_instrs = old_n + count;
  return 0;
}

static size_t find_ret_pos(const LangIrModule *m, size_t fi) {
  if (fi >= m->n_funcs) {
    return SIZE_MAX;
  }
  const LangIrFunction *fn = &m->funcs[fi];
  for (size_t i = fn->n_instrs; i > 0u; i--) {
    if (fn->instrs[i - 1u].op == LIR_RET) {
      return i - 1u;
    }
  }
  return SIZE_MAX;
}

static void test_reachability_and_gc(void) {
  const char *src =
      "global unused: i32 = 3;\n"
      "fn leaf() -> i32 { return unused; }\n"
      "fn helper() -> i32 { print_str(\"deadlit\"); return leaf(); }\n"
      "fn live() -> i32 { return 5; }\n"
      "fn main() -> i32 {\n"
      "  print_str(\"gone\");\n"
      "  print_nl();\n"
      "  return helper() + live();\n"
      "}\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  CHECK(has_function_named(m, "helper"));
  CHECK(has_function_named(m, "leaf"));
  /* Detach main's call to helper so helper and leaf become unreachable but
   * remain in the IR, exercising min-size reachability GC. */
  CHECK(detach_main_call(m, "helper") == 1);
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  size_t before_funcs = m->n_funcs;
  size_t before_strings = m->n_strings;
  LangIrMinSizeStats st;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m);
    return;
  }

  check_stats_invariants(&st);
  CHECK(st.functions_before == before_funcs);
  CHECK(st.strings_before == before_strings);
  CHECK(st.functions_dead == 2u);
  CHECK(st.functions_folded == 0u);
  CHECK(st.functions_removed == 2u);
  CHECK(st.globals_before == 1u && st.globals_after == 0u);
  CHECK(st.globals_removed == 1u);
  CHECK(st.dead_global_stores >= 1u);
  CHECK(st.strings_dead == 1u && st.strings_deduped == 0u);
  CHECK(st.strings_removed == 1u);
  CHECK(st.strings_after == 1u);

  CHECK(!has_function_named(m, "leaf"));
  CHECK(!has_function_named(m, "helper"));
  CHECK(has_function_named(m, "live"));
  CHECK(has_function_named(m, "main"));
  CHECK(has_function_named(m, "__lang_init_globals"));
  CHECK(has_string_data(m, "gone", 4u));
  CHECK(!has_string_data(m, "deadlit", 7u));
  CHECK(m->n_globals == 0u);

  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  /* Second run is a deterministic no-op. */
  LangIrMinSizeStats st2;
  lang_ir_issues_init(&issues);
  rc = lang_ir_min_size_module(m, &st2, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  CHECK(st2.functions_removed == 0u && st2.strings_removed == 0u &&
        st2.globals_removed == 0u && st2.instrs_removed == 0u);
  CHECK(st2.functions_after == st.functions_after);
  CHECK(st2.strings_after == st.strings_after);
  lang_ir_module_free(m);
}

static void test_folding_and_remapping(void) {
  const char *src =
      "fn rec_a(n: i32) -> i32 {\n"
      "  if n <= 0 { return 0; }\n"
      "  return 1 + rec_a(n - 1);\n"
      "}\n"
      "fn rec_b(n: i32) -> i32 {\n"
      "  if n <= 0 { return 0; }\n"
      "  return 1 + rec_b(n - 1);\n"
      "}\n"
      "fn dup_a(x: i32) -> i32 { return x + 1; }\n"
      "fn dup_b(y: i32) -> i32 { return y + 1; }\n"
      "fn dead_one() -> i32 { return 99; }\n"
      "fn main() -> i32 {\n"
      "  print_i32(rec_a(2));\n"
      "  print_i32(rec_b(3));\n"
      "  print_i32(dup_a(4));\n"
      "  print_i32(dup_b(5));\n"
      "  return 0;\n"
      "}\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  size_t before_funcs = m->n_funcs;
  LangIrMinSizeStats st;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m);
    return;
  }
  check_stats_invariants(&st);
  CHECK(st.functions_before == before_funcs);
  CHECK(st.functions_dead == 0u);
  CHECK(st.functions_folded == 2u);
  CHECK(st.functions_removed == 2u);
  CHECK(st.functions_after == before_funcs - 2u);
  CHECK(!has_function_named(m, "rec_b"));
  CHECK(!has_function_named(m, "dup_b"));
  CHECK(!has_function_named(m, "dead_one"));
  CHECK(has_function_named(m, "rec_a"));
  CHECK(has_function_named(m, "dup_a"));
  CHECK(has_function_named(m, "main"));

  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  /* All call targets must be valid after remapping/folding. */
  for (size_t fi = 0; fi < m->n_funcs; fi++) {
    const LangIrFunction *fn = &m->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op == LIR_CALL) {
        CHECK((size_t)in->a < m->n_funcs);
      }
      if (in->op == LIR_PUSH_STR) {
        CHECK((size_t)in->a < m->n_strings);
      }
    }
  }
  lang_ir_module_free(m);
}

static void test_main_representative_preserved(void) {
  const char *src =
      "fn helper() -> i32 { return helper(); }\n"
      "fn main() -> i32 { return helper(); }\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  CHECK(has_function_named(m, "helper"));
  CHECK(has_function_named(m, "main"));
  CHECK(m->funcs[0].name != NULL &&
        strcmp(m->funcs[0].name, "helper") == 0);
  LangIrMinSizeStats st;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc == 0) {
    check_stats_invariants(&st);
    CHECK(st.functions_folded == 1u);
    CHECK(st.functions_after == 1u);
    CHECK(m->n_funcs == 1u);
    CHECK(m->funcs[0].name != NULL &&
          strcmp(m->funcs[0].name, "main") == 0);
    CHECK(!has_function_named(m, "helper"));
    /* Recursive self-call stays in range. */
    size_t call_pos = SIZE_MAX;
    CHECK(find_instr(m, 0u, LIR_CALL, &call_pos));
    if (call_pos != SIZE_MAX) {
      CHECK(m->funcs[0].instrs[call_pos].a == 0u);
    }
    lang_ir_issues_init(&issues);
    CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
    lang_ir_issues_free(&issues);
  }
  lang_ir_module_free(m);
}

static void test_dead_globals_store_rewrite(void) {
  const char *src =
      "global live: i32 = 10;\n"
      "global dead: i32 = 7;\n"
      "fn main() -> i32 {\n"
      "  dead = 9;\n"
      "  print_i32(live);\n"
      "  return 0;\n"
      "}\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  LangIrMinSizeStats st;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m);
    return;
  }
  check_stats_invariants(&st);
  CHECK(st.globals_before == 2u && st.globals_after == 1u);
  CHECK(st.globals_removed == 1u);
  CHECK(st.dead_global_stores == 2u);
  CHECK(m->n_globals == 1u);
  CHECK(m->globals[0].name != NULL &&
        strcmp(m->globals[0].name, "live") == 0);
  /* Only loads/stores of the surviving global remain. */
  for (size_t fi = 0; fi < m->n_funcs; fi++) {
    const LangIrFunction *fn = &m->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op == LIR_LOAD_GLOBAL || in->op == LIR_STORE_GLOBAL) {
        CHECK(in->a == 0u);
      }
    }
  }
  CHECK(count_op(m, LIR_STORE_GLOBAL) == 1);
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
}

static void test_string_dedup_and_dead_strings(void) {
  const char *src =
      "fn main() -> i32 {\n"
      "  print_str(\"alpha\");\n"
      "  print_str(\"alpha\");\n"
      "  print_str(\"beta\");\n"
      "  return 0;\n"
      "}\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  CHECK(m->n_strings == 2u);
  uint32_t dup = 0;
  uint32_t orphan = 0;
  CHECK(append_string_copy(m, 0u, &dup) == 0);
  CHECK(append_raw_string(m, "orphan", 6u, &orphan) == 0);
  CHECK(m->n_strings == 4u);

  /* Redirect the second live PUSH_STR of "alpha" to the duplicate copy,
   * leaving the first one pointing at the original so dedup is exercised. */
  int seen_alpha = 0;
  int redirected = 0;
  for (size_t i = 0; i < m->funcs[0].n_instrs; i++) {
    LangIrInstr *in = &m->funcs[0].instrs[i];
    if (in->op == LIR_PUSH_STR && in->a == 0u) {
      seen_alpha++;
      if (seen_alpha == 2) {
        in->a = dup;
        redirected = 1;
      }
    }
  }
  CHECK(seen_alpha == 2 && redirected == 1);
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  LangIrMinSizeStats st;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m);
    return;
  }
  check_stats_invariants(&st);
  CHECK(st.strings_before == 4u);
  CHECK(st.strings_after == 2u);
  CHECK(st.strings_dead == 1u);
  CHECK(st.strings_deduped == 1u);
  CHECK(st.strings_removed == 2u);
  CHECK(m->n_strings == 2u);
  CHECK(has_string_data(m, "alpha", 5u));
  CHECK(has_string_data(m, "beta", 4u));
  CHECK(!has_string_data(m, "orphan", 6u));
  for (size_t fi = 0; fi < m->n_funcs; fi++) {
    const LangIrFunction *fn = &m->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      if (fn->instrs[i].op == LIR_PUSH_STR) {
        CHECK(fn->instrs[i].a < m->n_strings);
      }
    }
  }
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
}

static void test_determinism(void) {
  const char *src =
      "global g: i32 = 4;\n"
      "fn a(x: i32) -> i32 { return x + g; }\n"
      "fn b(x: i32) -> i32 { return x + g; }\n"
      "fn unused() -> i32 { print_str(\"nope\"); return 1; }\n"
      "fn main() -> i32 { print_i32(a(1) + b(2)); return 0; }\n";
  LangIrModule *m1 = NULL;
  LangIrModule *m2 = NULL;
  CHECK(lower_source(src, &m1) == 0 && m1 != NULL);
  CHECK(lower_source(src, &m2) == 0 && m2 != NULL);
  if (m1 == NULL || m2 == NULL) {
    lang_ir_module_free(m1);
    lang_ir_module_free(m2);
    return;
  }
  LangIrMinSizeStats s1;
  LangIrMinSizeStats s2;
  LangIrIssueList i1;
  LangIrIssueList i2;
  lang_ir_issues_init(&i1);
  lang_ir_issues_init(&i2);
  int r1 = lang_ir_min_size_module(m1, &s1, &i1);
  int r2 = lang_ir_min_size_module(m2, &s2, &i2);
  CHECK(r1 == 0 && r2 == 0 && i1.count == 0 && i2.count == 0);
  lang_ir_issues_free(&i1);
  lang_ir_issues_free(&i2);
  if (r1 == 0 && r2 == 0) {
    CHECK(memcmp(&s1, &s2, sizeof(s1)) == 0);
    size_t l1 = 0;
    size_t l2 = 0;
    char *t1 = emit_ir_to_string(m1, &l1);
    char *t2 = emit_ir_to_string(m2, &l2);
    CHECK(t1 != NULL && t2 != NULL);
    if (t1 != NULL && t2 != NULL) {
      CHECK(l1 == l2 && memcmp(t1, t2, l1) == 0);
    }
    free(t1);
    free(t2);
  }
  lang_ir_module_free(m1);
  lang_ir_module_free(m2);
}

static void test_invalid_ir_fails_closed(void) {
  const char *src = "fn main() -> i32 { return 1 + 2; }\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  size_t saved_funcs = m->n_funcs;
  size_t saved_strings = m->n_strings;
  size_t saved_globals = m->n_globals;
  LangIrOp saved_op = m->funcs[0].instrs[0].op;
  m->funcs[0].instrs[0].op = (LangIrOp)999;
  LangIrMinSizeStats st;
  /* Pre-fill stats with a sentinel so failures must zero, not leave stale
   * or partially computed statistics behind. */
  memset(&st, 0xA5, sizeof st);
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc != 0);
  CHECK(issues.count > 0);
  if (issues.count > 0) {
    CHECK(strcmp(issues.items[0].code, "E0000") == 0);
  }
  LangIrMinSizeStats zeroed;
  memset(&zeroed, 0, sizeof zeroed);
  CHECK(memcmp(&st, &zeroed, sizeof st) == 0);
  CHECK(m->n_funcs == saved_funcs);
  CHECK(m->n_strings == saved_strings);
  CHECK(m->n_globals == saved_globals);
  CHECK(m->funcs[0].instrs[0].op == (LangIrOp)999);
  lang_ir_issues_free(&issues);
  m->funcs[0].instrs[0].op = saved_op;
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
}

static void test_missing_main_fails_closed(void) {
  const char *src = "fn main() -> i32 { return 3; }\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  CHECK(m->funcs[0].name != NULL);
  m->funcs[0].name[0] = 'x';
  size_t saved_funcs = m->n_funcs;
  size_t saved_strings = m->n_strings;
  LangIrMinSizeStats st;
  memset(&st, 0x5A, sizeof st);
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc != 0);
  CHECK(issues.count > 0);
  if (issues.count > 0) {
    CHECK(strcmp(issues.items[0].code, "E0000") == 0);
  }
  LangIrMinSizeStats zeroed;
  memset(&zeroed, 0, sizeof zeroed);
  CHECK(memcmp(&st, &zeroed, sizeof st) == 0);
  CHECK(m->n_funcs == saved_funcs);
  CHECK(m->n_strings == saved_strings);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
}

static void test_null_arguments(void) {
  LangIrMinSizeStats st;
  lang_ir_min_size_stats_init(&st);
  CHECK(st.functions_before == 0u && st.instrs_after == 0u);
  lang_ir_min_size_stats_init(NULL);
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  memset(&st, 0x3C, sizeof st);
  CHECK(lang_ir_min_size_module(NULL, &st, &issues) != 0);
  CHECK(issues.count > 0);
  LangIrMinSizeStats zeroed;
  memset(&zeroed, 0, sizeof zeroed);
  CHECK(memcmp(&st, &zeroed, sizeof st) == 0);
  lang_ir_issues_free(&issues);
  CHECK(lang_ir_min_size_module(NULL, NULL, NULL) != 0);
}

static void test_unreachable_block_removal(void) {
  const char *src =
      "fn side() -> i32 { return 7; }\n"
      "fn classify(x: i32) -> i32 {\n"
      "  if x == 0 { return 1; }\n"
      "  return 2;\n"
      "}\n"
      "fn main() -> i32 { return side() + classify(0); }\n";
  LangIrModule *base = NULL;
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &base) == 0 && base != NULL);
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (base == NULL || m == NULL) {
    lang_ir_module_free(base);
    lang_ir_module_free(m);
    return;
  }
  CHECK(detach_main_call(base, "side") == 1);
  CHECK(detach_main_call(m, "side") == 1);
  int main_idx = find_function_named(m, "main");
  int classify_idx = find_function_named(m, "classify");
  int side_idx = find_function_named(m, "side");
  CHECK(main_idx >= 0 && classify_idx >= 0 && side_idx >= 0);
  if (main_idx < 0 || classify_idx < 0 || side_idx < 0) {
    lang_ir_module_free(base);
    lang_ir_module_free(m);
    return;
  }
  LangIrFunction *cls = &m->funcs[(size_t)classify_idx];
  size_t old_instrs = cls->n_instrs;
  uint32_t old_labels = cls->n_labels;
  CHECK(old_labels < UINT32_MAX);
  LangIrInstr seq[6];
  memset(seq, 0, sizeof(seq));
  seq[0].op = LIR_LABEL;
  seq[0].type = LANG_IR_NO_INDEX;
  seq[0].a = old_labels;
  seq[1].op = LIR_PUSH_I32;
  seq[1].type = LIR_T_I32;
  seq[1].i64 = 42;
  seq[1].a = LANG_IR_NO_INDEX;
  seq[2].op = LIR_POP;
  seq[2].type = LANG_IR_NO_INDEX;
  seq[2].a = LANG_IR_NO_INDEX;
  seq[3].op = LIR_CALL;
  seq[3].type = LIR_T_I32;
  seq[3].a = (uint32_t)side_idx;
  seq[3].b = 0u;
  seq[4].op = LIR_POP;
  seq[4].type = LANG_IR_NO_INDEX;
  seq[4].a = LANG_IR_NO_INDEX;
  seq[5].op = LIR_JMP;
  seq[5].type = LANG_IR_NO_INDEX;
  seq[5].a = old_labels;
  CHECK(insert_instrs(m, (size_t)classify_idx, old_instrs, seq, 6u) == 0);
  cls->n_labels = old_labels + 1u;

  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(base, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  LangIrMinSizeStats sb;
  LangIrMinSizeStats st;
  lang_ir_issues_init(&issues);
  int rb = lang_ir_min_size_module(base, &sb, &issues);
  CHECK(rb == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rb != 0 || rc != 0) {
    lang_ir_module_free(base);
    lang_ir_module_free(m);
    return;
  }
  check_stats_invariants(&sb);
  check_stats_invariants(&st);
  CHECK(st.functions_dead == 1u);
  CHECK(sb.functions_dead == 1u);
  CHECK(st.instrs_before == sb.instrs_before + 6u);
  CHECK(st.instrs_after == sb.instrs_after);
  CHECK(st.instrs_removed == sb.instrs_removed + 6u);
  CHECK(!has_function_named(m, "side"));
  CHECK(has_function_named(m, "classify"));
  int cls_after = find_function_named(m, "classify");
  CHECK(cls_after >= 0);
  if (cls_after >= 0) {
    const LangIrFunction *c2 = &m->funcs[(size_t)cls_after];
    /* The early-return cold arm is outlined with one synthetic label. */
    CHECK(c2->n_labels == old_labels + 1u);
  }
  size_t lb = 0u;
  size_t lm = 0u;
  char *tb = emit_ir_to_string(base, &lb);
  char *tm = emit_ir_to_string(m, &lm);
  CHECK(tb != NULL && tm != NULL);
  if (tb != NULL && tm != NULL) {
    CHECK(lb == lm && memcmp(tb, tm, lb) == 0);
  }
  free(tb);
  free(tm);
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  /* Removing the unreachable call made `side` collectable in the same run,
   * and a second run is a no-op. */
  LangIrMinSizeStats st2;
  lang_ir_issues_init(&issues);
  rc = lang_ir_min_size_module(m, &st2, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  check_stats_invariants(&st2);
  CHECK(st2.functions_removed == 0u);
  CHECK(st2.instrs_removed == 0u);
  CHECK(st2.locals_removed == 0u);
  CHECK(st2.types_removed == 0u);
  lang_ir_module_free(base);
  lang_ir_module_free(m);
}

static void test_dead_stack_cleanup_and_traps(void) {
  const char *src =
      "fn helper(x: i32) -> i32 { return x; }\n"
      "fn main() -> i32 { return helper(3); }\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  int helper_idx = find_function_named(m, "helper");
  CHECK(helper_idx >= 0);
  if (helper_idx < 0) {
    lang_ir_module_free(m);
    return;
  }
  LangIrFunction *fn = &m->funcs[(size_t)helper_idx];
  size_t old_instrs = fn->n_instrs;
  size_t ret_pos = find_ret_pos(m, (size_t)helper_idx);
  CHECK(ret_pos != SIZE_MAX);
  if (ret_pos == SIZE_MAX) {
    lang_ir_module_free(m);
    return;
  }
  LangIrInstr seq[44];
  memset(seq, 0, sizeof(seq));
  size_t n = 0u;
#define PUSH_I32_SEQ(v)                                                        \
  do {                                                                         \
    seq[n].op = LIR_PUSH_I32;                                                  \
    seq[n].type = LIR_T_I32;                                                   \
    seq[n].a = LANG_IR_NO_INDEX;                                               \
    seq[n].i64 = (v);                                                          \
    n++;                                                                       \
  } while (0)
#define SIMPLE_SEQ(op_, type_)                                                 \
  do {                                                                         \
    seq[n].op = (op_);                                                         \
    seq[n].type = (type_);                                                     \
    seq[n].a = LANG_IR_NO_INDEX;                                               \
    n++;                                                                       \
  } while (0)
  /* Safe constant add: 1 + 2. */
  PUSH_I32_SEQ(1);
  PUSH_I32_SEQ(2);
  SIMPLE_SEQ(LIR_ADD, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  /* Safe local load discard. */
  seq[n].op = LIR_LOAD_LOCAL;
  seq[n].type = LIR_T_I32;
  seq[n].a = 0u;
  n++;
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  /* Safe bitwise constant op. */
  PUSH_I32_SEQ(3);
  PUSH_I32_SEQ(4);
  SIMPLE_SEQ(LIR_BITAND, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  /* Safe DUP; POP on the already-pushed return value. */
  SIMPLE_SEQ(LIR_DUP, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  /* Safe numeric comparison discard. */
  PUSH_I32_SEQ(1);
  PUSH_I32_SEQ(2);
  SIMPLE_SEQ(LIR_LT, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  /* Unsafe: division by zero must be preserved (R0003 trap). */
  PUSH_I32_SEQ(1);
  PUSH_I32_SEQ(0);
  SIMPLE_SEQ(LIR_DIV, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  /* Unsafe: unknown signed add may overflow (R0002 trap). */
  seq[n].op = LIR_LOAD_LOCAL;
  seq[n].type = LIR_T_I32;
  seq[n].a = 0u;
  n++;
  PUSH_I32_SEQ(1);
  SIMPLE_SEQ(LIR_ADD, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  /* Unsafe: constant signed add overflows (R0002 trap). */
  PUSH_I32_SEQ(2147483647);
  PUSH_I32_SEQ(1);
  SIMPLE_SEQ(LIR_ADD, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  /* Safe signed constant shifts: positive in-range counts (R0002 proven
   * absent), both logical-width masking SHL and arithmetic SHR. */
  PUSH_I32_SEQ(16);
  PUSH_I32_SEQ(2);
  SIMPLE_SEQ(LIR_SHR, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  PUSH_I32_SEQ(3);
  PUSH_I32_SEQ(4);
  SIMPLE_SEQ(LIR_SHL, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  /* Unsafe signed shifts: negative count and out-of-range count trap R0002. */
  PUSH_I32_SEQ(1);
  PUSH_I32_SEQ(-1);
  SIMPLE_SEQ(LIR_SHL, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
  PUSH_I32_SEQ(1);
  PUSH_I32_SEQ(32);
  SIMPLE_SEQ(LIR_SHL, LIR_T_I32);
  SIMPLE_SEQ(LIR_POP, LANG_IR_NO_INDEX);
#undef PUSH_I32_SEQ
#undef SIMPLE_SEQ
  CHECK(n == 44u);
  CHECK(insert_instrs(m, (size_t)helper_idx, ret_pos, seq, n) == 0);

  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  LangIrMinSizeStats st;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m);
    return;
  }
  check_stats_invariants(&st);
  CHECK(st.instrs_removed >= 24u);
  int after_idx = find_function_named(m, "helper");
  CHECK(after_idx >= 0);
  if (after_idx >= 0) {
    const LangIrFunction *fn2 = &m->funcs[(size_t)after_idx];
    /* 24 safe instructions vanish; 20 unsafe/trapping instructions stay. */
    CHECK(fn2->n_instrs == old_instrs + 20u);
    size_t ndiv = 0u;
    size_t nadd = 0u;
    size_t nshl = 0u;
    for (size_t i = 0; i < fn2->n_instrs; i++) {
      if (fn2->instrs[i].op == LIR_DIV) {
        ndiv++;
      }
      if (fn2->instrs[i].op == LIR_ADD) {
        nadd++;
      }
      if (fn2->instrs[i].op == LIR_SHL) {
        nshl++;
      }
    }
    CHECK(ndiv == 1u);
    CHECK(nadd == 2u);
    CHECK(nshl == 2u);
  }
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  LangIrMinSizeStats st2;
  lang_ir_issues_init(&issues);
  rc = lang_ir_min_size_module(m, &st2, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  CHECK(st2.instrs_removed == 0u);
  lang_ir_module_free(m);
}

static void test_dead_store_fixed_point_and_side_effects(void) {
  const char *src =
      "global live: i32 = 10;\n"
      "global dead_expr: i32 = 1 + 2;\n"
      "global dead_str: str = \"orphan\";\n"
      "fn main() -> i32 {\n"
      "  print_i32(live);\n"
      "  return 0;\n"
      "}\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  LangIrMinSizeStats st;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m);
    return;
  }
  check_stats_invariants(&st);
  CHECK(st.globals_before == 3u && st.globals_after == 1u);
  CHECK(st.globals_removed == 2u);
  CHECK(st.dead_global_stores == 2u);
  CHECK(st.strings_before == 1u && st.strings_after == 0u);
  CHECK(st.strings_dead == 1u && st.strings_removed == 1u);
  CHECK(m->n_globals == 1u);
  CHECK(m->n_strings == 0u);
  CHECK(count_op(m, LIR_PUSH_STR) == 0);
  CHECK(count_op(m, LIR_ADD) == 0);
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  LangIrMinSizeStats st2;
  lang_ir_issues_init(&issues);
  rc = lang_ir_min_size_module(m, &st2, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  CHECK(st2.globals_removed == 0u && st2.strings_removed == 0u &&
        st2.instrs_removed == 0u && st2.dead_global_stores == 0u);
  lang_ir_module_free(m);

  const char *side_src =
      "global live: i32 = 0;\n"
      "global dead: i32 = 0;\n"
      "fn bump() -> i32 { print_str(\"bump\"); return 5; }\n"
      "fn main() -> i32 { dead = bump(); return live; }\n";
  LangIrModule *m2 = NULL;
  CHECK(lower_source(side_src, &m2) == 0 && m2 != NULL);
  if (m2 == NULL) {
    return;
  }
  LangIrMinSizeStats st3;
  lang_ir_issues_init(&issues);
  rc = lang_ir_min_size_module(m2, &st3, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m2);
    return;
  }
  check_stats_invariants(&st3);
  CHECK(st3.globals_removed == 1u);
  CHECK(st3.dead_global_stores == 2u);
  CHECK(count_op(m2, LIR_CALL) == 1);
  CHECK(has_function_named(m2, "bump"));
  CHECK(has_string_data(m2, "bump", 4u));
  CHECK(count_op(m2, LIR_POP) >= 1);
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m2, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m2);
}

static void test_local_compaction_and_renumbering(void) {
  const char *src =
      "fn calc(x: i32) -> i32 {\n"
      "  i32 a = x + 1;\n"
      "  return a;\n"
      "}\n"
      "fn ignore(p: i32) -> i32 { return 7; }\n"
      "fn main() -> i32 { return calc(4) + ignore(9); }\n";
  LangIrModule *base = NULL;
  LangIrModule *inj = NULL;
  CHECK(lower_source(src, &base) == 0 && base != NULL);
  CHECK(lower_source(src, &inj) == 0 && inj != NULL);
  if (base == NULL || inj == NULL) {
    lang_ir_module_free(base);
    lang_ir_module_free(inj);
    return;
  }
  int calc_idx = find_function_named(inj, "calc");
  int main_idx = find_function_named(inj, "main");
  CHECK(calc_idx >= 0 && main_idx >= 0);
  if (calc_idx < 0 || main_idx < 0) {
    lang_ir_module_free(base);
    lang_ir_module_free(inj);
    return;
  }
  CHECK(inj->funcs[(size_t)calc_idx].n_params == 1u);
  CHECK(inj->funcs[(size_t)calc_idx].n_locals >= 2u);
  CHECK(insert_unused_local(inj, (size_t)calc_idx, 1u, "unused_tmp",
                            LIR_T_I32) == 0);
  size_t main_nl = inj->funcs[(size_t)main_idx].n_locals;
  CHECK(insert_unused_local(inj, (size_t)main_idx, main_nl, "unused_main",
                            LIR_T_I32) == 0);

  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(inj, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  LangIrMinSizeStats sb;
  LangIrMinSizeStats si;
  lang_ir_issues_init(&issues);
  int rb = lang_ir_min_size_module(base, &sb, &issues);
  CHECK(rb == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  int ri = lang_ir_min_size_module(inj, &si, &issues);
  CHECK(ri == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rb != 0 || ri != 0) {
    lang_ir_module_free(base);
    lang_ir_module_free(inj);
    return;
  }
  check_stats_invariants(&sb);
  check_stats_invariants(&si);
  CHECK(si.locals_before == sb.locals_before + 2u);
  CHECK(si.locals_after == sb.locals_after);
  CHECK(si.locals_removed == sb.locals_removed + 2u);
  CHECK(si.types_before == sb.types_before);
  CHECK(si.types_after == sb.types_after);
  size_t lb = 0u;
  size_t li = 0u;
  char *tb = emit_ir_to_string(base, &lb);
  char *ti = emit_ir_to_string(inj, &li);
  CHECK(tb != NULL && ti != NULL);
  if (tb != NULL && ti != NULL) {
    CHECK(lb == li && memcmp(tb, ti, lb) == 0);
  }
  free(tb);
  free(ti);

  int calc_after = find_function_named(inj, "calc");
  int ignore_after = find_function_named(inj, "ignore");
  int main_after = find_function_named(inj, "main");
  CHECK(calc_after >= 0 && ignore_after >= 0 && main_after >= 0);
  if (calc_after >= 0 && ignore_after >= 0 && main_after >= 0) {
    CHECK(inj->funcs[(size_t)calc_after].n_locals == 2u);
    CHECK(inj->funcs[(size_t)ignore_after].n_locals == 1u);
    CHECK(inj->funcs[(size_t)ignore_after].locals[0].type == LIR_T_I32);
    CHECK(inj->funcs[(size_t)main_after].n_locals == 0u);
  }
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(inj, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  LangIrMinSizeStats si2;
  lang_ir_issues_init(&issues);
  ri = lang_ir_min_size_module(inj, &si2, &issues);
  CHECK(ri == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  CHECK(si2.locals_removed == 0u && si2.types_removed == 0u &&
        si2.instrs_removed == 0u);
  lang_ir_module_free(base);
  lang_ir_module_free(inj);
}

static void test_type_compaction_and_renumbering(void) {
  const char *src =
      "struct Pair { a: i32, b: i32 }\n"
      "struct Outer { pair: Pair, n: i32 }\n"
      "enum Shape { Empty, Circle(i32) }\n"
      "fn shape_tag(s: Shape) -> i32 {\n"
      "  match s {\n"
      "    Shape::Empty => { return 0; }\n"
      "    Shape::Circle => { return 1; }\n"
      "  }\n"
      "  return -1;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  Pair p = Pair(1, 2);\n"
      "  Outer o = Outer(p, 3);\n"
      "  i32[2] arr = [3, 4];\n"
      "  return p.a + arr[1] + o.n + shape_tag(Shape::Circle(3));\n"
      "}\n";
  LangIrModule *base = NULL;
  LangIrModule *inj = NULL;
  CHECK(lower_source(src, &base) == 0 && base != NULL);
  CHECK(lower_source(src, &inj) == 0 && inj != NULL);
  if (base == NULL || inj == NULL) {
    lang_ir_module_free(base);
    lang_ir_module_free(inj);
    return;
  }
  CHECK(base->n_types > LANG_IR_PRIM_COUNT);
  CHECK(insert_unused_struct_type(inj, LANG_IR_PRIM_COUNT,
                                  "__UnusedType") == 0);
  CHECK(append_unused_array_type(inj, (uint32_t)LANG_IR_PRIM_COUNT, 3) == 0);

  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(inj, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  LangIrMinSizeStats sb;
  LangIrMinSizeStats si;
  lang_ir_issues_init(&issues);
  int rb = lang_ir_min_size_module(base, &sb, &issues);
  CHECK(rb == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  int ri = lang_ir_min_size_module(inj, &si, &issues);
  CHECK(ri == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rb != 0 || ri != 0) {
    lang_ir_module_free(base);
    lang_ir_module_free(inj);
    return;
  }
  check_stats_invariants(&sb);
  check_stats_invariants(&si);
  CHECK(si.types_before == sb.types_before + 2u);
  CHECK(si.types_after == sb.types_after);
  CHECK(si.types_removed == sb.types_removed + 2u);
  CHECK(si.types_after >= LANG_IR_PRIM_COUNT);
  CHECK(si.instrs_after == sb.instrs_after);
  size_t lb = 0u;
  size_t li = 0u;
  char *tb = emit_ir_to_string(base, &lb);
  char *ti = emit_ir_to_string(inj, &li);
  CHECK(tb != NULL && ti != NULL);
  if (tb != NULL && ti != NULL) {
    CHECK(lb == li && memcmp(tb, ti, lb) == 0);
  }
  free(tb);
  free(ti);
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(inj, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  LangIrMinSizeStats si2;
  lang_ir_issues_init(&issues);
  ri = lang_ir_min_size_module(inj, &si2, &issues);
  CHECK(ri == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  CHECK(si2.types_removed == 0u && si2.locals_removed == 0u &&
        si2.instrs_removed == 0u);
  lang_ir_module_free(base);
  lang_ir_module_free(inj);
}


static void test_branch_layout_cleanup(void) {
  const char *src =
      "fn main() -> i32 {\n"
      "  i32 x = 1;\n"
      "  if x > 0 { }\n"
      "  return x;\n"
      "}\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  int fi = find_function_named(m, "main");
  CHECK(fi >= 0);
  if (fi < 0) {
    lang_ir_module_free(m);
    return;
  }
  LangIrFunction *fn = &m->funcs[(size_t)fi];
  size_t jz_pos = SIZE_MAX;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    if (fn->instrs[i].op == LIR_JZ) {
      jz_pos = i;
      break;
    }
  }
  CHECK(jz_pos != SIZE_MAX);
  if (jz_pos == SIZE_MAX) {
    lang_ir_module_free(m);
    return;
  }
  uint32_t old_target = fn->instrs[jz_pos].a;
  size_t label_pos = SIZE_MAX;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    if (fn->instrs[i].op == LIR_LABEL &&
        fn->instrs[i].a == old_target) {
      label_pos = i;
      break;
    }
  }
  CHECK(label_pos != SIZE_MAX && fn->n_labels < UINT32_MAX);
  if (label_pos == SIZE_MAX || fn->n_labels == UINT32_MAX) {
    lang_ir_module_free(m);
    return;
  }
  uint32_t tramp = fn->n_labels;
  LangIrInstr seq[2];
  memset(seq, 0, sizeof(seq));
  seq[0].op = LIR_LABEL;
  seq[0].type = LANG_IR_NO_INDEX;
  seq[0].a = tramp;
  seq[1].op = LIR_JMP;
  seq[1].type = LANG_IR_NO_INDEX;
  seq[1].a = old_target;
  CHECK(insert_instrs(m, (size_t)fi, label_pos, seq, 2u) == 0);
  fn->n_labels = tramp + 1u;
  fn->instrs[jz_pos].a = tramp;

  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  LangIrMinSizeStats st;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m);
    return;
  }
  check_stats_invariants(&st);
  CHECK(st.jumps_threaded >= 1u);
  CHECK(st.jumps_removed + st.conditionals_folded >= 1u);
  CHECK(st.instrs_after < st.instrs_before);
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  LangIrMinSizeStats st2;
  lang_ir_issues_init(&issues);
  rc = lang_ir_min_size_module(m, &st2, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  check_stats_invariants(&st2);
  CHECK(st2.jumps_threaded == 0u && st2.jumps_removed == 0u &&
        st2.conditionals_folded == 0u && st2.instrs_removed == 0u);
  lang_ir_module_free(m);
}

static void test_cold_layout_and_branch_stats(void) {
  const char *src =
      "fn pick(x: i32) -> i32 {\n"
      "  if x < 0 { return 0; }\n"
      "  if x == 5 { return 10; }\n"
      "  if !(x == 7) { return x + 1; }\n"
      "  return 42;\n"
      "}\n"
      "fn branchy(a: i32, b: i32) -> i32 {\n"
      "  if a == 0 { return b + 1; } else { return b * 3; }\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(pick(-1) + pick(5) + pick(8) + pick(7));\n"
      "  print_nl();\n"
      "  print_i32(branchy(0, 4) + branchy(1, 4));\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  LangIrMinSizeStats st;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m);
    return;
  }
  check_stats_invariants(&st);
  CHECK(st.cold_blocks_moved >= 1u);
  CHECK(st.cold_instrs_moved >= 1u);
  CHECK(st.cold_branch_inversions >= 1u);
  CHECK(st.branches_inverted >= 1u);
  CHECK(st.instrs_after <= st.instrs_before + st.cold_branch_inversions);
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  /* Idempotence: a second min-size run must not reorder anything. */
  LangIrMinSizeStats st2;
  lang_ir_issues_init(&issues);
  rc = lang_ir_min_size_module(m, &st2, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  check_stats_invariants(&st2);
  CHECK(st2.cold_blocks_moved == 0u);
  CHECK(st2.cold_branch_inversions == 0u);
  CHECK(st2.branches_inverted == 0u);
  CHECK(st2.instrs_added == 0u);
  CHECK(st2.instrs_removed == 0u);
  CHECK(st2.jumps_removed == 0u);
  lang_ir_module_free(m);
}

static void test_peephole_cleanup_and_stats(void) {
  const char *src =
      "fn main() -> i32 {\n"
      "  i32 x = 5;\n"
      "  x = x;\n"
      "  bool b = true;\n"
      "  b = !b;\n"
      "  bool c = !(!b);\n"
      "  if b { print_i32(x); print_nl(); }\n"
      "  if false { print_i32(99); }\n"
      "  return 0;\n"
      "}\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  LangIrMinSizeStats st;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m);
    return;
  }
  check_stats_invariants(&st);
  CHECK(st.peepholes_applied >= 4u);
  CHECK(st.peephole_estimated_bytes_saved >= 10u);
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  /* Idempotence: second run applies no peephole and saves no bytes. */
  LangIrMinSizeStats st2;
  lang_ir_issues_init(&issues);
  rc = lang_ir_min_size_module(m, &st2, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  check_stats_invariants(&st2);
  CHECK(st2.peepholes_applied == 0u);
  CHECK(st2.peephole_estimated_bytes_saved == 0u);
  CHECK(st2.instrs_removed == 0u);
  lang_ir_module_free(m);
}

static void test_dead_stack_unknown_safe_folds(void) {
  const char *src =
      "fn helper(x: i32) -> i32 { return x; }\n"
      "fn main() -> i32 { return helper(4); }\n";
  LangIrModule *m = NULL;
  CHECK(lower_source(src, &m) == 0 && m != NULL);
  if (m == NULL) {
    return;
  }
  int helper_idx = find_function_named(m, "helper");
  CHECK(helper_idx >= 0);
  if (helper_idx < 0) {
    lang_ir_module_free(m);
    return;
  }
  LangIrFunction *fn = &m->funcs[(size_t)helper_idx];
  size_t old_instrs = fn->n_instrs;
  size_t ret_pos = find_ret_pos(m, (size_t)helper_idx);
  CHECK(ret_pos != SIZE_MAX);
  if (ret_pos == SIZE_MAX) {
    lang_ir_module_free(m);
    return;
  }
  LangIrInstr seq[80];
  memset(seq, 0, sizeof(seq));
  size_t n = 0u;
#define P32(v)                                                                 \
  do {                                                                         \
    seq[n].op = LIR_PUSH_I32;                                                  \
    seq[n].type = LIR_T_I32;                                                   \
    seq[n].a = LANG_IR_NO_INDEX;                                               \
    seq[n].i64 = (v);                                                          \
    n++;                                                                       \
  } while (0)
#define LOADX()                                                                \
  do {                                                                         \
    seq[n].op = LIR_LOAD_LOCAL;                                                \
    seq[n].type = LIR_T_I32;                                                   \
    seq[n].a = 0u;                                                             \
    n++;                                                                       \
  } while (0)
#define OP(op_)                                                                \
  do {                                                                         \
    seq[n].op = (op_);                                                         \
    seq[n].type = LIR_T_I32;                                                   \
    seq[n].a = LANG_IR_NO_INDEX;                                               \
    n++;                                                                       \
  } while (0)
#define POP()                                                                  \
  do {                                                                         \
    seq[n].op = LIR_POP;                                                       \
    seq[n].type = LANG_IR_NO_INDEX;                                            \
    seq[n].a = LANG_IR_NO_INDEX;                                               \
    n++;                                                                       \
  } while (0)
  /* Safe unknown-operand identities (x is parameter local 0):
   * x+0, x-0, x*0, x*1, x/1, x%1, x<<2, x>>3. */
  LOADX(); P32(0); OP(LIR_ADD); POP();
  LOADX(); P32(0); OP(LIR_SUB); POP();
  LOADX(); P32(0); OP(LIR_MUL); POP();
  LOADX(); P32(1); OP(LIR_MUL); POP();
  LOADX(); P32(1); OP(LIR_DIV); POP();
  LOADX(); P32(1); OP(LIR_MOD); POP();
  LOADX(); P32(2); OP(LIR_SHL); POP();
  LOADX(); P32(3); OP(LIR_SHR); POP();
  /* Unsafe: unknown x+1 may overflow R0002; x/0 and x<<32 trap. */
  LOADX(); P32(1); OP(LIR_ADD); POP();
  LOADX(); P32(0); OP(LIR_DIV); POP();
  LOADX(); P32(32); OP(LIR_SHL); POP();
#undef P32
#undef LOADX
#undef OP
#undef POP
  size_t safe_instrs = 8u * 4u;
  size_t unsafe_instrs = 3u * 4u;
  CHECK(n == safe_instrs + unsafe_instrs);
  CHECK(insert_instrs(m, (size_t)helper_idx, ret_pos, seq, n) == 0);

  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  CHECK(lang_ir_verify_module(m, &issues) == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);

  LangIrMinSizeStats st;
  lang_ir_issues_init(&issues);
  int rc = lang_ir_min_size_module(m, &st, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
    lang_ir_module_free(m);
    return;
  }
  check_stats_invariants(&st);
  int after_idx = find_function_named(m, "helper");
  CHECK(after_idx >= 0);
  if (after_idx >= 0) {
    const LangIrFunction *fn2 = &m->funcs[(size_t)after_idx];
    CHECK(fn2->n_instrs == old_instrs + unsafe_instrs);
    size_t nadd = 0u, ndiv = 0u, nshl = 0u;
    for (size_t i = 0; i < fn2->n_instrs; i++) {
      if (fn2->instrs[i].op == LIR_ADD) nadd++;
      if (fn2->instrs[i].op == LIR_DIV) ndiv++;
      if (fn2->instrs[i].op == LIR_SHL) nshl++;
    }
    CHECK(nadd == 1u && ndiv == 1u && nshl == 1u);
  }
  LangIrMinSizeStats st2;
  lang_ir_issues_init(&issues);
  rc = lang_ir_min_size_module(m, &st2, &issues);
  CHECK(rc == 0 && issues.count == 0);
  lang_ir_issues_free(&issues);
  CHECK(st2.instrs_removed == 0u);
  lang_ir_module_free(m);
}

int main(void) {
  test_reachability_and_gc();
  test_folding_and_remapping();
  test_main_representative_preserved();
  test_dead_globals_store_rewrite();
  test_string_dedup_and_dead_strings();
  test_unreachable_block_removal();
  test_dead_stack_cleanup_and_traps();
  test_dead_stack_unknown_safe_folds();
  test_dead_store_fixed_point_and_side_effects();
  test_local_compaction_and_renumbering();
  test_type_compaction_and_renumbering();
  test_branch_layout_cleanup();
  test_cold_layout_and_branch_stats();
  test_peephole_cleanup_and_stats();
  test_determinism();
  test_invalid_ir_fails_closed();
  test_missing_main_fails_closed();
  test_null_arguments();
  if (g_failures != 0) {
    fprintf(stderr, "min_size tests: %d/%d checks failed\n", g_failures,
            g_checks);
    return 1;
  }
  printf("min_size tests: %d checks passed\n", g_checks);
  return 0;
}
