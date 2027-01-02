/* Unit tests for the ownership / origin / linearity checker.
 *
 * Build from lang/:
 *   cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
 *      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
 *      -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
 *      -fno-common -Werror=implicit-function-declaration -Werror \
 *      tests/unit/test_check.c src/check/ownership.c src/frontend/ files \
 *      -o /tmp/check_test
 *   /tmp/check_test [fixture_dir]
 */
#include "check/ownership.h"
#include "frontend/frontend.h"
#include "frontend/parser.h"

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

static int check_src(const char *src, LangOwnResult *res) {
  lang_own_result_init(res);
  return lang_own_check_source("test.lore", src, strlen(src), res);
}

static void expect_ok_src(const char *src) {
  LangOwnResult res;
  int rc = check_src(src, &res);
  g_checks++;
  if (rc != 0 || res.count != 0) {
    g_failures++;
    fprintf(stderr, "FAIL expect_ok rc=%d count=%zu src=%s\n", rc, res.count,
            src);
    if (res.count > 0) {
      fprintf(stderr, "  first: %s at %lu:%lu: %s\n", res.diags[0].code,
              (unsigned long)res.diags[0].span.line,
              (unsigned long)res.diags[0].span.column,
              res.diags[0].message);
    }
  }
}

static void expect_code_src(const char *src, const char *code) {
  LangOwnResult res;
  int rc = check_src(src, &res);
  int found = 0;
  int spans_ok = 1;
  for (size_t i = 0; i < res.count; i++) {
    if (strcmp(res.diags[i].code, code) == 0) {
      found = 1;
      if (res.diags[i].span.line < 1 || res.diags[i].span.column < 1) {
        spans_ok = 0;
      }
    }
  }
  g_checks++;
  if (rc != 1 || !found || !spans_ok) {
    g_failures++;
    fprintf(stderr, "FAIL expect_code %s rc=%d count=%zu src=%s\n", code, rc,
            res.count, src);
    for (size_t i = 0; i < res.count; i++) {
      fprintf(stderr, "  diag: %s at %lu:%lu: %s\n", res.diags[i].code,
              (unsigned long)res.diags[i].span.line,
              (unsigned long)res.diags[i].span.column,
              res.diags[i].message);
    }
  }
}

static int read_file(const char *path, char **out, size_t *out_len) {
  *out = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return 0;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return 0;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return 0;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return 0;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return 0;
  }
  size_t got = len > 0 ? fread(buf, 1, len, f) : 0;
  fclose(f);
  if (got != len) {
    free(buf);
    return 0;
  }
  buf[len] = '\0';
  *out = buf;
  *out_len = len;
  return 1;
}

/* ---- minimal JSON validator ------------------------------------------ */

static void json_ws(const char **p) {
  while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') {
    (*p)++;
  }
}

static int json_string(const char **p) {
  if (**p != '"') {
    return 0;
  }
  (*p)++;
  while (**p != '\0') {
    unsigned char c = (unsigned char)**p;
    if (c == '"') {
      (*p)++;
      return 1;
    }
    if (c == '\\') {
      (*p)++;
      char e = **p;
      if (e == '\0') {
        return 0;
      }
      if (e == 'u') {
        (*p)++;
        for (int i = 0; i < 4; i++) {
          char h = **p;
          if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') ||
                (h >= 'A' && h <= 'F'))) {
            return 0;
          }
          (*p)++;
        }
        continue;
      }
      if (e != '"' && e != '\\' && e != '/' && e != 'b' && e != 'f' &&
          e != 'n' && e != 'r' && e != 't') {
        return 0;
      }
      (*p)++;
      continue;
    }
    if (c < 0x20u) {
      return 0;
    }
    (*p)++;
  }
  return 0;
}

static int json_number(const char **p) {
  if (**p == '-') {
    (*p)++;
  }
  if (**p == '0') {
    (*p)++;
  } else if (**p >= '1' && **p <= '9') {
    while (**p >= '0' && **p <= '9') {
      (*p)++;
    }
  } else {
    return 0;
  }
  if (**p == '.') {
    (*p)++;
    if (!(**p >= '0' && **p <= '9')) {
      return 0;
    }
    while (**p >= '0' && **p <= '9') {
      (*p)++;
    }
  }
  if (**p == 'e' || **p == 'E') {
    (*p)++;
    if (**p == '+' || **p == '-') {
      (*p)++;
    }
    if (!(**p >= '0' && **p <= '9')) {
      return 0;
    }
    while (**p >= '0' && **p <= '9') {
      (*p)++;
    }
  }
  return 1;
}

static int json_value(const char **p) {
  json_ws(p);
  char c = **p;
  if (c == '"') {
    return json_string(p);
  }
  if (c == '{') {
    (*p)++;
    json_ws(p);
    if (**p == '}') {
      (*p)++;
      return 1;
    }
    for (;;) {
      json_ws(p);
      if (!json_string(p)) {
        return 0;
      }
      json_ws(p);
      if (**p != ':') {
        return 0;
      }
      (*p)++;
      if (!json_value(p)) {
        return 0;
      }
      json_ws(p);
      if (**p == ',') {
        (*p)++;
        continue;
      }
      if (**p == '}') {
        (*p)++;
        return 1;
      }
      return 0;
    }
  }
  if (c == '[') {
    (*p)++;
    json_ws(p);
    if (**p == ']') {
      (*p)++;
      return 1;
    }
    for (;;) {
      if (!json_value(p)) {
        return 0;
      }
      json_ws(p);
      if (**p == ',') {
        (*p)++;
        continue;
      }
      if (**p == ']') {
        (*p)++;
        return 1;
      }
      return 0;
    }
  }
  if (c == '-' || (c >= '0' && c <= '9')) {
    return json_number(p);
  }
  if (strncmp(*p, "true", 4) == 0) {
    *p += 4;
    return 1;
  }
  if (strncmp(*p, "false", 5) == 0) {
    *p += 5;
    return 1;
  }
  if (strncmp(*p, "null", 4) == 0) {
    *p += 4;
    return 1;
  }
  return 0;
}

static int json_valid(const char *text) {
  const char *p = text;
  if (!json_value(&p)) {
    return 0;
  }
  json_ws(&p);
  return *p == '\0';
}

/* ---- capture helper for CLI tests ------------------------------------ */

typedef struct CaptureCtx {
  const char *path;
  int json;
} CaptureCtx;

static int captured_own_file(void *ud) {
  CaptureCtx *ctx = (CaptureCtx *)ud;
  return lang_own_check_file(ctx->path, ctx->json);
}

static int capture_stream(FILE *stream, int (*fn)(void *), void *ud,
                          char *buf, size_t cap) {
  fflush(stream);
  int fd = fileno(stream);
  FILE *tmp = tmpfile();
  if (tmp == NULL) {
    return -1;
  }
  int saved = dup(fd);
  if (saved < 0) {
    fclose(tmp);
    return -1;
  }
  if (dup2(fileno(tmp), fd) < 0) {
    close(saved);
    fclose(tmp);
    return -1;
  }
  int rc = fn(ud);
  fflush(stream);
  (void)dup2(saved, fd);
  close(saved);
  if (fseek(tmp, 0, SEEK_SET) != 0) {
    fclose(tmp);
    return rc;
  }
  if (buf != NULL && cap > 0) {
    size_t n = fread(buf, 1, cap - 1u, tmp);
    buf[n] = '\0';
  }
  fclose(tmp);
  return rc;
}

/* ---- inline tests ---------------------------------------------------- */

static void test_valid_programs(void) {
  /* Copy scalars survive an explicit move (bit-copy). */
  expect_ok_src("fn take(move x: i32) {}\n"
                "fn f() { i32 x = 1; take(move x); i32 y = x; }\n");
  /* Non-Copy aggregate moved once and reassigned. */
  expect_ok_src("struct P { x: i32 }\n"
                "fn make() -> P {}\n"
                "fn take(move p: P) {}\n"
                "fn f(c: bool, p: P) {\n"
                "  take(move p);\n"
                "  p = make();\n"
                "  if c { take(p); } else { take(move p); }\n"
                "}\n");
  /* Read borrowing a non-Copy value does not move it. */
  expect_ok_src("struct P { x: i32 }\n"
                "fn peek(p: P) -> i32 { return p.x; }\n"
                "fn f(p: P) { peek(p); peek(p); }\n");
  /* Linear consumed on both branches, via return, and via defer. */
  expect_ok_src("fn take(move x: i32) {}\n"
                "fn f(c: bool) { linear i32 h = 1;\n"
                "  if c { take(move h); } else { take(move h); } }\n"
                "fn g() -> linear i32 { linear i32 h = 1; return h; }\n"
                "fn d() { linear i32 h = 1; defer { take(move h); } }\n");
  /* Linear parameter must be consumed by the callee; returning is fine. */
  expect_ok_src("fn id(move h: linear i32) -> linear i32 { return h; }\n");
  /* Last-use liveness: mutation/borrow allowed after the last view use. */
  expect_ok_src("fn f() {\n"
                "  i32 x = 1;\n"
                "  view i32 v = &x;\n"
                "  i32 a = *v;\n"
                "  x = 2;\n"
                "  view mut i32 m = &mut x;\n"
                "  *m = 3;\n"
                "  i32 b = x;\n"
                "}\n");
  /* View of a parameter may be returned; view mut parameter mutation ok. */
  expect_ok_src("fn id(v: view i32) -> view i32 { return v; }\n"
                "fn set(v: view mut i32) { *v = 1; }\n");
  /* Reassignment on both branches reinitializes a conditionally moved value. */
  expect_ok_src("struct P { x: i32 }\n"
                "fn make() -> P {}\n"
                "fn take(move p: P) {}\n"
                "fn f(c: bool, p: P) {\n"
                "  if c { take(move p); p = make(); }\n"
                "  else { take(move p); p = make(); }\n"
                "  take(move p);\n"
                "}\n");
  /* Loop back-edge reinitializes a moved value on every iteration. */
  expect_ok_src("fn take(move s: str) {}\n"
                "fn f(c: bool) {\n"
                "  str s = \"a\";\n"
                "  while c { take(move s); s = \"b\"; }\n"
                "  take(move s);\n"
                "}\n");
  /* Uninitialized non-linear local never used is legal. */
  expect_ok_src("fn f() { i32 x; }\n");
  /* Assigning reinitializes an uninitialized local. */
  expect_ok_src("fn f() { i32 x; x = 1; i32 y = x; }\n");
}

static void test_move_and_linear_errors(void) {
  expect_code_src("fn f() { Box[i32] b = box(1); box_free(b); i32 x = *b; }\n",
                  "E0301");
  expect_code_src("fn f() { Box[i32] b = box(1); Box[i32] c = b; i32 x = *b; }\n",
                  "E0301");
  expect_code_src("struct P { x: i32 }\n"
                  "fn take(move p: P) {}\n"
                  "fn f(p: P) { take(move p); P q = p; }\n",
                  "E0301");
  expect_code_src("fn take(move s: str) {}\n"
                  "fn f(s: str) { take(move s); take(move s); }\n",
                  "E0301");
  expect_code_src("struct P { x: i32 }\n"
                  "fn take(move p: P) {}\n"
                  "fn f(c: bool, p: P) {\n"
                  "  if c { take(move p); }\n"
                  "  P q = p;\n"
                  "}\n",
                  "E0301");
  expect_code_src("struct P { x: i32 }\n"
                  "fn take(move p: P) {}\n"
                  "fn f(p: P) { take(p); P q = p; }\n",
                  "E0301");
  expect_code_src("fn take(move x: i32) {}\n"
                  "fn f() { linear i32 h = 1; }\n",
                  "E0303");
  expect_code_src("fn take(move x: i32) {}\n"
                  "fn f(c: bool) {\n"
                  "  linear i32 h = 1;\n"
                  "  if c { take(move h); }\n"
                  "}\n",
                  "E0303");
  expect_code_src("fn f() { linear i32 h = 1; h = 2; }\n", "E0303");
  expect_code_src("fn take(move x: i32) {}\n"
                  "fn f(move h: linear i32) {}\n",
                  "E0303");
  expect_code_src("fn take(move x: i32) {}\n"
                  "fn f(c: bool) {\n"
                  "  while c {\n"
                  "    linear i32 h = 1;\n"
                  "    if c { break; }\n"
                  "    take(move h);\n"
                  "  }\n"
                  "}\n",
                  "E0303");
  expect_code_src("fn take(move x: i32) {}\n"
                  "fn f() { linear i32 h = 1; take(move h); take(move h); }\n",
                  "E0304");
  expect_code_src("fn take(move x: i32) {}\n"
                  "fn f() -> linear i32 {\n"
                  "  linear i32 h = 1;\n"
                  "  take(move h);\n"
                  "  return h;\n"
                  "}\n",
                  "E0304");
  expect_code_src("fn take(move x: i32) {}\n"
                  "fn f(c: bool) {\n"
                  "  linear i32 h = 1;\n"
                  "  if c { take(move h); }\n"
                  "  take(move h);\n"
                  "}\n",
                  "E0304");
  /* Loop consuming a linear outer value: second iteration double consume. */
  expect_code_src("fn take(move x: i32) {}\n"
                  "fn f(c: bool) {\n"
                  "  linear i32 h = 1;\n"
                  "  while c { take(move h); }\n"
                  "  take(move h);\n"
                  "}\n",
                  "E0304");
}

static void test_borrow_errors(void) {
  expect_code_src("fn f() { i32 x = 1; view i32 v = &x; x = 2; "
                  "i32 y = *v; }\n",
                  "E0302");
  expect_code_src("fn f() { i32 x = 1; view mut i32 v = &mut x; "
                  "i32 y = x; *v = 2; }\n",
                  "E0302");
  expect_code_src("fn f() { i32 x = 1; view i32 v = &x; "
                  "view mut i32 m = &mut x; }\n",
                  "E0302");
  expect_code_src("fn f() { i32 x = 1; view mut i32 m = &mut x; "
                  "view i32 v = &x; }\n",
                  "E0302");
  expect_code_src("fn f() { i32 x = 1; view i32 v = &x; *v = 2; }\n",
                  "E0302");
  expect_code_src("fn inc(mut x: i32) { x = x + 1; }\n"
                  "fn f(x: i32) { inc(mut x); }\n",
                  "E0302");
  expect_code_src("fn f() { i32 x = 1; view i32 v = &x; "
                  "inc(mut x); i32 y = *v; }\n",
                  "E0302");
  expect_code_src("fn f() { i32 x = 1; view i32 v = &x; "
                  "view mut i32 m = &mut x; i32 y = *v; }\n",
                  "E0302");
  expect_code_src("struct P { x: i32 }\n"
                  "fn take(move p: P) {}\n"
                  "fn f(p: P) { view i32 v = &p.x; take(move p); "
                  "i32 y = *v; }\n",
                  "E0302");
  expect_code_src("fn f() { i32[2] a = [1, 2]; "
                  "view i32 v = &a[0]; a[1] = 3; i32 y = *v; }\n",
                  "E0302");
  expect_code_src("fn f() { i32 x = 1; view i32 v = &x; "
                  "mut x; i32 y = *v; }\n",
                  "E0302");
  /* Drop bodies are checked with an exclusive `self` receiver. */
  expect_code_src("struct S { x: i32 }\n"
                  "drop S { view mut i32 v = &mut self.x; self.x = 2; }\n",
                  "E0302");
  expect_code_src("struct S { x: i32 }\ndrop S { move self; }\n",
                  "E0200");
  /* Nested aggregate drop fields and match payload bindings are checked. */
  expect_ok_src("struct S { x: i32 }\n"
                "drop S { print_i32(self.x); }\n"
                "struct Outer { a: S, b: i32 }\n"
                "enum E { One(S), None }\n"
                "fn f() {\n"
                "  Outer o = Outer(S(1), 2);\n"
                "  E e = E::One(S(3));\n"
                "  match e { E::One(s) => { print_i32(s.x); }, "
                "E::None => {} }\n"
                "  match o { Outer(a, b) => { print_i32(a.x + b); } }\n"
                "}\n");
  expect_ok_src("struct S { x: i32 }\n"
                "drop S { print_i32(self.x); }\n"
                "struct Outer { a: S, b: S }\n"
                "fn f() { Outer o = Outer(S(1), S(2)); S s = move o.a; "
                "o.b = S(3); print_i32(s.x); }\n");
  expect_ok_src("struct S { x: i32 }\n"
                "drop S { print_i32(self.x); }\n"
                "fn f() { S[2] a = [S(1), S(2)]; S s = move a[0]; "
                "print_i32(s.x); }\n");
  expect_ok_src("struct S { x: i32 }\n"
                "drop S { print_i32(self.x); }\n"
                "fn f() { S[3] a = [S(1), S(2), S(3)]; i32 i = 1; "
                "S s = move a[i]; a[0] = S(4); print_i32(s.x); }\n");
  expect_ok_src("struct S { x: i32 }\n"
                "drop S { print_i32(self.x); }\n"
                "struct W[T] { v: T }\n"
                "fn f() { W[S] w = W[S](S(1)); }\n");
  expect_ok_src("struct S { x: i32 }\n"
                "drop S { print_i32(self.x); }\n"
                "struct Box[T] { v: T }\n"
                "drop Box[i32] { print_i32(self.v); }\n"
                "fn f() { Box[i32] b = Box[i32](1); }\n");
  expect_code_src("struct S { x: i32 }\n"
                  "drop S { print_i32(self.x); }\n"
                  "fn f() { S[2] a = [S(1), S(2)]; i32 v = move a[0].x; "
                  "print_i32(v); }\n",
                  "E0200");
  expect_code_src("struct S { x: i32 }\n"
                  "drop S { print_i32(self.x); }\n"
                  "struct Outer { a: S }\n"
                  "fn f() { S s = S(1); Outer o = Outer(s); }\n",
                  "E0200");
  /* Temporary drop values cannot be passed to borrowed parameters. */

  /* Pattern payload bindings are immutable arm-scoped values. */
  expect_code_src("enum O { Some(i32), None }\n"
                  "fn f(o: O) { match o { O::Some(x) => { x = 1; }, "
                  "O::None => {} } }\n",
                  "E0302");
  expect_code_src("enum O { Some(i32), None }\n"
                  "fn f(o: O) { match o { O::Some(x) => { "
                  "view mut i32 v = &mut x; }, O::None => {} } }\n",
                  "E0302");
  expect_code_src("struct P { x: i32 }\nenum E { B(P) }\n"
                  "fn f(e: E) { match e { E::B(p) => { p.x = 1; } } }\n",
                  "E0302");
  expect_code_src("linear enum Res { A, B(linear i32) }\n"
                  "fn bad() { match Res::B(1) { Res::A => {}, "
                  "Res::B(x) => { print_i32(1); } } }\n",
                  "E0303");
  expect_code_src("linear enum Res { A, B(linear i32) }\n"
                  "fn consume(move x: linear i32) -> linear i32 { return x; }\n"
                  "fn bad() { match Res::B(1) { Res::A => {}, "
                  "Res::B(x) => { consume(move x); consume(move x); } } }\n",
                  "E0304");
  expect_ok_src("linear enum Res { A, B(linear i32) }\n"
                "fn consume(move x: linear i32) -> linear i32 { return x; }\n"
                "fn ok() { match Res::B(1) { Res::A => {}, "
                "Res::B(x) => { consume(move x); } } }\n");
}

static void test_view_escape_and_uninit(void) {
  expect_code_src("fn bad() -> view i32 { i32 x = 1; return &x; }\n",
                  "E0305");
  expect_code_src("fn bad() -> view i32 { i32 x = 1; view i32 v = &x; "
                  "return v; }\n",
                  "E0305");
  expect_code_src("fn bad() -> view i32 { return &[1, 2]; }\n", "E0305");
  expect_code_src("fn bad() {\n"
                  "  i32 a = 1;\n"
                  "  view i32 v = &a;\n"
                  "  if true { i32 x = 2; v = &x; }\n"
                  "  i32 y = *v;\n"
                  "}\n",
                  "E0305");
  expect_ok_src("fn good(v: view i32) -> view i32 { return v; }\n");
  expect_code_src("fn bad() { i32 x; i32 y = x; }\n", "E0306");
  expect_code_src("fn bad(c: bool) { i32 x; if c { x = 1; } i32 y = x; }\n",
                  "E0306");
}

static void test_native_markers(void) {
  /* Native `linear` markers on locals/params/returns/structs/enums/aliases. */
  expect_ok_src(
      "linear struct Fd { x: i32 }\n"
      "linear enum Res { A, B(i32) }\n"
      "linear type Ticket = i32;\n"
      "type Handle = linear i32;\n"
      "fn take(move x: i32) {}\n"
      "fn id(h: linear i32) -> linear i32 { return h; }\n"
      "fn branch(c: bool) {\n"
      "  linear i32 h = 1;\n"
      "  if c { take(move h); } else { take(move h); }\n"
      "}\n"
      "fn consume(f: Fd, r: Res, t: Ticket, h: Handle) {\n"
      "  take(move f);\n"
      "  take(move r);\n"
      "  take(move t);\n"
      "  take(move h);\n"
      "}\n"
      "fn arr() {\n"
      "  linear i32[2] a = [1, 2];\n"
      "  take(move a);\n"
      "}\n");
  /* Native `copy` aggregates remain usable after a move. */
  expect_ok_src(
      "copy struct Pair { a: i32, b: bool }\n"
      "copy enum Flag { On, Off }\n"
      "copy type PairAlias = Pair;\n"
      "fn take_pair(move p: Pair) {}\n"
      "fn take_flag(move f: Flag) {}\n"
      "fn make_pair() -> Pair {}\n"
      "fn make_flag() -> Flag {}\n"
      "fn consume() {\n"
      "  Pair p = make_pair();\n"
      "  take_pair(move p);\n"
      "  Pair q = p;\n"
      "  take_pair(move q);\n"
      "  Flag f = make_flag();\n"
      "  take_flag(move f);\n"
      "  Flag g = f;\n"
      "  take_flag(move g);\n"
      "  PairAlias a = p;\n"
      "  take_pair(move a);\n"
      "  PairAlias b = a;\n"
      "  take_pair(move b);\n"
      "}\n");
  /* Native linear declarations force consumption without any directive. */
  expect_code_src(
      "linear struct Lease { x: i32 }\n"
      "fn bad() { Lease l = 1; }\n",
      "E0303");
  expect_code_src(
      "linear enum Token { A, B(i32) }\n"
      "fn bad() { Token t = 1; }\n",
      "E0303");
  expect_code_src(
      "linear type Fd = i32;\n"
      "fn bad() { Fd f = 1; }\n",
      "E0303");
  expect_code_src(
      "type Fd = linear i32;\n"
      "fn bad() { Fd f = 1; }\n",
      "E0303");
  expect_code_src(
      "fn take(move x: linear i32) {}\n"
      "fn bad() {\n"
      "  linear i32 h = 1;\n"
      "  take(move h);\n"
      "  take(move h);\n"
      "}\n",
      "E0304");
  expect_code_src(
      "linear struct Lease { x: i32 }\n"
      "fn take(move l: Lease) {}\n"
      "fn bad(c: bool) {\n"
      "  Lease l = 1;\n"
      "  if c { take(move l); }\n"
      "}\n",
      "E0303");
  /* A `copy` marker on a struct with a linear field cannot make it Copy:
   * the aggregate is linear and must still be consumed. */
  expect_code_src(
      "copy struct Bad { h: linear i32 }\n"
      "fn bad() { Bad b = 1; }\n",
      "E0303");
  /* Comment directives still work as a fallback. */
  expect_ok_src(
      "// @copy C\n"
      "struct C { x: i32 }\n"
      "fn take(move c: C) {}\n"
      "fn make() -> C {}\n"
      "fn ok() {\n"
      "  C c = make();\n"
      "  take(move c);\n"
      "  C d = c;\n"
      "  take(move d);\n"
      "}\n");
  expect_code_src(
      "// @linear S\n"
      "struct S { x: i32 }\n"
      "fn bad() { S s = 1; }\n",
      "E0303");
  /* Native flags take effect alongside directive comments too. */
  expect_ok_src(
      "// @copy T\n"
      "copy enum T { A }\n"
      "copy struct U { x: i32 }\n"
      "fn take(move u: U) {}\n"
      "fn ok(u: U) {\n"
      "  take(move u);\n"
      "  U v = u;\n"
      "  take(move v);\n"
      "}\n");
}

static void test_concurrency_marker_fixtures(const char *dir) {
  const char *names[2] = {"valid_generic_send.lore",
                          "err_generic_send_non_send.lore"};
  const char *codes[2] = {NULL, "E0200"};
  for (size_t i = 0; i < 2; i++) {
    char path[512];
    (void)snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
    char *buf = NULL;
    size_t len = 0;
    CHECK(read_file(path, &buf, &len));
    if (buf == NULL) {
      continue;
    }
    if (codes[i] == NULL) {
      LangOwnResult res;
      lang_own_result_init(&res);
      int orc = lang_own_check_source(path, buf, len, &res);
      CHECK(orc == 0 && res.count == 0);
      LangDiag diag;
      lang_diag_init(&diag);
      int crc = lang_check_source(path, buf, len, &diag);
      CHECK(crc == 0 && !diag.has_error);
    } else {
      LangDiag diag;
      lang_diag_init(&diag);
      int crc = lang_check_source(path, buf, len, &diag);
      CHECK(crc == 1 && diag.has_error &&
            strcmp(diag.code, codes[i]) == 0);
    }
    free(buf);
  }
}

static void test_fixtures(const char *dir) {
  static const struct {
    const char *name;
    const char *code; /* NULL means valid */
  } cases[] = {
      {"valid_move_borrow_view.lore", NULL},
      {"valid_liveness.lore", NULL},
      {"valid_loops.lore", NULL},
      {"valid_params_modes.lore", NULL},
      {"valid_mut_receiver.lore", NULL},
      {"valid_linear.lore", NULL},
      {"valid_box.lore", NULL},
      {"valid_native_flags.lore", NULL},
      {"valid_drop.lore", NULL},
      {"valid_drop_aggregate.lore", NULL},
      {"valid_drop_partial.lore", NULL},
      {"valid_drop_array_move.lore", NULL},
      {"valid_unchecked_impl.lore", NULL},
      {"valid_fn_values.lore", NULL},
      {"valid_closures_drop.lore", NULL},
      {"valid_ptr.lore", NULL},
      {"valid_view_slice_coercion.lore", NULL},
      {"err_drop_partial_field.lore", "E0200"},
      {"err_drop_aggregate_arg.lore", "E0200"},
      {"err_native_linear_unconsumed.lore", "E0303"},
      {"err_native_linear_double.lore", "E0304"},
      {"err_use_after_move.lore", "E0301"},
      {"err_box_use_after_free.lore", "E0301"},
      {"err_borrow_mutation.lore", "E0302"},
      {"err_mut_receiver_immutable.lore", "E0302"},
      {"err_mut_receiver_borrowed.lore", "E0302"},
      {"err_linear_unconsumed.lore", "E0303"},
      {"err_linear_double.lore", "E0304"},
      {"err_view_escape.lore", "E0305"},
      {"err_uninit.lore", "E0306"},
      {"valid_guard.lore", NULL},
      {"err_guard_move.lore", "E0307"},
      {"err_guard_escape.lore", "E0307"},
      {"err_guard_copy.lore", "E0307"},
      {"err_guard_double_unlock.lore", "E0304"},
      {"err_guard_use_after_unlock.lore", "E0304"},
      {"err_drop_self_borrow.lore", "E0302"},
      {"err_drop_move_self.lore", "E0200"},
      {"../frontend/valid.lore", NULL},
      {"../conformance/hello.lore", NULL},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    char path[512];
    (void)snprintf(path, sizeof(path), "%s/%s", dir, cases[i].name);
    char *buf = NULL;
    size_t len = 0;
    int okread = read_file(path, &buf, &len);
    g_checks++;
    if (!okread) {
      g_failures++;
      fprintf(stderr, "FAIL cannot read fixture %s\n", path);
      continue;
    }
    LangOwnResult res;
    lang_own_result_init(&res);
    int rc = lang_own_check_source(path, buf, len, &res);
    if (cases[i].code == NULL) {
      g_checks++;
      if (rc != 0 || res.count != 0) {
        g_failures++;
        fprintf(stderr, "FAIL fixture %s expected ok, rc=%d count=%zu\n",
                path, rc, res.count);
        if (res.count > 0) {
          fprintf(stderr, "  first: %s at %lu:%lu: %s\n", res.diags[0].code,
                  (unsigned long)res.diags[0].span.line,
                  (unsigned long)res.diags[0].span.column,
                  res.diags[0].message);
        }
      }
    } else {
      int found = 0;
      for (size_t d = 0; d < res.count; d++) {
        if (strcmp(res.diags[d].code, cases[i].code) == 0) {
          found = 1;
        }
      }
      g_checks++;
      if (rc != 1 || !found) {
        g_failures++;
        fprintf(stderr, "FAIL fixture %s expected %s, rc=%d\n", path,
                cases[i].code, rc);
        for (size_t d = 0; d < res.count; d++) {
          fprintf(stderr, "  diag: %s\n", res.diags[d].code);
        }
      }
    }
    free(buf);
  }
}

static void test_module_api(void) {
  const char *src = "struct P { x: i32 }\n"
                    "fn take(move p: P) {}\n"
                    "fn bad(p: P) { take(move p); P q = p; }\n";
  LangDiag d;
  lang_diag_init(&d);
  LangModule *mod = NULL;
  int rc = lang_parse_source("mod.lore", src, strlen(src), &mod, &d);
  CHECK(rc == 0);
  if (rc == 0 && mod != NULL) {
    LangOwnResult res;
    lang_own_result_init(&res);
    int orc = lang_own_check_module(mod, "mod.lore", src, strlen(src), &res);
    CHECK(orc == 1);
    CHECK(res.count >= 1);
    if (res.count >= 1) {
      CHECK(strcmp(res.diags[0].code, "E0301") == 0);
    }
    lang_module_free(mod);
  }
  /* NULL module is a usage error. */
  LangOwnResult res2;
  CHECK(lang_own_check_module(NULL, "x", NULL, 0, &res2) == 2);
}

static void test_robustness(void) {
  /* Empty and comment-only input. */
  LangOwnResult res;
  CHECK(lang_own_check_source("empty.lore", "", 0, &res) == 0);
  CHECK(res.count == 0);
  CHECK(check_src("// only a comment\n/* block */\n", &res) == 0);
  /* NULL source with nonzero length is a usage error. */
  CHECK(lang_own_check_source("bad.lore", NULL, 3, &res) == 2);
  /* Syntax errors pass through the frontend diagnostic without crashing. */
  CHECK(check_src("fn broken( {", &res) == 1);
  CHECK(res.count >= 1);
  if (res.count >= 1) {
    CHECK(strncmp(res.diags[0].code, "E000", 4) == 0);
  }
  /* Multiple independent ownership errors are reported. */
  const char *two = "fn a() { i32 x; i32 y = x; }\n"
                    "fn b() { linear i32 h = 1; }\n";
  CHECK(check_src(two, &res) == 1);
  int saw_u = 0;
  int saw_l = 0;
  for (size_t i = 0; i < res.count; i++) {
    if (strcmp(res.diags[i].code, "E0306") == 0) {
      saw_u = 1;
    }
    if (strcmp(res.diags[i].code, "E0303") == 0) {
      saw_l = 1;
    }
  }
  CHECK(saw_u);
  CHECK(saw_l);
  /* Deeply nested valid blocks. */
  size_t depth = 48;
  size_t cap = depth * 12u + 128u;
  char *buf = (char *)malloc(cap);
  CHECK(buf != NULL);
  if (buf != NULL) {
    size_t used = 0;
    const char *pre = "fn deep(c: bool) { ";
    memcpy(buf, pre, strlen(pre));
    used += strlen(pre);
    for (size_t i = 0; i < depth; i++) {
      const char *one = "if c { ";
      memcpy(buf + used, one, strlen(one));
      used += strlen(one);
    }
    const char *mid = "i32 x = 1;";
    memcpy(buf + used, mid, strlen(mid));
    used += strlen(mid);
    for (size_t i = 0; i < depth; i++) {
      buf[used++] = '}';
    }
    buf[used++] = '}';
    buf[used] = '\0';
    CHECK(check_src(buf, &res) == 0);
    free(buf);
  }
  /* Span line/column are accurate for a simple diagnostic. */
  const char *span_src = "fn f() {\n"
                         "    i32 x;\n"
                         "    i32 y = x;\n"
                         "}\n";
  CHECK(check_src(span_src, &res) == 1);
  if (res.count >= 1) {
    CHECK(strcmp(res.diags[0].code, "E0306") == 0);
    CHECK(res.diags[0].span.line == 3);
    CHECK(res.diags[0].span.column >= 1);
  }
}

static void test_json_and_file_cli(const char *dir) {
  char valid_path[512];
  char err_path[512];
  (void)snprintf(valid_path, sizeof(valid_path), "%s/valid_linear.lore", dir);
  (void)snprintf(err_path, sizeof(err_path), "%s/err_use_after_move.lore", dir);

  /* Valid through file API: rc 0, JSON has empty diagnostics. */
  char out[8192];
  CaptureCtx ctx;
  ctx.path = valid_path;
  ctx.json = 1;
  out[0] = '\0';
  int rc = capture_stream(stdout, captured_own_file, &ctx, out, sizeof(out));
  CHECK(rc == 0);
  CHECK(json_valid(out));
  CHECK(strstr(out, "\"schema_version\":1") != NULL);
  CHECK(strstr(out, "\"diagnostics\":[]") != NULL);

  /* Error via JSON: valid document, code, file, positions, severity. */
  ctx.path = err_path;
  ctx.json = 1;
  out[0] = '\0';
  rc = capture_stream(stdout, captured_own_file, &ctx, out, sizeof(out));
  CHECK(rc == 1);
  CHECK(json_valid(out));
  CHECK(strstr(out, "\"schema_version\":1") != NULL);
  CHECK(strstr(out, "\"code\":\"E0301\"") != NULL);
  CHECK(strstr(out, "err_use_after_move.lore") != NULL);
  CHECK(strstr(out, "\"line\":") != NULL);
  CHECK(strstr(out, "\"column\":") != NULL);
  CHECK(strstr(out, "\"severity\":\"error\"") != NULL);

  /* Human error rendering. */
  ctx.path = err_path;
  ctx.json = 0;
  out[0] = '\0';
  rc = capture_stream(stderr, captured_own_file, &ctx, out, sizeof(out));
  CHECK(rc == 1);
  CHECK(strstr(out, "err_use_after_move.lore:") != NULL);
  CHECK(strstr(out, "[E0301]") != NULL);
  CHECK(strstr(out, "^") != NULL);

  /* Valid human mode is silent. */
  ctx.path = valid_path;
  ctx.json = 0;
  out[0] = '\0';
  rc = capture_stream(stdout, captured_own_file, &ctx, out, sizeof(out));
  CHECK(rc == 0);
  CHECK(out[0] == '\0');

  /* Missing file is a usage/IO error (2). */
  ctx.path = "/nonexistent/lang/ownership/nope.lore";
  ctx.json = 0;
  out[0] = '\0';
  rc = capture_stream(stderr, captured_own_file, &ctx, out, sizeof(out));
  CHECK(rc == 2);
  CHECK(strstr(out, "cannot read") != NULL);
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : "tests/ownership";
  test_valid_programs();
  test_move_and_linear_errors();
  test_native_markers();
  test_borrow_errors();
  test_view_escape_and_uninit();
  test_fixtures(dir);
  test_concurrency_marker_fixtures(dir);
  test_module_api();
  test_robustness();
  test_json_and_file_cli(dir);
  if (g_failures != 0) {
    fprintf(stderr, "%d/%d checks failed\n", g_failures, g_checks);
    return 1;
  }
  printf("ownership tests: %d checks passed\n", g_checks);
  return 0;
}
