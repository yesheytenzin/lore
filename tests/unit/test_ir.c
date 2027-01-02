// expect-error: E0000  (internal_error: verifier/optimizer fail closed on
// corrupted or out-of-range IR; internal-only, not triggerable by source)
// expect-error: E0372  (profile_error: malformed/unknown IR execution profile)
#include "../../src/backend/ext_abi.h"
#include "../../src/backend/direct_x64.h"
#include "../../src/frontend/frontend.h"
#include "../../src/ir/ir.h"
#include "../../src/ir/layout.h"
#include "../../src/ir/min_size.h"
#include "../../src/ir/optimize.h"
#include "../../src/ir/profile.h"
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

static void test_drop_move_lowering(void) {
  const char *src =
      "struct S { x: i32 }\n"
      "drop S { print_str(\"d\"); print_i32(self.x); }\n"
      "fn make(x: i32) -> S { print_i32(x); return S(x); }\n"
      "fn take(move s: S) { print_i32(s.x); }\n"
      "fn main() -> i32 {\n"
      "  S a = S(1);\n"
      "  a = S(2);\n"
      "  S b = a;\n"
      "  take(move b);\n"
      "  S c = make(3);\n"
      "  S(4);\n"
      "  print_str(\":\");\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0, "drop move fixture lowers");
  check(irm != NULL, "drop move module exists");
  if (irm != NULL) {
    size_t flags = 0;
    for (size_t f = 0; f < irm->n_funcs; f++) {
      for (size_t l = 0; l < irm->funcs[f].n_locals; l++) {
        if (irm->funcs[f].locals[l].name != NULL &&
            strcmp(irm->funcs[f].locals[l].name, "$dropflag") == 0) {
          flags++;
        }
      }
    }
    check(flags >= 5u, "drop flags allocated for locals and move params");
    lang_ir_issues_init(&issues);
    int vrc = lang_ir_verify_module(irm, &issues);
    check(vrc == 0 && issues.count == 0, "drop move IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
  lang_ir_issues_free(&issues);
  const char *simple =
      "struct S { x: i32 }\n"
      "drop S { print_str(\"d\"); print_i32(self.x); }\n"
      "fn take(move s: S) { print_i32(s.x); }\n"
      "fn main() -> i32 {\n"
      "  S a = S(1);\n"
      "  a = S(2);\n"
      "  S b = a;\n"
      "  take(move b);\n"
      "  print_str(\":\");\n"
      "  return 0;\n"
      "}\n";
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(simple, 0, "d12d2:");
#endif
}

static void test_drop_aggregate_lowering(void) {
  const char *src =
      "struct S { x: i32 }\n"
      "drop S { print_str(\"d\"); print_i32(self.x); }\n"
      "struct Outer { a: S, b: i32, c: S }\n"
      "enum E { One(S), Two(i32, S), None }\n"
      "fn main() -> i32 {\n"
      "  Outer o = Outer(S(1), 2, S(3));\n"
      "  match o { Outer(a,b,c) => { print_i32(a.x+b+c.x); } }\n"
      "  print_str(\":\");\n"
      "  E e = E::Two(4, S(5));\n"
      "  match e { E::One(s) => { print_i32(s.x); }, "
      "E::Two(n, _) => { print_i32(n); }, E::None => {} }\n"
      "  print_str(\":\");\n"
      "  S[2] arr = [S(7), S(8)];\n"
      "  print_str(\":\");\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0, "drop aggregate/match fixture lowers");
  check(irm != NULL, "drop aggregate/match module exists");
  if (irm != NULL) {
    size_t flags = 0;
    int array_gets = 0;
    int payloads = 0;
    for (size_t f = 0; f < irm->n_funcs; f++) {
      for (size_t l = 0; l < irm->funcs[f].n_locals; l++) {
        if (irm->funcs[f].locals[l].name != NULL &&
            strcmp(irm->funcs[f].locals[l].name, "$dropflag") == 0) {
          flags++;
        }
      }
      for (size_t i = 0; i < irm->funcs[f].n_instrs; i++) {
        if (irm->funcs[f].instrs[i].op == LIR_ARRAY_GET) {
          array_gets++;
        }
        if (irm->funcs[f].instrs[i].op == LIR_ENUM_PAYLOAD) {
          payloads++;
        }
      }
    }
    check(flags >= 4u, "aggregate and match drop flags allocated");
    check(array_gets >= 1, "array element destruction lowered");
    check(payloads >= 1, "enum payload destruction/binding lowered");
    lang_ir_issues_init(&issues);
    int vrc = lang_ir_verify_module(irm, &issues);
    check(vrc == 0 && issues.count == 0,
          "drop aggregate/match IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
  lang_ir_issues_free(&issues);
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "6d3d1:d54::d7d8");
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

static uint32_t find_struct_type(const LangIrModule *m, const char *name) {
  for (size_t i = LANG_IR_PRIM_COUNT; i < m->n_types; i++) {
    if (m->types[i].kind == LIR_T_STRUCT && m->types[i].name != NULL &&
        strcmp(m->types[i].name, name) == 0) {
      return (uint32_t)i;
    }
  }
  return LANG_IR_NO_INDEX;
}

static uint32_t find_field_index(const LangIrModule *m, uint32_t stype,
                                 const char *name) {
  if (stype >= m->n_types || m->types[stype].fields == NULL) {
    return LANG_IR_NO_INDEX;
  }
  for (uint32_t f = 0; f < m->types[stype].n_fields; f++) {
    if (m->types[stype].fields[f].name != NULL &&
        strcmp(m->types[stype].fields[f].name, name) == 0) {
      return f;
    }
  }
  return LANG_IR_NO_INDEX;
}

static uint32_t find_array_type(const LangIrModule *m, uint32_t elem,
                                int64_t len) {
  for (size_t i = LANG_IR_PRIM_COUNT; i < m->n_types; i++) {
    if (m->types[i].kind == LIR_T_ARRAY && m->types[i].elem == elem &&
        m->types[i].len == len) {
      return (uint32_t)i;
    }
  }
  return LANG_IR_NO_INDEX;
}

static void test_compact_layout_narrow_wide_niche(void) {
  const char *src =
      "struct Pack { b: u8, h: i16, s: i8, u: u16, w: i32, f: bool,"
      " q: i64 }\n"
      "enum Color { Red, Green, Blue }\n"
      "enum OptU8 { None, Yes(u8) }\n"
      "enum OptI16 { No, Y(i16) }\n"
      "enum Wide { Only(i64) }\n"
      "enum HandleOpt { Empty, Full(Box[i32]) }\n"
      "enum Big { Left(i64), Right(i64) }\n"
      "enum FloatEn { F(f64) }\n"
      "enum ThreeEmpty { A, B, C(Box[i32]) }\n"
      "fn main() -> i32 {\n"
      "  Pack p = Pack(250, -1234, -7, 65000, -123, true, 5000000000i64);\n"
      "  i8[4] bytes = [p.s, -1i8, 0i8, 3i8];\n"
      "  i8[9] more = [1i8, 2i8, 3i8, 4i8, 5i8, 6i8, 7i8, 8i8, 9i8];\n"
      "  u16[3] halves = [p.u, 1u16, 2u16];\n"
      "  Color c = Color::Green;\n"
      "  OptU8 a = OptU8::Yes(200u8);\n"
      "  OptI16 b = OptI16::Y(-30000i16);\n"
      "  Wide w = Wide::Only(-9999999999i64);\n"
      "  Box[i32] bx = box(42);\n"
      "  HandleOpt h = HandleOpt::Full(bx);\n"
      "  Big big = Big::Left(1i64);\n"
      "  FloatEn fe = FloatEn::F(1.5);\n"
      "  ThreeEmpty te = ThreeEmpty::A;\n"
      "  i32 r = (bytes[0] as i32) + (more[8] as i32) +\n"
      "          (halves[0] as i32) + (p.w as i32);\n"
      "  match c { Color::Red => { r = r + 1; },\n"
      "            Color::Green => { r = r + 2; },\n"
      "            Color::Blue => { r = r + 3; } }\n"
      "  match a { OptU8::None => { r = r + 4; },\n"
      "            OptU8::Yes(v) => { r = r + v as i32; } }\n"
      "  match b { OptI16::No => { r = r + 5; },\n"
      "            OptI16::Y(v) => { r = r + v as i32; } }\n"
      "  match w { Wide::Only(v) => { r = r + v as i32; } }\n"
      "  match h { HandleOpt::Empty => { r = r + 6; },\n"
      "            HandleOpt::Full(pv) => { r = r + *pv; } }\n"
      "  match big { Big::Left(v) => { r = r + v as i32; },\n"
      "              Big::Right(_) => { r = r + 7; } }\n"
      "  match fe { FloatEn::F(v) => { r = r + v as i32; } }\n"
      "  match te { ThreeEmpty::A => { r = r + 8; },\n"
      "             ThreeEmpty::B => { r = r + 9; },\n"
      "             ThreeEmpty::C(_) => { r = r + 10; } }\n"
      "  if r == 0 { print_i32(r); }\n"
      "  box_free(bx);\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "narrow/wide/niche layout fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  uint32_t pack = find_struct_type(irm, "Pack");
  uint32_t color = find_enum_type(irm, "Color");
  uint32_t ou8 = find_enum_type(irm, "OptU8");
  uint32_t oi16 = find_enum_type(irm, "OptI16");
  uint32_t wide = find_enum_type(irm, "Wide");
  uint32_t hop = find_enum_type(irm, "HandleOpt");
  uint32_t big = find_enum_type(irm, "Big");
  uint32_t fen = find_enum_type(irm, "FloatEn");
  uint32_t three = find_enum_type(irm, "ThreeEmpty");
  check(pack != LANG_IR_NO_INDEX && color != LANG_IR_NO_INDEX &&
            ou8 != LANG_IR_NO_INDEX && oi16 != LANG_IR_NO_INDEX &&
            wide != LANG_IR_NO_INDEX && hop != LANG_IR_NO_INDEX &&
            big != LANG_IR_NO_INDEX && fen != LANG_IR_NO_INDEX &&
            three != LANG_IR_NO_INDEX,
        "narrow/wide/niche fixture has expected types");
  LangIrLayoutStats st;
  uint64_t sz = 0u, al = 0u;
  check(lang_ir_layout_module(irm, LANG_IR_LAYOUT_COMPACT, &issues, &st) == 0,
        "narrow/wide/niche compact layout succeeds");
  check(lang_ir_verify_module(irm, &issues) == 0 &&
            issues.count == 0,
        "narrow/wide/niche compact IR verifies");
  check(lang_ir_enum_packing(irm, color) == LANG_IR_ENUM_PACK_BOOL &&
            lang_ir_enum_storage_width(irm, color) == 1u,
        "three-variant bool-payload enum packs into one byte");
  check(lang_ir_enum_packing(irm, ou8) == LANG_IR_ENUM_PACK_FIELDS &&
            lang_ir_enum_payload_bits(irm, ou8) == 8u &&
            lang_ir_enum_storage_width(irm, ou8) == 2u &&
            lang_ir_enum_payload_signed(irm, ou8, 1u, 0u) == 0,
        "u8 payload enum packs into a 2-byte unsigned slot");
  check(lang_ir_enum_packing(irm, oi16) == LANG_IR_ENUM_PACK_FIELDS &&
            lang_ir_enum_payload_bits(irm, oi16) == 16u &&
            lang_ir_enum_storage_width(irm, oi16) == 4u &&
            lang_ir_enum_payload_signed(irm, oi16, 1u, 0u) == 1,
        "i16 payload enum packs into a signed 4-byte slot");
  check(lang_ir_enum_packing(irm, wide) == LANG_IR_ENUM_PACK_FIELDS &&
            lang_ir_enum_payload_bits(irm, wide) == 64u &&
            lang_ir_enum_payload_width(irm, wide, 0u, 0u) == 64u,
        "single-variant i64 enum packs into one 64-bit scalar");
  check(lang_ir_enum_packing(irm, hop) == LANG_IR_ENUM_PACK_NICHE64 &&
            lang_ir_enum_niche_nullary(irm, hop) == 0 &&
            lang_ir_enum_niche_payload(irm, hop) == 1 &&
            lang_ir_enum_storage_width(irm, hop) == 8u,
        "Box handle option uses null-handle niche");
  check(lang_ir_enum_packing(irm, big) == LANG_IR_ENUM_PACK_NONE &&
            lang_ir_enum_packing(irm, fen) == LANG_IR_ENUM_PACK_NONE &&
            lang_ir_enum_packing(irm, three) == LANG_IR_ENUM_PACK_NONE &&
            lang_ir_enum_niche_nullary(irm, hop) == 0 &&
            lang_ir_enum_niche_nullary(irm, big) == -1,
        "wide two-variant, float, and multi-nullary enums fall back safely");
  check(st.enum_types_packed == 5u && st.enum_bool_niche_packed == 1u &&
            st.enum_fields_packed == 3u && st.enum_niche64_packed == 1u &&
            st.enum_wide_payload_packed == 1u &&
            st.enum_narrow_storage == 3u,
        "enum layout stats count narrow, wide-payload and niche64 packs");
  check(st.compact_fields_narrowed == 4u && st.compact_arrays_narrowed == 3u,
        "LLVM-model compact field/array width stats count narrow slots");
  check(lang_ir_layout_type_measure(irm, pack, &sz, &al) == 0 &&
            sz == 24u && al == 8u,
        "Pack measures 24 bytes with 8-byte alignment");
  uint64_t fo = 0, fs = 0, fa = 0;
  uint32_t fi_b = find_field_index(irm, pack, "b");
  uint32_t fi_h = find_field_index(irm, pack, "h");
  uint32_t fi_s = find_field_index(irm, pack, "s");
  uint32_t fi_u = find_field_index(irm, pack, "u");
  uint32_t fi_w = find_field_index(irm, pack, "w");
  uint32_t fi_f = find_field_index(irm, pack, "f");
  uint32_t fi_q = find_field_index(irm, pack, "q");
  check(fi_b != LANG_IR_NO_INDEX && fi_h != LANG_IR_NO_INDEX &&
            fi_s != LANG_IR_NO_INDEX && fi_u != LANG_IR_NO_INDEX &&
            fi_w != LANG_IR_NO_INDEX && fi_f != LANG_IR_NO_INDEX &&
            fi_q != LANG_IR_NO_INDEX,
        "Pack fields retain names after reorder");
  check(irm->types[pack].fields[fi_q].compact_width == 0u &&
            irm->types[pack].fields[fi_w].compact_width == 0u &&
            irm->types[pack].fields[fi_f].compact_width == 0u &&
            irm->types[pack].fields[fi_b].compact_width == 1u &&
            irm->types[pack].fields[fi_s].compact_width == 1u &&
            irm->types[pack].fields[fi_h].compact_width == 2u &&
            irm->types[pack].fields[fi_u].compact_width == 2u,
        "Pack field compact widths distinguish narrow source types");
  check(lang_ir_layout_field_span(irm, pack, fi_b, &fo, &fs, &fa) == 0 &&
            fs == 1u && fa == 1u && fo % fa == 0u &&
            lang_ir_layout_field_span(irm, pack, fi_h, &fo, &fs, &fa) == 0 &&
            fs == 2u && fa == 2u && fo % fa == 0u &&
            lang_ir_layout_field_span(irm, pack, fi_w, &fo, &fs, &fa) == 0 &&
            fs == 4u && fa == 4u && fo % fa == 0u &&
            lang_ir_layout_field_span(irm, pack, fi_q, &fo, &fs, &fa) == 0 &&
            fs == 8u && fa == 8u && fo % fa == 0u,
        "layout field spans align to 1/2/4/8-byte natural widths");
  LangIrNativeSlot nq = lang_ir_native_field(irm, pack, fi_q);
  LangIrNativeSlot nw = lang_ir_native_field(irm, pack, fi_w);
  LangIrNativeSlot nh = lang_ir_native_field(irm, pack, fi_h);
  LangIrNativeSlot nu = lang_ir_native_field(irm, pack, fi_u);
  LangIrNativeSlot nb = lang_ir_native_field(irm, pack, fi_b);
  LangIrNativeSlot ns = lang_ir_native_field(irm, pack, fi_s);
  LangIrNativeSlot nf = lang_ir_native_field(irm, pack, fi_f);
  check(nq.width == 8u && nw.width == 4u && nh.width == 2u &&
            nu.width == 2u && nb.width == 1u && ns.width == 1u &&
            nf.width == 1u && nq.offset == 0u && nw.offset == 8u &&
            nh.offset == 12u && nu.offset == 14u && nb.offset == 16u &&
            ns.offset == 17u && nf.offset == 18u,
        "native cell layout packs byte/half/word/wide fields at aligned offsets");
  check(nh.is_signed == 1u && nu.is_signed == 0u &&
            ns.is_signed == 1u && nb.is_signed == 0u &&
            nf.is_signed == 0u,
        "native half/byte slots preserve signedness");
  check(lang_ir_native_struct_words(irm, pack) == 3u,
        "native Pack cell is word-rounded to 3 words");
  uint32_t a8 = find_array_type(irm, LIR_T_I32, 4);
  uint32_t u16a = find_array_type(irm, LIR_T_U32, 3);
  uint32_t a9 = find_array_type(irm, LIR_T_I32, 9);
  check(a8 != LANG_IR_NO_INDEX && u16a != LANG_IR_NO_INDEX &&
            a9 != LANG_IR_NO_INDEX,
        "fixture has narrow arrays");
  LangIrNativeSlot e8 = lang_ir_native_elem(irm, a8);
  LangIrNativeSlot e16 = lang_ir_native_elem(irm, u16a);
  check(e8.width == 1u && e8.shift == 0u && e8.is_signed == 1u &&
            e16.width == 2u && e16.shift == 1u && e16.is_signed == 0u &&
            lang_ir_native_array_words(irm, a9, 9u) == 2u,
        "native narrow arrays use byte/halfword cells and word rounding");
  check(st.native_struct_bytes == 24u && st.native_fields_narrowed == 6u &&
            st.native_fields_byte == 3u && st.native_fields_half == 2u &&
            st.native_fields_word == 1u &&
            st.native_arrays_narrowed == 3u &&
            st.struct_compact_bytes < st.struct_slot_bytes,
        "native size stats record packed cell and array receipts");
  LangIrLayoutStats st2;
  check(lang_ir_layout_module(irm, LANG_IR_LAYOUT_COMPACT, &issues, &st2) == 0,
        "narrow/wide/niche compact layout is idempotent");
  check(st2.struct_types_reordered == 0u && st2.enum_types_packed == 0u &&
            st2.struct_new_rewritten == 0u &&
            lang_ir_enum_packing(irm, hop) == LANG_IR_ENUM_PACK_NICHE64 &&
            lang_ir_enum_storage_width(irm, ou8) == 2u,
        "second compact pass preserves narrow/wide/niche layout");
  check(lang_ir_verify_module(irm, &issues) == 0,
        "idempotent narrow/wide/niche IR verifies");
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
}

static void test_compact_layout_pinning_and_fail_closed(void) {
  const char *pin_src =
      "struct Pinned { a: i8, b: u16, c: i32 }\n"
      "fn touch(p: Pinned) -> i32 {\n"
      "  view mut i8 va = &mut p.a;\n"
      "  *va = -5i8;\n"
      "  view mut u16 vb = &mut p.b;\n"
      "  *vb = 65000u16;\n"
      "  return (p.a as i32) + (p.b as i32) + p.c;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  Pinned p = Pinned(-1i8, 2u16, 3);\n"
      "  print_i32(touch(p)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(pin_src, &irm, &issues) == 0 && irm != NULL,
        "pinned narrow layout fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm != NULL) {
    uint32_t pin = find_struct_type(irm, "Pinned");
    LangIrLayoutStats st;
    lang_ir_issues_init(&issues);
    check(pin != LANG_IR_NO_INDEX &&
              lang_ir_layout_module(irm, LANG_IR_LAYOUT_COMPACT, &issues,
                                    &st) == 0,
          "addressed narrow fields compact layout succeeds");
    check(pin != LANG_IR_NO_INDEX &&
              irm->types[pin].fields[0].compact_width == 0u &&
              irm->types[pin].fields[1].compact_width == 0u &&
              lang_ir_native_field(irm, pin, 0u).width == 8u &&
              lang_ir_native_field(irm, pin, 1u).width == 8u &&
              st.compact_fields_narrowed == 0u &&
              st.native_slots_pinned >= 2u,
          "address-taken narrow fields stay 8-byte pinned");
    check(lang_ir_verify_module(irm, &issues) == 0,
          "pinned narrow layout IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
  const char *bad_src =
      "struct Broken { a: i32, b: i32 }\n"
      "fn main() -> i32 { Broken b = Broken(1, 2); return b.a; }\n";
  irm = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(bad_src, &irm, &issues) == 0 && irm != NULL,
        "fail-closed layout fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm != NULL) {
    uint32_t broken = find_struct_type(irm, "Broken");
    LangIrLayoutStats st;
    LangIrField *saved =
        broken != LANG_IR_NO_INDEX ? irm->types[broken].fields : NULL;
    lang_ir_issues_init(&issues);
    if (broken != LANG_IR_NO_INDEX) {
      irm->types[broken].fields = NULL;
      check(lang_ir_layout_module(irm, LANG_IR_LAYOUT_COMPACT, &issues,
                                  &st) != 0,
            "malformed struct layout fails closed");
      check(issues.count > 0 &&
                strcmp(issues.items[0].code, "E0000") == 0 &&
                st.struct_types_total == 0u &&
                st.native_fields_narrowed == 0u,
            "fail-closed layout reports E0000 and zeroes stats");
      irm->types[broken].fields = saved;
    }
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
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
    LangIrOptimizeStats st_o2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(irm, 2, &issues, &st_o2) == 0 &&
              issues.count == 0,
          "escaped aggregate fixture optimizes at -O2 after inlining");
    lang_ir_issues_free(&issues);
    check(st_o2.inline_sites >= 1u && st_o2.scalar_replacements >= 1u,
          "small inlined callee makes escaped local aggregate scalar-replaced");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
          "-O2 inlined/SRA escaped aggregate IR verifies");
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

static int module_has_local_prefix(const LangIrModule *m, const char *prefix) {
  for (size_t f = 0; f < m->n_funcs; f++) {
    for (size_t l = 0; l < m->funcs[f].n_locals; l++) {
      const char *name = m->funcs[f].locals[l].name;
      if (name != NULL && strncmp(name, prefix, strlen(prefix)) == 0) {
        return 1;
      }
    }
  }
  return 0;
}

static void test_optimizer_cse_stats(void) {
  const char *src =
      "global bump_g: i32 = 0;\n"
      "fn f(n: i32, c: bool) -> i32 {\n"
      "  i32 s = (n & 255) + (n & 255);\n"
      "  if c { s = s + ((n & 255) * 2); }\n"
      "  else { s = s + ((n & 255) + 3); }\n"
      "  return s + (n & 255) + bump_g;\n"
      "}\n"
      "fn write_local(x: i32) -> i32 {\n"
      "  i32 a = x + 1;\n"
      "  i32 b = x + 1;\n"
      "  x = x + 2;\n"
      "  i32 c = x + 1;\n"
      "  return a + b + c;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(f(300, true)); print_nl();\n"
      "  print_i32(f(300, false)); print_nl();\n"
      "  print_i32(write_local(5)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  const char *out = "220\n179\n20\n";
  LangIrIssueList issues;
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &a, &issues) == 0 && a != NULL,
        "CSE fixture a lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &b, &issues) == 0 && b != NULL,
        "CSE fixture b lowers");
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
        "CSE fixture optimizes at -O1");
  lang_ir_issues_free(&issues);
  check(st1.cse_expressions >= 2u && st1.cse_temporaries >= 1u,
        "CSE eliminates repeated pure expressions with a temporary");
  check(st1.cse_local_reuses >= 1u &&
            st1.cse_global_reuses >= 1u,
        "CSE reports both local and dominating-block reuses");
  check(st1.cse_local_reuses + st1.cse_global_reuses ==
            st1.cse_expressions,
        "CSE reuse counters partition eliminated expressions");
  check(module_has_local_prefix(a, "$cse"),
        "CSE materializes a $cse temporary local");
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(a, &issues) == 0 && issues.count == 0,
        "CSE optimized IR verifies");
  lang_ir_issues_free(&issues);
  /* A write to a local between expressions prevents cross-version reuse;
   * the second x + 1 must remain recomputed rather than aliasing x + 1 from
   * before the assignment. Runtime parity below also checks the value. */
  LangIrOptimizeStats st_second;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(a, 1, &issues, &st_second) == 0 &&
            issues.count == 0,
        "CSE optimized IR re-optimizes cleanly");
  lang_ir_issues_free(&issues);
  check(st_second.cse_expressions == 0u,
        "CSE reaches a fixed point after one rewrite round");
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(b, 1, &issues, &st2) == 0 &&
            issues.count == 0,
        "CSE determinism fixture optimizes at -O1");
  lang_ir_issues_free(&issues);
  check(st1.cse_expressions == st2.cse_expressions &&
            st1.cse_local_reuses == st2.cse_local_reuses &&
            st1.cse_global_reuses == st2.cse_global_reuses &&
            st1.cse_temporaries == st2.cse_temporaries &&
            st1.instrs_after == st2.instrs_after,
        "CSE stats are deterministic across runs");
  size_t alen = 0;
  size_t blen = 0;
  char *air = emit_ir_to_string(a, &alen);
  char *bir = emit_ir_to_string(b, &blen);
  check(air != NULL && bir != NULL && alen == blen &&
            memcmp(air, bir, blen) == 0,
        "CSE optimized IR is deterministic across runs");
  free(air);
  free(bir);
  lang_ir_module_free(a);
  lang_ir_module_free(b);
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, out);
  /* Shared trapping expression keeps the first trap exactly once per path:
   * the first division traps before the second can be reused. */
  const char *trap_src =
      "fn divtwice(x: i32) -> i32 {\n"
      "  i32 a = 10 / (x - 1);\n"
      "  i32 b = 10 / (x - 1);\n"
      "  return a + b;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(divtwice(2)); print_nl();\n"
      "  print_i32(divtwice(1)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(trap_src, 101, "20\n");
  const char *ovf_src =
      "fn addtwice(x: i32) -> i32 {\n"
      "  i32 a = x + 1;\n"
      "  i32 b = x + 1;\n"
      "  return a + b;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(addtwice(2147483647)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(ovf_src, 101, "");
#endif
}

static void test_optimizer_self_tail_call_stats(void) {
  const char *src =
      "fn sum(n: i32, acc: i32) -> i32 {\n"
      "  if n <= 0 { return acc; }\n"
      "  return sum(n - 1, acc + n);\n"
      "}\n"
      "fn fact(n: i32) -> i32 {\n"
      "  if n <= 1 { return 1; }\n"
      "  return n * fact(n - 1);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(sum(100, 0)); print_nl();\n"
      "  print_i32(fact(5)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *o1 = NULL;
  LangIrModule *o2 = NULL;
  LangIrModule *o2b = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o1, &issues) == 0 && o1 != NULL,
        "tail-call O1 fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o2, &issues) == 0 && o2 != NULL,
        "tail-call O2 fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &o2b, &issues) == 0 && o2b != NULL,
        "tail-call O2 determinism fixture lowers");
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
        "tail-call fixture optimizes at -O1");
  lang_ir_issues_free(&issues);
  check(st1.self_tail_calls == 0u,
        "-O1 leaves self tail calls alone");
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o2, 2, &issues, &st2) == 0 &&
            issues.count == 0,
        "tail-call fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  check(st2.self_tail_calls == 1u,
        "-O2 lowers the direct self tail call to a loop backedge");
  check(count_calls_in_function(o2, "sum") == 0,
        "self tail recursion no longer calls sum");
  check(count_calls_in_function(o2, "fact") == 1,
        "non-tail recursive call remains a call");
  check(module_has_local_prefix(o2, "$cse") == 0,
        "tail fixture does not require CSE temps");
#if defined(__linux__) && defined(__x86_64__)
  {
    LangIrIssueList nissues;
    LangIrModule *native = NULL;
    DirectX64SizeStats nst;
    uint8_t *nbin = NULL;
    size_t nlen = 0;
    lang_ir_issues_init(&nissues);
    check(parse_check_lower(src, &native, &nissues) == 0 && native != NULL,
          "native tail-call stats fixture lowers");
    lang_ir_issues_free(&nissues);
    if (native != NULL) {
      LangIrOptimizeStats nopt;
      lang_ir_issues_init(&nissues);
      check(lang_ir_optimize_module_stats(native, 1, &nissues, &nopt) == 0 &&
                nissues.count == 0,
            "native tail-call stats fixture optimizes at -O1");
      lang_ir_issues_free(&nissues);
      lang_ir_issues_init(&nissues);
      check(direct_x64_emit_executable_stats(native, &nbin, &nlen,
                                             &nissues, &nst) == 0 &&
                nissues.count == 0 && nbin != NULL &&
                nst.tail_calls_native >= 1u,
            "direct x86-64 reports deterministic native tail-jump receipt");
      lang_ir_issues_free(&nissues);
      direct_x64_free(nbin);
      lang_ir_module_free(native);
    }
  }
#endif
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(o2, &issues) == 0 && issues.count == 0,
        "tail-call optimized IR verifies");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o2b, 2, &issues, &st2b) == 0 &&
            issues.count == 0,
        "tail-call determinism fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  check(st2.self_tail_calls == st2b.self_tail_calls &&
            st2.instrs_after == st2b.instrs_after &&
            st2.cse_expressions == st2b.cse_expressions,
        "tail-call stats are deterministic across runs");
  size_t alen = 0;
  size_t blen = 0;
  char *air = emit_ir_to_string(o2, &alen);
  char *bir = emit_ir_to_string(o2b, &blen);
  check(air != NULL && bir != NULL && alen == blen &&
            memcmp(air, bir, blen) == 0,
        "tail-call optimized IR is deterministic across runs");
  free(air);
  free(bir);
  LangIrOptimizeStats st3;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(o2, 2, &issues, &st3) == 0 &&
            issues.count == 0,
        "tail-call optimized IR re-optimizes cleanly");
  lang_ir_issues_free(&issues);
  check(st3.self_tail_calls == 0u,
        "self tail-call lowering is idempotent");
  lang_ir_module_free(o1);
  lang_ir_module_free(o2);
  lang_ir_module_free(o2b);

  /* A defer inserts cleanup between the call and return, so the direct tail
   * call pattern must remain a call and run the cleanup at every level. */
  const char *defer_src =
      "fn rec(n: i32) -> i32 {\n"
      "  defer { print_i32(9); print_nl(); }\n"
      "  if n <= 0 { return 0; }\n"
      "  return rec(n - 1);\n"
      "}\n"
      "fn main() -> i32 { print_i32(rec(2)); print_nl(); return 0; }\n";
  LangIrModule *df = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(defer_src, &df, &issues) == 0 && df != NULL,
        "defer tail fixture lowers");
  lang_ir_issues_free(&issues);
  if (df != NULL) {
    LangIrOptimizeStats dst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(df, 2, &issues, &dst) == 0 &&
              issues.count == 0,
          "defer tail fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(dst.self_tail_calls == 0u,
          "defer cleanup blocks self tail-call elimination");
    lang_ir_issues_free(&issues);
    check(lang_ir_verify_module(df, &issues) == 0 && issues.count == 0,
          "defer tail optimized IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(df);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(
      src, 0, "5050\n120\n");
  const char *trap_src =
      "fn boom(n: i32) -> i32 {\n"
      "  if n == 0 { return 10 / 0; }\n"
      "  return boom(n - 1);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(1); print_nl();\n"
      "  print_i32(boom(4)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(trap_src, 101, "1\n");
  check_optimizer_execution_parity(defer_src, 0, "9\n9\n9\n0\n");
  /* A deep tail-recursive call must run in constant stack space at -O2. */
  const char *deep_src =
      "fn walk(n: i32, acc: i32) -> i32 {\n"
      "  if n <= 0 { return acc; }\n"
      "  return walk(n - 1, acc + 1);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(walk(200000, 0)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList deep_issues;
  LangIrModule *deep = NULL;
  lang_ir_issues_init(&deep_issues);
  check(parse_check_lower(deep_src, &deep, &deep_issues) == 0 &&
            deep != NULL,
        "deep tail-recursion fixture lowers");
  lang_ir_issues_free(&deep_issues);
  if (deep != NULL) {
    LangIrOptimizeStats deep_st;
    lang_ir_issues_init(&deep_issues);
    check(lang_ir_optimize_module_stats(deep, 2, &deep_issues, &deep_st) == 0 &&
              deep_issues.count == 0,
          "deep tail fixture optimizes at -O2");
    lang_ir_issues_free(&deep_issues);
    check(deep_st.self_tail_calls == 1u,
          "deep tail fixture lowers its tail call");
    char *text = NULL;
    size_t len = 0;
    int exit_code = -1;
    check(emit_and_run_module(deep, &text, &len, &exit_code) == 0 &&
              exit_code == 0 && text != NULL &&
              strcmp(text, "200000\n") == 0,
          "deep tail recursion runs in constant stack space");
    free(text);
    lang_ir_module_free(deep);
  }
#endif
}

static void test_optimizer_affine_and_nested_stats(void) {
  const char *nested_src =
      "fn nested() -> i32 {\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 2 {\n"
      "    i32 j = 0;\n"
      "    while j < 3 {\n"
      "      s = s + i * 10 + j;\n"
      "      j = j + 1;\n"
      "    }\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 { print_i32(nested()); print_nl(); return 0; }\n";
  const char *affine_src =
      "fn affine() -> i32 {\n"
      "  i32 i = 1;\n"
      "  i32 s = 0;\n"
      "  while i < 100 {\n"
      "    s = s + i * 7;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 { print_i32(affine()); print_nl(); return 0; }\n";
  const char *affine_trap_src =
      "fn main() -> i32 {\n"
      "  i32 i = 1;\n"
      "  i32 s = 0;\n"
      "  while i < 1000 {\n"
      "    s = s + i * 3000000;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  print_i32(s); print_nl();\n"
      "  return 0;\n"
      "}\n";
  const char *zero_trip_src =
      "fn main() -> i32 {\n"
      "  i32 i = 1;\n"
      "  i32 s = 0;\n"
      "  while i < 1 {\n"
      "    s = s + i * 2147483647;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  print_i32(s + 5); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *nested = NULL;
  LangIrModule *affine = NULL;
  LangIrModule *trap = NULL;
  LangIrModule *zero = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(nested_src, &nested, &issues) == 0 && nested != NULL,
        "nested counted-loop fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(affine_src, &affine, &issues) == 0 && affine != NULL,
        "affine induction fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(affine_trap_src, &trap, &issues) == 0 && trap != NULL,
        "affine trap fixture lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(zero_trip_src, &zero, &issues) == 0 && zero != NULL,
        "affine zero-trip fixture lowers");
  lang_ir_issues_free(&issues);
  if (nested != NULL) {
    LangIrOptimizeStats nst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(nested, 2, &issues, &nst) == 0 &&
              issues.count == 0,
          "nested counted-loop fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(nst.loops_unrolled >= 2u,
          "nested counted loops are fully unrolled after inner cleanup");
    check(nst.loop_unrolled_iterations == 5u,
          "nested unroll visits three inner and two outer iterations");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(nested, &issues) == 0 && issues.count == 0,
          "nested unrolled IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(nested);
  }
  if (affine != NULL) {
    LangIrOptimizeStats ast;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(affine, 2, &issues, &ast) == 0 &&
              issues.count == 0,
          "affine induction fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(ast.affine_strength_reductions >= 1u &&
              ast.affine_temporaries >= 1u,
          "affine source loop lowers iv * k to a recurrence accumulator");
    check(module_has_local_prefix(affine, "$aff"),
          "affine strength reduction allocates a $aff temporary");
    size_t alen = 0;
    char *air = emit_ir_to_string(affine, &alen);
    check(air != NULL, "affine IR dumps");
    if (air != NULL) {
      size_t muls = 0;
      for (const char *p = air; (p = strstr(p, "mul ")) != NULL; p++) {
        muls++;
      }
      check(muls == 0u,
            "affine loop removes body multiply (init folds constant)");
      free(air);
    }
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(affine, &issues) == 0 && issues.count == 0,
          "affine strength-reduced IR verifies");
    lang_ir_issues_free(&issues);
    LangIrOptimizeStats ast2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(affine, 2, &issues, &ast2) == 0 &&
              issues.count == 0,
          "affine optimized IR re-optimizes cleanly");
    lang_ir_issues_free(&issues);
    check(ast2.affine_strength_reductions == 0u,
          "affine strength reduction is idempotent");
    lang_ir_module_free(affine);
  }
  if (trap != NULL) {
    LangIrOptimizeStats tst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(trap, 2, &issues, &tst) == 0 &&
              issues.count == 0,
          "affine trap fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(tst.affine_strength_reductions == 0u,
          "affine strength reduction rejects loops whose product can trap");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(trap, &issues) == 0 && issues.count == 0,
          "rejected affine trap fixture verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(trap);
  }
  if (zero != NULL) {
    LangIrOptimizeStats zst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(zero, 2, &issues, &zst) == 0 &&
              issues.count == 0,
          "affine zero-trip fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(zst.affine_strength_reductions == 0u,
          "zero-trip loop is not rewritten to trap during init");
    lang_ir_issues_free(&issues);
    check(lang_ir_verify_module(zero, &issues) == 0 && issues.count == 0,
          "zero-trip affine fixture verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(zero);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(nested_src, 0, "36\n");
  check_optimizer_execution_parity(affine_src, 0, "34650\n");
  check_optimizer_execution_parity(affine_trap_src, 101, "");
  check_optimizer_execution_parity(zero_trip_src, 0, "5\n");
#endif
}

static void test_optimizer_view_alias_conservative(void) {
  const char *src =
      "fn pure(a: i32) -> i32 {\n"
      "  return a + (1 + 2);\n"
      "}\n"
      "fn via_view(x: i32) -> i32 {\n"
      "  i32 y = x;\n"
      "  view mut i32 v = &mut y;\n"
      "  *v = *v + 1;\n"
      "  i32 z = y;\n"
      "  y = z + 2;\n"
      "  return y;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(via_view(5));\n"
      "  print_str(\":\");\n"
      "  print_i32(pure(4));\n"
      "  print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "view alias optimizer fixture lowers");
  if (irm != NULL) {
    size_t view_before = 0, pure_before = 0;
    for (size_t i = 0; i < irm->n_funcs; i++) {
      if (irm->funcs[i].name != NULL &&
          strcmp(irm->funcs[i].name, "via_view") == 0) {
        view_before = irm->funcs[i].n_instrs;
      }
      if (irm->funcs[i].name != NULL &&
          strcmp(irm->funcs[i].name, "pure") == 0) {
        pure_before = irm->funcs[i].n_instrs;
      }
    }
    check(view_before > 0 && pure_before > 0,
          "view alias fixture has both functions");
    LangIrOptimizeStats st;
    check(lang_ir_optimize_module_stats(irm, 2, &issues, &st) == 0 &&
              issues.count == 0,
          "view alias fixture optimizes safely");
    size_t view_after = 0, pure_after = 0;
    for (size_t i = 0; i < irm->n_funcs; i++) {
      if (irm->funcs[i].name != NULL &&
          strcmp(irm->funcs[i].name, "via_view") == 0) {
        view_after = irm->funcs[i].n_instrs;
      }
      if (irm->funcs[i].name != NULL &&
          strcmp(irm->funcs[i].name, "pure") == 0) {
        pure_after = irm->funcs[i].n_instrs;
      }
    }
    check(view_after == view_before,
          "alias-bearing view function is left unoptimized");
    check(pure_after < pure_before,
          "alias-free function in view module still optimizes");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "8:7\n");
#endif
}

static void test_optimizer_cse_commutative_and_global_loads(void) {
  const char *src =
      "global g_ro: i32 = 7;\n"
      "global g_mut: i32 = 3;\n"
      "fn bump() -> i32 {\n"
      "  g_mut = g_mut + 1;\n"
      "  return g_mut;\n"
      "}\n"
      "fn comm(a: i32, b: i32) -> i32 {\n"
      "  i32 x = a + b;\n"
      "  i32 y = b + a;\n"
      "  i32 z = (a & b) + (b & a);\n"
      "  i32 w = a * b + b * a;\n"
      "  return x + y + z + w;\n"
      "}\n"
      "fn globals(x: i32) -> i32 {\n"
      "  i32 a = g_ro + x;\n"
      "  i32 b = g_ro * x;\n"
      "  return a + b;\n"
      "}\n"
      "fn side_effect(x: i32) -> i32 {\n"
      "  i32 a = g_mut;\n"
      "  bump();\n"
      "  i32 b = g_mut;\n"
      "  g_mut = 9;\n"
      "  i32 c = g_mut;\n"
      "  return a + b + c + x;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(comm(3, 4)); print_nl();\n"
      "  print_i32(globals(5)); print_nl();\n"
      "  print_i32(side_effect(1)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  const char *fadd_src =
      "fn fadd(a: f64, b: f64) -> f64 {\n"
      "  f64 x = a + b;\n"
      "  f64 y = b + a;\n"
      "  return x + y;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  LangIrModule *fadd = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &a, &issues) == 0 && a != NULL,
        "CSE extension fixture a lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &b, &issues) == 0 && b != NULL,
        "CSE extension fixture b lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(fadd_src, &fadd, &issues) == 0 && fadd != NULL,
        "CSE f64 add fixture lowers");
  lang_ir_issues_free(&issues);
  if (a != NULL) {
    LangIrOptimizeStats st1;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(a, 1, &issues, &st1) == 0 &&
              issues.count == 0,
          "CSE extension fixture optimizes at -O1");
    lang_ir_issues_free(&issues);
    check(st1.cse_commutative_reuses >= 3u,
          "CSE canonicalizes commutative integer operands");
    check(st1.cse_global_load_reuses >= 1u,
          "CSE shares a read-only global load across expressions");
    check(st1.cse_local_reuses + st1.cse_global_reuses ==
              st1.cse_expressions,
          "CSE extension reuse counters still partition expressions");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(a, &issues) == 0 && issues.count == 0,
          "CSE extension optimized IR verifies");
    lang_ir_issues_free(&issues);
    LangIrOptimizeStats st2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(a, 1, &issues, &st2) == 0 &&
              issues.count == 0,
          "CSE extension IR re-optimizes cleanly");
    lang_ir_issues_free(&issues);
    check(st2.cse_expressions == 0u && st2.cse_commutative_reuses == 0u &&
              st2.cse_global_load_reuses == 0u,
          "CSE extension reaches a fixed point");
    if (b != NULL) {
      LangIrOptimizeStats stb;
      lang_ir_issues_init(&issues);
      check(lang_ir_optimize_module_stats(b, 1, &issues, &stb) == 0 &&
                issues.count == 0,
            "CSE extension determinism fixture optimizes");
      lang_ir_issues_free(&issues);
      check(stb.cse_expressions == st1.cse_expressions &&
                stb.cse_commutative_reuses == st1.cse_commutative_reuses &&
                stb.cse_global_load_reuses ==
                    st1.cse_global_load_reuses &&
                stb.cse_temporaries == st1.cse_temporaries,
            "CSE extension stats are deterministic");
      size_t alen = 0, blen = 0;
      char *air = emit_ir_to_string(a, &alen);
      char *bir = emit_ir_to_string(b, &blen);
      check(air != NULL && bir != NULL && alen == blen &&
                memcmp(air, bir, blen) == 0,
            "CSE extension optimized IR is deterministic");
      free(air);
      free(bir);
    }
    lang_ir_module_free(a);
    lang_ir_module_free(b);
  }
  if (fadd != NULL) {
    LangIrOptimizeStats fst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(fadd, 1, &issues, &fst) == 0 &&
              issues.count == 0,
          "f64 add fixture optimizes at -O1");
    lang_ir_issues_free(&issues);
    check(fst.cse_commutative_reuses == 0u && fst.cse_expressions == 0u,
          "f64 add operand order is not canonicalized");
    lang_ir_module_free(fadd);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "38\n47\n17\n");
#endif
}

static void test_optimizer_affine_peeled_nonliteral(void) {
  const char *src =
      "fn sum_to(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 s = 0;\n"
      "  while i < n {\n"
      "    s = s + i * 7;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn down(n: i32) -> i32 {\n"
      "  i32 i = n;\n"
      "  i32 s = 0;\n"
      "  while i > 0 {\n"
      "    s = s + i * 3;\n"
      "    i = i - 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn from_start(start: i32) -> i32 {\n"
      "  i32 i = start;\n"
      "  i32 s = 0;\n"
      "  while i < 20 {\n"
      "    s = s + i * 5;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn zero_i(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 s = 0;\n"
      "  while i < n {\n"
      "    s = s + i * 9;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return i * 100 + s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(sum_to(100)); print_nl();\n"
      "  print_i32(down(10)); print_nl();\n"
      "  print_i32(from_start(7)); print_nl();\n"
      "  print_i32(zero_i(0)); print_nl();\n"
      "  print_i32(zero_i(3)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  const char *trap_src =
      "fn ovf(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 s = 0;\n"
      "  while i < n {\n"
      "    s = s + i * 100000;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(1); print_nl();\n"
      "  print_i32(ovf(30000)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  LangIrModule *trap = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &a, &issues) == 0 && a != NULL,
        "peeled affine fixture a lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &b, &issues) == 0 && b != NULL,
        "peeled affine fixture b lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(trap_src, &trap, &issues) == 0 && trap != NULL,
        "peeled affine trap fixture lowers");
  lang_ir_issues_free(&issues);
  if (a != NULL) {
    LangIrOptimizeStats st1;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(a, 2, &issues, &st1) == 0 &&
              issues.count == 0,
          "peeled affine fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(st1.affine_peeled_loops >= 4u &&
              st1.affine_strength_reductions >= 4u &&
              st1.affine_temporaries >= 4u,
          "non-literal affine loops peel and keep $aff accumulators");
    check(module_has_local_prefix(a, "$aff"),
          "peeled affine loops materialize $aff locals");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(a, &issues) == 0 && issues.count == 0,
          "peeled affine IR verifies");
    lang_ir_issues_free(&issues);
    LangIrOptimizeStats st2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(a, 2, &issues, &st2) == 0 &&
              issues.count == 0,
          "peeled affine IR re-optimizes cleanly");
    lang_ir_issues_free(&issues);
    check(st2.affine_peeled_loops == 0u &&
              st2.affine_strength_reductions == 0u,
          "peeled affine strength reduction is idempotent");
    if (b != NULL) {
      LangIrOptimizeStats stb;
      lang_ir_issues_init(&issues);
      check(lang_ir_optimize_module_stats(b, 2, &issues, &stb) == 0 &&
                issues.count == 0,
            "peeled affine determinism fixture optimizes");
      lang_ir_issues_free(&issues);
      check(stb.affine_peeled_loops == st1.affine_peeled_loops &&
                stb.affine_strength_reductions ==
                    st1.affine_strength_reductions &&
                stb.affine_temporaries == st1.affine_temporaries,
            "peeled affine stats are deterministic");
      size_t alen = 0, blen = 0;
      char *air = emit_ir_to_string(a, &alen);
      char *bir = emit_ir_to_string(b, &blen);
      check(air != NULL && bir != NULL && alen == blen &&
                memcmp(air, bir, blen) == 0,
            "peeled affine optimized IR is deterministic");
      free(air);
      free(bir);
    }
    lang_ir_module_free(a);
    lang_ir_module_free(b);
  }
  if (trap != NULL) {
    LangIrOptimizeStats tst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(trap, 2, &issues, &tst) == 0 &&
              issues.count == 0,
          "peeled affine trap fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(tst.affine_peeled_loops >= 1u,
          "peeled affine transforms the non-literal trap loop");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(trap, &issues) == 0 && issues.count == 0,
          "peeled affine trap IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(trap);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "34650\n165\n845\n0\n327\n");
  check_optimizer_execution_parity(trap_src, 101, "1\n");
#endif
}

static void test_optimizer_mutual_tail_calls(void) {
  const char *src =
      "fn is_even(n: i32) -> i32 {\n"
      "  if n == 0 { return 1; }\n"
      "  return is_odd(n - 1);\n"
      "}\n"
      "fn is_odd(n: i32) -> i32 {\n"
      "  if n == 0 { return 0; }\n"
      "  return is_even(n - 1);\n"
      "}\n"
      "fn count(n: i32, acc: i32) -> i32 {\n"
      "  if n <= 0 { return acc; }\n"
      "  return relay(n - 1, acc + 1);\n"
      "}\n"
      "fn relay(n: i32, acc: i32) -> i32 {\n"
      "  if n <= 0 { return acc; }\n"
      "  return count(n - 1, acc + 1);\n"
      "}\n"
      "fn one_way_src(n: i32) -> i32 {\n"
      "  if n <= 0 { return 42; }\n"
      "  return one_way_dst(n - 1);\n"
      "}\n"
      "fn one_way_dst(n: i32) -> i32 {\n"
      "  return n + 7;\n"
      "}\n"
      "fn arg_a(x: i32) -> i32 {\n"
      "  print_i32(x); print_nl();\n"
      "  return x;\n"
      "}\n"
      "fn arg_src(x: i32) -> i32 {\n"
      "  if x <= 0 { return 0; }\n"
      "  return arg_dst(arg_a(x), arg_a(x + 1));\n"
      "}\n"
      "fn arg_dst(a: i32, b: i32) -> i32 { return a + b; }\n"
      "fn deferred_even(n: i32) -> i32 {\n"
      "  defer { print_i32(9); print_nl(); }\n"
      "  if n <= 0 { return 1; }\n"
      "  return deferred_odd(n - 1);\n"
      "}\n"
      "fn deferred_odd(n: i32) -> i32 {\n"
      "  defer { print_i32(8); print_nl(); }\n"
      "  if n <= 0 { return 0; }\n"
      "  return deferred_even(n - 1);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(is_even(101)); print_nl();\n"
      "  print_i32(count(100, 0)); print_nl();\n"
      "  print_i32(one_way_src(5)); print_nl();\n"
      "  print_i32(arg_src(2)); print_nl();\n"
      "  print_i32(deferred_even(2)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &a, &issues) == 0 && a != NULL,
        "mutual tail-call fixture a lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &b, &issues) == 0 && b != NULL,
        "mutual tail-call fixture b lowers");
  lang_ir_issues_free(&issues);
  if (a == NULL || b == NULL) {
    lang_ir_module_free(a);
    lang_ir_module_free(b);
    return;
  }
  size_t funcs_before = a->n_funcs;
  LangIrOptimizeStats st1;
  LangIrOptimizeStats st2;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(a, 2, &issues, &st1) == 0 &&
            issues.count == 0,
        "mutual tail-call fixture optimizes at -O2");
  lang_ir_issues_free(&issues);
  check(st1.tail_calls_lowered >= 4u && st1.tail_trampoline_groups >= 2u &&
            st1.tail_internal_functions >= 4u,
        "direct/mutual tail calls lower through trampoline wrappers");
  check(a->n_funcs == funcs_before + st1.tail_internal_functions,
        "trampoline appends exactly one internal function per wrapped member");
  check(st1.self_tail_calls == 0u,
        "distinct-function tail calls do not use the self-tail receipt");
  check(module_has_local_prefix(a, "$tail_s"),
        "trampoline wrapper allocates state locals");
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(a, &issues) == 0 && issues.count == 0,
        "mutual tail-call optimized IR verifies");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(b, 2, &issues, &st2) == 0 &&
            issues.count == 0,
        "mutual tail-call determinism fixture optimizes");
  lang_ir_issues_free(&issues);
  check(st2.tail_calls_lowered == st1.tail_calls_lowered &&
            st2.tail_trampoline_groups == st1.tail_trampoline_groups &&
            st2.tail_internal_functions == st1.tail_internal_functions &&
            st2.instrs_after == st1.instrs_after,
        "mutual tail-call stats are deterministic");
  size_t alen = 0;
  size_t blen = 0;
  char *air = emit_ir_to_string(a, &alen);
  char *bir = emit_ir_to_string(b, &blen);
  check(air != NULL && bir != NULL && alen == blen &&
            memcmp(air, bir, blen) == 0,
        "mutual tail-call optimized IR is deterministic");
  free(air);
  free(bir);
  LangIrOptimizeStats st_idem;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(a, 2, &issues, &st_idem) == 0 &&
            issues.count == 0,
        "mutual tail-call IR re-optimizes cleanly");
  lang_ir_issues_free(&issues);
  check(st_idem.tail_calls_lowered == 0u &&
            st_idem.tail_trampoline_groups == 0u &&
            st_idem.tail_internal_functions == 0u,
        "mutual tail-call trampoline lowering is idempotent");
  lang_ir_module_free(a);
  lang_ir_module_free(b);

  /* Defer cleanup sits between call and return, so no edge is eligible. */
  const char *defer_src =
      "fn de(n: i32) -> i32 {\n"
      "  defer { print_i32(9); print_nl(); }\n"
      "  if n <= 0 { return 1; }\n"
      "  return do(n - 1);\n"
      "}\n"
      "fn do(n: i32) -> i32 {\n"
      "  defer { print_i32(8); print_nl(); }\n"
      "  if n <= 0 { return 0; }\n"
      "  return de(n - 1);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  i32 x = de(2); print_i32(x); print_nl(); return 0;\n"
      "}\n";
  LangIrModule *df = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(defer_src, &df, &issues) == 0 && df != NULL,
        "mutual defer fixture lowers");
  lang_ir_issues_free(&issues);
  if (df != NULL) {
    LangIrOptimizeStats dst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(df, 2, &issues, &dst) == 0 &&
              issues.count == 0,
          "mutual defer fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(dst.tail_calls_lowered == 0u && dst.tail_trampoline_groups == 0u,
          "defer cleanup blocks mutual tail-call lowering");
    lang_ir_module_free(df);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0,
                                   "0\n100\n11\n2\n3\n5\n"
                                   "9\n8\n9\n1\n");
  const char *trap_src =
      "fn ta(n: i32) -> i32 {\n"
      "  if n == 0 { return 10 / 0; }\n"
      "  return tb(n - 1);\n"
      "}\n"
      "fn tb(n: i32) -> i32 {\n"
      "  if n == 0 { return 20 / 0; }\n"
      "  return ta(n - 1);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(5); print_nl();\n"
      "  print_i32(ta(4)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  check_optimizer_execution_parity(trap_src, 101, "5\n");
  /* Deep mutual tail recursion must also run in constant stack space. */
  const char *deep_src =
      "fn ping(n: i32, acc: i32) -> i32 {\n"
      "  if n <= 0 { return acc; }\n"
      "  return pong(n - 1, acc + 1);\n"
      "}\n"
      "fn pong(n: i32, acc: i32) -> i32 {\n"
      "  if n <= 0 { return acc; }\n"
      "  return ping(n - 1, acc + 1);\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(ping(200000, 0)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList deep_issues;
  LangIrModule *deep = NULL;
  lang_ir_issues_init(&deep_issues);
  check(parse_check_lower(deep_src, &deep, &deep_issues) == 0 &&
            deep != NULL,
        "deep mutual tail fixture lowers");
  lang_ir_issues_free(&deep_issues);
  if (deep != NULL) {
    LangIrOptimizeStats deep_st;
    lang_ir_issues_init(&deep_issues);
    check(lang_ir_optimize_module_stats(deep, 2, &deep_issues, &deep_st) == 0 &&
              deep_issues.count == 0,
          "deep mutual tail fixture optimizes at -O2");
    lang_ir_issues_free(&deep_issues);
    check(deep_st.tail_calls_lowered >= 2u,
          "deep mutual tail fixture lowers both tail edges");
    char *text = NULL;
    size_t len = 0;
    int exit_code = -1;
    check(emit_and_run_module(deep, &text, &len, &exit_code) == 0 &&
              exit_code == 0 && text != NULL &&
              strcmp(text, "200000\n") == 0,
          "deep mutual tail recursion runs in constant stack space");
    free(text);
    lang_ir_module_free(deep);
  }
#endif
}

static void test_optimizer_affine_derived_symbolic(void) {
  const char *src =
      "fn derived(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 j = 0;\n"
      "  i32 s = 0;\n"
      "  while i < n {\n"
      "    s = s + j * 3;\n"
      "    i = i + 1;\n"
      "    j = j + 2;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn derived_lit() -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 j = 5;\n"
      "  i32 s = 0;\n"
      "  while i < 20 {\n"
      "    s = s + j * 4;\n"
      "    i = i + 1;\n"
      "    j = j - 3;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn symbolic(n: i32, k: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 s = 0;\n"
      "  while i < n {\n"
      "    s = s + i * k;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn symbolic_down(n: i32, k: i32) -> i32 {\n"
      "  i32 i = n;\n"
      "  i32 s = 0;\n"
      "  while i > 0 {\n"
      "    s = s + i * k;\n"
      "    i = i - 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(derived(10)); print_nl();\n"
      "  print_i32(derived_lit()); print_nl();\n"
      "  print_i32(symbolic(10, 7)); print_nl();\n"
      "  print_i32(symbolic_down(10, 3)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  const char *trap_src =
      "fn sym_ovf(n: i32, k: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 s = 0;\n"
      "  while i < n {\n"
      "    s = s + i * k;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(1); print_nl();\n"
      "  print_i32(sym_ovf(100000, 100000)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  LangIrModule *trap = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &a, &issues) == 0 && a != NULL,
        "derived/symbolic affine fixture a lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &b, &issues) == 0 && b != NULL,
        "derived/symbolic affine fixture b lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(trap_src, &trap, &issues) == 0 && trap != NULL,
        "symbolic affine trap fixture lowers");
  lang_ir_issues_free(&issues);
  if (a != NULL) {
    LangIrOptimizeStats st1;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(a, 2, &issues, &st1) == 0 &&
              issues.count == 0,
          "derived/symbolic affine fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(st1.affine_strength_reductions >= 4u &&
              st1.affine_derived_reductions >= 2u &&
              st1.affine_symbolic_reductions >= 2u &&
              st1.affine_temporaries >= 4u,
          "derived and symbolic-multiplier loops strength-reduce");
    check(module_has_local_prefix(a, "$aff"),
          "derived/symbolic affine loops allocate $aff locals");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(a, &issues) == 0 && issues.count == 0,
          "derived/symbolic affine IR verifies");
    lang_ir_issues_free(&issues);
    LangIrOptimizeStats st_idem;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(a, 2, &issues, &st_idem) == 0 &&
              issues.count == 0,
          "derived/symbolic affine IR re-optimizes cleanly");
    lang_ir_issues_free(&issues);
    check(st_idem.affine_strength_reductions == 0u &&
              st_idem.affine_derived_reductions == 0u &&
              st_idem.affine_symbolic_reductions == 0u,
          "derived/symbolic affine reduction is idempotent");
    if (b != NULL) {
      LangIrOptimizeStats st2;
      lang_ir_issues_init(&issues);
      check(lang_ir_optimize_module_stats(b, 2, &issues, &st2) == 0 &&
                issues.count == 0,
            "derived/symbolic determinism fixture optimizes");
      lang_ir_issues_free(&issues);
      check(st2.affine_strength_reductions ==
                st1.affine_strength_reductions &&
                st2.affine_derived_reductions ==
                    st1.affine_derived_reductions &&
                st2.affine_symbolic_reductions ==
                    st1.affine_symbolic_reductions &&
                st2.affine_temporaries == st1.affine_temporaries,
            "derived/symbolic affine stats are deterministic");
      size_t alen = 0, blen = 0;
      char *air = emit_ir_to_string(a, &alen);
      char *bir = emit_ir_to_string(b, &blen);
      check(air != NULL && bir != NULL && alen == blen &&
                memcmp(air, bir, blen) == 0,
            "derived/symbolic affine optimized IR is deterministic");
      free(air);
      free(bir);
    }
    lang_ir_module_free(a);
    lang_ir_module_free(b);
  }
  if (trap != NULL) {
    LangIrOptimizeStats tst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(trap, 2, &issues, &tst) == 0 &&
              issues.count == 0,
          "symbolic affine trap fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(tst.affine_symbolic_reductions >= 1u,
          "symbolic trap loop takes the exact peeled path");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(trap, &issues) == 0 && issues.count == 0,
          "symbolic affine trap IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(trap);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "270\n-1880\n315\n165\n");
  check_optimizer_execution_parity(trap_src, 101, "1\n");
#endif
}

static void test_optimizer_affine_derived_chains(void) {
  const char *src =
      "fn chain_lit() -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 j = 0;\n"
      "  i32 k = 0;\n"
      "  i32 s = 0;\n"
      "  while i < 10 {\n"
      "    s = s + k * 3;\n"
      "    i = i + 1;\n"
      "    j = i * 2;\n"
      "    k = j * 4;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn chain_n(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 j = 0;\n"
      "  i32 k = 0;\n"
      "  i32 s = 0;\n"
      "  while i < n {\n"
      "    s = s + k * 3;\n"
      "    i = i + 1;\n"
      "    j = i * 2;\n"
      "    k = j * 4;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(chain_lit()); print_nl();\n"
      "  print_i32(chain_n(10)); print_nl();\n"
      "  print_i32(chain_n(0)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  const char *trap_src =
      "fn chain_trap(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 j = 0;\n"
      "  i32 k = 0;\n"
      "  i32 s = 0;\n"
      "  while i < n {\n"
      "    s = s + k * 100000;\n"
      "    i = i + 1;\n"
      "    j = i * 20;\n"
      "    k = j * 30;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(7); print_nl();\n"
      "  print_i32(chain_trap(40000)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *a = NULL;
  LangIrModule *b = NULL;
  LangIrModule *trap = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &a, &issues) == 0 && a != NULL,
        "derived-chain affine fixture a lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &b, &issues) == 0 && b != NULL,
        "derived-chain affine fixture b lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(trap_src, &trap, &issues) == 0 && trap != NULL,
        "derived-chain trap fixture lowers");
  lang_ir_issues_free(&issues);
  if (a != NULL) {
    LangIrOptimizeStats st1;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(a, 2, &issues, &st1) == 0 &&
              issues.count == 0,
          "derived-chain affine fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(st1.affine_derived_chains >= 2u &&
              st1.affine_multiply_derived_ivs >= 4u &&
              st1.affine_strength_reductions >= 2u &&
              st1.affine_temporaries >= 2u,
          "multiply-derived chains canonicalize and strength-reduce");
    check(st1.affine_peeled_loops >= 1u,
          "non-literal derived chain uses the exact peeled path");
    check(module_has_local_prefix(a, "$aff"),
          "derived-chain loops allocate $aff accumulators");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(a, &issues) == 0 && issues.count == 0,
          "derived-chain affine IR verifies");
    lang_ir_issues_free(&issues);
    LangIrOptimizeStats st_idem;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(a, 2, &issues, &st_idem) == 0 &&
              issues.count == 0,
          "derived-chain affine IR re-optimizes cleanly");
    lang_ir_issues_free(&issues);
    check(st_idem.affine_strength_reductions == 0u &&
              st_idem.affine_derived_chains == 0u,
          "derived-chain affine reduction is idempotent");
    if (b != NULL) {
      LangIrOptimizeStats st2;
      lang_ir_issues_init(&issues);
      check(lang_ir_optimize_module_stats(b, 2, &issues, &st2) == 0 &&
                issues.count == 0,
            "derived-chain determinism fixture optimizes");
      lang_ir_issues_free(&issues);
      check(st2.affine_derived_chains == st1.affine_derived_chains &&
                st2.affine_multiply_derived_ivs ==
                    st1.affine_multiply_derived_ivs &&
                st2.affine_strength_reductions ==
                    st1.affine_strength_reductions &&
                st2.affine_temporaries == st1.affine_temporaries,
            "derived-chain affine stats are deterministic");
      size_t alen = 0, blen = 0;
      char *air = emit_ir_to_string(a, &alen);
      char *bir = emit_ir_to_string(b, &blen);
      check(air != NULL && bir != NULL && alen == blen &&
                memcmp(air, bir, blen) == 0,
            "derived-chain optimized IR is deterministic");
      free(air);
      free(bir);
    }
    lang_ir_module_free(a);
    lang_ir_module_free(b);
  }
  if (trap != NULL) {
    LangIrOptimizeStats tst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(trap, 2, &issues, &tst) == 0 &&
              issues.count == 0,
          "derived-chain trap fixture optimizes at -O2");
    lang_ir_issues_free(&issues);
    check(tst.affine_derived_chains >= 1u &&
              tst.affine_peeled_loops >= 1u,
          "derived-chain trap loop takes the exact peeled path");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(trap, &issues) == 0 && issues.count == 0,
          "derived-chain trap IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(trap);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "1080\n1080\n0\n");
  check_optimizer_execution_parity(trap_src, 101, "7\n");
#endif
}

static void test_ext_abi_checked_arithmetic(void) {
  uint64_t out = 0u;
  check(lang_ext_abi_add_u64(2u, 3u, &out) == 0 && out == 5u,
        "extern ABI checked addition accepts in-range values");
  check(lang_ext_abi_add_u64(UINT64_MAX, 1u, &out) != 0,
        "extern ABI checked addition rejects overflow");
  check(lang_ext_abi_mul_u64(7u, 8u, &out) == 0 && out == 56u,
        "extern ABI checked multiplication accepts in-range values");
  check(lang_ext_abi_mul_u64(UINT64_MAX, 2u, &out) != 0,
        "extern ABI checked multiplication rejects overflow");
  check(lang_ext_abi_align_u64(17u, 8u, &out) == 0 && out == 24u,
        "extern ABI checked alignment rounds up");
  check(lang_ext_abi_align_u64(UINT64_MAX, 8u, &out) != 0,
        "extern ABI checked alignment rejects overflow");
  check(lang_ext_abi_word_bytes((uint64_t)INT64_MAX / 8u, &out) == 0 &&
            out == ((uint64_t)INT64_MAX / 8u) * 8u,
        "extern ABI word byte count accepts the signed size limit");
  check(lang_ext_abi_word_bytes((uint64_t)INT64_MAX / 8u + 1u, &out) != 0,
        "extern ABI word byte count rejects unrepresentable offsets");

  LangIrType types[2];
  memset(types, 0, sizeof(types));
  types[0].kind = LIR_T_STR;
  types[1].kind = LIR_T_ARRAY;
  types[1].elem = 0u;
  types[1].len = INT64_MAX;
  LangIrModule mod;
  memset(&mod, 0, sizeof(mod));
  mod.types = types;
  mod.n_types = 2u;
  uint64_t size = 0u, align = 0u;
  check(lang_ext_abi_measure(&mod, 1u, 0u, &size, &align) != 0,
        "extern ABI measure rejects oversized array layout");
  ExtAbiInfo info;
  check(lang_ext_abi_classify(&mod, 1u, &info) == 0,
        "extern ABI classifier rejects oversized array layout");
  lang_ext_abi_info_free(&info);
}

static void test_profile_parse_errors(void) {
  LangIrProfile *prof = NULL;
  char err[256];
  const char *valid_prof =
      "lore-ir-profile v1\nfunction f\nentry 10\nblock 2 5\nend\n";
  check(lang_ir_profile_parse_text(valid_prof, strlen(valid_prof), "ok",
                                   &prof, err, sizeof(err)) == 0 &&
            prof != NULL,
        "valid deterministic IR profile parses");
  check(prof->n_funcs == 1u && prof->funcs[0].has_entry &&
            prof->funcs[0].entry_count == 10u &&
            prof->funcs[0].n_blocks == 1u &&
            prof->funcs[0].blocks[0].label == 2u &&
            prof->funcs[0].blocks[0].count == 5u,
        "profile parser preserves function/block records");
  lang_ir_profile_free(prof);
  prof = NULL;
  const char *valid_ext =
      "lore-ir-profile v1\nfunction f\nentry 10\nblock 2 5\n"
      "edge 2 3 7\nedge 2 4 3\ncall g 2\nend\n";
  check(lang_ir_profile_parse_text(valid_ext, strlen(valid_ext), "ext", &prof,
                                   err, sizeof(err)) == 0 &&
            prof != NULL,
        "legacy v1 profile with edge and call records parses");
  check(prof != NULL && prof->funcs[0].n_edges == 2u &&
            prof->funcs[0].edges[0].from == 2u &&
            prof->funcs[0].edges[0].to == 3u &&
            prof->funcs[0].edges[0].count == 7u &&
            prof->funcs[0].n_calls == 1u &&
            strcmp(prof->funcs[0].calls[0].callee, "g") == 0 &&
            prof->funcs[0].calls[0].count == 2u,
        "profile parser preserves edge and call records");
  lang_ir_profile_free(prof);
  prof = NULL;
  const char *bad_cases[] = {
      "",
      "lore-ir-profile v2\nfunction f\nentry 1\nend\n",
      "lore-ir-profile v1\n",
      "lore-ir-profile v1\nfunction f\nentry -1\nend\n",
      "lore-ir-profile v1\nfunction f\nentry 1\nentry 2\nend\n",
      "lore-ir-profile v1\nfunction f\nblock 1 2\nblock 1 3\nend\n",
      "lore-ir-profile v1\nfunction f\nedge 1 2 3\nedge 1 2 4\nend\n",
      "lore-ir-profile v1\nfunction f\nedge 1 x 3\nend\n",
      "lore-ir-profile v1\nfunction f\nedge 1 2 x\nend\n",
      "lore-ir-profile v1\nfunction f\nedge 1 2\nend\n",
      "lore-ir-profile v1\nfunction f\ncall g 1\ncall g 2\nend\n",
      "lore-ir-profile v1\nfunction f\ncall g x\nend\n",
      "lore-ir-profile v1\nfunction f\ncall g\nend\n",
      "lore-ir-profile v1\nfunction f\ncall 1\nend\n",
      "lore-ir-profile v1\nfunction f\nunknown 1\nend\n",
      "lore-ir-profile v1\nfunction f\nend\n",
      "lore-ir-profile v1\nfunction f\nentry 1\n",
      "lore-ir-profile v1\nfunction f\nentry 99999999999999999999999\nend\n",
      "lore-ir-profile v1\nfunction f\nentry 1\nfunction f\nentry 1\nend\n",
      "lore-ir-profile v1\nfunction f\nentry 1 junk\nend\n",
  };
  for (size_t i = 0; i < sizeof(bad_cases) / sizeof(bad_cases[0]); i++) {
    check(lang_ir_profile_parse_text(bad_cases[i], strlen(bad_cases[i]),
                                     "bad.prof", &prof, err,
                                     sizeof(err)) != 0 &&
              prof == NULL && err[0] != '\0',
          "malformed IR profile is rejected with a diagnostic message");
    lang_ir_profile_free(prof);
    prof = NULL;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  check(lang_ir_profile_parse_file("/nonexistent/ir-profile.prof", &prof,
                                   &issues) != 0 &&
            prof == NULL && issues.count == 1u &&
            strcmp(issues.items[0].code, "E0372") == 0,
        "missing IR profile file reports E0372");
  lang_ir_issues_free(&issues);
}

static void test_profile_layout_guided(void) {
  const char *src =
      "fn f(n: i32, cold: bool) -> i32 {\n"
      "  defer { print_i32(9); print_nl(); }\n"
      "  i32 s = 0;\n"
      "  if cold {\n"
      "    print_i32(111); print_nl();\n"
      "    s = n / 0;\n"
      "  } else {\n"
      "    s = n + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(f(5, false)); print_nl();\n"
      "  print_i32(f(5, true)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *base = NULL;
  LangIrModule *guided = NULL;
  LangIrModule *again = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &base, &issues) == 0 && base != NULL,
        "profile layout fixture base lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &guided, &issues) == 0 && guided != NULL,
        "profile layout fixture guided lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &again, &issues) == 0 && again != NULL,
        "profile layout fixture repeat lowers");
  lang_ir_issues_free(&issues);
  if (base == NULL || guided == NULL || again == NULL) {
    lang_ir_module_free(base);
    lang_ir_module_free(guided);
    lang_ir_module_free(again);
    return;
  }
  LangIrOptimizeStats bst;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(base, 2, &issues, &bst) == 0 &&
            issues.count == 0,
        "profile layout baseline optimizes");
  lang_ir_issues_free(&issues);
  check(bst.pg_layout_functions == 0u && bst.pg_layout_blocks_reordered == 0u,
        "optimization without a profile leaves layout receipts untouched");
  /* Discover the else branch label from the optimized baseline IR. */
  uint32_t target_label = LANG_IR_NO_INDEX;
  const LangIrFunction *ffn = NULL;
  for (size_t fi = 0; fi < base->n_funcs; fi++) {
    if (base->funcs[fi].name != NULL &&
        strcmp(base->funcs[fi].name, "f") == 0) {
      ffn = &base->funcs[fi];
      for (size_t i = 0; i < ffn->n_instrs; i++) {
        if ((ffn->instrs[i].op == LIR_JZ ||
             ffn->instrs[i].op == LIR_JNZ) &&
            ffn->instrs[i].line == 4u) {
          target_label = ffn->instrs[i].a;
          break;
        }
      }
    }
  }
  check(target_label != LANG_IR_NO_INDEX,
        "profile fixture exposes a branch target label");
  char profile_text[512];
  (void)snprintf(profile_text, sizeof(profile_text),
                 "lore-ir-profile v1\nfunction f\nentry 1000\n"
                 "block %u 990\nend\n",
                 (unsigned)target_label);
  LangIrProfile *prof = NULL;
  char err[128];
  check(lang_ir_profile_parse_text(profile_text, strlen(profile_text),
                                   "fixture.prof", &prof, err,
                                   sizeof(err)) == 0 && prof != NULL,
        "fixture profile text parses");
  if (prof == NULL) {
    lang_ir_module_free(base);
    lang_ir_module_free(guided);
    lang_ir_module_free(again);
    return;
  }
  LangIrOptimizeStats gst;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_profile(guided, 2, prof, &issues, &gst) == 0 &&
            issues.count == 0,
        "profile-guided optimization succeeds");
  lang_ir_issues_free(&issues);
  check(gst.pg_layout_functions >= 1u &&
            gst.pg_layout_blocks_reordered >= 1u &&
            gst.pg_layout_profile_blocks >= 2u &&
            gst.pg_layout_branch_weights >= 1u &&
            gst.pg_layout_hot_blocks >= 1u &&
            gst.pg_layout_jumps_added + gst.pg_layout_branches_inverted >=
                1u,
        "profile-guided layout reports hot/cold and fallthrough receipts");
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(guided, &issues) == 0 && issues.count == 0,
        "profile-guided layout preserves IR verifier validity");
  lang_ir_issues_free(&issues);
  LangIrOptimizeStats again_st;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_profile(again, 2, prof, &issues, &again_st) ==
            0 && issues.count == 0,
        "profile-guided layout repeat succeeds");
  lang_ir_issues_free(&issues);
  check(again_st.pg_layout_functions == gst.pg_layout_functions &&
            again_st.pg_layout_blocks_reordered ==
                gst.pg_layout_blocks_reordered &&
            again_st.pg_layout_jumps_added == gst.pg_layout_jumps_added &&
            again_st.pg_layout_branches_inverted ==
                gst.pg_layout_branches_inverted &&
            again_st.pg_layout_branch_weights == gst.pg_layout_branch_weights,
        "profile-guided layout stats are deterministic across runs");
  size_t glen = 0, alen = 0;
  char *gir = emit_ir_to_string(guided, &glen);
  char *air = emit_ir_to_string(again, &alen);
  check(gir != NULL && air != NULL && glen == alen &&
            memcmp(gir, air, glen) == 0,
        "profile-guided layout IR is deterministic across runs");
  free(gir);
  free(air);
  LangIrOptimizeStats idem;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_profile(guided, 2, prof, &issues, &idem) ==
            0 && issues.count == 0,
        "profile-guided layout re-optimizes cleanly");
  lang_ir_issues_free(&issues);
  check(idem.pg_layout_functions == 0u && idem.pg_layout_blocks_reordered == 0u &&
            idem.pg_layout_jumps_added == 0u &&
            idem.pg_layout_branches_inverted == 0u,
        "profile-guided layout is idempotent");
  /* A profile mismatch fails closed with E0372 and does not silently skip. */
  LangIrProfile *badprof = NULL;
  const char *bad_label_prof =
      "lore-ir-profile v1\nfunction f\nblock 999999 1\nend\n";
  check(lang_ir_profile_parse_text(bad_label_prof,
                                   strlen(bad_label_prof), "bad.prof",
                                   &badprof, err, sizeof(err)) == 0 &&
            badprof != NULL,
        "unknown-label profile parses structurally");
  LangIrModule *badmin = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &badmin, &issues) == 0 && badmin != NULL,
        "unknown-label fixture lowers");
  lang_ir_issues_free(&issues);
  if (badprof != NULL && badmin != NULL) {
    LangIrOptimizeStats bst2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_profile(badmin, 2, badprof, &issues,
                                          &bst2) != 0 &&
              issues.count >= 1u &&
              strcmp(issues.items[0].code, "E0372") == 0,
          "profile unknown block label fails closed with E0372");
    lang_ir_issues_free(&issues);
    LangIrOptimizeStats zst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_profile(badmin, 0, badprof, &issues,
                                          &zst) != 0 &&
              issues.count >= 1u &&
              strcmp(issues.items[0].code, "E0372") == 0,
          "profile layout at -O0 fails closed with E0372");
    lang_ir_issues_free(&issues);
  }
  lang_ir_profile_free(badprof);
  lang_ir_module_free(badmin);
  lang_ir_profile_free(prof);
#if defined(__linux__) && defined(__x86_64__)
  {
    char *out_a = NULL, *out_b = NULL;
    size_t len_a = 0, len_b = 0;
    int exit_a = -1, exit_b = -1;
    int rca = emit_and_run_module(base, &out_a, &len_a, &exit_a);
    int rcb = emit_and_run_module(guided, &out_b, &len_b, &exit_b);
    check(rca == 0 && rcb == 0 && exit_a == exit_b &&
              parity_outputs_match(out_a, len_a, out_b, len_b, exit_a,
                                   exit_b),
          "profile-guided layout preserves stdout/trap/defer behavior");
    free(out_a);
    free(out_b);
  }
#endif
  lang_ir_module_free(base);
  lang_ir_module_free(guided);
  lang_ir_module_free(again);
}

static void test_profile_merge_and_instrument(void) {
  const char *p1 = "lore-ir-profile v1\n"
                   "function f\nentry 10\nblock 3 4\nend\n"
                   "function a\nentry 7\nend\n";
  const char *p2 = "lore-ir-profile v1\n"
                   "function f\nentry 20\nblock 3 5\nblock 1 2\nend\n";
  char err[256];
  LangIrProfile *pa = NULL, *pb = NULL, *merged = NULL;
  check(lang_ir_profile_parse_text(p1, strlen(p1), "p1", &pa, err,
                                   sizeof(err)) == 0 && pa != NULL,
        "profile merge input A parses");
  check(lang_ir_profile_parse_text(p2, strlen(p2), "p2", &pb, err,
                                   sizeof(err)) == 0 && pb != NULL,
        "profile merge input B parses");
  const LangIrProfile *inputs[2] = {pa, pb};
  check(lang_ir_profile_merge(inputs, 2u, &merged, err, sizeof(err)) == 0 &&
            merged != NULL && merged->n_funcs == 2u,
        "profile merge succeeds and unions functions");
  if (merged != NULL && merged->n_funcs == 2u) {
    check(strcmp(merged->funcs[0].name, "a") == 0 &&
              strcmp(merged->funcs[1].name, "f") == 0,
          "profile merge sorts functions by name");
    check(merged->funcs[0].has_entry &&
              merged->funcs[0].entry_count == 7u,
          "profile merge preserves single-run function counts");
    check(merged->funcs[1].entry_count == 30u &&
              merged->funcs[1].n_blocks == 2u &&
              merged->funcs[1].blocks[0].label == 1u &&
              merged->funcs[1].blocks[0].count == 2u &&
              merged->funcs[1].blocks[1].label == 3u &&
              merged->funcs[1].blocks[1].count == 9u,
          "profile merge sums counts and sorts blocks by label");
    char *text = NULL;
    size_t tlen = 0;
    FILE *mf = open_memstream(&text, &tlen);
    check(mf != NULL && lang_ir_profile_emit_text(merged, mf) == 0 &&
              fclose(mf) == 0,
          "merged profile emits canonical text");
    const char *expected =
        "lore-ir-profile v1\n"
        "function a\nentry 7\nend\n"
        "function f\nentry 30\nblock 1 2\nblock 3 9\nend\n";
    check(text != NULL && tlen == strlen(expected) &&
              memcmp(text, expected, tlen) == 0,
          "merged profile canonical text is exact");
    free(text);
  }
  lang_ir_profile_free(merged);
  merged = NULL;
  const char *pmax = "lore-ir-profile v1\nfunction f\nentry "
                     "18446744073709551615\nend\n";
  const char *pone = "lore-ir-profile v1\nfunction f\nentry 1\nend\n";
  LangIrProfile *pma = NULL, *pmo = NULL;
  check(lang_ir_profile_parse_text(pmax, strlen(pmax), "max", &pma, err,
                                   sizeof(err)) == 0 && pma != NULL &&
            lang_ir_profile_parse_text(pone, strlen(pone), "one", &pmo, err,
                                       sizeof(err)) == 0 && pmo != NULL,
        "profile overflow inputs parse");
  const LangIrProfile *ov_in[2] = {pma, pmo};
  err[0] = '\0';
  check(lang_ir_profile_merge(ov_in, 2u, &merged, err, sizeof(err)) != 0 &&
            merged == NULL && strstr(err, "overflow") != NULL,
        "profile merge counter overflow fails closed");
  check(lang_ir_profile_merge(NULL, 0u, &merged, err, sizeof(err)) != 0 &&
            merged == NULL,
        "profile merge rejects empty input list");
  lang_ir_profile_free(pma);
  lang_ir_profile_free(pmo);
  lang_ir_profile_free(pa);
  lang_ir_profile_free(pb);

  const char *src =
      "fn f(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 s = 0;\n"
      "  while i < n {\n"
      "    if i % 2 == 0 { s = s + i; } else { s = s - i; }\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(f(4)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *mod = NULL;
  check(parse_check_lower(src, &mod, &issues) == 0 && mod != NULL,
        "profile instrumentation fixture lowers");
  lang_ir_issues_free(&issues);
  if (mod != NULL) {
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(mod, 2, &issues, NULL) == 0,
          "profile instrumentation fixture optimizes");
    lang_ir_issues_free(&issues);
    size_t globals_before = mod->n_globals;
    size_t funcs_before = mod->n_funcs;
    lang_ir_issues_init(&issues);
    check(lang_ir_instrument_profile(mod, "/tmp/lang-profile-test.prof",
                                     &issues) == 0 &&
              issues.count == 0,
          "IR profile instrumentation succeeds");
    lang_ir_issues_free(&issues);
    check(mod->n_globals >= globals_before + 6u &&
              mod->n_funcs == funcs_before + 2u,
          "profile instrumentation adds counters, helper and wrapper");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(mod, &issues) == 0 && issues.count == 0,
          "instrumented IR verifies");
    lang_ir_issues_free(&issues);
    int has_main = 0, has_orig = 0, has_helper = 0;
    for (size_t fi = 0; fi < mod->n_funcs; fi++) {
      const char *nm = mod->funcs[fi].name;
      if (nm == NULL) {
        continue;
      }
      if (strcmp(nm, "main") == 0) {
        has_main++;
      } else if (strncmp(nm, "__lang_profile_orig_main", 24u) == 0) {
        has_orig++;
      } else if (strncmp(nm, "__lang_profile_u64_str", 23u) == 0) {
        has_helper++;
      }
    }
    check(has_main == 1 && has_orig == 1 && has_helper == 1,
          "profile instrumentation renames main and adds deterministic "
          "helpers");
    lang_ir_issues_init(&issues);
    check(lang_ir_instrument_profile(mod, "", &issues) != 0 &&
              issues.count == 1u &&
              strcmp(issues.items[0].code, "E0372") == 0,
          "profile instrumentation rejects an empty output path with E0372");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(mod);
  }
}

static void test_profile_edge_call_merge(void) {
  const char *p1 = "lore-ir-profile v1\n"
                   "function f\nentry 10\nedge 2 3 4\nedge 2 1 1\n"
                   "call g 2\ncall h 5\nend\n";
  const char *p2 = "lore-ir-profile v1\n"
                   "function f\nentry 20\nedge 2 3 6\ncall g 3\nend\n";
  char err[256];
  LangIrProfile *pa = NULL, *pb = NULL, *merged = NULL;
  check(lang_ir_profile_parse_text(p1, strlen(p1), "p1", &pa, err,
                                   sizeof(err)) == 0 &&
            lang_ir_profile_parse_text(p2, strlen(p2), "p2", &pb, err,
                                       sizeof(err)) == 0,
        "edge/call merge inputs parse");
  const LangIrProfile *inputs[2] = {pa, pb};
  check(lang_ir_profile_merge(inputs, 2u, &merged, err, sizeof(err)) == 0 &&
            merged != NULL && merged->n_funcs == 1u &&
            merged->funcs[0].n_edges == 2u &&
            merged->funcs[0].edges[0].from == 2u &&
            merged->funcs[0].edges[0].to == 1u &&
            merged->funcs[0].edges[0].count == 1u &&
            merged->funcs[0].edges[1].to == 3u &&
            merged->funcs[0].edges[1].count == 10u &&
            merged->funcs[0].n_calls == 2u &&
            strcmp(merged->funcs[0].calls[0].callee, "g") == 0 &&
            merged->funcs[0].calls[0].count == 5u &&
            strcmp(merged->funcs[0].calls[1].callee, "h") == 0 &&
            merged->funcs[0].calls[1].count == 5u,
        "profile merge sums and sorts edge and call records");
  if (merged != NULL) {
    char *text = NULL;
    size_t tlen = 0;
    FILE *mf = open_memstream(&text, &tlen);
    check(mf != NULL && lang_ir_profile_emit_text(merged, mf) == 0 &&
              fclose(mf) == 0,
          "edge/call merged profile emits canonical text");
    const char *expected =
        "lore-ir-profile v1\n"
        "function f\nentry 30\nedge 2 1 1\nedge 2 3 10\n"
        "call g 5\ncall h 5\nend\n";
    check(text != NULL && tlen == strlen(expected) &&
              memcmp(text, expected, tlen) == 0,
          "merged edge/call canonical text is exact");
    free(text);
  }
  lang_ir_profile_free(merged);
  merged = NULL;
  const char *emax = "lore-ir-profile v1\nfunction f\n"
                     "edge 1 2 18446744073709551615\nend\n";
  const char *cmax = "lore-ir-profile v1\nfunction f\n"
                     "call g 18446744073709551615\nend\n";
  const char *one = "lore-ir-profile v1\nfunction f\n"
                    "edge 1 2 1\ncall g 1\nend\n";
  LangIrProfile *pe = NULL, *pc = NULL, *po = NULL;
  check(lang_ir_profile_parse_text(emax, strlen(emax), "emax", &pe, err,
                                   sizeof(err)) == 0 &&
            lang_ir_profile_parse_text(cmax, strlen(cmax), "cmax", &pc, err,
                                       sizeof(err)) == 0 &&
            lang_ir_profile_parse_text(one, strlen(one), "one", &po, err,
                                       sizeof(err)) == 0,
        "edge/call overflow inputs parse");
  const LangIrProfile *ov_edge[2] = {pe, po};
  const LangIrProfile *ov_call[2] = {pc, po};
  err[0] = '\0';
  check(lang_ir_profile_merge(ov_edge, 2u, &merged, err, sizeof(err)) != 0 &&
            merged == NULL && strstr(err, "edge") != NULL &&
            strstr(err, "overflow") != NULL,
        "profile merge edge counter overflow fails closed");
  err[0] = '\0';
  check(lang_ir_profile_merge(ov_call, 2u, &merged, err, sizeof(err)) != 0 &&
            merged == NULL && strstr(err, "call") != NULL &&
            strstr(err, "overflow") != NULL,
        "profile merge call counter overflow fails closed");
  lang_ir_profile_free(pe);
  lang_ir_profile_free(pc);
  lang_ir_profile_free(po);
  lang_ir_profile_free(pa);
  lang_ir_profile_free(pb);
}

static void test_profile_edges_layout_and_function_order(void) {
  const char *src =
      "fn cold(n: i32) -> i32 {\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < n {\n"
      "    s = s + i * 3 + (i ^ 5) * 7;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s + 1;\n"
      "}\n"
      "fn hot(n: i32) -> i32 {\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < n {\n"
      "    s = s + i * 5 + (i ^ 9) * 11;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s + 2;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(cold(5)); print_nl();\n"
      "  print_i32(hot(5)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *base = NULL;
  LangIrModule *guided = NULL;
  LangIrModule *again = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &base, &issues) == 0 && base != NULL,
        "function-order fixture base lowers");
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &guided, &issues) == 0 && guided != NULL &&
            parse_check_lower(src, &again, &issues) == 0 && again != NULL,
        "function-order fixture guided modules lower");
  lang_ir_issues_free(&issues);
  if (base == NULL || guided == NULL || again == NULL) {
    lang_ir_module_free(base);
    lang_ir_module_free(guided);
    lang_ir_module_free(again);
    return;
  }
  LangIrOptimizeStats bst;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_stats(base, 2, &issues, &bst) == 0 &&
            issues.count == 0,
        "function-order baseline optimizes");
  lang_ir_issues_free(&issues);
  const char *base_order[3] = {NULL, NULL, NULL};
  for (size_t i = 0; i < base->n_funcs && i < 3u; i++) {
    base_order[i] = base->funcs[i].name;
  }
  check(base->n_funcs == 3u && base_order[0] != NULL &&
            strcmp(base_order[0], "cold") == 0 &&
            strcmp(base_order[1], "hot") == 0,
        "function-order fixture preserves source order without profile");
  /* Call counts also seed weights when entry is absent. */
  const char *prof_text =
      "lore-ir-profile v1\n"
      "function cold\nentry 1\nend\n"
      "function hot\nentry 100\nend\n"
      "function main\nentry 1\ncall cold 1\ncall hot 1\nend\n";
  LangIrProfile *prof = NULL;
  char err[256];
  check(lang_ir_profile_parse_text(prof_text, strlen(prof_text), "fn.prof",
                                   &prof, err, sizeof(err)) == 0 &&
            prof != NULL,
        "function-order profile parses");
  LangIrOptimizeStats gst;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_profile(guided, 2, prof, &issues, &gst) == 0 &&
            issues.count == 0,
        "profile function and block layout succeeds");
  lang_ir_issues_free(&issues);
  check(guided->n_funcs == 3u && guided->funcs[0].name != NULL &&
            strcmp(guided->funcs[0].name, "hot") == 0 &&
            gst.pg_layout_function_reorders >= 1u &&
            gst.pg_layout_profile_calls == 2u,
        "profile reorders hot function first and reports function receipts");
  lang_ir_issues_init(&issues);
  check(lang_ir_verify_module(guided, &issues) == 0 && issues.count == 0,
        "profile function reorder preserves IR verifier validity");
  lang_ir_issues_free(&issues);
  /* Determinism across fresh modules. */
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_profile(again, 2, prof, &issues, &gst) == 0 &&
            issues.count == 0,
        "function-order repeat guided optimize succeeds");
  lang_ir_issues_free(&issues);
  size_t la = 0, lb = 0;
  char *ia = emit_ir_to_string(guided, &la);
  char *ib = emit_ir_to_string(again, &lb);
  check(ia != NULL && ib != NULL && la == lb &&
            memcmp(ia, ib, la) == 0,
        "profile function reorder IR is deterministic");
  free(ia);
  free(ib);
  LangIrOptimizeStats idem;
  lang_ir_issues_init(&issues);
  check(lang_ir_optimize_module_profile(guided, 2, prof, &issues, &idem) == 0 &&
            issues.count == 0,
        "profile function reorder re-optimizes cleanly");
  lang_ir_issues_free(&issues);
  check(idem.pg_layout_function_reorders == 0u &&
            idem.pg_layout_functions == 0u &&
            idem.pg_layout_blocks_reordered == 0u,
        "profile function and block layout is idempotent");
  /* A second profile module with edge weights can change fallthrough layout
   * deterministically even when block counts are identical. */
  const char *branch_src =
      "fn f(n: i32, hot: bool) -> i32 {\n"
      "  defer { print_i32(9); print_nl(); }\n"
      "  i32 s = 0;\n"
      "  if hot { s = n + 1; } else { print_i32(111); print_nl(); "
      "s = n + 2; }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(f(5, true)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrModule *bbase = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(branch_src, &bbase, &issues) == 0 &&
            bbase != NULL,
        "edge-layout fixture lowers");
  lang_ir_issues_free(&issues);
  if (bbase != NULL) {
    LangIrOptimizeStats bbst;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(bbase, 2, &issues, &bbst) == 0 &&
              issues.count == 0,
          "edge-layout baseline optimizes");
    lang_ir_issues_free(&issues);
    const LangIrFunction *ffn = NULL;
    for (size_t fi = 0; fi < bbase->n_funcs; fi++) {
      if (bbase->funcs[fi].name != NULL &&
          strcmp(bbase->funcs[fi].name, "f") == 0) {
        ffn = &bbase->funcs[fi];
      }
    }
    uint32_t target = LANG_IR_NO_INDEX;
    uint32_t branch_pos = 0;
    if (ffn != NULL) {
      for (size_t ii = 0; ii < ffn->n_instrs; ii++) {
        if ((ffn->instrs[ii].op == LIR_JZ ||
             ffn->instrs[ii].op == LIR_JNZ) &&
            ffn->instrs[ii].line == 4u) {
          target = ffn->instrs[ii].a;
          branch_pos = (uint32_t)ii;
          break;
        }
      }
    }
    check(ffn != NULL && target != LANG_IR_NO_INDEX &&
              branch_pos < ffn->n_instrs,
          "edge-layout fixture exposes branch target");
    if (ffn != NULL && target != LANG_IR_NO_INDEX) {
      uint32_t source = ffn->n_labels;
      uint32_t fallthrough = ffn->n_labels + 1u;
      char edge_prof[512];
      (void)snprintf(edge_prof, sizeof(edge_prof),
                     "lore-ir-profile v1\nfunction f\nentry 100\n"
                     "block %u 50\nblock %u 50\n"
                     "edge %u %u 90\nedge %u %u 10\nend\n",
                     (unsigned)target, (unsigned)fallthrough,
                     (unsigned)source, (unsigned)target,
                     (unsigned)source, (unsigned)fallthrough);
      LangIrProfile *ep = NULL;
      check(lang_ir_profile_parse_text(edge_prof, strlen(edge_prof),
                                       "edge.prof", &ep, err,
                                       sizeof(err)) == 0 &&
                ep != NULL,
            "edge-weighted profile parses");
      LangIrModule *eguided = NULL;
      lang_ir_issues_init(&issues);
      check(parse_check_lower(branch_src, &eguided, &issues) == 0 &&
                eguided != NULL,
            "edge-layout guided fixture lowers");
      lang_ir_issues_free(&issues);
      /* Discover the fallthrough block label from the predicted assignment;
       * if the optimizer made the entry branch block labeled instead, use
       * the branch's containing block label by scanning backwards. */
      if (eguided != NULL) {
        LangIrFunction *efn = NULL;
        for (size_t fi = 0; fi < eguided->n_funcs; fi++) {
          if (eguided->funcs[fi].name != NULL &&
              strcmp(eguided->funcs[fi].name, "f") == 0) {
            efn = &eguided->funcs[fi];
          }
        }
        uint32_t epos = branch_pos;
        uint32_t src_label = LANG_IR_NO_INDEX;
        if (efn != NULL) {
          for (size_t j = epos; j > 0u; j--) {
            if (efn->instrs[j - 1u].op == LIR_LABEL) {
              src_label = efn->instrs[j - 1u].a;
              break;
            }
          }
          if (src_label == LANG_IR_NO_INDEX) {
            src_label = efn->n_labels;
          }
          uint32_t fall_label = LANG_IR_NO_INDEX;
          if (epos + 1u < efn->n_instrs &&
              efn->instrs[epos + 1u].op == LIR_LABEL) {
            fall_label = efn->instrs[epos + 1u].a;
          } else if (src_label != LANG_IR_NO_INDEX) {
            /* Entry block was freshly labeled; the fallthrough block receives
             * the next deterministic fresh label. */
            fall_label = efn->n_labels + 1u;
          }
          (void)snprintf(edge_prof, sizeof(edge_prof),
                         "lore-ir-profile v1\nfunction f\nentry 100\n"
                         "edge %u %u 90\nedge %u %u 10\nend\n",
                         (unsigned)src_label, (unsigned)target,
                         (unsigned)src_label, (unsigned)fall_label);
          lang_ir_profile_free(ep);
          ep = NULL;
          check(lang_ir_profile_parse_text(edge_prof, strlen(edge_prof),
                                           "edge.prof", &ep, err,
                                           sizeof(err)) == 0 &&
                    ep != NULL,
                "resolved edge-weighted profile parses");
        }
        if (ep != NULL) {
          LangIrOptimizeStats est;
          lang_ir_issues_init(&issues);
          check(lang_ir_optimize_module_profile(eguided, 2, ep, &issues,
                                                &est) == 0 &&
                    issues.count == 0,
                "edge-weighted profile layout succeeds");
          lang_ir_issues_free(&issues);
          check(est.pg_layout_profile_edges == 2u &&
                    est.pg_layout_branch_weights >= 1u,
                "edge-weighted profile reports edge layout receipts");
          lang_ir_issues_init(&issues);
          check(lang_ir_verify_module(eguided, &issues) == 0 &&
                    issues.count == 0,
                "edge-weighted profile layout preserves verifier validity");
          lang_ir_issues_free(&issues);
        }
        lang_ir_profile_free(ep);
        lang_ir_module_free(eguided);
      }
    }
  }
  /* Malformed/unknown edges, non-CFG edges and unknown call targets fail
   * closed with E0372. */
  const char *bad_edge =
      "lore-ir-profile v1\nfunction hot\nentry 1\n"
      "edge 999999 999998 1\nend\n";
  LangIrProfile *bep = NULL;
  check(lang_ir_profile_parse_text(bad_edge, strlen(bad_edge), "bad",
                                   &bep, err, sizeof(err)) == 0 &&
            bep != NULL,
        "unknown-edge profile parses structurally");
  const char *bad_call =
      "lore-ir-profile v1\nfunction hot\nentry 1\ncall nope 1\nend\n";
  LangIrProfile *bcp = NULL;
  check(lang_ir_profile_parse_text(bad_call, strlen(bad_call), "badc",
                                   &bcp, err, sizeof(err)) == 0 &&
            bcp != NULL,
        "unknown-call profile parses structurally");
  LangIrModule *badmod = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &badmod, &issues) == 0 && badmod != NULL,
        "bad-profile fixture lowers");
  lang_ir_issues_free(&issues);
  if (badmod != NULL && bep != NULL) {
    LangIrOptimizeStats bst2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_profile(badmod, 2, bep, &issues, &bst2) !=
              0 &&
              issues.count >= 1u &&
              strcmp(issues.items[0].code, "E0372") == 0,
          "profile unknown edge fails closed with E0372");
    lang_ir_issues_free(&issues);
  }
  if (badmod != NULL && bcp != NULL) {
    LangIrOptimizeStats bst2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_profile(badmod, 2, bcp, &issues, &bst2) !=
              0 &&
              issues.count >= 1u &&
              strcmp(issues.items[0].code, "E0372") == 0,
          "profile unknown call target fails closed with E0372");
    lang_ir_issues_free(&issues);
  }
  lang_ir_profile_free(bep);
  lang_ir_profile_free(bcp);
  lang_ir_module_free(badmod);
  lang_ir_profile_free(prof);
  lang_ir_module_free(base);
  lang_ir_module_free(guided);
  lang_ir_module_free(again);

}

static void test_optimizer_multiply_derived_iv(void) {
  const char *src =
      "fn derived_cond(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 j = i * 2;\n"
      "  i32 s = 0;\n"
      "  while j < n {\n"
      "    s = s + i + j * 3;\n"
      "    i = i + 1;\n"
      "    j = i * 2;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn derived_body(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 j = i * 2;\n"
      "  i32 s = 0;\n"
      "  while i < n {\n"
      "    s = s + j * 3;\n"
      "    i = i + 1;\n"
      "    j = i * 2;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(derived_cond(10)); print_nl();\n"
      "  print_i32(derived_body(4)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  const char *trap_src =
      "fn derived_ovf(n: i32) -> i32 {\n"
      "  i32 i = 0;\n"
      "  i32 j = i * 2;\n"
      "  i32 s = 0;\n"
      "  while j < n {\n"
      "    s = s + j * 3;\n"
      "    i = i + 1;\n"
      "    j = i * 2;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  print_i32(1); print_nl();\n"
      "  print_i32(derived_ovf(1500000000)); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *irm = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "multiply-derived IV fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm != NULL) {
    LangIrOptimizeStats st1, st2;
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(irm, 2, &issues, &st1) == 0 &&
              issues.count == 0,
          "multiply-derived IV fixture optimizes");
    lang_ir_issues_free(&issues);
    check(st1.affine_multiply_derived_ivs >= 2u &&
              st1.affine_strength_reductions >= 2u &&
              st1.affine_derived_reductions >= 1u &&
              st1.affine_peeled_loops >= 2u,
          "multiply-derived IV condition/body reduction reported");
    lang_ir_issues_init(&issues);
    check(lang_ir_verify_module(irm, &issues) == 0 && issues.count == 0,
          "multiply-derived IV IR verifies");
    lang_ir_issues_free(&issues);
    lang_ir_issues_init(&issues);
    check(lang_ir_optimize_module_stats(irm, 2, &issues, &st2) == 0 &&
              issues.count == 0 && st2.affine_strength_reductions == 0u &&
              st2.affine_multiply_derived_ivs == 0u,
          "multiply-derived IV transformation is idempotent");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
  }
#if defined(__linux__) && defined(__x86_64__)
  check_optimizer_execution_parity(src, 0, "70\n36\n");
  check_optimizer_execution_parity(trap_src, 101, "1\n");
#endif
}

#if defined(__linux__) && defined(__x86_64__)
static void test_vector_avx2_dispatch_unit(void) {
  const char *src =
      "fn main() -> i32 {\n"
      "  i32[16] a = [1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16];\n"
      "  i32[16] b = [2,4,3,5,6,7,8,9,10,11,12,13,14,15,16,17];\n"
      "  bool[16] c = [false,false,false,false,false,false,false,false,"
      "false,false,false,false,false,false,false,false];\n"
      "  i32 i = 0;\n"
      "  while i < 16 { c[i] = a[i] < b[i]; i = i + 1; }\n"
      "  if c[0] { return 0; }\n"
      "  return 1;\n"
      "}\n";
  LangIrIssueList issues;
  LangIrModule *irm = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "vector avx2 fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  char saved[32];
  const char *old = getenv("LANG_X64_VECTOR_ISA");
  int had_old = old != NULL && strlen(old) < sizeof(saved);
  if (had_old) {
    memcpy(saved, old, strlen(old) + 1u);
  }
  DirectX64SizeStats st_sse;
  memset(&st_sse, 0, sizeof(st_sse));
  setenv("LANG_X64_VECTOR_ISA", "sse2", 1);
  uint8_t *buf = NULL;
  size_t len = 0;
  lang_ir_issues_init(&issues);
  int rc = direct_x64_emit_executable_stats(irm, &buf, &len, &issues,
                                            &st_sse);
  check(rc == 0 && issues.count == 0, "vector avx2 forced sse2 emits");
  check(st_sse.loops_vectorized == 0 && st_sse.vector_avx2_loops == 0,
        "forced sse2 keeps compare loop scalar");
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);

  DirectX64SizeStats st_avx;
  memset(&st_avx, 0, sizeof(st_avx));
  setenv("LANG_X64_VECTOR_ISA", "avx2", 1);
  buf = NULL;
  len = 0;
  lang_ir_issues_init(&issues);
  rc = direct_x64_emit_executable_stats(irm, &buf, &len, &issues, &st_avx);
  int host_avx2 = rc == 0;
  if (host_avx2) {
    check(st_avx.loops_vectorized == 1 && st_avx.vector_avx2_loops == 1 &&
              st_avx.vector_avx2_packed_elements == 16 &&
              st_avx.vector_tail_elements == 0,
          "forced avx2 compare receipts");
  } else {
    check(issues.count > 0 && strcmp(issues.items[0].code, "E0000") == 0,
          "unsupported forced avx2 fails with E0000");
  }
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);

  DirectX64SizeStats st_auto;
  memset(&st_auto, 0, sizeof(st_auto));
  setenv("LANG_X64_VECTOR_ISA", "auto", 1);
  buf = NULL;
  len = 0;
  lang_ir_issues_init(&issues);
  rc = direct_x64_emit_executable_stats(irm, &buf, &len, &issues, &st_auto);
  check(rc == 0 && issues.count == 0, "auto vector dispatch emits");
  check(st_auto.loops_vectorized == (host_avx2 ? 1u : 0u) &&
            st_auto.vector_avx2_loops == (host_avx2 ? 1u : 0u),
        "auto dispatch matches detected host ISA");
  if (host_avx2) {
    check(st_auto.vector_avx2_packed_elements ==
              st_avx.vector_avx2_packed_elements &&
              st_auto.vector_avx2_loop_bytes ==
              st_avx.vector_avx2_loop_bytes,
          "auto and forced avx2 receipts agree");
  }
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);

  DirectX64SizeStats st_bad;
  memset(&st_bad, 0, sizeof(st_bad));
  setenv("LANG_X64_VECTOR_ISA", "bogus", 1);
  buf = NULL;
  len = 0;
  lang_ir_issues_init(&issues);
  rc = direct_x64_emit_executable_stats(irm, &buf, &len, &issues, &st_bad);
  check(rc != 0 && issues.count > 0 &&
            strcmp(issues.items[0].code, "E0000") == 0,
        "invalid vector ISA selector fails with E0000");
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);

  if (had_old) {
    setenv("LANG_X64_VECTOR_ISA", saved, 1);
  } else {
    unsetenv("LANG_X64_VECTOR_ISA");
  }
  lang_ir_module_free(irm);

  /* Packed integer min/max reductions: AVX2-only with scalar fallback. */
  const char *red_src =
      "fn main() -> i32 {\n"
      "  i32[17] a = [3,1,4,-1,5,9,2,6,5,3,5,8,9,7,9,3,-7];\n"
      "  i32 mn = 100;\n"
      "  i32 i = 0;\n"
      "  while i < 17 { if a[i] < mn { mn = a[i]; } i = i + 1; }\n"
      "  i32 mx = -100;\n"
      "  i32 j = 0;\n"
      "  while j < 17 { if a[j] > mx { mx = a[j]; } j = j + 1; }\n"
      "  print_i32(mn + mx); print_nl();\n"
      "  return 0;\n"
      "}\n";
  LangIrModule *red_ir = NULL;
  lang_ir_issues_init(&issues);
  check(parse_check_lower(red_src, &red_ir, &issues) == 0 &&
            red_ir != NULL,
        "vector reduction fixture lowers");
  lang_ir_issues_free(&issues);
  if (red_ir != NULL) {
    DirectX64SizeStats r_sse;
    memset(&r_sse, 0, sizeof(r_sse));
    setenv("LANG_X64_VECTOR_ISA", "sse2", 1);
    buf = NULL;
    len = 0;
    lang_ir_issues_init(&issues);
    int rrc = direct_x64_emit_executable_stats(red_ir, &buf, &len,
                                               &issues, &r_sse);
    check(rrc == 0 && issues.count == 0 &&
              r_sse.loops_vectorized == 0 &&
              r_sse.vector_reduction_loops == 0 &&
              r_sse.vector_reduction_elements == 0,
          "forced sse2 keeps reductions scalar");
    direct_x64_free(buf);
    lang_ir_issues_free(&issues);

    DirectX64SizeStats r_avx;
    memset(&r_avx, 0, sizeof(r_avx));
    setenv("LANG_X64_VECTOR_ISA", "avx2", 1);
    buf = NULL;
    len = 0;
    lang_ir_issues_init(&issues);
    rrc = direct_x64_emit_executable_stats(red_ir, &buf, &len, &issues,
                                           &r_avx);
    if (host_avx2) {
      check(rrc == 0 && issues.count == 0 &&
                r_avx.loops_vectorized == 2 &&
                r_avx.vector_avx2_loops == 2 &&
                r_avx.vector_reduction_loops == 2 &&
                r_avx.vector_reduction_elements == 34 &&
                r_avx.vector_packed_elements == 32 &&
                r_avx.vector_tail_elements == 2,
            "forced avx2 reduction receipts");
    } else {
      check(rrc != 0 && issues.count > 0 &&
                strcmp(issues.items[0].code, "E0000") == 0,
            "forced avx2 reductions fail closed without AVX2");
    }
    direct_x64_free(buf);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(red_ir);
  }
}
#endif

int main(void) {
  test_lower_and_verify();
  test_verifier_rejects_corruption();
  test_deterministic_dumps();
  test_struct_enum_strings_lower();
  test_compact_layout_reorder();
  test_compound_assignment_lowers();
  test_array_returns_lower();
  test_contracts_lower();
  test_drop_move_lowering();
  test_drop_aggregate_lowering();
  test_try_coalesce_drop_lower();
  test_traits_dispatch_lower();
  test_payload_string_patterns_lower();
  test_optimizer_passes();
  test_optimizer_scalar_replacement_stats();
  test_optimizer_scalar_replacement_nested_and_writes();
  test_optimizer_sra_dynamic_escape_fail_closed();
  test_optimizer_scalar_array_replacement();
  test_compact_layout_enum_packing();
  test_compact_layout_narrow_wide_niche();
  test_compact_layout_pinning_and_fail_closed();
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
  test_optimizer_cse_stats();
  test_optimizer_cse_commutative_and_global_loads();
  test_optimizer_self_tail_call_stats();
  test_optimizer_affine_and_nested_stats();
  test_optimizer_affine_peeled_nonliteral();
  test_optimizer_mutual_tail_calls();
  test_optimizer_affine_derived_symbolic();
  test_optimizer_affine_derived_chains();
  test_optimizer_multiply_derived_iv();
  test_profile_parse_errors();
  test_profile_layout_guided();
  test_profile_merge_and_instrument();
  test_profile_edge_call_merge();
  test_profile_edges_layout_and_function_order();
  test_optimizer_view_alias_conservative();
  test_lower_test_module();
  test_generics_lower();
  test_box_indirection_lower();
  test_ext_abi_checked_arithmetic();
#if defined(__linux__) && defined(__x86_64__)
  test_vector_avx2_dispatch_unit();
#endif
  printf("test_ir: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
