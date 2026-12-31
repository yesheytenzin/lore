// expect-error: E0000  (internal_error: verifier/optimizer fail closed on
// corrupted or out-of-range IR; internal-only, not triggerable by source)
#include "../../src/backend/direct_x64.h"
#include "../../src/frontend/frontend.h"
#include "../../src/ir/ir.h"
#include "../../src/ir/layout.h"
#include "../../src/ir/min_size.h"
#include "../../src/ir/optimize.h"
#include "../../src/ir/verify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) && defined(__x86_64__)
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static int g_checks = 0;
static int g_failures = 0;

static void check(int cond, const char *what) {
  g_checks++;
  if (!cond) {
    g_failures++;
    fprintf(stderr, "FAIL: %s\n", what);
  }
}

static int parse_check_lower(const char *src, LangIrModule **out_ir,
                             LangIrIssueList *issues) {
  const char *path = "<test>";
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
  int rc = lang_ir_lower_module(mod, src, len, out_ir, issues);
  lang_module_free(mod);
  return rc;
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

static char *emit_asm_to_string(const LangIrModule *m, size_t *out_len) {
  char *buf = NULL;
  size_t len = 0;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  FILE *f = open_memstream(&buf, &len);
  if (f == NULL) {
    return NULL;
  }
  int rc = direct_x64_emit_asm(m, f, &issues);
  lang_ir_issues_free(&issues);
  if (rc != 0) {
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

static const char *k_valid_program =
    "const LIMIT: i32 = 3;\n"
    "global total: i32 = 1;\n"
    "fn add(a: i32, b: i32) -> i32 { return a + b; }\n"
    "fn fact(n: i64) -> i64 {\n"
    "  if n <= 1 { return 1; }\n"
    "  return n * fact(n - 1);\n"
    "}\n"
    "fn main() -> i32 {\n"
    "  i32[3] a = [1, 2, LIMIT];\n"
    "  a[1] = 5;\n"
    "  i32 sum = 0;\n"
    "  for v in a { sum = sum + v; }\n"
    "  i32 x = add(a[0], a[2]);\n"
    "  bool ok = x == 4 && sum == 9;\n"
    "  f64 f = 1.5 + 2.25;\n"
    "  bool ok2 = f == 3.75 && !false;\n"
    "  str s = \"hi\";\n"
    "  bool ok3 = s == \"hi\";\n"
    "  if ok && ok2 && ok3 {\n"
    "    print_str(\"ok\");\n"
    "    print_nl();\n"
    "  } else {\n"
    "    eprint_str(\"bad\");\n"
    "  }\n"
    "  print_i32(x);\n"
    "  print_nl();\n"
    "  print_i64(fact(5));\n"
    "  print_nl();\n"
    "  print_u64(42);\n"
    "  print_nl();\n"
    "  print_bool(ok);\n"
    "  print_nl();\n"
    "  while x > 0 { x = x - 1; }\n"
    "  sum = sum + total;\n"
    "  return x;\n"
    "}\n";

static void test_lower_and_verify(void) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(k_valid_program, &irm, &issues);
  check(rc == 0, "valid program lowers");
  check(issues.count == 0, "valid lowering has no issues");
  check(irm != NULL, "valid lowering returns module");
  if (irm != NULL) {
    lang_ir_issues_init(&issues);
    int vrc = lang_ir_verify_module(irm, &issues);
    check(vrc == 0, "valid program verifies");
    check(issues.count == 0, "valid program has no verifier issues");
    check(irm->n_funcs >= 4, "function table includes user functions");
    check(irm->n_globals == 1, "global table includes global");
    check(irm->has_init == 1, "global initializer synthesized");
    check(irm->n_strings >= 2, "string literals interned");
    check(irm->types[0].kind == LIR_T_VOID, "primitive type layout");
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
}

static void test_verifier_rejects_corruption(void) {
  const char *src = "fn main() -> i32 { i32 x = 1 + 2; return x; }\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0 && irm != NULL, "corruption fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  LangIrFunction *main_fn = &irm->funcs[0];
  size_t add_pos = SIZE_MAX;
  size_t load_pos = SIZE_MAX;
  for (size_t i = 0; i < main_fn->n_instrs; i++) {
    if (main_fn->instrs[i].op == LIR_ADD) {
      add_pos = i;
    }
    if (main_fn->instrs[i].op == LIR_LOAD_LOCAL) {
      load_pos = i;
    }
  }
  check(add_pos != SIZE_MAX, "fixture has add instruction");
  check(load_pos != SIZE_MAX, "fixture has load.local instruction");
  if (add_pos != SIZE_MAX) {
    uint32_t saved = main_fn->instrs[add_pos].type;
    main_fn->instrs[add_pos].type = LIR_T_BOOL;
    lang_ir_issues_init(&issues);
    int vrc = lang_ir_verify_module(irm, &issues);
    check(vrc != 0, "verifier rejects corrupted add type");
    check(issues.count > 0, "corrupted add produces issue");
    if (issues.count > 0) {
      check(strcmp(issues.items[0].code, "E0000") == 0,
            "corruption issue uses E0000");
    }
    lang_ir_issues_free(&issues);
    main_fn->instrs[add_pos].type = saved;
  }
  if (load_pos != SIZE_MAX) {
    uint32_t saved_a = main_fn->instrs[load_pos].a;
    main_fn->instrs[load_pos].a = 9999u;
    lang_ir_issues_init(&issues);
    int vrc = lang_ir_verify_module(irm, &issues);
    check(vrc != 0, "verifier rejects out-of-range local index");
    check(issues.count > 0, "bad local index produces issue");
    if (issues.count > 0) {
      check(strcmp(issues.items[0].code, "E0000") == 0,
            "bad local issue uses E0000");
    }
    lang_ir_issues_free(&issues);
    main_fn->instrs[load_pos].a = saved_a;
  }
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(irm, &issues) == 0,
        "restored IR verifies cleanly");
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
}

static void test_deterministic_dumps(void) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  check(parse_check_lower(k_valid_program, &a, &issues) == 0, "lower a");
  lang_ir_issues_init(&issues);
  check(parse_check_lower(k_valid_program, &b, &issues) == 0, "lower b");
  lang_ir_issues_free(&issues);
  if (a != NULL && b != NULL) {
    size_t alen = 0;
    size_t blen = 0;
    char *air = emit_ir_to_string(a, &alen);
    char *bir = emit_ir_to_string(b, &blen);
    check(air != NULL && bir != NULL, "IR dumps emitted");
    if (air != NULL && bir != NULL) {
      check(alen == blen && memcmp(air, bir, alen) == 0,
            "IR text is deterministic");
      check(alen > 200, "IR text is non-trivial");
    }
    free(air);
    free(bir);
    char *ac = emit_asm_to_string(a, &alen);
    char *bc = emit_asm_to_string(b, &blen);
    check(ac != NULL && bc != NULL, "direct asm dumps emitted");
    if (ac != NULL && bc != NULL) {
      check(alen == blen && memcmp(ac, bc, alen) == 0,
            "direct asm text is deterministic");
      check(strstr(ac, ".text") != NULL,
            "direct asm has text section");
      check(strstr(ac, "lang_fn_") != NULL, "direct asm has functions");
    }
    free(ac);
    free(bc);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(a);
  lang_ir_module_free(b);
}

static void test_struct_enum_strings_lower(void) {
  const char *src =
      "struct Pair { a: i32, b: i32 }\n"
      "enum Shape { Empty, Circle(i32), Rect(i32, i32) }\n"
      "fn make(k: i32) -> Shape {\n"
      "  if k == 0 { return Shape::Empty; }\n"
      "  if k == 1 { return Shape::Circle(3); }\n"
      "  return Shape::Rect(2, 4);\n"
      "}\n"
      "fn tag(s: Shape) -> i32 {\n"
      "  match s {\n"
      "    Shape::Empty => { return 0; }\n"
      "    Shape::Circle => { return 1; }\n"
      "    Shape::Rect => { return 2; }\n"
      "  }\n"
      "  return -1;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  Pair p = Pair(1, 2);\n"
      "  p.a += 5;\n"
      "  str a = \"ab\";\n"
      "  str b = \"cd\";\n"
      "  str c = str_concat(a, b);\n"
      "  usize n = str_len(c);\n"
      "  u8 ch = c[1];\n"
      "  bool ok = a == \"ab\" && ch == 98 && n == 4;\n"
      "  i32 t = tag(make(2));\n"
      "  assert(ok && p.a == 6 && p.b == 2 && t == 2);\n"
      "  match t { 0 => { print_str(\"e\"); } _ => { print_str(\"r\"); } }\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0 && irm != NULL, "aggregate/string program lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  lang_ir_issues_init(&issues);
  int vrc = lang_ir_verify_module(irm, &issues);
  check(vrc == 0 && issues.count == 0,
        "aggregate/string program verifies");
  lang_ir_issues_free(&issues);
  size_t clen = 0;
  char *c = emit_asm_to_string(irm, &clen);
  check(c != NULL, "aggregate/string direct asm emits");
  if (c != NULL) {
    check(strstr(c, "lang_fn_") != NULL, "direct asm has functions");
    free(c);
  }
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module(irm, 2, &issues) == 0 &&
            issues.count == 0,
        "aggregate/string program optimizes");
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
}

static void test_compound_assignment_lowers(void) {
  const char *src =
      "struct Box { v: i32 }\n"
      "fn main() -> i32 {\n"
      "  i32 x = 10;\n"
      "  x += 5; x -= 3; x *= 2; x /= 4; x %= 4;\n"
      "  Box b = Box(7);\n"
      "  b.v += x;\n"
      "  i32[2] a = [1, 2];\n"
      "  a[1] *= 3;\n"
      "  assert(b.v == 11 && a[1] == 6);\n"
      "  return x;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0 && irm != NULL, "compound assignment lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
        "compound assignment IR verifies");
  lang_ir_issues_free(&issues);
  size_t clen = 0;
  char *c = emit_asm_to_string(irm, &clen);
  check(c != NULL, "compound assignment direct asm emits");
  free(c);
  lang_ir_module_free(irm);
}

static void test_array_returns_lower(void) {
  const char *src =
      "struct Holder { xs: i32[2], tag: i32 }\n"
      "fn make() -> i32[2] { return [3, 4]; }\n"
      "fn nested() -> i32[2][2] {\n"
      "  i32[2][2] m = [[1, 2], [3, 4]];\n"
      "  m[1][0] = 30;\n"
      "  return m;\n"
      "}\n"
      "fn holder() -> Holder {\n"
      "  Holder h = Holder([5, 6], 7);\n"
      "  h.xs[1] = 60;\n"
      "  return h;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  i32[2] a = make();\n"
      "  i32[2][2] m = nested();\n"
      "  Holder h = holder();\n"
      "  return a[0] + m[1][0] + h.xs[1];\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0 && irm != NULL, "array return program lowers");
  check(issues.count == 0, "array return lowering has no issues");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  int array_ret_fns = 0;
  for (size_t f = 0; f < irm->n_funcs; f++) {
    const LangIrFunction *fn = &irm->funcs[f];
    if (fn->ret_type < irm->n_types &&
        irm->types[fn->ret_type].kind == LIR_T_ARRAY) {
      array_ret_fns++;
    }
  }
  check(array_ret_fns >= 2, "IR keeps array return types");
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
        "array return IR verifies");
  lang_ir_issues_free(&issues);
  size_t clen = 0;
  char *c = emit_asm_to_string(irm, &clen);
  check(c != NULL, "array return direct asm emits");
  free(c);
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module(irm, 2, &issues) == 0 && issues.count == 0,
        "array return IR optimizes");
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
}

static void test_contracts_lower(void) {
  const char *src =
      "fn bump(x: i32) -> i32\n"
      "  requires x >= 0\n"
      "  ensures result == x + 1\n"
      "{ return x + 1; }\n"
      "fn main() -> i32 { return bump(4); }\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0, "contract fixture lowers");
  check(irm != NULL, "contract fixture returns module");
  if (irm != NULL) {
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(irm, &issues) == 0,
          "contract fixture IR verifies");
    check(issues.count == 0, "contract fixture has no IR issues");
    int contract_calls = 0;
    int result_locals = 0;
    for (size_t f = 0; f < irm->n_funcs; f++) {
      const LangIrFunction *fn = &irm->funcs[f];
      if (fn->name != NULL && strcmp(fn->name, "bump") == 0) {
        for (size_t l = 0; l < fn->n_locals; l++) {
          if (fn->locals[l].name != NULL &&
              strcmp(fn->locals[l].name, "$result") == 0) {
            result_locals++;
          }
        }
        for (size_t i = 0; i < fn->n_instrs; i++) {
          const LangIrInstr *in = &fn->instrs[i];
          if (in->op == LIR_CALL_BUILTIN &&
              in->a == (uint32_t)LIR_B_CONTRACT) {
            contract_calls++;
          }
        }
      }
    }
    check(contract_calls == 2, "requires+ensures lower to two checks");
    check(result_locals == 1, "ensures binds hidden $result local");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
}

static void test_payload_string_patterns_lower(void) {
  const char *src =
      "enum Option { None, Some(i32) }\n"
      "enum Result { Ok(i32), Err(str) }\n"
      "enum Inner { Pair(bool, str), Solo(i32) }\n"
      "enum Outer { Wrap(Inner), Plain }\n"
      "fn f(o: Outer, r: Result, s: str) -> i32 {\n"
      "  match o {\n"
      "    Outer::Wrap(Inner::Solo(v)) => { return v; },\n"
      "    Outer::Wrap(Inner::Pair(true, t)) => { return str_len(t) as i32; },\n"
      "    Outer::Wrap(Inner::Pair(false, _)) => { return 1; },\n"
      "    Outer::Plain => { return 2; },\n"
      "  }\n"
      "  match r {\n"
      "    Result::Ok(x) => { return x; },\n"
      "    Result::Err(e) if e == \"bad\" => { return 3; },\n"
      "    Result::Err(_) => { return 4; },\n"
      "  }\n"
      "  match s {\n"
      "    \"hello\" => { return 5; },\n"
      "    \"a\\nb\" => { return 6; },\n"
      "    _ => { return 7; },\n"
      "  }\n"
      "  return 0;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  Option o = Option::Some(9);\n"
      "  i32 r = 0;\n"
      "  match o { Option::Some(x) => { r = x; }, Option::None => { r = 0; } }\n"
      "  return r + f(Outer::Plain, Result::Ok(1), \"hello\");\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0, "payload/string pattern fixture lowers");
  check(issues.count == 0, "payload/string pattern lowering has no issues");
  check(irm != NULL, "payload/string pattern module exists");
  if (irm != NULL) {
    int payload_ops = 0;
    int tag_ops = 0;
    int str_eqs = 0;
    int push_strs = 0;
    for (size_t f = 0; f < irm->n_funcs; f++) {
      const LangIrFunction *fn = &irm->funcs[f];
      for (size_t i = 0; i < fn->n_instrs; i++) {
        const LangIrInstr *in = &fn->instrs[i];
        if (in->op == LIR_ENUM_PAYLOAD) {
          payload_ops++;
        } else if (in->op == LIR_ENUM_TAG) {
          tag_ops++;
        } else if (in->op == LIR_EQ && in->type == LIR_T_STR) {
          str_eqs++;
        } else if (in->op == LIR_PUSH_STR) {
          push_strs++;
        }
      }
    }
    check(tag_ops >= 8, "enum tag checks lowered for payload/string arms");
    check(payload_ops >= 4, "payload bindings lower to enum.payload ops");
    check(str_eqs >= 3, "string patterns lower to STR equality");
    check(push_strs >= 3, "string pattern literals interned as str constants");
    lang_ir_issues_init(&issues);
    int vrc = lang_ir_verify_module(irm, &issues);
    check(vrc == 0, "payload/string pattern IR verifies");
    check(issues.count == 0, "payload/string pattern IR has no verifier issues");
    lang_ir_issues_free(&issues);
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module(irm, 1, &issues) == 0 &&
              issues.count == 0,
          "payload/string pattern fixture optimizes at -O1");
    lang_ir_issues_free(&issues);
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(irm, &issues) == 0 &&
              issues.count == 0,
          "optimized payload/string pattern IR still verifies");
    lang_ir_issues_free(&issues);
    size_t clen = 0;
    char *c = emit_asm_to_string(irm, &clen);
    check(c != NULL, "payload/string pattern direct asm emits");
    free(c);
    lang_ir_module_free(irm);
  }
  lang_ir_issues_free(&issues);
}

static void test_optimizer_passes(void) {
  const char *src =
      "fn main() -> i32 {\n"
      "  i32 x = 1 + 2 * 3;\n"
      "  4 + 5;\n"
      "  if true { return x; } else { return 77; }\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  LangIrModule *zero = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &a, &issues) == 0 && a != NULL,
        "optimizer fixture a lowers");
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &b, &issues) == 0 && b != NULL,
        "optimizer fixture b lowers");
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &zero, &issues) == 0 && zero != NULL,
        "optimizer fixture zero lowers");
  lang_ir_issues_free(&issues);
  if (a != NULL && b != NULL && zero != NULL) {
    size_t olen0 = 0;
    char *otext0 = emit_ir_to_string(a, &olen0);
    check(otext0 != NULL, "O0 IR dumped");
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module(zero, 0, &issues) == 0 &&
              issues.count == 0,
          "O0 optimizer is no-op");
    lang_ir_issues_free(&issues);
    size_t zlen = 0;
    char *ztext = emit_ir_to_string(zero, &zlen);
    check(otext0 != NULL && ztext != NULL && olen0 == zlen &&
              memcmp(otext0, ztext, zlen) == 0,
          "-O0 IR is unchanged");
    check(otext0 != NULL && strstr(otext0, "add") != NULL,
          "unoptimized IR still contains add");
    size_t before = a->funcs[0].n_instrs;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module(a, 1, &issues) == 0 &&
              issues.count == 0,
          "optimizer O1 succeeds on a");
    lang_ir_issues_free(&issues);
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module(b, 1, &issues) == 0 &&
              issues.count == 0,
          "optimizer O1 succeeds on b");
    lang_ir_issues_free(&issues);
    check(a->funcs[0].n_instrs < before,
          "optimizer removes dead/folded instructions");
    size_t alen = 0;
    size_t blen = 0;
    char *air = emit_ir_to_string(a, &alen);
    char *bir = emit_ir_to_string(b, &blen);
    check(air != NULL && bir != NULL && alen == blen &&
              memcmp(air, bir, blen) == 0,
          "optimized IR is deterministic");
    if (air != NULL) {
      check(strstr(air, "push.i32     i32 7") != NULL,
            "optimized IR shows folded constant 7");
      check(strstr(air, "add") == NULL,
            "optimized IR has no remaining add");
      check(strstr(air, "push.i32     i32 77") == NULL,
            "optimized IR removes dead else branch");
    }
    free(air);
    free(bir);
    free(otext0);
    free(ztext);
  }
  if (zero != NULL) {
    /* Corrupted IR must fail closed with E0000. */
    if (zero->funcs[0].n_instrs > 0) {
      zero->funcs[0].instrs[0].type = LIR_T_BOOL;
    }
    lang_ir_issues_init(&issues);
    int rc = lang_ir_optimize_module(zero, 1, &issues);
    check(rc != 0, "optimizer rejects invalid IR");
    check(issues.count > 0 &&
              strcmp(issues.items[0].code, "E0000") == 0,
          "optimizer failure uses E0000");
    lang_ir_issues_free(&issues);
  }
  lang_ir_module_free(a);
  lang_ir_module_free(b);
  lang_ir_module_free(zero);
}

static void test_optimizer_copy_propagation_stats(void) {
  const char *src =
      "fn chain(a: i32) -> i32 {\n"
      "  i32 b = a;\n"
      "  i32 c = b;\n"
      "  b = b;\n"
      "  i32 k = 7;\n"
      "  k = 7;\n"
      "  i32 d = 1 + 2 * 3;\n"
      "  return c + b + a + k + d;\n"
      "}\n"
      "fn main() -> i32 { return chain(1); }\n";
  LangIrIssueList issues;
  LangIrModule *irm = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "copy-propagation fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  LangIrOptimizeStats st;
  lang_ir_optimize_stats_init(&st);
  check(st.instrs_before == 0 && st.copy_propagations == 0 &&
            st.redundant_local_stores == 0 && st.inline_sites == 0,
        "optimizer stats init zeroes counters");
  lang_ir_optimize_stats_init(NULL);

  size_t before_instrs = 0;
  for (size_t f = 0; f < irm->n_funcs; f++) {
    before_instrs += irm->funcs[f].n_instrs;
  }
  lang_ir_issues_init(&issues);
  int rc = lang_ir_optimize_module_stats(irm, 1, &issues, &st);
  check(rc == 0 && issues.count == 0,
        "stats optimizer succeeds on copy-propagation fixture");
  lang_ir_issues_free(&issues);
  check(st.instrs_before == before_instrs,
        "instrs_before matches pre-optimization total");
  check(st.instrs_after < st.instrs_before,
        "optimization removes dead/folded instructions");
  check(st.instrs_removed == st.instrs_before - st.instrs_after,
        "instrs_removed matches before-after delta");
  check(st.copy_propagations >= 3,
        "loads of copied locals are rewritten to source local");
  check(st.redundant_local_stores >= 2,
        "self/duplicate local stores are lowered to POP");
  check(st.constants_folded >= 1,
        "known local loads are folded to literal pushes");
  check(st.inline_sites == 0 && st.inline_instrs_added == 0,
        "reserved inlining counters stay zero in this slice");

  int chain_load_nonroot = 0;
  size_t chain_index = SIZE_MAX;
  for (size_t f = 0; f < irm->n_funcs; f++) {
    if (irm->funcs[f].name != NULL &&
        strcmp(irm->funcs[f].name, "chain") == 0) {
      chain_index = f;
      break;
    }
  }
  check(chain_index != SIZE_MAX, "chain function exists");
  if (chain_index != SIZE_MAX) {
    const LangIrFunction *chain = &irm->funcs[chain_index];
    for (size_t i = 0; i < chain->n_instrs; i++) {
      if (chain->instrs[i].op == LIR_LOAD_LOCAL &&
          chain->instrs[i].a != 0) {
        chain_load_nonroot++;
      }
    }
  }
  check(chain_load_nonroot == 0,
        "chain keeps only loads of the root source local");

  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
        "copy-propagated optimized IR verifies");
  lang_ir_issues_free(&issues);

  /* -O0 publishes before/after counts but changes nothing. */
  LangIrModule *zero = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &zero, &issues) == 0 && zero != NULL,
        "O0 stats fixture lowers");
  lang_ir_issues_free(&issues);
  if (zero != NULL) {
    LangIrOptimizeStats zst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(zero, 0, &issues, &zst) == 0 &&
              issues.count == 0,
          "O0 stats optimizer is no-op");
    lang_ir_issues_free(&issues);
    check(zst.instrs_before > 0 && zst.instrs_before == zst.instrs_after &&
              zst.instrs_removed == 0 && zst.copy_propagations == 0,
          "O0 stats report unchanged instruction counts");

    /* Failure keeps stats zeroed instead of publishing partial counters. */
    if (zero->funcs[0].n_instrs > 0) {
      zero->funcs[0].instrs[0].type = LIR_T_BOOL;
    }
    zst.instrs_before = 999;
    zst.copy_propagations = 999;
    lang_ir_issues_init(&issues);
    int bad = lang_ir_optimize_module_stats(zero, 1, &issues, &zst);
    check(bad != 0 && issues.count > 0 &&
              strcmp(issues.items[0].code, "E0000") == 0,
          "stats optimizer rejects invalid IR");
    check(zst.instrs_before == 0 && zst.copy_propagations == 0 &&
              zst.instrs_removed == 0,
          "failed optimization leaves stats zeroed");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(zero);
  }
  lang_ir_module_free(irm);
}

static int count_calls_in_function(const LangIrModule *m, const char *name) {
  for (size_t f = 0; f < m->n_funcs; f++) {
    if (m->funcs[f].name != NULL && strcmp(m->funcs[f].name, name) == 0) {
      int calls = 0;
      for (size_t i = 0; i < m->funcs[f].n_instrs; i++) {
        if (m->funcs[f].instrs[i].op == LIR_CALL) {
          calls++;
        }
      }
      return calls;
    }
  }
  return -1;
}

static void test_optimizer_inlining_stats(void) {
  const char *src =
      "fn add(a: i32, b: i32) -> i32 { return a + b; }\n"
      "fn pick(x: i32) -> i32 {\n"
      "  if x > 0 { return x; }\n"
      "  return -x;\n"
      "}\n"
      "fn twice(x: i32) -> i32 { return add(x, x); }\n"
      "fn fact(n: i32) -> i32 {\n"
      "  if n <= 1 { return 1; }\n"
      "  return n * fact(n - 1);\n"
      "}\n"
      "fn big(x: i32) -> i32 {\n";
  /* Build a callee body comfortably above the 24-instruction inline budget
   * after -O1 cleanup. */
  char big_src[4096];
  size_t used = 0;
  used += (size_t)snprintf(big_src + used, sizeof(big_src) - used, "%s", src);
  for (int i = 0; i < 32; i++) {
    used += (size_t)snprintf(big_src + used, sizeof(big_src) - used,
                             "  x = x + %d;\n", i + 1);
  }
  used += (size_t)snprintf(big_src + used, sizeof(big_src) - used,
                           "  return x;\n}\n");
  used += (size_t)snprintf(
      big_src + used, sizeof(big_src) - used,
      "fn main() -> i32 {\n"
      "  return twice(pick(2)) + fact(4) + big(1);\n"
      "}\n");

  LangIrIssueList issues;
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(big_src, &a, &issues) == 0 && a != NULL,
        "inlining fixture a lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(big_src, &b, &issues) == 0 && b != NULL,
        "inlining fixture b lowers");
  lang_ir_issues_free(&issues);
  if (a == NULL || b == NULL) {
    lang_ir_module_free(a);
    lang_ir_module_free(b);
    return;
  }

  LangIrOptimizeStats st1;
  LangIrOptimizeStats st2;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(a, 1, &issues, &st1) == 0 &&
            issues.count == 0,
        "inlining fixture optimizes at -O1");
  lang_ir_issues_free(&issues);
  check(st1.inline_sites == 0 && st1.inline_instrs_added == 0,
        "-O1 does not inline");

  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(b, 2, &issues, &st2) == 0 &&
            issues.count == 0,
        "inlining fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  check(st2.inline_sites >= 2, "-O2 inlines small call sites");
  check(st2.inline_instrs_added > 0,
        "-O2 reports net instructions added by inlining");
  check(st2.inline_rejected_recursive >= 1,
        "recursive callees are rejected by the cycle guard");
  check(st2.inline_rejected_budget >= 1,
        "over-size callees are rejected by the instruction budget");
  check(count_calls_in_function(b, "twice") == 0,
        "add is inlined into twice");
  check(count_calls_in_function(b, "main") >= 1,
        "recursive fact call remains in main");

  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(b, &issues) == 0 && issues.count == 0,
        "inlined -O2 IR verifies");
  lang_ir_issues_free(&issues);

  /* Determinism: fresh modules produce byte-identical optimized IR/stdout. */
  LangIrModule *c = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(big_src, &c, &issues) == 0 && c != NULL,
        "inlining determinism fixture lowers");
  lang_ir_issues_free(&issues);
  if (c != NULL) {
    LangIrOptimizeStats st3;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(c, 2, &issues, &st3) == 0 &&
              issues.count == 0,
          "inlining determinism fixture optimizes");
    lang_ir_issues_free(&issues);
    check(st3.inline_sites == st2.inline_sites &&
              st3.inline_instrs_added == st2.inline_instrs_added &&
              st3.inline_rejected_recursive ==
                  st2.inline_rejected_recursive &&
              st3.inline_rejected_budget == st2.inline_rejected_budget,
          "inlining stats are deterministic across runs");
    size_t blen = 0;
    size_t clen = 0;
    char *bir = emit_ir_to_string(b, &blen);
    char *cir = emit_ir_to_string(c, &clen);
    check(bir != NULL && cir != NULL && blen == clen &&
              memcmp(bir, cir, blen) == 0,
          "inlined IR is deterministic across runs");
    free(bir);
    free(cir);
  }
  lang_ir_module_free(c);
  lang_ir_module_free(a);
  lang_ir_module_free(b);
}

static void test_optimizer_inlining_depth_guard(void) {
  const char *src =
      "fn top(x: i32) -> i32 { return a(x); }\n"
      "fn a(x: i32) -> i32 { return b(x + 1); }\n"
      "fn b(x: i32) -> i32 { return c(x + 2); }\n"
      "fn c(x: i32) -> i32 { return x + 3; }\n"
      "fn main() -> i32 { return top(1); }\n";
  LangIrIssueList issues;
  LangIrModule *irm = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "inline depth fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  LangIrOptimizeStats st;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(irm, 2, &issues, &st) == 0 &&
            issues.count == 0,
        "inline depth fixture optimizes");
  lang_ir_issues_free(&issues);
  check(st.inline_sites >= 1, "inline depth fixture inlines within budget");
  check(st.inline_rejected_depth >= 1,
        "nesting depth guard rejects deeper inlining");
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
        "inline depth fixture IR verifies");
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
}

#if defined(__linux__) && defined(__x86_64__)
static int emit_and_run_module(const LangIrModule *mod, char **out_text,
                               size_t *out_len, int *out_exit) {
  uint8_t *buf = NULL;
  size_t len = 0;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  if (direct_x64_emit_executable(mod, &buf, &len, &issues) != 0) {
    lang_ir_issues_free(&issues);
    direct_x64_free(buf);
    return 1;
  }
  lang_ir_issues_free(&issues);
  char path[] = "/tmp/lang-inline-parity-XXXXXX";
  int fd = mkstemp(path);
  if (fd < 0) {
    direct_x64_free(buf);
    return 1;
  }
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, buf + off, len - off);
    if (n <= 0) {
      close(fd);
      unlink(path);
      direct_x64_free(buf);
      return 1;
    }
    off += (size_t)n;
  }
  if (fchmod(fd, 0755) != 0) {
    close(fd);
    unlink(path);
    direct_x64_free(buf);
    return 1;
  }
  close(fd);
  direct_x64_free(buf);
  char cmd[256];
  (void)snprintf(cmd, sizeof(cmd), "%s 2>&1", path);
  FILE *pipe = popen(cmd, "r");
  if (pipe == NULL) {
    unlink(path);
    return 1;
  }
  char result[4096];
  size_t got = fread(result, 1, sizeof(result) - 1u, pipe);
  result[got] = '\0';
  int status = pclose(pipe);
  unlink(path);
  if (status == -1 || !WIFEXITED(status)) {
    return 1;
  }
  *out_exit = WEXITSTATUS(status);
  char *copy = (char *)malloc(got + 1u);
  if (copy == NULL) {
    return 1;
  }
  memcpy(copy, result, got + 1u);
  *out_text = copy;
  *out_len = got;
  return 0;
}

/* Compare captured program output. Trap execution includes a call-stack
 * backtrace whose frame list legitimately differs when optimization inlines
 * functions; compare the trap message/stdout while ignoring `  at ...` frame
 * lines for trap exits. Non-trap outputs remain byte-for-byte exact. */
static int trap_outputs_match(const char *a, size_t la, const char *b,
                              size_t lb) {
  char *fa = (char *)malloc(la + 1u);
  char *fb = (char *)malloc(lb + 1u);
  if (fa == NULL || fb == NULL) {
    free(fa);
    free(fb);
    return 0;
  }
  size_t na = 0;
  size_t nb = 0;
  const char *pa = a;
  const char *ea = a + la;
  while (pa < ea) {
    const char *nl = memchr(pa, '\n', (size_t)(ea - pa));
    const char *end = nl == NULL ? ea : nl + 1;
    size_t len = (size_t)(end - pa);
    if (!(len >= 5u && memcmp(pa, "  at ", 5u) == 0)) {
      memcpy(fa + na, pa, len);
      na += len;
    }
    pa = end;
  }
  const char *pb = b;
  const char *eb = b + lb;
  while (pb < eb) {
    const char *nl = memchr(pb, '\n', (size_t)(eb - pb));
    const char *end = nl == NULL ? eb : nl + 1;
    size_t len = (size_t)(end - pb);
    if (!(len >= 5u && memcmp(pb, "  at ", 5u) == 0)) {
      memcpy(fb + nb, pb, len);
      nb += len;
    }
    pb = end;
  }
  int match = na == nb && na > 0u ? memcmp(fa, fb, na) == 0 : na == nb;
  free(fa);
  free(fb);
  return match;
}

static int parity_outputs_match(const char *a, size_t la, const char *b,
                                size_t lb, int ea, int eb) {
  if (la == lb && memcmp(a, b, la) == 0) {
    return 1;
  }
  if (ea == 101 && eb == 101) {
    return trap_outputs_match(a, la, b, lb);
  }
  return 0;
}

static void check_inline_execution_parity(const char *src, int expect_exit,
                                          const char *expect_prefix) {
  LangIrIssueList issues;
  LangIrModule *o0 = NULL;
  LangIrModule *o2 = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o0, &issues) == 0 && o0 != NULL,
        "parity fixture O0 lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o2, &issues) == 0 && o2 != NULL,
        "parity fixture O2 lowers");
  lang_ir_issues_free(&issues);
  if (o0 == NULL || o2 == NULL) {
    lang_ir_module_free(o0);
    lang_ir_module_free(o2);
    return;
  }
  LangIrOptimizeStats st;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o2, 2, &issues, &st) == 0 &&
            issues.count == 0,
        "parity fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  check(st.inline_sites >= 1, "parity fixture exercises inlining");
  char *t0 = NULL;
  char *t2 = NULL;
  size_t l0 = 0;
  size_t l2 = 0;
  int e0 = -1;
  int e2 = -1;
  int r0 = emit_and_run_module(o0, &t0, &l0, &e0);
  int r2 = emit_and_run_module(o2, &t2, &l2, &e2);
  check(r0 == 0 && r2 == 0, "parity executables emit and run");
  if (r0 == 0 && r2 == 0) {
    check(e0 == expect_exit && e2 == expect_exit,
          "O0/-O2 exit status matches expected");
    check(parity_outputs_match(t0, l0, t2, l2, e0, e2),
          "O0 and -O2 outputs match byte-for-byte");
    check(expect_prefix == NULL ||
              (l2 >= strlen(expect_prefix) &&
               memcmp(t2, expect_prefix, strlen(expect_prefix)) == 0),
          "parity output matches expected prefix");
  }
  free(t0);
  free(t2);
  lang_ir_module_free(o0);
  lang_ir_module_free(o2);
}
#endif

static void test_optimizer_inlining_execution_parity(void) {
#if defined(__linux__) && defined(__x86_64__)
  const char *src =
      "fn add(a: i32, b: i32) -> i32 { return a + b; }\n"
      "fn twice(x: i32) -> i32 { return add(x, x); }\n"
      "fn fact(n: i32) -> i32 {\n"
      "  if n <= 1 { return 1; }\n"
      "  return n * fact(n - 1);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(add(2, 3)); print_nl();\n"
      "  print_i32(twice(7)); print_nl();\n"
      "  print_i32(fact(5)); print_nl();\n"
      "  i32 x = 0;\n"
      "  if twice(2) > 3 { x = 10; } else { x = 20; }\n"
      "  print_i32(x); print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_inline_execution_parity(src, 0, "5\n14\n120\n10\n");

  /* Trapping callee: print/flush order and trap exit status survive inlining. */
  const char *trap_src =
      "fn inner(x: i32) -> i32 {\n"
      "  print_i32(7); print_nl();\n"
      "  return 100 / x;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(1); print_nl();\n"
      "  i32 y = inner(0);\n"
      "  print_i32(y); print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_inline_execution_parity(trap_src, 101, "1\n7\n");
#else
  /* Execution parity is exercised on Linux/x86-64 by the gate; other hosts
   * still cover IR-level parity via the stats/determinism tests above. */
  check(1, "inline execution parity skipped on non-x86-64 host");
#endif
}

static void test_optimizer_cfg_and_strength_stats(void) {
  const char *src =
      "fn side(v: i32) -> i32 {\n"
      "  print_i32(v);\n"
      "  print_nl();\n"
      "  return v;\n"
      "}\n"
      "fn f(n: i32) -> i32 {\n"
      "  i32 a = n;\n"
      "  a = n + 1;\n"
      "  a = n + 2;\n"
      "  i32 t = side(7);\n"
      "  t = side(8);\n"
      "  t = 9;\n"
      "  i32 s = n + 0;\n"
      "  i32 u = s * 1;\n"
      "  i32 v = (u ^ 0) + (u & -1);\n"
      "  if true {\n"
      "    print_i32(v);\n"
      "    print_nl();\n"
      "  } else {\n"
      "    print_i32(999);\n"
      "    print_nl();\n"
      "  }\n"
      "  return a + t + v;\n"
      "}\n"
      "fn main() -> i32 { return f(3); }\n";
  LangIrIssueList issues;
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &a, &issues) == 0 && a != NULL,
        "CFG/strength fixture a lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &b, &issues) == 0 && b != NULL,
        "CFG/strength fixture b lowers");
  lang_ir_issues_free(&issues);
  if (a == NULL || b == NULL) {
    lang_ir_module_free(a);
    lang_ir_module_free(b);
    return;
  }
  LangIrOptimizeStats st1;
  LangIrOptimizeStats st2;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(a, 1, &issues, &st1) == 0 &&
            issues.count == 0,
        "CFG/strength fixture optimizes at -O1");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(b, 1, &issues, &st2) == 0 &&
            issues.count == 0,
        "CFG/strength fixture optimizes deterministically at -O1");
  lang_ir_issues_free(&issues);
  check(st1.dead_local_stores >= 2,
        "CFG liveness lowers overwritten/dead local stores to POP");
  check(st1.algebraic_simplifications >= 3,
        "safe identity operations are simplified");
  check(st1.branch_folds >= 1,
        "constant conditional branches are folded");
  check(st1.branch_folds == st2.branch_folds &&
            st1.jumps_threaded == st2.jumps_threaded &&
            st1.dead_blocks_removed == st2.dead_blocks_removed &&
            st1.dead_local_stores == st2.dead_local_stores &&
            st1.algebraic_simplifications == st2.algebraic_simplifications,
        "new optimizer stats counters are deterministic");
  check(st1.loop_invariant_hoisted == 0,
        "-O1 does not run loop-invariant hoisting");
  size_t alen = 0;
  size_t blen = 0;
  char *air = emit_ir_to_string(a, &alen);
  char *bir = emit_ir_to_string(b, &blen);
  check(air != NULL && bir != NULL && alen == blen &&
            memcmp(air, bir, blen) == 0,
        "CFG/strength optimized IR is deterministic");
  if (air != NULL) {
    check(strstr(air, "999") == NULL,
          "folded false branch body is dead-code eliminated");
  }
  free(air);
  free(bir);
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(a, &issues) == 0 && issues.count == 0,
        "CFG/strength optimized IR verifies");
  lang_ir_issues_free(&issues);
  lang_ir_module_free(a);
  lang_ir_module_free(b);
}

static void test_optimizer_loop_hoist_stats(void) {
  const char *src =
      "fn calc(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 s = 0;\n"
      "  while i < 10 {\n"
      "    s = s + ((n & 255) + i);\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 { return calc(7); }\n";
  LangIrIssueList issues;
  LangIrModule *o1 = NULL;
  LangIrModule *o2 = NULL;
  LangIrModule *o2b = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o1, &issues) == 0 && o1 != NULL,
        "loop-hoist O1 fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o2, &issues) == 0 && o2 != NULL,
        "loop-hoist O2 fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o2b, &issues) == 0 && o2b != NULL,
        "loop-hoist O2 determinism fixture lowers");
  lang_ir_issues_free(&issues);
  if (o1 == NULL || o2 == NULL || o2b == NULL) {
    lang_ir_module_free(o1);
    lang_ir_module_free(o2);
    lang_ir_module_free(o2b);
    return;
  }
  LangIrOptimizeStats st1;
  LangIrOptimizeStats st2;
  LangIrOptimizeStats st2b;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o1, 1, &issues, &st1) == 0 &&
            issues.count == 0,
        "loop-hoist fixture optimizes at -O1");
  lang_ir_issues_free(&issues);
  check(st1.loop_invariant_hoisted == 0,
        "-O1 leaves loop-invariant expressions in place");
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o2, 2, &issues, &st2) == 0 &&
            issues.count == 0,
        "loop-hoist fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o2b, 2, &issues, &st2b) == 0 &&
            issues.count == 0,
        "loop-hoist determinism fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  check(st2.loop_invariant_hoisted >= 1,
        "-O2 hoists a pure non-trapping loop-invariant expression");
  check(st2.loop_invariant_hoisted == st2b.loop_invariant_hoisted &&
            st2.instrs_after == st2b.instrs_after,
        "loop hoisting stats are deterministic");
  int found_temp = 0;
  for (size_t f = 0; f < o2->n_funcs; f++) {
    for (size_t l = 0; l < o2->funcs[f].n_locals; l++) {
      if (o2->funcs[f].locals[l].name != NULL &&
          strstr(o2->funcs[f].locals[l].name, "$licm") != NULL) {
        found_temp++;
      }
    }
  }
  check(found_temp >= 1, "loop hoisting materializes a preheader temporary");
  size_t l2 = 0;
  size_t l2b = 0;
  char *t2 = emit_ir_to_string(o2, &l2);
  char *t2b = emit_ir_to_string(o2b, &l2b);
  check(t2 != NULL && t2b != NULL && l2 == l2b &&
            memcmp(t2, t2b, l2b) == 0,
        "loop-hoisted IR is deterministic across runs");
  free(t2);
  free(t2b);
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(o2, &issues) == 0 && issues.count == 0,
        "loop-hoisted IR verifies");
  lang_ir_issues_free(&issues);
  lang_ir_module_free(o1);
  lang_ir_module_free(o2);
  lang_ir_module_free(o2b);
}

static void test_optimizer_cross_block_stats(void) {
  const char *src =
      "fn side(v: i32) -> i32 {\n"
      "  print_i32(v);\n"
      "  print_nl();\n"
      "  return v;\n"
      "}\n"
      "fn f(c: bool, n: i32) -> i32 {\n"
      "  i32 x = 5;\n"
      "  i32 y = n;\n"
      "  i32 r = 0;\n"
      "  if c {\n"
      "    r = side(1);\n"
      "  } else {\n"
      "    r = 2;\n"
      "  }\n"
      "  i32 z = x + 1;\n"
      "  if !(n == 2) { r = r + z + y; }\n"
      "  return r + y;\n"
      "}\n"
      "fn main() -> i32 { return f(false, 3); }\n";
  LangIrIssueList issues;
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &a, &issues) == 0 && a != NULL,
        "cross-block fixture a lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &b, &issues) == 0 && b != NULL,
        "cross-block fixture b lowers");
  lang_ir_issues_free(&issues);
  if (a == NULL || b == NULL) {
    lang_ir_module_free(a);
    lang_ir_module_free(b);
    return;
  }
  LangIrOptimizeStats st1;
  LangIrOptimizeStats st2;
  size_t before = 0;
  for (size_t f = 0; f < a->n_funcs; f++) {
    before += a->funcs[f].n_instrs;
  }
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(a, 1, &issues, &st1) == 0 &&
            issues.count == 0,
        "cross-block fixture optimizes at -O1");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(b, 1, &issues, &st2) == 0 &&
            issues.count == 0,
        "cross-block determinism fixture optimizes at -O1");
  lang_ir_issues_free(&issues);
  check(st1.cross_block_constants >= 1,
        "cross-block constant propagation folds a joined load");
  check(st1.cross_block_copies >= 1,
        "cross-block copy propagation rewrites a joined load");
  check(st1.branch_inversions >= 1,
        "NOT feeding a conditional branch is inverted away");
  check(st1.constants_folded >= st1.cross_block_constants,
        "cross-block constants count toward constants_folded");
  check(st1.copy_propagations >= st1.cross_block_copies,
        "cross-block copies count toward copy_propagations");
  check(st1.instrs_before == before,
        "cross-block instrs_before matches pre-optimization total");
  check(st1.instrs_after < st1.instrs_before,
        "cross-block optimization removes dead stores/loads");
  check(st1.instrs_removed == st1.instrs_before - st1.instrs_after,
        "cross-block instrs_removed matches before-after delta");
  check(st1.cross_block_constants == st2.cross_block_constants &&
            st1.cross_block_copies == st2.cross_block_copies &&
            st1.branch_inversions == st2.branch_inversions &&
            st1.instrs_after == st2.instrs_after,
        "cross-block optimizer stats are deterministic");
  size_t alen = 0;
  size_t blen = 0;
  char *air = emit_ir_to_string(a, &alen);
  char *bir = emit_ir_to_string(b, &blen);
  check(air != NULL && bir != NULL && alen == blen &&
            memcmp(air, bir, blen) == 0,
        "cross-block optimized IR is deterministic");
  if (air != NULL) {
    check(strstr(air, "push.i32     i32 6") != NULL,
          "cross-block constant folds x + 1 to 6 after a join");
    check(strstr(air, "not") == NULL,
          "NOT branch inversion removes the boolean NOT");
  }
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(a, &issues) == 0 && issues.count == 0,
        "cross-block optimized IR verifies");
  lang_ir_issues_free(&issues);
  /* A second -O1 run is semantically identical and idempotent on IR. */
  LangIrOptimizeStats st3;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(a, 1, &issues, &st3) == 0 &&
            issues.count == 0,
        "cross-block optimized IR re-optimizes cleanly");
  lang_ir_issues_free(&issues);
  size_t a2len = 0;
  char *a2 = emit_ir_to_string(a, &a2len);
  check(a2 != NULL && air != NULL && a2len == alen &&
            memcmp(a2, air, a2len) == 0,
        "cross-block optimization is idempotent at -O1");
  free(a2);
  free(air);
  free(bir);
  lang_ir_module_free(a);
  lang_ir_module_free(b);
}


static void test_optimizer_unroll_and_strength_stats(void) {
  const char *src =
      "fn loops(n: i32, u: u32) -> i32 {\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 4 {\n"
      "    s = s + i + (n * 0);\n"
      "    i = i + 1;\n"
      "  }\n"
      "  u32 q = u / 8;\n"
      "  u32 r = u % 8;\n"
      "  u32 m = u * 0;\n"
      "  return s + (q as i32) + (r as i32) + (m as i32);\n"
      "}\n"
      "fn main() -> i32 { return loops(9, 100); }\n";
  LangIrIssueList issues;
  LangIrModule *o1 = NULL;
  LangIrModule *o2 = NULL;
  LangIrModule *o2b = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o1, &issues) == 0 && o1 != NULL,
        "unroll/strength O1 fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o2, &issues) == 0 && o2 != NULL,
        "unroll/strength O2 fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o2b, &issues) == 0 && o2b != NULL,
        "unroll/strength O2 determinism fixture lowers");
  lang_ir_issues_free(&issues);
  if (o1 == NULL || o2 == NULL || o2b == NULL) {
    lang_ir_module_free(o1);
    lang_ir_module_free(o2);
    lang_ir_module_free(o2b);
    return;
  }
  LangIrOptimizeStats st1;
  LangIrOptimizeStats st2;
  LangIrOptimizeStats st2b;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o1, 1, &issues, &st1) == 0 &&
            issues.count == 0,
        "unroll/strength fixture optimizes at -O1");
  lang_ir_issues_free(&issues);
  check(st1.strength_reductions >= 3,
        "-O1 lowers provably safe unsigned div/mod and x*0");
  check(st1.checks_elided >= 3,
        "proof-backed strength reduction elides trapping checks");
  check(st1.loops_unrolled == 0 && st1.loop_unrolled_iterations == 0,
        "-O1 does not unroll counted loops");

  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o2, 2, &issues, &st2) == 0 &&
            issues.count == 0,
        "unroll/strength fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o2b, 2, &issues, &st2b) == 0 &&
            issues.count == 0,
        "unroll/strength determinism fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  check(st2.loops_unrolled >= 1,
        "-O2 unrolls a constant small-trip-count counted loop");
  check(st2.loop_unrolled_iterations == 4,
        "unrolled iteration count matches the literal trip count");
  check(st2.loop_unroll_instrs_added > 0,
        "unrolling reports deterministic added instruction count");
  check(st2.strength_reductions >= 3 && st2.checks_elided >= 3,
        "-O2 keeps proof-backed strength reductions");
  check(st2.loops_unrolled == st2b.loops_unrolled &&
            st2.loop_unrolled_iterations ==
                st2b.loop_unrolled_iterations &&
            st2.loop_unroll_instrs_added ==
                st2b.loop_unroll_instrs_added &&
            st2.strength_reductions == st2b.strength_reductions &&
            st2.checks_elided == st2b.checks_elided,
        "unroll/strength stats are deterministic across runs");
  size_t alen = 0;
  size_t blen = 0;
  char *air = emit_ir_to_string(o2, &alen);
  char *bir = emit_ir_to_string(o2b, &blen);
  check(air != NULL && bir != NULL && alen == blen &&
            memcmp(air, bir, blen) == 0,
        "unrolled/strength-reduced IR is deterministic");
  if (air != NULL) {
    check(strstr(air, "shr") != NULL && strstr(air, "bitand") != NULL,
          "unsigned divide/modulo by power of two become shift/mask");
  }
  free(air);
  free(bir);
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(o2, &issues) == 0 && issues.count == 0,
        "unrolled/strength-reduced IR verifies");
  lang_ir_issues_free(&issues);

  /* A loop whose constant increment would overflow must not be unrolled,
   * so the exact runtime R0002 trap is preserved. */
  const char *ovf_src =
      "fn main() -> i32 {\n"
      "  i32 i = 2147483647;\n"
      "  i32 s = 0;\n"
      "  while i <= 2147483647 {\n"
      "    s = s + 1;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  print_i32(s);\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrModule *ovf = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(ovf_src, &ovf, &issues) == 0 && ovf != NULL,
        "overflow-unroll fixture lowers");
  lang_ir_issues_free(&issues);
  if (ovf != NULL) {
    LangIrOptimizeStats ost;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(ovf, 2, &issues, &ost) == 0 &&
              issues.count == 0,
          "overflow-unroll fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(ost.loops_unrolled == 0,
          "unrolling rejects loops whose increment can trap");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(ovf, &issues) == 0 && issues.count == 0,
          "trap-preserving rejected-unroll IR verifies");
    lang_ir_issues_free(&issues);
  }
  lang_ir_module_free(ovf);
  lang_ir_module_free(o1);
  lang_ir_module_free(o2);
  lang_ir_module_free(o2b);
}

static void test_optimizer_partial_unroll_stats(void) {
  const char *src =
      "fn loops() -> i32 {\n"
      "  i32 s = 0; i32 i = 0;\n"
      "  while i < 11 { s = s + i; i = i + 1; }\n"
      "  i32 j = 0;\n"
      "  while j < 12 { s = s + j; j = j + 1; }\n"
      "  return s + i + j;\n"
      "}\n"
      "fn main() -> i32 { print_i32(loops()); print_nl(); return 0; }\n";
  LangIrModule *o1 = NULL;
  LangIrModule *o2 = NULL;
  LangIrModule *o2b = NULL;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o1, &issues) == 0 && o1 != NULL,
        "partial-unroll O1 fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o2, &issues) == 0 && o2 != NULL,
        "partial-unroll O2 fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o2b, &issues) == 0 && o2b != NULL,
        "partial-unroll O2 determinism fixture lowers");
  lang_ir_issues_free(&issues);
  if (o1 == NULL || o2 == NULL || o2b == NULL) {
    lang_ir_module_free(o1);
    lang_ir_module_free(o2);
    lang_ir_module_free(o2b);
    return;
  }
  LangIrOptimizeStats st1;
  LangIrOptimizeStats st2;
  LangIrOptimizeStats st2b;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o1, 1, &issues, &st1) == 0 &&
            issues.count == 0,
        "partial-unroll fixture optimizes at -O1");
  lang_ir_issues_free(&issues);
  check(st1.loops_partially_unrolled == 0 &&
            st1.loop_partial_unroll_pairs == 0,
        "-O1 does not partially unroll counted loops");
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o2, 2, &issues, &st2) == 0 &&
            issues.count == 0,
        "partial-unroll fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o2b, 2, &issues, &st2b) == 0 &&
            issues.count == 0,
        "partial-unroll determinism fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  check(st2.loops_partially_unrolled == 2,
        "-O2 2x-unrolls loops whose literal trip count exceeds full-unroll cap");
  check(st2.loop_partial_unroll_pairs == 11,
        "2x unrolling reports cloned pair counts (5 + 6)");
  check(st2.loop_partial_unroll_instrs_added > 0,
        "2x unrolling reports deterministic added instruction count");
  check(st2.loops_partially_unrolled == st2b.loops_partially_unrolled &&
            st2.loop_partial_unroll_pairs ==
                st2b.loop_partial_unroll_pairs &&
            st2.loop_partial_unroll_instrs_added ==
                st2b.loop_partial_unroll_instrs_added,
        "2x-unroll stats are deterministic across runs");
  size_t alen = 0;
  size_t blen = 0;
  char *air = emit_ir_to_string(o2, &alen);
  char *bir = emit_ir_to_string(o2b, &blen);
  check(air != NULL && bir != NULL && alen == blen &&
            memcmp(air, bir, blen) == 0,
        "2x-unrolled IR is deterministic across runs");
  free(air);
  free(bir);
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(o2, &issues) == 0 && issues.count == 0,
        "2x-unrolled IR verifies");
  lang_ir_issues_free(&issues);
  lang_ir_module_free(o1);
  lang_ir_module_free(o2);
  lang_ir_module_free(o2b);
}

#if defined(__linux__) && defined(__x86_64__)
static void check_optimizer_execution_parity(const char *src,
                                             int expect_exit,
                                             const char *expect_prefix) {
  char *ref_text = NULL;
  size_t ref_len = 0;
  int ref_exit = -1;
  int have_ref = 0;
  for (int opt = 0; opt <= 3; opt++) {
    for (int minsize = 0; minsize <= 1; minsize++) {
      LangIrIssueList issues;
      LangIrModule *irm = NULL;
      lang_ir_issues_init(&issues);
      if (parse_check_lower(src, &irm, &issues) != 0 || irm == NULL) {
        check(0, "parity fixture lowers");
        lang_ir_issues_free(&issues);
        continue;
      }
      lang_ir_issues_free(&issues);
      if (opt >= 1) {
        LangIrOptimizeStats st;
        lang_ir_issues_init(&issues);
        int rc = lang_ir_optimize_module_stats(irm, opt, &issues, &st);
        check(rc == 0 && issues.count == 0,
              "parity fixture optimizes without verifier issues");
        lang_ir_issues_free(&issues);
      }
      if (minsize) {
        lang_ir_issues_init(&issues);
        int rc = lang_ir_min_size_module(irm, NULL, &issues);
        check(rc == 0 && issues.count == 0,
              "parity fixture min-size pass succeeds");
        lang_ir_issues_free(&issues);
      }
      lang_ir_issues_init(&issues);
      check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
            "parity fixture optimized IR verifies");
      lang_ir_issues_free(&issues);
      char *text = NULL;
      size_t len = 0;
      int exit_code = -1;
      int rc = emit_and_run_module(irm, &text, &len, &exit_code);
      check(rc == 0, "parity executable emits and runs");
      if (rc == 0) {
        if (!have_ref) {
          ref_text = text;
          ref_len = len;
          ref_exit = exit_code;
          have_ref = 1;
          text = NULL;
        } else {
          check(exit_code == ref_exit &&
                    parity_outputs_match(text, len, ref_text, ref_len,
                                         exit_code, ref_exit),
                "optimization levels and min-size preserve output/trap");
        }
        check(exit_code == expect_exit,
              "parity exit status matches expected");
        if (expect_prefix != NULL) {
          check(len >= strlen(expect_prefix) &&
                    memcmp(text != NULL ? text : ref_text, expect_prefix,
                           strlen(expect_prefix)) == 0,
                "parity output matches expected prefix");
        }
      }
      free(text);
      lang_ir_module_free(irm);
    }
  }
  free(ref_text);
}

static void test_optimizer_all_levels_execution_parity(void) {
  const char *ok_src =
      "fn side(v: i32) -> i32 {\n"
      "  print_i32(v);\n"
      "  print_nl();\n"
      "  return v;\n"
      "}\n"
      "fn calc(n: i32, lim: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 s = 0;\n"
      "  i32 dead = side(5);\n"
      "  dead = side(6);\n"
      "  dead = 7;\n"
      "  i32 k = (n * 1) + 0;\n"
      "  i32 m = (n & 255) | 0;\n"
      "  while i < lim {\n"
      "    s = s + ((n & 255) + i);\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s + k + m + dead;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(calc(7, 5));\n"
      "  print_nl();\n"
      "  print_i32(calc(300, 3));\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(ok_src, 0,
                                   "5\n6\n66\n5\n6\n486\n");

  const char *trap_src =
      "fn main() -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 n = -1;\n"
      "  i32 s = 0;\n"
      "  while i < 0 {\n"
      "    s = s + ((n & 255) + (100 / i));\n"
      "    i = i + 1;\n"
      "  }\n"
      "  print_i32(s);\n"
      "  print_nl();\n"
      "  i32 j = 0;\n"
      "  while j < 3 {\n"
      "    s = s + (n & 255);\n"
      "    j = j + 1;\n"
      "  }\n"
      "  print_i32(s);\n"
      "  print_nl();\n"
      "  print_i32(10 / (j - 3));\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(trap_src, 101, "0\n765\n");

  const char *cross_src =
      "global dead_g: i32 = 7;\n"
      "fn tick(v: i32) -> i32 {\n"
      "  dead_g = v;\n"
      "  print_i32(v);\n"
      "  print_nl();\n"
      "  return v;\n"
      "}\n"
      "fn calc(flag: bool, n: i32) -> i32 {\n"
      "  i32 base = 10;\n"
      "  i32 alias = n;\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  if flag { s = tick(1); } else { s = 2; }\n"
      "  if !(n == 0) { s = s + base + alias; }\n"
      "  while i < 3 {\n"
      "    s = s + ((base & 7) + i);\n"
      "    i = i + 1;\n"
      "  }\n"
      "  if !flag { dead_g = s; }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(calc(false, 4));\n"
      "  print_nl();\n"
      "  print_i32(calc(true, 0));\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(cross_src, 0, "25\n1\n10\n");

  const char *dead_trap_src =
      "fn main() -> i32 {\n"
      "  i32 x = 5;\n"
      "  if false { x = 10 / (x - 5); }\n"
      "  if x == 5 { print_i32(x); print_nl(); }\n"
      "  print_i32(10 / (x - 5));\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(dead_trap_src, 101, "5\n");

  const char *unroll_ok_src =
      "fn calc(n: i32, u: u32) -> i32 {\n"
      "  u32 q = u / 8;\n"
      "  u32 r = u % 8;\n"
      "  u32 m = u * 0;\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 4 {\n"
      "    s = s + i + (n * 0);\n"
      "    i += 1;\n"
      "  }\n"
      "  return s + (q as i32) + (r as i32) + (m as i32);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(calc(9, 100));\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(unroll_ok_src, 0, "22\n");

  /* Unrolled loop with a literal division that traps on the last iteration
   * must still trap R0003 with identical stdout/exit status. */
  const char *unroll_div_trap_src =
      "fn main() -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 s = 0;\n"
      "  while i < 3 {\n"
      "    s = s + (10 / (i - 2));\n"
      "    i = i + 1;\n"
      "  }\n"
      "  print_i32(s);\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(unroll_div_trap_src, 101, "");

  const char *unroll_ovf_trap_src =
      "fn main() -> i32 {\n"
      "  i32 i = 2147483647;\n"
      "  i32 s = 0;\n"
      "  while i <= 2147483647 {\n"
      "    s = s + 1;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  print_i32(s);\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(unroll_ovf_trap_src, 101, "");

  const char *unroll_bounds_trap_src =
      "fn main() -> i32 {\n"
      "  i32[3] a = [5, 6, 7];\n"
      "  i32 i = 0;\n"
      "  i32 s = 0;\n"
      "  while i < 4 {\n"
      "    s = s + a[i];\n"
      "    i = i + 1;\n"
      "  }\n"
      "  print_i32(s);\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(unroll_bounds_trap_src, 101, "");

  const char *partial_ok_src =
      "fn loops() -> i32 {\n"
      "  i32 s = 0; i32 i = 0;\n"
      "  while i < 11 { s = s + i; i = i + 1; }\n"
      "  i32 j = 0;\n"
      "  while j < 12 { s = s + j; j = j + 1; }\n"
      "  return s + i + j;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(loops()); print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(partial_ok_src, 0, "144\n");

  /* 2x unrolling keeps every body/increment trap at its exact position. */
  const char *partial_div_trap_src =
      "fn main() -> i32 {\n"
      "  i32 i = 0; i32 s = 0;\n"
      "  while i < 11 {\n"
      "    print_i32(i); print_nl();\n"
      "    s = s + (10 / (i - 10));\n"
      "    i = i + 1;\n"
      "  }\n"
      "  print_i32(s); print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(partial_div_trap_src, 101,
                                   "0\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n");

  /* A >8 trip-count loop whose latch increment overflows is not 2x-unrolled;
   * the R0002 trap still fires after the same ten printed iterations. */
  const char *partial_ovf_trap_src =
      "fn main() -> i32 {\n"
      "  i32 i = 2147483638; i32 s = 0;\n"
      "  while i <= 2147483647 {\n"
      "    s = s + 1;\n"
      "    print_i32(s); print_nl();\n"
      "    i = i + 1;\n"
      "  }\n"
      "  print_i32(s); print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(partial_ovf_trap_src, 101,
                                   "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n");
}
#else
static void test_optimizer_all_levels_execution_parity(void) {
  check(1, "optimizer all-level execution parity skipped on non-x86-64 host");
}
#endif

static int test_insert_instrs(LangIrModule *m, size_t fi, size_t pos,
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

/* DUP-fed algebraic peepholes: safe self-ops fold, trapping ADD stays. */
static void test_optimizer_dup_self_peepholes(void) {
  const char *src =
      "fn dupcases(x: i32) -> i32 { return x; }\n"
      "fn main() -> i32 {\n"
      "  print_i32(dupcases(5)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "dup-self fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  int fi = -1;
  for (size_t i = 0; i < irm->n_funcs; i++) {
    if (irm->funcs[i].name != NULL &&
        strcmp(irm->funcs[i].name, "dupcases") == 0) {
      fi = (int)i;
    }
  }
  check(fi >= 0, "dupcases function found");
  if (fi < 0) {
    lang_ir_module_free(irm);
    return;
  }
  LangIrFunction *fn = &irm->funcs[(size_t)fi];
  size_t ret_pos = SIZE_MAX;
  for (size_t i = fn->n_instrs; i > 0; i--) {
    if (fn->instrs[i - 1u].op == LIR_RET) {
      ret_pos = i - 1u;
      break;
    }
  }
  check(ret_pos != SIZE_MAX, "dupcases return located");
  if (ret_pos == SIZE_MAX || fn->n_locals == 0u) {
    lang_ir_module_free(irm);
    return;
  }
  LangIrInstr seq[40];
  memset(seq, 0, sizeof(seq));
  size_t n = 0u;
  const LangIrOp safe_ops[6] = {LIR_BITAND, LIR_BITOR, LIR_SUB,
                                LIR_BITXOR, LIR_EQ, LIR_NE};
  for (size_t k = 0; k < 6u; k++) {
    seq[n].op = LIR_LOAD_LOCAL;
    seq[n].type = LIR_T_I32;
    seq[n].a = 0u;
    n++;
    seq[n].op = LIR_DUP;
    seq[n].type = LIR_T_I32;
    seq[n].a = LANG_IR_NO_INDEX;
    n++;
    seq[n].op = safe_ops[k];
    seq[n].type = LIR_T_I32;
    seq[n].a = LANG_IR_NO_INDEX;
    n++;
    seq[n].op = LIR_POP;
    seq[n].type = LANG_IR_NO_INDEX;
    seq[n].a = LANG_IR_NO_INDEX;
    n++;
  }
  /* Unsafe: DUP; ADD can overflow and must remain. */
  seq[n].op = LIR_LOAD_LOCAL;
  seq[n].type = LIR_T_I32;
  seq[n].a = 0u;
  n++;
  seq[n].op = LIR_DUP;
  seq[n].type = LIR_T_I32;
  seq[n].a = LANG_IR_NO_INDEX;
  n++;
  seq[n].op = LIR_ADD;
  seq[n].type = LIR_T_I32;
  seq[n].a = LANG_IR_NO_INDEX;
  n++;
  seq[n].op = LIR_POP;
  seq[n].type = LANG_IR_NO_INDEX;
  seq[n].a = LANG_IR_NO_INDEX;
  n++;
  check(test_insert_instrs(irm, (size_t)fi, ret_pos, seq, n) == 0,
        "dup-self sequences inserted");
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
        "dup-self fixture verifies");
  lang_ir_issues_free(&issues);
  if (issues.count != 0u) {
    lang_ir_module_free(irm);
    return;
  }
  LangIrOptimizeStats st;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(irm, 1, &issues, &st) == 0 &&
            issues.count == 0,
        "dup-self fixture optimizes");
  lang_ir_issues_free(&issues);
  check(st.strength_reductions >= 6u,
        "six safe DUP self-ops strength reduced");
  check(st.algebraic_simplifications >= 6u,
        "six safe DUP self-ops algebraically simplified");
  int add_left = 0;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    if (fn->instrs[i].op == LIR_ADD) add_left++;
  }
  check(add_left >= 1, "trapping DUP;ADD is preserved");
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
        "dup-self optimized IR verifies");
  lang_ir_issues_free(&issues);
  LangIrOptimizeStats st2;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(irm, 1, &issues, &st2) == 0 &&
            issues.count == 0,
        "dup-self second optimize succeeds");
  lang_ir_issues_free(&issues);
  check(st2.strength_reductions == 0u,
        "dup-self peepholes are idempotent");
  lang_ir_module_free(irm);
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "5\n");
#endif
}

static void test_optimizer_proof_check_elision(void) {
  const char *src =
      "fn ops(x: i32, y: i32) -> i32 {\n"
      "  i32 z = x | -1;\n"
      "  i32 q = x & 0;\n"
      "  i32 n = x ^ -1;\n"
      "  i32 s = y + 0;\n"
      "  i32 m = y * 1;\n"
      "  i32 d = y / 1;\n"
      "  return z + q + n + s + m + d;\n"
      "}\n"
      "fn casts() -> i32 {\n"
      "  u32 a = 7u32;\n"
      "  i32 b = a as i32;\n"
      "  i64 c = b as i64;\n"
      "  i32 d = 100 as u16 as i32;\n"
      "  return (c as i32) + d;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(ops(5, 3));\n"
      "  print_nl();\n"
      "  print_i32(casts());\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *irm = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "proof-check fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm != NULL) {
    LangIrOptimizeStats st;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(irm, 1, &issues, &st) == 0 &&
              issues.count == 0,
          "proof-check fixture optimizes at -O1");
    lang_ir_issues_free(&issues);
    check(st.strength_reductions >= 3u,
          "x|~0, x&0 and x^~0 are strength reduced");
    check(st.algebraic_simplifications >= 3u,
          "identity ops are algebraically simplified");
    check(st.constants_folded >= 3u,
          "in-range constant casts fold to literal pushes");
    check(st.checks_elided >= 5u,
          "proof-backed casts and identities elide runtime checks");
    size_t alen = 0;
    char *text = emit_ir_to_string(irm, &alen);
    check(text != NULL, "proof-check optimized IR dumps");
    if (text != NULL) {
      check(strstr(text, "bitnot") != NULL,
            "x ^ ~0 becomes bitnot");
      check(strstr(text, "107") != NULL,
            "constant checked casts fold into the final literal");
      free(text);
    }
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
          "proof-check optimized IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "2\n107\n");
  const char *trap_src =
      "fn narrow(v: i32) -> i32 { return (v as u8) as i32; }\n"
      "fn main() -> i32 {\n"
      "  print_i32(narrow(200));\n"
      "  print_nl();\n"
      "  print_i32(narrow(300));\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(trap_src, 101, "200\n");
  /* The loop leaves the array: the bounds trap must survive every level. */
  const char *overrun_src =
      "fn main() -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 i = 0;\n"
      "  while i < 10 {\n"
      "    print_i32(a[i]);\n"
      "    print_nl();\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(overrun_src, 101, "1\n2\n3\n4\n");
#endif
}

/* Range-proven asserts are removed by the optimizer; unproven ones stay. */
static void test_optimizer_range_assert_elision(void) {
  const char *src =
      "fn f(v: i32) -> i32 {\n"
      "  i32 x = v & 7;\n"
      "  assert(x < 8);\n"
      "  assert(x < 7);\n"
      "  return x;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(f(3)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *irm = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "range assert fixture lowers");
  if (irm != NULL) {
    LangIrOptimizeStats st;
    check(lang_ir_optimize_module_stats(irm, 1, &issues, &st) == 0 &&
              issues.count == 0,
          "range assert fixture optimizes at -O1");
    check(st.checks_elided == 1u, "exactly the proven assert is elided");
    size_t asserts = 0;
    for (size_t fi = 0; fi < irm->n_funcs; fi++) {
      const LangIrFunction *fn = &irm->funcs[fi];
      for (size_t i = 0; i < fn->n_instrs; i++) {
        if (fn->instrs[i].op == LIR_CALL_BUILTIN &&
            fn->instrs[i].a == (uint32_t)LIR_B_ASSERT) {
          asserts++;
        }
      }
    }
    check(asserts == 1u, "the unproven assert is preserved");
    check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
          "range assert elision keeps IR verifier-valid");
    lang_ir_module_free(irm);
  }
  lang_ir_issues_free(&issues);
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "3\n");
#endif
}

static void test_try_coalesce_drop_lower(void) {
  const char *src =
      "enum A { Bad }\n"
      "enum B { Wrap(A) }\n"
      "enum R1 { Ok(i32), Err(A) }\n"
      "enum R2 { Ok(i32), Err(B) }\n"
      "enum O { None, Some(i32) }\n"
      "struct S { x: i32 }\n"
      "drop S { print_i32(self.x); }\n"
      "impl From for B { fn from(e: A) -> B { return B::Wrap(e); } }\n"
      "fn prop(r: R1) -> R2 {\n"
      "  defer { print_i32(1); }\n"
      "  errdefer { print_i32(2); }\n"
      "  S s = S(3);\n"
      "  i32 v = r?;\n"
      "  return R2::Ok(v);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  R2 a = prop(R1::Ok(1));\n"
      "  match a {\n"
      "    R2::Ok => { return O::None ?? 2; },\n"
      "    R2::Err => { return 0; },\n"
      "  }\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0, "try/coalesce/drop fixture lowers");
  check(irm != NULL, "try/coalesce/drop module exists");
  if (irm != NULL) {
    int payload_ops = 0;
    int call_ops = 0;
    for (size_t f = 0; f < irm->n_funcs; f++) {
      for (size_t i = 0; i < irm->funcs[f].n_instrs; i++) {
        if (irm->funcs[f].instrs[i].op == LIR_ENUM_PAYLOAD) {
          payload_ops++;
        }
        if (irm->funcs[f].instrs[i].op == LIR_CALL) {
          call_ops++;
        }
      }
    }
    check(payload_ops >= 2, "try/coalesce lowering extracts enum payloads");
    check(call_ops >= 1, "From conversion is lowered as a call");
    check(irm->n_funcs >= 3, "From impl method lowered as hidden function");
    lang_ir_issues_init(&issues);
    int vrc = lang_ir_verify_module(irm, &issues);
    check(vrc == 0, "try/coalesce/drop IR verifies");
    check(issues.count == 0, "try/coalesce/drop IR has no verifier issues");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
  lang_ir_issues_free(&issues);
}

static int parse_check_lower_test(const char *src, size_t item_index,
                                  LangIrModule **out_ir,
                                  LangIrIssueList *issues) {
  const char *path = "<test>";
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
  int rc = lang_ir_lower_test_module(mod, src, len, item_index, out_ir,
                                     issues);
  lang_module_free(mod);
  return rc;
}


static void test_box_indirection_lower(void) {
  const char *src =
      "enum Opt { None, Some(Box[Node]) }\n"
      "struct Node { value: i32, next: Opt }\n"
      "fn main() -> i32 {\n"
      "  Box[Node] tail = box(Node(2, Opt::None));\n"
      "  Box[Node] head = box(Node(1, Opt::Some(tail)));\n"
      "  (*head).value = (*head).value + 1;\n"
      "  i32 v = (*head).value;\n"
      "  box_free(head);\n"
      "  box_free(tail);\n"
      "  return v;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0 && irm != NULL, "Box recursive program lowers");
  check(issues.count == 0, "Box lowering has no issues");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  int saw_new = 0, saw_get = 0, saw_set = 0, saw_free = 0;
  for (size_t f = 0; f < irm->n_funcs; f++) {
    for (size_t i = 0; i < irm->funcs[f].n_instrs; i++) {
      switch (irm->funcs[f].instrs[i].op) {
        case LIR_BOX_NEW: saw_new++; break;
        case LIR_BOX_GET: saw_get++; break;
        case LIR_BOX_SET: saw_set++; break;
        case LIR_BOX_FREE: saw_free++; break;
        default: break;
      }
    }
  }
  check(saw_new >= 2 && saw_get >= 1 && saw_set >= 1 && saw_free >= 2,
        "Box IR contains alloc/get/set/free ops");
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
        "Box IR verifies");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module(irm, 2, &issues) == 0 && issues.count == 0,
        "Box IR optimizes");
  lang_ir_issues_free(&issues);
  size_t alen = 0;
  char *asm_text = emit_asm_to_string(irm, &alen);
  check(asm_text != NULL && alen > 0, "Box direct asm emits");
  free(asm_text);
  lang_ir_module_free(irm);
}

static void test_generics_lower(void) {
  const char *src =
      "struct Box[T] { value: T }\n"
      "enum Maybe[T] { None, Some(T) }\n"
      "fn add[T](a: T, b: T) -> T { return a + b; }\n"
      "fn wrap[T](x: T) -> Maybe[T] { return Maybe::Some(x); }\n"
      "fn get[T](b: Box[T]) -> T { return b.value; }\n"
      "fn main() -> i32 {\n"
      "  Box[i32] b = Box[i32](4);\n"
      "  Maybe[i32] m = wrap(add(get(b), 2));\n"
      "  match m { Maybe::Some(v) => { return v; }, Maybe::None => { return 0; } }\n"
      "  return -1;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0, "generic program lowers after monomorphization");
  check(issues.count == 0, "generic lowering has no issues");
  check(irm != NULL, "generic lowering returns IR module");
  if (irm != NULL) {
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(irm, &issues) == 0,
          "generic monomorphized IR verifies");
    char *text = emit_ir_to_string(irm, NULL);
    check(text != NULL && strstr(text, "__mono_") != NULL,
          "IR contains concrete mangled generic instances");
    check(irm->n_types > LANG_IR_PRIM_COUNT,
          "IR has concrete aggregate types for generic struct/enum");
    free(text);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
}

static void test_traits_dispatch_lower(void) {
  const char *src =
      "trait Named {\n"
      "  fn name() -> i32;\n"
      "  fn loud() -> i32 { return self.name() * 10; }\n"
      "}\n"
      "struct Point { x: i32 }\n"
      "impl Named for Point {\n"
      "  fn name() -> i32 { return self.x + 1; }\n"
      "}\n"
      "fn ask[T: Named](v: T) -> i32 { return v.name(); }\n"
      "fn main() -> i32 {\n"
      "  Point p = Point(5);\n"
      "  return ask(p) + p.loud();\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0, "trait dispatch fixture lowers");
  check(irm != NULL, "trait dispatch IR module exists");
  if (irm != NULL) {
    int impl_fns = 0;
    int impl_calls = 0;
    for (size_t f = 0; f < irm->n_funcs; f++) {
      const char *fn = irm->funcs[f].name;
      if (fn != NULL && strncmp(fn, "__lang_impl_", 12) == 0) {
        impl_fns++;
      }
      for (size_t i = 0; i < irm->funcs[f].n_instrs; i++) {
        const LangIrInstr *in = &irm->funcs[f].instrs[i];
        if (in->op == LIR_CALL && in->a < irm->n_funcs &&
            irm->funcs[in->a].name != NULL &&
            strncmp(irm->funcs[in->a].name, "__lang_impl_", 12) == 0) {
          impl_calls++;
        }
      }
    }
    check(impl_fns >= 2, "impl methods and default methods lowered hidden");
    check(impl_calls >= 2, "static method dispatch lowers to hidden calls");
    check(irm->n_funcs >= 4, "monomorphized generic + impl + main functions");
    check(lang_ir_verify_module(irm, &issues) == 0,
          "trait dispatch IR verifies");
    check(issues.count == 0, "trait dispatch IR has no verifier issues");
    lang_ir_module_free(irm);
  }
  lang_ir_issues_free(&issues);
}

static void test_lower_test_module(void) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  const char *void_src = "test \"void\" { assert(1 + 1 == 2); }\n";
  int rc = parse_check_lower_test(void_src, 0, &irm, &issues);
  check(rc == 0 && irm != NULL, "void test lowers to IR");
  if (irm != NULL) {
    check(irm->n_funcs >= 2, "test module has wrapper and synthetic main");
    int has_test = 0;
    int has_main = 0;
    int main_calls = 0;
    for (size_t f = 0; f < irm->n_funcs; f++) {
      if (strcmp(irm->funcs[f].name, "__lang_test") == 0) {
        has_test = 1;
      }
      if (strcmp(irm->funcs[f].name, "main") == 0) {
        has_main = 1;
        for (size_t i = 0; i < irm->funcs[f].n_instrs; i++) {
          if (irm->funcs[f].instrs[i].op == LIR_CALL) {
            main_calls++;
          }
        }
      }
    }
    check(has_test, "test wrapper function is emitted");
    check(has_main, "synthetic main function is emitted");
    check(main_calls == 1, "synthetic main calls the test wrapper");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(irm, &issues) == 0,
          "lowered test IR verifies");
    check(issues.count == 0, "lowered test IR has no verifier issues");
    lang_ir_issues_free(&issues);
    size_t asm_len = 0;
    char *asm_text = emit_asm_to_string(irm, &asm_len);
    check(asm_text != NULL && asm_len > 0,
          "direct backend emits asm for test module");
    free(asm_text);
    lang_ir_module_free(irm);
  }
  lang_ir_issues_free(&issues);

  lang_ir_issues_init(&issues);
  irm = NULL;
  const char *bool_src = "test \"bool\" () -> bool { return 3 > 2; }\n";
  rc = parse_check_lower_test(bool_src, 0, &irm, &issues);
  check(rc == 0 && irm != NULL, "bool test lowers to IR");
  if (irm != NULL) {
    int has_jz = 0;
    for (size_t f = 0; f < irm->n_funcs; f++) {
      if (strcmp(irm->funcs[f].name, "main") != 0) {
        continue;
      }
      check(irm->funcs[f].ret_type != LIR_T_VOID,
            "synthetic main returns i32");
      for (size_t i = 0; i < irm->funcs[f].n_instrs; i++) {
        if (irm->funcs[f].instrs[i].op == LIR_JZ) {
          has_jz = 1;
        }
      }
    }
    check(has_jz, "bool test main branches on false result");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(irm, &issues) == 0,
          "bool test IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
  lang_ir_issues_free(&issues);

  lang_ir_issues_init(&issues);
  irm = NULL;
  const char *param_src = "test \"param\" (x: i32) { assert(x == 0); }\n";
  rc = parse_check_lower_test(param_src, 0, &irm, &issues);
  check(rc != 0 && irm == NULL,
        "parameterized native test lowering is rejected");
  check(issues.count > 0 && strcmp(issues.items[0].code, "E0201") == 0,
        "parameterized native test reports E0201");
  lang_ir_module_free(irm);
  lang_ir_issues_free(&issues);
}

static void test_compact_layout_reorder(void) {
  const char *src =
      "struct P { x: i32, y: i64, z: bool }\n"
      "fn main() -> i32 {\n"
      "  P p = P(7, 123456789i64, true);\n"
      "  p.x = p.x + p.z as i32;\n"
      "  print_i32(p.x);\n"
      "  print_i64(p.y);\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "compact layout fixture lowers");
  if (irm == NULL) {
    lang_ir_issues_free(&issues);
    return;
  }
  uint64_t sz = 0u, al = 0u;
  check(lang_ir_layout_type_measure(irm, LIR_T_I32, &sz, &al) == 0 &&
            sz == 4u && al == 4u,
        "layout measure i32");
  check(lang_ir_layout_type_measure(irm, LIR_T_STR, &sz, &al) == 0 &&
            sz == 16u && al == 8u,
        "layout measure str");
  uint32_t ptype = LANG_IR_NO_INDEX;
  for (size_t i = LANG_IR_PRIM_COUNT; i < irm->n_types; i++) {
    if (irm->types[i].kind == LIR_T_STRUCT && irm->types[i].name != NULL &&
        strcmp(irm->types[i].name, "P") == 0) {
      ptype = (uint32_t)i;
    }
  }
  check(ptype != LANG_IR_NO_INDEX, "fixture has struct P type");
  if (ptype != LANG_IR_NO_INDEX) {
    check(irm->types[ptype].fields[0].type == LIR_T_I32 &&
              irm->types[ptype].fields[1].type == LIR_T_I64 &&
              irm->types[ptype].fields[2].type == LIR_T_BOOL,
          "declaration layout kept by default");
  }
  LangIrLayoutStats st;
  check(lang_ir_layout_module(irm, LANG_IR_LAYOUT_DECL, &issues, &st) == 0,
        "decl layout is a no-op");
  check(lang_ir_layout_module(irm, LANG_IR_LAYOUT_COMPACT, &issues, &st) == 0,
        "compact layout pass succeeds");
  check(st.struct_types_reordered >= 1u && st.struct_new_rewritten >= 1u &&
            st.field_refs_remapped >= 1u && st.locals_added >= 3u,
        "compact layout emits deterministic stats");
  check(lang_ir_verify_module(irm, &issues) == 0,
        "compact layout preserves verifier validity");
  if (ptype != LANG_IR_NO_INDEX) {
    check(irm->types[ptype].fields[0].type == LIR_T_I64 &&
              irm->types[ptype].fields[1].type == LIR_T_I32 &&
              irm->types[ptype].fields[2].type == LIR_T_BOOL,
          "compact layout orders struct fields by align/size");
    uint64_t fo = 0, fs = 0, fa = 0;
    check(lang_ir_layout_field_span(irm, ptype, 0u, &fo, &fs, &fa) == 0 &&
              fo == 0u && fs == 8u && fa == 8u,
          "field metadata exposes i64 offset 0/size 8");
    check(lang_ir_layout_field_span(irm, ptype, 1u, &fo, &fs, &fa) == 0 &&
              fo == 8u && fs == 4u && fa == 4u,
          "field metadata exposes i32 offset 8/size 4");
    check(lang_ir_layout_field_span(irm, ptype, 2u, &fo, &fs, &fa) == 0 &&
              fo == 12u && fs == 1u && fa == 1u,
          "field metadata exposes bool offset 12/size 1");
    check(lang_ir_layout_field_span(irm, ptype, 3u, &fo, &fs, &fa) != 0 &&
              lang_ir_layout_field_span(irm, LIR_T_I32, 0u, &fo, &fs,
                                          &fa) != 0,
          "field metadata rejects out-of-range and non-struct types");
  }
  LangIrLayoutStats st2;
  check(lang_ir_layout_module(irm, LANG_IR_LAYOUT_COMPACT, &issues, &st2) == 0,
        "compact layout is idempotent");
  check(st2.struct_types_reordered == 0u &&
            st2.struct_new_rewritten == 0u &&
            st2.field_refs_remapped == 0u,
        "second compact layout run is a no-op");
  check(lang_ir_verify_module(irm, &issues) == 0,
        "idempotent compact layout verifies");
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
}

static uint32_t find_enum_type(const LangIrModule *m, const char *name) {
  for (size_t i = LANG_IR_PRIM_COUNT; i < m->n_types; i++) {
    if (m->types[i].kind == LIR_T_ENUM && m->types[i].name != NULL &&
        strcmp(m->types[i].name, name) == 0) {
      return (uint32_t)i;
    }
  }
  return LANG_IR_NO_INDEX;
}

static void test_optimizer_scalar_array_replacement(void) {
  const char *src =
      "fn work(x: i32) -> i32 {\n"
      "  i32[3] a = [x + 1, 7, 9];\n"
      "  return a[0] + a[2];\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(work(4)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "scalar array replacement fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm != NULL) {
    LangIrOptimizeStats st1, st2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(irm, 1, &issues, &st1) == 0 &&
              issues.count == 0,
          "scalar array replacement fixture optimizes");
    check(st1.scalar_replacements >= 1u && st1.scalar_locals_added >= 3u,
          "local fixed array split into scalar element locals");
    check(lang_ir_verify_module(irm, &issues) == 0,
          "scalar array replacement keeps IR verifier-valid");
    check(lang_ir_optimize_module_stats(irm, 1, &issues, &st2) == 0 &&
              st2.scalar_replacements == 0u,
          "scalar array replacement is idempotent");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "14\n");
#endif
}

static void test_compact_layout_enum_packing(void) {
  const char *src =
      "enum OptBool { None, Some(bool) }\n"
      "enum OptI32 { N, S(i32) }\n"
      "enum Big { One(i64), Two(i64) }\n"
      "enum Pair { P(i32, i32) }\n"
      "enum Mixed { M(i32, bool), N(bool, i32) }\n"
      "fn main() -> i32 {\n"
      "  OptBool a = OptBool::Some(true);\n"
      "  OptBool b = OptBool::None;\n"
      "  i32 r = 0;\n"
      "  match a { OptBool::Some(v) => { if v { r = r + 7; } },"
      " OptBool::None => { r = 99; } }\n"
      "  match b { OptBool::Some(v) => { r = r + 100; },"
      " OptBool::None => { r = r + 5; } }\n"
      "  OptI32 x = OptI32::S(-3);\n"
      "  match x { OptI32::N => { r = r + 50; },"
      " OptI32::S(v) => { r = r + v; } }\n"
      "  Big g = Big::One(11i64);\n"
      "  match g { Big::One(v) => { r = r + v as i32; },"
      " Big::Two(_) => { r = r + 1000; } }\n"
      "  Pair p = Pair::P(20, 30);\n"
      "  match p { Pair::P(u, v) => { r = r + u + v; } }\n"
      "  Mixed m = Mixed::N(true, 5);\n"
      "  match m { Mixed::M(u, f) => { r = r + u; },"
      " Mixed::N(f, v) => { if f { r = r + v + 1; } else { r = r + v; } } }\n"
      "  print_i32(r); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "enum packing fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  uint32_t ob = find_enum_type(irm, "OptBool");
  uint32_t oi = find_enum_type(irm, "OptI32");
  uint32_t big = find_enum_type(irm, "Big");
  uint32_t pair = find_enum_type(irm, "Pair");
  uint32_t mixed = find_enum_type(irm, "Mixed");
  check(ob != LANG_IR_NO_INDEX && oi != LANG_IR_NO_INDEX &&
            big != LANG_IR_NO_INDEX && pair != LANG_IR_NO_INDEX &&
            mixed != LANG_IR_NO_INDEX,
        "enum packing fixture has expected enum types");
  check(lang_ir_enum_packing(irm, ob) == LANG_IR_ENUM_PACK_NONE &&
            lang_ir_enum_packing(irm, oi) == LANG_IR_ENUM_PACK_NONE,
        "default layout keeps declaration enum representation");
  LangIrLayoutStats st_decl;
  lang_ir_issues_init(&issues);
  check(lang_ir_layout_module(irm, LANG_IR_LAYOUT_DECL, &issues, &st_decl) ==
            0 &&
            st_decl.enum_types_packed == 0u,
        "decl layout does not pack enums");
  check(lang_ir_enum_packing(irm, ob) == LANG_IR_ENUM_PACK_NONE,
        "decl layout preserves enum tags");
  LangIrLayoutStats st;
  check(lang_ir_layout_module(irm, LANG_IR_LAYOUT_COMPACT, &issues, &st) ==
            0,
        "compact layout packs eligible enums");
  check(lang_ir_enum_packing(irm, ob) == LANG_IR_ENUM_PACK_BOOL,
        "bool-payload enum uses bool niche encoding");
  check(lang_ir_enum_packing(irm, oi) == LANG_IR_ENUM_PACK_WORD32,
        "i32-payload enum uses word-packed encoding");
  check(lang_ir_enum_packing(irm, big) == LANG_IR_ENUM_PACK_NONE &&
            lang_ir_enum_packing(irm, pair) == LANG_IR_ENUM_PACK_FIELDS,
        "i64 enum falls back; multi-payload pair packs into bit fields");
  check(lang_ir_enum_packing(irm, mixed) == LANG_IR_ENUM_PACK_FIELDS &&
            lang_ir_enum_payload_bits(irm, mixed) == 33u &&
            lang_ir_enum_tag_shift(irm, mixed) == 33u,
        "multi-variant multi-payload enum packs fields with tag shift 33");
  check(st.enum_types_packed == 4u && st.enum_bool_niche_packed == 1u &&
            st.enum_word32_packed == 1u && st.enum_fields_packed == 2u,
        "enum packing stats count niche/word32/fields and fallbacks");
  check(lang_ir_enum_payload_bits(irm, pair) == 64u &&
            lang_ir_enum_payload_shift(irm, pair, 0, 0) == 0u &&
            lang_ir_enum_payload_shift(irm, pair, 0, 1) == 32u &&
            lang_ir_enum_payload_width(irm, mixed, 1, 0) == 1u &&
            lang_ir_enum_payload_shift(irm, mixed, 1, 1) == 1u,
        "FIELDS metadata exposes payload bit widths/shifts");
  uint64_t sz = 0u, al = 0u;
  check(lang_ir_layout_type_measure(irm, ob, &sz, &al) == 0 && sz == 8u &&
            al == 8u,
        "packed enum measures as one 64-bit scalar word");
  check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
        "packed enum IR remains verifier-valid");
  LangIrLayoutStats st2;
  check(lang_ir_layout_module(irm, LANG_IR_LAYOUT_COMPACT, &issues, &st2) ==
            0 &&
            st2.enum_types_packed == 0u,
        "enum packing is idempotent");
  check(lang_ir_enum_packing(irm, ob) == LANG_IR_ENUM_PACK_BOOL &&
            lang_ir_enum_packing(irm, oi) == LANG_IR_ENUM_PACK_WORD32 &&
            lang_ir_enum_packing(irm, pair) == LANG_IR_ENUM_PACK_FIELDS,
        "idempotent layout preserves packing choices");
  check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
        "idempotent packed enum IR verifies");
  lang_ir_issues_free(&issues);
#if defined(__linux__) && defined(__x86_64__)
  char *out = NULL;
  size_t out_len = 0;
  int exit_code = -1;
  check(emit_and_run_module(irm, &out, &out_len, &exit_code) == 0 &&
            exit_code == 0 && out != NULL && strcmp(out, "76\n") == 0,
        "packed enum direct backend execution matches reference semantics");
  free(out);
#endif
  lang_ir_module_free(irm);
}

/* SRA must fail closed on dynamic indexing and aggregate escapes. */
static void test_optimizer_sra_dynamic_escape_fail_closed(void) {
  const char *src =
      "struct Pair { a: i32, b: i64 }\n"
      "fn take(p: Pair) -> i32 { return p.a + (p.b as i32); }\n"
      "fn dyn(i: i32, v: i32) -> i32 {\n"
      "  i32[3] a = [1, 2, 3];\n"
      "  a[i] = v;\n"
      "  return a[0] + a[i];\n"
      "}\n"
      "fn escaped(v: i32) -> i32 {\n"
      "  Pair p = Pair(v + 1, 9 as i64);\n"
      "  return take(p);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(dyn(1, 7)); print_nl();\n"
      "  print_i32(escaped(4)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "SRA fail-closed fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm != NULL) {
    LangIrOptimizeStats st1, st2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(irm, 1, &issues, &st1) == 0 &&
              issues.count == 0,
          "SRA fail-closed fixture optimizes");
    check(st1.scalar_replacements == 0u && st1.scalar_locals_added == 0u,
          "dynamic index and escaping aggregates are not scalar-replaced");
    check(lang_ir_verify_module(irm, &issues) == 0,
          "SRA fail-closed optimized IR verifies");
    check(lang_ir_optimize_module_stats(irm, 1, &issues, &st2) == 0 &&
              st2.scalar_replacements == 0u,
          "SRA fail-closed optimization is idempotent");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "8\n14\n");
#endif
}

static void test_optimizer_scalar_replacement_nested_and_writes(void) {
  const char *src =
      "struct Pair { a: i32, b: i64 }\n"
      "struct Inner { a: i32, b: i64 }\n"
      "struct Outer { x: i32, inner: Inner }\n"
      "fn take_outer(o: Outer) -> i32 { return o.x + o.inner.a; }\n"
      "fn arr_set(v: i32) -> i32 {\n"
      "  i32[3] a = [1, 2, 3];\n"
      "  a[1] = v + 5;\n"
      "  return a[0] + a[1] + a[2];\n"
      "}\n"
      "fn pair_set(v: i32) -> i32 {\n"
      "  Pair p = Pair(1, 2 as i64);\n"
      "  p.a = v + 5;\n"
      "  return p.a + (p.b as i32);\n"
      "}\n"
      "fn nested_read(v: i32) -> i32 {\n"
      "  Outer o = Outer(v + 1, Inner(7, 9 as i64));\n"
      "  return o.x + o.inner.a + (o.inner.b as i32);\n"
      "}\n"
      "fn nested_escaped(v: i32) -> i32 {\n"
      "  Outer o = Outer(v + 2, Inner(3, 4 as i64));\n"
      "  return take_outer(o);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(arr_set(3)); print_nl();\n"
      "  print_i32(pair_set(3)); print_nl();\n"
      "  print_i32(nested_read(4)); print_nl();\n"
      "  print_i32(nested_escaped(1)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "nested scalar replacement fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm != NULL) {
    LangIrOptimizeStats st1, st2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(irm, 1, &issues, &st1) == 0 &&
              issues.count == 0,
          "nested scalar replacement fixture optimizes");
    check(st1.scalar_replacements >= 4u &&
              st1.scalar_locals_added >= 8u,
          "nested fields, field writes and array writes scalar-replaced");
    check(lang_ir_verify_module(irm, &issues) == 0,
          "nested scalar replacement keeps IR verifier-valid");
    check(lang_ir_optimize_module_stats(irm, 1, &issues, &st2) == 0 &&
              st2.scalar_replacements == 0u,
          "nested scalar replacement is idempotent");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "12\n10\n21\n6\n");
#endif
}

static void test_optimizer_scalar_replacement_stats(void) {
  const char *src =
      "struct Pair { a: i32, b: i64 }\n"
      "fn sum_pair(p: Pair) -> i32 { return p.a + (p.b as i32); }\n"
      "fn work(x: i32) -> i32 {\n"
      "  Pair p = Pair(x + 1, 7 as i64);\n"
      "  i32 y = p.a + (p.b as i32);\n"
      "  return y;\n"
      "}\n"
      "fn escaped(x: i32) -> i32 {\n"
      "  Pair p = Pair(x + 1, 9 as i64);\n"
      "  return sum_pair(p);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(work(4)); print_nl();\n"
      "  print_i32(escaped(4)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "scalar replacement fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm != NULL) {
    LangIrOptimizeStats st1, st2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(irm, 1, &issues, &st1) == 0 &&
              issues.count == 0,
          "scalar replacement fixture optimizes");
    check(st1.scalar_replacements >= 1u && st1.scalar_locals_added >= 2u,
          "local struct split into scalar field locals");
    check(lang_ir_verify_module(irm, &issues) == 0,
          "scalar replacement keeps IR verifier-valid");
    check(lang_ir_optimize_module_stats(irm, 1, &issues, &st2) == 0 &&
              st2.scalar_replacements == 0u,
          "scalar replacement is idempotent");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "12\n14\n");
#endif
}

int main(void) {
  test_lower_and_verify();
  test_verifier_rejects_corruption();
  test_deterministic_dumps();
  test_struct_enum_strings_lower();
  test_compact_layout_reorder();
  test_compound_assignment_lowers();
  test_array_returns_lower();
  test_contracts_lower();
  test_try_coalesce_drop_lower();
  test_traits_dispatch_lower();
  test_payload_string_patterns_lower();
  test_optimizer_passes();
  test_optimizer_scalar_replacement_stats();
  test_optimizer_scalar_replacement_nested_and_writes();
  test_optimizer_sra_dynamic_escape_fail_closed();
  test_optimizer_scalar_array_replacement();
  test_compact_layout_enum_packing();
  test_optimizer_copy_propagation_stats();
  test_optimizer_inlining_stats();
  test_optimizer_inlining_depth_guard();
  test_optimizer_inlining_execution_parity();
  test_optimizer_cfg_and_strength_stats();
  test_optimizer_cross_block_stats();
  test_optimizer_loop_hoist_stats();
  test_optimizer_unroll_and_strength_stats();
  test_optimizer_partial_unroll_stats();
  test_optimizer_all_levels_execution_parity();
  test_optimizer_dup_self_peepholes();
  test_optimizer_proof_check_elision();
  test_optimizer_range_assert_elision();
  test_lower_test_module();
  test_generics_lower();
  test_box_indirection_lower();
  printf("test_ir: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
