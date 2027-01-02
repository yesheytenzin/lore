/* Standalone unit tests for the Lang tree-walking VM.
 *
 * Build (from lang/):
 *   cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
 *      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
 *      -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
 *      -fno-common -Werror=implicit-function-declaration -Werror \
 *      tests/unit/test_vm.c src/vm/vm.c src/frontend/diag.c \
 *      src/frontend/lexer.c src/frontend/ast.c src/frontend/parser.c \
 *      src/frontend/sema.c src/frontend/frontend.c -o /tmp/vm_test
 *   /tmp/vm_test
 */
#include "vm/vm.h"
#include "frontend/frontend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_checks;
static int g_failures;

#define CHECK(cond)                                                           \
  do {                                                                        \
    g_checks++;                                                               \
    if (!(cond)) {                                                            \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
    }                                                                         \
  } while (0)

static FILE *g_err_tmp;
static int g_err_saved = -1;

static void err_capture_begin(void) {
  fflush(stderr);
  g_err_saved = dup(STDERR_FILENO);
  g_err_tmp = tmpfile();
  if (g_err_tmp != NULL) {
    (void)dup2(fileno(g_err_tmp), STDERR_FILENO);
  }
}

static char *err_capture_end(void) {
  fflush(stderr);
  if (g_err_saved >= 0) {
    (void)dup2(g_err_saved, STDERR_FILENO);
    close(g_err_saved);
    g_err_saved = -1;
  }
  char *buf = (char *)malloc(4096);
  if (buf == NULL) {
    return NULL;
  }
  buf[0] = '\0';
  if (g_err_tmp != NULL) {
    if (fseek(g_err_tmp, 0, SEEK_END) == 0) {
      long n = ftell(g_err_tmp);
      if (n > 0) {
        size_t want = (size_t)n;
        if (want > 4095u) {
          want = 4095u;
        }
        rewind(g_err_tmp);
        size_t got = fread(buf, 1, want, g_err_tmp);
        buf[got] = '\0';
      }
    }
    fclose(g_err_tmp);
    g_err_tmp = NULL;
  }
  return buf;
}

static int contains(const char *haystack, const char *needle) {
  return haystack != NULL && strstr(haystack, needle) != NULL;
}

static void run_case_ex(const char *label, const char *src, int want_status,
                        int want_exit, const char *want_out,
                        const char *want_err_substr) {
  err_capture_begin();
  int exit_code = -99;
  char *out = NULL;
  int status =
      lang_vm_run_source("test.lore", src, strlen(src), &exit_code, &out);
  char *err = err_capture_end();
  g_checks++;
  int ok = status == want_status && exit_code == want_exit &&
           (want_out == NULL ||
            (out != NULL && strcmp(out, want_out) == 0)) &&
           (want_err_substr == NULL || contains(err, want_err_substr));
  if (!ok) {
    g_failures++;
    fprintf(stderr,
            "FAIL %s: status=%d (want %d) exit=%d (want %d) out=\"%s\" "
            "(want \"%s\") err=\"%s\" (want substr \"%s\")\n",
            label, status, want_status, exit_code, want_exit,
            out != NULL ? out : "(null)",
            want_out != NULL ? want_out : "(any)", err != NULL ? err : "",
            want_err_substr != NULL ? want_err_substr : "(any)");
  }
  free(out);
  free(err);
}

static void run_ok(const char *label, const char *src, const char *want_out) {
  run_case_ex(label, src, 0, 0, want_out, NULL);
}

static void run_file_ok(const char *label, const char *path,
                        const char *want_out) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    g_failures++;
    fprintf(stderr, "FAIL %s: cannot open %s\n", label, path);
    return;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    g_failures++;
    return;
  }
  long n = ftell(f);
  if (n < 0) {
    fclose(f);
    g_failures++;
    return;
  }
  rewind(f);
  char *src = (char *)malloc((size_t)n + 1u);
  if (src == NULL) {
    fclose(f);
    g_failures++;
    return;
  }
  size_t got = fread(src, 1, (size_t)n, f);
  fclose(f);
  src[got] = '\0';
  run_case_ex(label, src, 0, 0, want_out, NULL);
  free(src);
}

static void run_trap(const char *label, const char *src, const char *code,
                     const char *loc) {
  run_case_ex(label, src, 101, 101, "", code);
  /* Also verify location separately (keeps helper simple). */
  err_capture_begin();
  int exit_code = 0;
  char *out = NULL;
  int status =
      lang_vm_run_source("test.lore", src, strlen(src), &exit_code, &out);
  char *err = err_capture_end();
  CHECK(status == 101);
  CHECK(exit_code == 101);
  g_checks++;
  if (!contains(err, loc)) {
    g_failures++;
    fprintf(stderr, "FAIL %s location: want \"%s\", got err=\"%s\"\n", label,
            loc, err != NULL ? err : "");
  }
  free(out);
  free(err);
}

static void test_parse_error(const char *label, const char *src) {
  run_case_ex(label, src, 1, 1, "", "error:");
}

static size_t find_test_item(const LangModule *mod, const char *name) {
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_TEST && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return i;
    }
  }
  return SIZE_MAX;
}

static void test_test_items(void) {
  const char *src =
      "test \"pass\" { assert(1 + 1 == 2); }\n"
      "test \"bool_true\" () -> bool { return true; }\n"
      "test \"bool_false\" () -> bool { return false; }\n"
      "test \"defaults\" (x: i32, b: bool) -> bool {\n"
      "  return x == 0 && !b;\n"
      "}\n"
      "test \"prints\" { print_str(\"hi\"); print_nl(); }\n"
      "test \"trap\" { i32[2] a = [1, 2]; print_i32(a[5]); }\n"
      "test \"assert_fail\" { assert(false); }\n";
  LangDiag diag;
  lang_diag_init(&diag);
  LangModule *mod = NULL;
  int pr = lang_parse_source("test.lore", src, strlen(src), &mod, &diag);
  CHECK(pr == 0 && mod != NULL);
  if (mod == NULL) {
    return;
  }
  struct {
    const char *name;
    int want_status;
    int want_bool_flag;
    int want_bool_value;
    const char *want_msg;
    const char *want_out;
    const char *want_trap;
  } cases[] = {
      {"pass", 0, 0, 0, NULL, "", ""},
      {"bool_true", 0, 1, 1, NULL, "", ""},
      {"bool_false", 1, 1, 0, "test returned false", "", ""},
      {"defaults", 0, 1, 1, NULL, "", ""},
      {"prints", 0, 0, 0, NULL, "hi\n", ""},
      {"trap", 101, 0, 0, NULL, "", "R0001"},
      {"assert_fail", 1, 0, 0, "assertion failed", "", ""},
  };
  for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
    size_t idx = find_test_item(mod, cases[c].name);
    CHECK(idx != SIZE_MAX);
    if (idx == SIZE_MAX) {
      continue;
    }
    LangVmTestOutcome out;
    int status = lang_vm_run_test_item(mod, "test.lore", src, strlen(src), idx,
                                       &out);
    CHECK(status == cases[c].want_status);
    CHECK(out.status == cases[c].want_status);
    CHECK(out.returned_bool == cases[c].want_bool_flag);
    if (cases[c].want_bool_flag) {
      CHECK(out.bool_value == cases[c].want_bool_value);
    }
    if (cases[c].want_msg != NULL) {
      CHECK(contains(out.message, cases[c].want_msg));
    }
    if (cases[c].want_out != NULL) {
      CHECK(out.stdout_text != NULL &&
            strcmp(out.stdout_text, cases[c].want_out) == 0);
    }
    if (cases[c].want_trap[0] != '\0') {
      CHECK(strcmp(out.trap_code, cases[c].want_trap) == 0);
    }
    free(out.stdout_text);
  }
  lang_module_free(mod);

  /* Unnamed tests get a deterministic synthesized name. */
  const char *unnamed = "test { assert(true); }\n";
  lang_diag_init(&diag);
  mod = NULL;
  pr = lang_parse_source("test.lore", unnamed, strlen(unnamed), &mod, &diag);
  CHECK(pr == 0 && mod != NULL);
  if (mod != NULL) {
    LangVmTestOutcome out;
    int status = lang_vm_run_test_item(mod, "test.lore", unnamed,
                                       strlen(unnamed), 0, &out);
    CHECK(status == 0);
    CHECK(out.status == 0);
    free(out.stdout_text);
    lang_module_free(mod);
  }
}

static void test_test_item_assertion_spans(void) {
  const char *src =
      "fn helper_assert() {\n"
      "  assert(false);\n"
      "}\n"
      "test \"caller\" {\n"
      "  helper_assert();\n"
      "}\n";
  LangDiag diag;
  lang_diag_init(&diag);
  LangModule *mod = NULL;
  int pr = lang_parse_source("test.lore", src, strlen(src), &mod, &diag);
  CHECK(pr == 0 && mod != NULL);
  if (mod == NULL) {
    return;
  }
  size_t idx = find_test_item(mod, "caller");
  CHECK(idx != SIZE_MAX);
  if (idx != SIZE_MAX) {
    LangVmTestOutcome out;
    int status = lang_vm_run_test_item(mod, "test.lore", src, strlen(src), idx,
                                       &out);
    CHECK(status == 1);
    CHECK(out.status == 1);
    CHECK(out.line == 5);
    CHECK(out.column == 3);
    CHECK(contains(out.message, "assertion failed"));
  }
  lang_module_free(mod);
}

int main(void) {
  /* Hello world and main exit status. */
  run_ok("hello",
         "fn main() -> i32 {\n"
         "  print_str(\"hello\");\n"
         "  print_nl();\n"
         "  return 0;\n"
         "}\n",
         "hello\n");
  run_ok("hello_void",
         "fn main() {\n"
         "  print_str(\"void main\");\n"
         "  print_nl();\n"
         "}\n",
         "void main\n");

  /* Arithmetic, unary, precedence, i64/u32/u64. */
  run_ok("arithmetic",
         "fn main() -> i32 {\n"
         "  i32 a = 2 + 3 * 4;\n"
         "  i32 b = (10 - 4) / 2;\n"
         "  i32 c = 17 % 5;\n"
         "  i32 d = -a + b * c;\n"
         "  i32 e = ~0;\n"
         "  print_i32(a); print_nl();\n"
         "  print_i32(b); print_nl();\n"
         "  print_i32(c); print_nl();\n"
         "  print_i32(d); print_nl();\n"
         "  print_i32(e); print_nl();\n"
         "  i64 big = 9000000000;\n"
         "  print_i64(big + 1); print_nl();\n"
         "  u32 u = 4000000000u32;\n"
         "  print_u32(u + 1u32); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "14\n3\n2\n-8\n-1\n9000000001\n4000000001\n");

  /* Compound assignments: locals, fields, arrays, floats, and traps. */
  run_ok("compound_assignment",
         "struct Pair { a: i32, b: i32 }\n"
         "fn main() -> i32 {\n"
         "  i32 x = 10;\n"
         "  x += 5; print_i32(x); print_nl();\n"
         "  x -= 3; print_i32(x); print_nl();\n"
         "  x *= 2; print_i32(x); print_nl();\n"
         "  x /= 6; print_i32(x); print_nl();\n"
         "  x %= 3; print_i32(x); print_nl();\n"
         "  Pair p = Pair(4, 7);\n"
         "  p.a *= 3; p.b -= 2;\n"
         "  print_i32(p.a); print_nl();\n"
         "  print_i32(p.b); print_nl();\n"
         "  i32[2] a = [1, 2];\n"
         "  a[1] += 7; print_i32(a[1]); print_nl();\n"
         "  f64 f = 1.5; f += 0.25; f *= 2.0;\n"
         "  print_bool(f == 3.5); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "15\n12\n24\n4\n1\n12\n5\n9\ntrue\n");
  /* Logical operators and short-circuit. */
  run_ok("logic",
         "fn main() -> i32 {\n"
         "  bool t = true;\n"
         "  bool f = false;\n"
         "  print_bool(t && !f); print_nl();\n"
         "  print_bool(f || t); print_nl();\n"
         "  print_bool(t && (10 / 2 == 5)); print_nl();\n"
         "  print_bool(f && (1 / 0 == 0)); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "true\ntrue\ntrue\nfalse\n");

  /* if/else if/else, while, for over array/str, break/continue. */
  run_ok("loops",
         "fn main() -> i32 {\n"
         "  i32 i = 0;\n"
         "  i32 sum = 0;\n"
         "  while i < 10 {\n"
         "    i = i + 1;\n"
         "    if i == 3 { continue; }\n"
         "    if i == 8 { break; }\n"
         "    sum = sum + i;\n"
         "  }\n"
         "  print_i32(sum); print_nl();\n"
         "  i32[3] a = [4, 5, 6];\n"
         "  i32 total = 0;\n"
         "  for x in a { total = total + x; }\n"
         "  print_i32(total); print_nl();\n"
         "  str s = \"abc\";\n"
         "  i32 count = 0;\n"
         "  for b in s { count = count + 1; print_u32(b); }\n"
         "  print_nl();\n"
         "  print_i32(count); print_nl();\n"
         "  i32 pick = 0;\n"
         "  if false { pick = 1; } else if true { pick = 2; } else { pick = 3; }\n"
         "  print_i32(pick); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "25\n15\n979899\n3\n2\n");

  /* Recursion and calls. */
  run_ok("fib",
         "fn fib(n: i32) -> i32 {\n"
         "  if n < 2 { return n; }\n"
         "  return fib(n - 1) + fib(n - 2);\n"
         "}\n"
         "fn add(a: i32, b: i32) -> i32 { return a + b; }\n"
         "fn main() -> i32 {\n"
         "  print_i32(fib(10)); print_nl();\n"
         "  print_i32(add(20, 22)); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "55\n42\n");

  /* Strings: concat, len, index, comparison. */
  run_ok("strings",
         "fn main() -> i32 {\n"
         "  str a = \"ab\";\n"
         "  str b = \"cd\";\n"
         "  str c = str_concat(a, b);\n"
         "  print_str(c); print_nl();\n"
         "  usize n = str_len(c);\n"
         "  print_u64(n); print_nl();\n"
         "  u8 ch = c[1];\n"
         "  print_i32(ch); print_nl();\n"
         "  print_bool(a == \"ab\"); print_nl();\n"
         "  print_bool(a != b); print_nl();\n"
         "  print_bool(a < b); print_nl();\n"
         "  print_bool(\"ab\" + \"cd\" == c); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "abcd\n4\n98\ntrue\ntrue\ntrue\ntrue\n");

  /* Interpolated strings (un-sema'd AST: formatted from runtime values). */
  run_ok("string_interpolation",
         "fn main() -> i32 {\n"
         "  str s = \"lore\";\n"
         "  i32 n = -7;\n"
         "  u64 big = 18446744073709551615u64;\n"
         "  print_str($\"{s}:{n}{{x}} {n + 1} {n < 0} {big}\"); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "lore:-7{x} -6 true 18446744073709551615\n");

  /* Format specifiers and f64 interpolation in the un-sema'd VM path. */
  run_ok("string_format_specs",
         "fn main() -> i32 {\n"
         "  i32 a = 42;\n"
         "  i32 neg = -42;\n"
         "  f64 x = 3.14159;\n"
         "  print_str($\"|{a:5}|{a:<5}|{a:^5}|{a:05}|{neg:05}|\"); print_nl();\n"
         "  print_str($\"{255:x} {255:X} {5:b} {64:o} {42:.3d}\"); print_nl();\n"
         "  print_str($\"{x:.2f} {x:.2} {x:f} {-2.5:06.2f}\"); print_nl();\n"
         "  print_str($\"{true:>6} {\"hi\":>5}\"); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "|   42|42   | 42  |00042|-0042|\n"
         "ff FF 101 100 042\n"
         "3.14 3.14 3.141590 -02.50\n"
         "  true    hi\n");

  /* Byte strings are u8[N] array literals at runtime. */
  run_ok("byte_strings",
         "fn main() -> i32 {\n"
         "  u8[4] b = b\"A\\n\\x00\\xff\";\n"
         "  print_i32(b[0] as i32); print_nl();\n"
         "  print_i32(b[1] as i32); print_nl();\n"
         "  print_i32(b[3] as i32); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "65\n10\n255\n");

  /* Shadowing and nested scopes. */
  run_ok("shadowing",
         "fn main() -> i32 {\n"
         "  i32 x = 1;\n"
         "  if true {\n"
         "    i32 x = 2;\n"
         "    print_i32(x); print_nl();\n"
         "  }\n"
         "  print_i32(x); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "2\n1\n");

  /* Struct constructor, field access/assignment; array element assignment. */
  run_ok("struct",
         "struct Pair { a: i32, b: i32 }\n"
         "fn bump(v: i32) -> i32 { return v + 1; }\n"
         "fn main() -> i32 {\n"
         "  Pair p = Pair(3, 4);\n"
         "  p.a = bump(p.a);\n"
         "  print_i32(p.a); print_nl();\n"
         "  print_i32(p.b); print_nl();\n"
         "  i32[3] arr = [1, 2, 3];\n"
         "  arr[1] = 9;\n"
         "  print_i32(arr[1]); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "4\n4\n9\n");

  /* Enum construction and match with path/literal/wildcard/guard/binding. */
  run_ok("enum_match",
         "enum Color { Red, Green, Blue }\n"
         "fn code(c: Color) -> i32 {\n"
         "  match c {\n"
         "    Color::Red => { return 1; }\n"
         "    Color::Green if true => { return 2; }\n"
         "    _ => { return 3; }\n"
         "  }\n"
         "}\n"
         "fn classify(n: i32) -> i32 {\n"
         "  match n {\n"
         "    0 => { return 10; }\n"
         "    1 if true => { return 20; }\n"
         "    k => { return k + 1; }\n"
         "  }\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  Color c = Color::Green;\n"
         "  print_i32(code(c)); print_nl();\n"
         "  print_i32(code(Color::Red)); print_nl();\n"
         "  print_i32(code(Color::Blue)); print_nl();\n"
         "  print_i32(classify(0)); print_nl();\n"
         "  print_i32(classify(1)); print_nl();\n"
         "  print_i32(classify(41)); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "2\n1\n3\n10\n20\n42\n");

  /* Payload enum construction (no payload pattern binding in grammar yet). */
  run_ok("enum_payload",
         "enum Opt { Some(i32), None }\n"
         "fn main() -> i32 {\n"
         "  Opt x = Opt::Some(42);\n"
         "  match x { Opt::None => { print_str(\"none\"); } "
         "Opt::Some => { print_str(\"some\"); } }\n"
         "  print_nl();\n"
         "  return 0;\n"
         "}\n",
         "some\n");

  /* Payload-binding patterns: Option/Result shapes, multiple payloads,
   * nested patterns, wildcards, and literal payload patterns. */
  run_ok("enum_payload_bindings",
         "enum Option { None, Some(i32) }\n"
         "enum Result { Ok(i32), Err(str) }\n"
         "enum Shape { Empty, Circle(i32), Rect(i32, i32) }\n"
         "enum Inner { Solo(i32), Pair(bool, str) }\n"
         "enum Outer { Wrap(Inner), Plain }\n"
         "fn unwrap(o: Option, d: i32) -> i32 {\n"
         "  match o {\n"
         "    Option::None => { return d; },\n"
         "    Option::Some(x) => { return x; },\n"
         "  }\n"
         "  return -1;\n"
         "}\n"
         "fn code(r: Result) -> i32 {\n"
         "  match r {\n"
         "    Result::Ok(x) => { return x; },\n"
         "    Result::Err(e) if e == \"bad\" => { return 100; },\n"
         "    Result::Err(_) => { return 200; },\n"
         "  }\n"
         "  return -1;\n"
         "}\n"
         "fn area(s: Shape) -> i32 {\n"
         "  match s {\n"
         "    Shape::Empty => { return 0; },\n"
         "    Shape::Circle(r) => { return r * 2; },\n"
         "    Shape::Rect(w, 0) => { return w; },\n"
         "    Shape::Rect(w, h) => { return w * h; },\n"
         "  }\n"
         "  return -1;\n"
         "}\n"
         "fn nested(o: Outer) -> i32 {\n"
         "  match o {\n"
         "    Outer::Wrap(Inner::Solo(v)) => { return v; },\n"
         "    Outer::Wrap(Inner::Pair(true, s)) => { return str_len(s) as i32; },\n"
         "    Outer::Wrap(Inner::Pair(false, _)) => { return 77; },\n"
         "    Outer::Plain => { return 88; },\n"
         "  }\n"
         "  return -1;\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  print_i32(unwrap(Option::Some(41), 0)); print_nl();\n"
         "  print_i32(unwrap(Option::None, 5)); print_nl();\n"
         "  print_i32(code(Result::Ok(9))); print_nl();\n"
         "  print_i32(code(Result::Err(\"bad\"))); print_nl();\n"
         "  print_i32(code(Result::Err(\"other\"))); print_nl();\n"
         "  print_i32(area(Shape::Circle(6))); print_nl();\n"
         "  print_i32(area(Shape::Rect(3, 0))); print_nl();\n"
         "  print_i32(area(Shape::Rect(3, 4))); print_nl();\n"
         "  print_i32(nested(Outer::Wrap(Inner::Solo(5)))); print_nl();\n"
         "  print_i32(nested(Outer::Wrap(Inner::Pair(true, \"abc\")))); print_nl();\n"
         "  print_i32(nested(Outer::Wrap(Inner::Pair(false, \"zz\")))); print_nl();\n"
         "  print_i32(nested(Outer::Plain)); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "41\n5\n9\n100\n200\n12\n3\n12\n5\n3\n77\n88\n");

  /* String literal patterns with escapes and embedded NUL bytes. */
  run_ok("string_patterns",
         "enum Msg { Text(str), Empty }\n"
         "fn classify(s: str) -> i32 {\n"
         "  match s {\n"
         "    \"\" => { return 0; },\n"
         "    \"hello\" => { return 1; },\n"
         "    \"a\\nb\" => { return 2; },\n"
         "    \"q\\\"z\" => { return 3; },\n"
         "    \"\\\\\" => { return 4; },\n"
         "    \"\\x41\" => { return 5; },\n"
         "    \"nul\\0byte\" => { return 6; },\n"
         "    _ => { return 9; },\n"
         "  }\n"
         "  return -1;\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  print_i32(classify(\"hello\")); print_nl();\n"
         "  print_i32(classify(\"a\\nb\")); print_nl();\n"
         "  print_i32(classify(\"q\\\"z\")); print_nl();\n"
         "  print_i32(classify(\"\\\\\")); print_nl();\n"
         "  print_i32(classify(\"A\")); print_nl();\n"
         "  print_i32(classify(\"nul\\0byte\")); print_nl();\n"
         "  print_i32(classify(\"other\")); print_nl();\n"
         "  Msg m = Msg::Text(\"hello\");\n"
         "  match m {\n"
         "    Msg::Text(\"hi\") => { print_str(\"hi\"); },\n"
         "    Msg::Text(t) => { print_str(t); },\n"
         "    Msg::Empty => { print_str(\"empty\"); },\n"
         "  }\n"
         "  print_nl();\n"
         "  return 0;\n"
         "}\n",
         "1\n2\n3\n4\n5\n6\n9\nhello\n");

  /* Float literal patterns and nested positional struct patterns. */
  run_ok("float_struct_patterns",
         "struct Point { x: i32, y: i32 }\n"
         "struct Rect { a: Point, b: Point }\n"
         "enum Shape { Dot(Point), Empty }\n"
         "fn fval(x: f64) -> i32 {\n"
         "  match x { 1.5 => { return 1; }, 2.25 => { return 2; }, "
         "_ => { return 0; } }\n"
         "  return -1;\n"
         "}\n"
         "fn f32val(x: f32) -> i32 {\n"
         "  match x { 1.5f32 => { return 11; }, _ => { return 10; } }\n"
         "  return -1;\n"
         "}\n"
         "fn rect(r: Rect) -> i32 {\n"
         "  match r {\n"
         "    Rect(Point(1, 2), Point(3, 4)) => { return 1234; },\n"
         "    Rect(a, Point(0, 0)) => { return a.x + a.y + 50; },\n"
         "    Rect(_, _) => { return 7; },\n"
         "  }\n"
         "  return -1;\n"
         "}\n"
         "fn shape(s: Shape) -> i32 {\n"
         "  match s {\n"
         "    Shape::Empty => { return 0; },\n"
         "    Shape::Dot(Point(5, 6)) => { return 56; },\n"
         "    Shape::Dot(p) => { return p.x + p.y; },\n"
         "  }\n"
         "  return -1;\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  print_i32(fval(1.5)); print_nl();\n"
         "  print_i32(fval(2.25)); print_nl();\n"
         "  print_i32(fval(3.5)); print_nl();\n"
         "  print_i32(f32val(1.5)); print_nl();\n"
         "  print_i32(rect(Rect(Point(1, 2), Point(3, 4)))); print_nl();\n"
         "  print_i32(rect(Rect(Point(2, 3), Point(0, 0)))); print_nl();\n"
         "  print_i32(rect(Rect(Point(2, 3), Point(4, 5)))); print_nl();\n"
         "  print_i32(shape(Shape::Dot(Point(5, 6)))); print_nl();\n"
         "  print_i32(shape(Shape::Dot(Point(1, 2)))); print_nl();\n"
         "  print_i32(shape(Shape::Empty)); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "1\n2\n0\n11\n1234\n55\n7\n56\n3\n0\n");

  /* Floating-point arithmetic (IEEE; division by zero is not a trap). */
  run_ok("floats",
         "fn main() -> i32 {\n"
         "  f64 a = 1.5;\n"
         "  f64 b = 2.0;\n"
         "  f64 c = a * b + 0.5;\n"
         "  if c == 3.5 { print_str(\"ok\"); } else { print_str(\"bad\"); }\n"
         "  print_nl();\n"
         "  f32 f = 1.0;\n"
         "  f64 z = f / 0.0;\n"
         "  print_bool(z > 1.0); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "ok\ntrue\n");

  /* Defer runs in LIFO order and on return. */
  run_ok("defer",
         "fn main() -> i32 {\n"
         "  defer { print_str(\"1\"); }\n"
         "  defer { print_str(\"2\"); }\n"
         "  print_str(\"a\");\n"
         "  return 0;\n"
         "}\n",
         "a21");

  /* Defer runs on return/break/continue/fallthrough, nested in LIFO order,
   * and preserves the return value across cleanup calls. */
  run_ok("defer_control_flow",
         "fn helper(x: i32) -> i32 { print_i32(x); return x + 1; }\n"
         "fn f() -> i32 {\n"
         "  defer { print_str(\"A\"); }\n"
         "  if true {\n"
         "    defer { print_str(\"B\"); }\n"
         "    return helper(2);\n"
         "  }\n"
         "  return 0;\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  i32 r = f();\n"
         "  print_str(\":\");\n"
         "  print_i32(r);\n"
         "  print_nl();\n"
         "  i32 i = 0;\n"
         "  loop {\n"
         "    defer { print_str(\"L\"); }\n"
         "    i = i + 1;\n"
         "    if i == 1 { continue; }\n"
         "    if i == 2 { break; }\n"
         "    defer { print_str(\"M\"); }\n"
         "  }\n"
         "  print_nl();\n"
         "  return 0;\n"
         "}\n",
         "2BA:3\nLL\n");

  /* Nested defers inside a deferred block run in LIFO at its end; errdefer is
   * skipped on normal exits in the VM (matching the native backends). */
  run_ok("defer_nested_errdefer",
         "fn main() -> i32 {\n"
         "  defer { print_str(\"a\"); defer { print_str(\"b\"); } "
         "print_str(\"c\"); }\n"
         "  defer { print_str(\"d\"); }\n"
         "  errdefer { print_str(\"x\"); }\n"
         "  return 0;\n"
         "}\n",
         "dacb");

  /* ? / ?? propagation, From conversion, errdefer error path, and drops. */
  run_ok("try_coalesce_from_drop",
         "enum A { Bad }\n"
         "enum B { Wrap(A) }\n"
         "enum R1 { Ok(i32), Err(A) }\n"
         "enum R2 { Ok(i32), Err(B) }\n"
         "enum O { None, Some(i32) }\n"
         "struct S { x: i32 }\n"
         "drop S { print_str(\"D\"); print_i32(self.x); }\n"
         "impl From for B { fn from(e: A) -> B { return B::Wrap(e); } }\n"
         "fn side(x: i32) -> i32 { print_str(\"s\"); return x; }\n"
         "fn prop(r: R1) -> R2 {\n"
         "  defer { print_str(\"d\"); }\n"
         "  errdefer { print_str(\"e\"); }\n"
         "  S s = S(3);\n"
         "  i32 v = r?;\n"
         "  return R2::Ok(v + 1);\n"
         "}\n"
         "fn opt(o: O) -> O {\n"
         "  errdefer { print_str(\"E\"); }\n"
         "  defer { print_str(\"F\"); }\n"
         "  i32 v = o?;\n"
         "  return O::Some(v + 1);\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  R2 a = prop(R1::Ok(4));\n"
         "  print_str(\":\");\n"
         "  R2 b = prop(R1::Err(A::Bad));\n"
         "  print_str(\":\");\n"
         "  O c = opt(O::Some(5));\n"
         "  print_str(\":\");\n"
         "  O d = opt(O::None);\n"
         "  print_str(\":\");\n"
         "  print_i32(O::None ?? O::Some(2) ?? side(9));\n"
         "  print_str(\":\");\n"
         "  print_i32(opt(O::None) ?? 7);\n"
         "  print_str(\":\");\n"
         "  match a { R2::Ok => { print_str(\"k\"); }, "
         "R2::Err => { print_str(\"r\"); }, }\n"
         "  match b { R2::Ok => { print_str(\"k\"); }, "
         "R2::Err => { print_str(\"r\"); }, }\n"
         "  match c { O::Some => { print_str(\"s\"); }, "
         "O::None => { print_str(\"n\"); }, }\n"
         "  match d { O::Some => { print_str(\"s\"); }, "
         "O::None => { print_str(\"n\"); }, }\n"
         "  print_nl();\n"
         "  return 0;\n"
         "}\n",
         "dD3:edD3:F:FE:2:FE7:krsn\n");

  /* Explicit return of Err/None also runs errdefer. */
  run_ok("errdefer_explicit_return",
         "enum R { Ok(i32), Err(i32) }\n"
         "fn f(r: R) -> R {\n"
         "  defer { print_str(\"d\"); }\n"
         "  errdefer { print_str(\"e\"); }\n"
         "  return r;\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  R a = f(R::Ok(1));\n"
         "  print_str(\":\");\n"
         "  R b = f(R::Err(2));\n"
         "  print_str(\":\");\n"
         "  match a { R::Ok => { print_str(\"k\"); }, "
         "R::Err => { print_str(\"r\"); }, }\n"
         "  match b { R::Ok => { print_str(\"k\"); }, "
         "R::Err => { print_str(\"r\"); }, }\n"
         "  print_nl();\n"
         "  return 0;\n"
         "}\n",
         "d:ed:kr\n");

  /* Deterministic drops: overwrite drops, move-aware suppression, parameter
   * drops, temporary drops, and cleanup on branch/loop exits. */
  run_ok("drop_semantics",
         "struct S { x: i32 }\n"
         "drop S { print_str(\"d\"); print_i32(self.x); }\n"
         "fn make(x: i32) -> S { print_str(\"m\"); print_i32(x); return S(x); }\n"
         "fn take(move s: S) { print_str(\"t\"); print_i32(s.x); }\n"
         "fn borrow(s: S) { print_str(\"b\"); print_i32(s.x); }\n"
         "fn branch(c: bool) -> i32 {\n"
         "  S a = S(1);\n"
         "  if c {\n"
         "    S b = S(2);\n"
         "    a = S(3);\n"
         "    print_str(\"-\");\n"
         "    return 10;\n"
         "  }\n"
         "  S c2 = S(4);\n"
         "  a = move c2;\n"
         "  print_str(\"+\");\n"
         "  return 20;\n"
         "}\n"
         "fn loop_drops() -> i32 {\n"
         "  i32 total = 0;\n"
         "  for i in [1, 2, 3] {\n"
         "    S t = S(i);\n"
         "    if i == 2 { continue; }\n"
         "    if i == 3 { break; }\n"
         "    total = total + t.x;\n"
         "  }\n"
         "  return total;\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  S a = S(1);\n"
         "  a = S(2);\n"
         "  print_str(\":\");\n"
         "  S b = a;\n"
         "  S c = move b;\n"
         "  print_str(\":\");\n"
         "  take(move c);\n"
         "  print_str(\":\");\n"
         "  S d = make(5);\n"
         "  borrow(d);\n"
         "  print_str(\":\");\n"
         "  S e = make(6);\n"
         "  e = make(7);\n"
         "  print_str(\":\");\n"
         "  S(8);\n"
         "  print_str(\":\");\n"
         "  take(move d);\n"
         "  print_str(\":\");\n"
         "  print_i32(branch(true));\n"
         "  print_str(\":\");\n"
         "  print_i32(branch(false));\n"
         "  print_str(\":\");\n"
         "  print_i32(loop_drops());\n"
         "  print_str(\":\");\n"
         "  return 0;\n"
         "}\n",
         "d1::t2d2:m5b5:m6m7d6:d8:t5d5:d1-d2d310:d1+d420:d1d2d31:d7");
  /* Nested aggregate field drops, arrays, and match-payload drop obligations. */
  run_ok("drop_nested_match",
         "struct S { x: i32 }\n"
         "drop S { print_str(\"d\"); print_i32(self.x); }\n"
         "struct Outer { a: S, b: i32, c: S }\n"
         "enum E { One(S), Two(i32, S), None }\n"
         "fn make() -> Outer { return Outer(S(1), 2, S(3)); }\n"
         "fn main() -> i32 {\n"
         "  Outer o = make();\n"
         "  match o { Outer(a,b,c) => { print_i32(a.x+b+c.x); } }\n"
         "  print_str(\":\");\n"
         "  E e = E::Two(4, S(5));\n"
         "  match e { E::One(s) => { print_i32(s.x); }, "
         "E::Two(n, _) => { print_i32(n); }, E::None => {} }\n"
         "  print_str(\":\");\n"
         "  E g = E::One(S(6));\n"
         "  match g { E::One(s) if s.x == 0 => { print_str(\"x\"); }, "
         "E::One(s) => { print_str(\"y\"); print_i32(s.x); }, "
         "E::Two(n, _) => { print_i32(n); }, E::None => {} }\n"
         "  print_str(\":\");\n"
         "  S[2] arr = [S(7), S(8)];\n"
         "  Outer o2 = Outer(S(9), 10, S(11));\n"
         "  o2 = Outer(S(12), 13, S(14));\n"
         "  print_str(\":\");\n"
         "  match E::One(S(15)) { E::One(s) => { "
         "E r = E::One(move s); match r { E::One(t) => { print_i32(t.x); }, "
         "E::Two(n, _) => { print_i32(n); }, E::None => {} } }, "
         "E::Two(n, _) => { print_i32(n); }, E::None => {} }\n"
         "  print_str(\":\");\n"
         "  return 0;\n"
         "}\n",
         "6d3d1:d54:y6d6:d9d11:15d15:d12d14d7d8");

  /* Owner drop bodies run before nested aggregate fields/payloads. */
  run_ok("drop_owner_nested",
         "struct S { x: i32 }\n"
         "drop S { print_str(\"s\"); print_i32(self.x); }\n"
         "struct O { s: S, n: i32 }\n"
         "drop O { print_str(\"O\"); print_i32(self.n); }\n"
         "enum E { V(S), Z }\n"
         "drop E { print_str(\"E\"); }\n"
         "fn main() -> i32 {\n"
         "  O o = O(S(1), 2);\n"
         "  print_str(\":\");\n"
         "  E e = E::V(S(3));\n"
         "  print_str(\":\");\n"
         "  return 0;\n"
         "}\n",
         "::Es3O2s1");

  /* Drop bodies have an exclusive mutable self receiver. */
  run_ok("drop_self_mutation",
         "struct S { x: i32 }\n"
         "drop S { self.x = self.x + 10; print_i32(self.x); }\n"
         "fn main() -> i32 { S s = S(1); return 0; }\n",
         "11");

  /* Partial moves/overwrites of nested fields, tuple elements, and arrays. */
  run_file_ok("drop_partial_move",
              "tests/conformance/drop_partial_move.lore",
              ":d2:t1d1:d4d37|:t5d5::t6d6d70|d9:d8:d11d100|");
  /* Match payload-bound partial moves, errdefer and loop cleanup paths. */
  run_file_ok("drop_match_partial_errdefer",
              "tests/conformance/drop_match_partial_errdefer.lore",
              ":t1d1:d23|:t3d3:d44|:t5d5:d66|"
              "t10d10!fed20|t10d10;fd20|t1d1d11d2d12d3d131|"
              ":t30d30:d318|BAd40d411|Ld50d510|rk");
  run_file_ok("drop_array_move",
              "tests/conformance/drop_array_move.lore",
              ":t1d1:d2::t3d3:d4|:t11d11:d10:d13d12|"
              ":d23:t20d20:d21d22d24|:t31d31:d30d32d33"
              "t41d41!fed40|t41d41;fd40|"
              "t1d1Ld11Ld2d12Ld3d131|rk|");
  run_file_ok("drop_generic",
              "tests/conformance/drop_generic.lore",
              "|t8d8|mmb6d6soki5d1");

  /* Labeled break/continue target the named enclosing loop across nesting. */
  run_ok("labeled_loops",
         "fn main() -> i32 {\n"
         "  i32 sum = 0;\n"
         "  outer: for a in [1, 2, 3, 4] {\n"
         "    for b in [1, 2, 3] {\n"
         "      if b == 2 { continue outer; }\n"
         "      if a == 3 { break outer; }\n"
         "      sum = sum + a * 10 + b;\n"
         "    }\n"
         "    sum = sum + 100;\n"
         "  }\n"
         "  print_i32(sum);\n"
         "  print_nl();\n"
         "  i32 t = 0;\n"
         "  stop: while t < 10 {\n"
         "    t = t + 1;\n"
         "    for x in [1, 2] { if t == 3 { break stop; } }\n"
         "  }\n"
         "  print_i32(t);\n"
         "  print_nl();\n"
         "  return 0;\n"
         "}\n",
         "32\n3\n");

  /* Array copy semantics: local copy is independent. */
  run_ok("array_copy",
         "fn main() -> i32 {\n"
         "  i32[2] a = [1, 2];\n"
         "  i32[2] b = a;\n"
         "  b[0] = 7;\n"
         "  print_i32(a[0]); print_i32(b[0]); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "17\n");

  /* Array returns, array locals/params/copies, nested lvalues and order. */
  run_ok("array_returns_nested_lvalues",
         "struct Pair { a: i32, b: i32 }\n"
         "struct Holder { xs: i32[2], tag: i32 }\n"
         "global logv: i32 = 0;\n"
         "fn make(n: i32) -> i32[2] { return [n, n + 1]; }\n"
         "fn swap(xs: i32[2]) -> i32[2] {\n"
         "  i32[2] ys = xs; ys[0] = xs[1]; ys[1] = xs[0]; return ys;\n"
         "}\n"
         "fn bump(v: i32) -> i32 { logv = logv * 10 + v; return v; }\n"
         "fn main() -> i32 {\n"
         "  i32[2] a = make(3);\n"
         "  i32[2] b = swap(a);\n"
         "  i32[2][2] m = [[1, 2], [3, 4]];\n"
         "  m[0][1] += 10;\n"
         "  Holder h = Holder([5, 6], 1);\n"
         "  h.xs[1] = 60;\n"
         "  Pair[2] ps = [Pair(1, 2), Pair(3, 4)];\n"
         "  ps[1].b = 40;\n"
         "  i32[2] side = [1, 2];\n"
         "  side[bump(1)] = bump(7);\n"
         "  print_i32(a[1]); print_i32(b[0]); print_i32(m[0][1]);\n"
         "  print_str(\":\"); print_i32(h.xs[1]); print_str(\":\");\n"
         "  print_i32(ps[1].b); print_str(\":\"); print_i32(logv);\n"
         "  print_nl();\n"
         "  return 0;\n"
         "}\n",
         "4412:60:40:71\n");

  /* Module constants and globals load and evaluate before main. */
  run_case_ex("const_globals_repro",
              "const X: i32 = 5;\n"
              "global Y: i32 = 7;\n"
              "fn main() -> i32 { return X + Y; }\n",
              0, 12, "", NULL);
  run_ok("const_globals_types",
         "const S: str = \"hi\";\n"
         "const B: bool = true;\n"
         "const U: u64 = 42;\n"
         "const I: i64 = -3;\n"
         "global GS: str = \"glob\";\n"
         "global GB: bool = false;\n"
         "global G32: u32 = 4000000000u32;\n"
         "global G64: u64 = 9000000000;\n"
         "fn main() -> i32 {\n"
         "  print_str(S); print_nl();\n"
         "  print_bool(B); print_nl();\n"
         "  print_u64(U); print_nl();\n"
         "  print_i64(I); print_nl();\n"
         "  print_str(GS); print_nl();\n"
         "  print_bool(GB); print_nl();\n"
         "  print_u32(G32); print_nl();\n"
         "  print_u64(G64); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "hi\ntrue\n42\n-3\nglob\nfalse\n4000000000\n9000000000\n");
  run_ok("const_global_dynamic",
         "global A: i32 = B + 1;\n"
         "global B: i32 = 4;\n"
         "global G: i32 = 5;\n"
         "const K: i32 = G + 1;\n"
         "const C: i32 = D + 1;\n"
         "const D: i32 = 9;\n"
         "fn read() -> i32 { return K + C; }\n"
         "fn main() -> i32 {\n"
         "  print_i32(A); print_nl();\n"
         "  print_i32(K); print_nl();\n"
         "  print_i32(C); print_nl();\n"
         "  G = 10;\n"
         "  print_i32(read()); print_nl();\n"
         "  i32 K = 100;\n"
         "  print_i32(K); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "1\n6\n10\n21\n100\n");

  /* Non-zero main exit code is surfaced through out_exit_code. */
  run_case_ex("exit7",
              "fn main() -> i32 {\n"
              "  print_i32(42); print_nl();\n"
              "  return 7;\n"
              "}\n",
              0, 7, "42\n", NULL);
  run_case_ex("exit_u64",
              "fn main() -> u64 { return 300; }\n", 0, 44, "", NULL);
  run_case_ex("exit_neg",
              "fn main() -> i32 { return -1; }\n", 0, 255, "", NULL);

  /* Traps. */
  run_trap("trap_bounds", "fn main() -> i32 {\n"
                          "  i32[2] a = [1, 2];\n"
                          "  return a[5];\n"
                          "}\n",
           "R0001", "trap: R0001 bounds error at test.lore:3:10 in main");
  run_trap("trap_bounds_negative", "fn main() -> i32 {\n"
                                   "  i32[2] a = [1, 2];\n"
                                   "  i32 i = -1;\n"
                                   "  return a[i];\n"
                                   "}\n",
           "R0001", "test.lore:4:10 in main");
  run_trap("trap_bounds_str", "fn main() -> i32 {\n"
                              "  str s = \"hi\";\n"
                              "  return s[2];\n"
                              "}\n",
           "R0001", "test.lore:3:10 in main");
  run_trap("trap_overflow", "fn main() -> i32 {\n"
                            "  i32 x = 2147483647;\n"
                            "  return x + 1;\n"
                            "}\n",
           "R0002", "trap: R0002 overflow at test.lore:3:10 in main");
  run_trap("trap_overflow_u32", "fn main() -> i32 {\n"
                                "  u32 x = 4294967295u32;\n"
                                "  u32 y = x + 1u32;\n"
                                "  print_u32(y);\n"
                                "  return 0;\n"
                                "}\n",
           "R0002", "test.lore:3:11 in main");
  run_trap("trap_overflow_i64", "fn main() -> i32 {\n"
                                "  i64 x = 9223372036854775807;\n"
                                "  i64 y = x * 2;\n"
                                "  print_i64(y);\n"
                                "  return 0;\n"
                                "}\n",
           "R0002", "test.lore:3:11 in main");
  run_trap("trap_overflow_sub", "fn main() -> i32 {\n"
                                "  i32 x = -2147483648;\n"
                                "  return x - 1;\n"
                                "}\n",
           "R0002", "test.lore:3:10 in main");
  run_trap("trap_div_zero", "fn main() -> i32 {\n"
                            "  return 10 / 0;\n"
                            "}\n",
           "R0003", "trap: R0003 divide by zero at test.lore:2:10 in main");
  run_trap("trap_mod_zero", "fn main() -> i32 {\n"
                            "  return 10 % 0;\n"
                            "}\n",
           "R0003", "test.lore:2:10 in main");
  run_trap("trap_min_div", "fn main() -> i32 {\n"
                           "  i32 x = -2147483648;\n"
                           "  i32 y = -1;\n"
                           "  return x / y;\n"
                           "}\n",
           "R0002", "test.lore:4:10 in main");
  run_trap("trap_unary_neg", "fn main() -> i32 {\n"
                             "  i32 x = -2147483648;\n"
                             "  return -x;\n"
                             "}\n",
           "R0002", "test.lore:3:10 in main");
  run_trap("trap_deep_fn", "fn f(n: i32) -> i32 {\n"
                           "  if n == 0 { return 5 / 0; }\n"
                           "  return f(n - 1);\n"
                           "}\n"
                           "fn main() -> i32 { return f(3); }\n",
           "R0003", "test.lore:2:22 in f");
  run_trap("trap_compound_overflow",
           "fn main() -> i32 {\n"
           "  i32 x = 2147483647;\n"
           "  x += 1;\n"
           "  return x;\n"
           "}\n",
           "R0002", "trap: R0002 overflow at test.lore:3:3 in main");
  run_trap("trap_compound_div_zero",
           "fn main() -> i32 {\n"
           "  i32 x = 9;\n"
           "  x /= 0;\n"
           "  return x;\n"
           "}\n",
           "R0003", "trap: R0003 divide by zero at test.lore:3:3 in main");
  run_trap("trap_compound_mod_zero",
           "fn main() -> i32 {\n"
           "  i32 x = 9;\n"
           "  x %= 0;\n"
           "  return x;\n"
           "}\n",
           "R0003", "test.lore:3:3 in main");

  /* Runtime contract checks (R0004). */
  run_ok("contract_ok_plain",
         "fn bump(x: i32) -> i32\n"
         "  requires x >= 0\n"
         "  ensures result == x + 1\n"
         "{ return x + 1; }\n"
         "fn main() -> i32 { return bump(4) - 5; }\n",
         "");
  run_trap("trap_contract_requires",
           "fn positive(x: i32) -> i32\n"
           "  requires x > 0\n"
           "{ return x; }\n"
           "fn main() -> i32 { return positive(0); }\n",
           "R0004", "trap: R0004 contract violation");
  run_trap("trap_contract_ensures",
           "fn unchanged(x: i32) -> i32\n"
           "  ensures result > x\n"
           "{ return x; }\n"
           "fn main() -> i32 { return unchanged(3); }\n",
           "R0004", "trap: R0004 contract violation");
  run_trap("trap_contract_decreases",
           "fn bad(x: i32) -> i32\n"
           "  decreases x\n"
           "{ return x; }\n"
           "fn main() -> i32 { return bad(-1); }\n",
           "R0004", "trap: R0004 contract violation");

  /* Assert success and failure diagnostic (not an unregistered trap). */
  run_ok("assert_true",
         "fn main() -> i32 {\n"
         "  assert(1 + 1 == 2);\n"
         "  return 0;\n"
         "}\n",
         "");
  run_case_ex("assert_false",
              "fn main() -> i32 {\n"
              "  assert(false);\n"
              "  return 0;\n"
              "}\n",
              1, 1, "", "assertion failed");

  /* Parse / lex / VM diagnostics and missing main. */
  test_parse_error("parse_error", "fn broken( {\n");
  run_case_ex("missing_main", "fn f() -> i32 { return 1; }\n", 1, 1, "",
              "no top-level 'fn main()'");
  run_case_ex("undefined_name", "fn main() -> i32 { return nope; }\n", 1, 1,
              "", "undefined name 'nope'");
  run_case_ex("type_mismatch",
              "fn main() -> i32 { bool b = 1; return 0; }\n", 1, 1, "",
              "E0200");
  run_case_ex("compound_type_mismatch",
              "fn main() -> i32 { i32 x = 1; x += true; return x; }\n",
              1, 1, "", "E0200");
  run_case_ex("bad_main_sig", "fn main(x: i32) -> i32 { return x; }\n", 1, 1,
              "", "'main' must not take parameters");

  /* Recursion depth limit stops unbounded recursion cleanly. */
  run_case_ex("depth_limit",
              "fn f(n: i32) -> i32 { return f(n + 1); }\n"
              "fn main() -> i32 { return f(0); }\n",
              1, 1, "", "call depth limit exceeded");

  /* Step limit stops an infinite loop cleanly. */
  run_case_ex("step_limit",
              "fn main() -> i32 {\n"
              "  while true { }\n"
              "  return 0;\n"
              "}\n",
              1, 1, "", "execution step limit exceeded");

  /* run_file path: no diagnostics, exit code via out param. */
  {
    int exit_code = -99;
    int status = lang_vm_run_file_ex("tests/vm/exit7.lore", 0, &exit_code);
    CHECK(status == 0);
    CHECK(exit_code == 7);
    int code = lang_vm_run_file("tests/vm/exit7.lore", 0);
    CHECK(code == 7);
  }
  {
    err_capture_begin();
    int exit_code = -99;
    int status =
        lang_vm_run_file_ex("tests/vm/trap_bounds.lore", 0, &exit_code);
    char *err = err_capture_end();
    CHECK(status == 101);
    CHECK(exit_code == 101);
    CHECK(contains(err, "trap: R0001 bounds error"));
    CHECK(contains(err, "in main"));
    free(err);
  }
  {
    err_capture_begin();
    int exit_code = -99;
    int status = lang_vm_run_file_ex("tests/vm/parse_error.lore", 0, &exit_code);
    char *err = err_capture_end();
    CHECK(status == 1);
    CHECK(exit_code == 1);
    CHECK(contains(err, "error:"));
    free(err);
  }
  {
    err_capture_begin();
    int exit_code = -99;
    int status = lang_vm_run_file_ex("/nonexistent/really/not/here.lore", 0,
                                     &exit_code);
    char *err = err_capture_end();
    CHECK(status == 2);
    CHECK(exit_code == 2);
    free(err);
  }
  {
    err_capture_begin();
    int exit_code = -99;
    int status = lang_vm_run_file_ex("tests/vm/exit7.lore", 1, &exit_code);
    char *err = err_capture_end();
    CHECK(status == 0);
    CHECK(exit_code == 7);
    free(err);
  }

  /* Bounded @derive: structural equality for derived structs/enums and
   * fail-closed rejection for underived nominal aggregates. */
  run_ok("derive_eq_runtime",
         "@derive(Copy, Eq) struct P { x: i32, y: i32 }\n"
         "@derive(Eq) enum E { A, B(P), C(str) }\n"
         "fn main() -> i32 {\n"
         "  P a = P(1, 2); P b = P(1, 2); P c = P(2, 1);\n"
         "  if !(a == b) || a == c || a != b || !(a != c) { return 1; }\n"
         "  E x = E::B(a); E y = E::B(b); E z = E::C(\"q\"); E w = E::C(\"q\");\n"
         "  if x != y || x == z || z != w || E::A != E::A { return 2; }\n"
         "  print_str(\"eq-ok\\n\");\n"
         "  return 0;\n"
         "}\n",
         "eq-ok\n");
  run_case_ex("derive_eq_underived_runtime",
              "struct P { x: i32 }\n"
              "fn main() -> i32 {\n"
              "  P a = P(1); P b = P(1);\n"
              "  if a == b { return 1; }\n"
              "  return 0;\n"
              "}\n",
              1, 1, "", "requires @derive(Eq)");

  /* Generic monomorphization: explicit/inferred type args, structs/enums,
   * payload patterns and recursive generic calls. */
  run_ok("generic_monomorphization",
         "struct Box[T] { v: T }\n"
         "enum Maybe[T] { None, Some(T) }\n"
         "fn add[T](a: T, b: T) -> T { return a + b; }\n"
         "fn wrap[T](x: T) -> Maybe[T] { return Maybe::Some(x); }\n"
         "fn val[T](b: Box[T]) -> T { return b.v; }\n"
         "fn fact[T](n: T) -> T {\n"
         "  if n <= 1 { return 1; }\n"
         "  return n * fact[T](n - 1);\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  Box[i32] b = Box[i32](4);\n"
         "  i32 x = add(val(b), 3);\n"
         "  Maybe[i32] m = wrap(x);\n"
         "  i32 out = 0;\n"
         "  match m {\n"
         "    Maybe::Some(v) => { out = v; },\n"
         "    Maybe::None => { out = 0; },\n"
         "  }\n"
         "  print_i32(out); print_nl();\n"
         "  print_i32(fact(4)); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "7\n24\n");

  /* Static trait dispatch, default methods, supertraits and generic bounds. */
  run_ok("traits_static_dispatch",
         "trait Named {\n"
         "  fn name() -> i32;\n"
         "  fn loud() -> i32 { return self.name() * 10; }\n"
         "}\n"
         "trait Base { fn base() -> i32; }\n"
         "trait Sub: Base { fn extra() -> i32; }\n"
         "struct Point { x: i32 }\n"
         "struct Other { y: i32 }\n"
         "impl Named for Point { fn name() -> i32 { return self.x + 1; } }\n"
         "impl Named for Other {\n"
         "  fn name(self: Other) -> i32 { return self.y + 2; }\n"
         "}\n"
         "impl Base for Point { fn base() -> i32 { return self.x; } }\n"
         "impl Sub for Point {\n"
         "  fn extra() -> i32 { return self.base() + 10; }\n"
         "}\n"
         "fn ask[T: Named](v: T) -> i32 { return v.name(); }\n"
         "fn sub_use[T: Sub](v: T) -> i32 {\n"
         "  return v.extra() + v.base();\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  Point p = Point(5);\n"
         "  Other o = Other(7);\n"
         "  print_i32(p.name()); print_str(\":\");\n"
         "  print_i32(p.loud()); print_str(\":\");\n"
         "  print_i32(ask(p)); print_str(\":\");\n"
         "  print_i32(ask(o)); print_str(\":\");\n"
         "  print_i32(sub_use(p));\n"
         "  print_nl();\n"
         "  return 0;\n"
         "}\n",
         "6:60:6:9:20\n");

  /* Closed-world trait objects, blanket impls, generic defaults and explicit
   * method type arguments. */
  run_ok("trait_objects_blanket_generics",
         "trait Show {\n"
         "  fn show() -> i32;\n"
         "  fn loud() -> i32 { return self.show() * 10; }\n"
         "}\n"
         "struct A { x: i32 }\n"
         "struct B { y: i32 }\n"
         "impl Show for A { fn show() -> i32 { return self.x; } }\n"
         "impl Show for B { fn show() -> i32 { return self.y + 100; } }\n"
         "trait Tag { fn tag() -> i32 { return 7; } }\n"
         "impl[U] Tag for U { fn tag() -> i32 { return 7; } }\n"
         "trait Conv { fn put[U](x: U) -> i32; }\n"
         "impl Conv for A { fn put[U](x: U) -> i32 { return 3; } }\n"
         "fn render(d: dyn Show) -> i32 { return d.show(); }\n"
         "fn main() -> i32 {\n"
         "  dyn Show a = A(7);\n"
         "  dyn Show b = B(9);\n"
         "  A c = A(0);\n"
         "  print_i32(render(a)); print_str(\":\");\n"
         "  print_i32(b.show()); print_str(\":\");\n"
         "  print_i32(a.loud()); print_str(\":\");\n"
         "  print_i32(c.tag()); print_str(\":\");\n"
         "  print_i32(c.put[bool](true)); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "7:109:70:7:3\n");

  /* Generic trait objects, dyn associated-type projections, supertrait upcasts,
   * blanket specialization, and nested associated-type path/pattern projections. */
  run_ok("trait_objects_advanced_specialization_assoc",
         "trait Convert[T] { fn conv() -> T; }\n"
         "struct Dual { n: i32, b: bool }\n"
         "impl Convert[i32] for Dual { fn conv() -> i32 { return self.n; } }\n"
         "impl Convert[bool] for Dual { fn conv() -> bool { return self.b; } }\n"
         "trait Getter { type Item; fn get() -> Item; }\n"
         "impl Getter for Dual { type Item = i32; fn get() -> i32 { return self.n + 1; } }\n"
         "trait Base { fn bv() -> i32; }\n"
         "trait Sub: Base { fn sv() -> i32; }\n"
         "impl Base for Dual { fn bv() -> i32 { return self.n * 2; } }\n"
         "impl Sub for Dual { fn sv() -> i32 { return self.n * 3; } }\n"
         "trait Desc { fn tag() -> i32; }\n"
         "impl[U] Desc for U { fn tag() -> i32 { return 10; } }\n"
         "impl Desc for Dual { fn tag() -> i32 { return 99; } }\n"
         "struct Plain { x: i32 }\n"
         "enum Choice { Yes(i32), No }\n"
         "enum Maybe[T] { Some(T), None }\n"
         "trait Maker { type Out; fn make() -> Out; }\n"
         "impl Maker for Plain { type Out = Choice; fn make() -> Choice { return Choice::Yes(self.x); } }\n"
         "fn pull(g: dyn Getter[Item = i32]) -> dyn Getter[Item = i32]::Item { return g.get(); }\n"
         "fn up(s: dyn Sub) -> dyn Base { return s; }\n"
         "fn via_dyn(d: dyn Desc) -> i32 { return d.tag(); }\n"
         "fn inspect[U: Maker](x: Maybe[U::Out]) -> i32 {\n"
         "  match x {\n"
         "    Maybe::Some(U::Out::Yes(v)) => { return v + 5; }\n"
         "    Maybe::Some(U::Out::No) => { return 0; }\n"
         "    Maybe::None => { return -1; }\n"
         "  }\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  dyn Convert[i32] c1 = Dual(4, true);\n"
         "  dyn Convert[bool] c2 = Dual(4, true);\n"
         "  dyn Sub s = Dual(4, true);\n"
         "  dyn Base b = up(s);\n"
         "  print_i32(c1.conv()); print_str(\":\");\n"
         "  if c2.conv() { print_i32(1); } else { print_i32(0); }\n"
         "  print_str(\":\");\n"
         "  print_i32(pull(Dual(4, true))); print_str(\":\");\n"
         "  print_i32(s.bv() + b.bv()); print_str(\":\");\n"
         "  print_i32(via_dyn(Plain(1))); print_str(\":\");\n"
         "  print_i32(via_dyn(Dual(4, true))); print_str(\":\");\n"
         "  print_i32(inspect[Plain](Maybe::Some(Choice::Yes(7)))); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "4:1:5:16:10:99:12\n");

  run_ok("box_recursive_indirection",
         "enum Opt { None, Some(Box[Node]) }\n"
         "struct Node { value: i32, next: Opt }\n"
         "fn node_sum(n: Box[Node]) -> i32 {\n"
         "  i32 v = (*n).value;\n"
         "  match (*n).next {\n"
         "    Opt::None => { return v; },\n"
         "    Opt::Some(rest) => { return v + node_sum(rest); },\n"
         "  }\n"
         "  return 0;\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  Box[i32] b = box(41);\n"
         "  *b = *b + 1;\n"
         "  print_i32(*b); print_nl();\n"
         "  Box[Node] tail = box(Node(3, Opt::None));\n"
         "  Box[Node] head = box(Node(2, Opt::Some(tail)));\n"
         "  print_i32(node_sum(head)); print_nl();\n"
         "  (*head).value = 20;\n"
         "  print_i32((*head).value); print_nl();\n"
         "  box_free(head);\n"
         "  box_free(tail);\n"
         "  box_free(b);\n"
         "  return 0;\n"
         "}\n",
         "42\n5\n20\n");

  /* Borrowed views: &lvalue / &mut lvalue, deref read/write, field and
   * slice indexing through views, and view parameters/returns. */
  run_ok("views_references_slices",
         "struct P { x: i32, y: i32 }\n"
         "fn bump(v: view mut i32) { *v = *v + 1; }\n"
         "fn first(xs: view [i32]) -> i32 { return xs[0]; }\n"
         "fn ref_first(xs: view [i32]) -> view i32 { return &xs[0]; }\n"
         "fn main() -> i32 {\n"
         "  i32 x = 10;\n"
         "  view mut i32 m = &mut x;\n"
         "  bump(m); bump(m);\n"
         "  print_i32(x); print_nl();\n"
         "  P p = P(1, 2);\n"
         "  view mut i32 px = &mut p.x;\n"
         "  *px = 40;\n"
         "  view P vp = &p;\n"
         "  print_i32((*vp).x + (*vp).y); print_nl();\n"
         "  i32[3] arr = [5, 6, 7];\n"
         "  view [i32] sl = &arr;\n"
         "  print_i32(first(sl)); print_nl();\n"
         "  view i32 e = ref_first(sl);\n"
         "  print_i32(*e); print_nl();\n"
         "  i32[2] arr2 = [8, 9];\n"
         "  view [i32] sl2 = &arr2;\n"
         "  print_i32(sl2[1]); print_nl();\n"
         "  return 0;\n"
         "}\n",
         "12\n42\n5\n5\n9\n");

  /* Runtime view defense: read-only mutation and dangling views trap. */
  run_trap("view_readonly_mutation_trap",
           "fn main() -> i32 {\n"
           "  i32 x = 1;\n"
           "  view i32 v = &x;\n"
           "  *v = 2;\n"
           "  return 0;\n"
           "}\n",
           "R0008", "test.lore:4:3");
  run_trap("view_dangling_local_trap",
           "fn bad() -> view i32 {\n"
           "  i32 x = 1;\n"
           "  return &x;\n"
           "}\n"
           "fn main() -> i32 {\n"
           "  view i32 v = bad();\n"
           "  print_i32(*v);\n"
           "  return 0;\n"
           "}\n",
           "R0007", "test.lore:7:13");
  run_trap("view_dangling_box_trap",
           "fn main() -> i32 {\n"
           "  Box[i32] b = box(7);\n"
           "  view i32 v = &*b;\n"
           "  box_free(b);\n"
           "  print_i32(*v);\n"
           "  return 0;\n"
           "}\n",
           "R0007", "test.lore:5:13");

  test_test_items();
  test_test_item_assertion_spans();

  if (g_failures != 0) {
    fprintf(stderr, "%d failure(s) in %d checks\n", g_failures, g_checks);
    return 1;
  }
  printf("test_vm: %d checks passed\n", g_checks);
  return 0;
}
