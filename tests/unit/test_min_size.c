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
  CHECK(st->instrs_removed == st->instrs_before - st->instrs_after);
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

int main(void) {
  test_reachability_and_gc();
  test_folding_and_remapping();
  test_main_representative_preserved();
  test_dead_globals_store_rewrite();
  test_string_dedup_and_dead_strings();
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
