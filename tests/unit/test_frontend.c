/* Standalone unit tests for the Lang frontend (lexer/parser/sema).
 *
 * Build (from lang/):
 *   cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
 *      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
 *      -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
 *      -fno-common -Werror=implicit-function-declaration -Werror \
 *      tests/unit/test_frontend.c src/frontend/diag.c src/frontend/lexer.c \
 *      src/frontend/ast.c src/frontend/parser.c src/frontend/sema.c \
 *      src/frontend/frontend.c -o build/frontend_tests
 *   ./build/frontend_tests [fixture_dir]
 *
 * Default fixture_dir is "tests/frontend". */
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

#define CHECK_STR(got, want)                                                  \
  do {                                                                        \
    const char *g_ = (got);                                                   \
    const char *w_ = (want);                                                  \
    g_checks++;                                                               \
    if (g_ == NULL || strcmp(g_, w_) != 0) {                                  \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: got \"%s\", want \"%s\"\n", __FILE__,      \
              __LINE__, g_ != NULL ? g_ : "(null)", w_);                      \
    }                                                                         \
  } while (0)

#define CHECK_EQ_U64(got, want)                                               \
  do {                                                                        \
    uint64_t g_ = (uint64_t)(got);                                            \
    uint64_t w_ = (uint64_t)(want);                                           \
    g_checks++;                                                               \
    if (g_ != w_) {                                                           \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: got %llu, want %llu\n", __FILE__,          \
              __LINE__, (unsigned long long)g_, (unsigned long long)w_);      \
    }                                                                         \
  } while (0)

static const char *g_fixture_dir = "tests/frontend";

static void fixture_path(char *buf, size_t cap, const char *name) {
  (void)snprintf(buf, cap, "%s/%s", g_fixture_dir, name);
}

static int expect_error(const char *src, const char *code) {
  LangDiag d;
  lang_diag_init(&d);
  int rc = lang_check_source("test.lore", src, strlen(src), &d);
  int ok = (rc == 1) && d.has_error && strcmp(d.code, code) == 0;
  g_checks++;
  if (!ok) {
    g_failures++;
    fprintf(stderr,
            "FAIL expect_error(%s): rc=%d code=%s msg=\"%s\" src=\"%s\"\n",
            code, rc, d.has_error ? d.code : "(none)", d.message, src);
  }
  return ok;
}

static int expect_ok(const char *src) {
  LangDiag d;
  lang_diag_init(&d);
  int rc = lang_check_source("test.lore", src, strlen(src), &d);
  g_checks++;
  if (rc != 0) {
    g_failures++;
    fprintf(stderr, "FAIL expect_ok: rc=%d %s at %lu:%lu: %s\n", rc,
            d.has_error ? d.code : "(none)", (unsigned long)d.span.line,
            (unsigned long)d.span.column, d.message);
  }
  return rc == 0;
}

static int expect_lex_error_buf(const char *src, size_t len) {
  LangToken *toks = NULL;
  size_t n = 0;
  LangDiag d;
  lang_diag_init(&d);
  int rc = lang_lex_all(src, len, "lex.lore", &toks, &n, &d);
  int ok = (rc == 1) && d.has_error && strcmp(d.code, "E0001") == 0;
  g_checks++;
  if (!ok) {
    g_failures++;
    fprintf(stderr, "FAIL expect_lex_error: rc=%d code=%s msg=\"%s\"\n", rc,
            d.has_error ? d.code : "(none)", d.message);
  }
  lang_tokens_free(toks);
  return ok;
}

/* ---- minimal JSON validator used by the JSON output test -------------- */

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

/* ---- lexer tests ------------------------------------------------------ */

static void test_lexer(void) {
  const char *src =
      "\xEF\xBB\xBF// line comment\n"
      "/* outer /* inner */ still */\n"
      "fn f() -> i32 { return 0x1F + 0b10 + 0o7 + 1_000 + 42i64 + 3.5f32 + "
      "1e3; }";
  LangToken *toks = NULL;
  size_t n = 0;
  LangDiag d;
  lang_diag_init(&d);
  int rc = lang_lex_all(src, strlen(src), "lex.lore", &toks, &n, &d);
  CHECK(rc == 0);
  CHECK(toks != NULL);
  if (rc == 0 && toks != NULL) {
    CHECK(n >= 22);
    CHECK(toks[0].kind == LANG_TOK_KW_FN);
    CHECK_EQ_U64(toks[0].line, 3);
    CHECK_EQ_U64(toks[0].column, 1);
    CHECK_EQ_U64(toks[0].offset,
                 (uint64_t)(strstr(src, "fn f") - src));
    CHECK(toks[1].kind == LANG_TOK_IDENT);
    CHECK_EQ_U64(toks[8].kind, LANG_TOK_INT);
    CHECK_EQ_U64(toks[8].int_value, 0x1F);
    CHECK_EQ_U64(toks[10].int_value, 2);
    CHECK_EQ_U64(toks[12].int_value, 7);
    CHECK_EQ_U64(toks[14].int_value, 1000);
    CHECK_EQ_U64(toks[16].int_value, 42);
    CHECK(toks[16].int_suffix == LANG_INT_SUFFIX_I64);
    CHECK(toks[18].kind == LANG_TOK_FLOAT);
    CHECK(toks[18].float_suffix == LANG_FLOAT_SUFFIX_F32);
    CHECK(toks[20].kind == LANG_TOK_FLOAT);
    CHECK(toks[n - 1].kind == LANG_TOK_EOF);
  }
  lang_tokens_free(toks);

  /* UTF-8 columns count scalars; CRLF is one line break. */
  const char *s2 = "/*é*/ fn";
  lang_diag_init(&d);
  toks = NULL;
  n = 0;
  rc = lang_lex_all(s2, strlen(s2), "lex.lore", &toks, &n, &d);
  CHECK(rc == 0);
  if (rc == 0 && toks != NULL) {
    CHECK(toks[0].kind == LANG_TOK_KW_FN);
    CHECK_EQ_U64(toks[0].line, 1);
    CHECK_EQ_U64(toks[0].column, 7);
  }
  lang_tokens_free(toks);

  const char *s3 = "fn\r\nf";
  lang_diag_init(&d);
  toks = NULL;
  n = 0;
  rc = lang_lex_all(s3, strlen(s3), "lex.lore", &toks, &n, &d);
  CHECK(rc == 0);
  if (rc == 0 && toks != NULL) {
    CHECK(toks[1].kind == LANG_TOK_IDENT);
    CHECK_EQ_U64(toks[1].line, 2);
    CHECK_EQ_U64(toks[1].column, 1);
    CHECK_EQ_U64(toks[1].offset, 4);
  }
  lang_tokens_free(toks);

  /* Invalid tokens / unterminated strings / comments / NUL / bad UTF-8. */
  expect_lex_error_buf("fn f() { str s = \"oops; }", strlen("fn f() { str s = \"oops; }"));
  expect_lex_error_buf("/* unterminated", strlen("/* unterminated"));
  expect_lex_error_buf("fn f() { $ }", strlen("fn f() { $ }"));
  expect_lex_error_buf("fn f() { 1_ }", strlen("fn f() { 1_ }"));
  expect_lex_error_buf("fn f() { 0x }", strlen("fn f() { 0x }"));
  expect_lex_error_buf("fn f() { 1e }", strlen("fn f() { 1e }"));
  expect_lex_error_buf("fn f() { \"\\q\"; }", strlen("fn f() { \"\\q\"; }"));
  const char nul_src[] = {'f', 'n', '\0', ' '};
  expect_lex_error_buf(nul_src, sizeof(nul_src));
  const char bad_utf8[] = {(char)0xC0, (char)0xAF};
  expect_lex_error_buf(bad_utf8, sizeof(bad_utf8));
  expect_error("fn f() -> i32 { return --; }", "E0002");

  const char *escape_src =
      "fn f() { str s = \"a\\n\\t\\\\\\\"\\x41\\u{42}\"; }";
  CHECK(expect_ok(escape_src));

  /* Character literals are integer literals of the code point; `'label`
   * stays a loop-label sigil. */
  CHECK(expect_ok("fn f() -> i32 { i32 a = 'A'; u8 b = '\\n';"
                  " i32 c = '\\x41' + '\\u{1F600}'; i32 q = '\\'';"
                  " u8 z = 'z'u8; return a + c + q + (b as i32) + (z as i32); }"));
  CHECK(expect_ok("fn f() { i32 s = 0; outer: for x in [1, 2] {"
                  " if x == 1 { continue outer; } s = s + x; } }"));
  expect_error("fn f() { i32 x = ''; }", "E0001");
  expect_error("fn f() { i32 x = 'ab'; }", "E0001");
  expect_error("fn f() { i32 x = '\\q'; }", "E0001");

  /* Byte strings desugar to u8[N] array literals with byte escapes. */
  CHECK(expect_ok("fn f() -> u8 { u8[4] b = b\"A\\n\\x00\\xff\";"
                  " return b[0]; }"));
  CHECK(expect_ok("fn f() -> u8 { u8[3] b = b\"\\u{20AC}\"; return b[2]; }"));
  CHECK(expect_ok("fn f() { u8[0] b = b\"\"; }"));
  expect_error("fn f() { u8[2] b = b\"abc\"; }", "E0200");
  expect_error("fn f() { str s = b\"abc\"; }", "E0200");
  expect_error("fn f(s: str) { match s { b\"a\" => {} _ => {} } }", "E0001");

  /* Interpolated strings: one STRING token, desugared by the parser. */
  const char *interp = "$\"a{\"}\"}{'}'}{{\" x";
  lang_diag_init(&d);
  toks = NULL;
  n = 0;
  rc = lang_lex_all(interp, strlen(interp), "lex.lore", &toks, &n, &d);
  CHECK(rc == 0);
  if (rc == 0 && toks != NULL) {
    CHECK_EQ_U64(n, 3);
    CHECK(toks[0].kind == LANG_TOK_STRING);
    CHECK(toks[0].is_interpolated == 1);
    CHECK_EQ_U64(toks[0].length, strlen(interp) - 2u);
  }
  lang_tokens_free(toks);
  CHECK(expect_ok("fn f(a: i32, b: bool, s: str) -> str {"
                  " return $\"{a}{b}{s}{$\"{a + 1}\"}\\u{41}{{}}\"; }"));
  CHECK(expect_ok("fn f() -> str { return $\"\"; }"));
  CHECK(expect_ok("fn g[T](x: T) -> str { return $\"{x}\"; }"
                  "fn f() -> str { return g(1u8); }"));
  expect_error("fn g[T](x: T) -> str { return $\"{x}\"; }"
               "fn f() -> str { return g(1.5f32); }", "E0200");
  expect_error("fn f() -> str { return $\"{}\"; }", "E0001");
  expect_error("fn f() -> str { return $\"{1\"; }", "E0001");
  expect_error("fn f() -> str { return $\"1}\"; }", "E0001");
  expect_error("fn f() -> str { return $\"{1 2}\"; }", "E0001");
  expect_error("fn f() -> str { return $\"{1 /* c */}\"; }", "E0001");
  expect_error("fn f() -> str { return $\"{1.5f32}\"; }", "E0200");
  expect_error("fn f() -> str { return $\"{[1, 2]}\"; }", "E0200");
  /* Format specifiers: alignment, zero, width, precision, bases, f64. */
  CHECK(expect_ok("fn f(a: i32, x: f64, s: str, b: bool) -> str {"
                  " return $\"{a:05}|{a:<6}|{a:^6}|{a:.4d}|{a:x}|{a:X}|"
                  "{a:b}|{a:o}|{x}|{x:.3f}|{x:.2}|{x:f}|{s:>8}|{b:<6}\"; }"));
  expect_error("fn f(a: i32) -> str { return $\"{a:04zz}\"; }", "E0001");
  expect_error("fn f(a: i32) -> str { return $\"{a:}\"; }", "E0001");
  expect_error("fn f(a: i32) -> str { return $\"{a:<05}\"; }", "E0001");
  expect_error("fn f(a: i32) -> str { return $\"{a:.f}\"; }", "E0001");
  expect_error("fn f(a: i32) -> str { return $\"{a:.2f}\"; }", "E0200");
  expect_error("fn f(x: f64) -> str { return $\"{x:d}\"; }", "E0200");
  expect_error("fn f(x: f64) -> str { return $\"{x:.10f}\"; }", "E0001");
  expect_error("fn f(s: str) -> str { return $\"{s:d}\"; }", "E0200");
  expect_error("fn f(s: str) -> str { return $\"{s:.2}\"; }", "E0001");
  expect_error("fn f(b: bool) -> str { return $\"{b:05}\"; }", "E0200");
  expect_error("fn f() -> str { return $\"{nope}\"; }", "E0100");
  expect_error("fn f(s: str) { match s { $\"a\" => {} _ => {} } }", "E0001");
  expect_error("extern $\"lang\" fn f() -> i32;", "E0001");

  /* Diagnostics inside a hole point at the hole, counting UTF-8 scalars. */
  const char *bad_hole = "fn f() -> str {\n  return $\"é{nope}\";\n}";
  lang_diag_init(&d);
  rc = lang_check_source("interp.lore", bad_hole, strlen(bad_hole), &d);
  CHECK(rc == 1);
  CHECK_EQ_U64(d.span.line, 2);
  CHECK_EQ_U64(d.span.column, 14);
  CHECK_EQ_U64(d.span.offset, (uint64_t)(strstr(bad_hole, "nope") - bad_hole));
}

/* ---- parser / AST tests ----------------------------------------------- */

static LangModule *parse_module_ok(const char *src) {
  LangDiag d;
  lang_diag_init(&d);
  LangModule *mod = NULL;
  int rc = lang_parse_source("parse.lore", src, strlen(src), &mod, &d);
  g_checks++;
  if (rc != 0) {
    g_failures++;
    fprintf(stderr, "FAIL parse: rc=%d %s at %lu:%lu: %s\n", rc,
            d.has_error ? d.code : "(none)", (unsigned long)d.span.line,
            (unsigned long)d.span.column, d.message);
    return NULL;
  }
  return mod;
}

static void test_precedence(void) {
  LangModule *mod = parse_module_ok(
      "fn f() -> i32 { return 1 + 2 * 3 - 4 / 2; }");
  CHECK(mod != NULL);
  if (mod != NULL) {
    LangExpr *e = mod->items[0]->as.fn.body->stmts[0]->as.return_stmt.value;
    CHECK(e != NULL && e->kind == LANG_EXPR_BINARY);
    if (e != NULL && e->kind == LANG_EXPR_BINARY) {
      CHECK(e->as.binary.op == LANG_BIN_SUB);
      LangExpr *lhs = e->as.binary.lhs;
      CHECK(lhs->kind == LANG_EXPR_BINARY &&
            lhs->as.binary.op == LANG_BIN_ADD);
      if (lhs->kind == LANG_EXPR_BINARY) {
        CHECK(lhs->as.binary.lhs->kind == LANG_EXPR_INT);
        CHECK(lhs->as.binary.lhs->as.int_lit.value == 1);
        LangExpr *mul = lhs->as.binary.rhs;
        CHECK(mul->kind == LANG_EXPR_BINARY &&
              mul->as.binary.op == LANG_BIN_MUL);
      }
      LangExpr *rhs = e->as.binary.rhs;
      CHECK(rhs->kind == LANG_EXPR_BINARY &&
            rhs->as.binary.op == LANG_BIN_DIV);
    }
  }
  lang_module_free(mod);

  mod = parse_module_ok("fn f() -> i32 { return 1 - 2 - 3; }");
  CHECK(mod != NULL);
  if (mod != NULL) {
    LangExpr *e = mod->items[0]->as.fn.body->stmts[0]->as.return_stmt.value;
    CHECK(e->kind == LANG_EXPR_BINARY && e->as.binary.op == LANG_BIN_SUB);
    CHECK(e->as.binary.lhs->kind == LANG_EXPR_BINARY &&
          e->as.binary.lhs->as.binary.op == LANG_BIN_SUB);
    CHECK(e->as.binary.lhs->as.binary.lhs->as.int_lit.value == 1);
    CHECK(e->as.binary.lhs->as.binary.rhs->as.int_lit.value == 2);
    CHECK(e->as.binary.rhs->as.int_lit.value == 3);
  }
  lang_module_free(mod);

  mod = parse_module_ok(
      "fn f(a: bool, b: bool, c: i32, d: i32) -> bool { return a || b && "
      "c == d; }");
  CHECK(mod != NULL);
  if (mod != NULL) {
    LangExpr *e = mod->items[0]->as.fn.body->stmts[0]->as.return_stmt.value;
    CHECK(e->kind == LANG_EXPR_BINARY && e->as.binary.op == LANG_BIN_OR);
    LangExpr *and_e = e->as.binary.rhs;
    CHECK(and_e->kind == LANG_EXPR_BINARY &&
          and_e->as.binary.op == LANG_BIN_AND);
    CHECK(and_e->as.binary.rhs->kind == LANG_EXPR_BINARY &&
          and_e->as.binary.rhs->as.binary.op == LANG_BIN_EQ);
  }
  lang_module_free(mod);

  mod = parse_module_ok(
      "fn f() { i32 x = 0; x = x = 1; }");
  CHECK(mod != NULL);
  if (mod != NULL) {
    LangStmt *st = mod->items[0]->as.fn.body->stmts[1];
    CHECK(st->kind == LANG_STMT_EXPR);
    LangExpr *e = st->as.expr_stmt.expr;
    CHECK(e->kind == LANG_EXPR_ASSIGN);
    CHECK(e->as.assign.target->kind == LANG_EXPR_IDENT);
    CHECK(e->as.assign.value->kind == LANG_EXPR_ASSIGN);
  }
  lang_module_free(mod);

  mod = parse_module_ok(
      "fn f() { i32 x = 1; x += 2; x -= 3; x *= 4; x /= 5; x %= 6; }");
  CHECK(mod != NULL);
  if (mod != NULL) {
    static const LangBinaryOp want_ops[5] = {
        LANG_BIN_ADD, LANG_BIN_SUB, LANG_BIN_MUL, LANG_BIN_DIV, LANG_BIN_MOD};
    for (size_t i = 0; i < 5; i++) {
      LangStmt *st = mod->items[0]->as.fn.body->stmts[i + 1u];
      CHECK(st->kind == LANG_STMT_EXPR);
      LangExpr *e = st->as.expr_stmt.expr;
      CHECK(e->kind == LANG_EXPR_ASSIGN);
      if (e->kind == LANG_EXPR_ASSIGN) {
        CHECK(e->as.assign.target->kind == LANG_EXPR_IDENT);
        LangExpr *v = e->as.assign.value;
        CHECK(v->kind == LANG_EXPR_BINARY && v->as.binary.op == want_ops[i]);
        CHECK(v->as.binary.lhs->kind == LANG_EXPR_IDENT);
        CHECK(v->as.binary.rhs->kind == LANG_EXPR_INT);
      }
    }
  }
  lang_module_free(mod);

  mod = parse_module_ok(
      "fn f() -> i32 { return -a * !b + ~c * 2; }");
  CHECK(mod != NULL);
  if (mod != NULL) {
    LangExpr *e = mod->items[0]->as.fn.body->stmts[0]->as.return_stmt.value;
    CHECK(e->kind == LANG_EXPR_BINARY && e->as.binary.op == LANG_BIN_ADD);
    LangExpr *mul = e->as.binary.lhs;
    CHECK(mul->kind == LANG_EXPR_BINARY && mul->as.binary.op == LANG_BIN_MUL);
    CHECK(mul->as.binary.lhs->kind == LANG_EXPR_UNARY &&
          mul->as.binary.lhs->as.unary.op == LANG_UN_NEG);
    CHECK(mul->as.binary.rhs->kind == LANG_EXPR_UNARY &&
          mul->as.binary.rhs->as.unary.op == LANG_UN_NOT);
    LangExpr *mul2 = e->as.binary.rhs;
    CHECK(mul2->kind == LANG_EXPR_BINARY &&
          mul2->as.binary.op == LANG_BIN_MUL);
    CHECK(mul2->as.binary.lhs->kind == LANG_EXPR_UNARY &&
          mul2->as.binary.lhs->as.unary.op == LANG_UN_BITNOT);
  }
  lang_module_free(mod);

  mod = parse_module_ok("fn f() -> i32 { return a << 1 + 2; }");
  CHECK(mod != NULL);
  if (mod != NULL) {
    LangExpr *e = mod->items[0]->as.fn.body->stmts[0]->as.return_stmt.value;
    CHECK(e->kind == LANG_EXPR_BINARY && e->as.binary.op == LANG_BIN_SHL);
    CHECK(e->as.binary.rhs->kind == LANG_EXPR_BINARY &&
          e->as.binary.rhs->as.binary.op == LANG_BIN_ADD);
  }
  lang_module_free(mod);
}

static void test_parser_syntax(void) {
  /* Generic parameters with bounds, mut/move params, explicit type args. */
  LangModule *mod = parse_module_ok(
      "fn map[T: Copy + Send, U](mut a: T, move b: U) -> T { return a; }");
  CHECK(mod != NULL);
  if (mod != NULL) {
    LangItem *it = mod->items[0];
    CHECK(it->kind == LANG_ITEM_FN);
    CHECK_EQ_U64(it->n_generics, 2);
    if (it->n_generics == 2) {
      CHECK_STR(it->generics[0].name, "T");
      CHECK_EQ_U64(it->generics[0].n_bounds, 2);
      CHECK_STR(it->generics[0].bounds[0].path.parts[0], "Copy");
      CHECK_STR(it->generics[0].bounds[1].path.parts[0], "Send");
      CHECK_STR(it->generics[1].name, "U");
      CHECK_EQ_U64(it->generics[1].n_bounds, 0);
    }
    CHECK_EQ_U64(it->as.fn.n_params, 2);
    CHECK(it->as.fn.params[0].is_mut == 1);
    CHECK(it->as.fn.params[1].is_move == 1);
    CHECK(it->as.fn.return_type != NULL &&
          it->as.fn.return_type->kind == LANG_TYPE_NAMED);
  }
  lang_module_free(mod);
  CHECK(expect_ok("fn map[T: Copy + Send, U](mut a: T, move b: U) -> T "
                  "{ return a; }"));

  mod = parse_module_ok(
      "fn f() -> i32 { return id[i64](1, 2); }");
  CHECK(mod != NULL);
  if (mod != NULL) {
    LangExpr *e = mod->items[0]->as.fn.body->stmts[0]->as.return_stmt.value;
    CHECK(e->kind == LANG_EXPR_CALL);
    CHECK_EQ_U64(e->as.call.n_type_args, 1);
    CHECK_EQ_U64(e->as.call.n_args, 2);
    CHECK(e->as.call.callee->kind == LANG_EXPR_IDENT);
    CHECK(e->as.call.type_args[0]->kind == LANG_TYPE_I64);
  }
  lang_module_free(mod);

  /* Indexing, field access, paths, arrays, nested struct/enum/match. */
  mod = parse_module_ok(
      "pub struct S { a: i32, b: i32[2] }\n"
      "pub enum E { A, B(i32), C(i32, bool) }\n"
      "fn f(x: S) -> i32 { i32[2] arr = [1, 2]; return "
      "x.b[0] + arr[1] + Other::Thing; }\n"
      "fn g(v: E) { match v { E::A => { }, E::B => { }, _ => { } } }");
  CHECK(mod != NULL);
  if (mod != NULL) {
    CHECK_EQ_U64(mod->n_items, 4);
    LangItem *st = mod->items[0];
    LangItem *en = mod->items[1];
    CHECK(st->kind == LANG_ITEM_STRUCT && st->is_pub == 1);
    CHECK_EQ_U64(st->as.struct_decl.n_fields, 2);
    CHECK(en->kind == LANG_ITEM_ENUM && en->is_pub == 1);
    CHECK_EQ_U64(en->as.enum_decl.n_variants, 3);
    CHECK_EQ_U64(en->as.enum_decl.variants[0].n_payload, 0);
    CHECK_EQ_U64(en->as.enum_decl.variants[1].n_payload, 1);
    CHECK_EQ_U64(en->as.enum_decl.variants[2].n_payload, 2);
    LangExpr *e = mod->items[2]->as.fn.body->stmts[1]->as.return_stmt.value;
    CHECK(e->kind == LANG_EXPR_BINARY);
    LangStmt *m = mod->items[3]->as.fn.body->stmts[0];
    CHECK(m->kind == LANG_STMT_MATCH);
    CHECK_EQ_U64(m->as.match_stmt.n_arms, 3);
    CHECK(m->as.match_stmt.arms[0].pattern.kind == LANG_PAT_PATH);
    CHECK(m->as.match_stmt.arms[2].pattern.kind == LANG_PAT_WILD);
  }
  lang_module_free(mod);

  /* Valid fixture parses into the expected top-level structure. */
  char vpath[512];
  fixture_path(vpath, sizeof(vpath), "valid.lore");
  LangDiag d;
  lang_diag_init(&d);
  LangModule *vmod = NULL;
  int rc = lang_parse_file(vpath, &vmod, &d);
  CHECK(rc == 0);
  if (rc == 0 && vmod != NULL) {
    CHECK(vmod->n_imports == 1);
    CHECK(vmod->n_items >= 12);
    int found_struct = 0;
    int found_enum = 0;
    int found_test = 0;
    int found_match = 0;
    for (size_t i = 0; i < vmod->n_items; i++) {
      LangItem *it = vmod->items[i];
      if (it->kind == LANG_ITEM_STRUCT) {
        found_struct = 1;
      } else if (it->kind == LANG_ITEM_ENUM) {
        found_enum = 1;
      } else if (it->kind == LANG_ITEM_TEST) {
        found_test = 1;
      } else if (it->kind == LANG_ITEM_FN && it->as.fn.body != NULL) {
        for (size_t s = 0; s < it->as.fn.body->count; s++) {
          if (it->as.fn.body->stmts[s]->kind == LANG_STMT_MATCH) {
            found_match = 1;
          }
        }
      }
    }
    CHECK(found_struct == 1);
    CHECK(found_enum == 1);
    CHECK(found_test == 1);
    CHECK(found_match == 1);
  }
  lang_module_free(vmod);
}

static void test_pattern_ast_and_sema(void) {
  /* Nested payload patterns and decoded string literal patterns. */
  const char *src =
      "enum Outer { Wrap(Inner), Plain }\n"
      "enum Inner { Pair(bool, str), Solo(i32) }\n"
      "fn f(o: Outer, s: str) {\n"
      "  match o {\n"
      "    Outer::Wrap(Inner::Pair(true, s)) => { },\n"
      "    Outer::Wrap(Inner::Solo(v)) => { },\n"
      "    Outer::Plain => { },\n"
      "  }\n"
      "  match s { \"a\\nb\" => { }, \"\\x41\" => { }, _ => { } }\n"
      "}\n";
  LangModule *mod = parse_module_ok(src);
  CHECK(mod != NULL);
  if (mod != NULL) {
    CHECK_EQ_U64(mod->n_items, 3);
    LangItem *fn = mod->items[2];
    CHECK(fn->kind == LANG_ITEM_FN);
    CHECK_EQ_U64(fn->as.fn.body->count, 2);
    LangStmt *m1 = fn->as.fn.body->stmts[0];
    CHECK(m1->kind == LANG_STMT_MATCH);
    CHECK_EQ_U64(m1->as.match_stmt.n_arms, 3);
    LangPattern *p0 = &m1->as.match_stmt.arms[0].pattern;
    CHECK(p0->kind == LANG_PAT_PATH);
    CHECK_EQ_U64(p0->path.count, 2);
    CHECK_STR(p0->path.parts[0], "Outer");
    CHECK_STR(p0->path.parts[1], "Wrap");
    CHECK_EQ_U64(p0->n_subpatterns, 1);
    if (p0->n_subpatterns == 1) {
      LangPattern *p1 = &p0->subpatterns[0];
      CHECK(p1->kind == LANG_PAT_PATH);
      CHECK_EQ_U64(p1->n_subpatterns, 2);
      if (p1->n_subpatterns == 2) {
        CHECK(p1->subpatterns[0].kind == LANG_PAT_BOOL);
        CHECK(p1->subpatterns[0].bool_value == 1);
        CHECK(p1->subpatterns[1].kind == LANG_PAT_IDENT);
        CHECK_STR(p1->subpatterns[1].name, "s");
      }
    }
    LangPattern *p2 = &m1->as.match_stmt.arms[1].pattern;
    CHECK(p2->kind == LANG_PAT_PATH);
    CHECK_EQ_U64(p2->n_subpatterns, 1);
    if (p2->n_subpatterns == 1) {
      LangPattern *p2n = &p2->subpatterns[0];
      CHECK(p2n->kind == LANG_PAT_PATH);
      CHECK_EQ_U64(p2n->n_subpatterns, 1);
      if (p2n->n_subpatterns == 1) {
        CHECK(p2n->subpatterns[0].kind == LANG_PAT_IDENT);
        CHECK_STR(p2n->subpatterns[0].name, "v");
      }
    }
    LangPattern *p3 = &m1->as.match_stmt.arms[2].pattern;
    CHECK(p3->kind == LANG_PAT_PATH);
    CHECK_EQ_U64(p3->n_subpatterns, 0);

    LangStmt *m2 = fn->as.fn.body->stmts[1];
    CHECK(m2->kind == LANG_STMT_MATCH);
    CHECK_EQ_U64(m2->as.match_stmt.n_arms, 3);
    LangPattern *s0 = &m2->as.match_stmt.arms[0].pattern;
    CHECK(s0->kind == LANG_PAT_STRING);
    CHECK_EQ_U64(s0->string_length, 3);
    CHECK(s0->string_data != NULL && s0->string_data[0] == 'a' &&
          s0->string_data[1] == '\n' && s0->string_data[2] == 'b');
    LangPattern *s1 = &m2->as.match_stmt.arms[1].pattern;
    CHECK(s1->kind == LANG_PAT_STRING);
    CHECK_EQ_U64(s1->string_length, 1);
    CHECK(s1->string_data != NULL && s1->string_data[0] == 'A');
    CHECK(m2->as.match_stmt.arms[2].pattern.kind == LANG_PAT_WILD);
  }
  lang_module_free(mod);

  /* Concrete Option/Result-shaped enums and nested payload patterns. */
  CHECK(expect_ok(
      "enum Option { None, Some(i32) }\n"
      "enum Result { Ok(i32), Err(str) }\n"
      "enum Shape { Empty, Circle(i32), Rect(i32, i32) }\n"
      "fn o(o: Option) -> i32 { match o { Option::None => { return 0; }, "
      "Option::Some(x) => { return x; } } return -1; }\n"
      "fn r(r: Result) -> i32 { match r { Result::Ok(x) => { return x; }, "
      "Result::Err(e) if e == \"bad\" => { return 1; }, "
      "Result::Err(_) => { return 2; } } return -1; }\n"
      "fn s(s: Shape) -> i32 { match s { Shape::Empty => { return 0; }, "
      "Shape::Circle(x) => { return x; }, "
      "Shape::Rect(w, 0) => { return w; }, "
      "Shape::Rect(w, h,) => { return w + h; } } return -1; }\n"));
  CHECK(expect_ok(
      "enum Outer { Wrap(Inner), Plain }\n"
      "enum Inner { Pair(bool, str), Solo(i32) }\n"
      "fn f(o: Outer) -> i32 { match o { "
      "Outer::Wrap(Inner::Pair(true, s)) => { return str_len(s) as i32; }, "
      "Outer::Wrap(Inner::Pair(false, _)) => { return 0; }, "
      "Outer::Wrap(Inner::Solo(v)) => { return v; }, "
      "Outer::Plain => { return 1; } } return -1; }\n"));
  /* Frontend payload type substitution for generic enum instantiations. */
  CHECK(expect_ok(
      "enum Opt[T] { None, Some(T) }\n"
      "fn f(o: Opt[i32]) -> i32 { match o { Opt::None => { return 0; }, "
      "Opt::Some(x) => { return x; } } return -1; }\n"));
  /* String literal patterns and payload string sub-patterns. */
  CHECK(expect_ok(
      "enum Msg { Text(str), Empty }\n"
      "fn f(s: str, m: Msg) -> i32 { "
      "match s { \"\" => { return 0; }, \"a\\nb\" => { return 1; }, "
      "\"\\x41\" => { return 2; }, _ => { return 3; } } "
      "match m { Msg::Text(\"hi\") => { return 4; }, "
      "Msg::Text(t) => { return str_len(t) as i32; }, "
      "Msg::Empty => { return 5; } } return -1; }\n"));
  /* Float literal patterns and nested positional struct patterns. */
  CHECK(expect_ok(
      "struct Point { x: i32, y: i32 }\n"
      "struct Rect { a: Point, b: Point }\n"
      "enum Shape { Dot(Point), Empty }\n"
      "fn f(x: f64, y: f32, r: Rect, s: Shape) -> i32 { "
      "match x { 1.5 => { return 1; }, 0.0 => { return 0; }, _ => { return 2; } } "
      "match y { 1.5f32 => { return 3; }, _ => { return 4; } } "
      "match r { Rect(Point(1, 2), Point(3, 4)) => { return 5; }, "
      "Rect(a, Point(0, 0)) => { return a.x + a.y; }, "
      "Rect(_, _) => { return 6; } } "
      "match s { Shape::Dot(Point(0, 0)) => { return 7; }, "
      "Shape::Dot(Point(a, b)) => { return a + b; }, "
      "Shape::Empty => { return 8; } } return -1; }\n"));
  /* Float and struct pattern AST shapes. */
  {
    const char *psrc =
        "struct Point { x: i32, y: i32 }\n"
        "fn f(x: f64, p: Point) {\n"
        "  match x { 1.5 => { },\n"
        "    _ => { } }\n"
        "  match p { Point(1, y) => { },\n"
        "    _ => { } }\n"
        "}\n";
    LangModule *pmod = parse_module_ok(psrc);
    CHECK(pmod != NULL);
    if (pmod != NULL) {
      LangStmt *mf = pmod->items[1]->as.fn.body->stmts[0];
      LangStmt *mp = pmod->items[1]->as.fn.body->stmts[1];
      LangPattern *fp = &mf->as.match_stmt.arms[0].pattern;
      CHECK(fp->kind == LANG_PAT_FLOAT);
      CHECK(fp->float_value == 1.5);
      LangPattern *sp = &mp->as.match_stmt.arms[0].pattern;
      CHECK(sp->kind == LANG_PAT_STRUCT);
      CHECK_STR(sp->name, "Point");
      CHECK_EQ_U64(sp->n_subpatterns, 2);
      if (sp->n_subpatterns == 2) {
        CHECK(sp->subpatterns[0].kind == LANG_PAT_INT);
        CHECK(sp->subpatterns[0].int_value == 1);
        CHECK(sp->subpatterns[1].kind == LANG_PAT_IDENT);
        CHECK_STR(sp->subpatterns[1].name, "y");
      }
      lang_module_free(pmod);
    }
  }

  /* Pattern diagnostics: arity, type, enum mismatch, duplicate bindings,
   * and unsupported forms. */
  expect_error("enum E { A, B(i32, i32) }\n"
               "fn f(e: E) { match e { E::B(x) => { }, _ => { } } }",
               "E0201");
  expect_error("enum E { A }\n"
               "fn f(e: E) { match e { E::A(x) => { }, _ => { } } }",
               "E0201");
  expect_error("fn f(n: i32) { match n { \"x\" => { }, _ => { } } }",
               "E0200");
  expect_error("enum E { Flag(bool) }\n"
               "fn f(e: E) { match e { E::Flag(0) => { }, _ => { } } }",
               "E0200");
  expect_error("enum A { X }\nenum B { X }\n"
               "fn f(a: A) { match a { B::X => { }, _ => { } } }",
               "E0200");
  expect_error("enum E { B(i32, i32) }\n"
               "fn f(e: E) { match e { E::B(x, x) => { }, _ => { } } }",
               "E0100");
  expect_error("fn f(x: i32) { match x { 1.5 => { }, _ => { } } }",
               "E0200");
  expect_error("struct P { x: i32 }\n"
               "fn f(p: P) { match p { P(x, 0) => { } } }",
               "E0201");
  expect_error("struct P { x: i32, y: i32 }\n"
               "fn f(p: P) { match p { P(true, 0) => { }, _ => { } } }",
               "E0200");
  expect_error("fn f(x: i32) { match x { Unknown(x) => { }, _ => { } } }",
               "E0100");
  expect_error("enum E { B(i32) }\n"
               "fn f(e: E) { match e { E::B(x) => { }, E::Z => { } } }",
               "E0100");
}

static void test_linear_copy_markers(void) {
  const char *src =
      "linear struct Fd { h: linear i32 }\n"
      "linear enum Res { A, B(linear i32) }\n"
      "copy struct Pair { a: i32, b: bool }\n"
      "copy enum Flag { On, Off }\n"
      "linear type Ticket = i32;\n"
      "copy type CopyAlias = Pair;\n"
      "type Handle = linear i32;\n"
      "fn consume(h: linear i32, move r: linear Res) -> linear i32 {\n"
      "    linear i32 local = h;\n"
      "    linear i32[2] arr = [1, 2];\n"
      "    copy Pair p = local;\n"
      "    return local;\n"
      "}\n";
  LangModule *mod = parse_module_ok(src);
  CHECK(mod != NULL);
  if (mod != NULL) {
    CHECK_EQ_U64(mod->n_items, 8);

    LangItem *fd = mod->items[0];
    CHECK(fd->kind == LANG_ITEM_STRUCT);
    CHECK(fd->is_linear == 1 && fd->is_copy == 0);
    CHECK_EQ_U64(fd->span.line, 1);
    CHECK_EQ_U64(fd->span.column, 1);
    CHECK_EQ_U64(fd->span.offset, 0);
    CHECK_EQ_U64(fd->as.struct_decl.n_fields, 1);
    LangType *ft = fd->as.struct_decl.fields[0].type;
    CHECK(ft != NULL && ft->kind == LANG_TYPE_I32);
    CHECK(ft != NULL && ft->is_linear == 1 && ft->is_copy == 0);
    if (ft != NULL) {
      CHECK_EQ_U64(ft->span.line, 1);
      CHECK_EQ_U64(ft->span.offset,
                   (uint64_t)(strstr(src, "linear i32") - src));
      CHECK(ft->span.length >= strlen("linear i32"));
    }

    LangItem *res = mod->items[1];
    CHECK(res->kind == LANG_ITEM_ENUM);
    CHECK(res->is_linear == 1 && res->is_copy == 0);
    CHECK_EQ_U64(res->as.enum_decl.n_variants, 2);
    LangType *payload = res->as.enum_decl.variants[1].payload[0];
    CHECK(payload != NULL && payload->is_linear == 1);
    if (payload != NULL) {
      CHECK_EQ_U64(payload->span.line, 2);
      CHECK(payload->span.length >= strlen("linear i32"));
    }

    LangItem *pair = mod->items[2];
    CHECK(pair->kind == LANG_ITEM_STRUCT);
    CHECK(pair->is_copy == 1 && pair->is_linear == 0);
    LangItem *flag = mod->items[3];
    CHECK(flag->kind == LANG_ITEM_ENUM);
    CHECK(flag->is_copy == 1 && flag->is_linear == 0);

    LangItem *ticket = mod->items[4];
    CHECK(ticket->kind == LANG_ITEM_TYPE);
    CHECK(ticket->is_linear == 1 && ticket->is_copy == 0);
    CHECK(ticket->as.type_decl.type->kind == LANG_TYPE_I32);
    LangItem *calias = mod->items[5];
    CHECK(calias->kind == LANG_ITEM_TYPE);
    CHECK(calias->is_copy == 1 && calias->is_linear == 0);
    LangItem *handle = mod->items[6];
    CHECK(handle->kind == LANG_ITEM_TYPE);
    CHECK(handle->is_linear == 0 && handle->is_copy == 0);
    CHECK(handle->as.type_decl.type->is_linear == 1);
    if (handle->as.type_decl.type->is_linear == 1) {
      const char *h = strstr(src, "type Handle");
      CHECK(h != NULL);
      if (h != NULL) {
        const char *m = strstr(h, "linear i32");
        CHECK(m != NULL);
        if (m != NULL) {
          CHECK_EQ_U64(handle->as.type_decl.type->span.offset,
                       (uint64_t)(m - src));
          CHECK(handle->as.type_decl.type->span.length >=
                strlen("linear i32"));
        }
      }
    }

    LangItem *fn = mod->items[7];
    CHECK(fn->kind == LANG_ITEM_FN);
    CHECK_EQ_U64(fn->as.fn.n_params, 2);
    LangType *p0 = fn->as.fn.params[0].type;
    CHECK(p0 != NULL && p0->kind == LANG_TYPE_I32 && p0->is_linear == 1);
    if (p0 != NULL) {
      CHECK_EQ_U64(p0->span.line, 8);
      const char *fn_src = strstr(src, "fn consume");
      CHECK(fn_src != NULL);
      if (fn_src != NULL) {
        CHECK(p0->span.offset ==
              (uint64_t)(strstr(fn_src, "h: linear i32") - src) + 3u);
      }
    }
    LangType *p1 = fn->as.fn.params[1].type;
    CHECK(p1 != NULL && p1->kind == LANG_TYPE_NAMED &&
          p1->is_linear == 1);
    LangType *rt = fn->as.fn.return_type;
    CHECK(rt != NULL && rt->kind == LANG_TYPE_I32 && rt->is_linear == 1);
    if (rt != NULL) {
      CHECK_EQ_U64(rt->span.line, 8);
    }
    LangStmt *local = fn->as.fn.body->stmts[0];
    CHECK(local->kind == LANG_STMT_LOCAL);
    CHECK(local->as.local.type->is_linear == 1);
    CHECK_EQ_U64(local->as.local.type->span.line, 9);
    LangStmt *arr = fn->as.fn.body->stmts[1];
    CHECK(arr->kind == LANG_STMT_LOCAL);
    CHECK(arr->as.local.type->kind == LANG_TYPE_ARRAY);
    CHECK(arr->as.local.type->is_linear == 1);
    CHECK(arr->as.local.type->elem != NULL &&
          arr->as.local.type->elem->kind == LANG_TYPE_I32);
    CHECK_EQ_U64(arr->as.local.type->span.line, 10);
    LangStmt *cp = fn->as.fn.body->stmts[2];
    CHECK(cp->kind == LANG_STMT_LOCAL);
    CHECK(cp->as.local.type->is_copy == 1);
    CHECK(cp->as.local.type->is_linear == 0);
  }
  lang_module_free(mod);

  /* `linear`/`copy` markers are accepted in the documented item positions. */
  CHECK(expect_ok("linear struct S { x: i32 }\n"
                  "linear enum E { A }\n"
                  "linear type F = i32;\n"
                  "copy struct C { x: i32 }\n"
                  "copy enum D { A }\n"
                  "copy type G = C;\n"
                  "fn f(x: linear i32) -> linear i32 { return x; }\n"));
  /* Doc separator: no accidental acceptance of markers before other items. */
  expect_error("linear fn f() {}", "E0001");
  expect_error("copy struct S { x: }", "E0001");
}

static void test_test_declarations(void) {
  CHECK(expect_ok("test \"basic\" { assert(1 + 1 == 2); }\n"));
  CHECK(expect_ok("test \"returns\" () -> bool { return true; }\n"));
  CHECK(expect_ok("test { assert(true); }\n"));
  CHECK(expect_ok("@skip test \"skipped\" { assert(false); }\n"
                  "@ignore test \"ignored\" () -> bool { return false; }\n"));
  expect_error("test \"dup\" {}\ntest \"dup\" {}\n", "E0100");
  expect_error("test \"badret\" () -> i32 { return 1; }\n", "E0200");
  expect_error("@skip fn f() {}\n", "E0001");
  expect_error("@bogus test \"x\" {}\n", "E0001");
}

static void test_linear_copy_sema(void) {
  CHECK(expect_ok(
      "linear struct Fd { h: linear i32 }\n"
      "linear enum Res { A, B(linear i32) }\n"
      "copy struct Pair { a: i32, b: bool }\n"
      "copy enum Flag { On, Off }\n"
      "linear type Ticket = i32;\n"
      "copy type CopyAlias = Pair;\n"
      "type Handle = linear i32;\n"
      "fn consume(h: linear i32, move r: linear Res, p: Pair) -> linear i32 {\n"
      "    linear i32 local = h;\n"
      "    linear i32[2] arr = [1, 2];\n"
      "    copy Pair q = p;\n"
      "    linear Ticket t = local;\n"
      "    Ticket u = t;\n"
      "    Handle z = u;\n"
      "    return z;\n"
      "}\n"));
  CHECK(expect_ok("linear struct Fd { x: i32 }\n"
                  "fn f(fd: Fd) -> i32 { return fd.x; }\n"));
  CHECK(expect_ok("copy enum Flag { On, Off }\n"
                  "fn f(a: Flag, b: Flag) -> bool { return a == b; }\n"));
  /* Base types still typecheck despite the markers. */
  expect_error("fn f(x: linear i32) -> i32 { return true; }", "E0200");
  expect_error("copy struct P { x: i32 }\n"
               "fn f(p: P) -> i32 { return p.z; }",
               "E0100");
}

static void test_fixture_check(void) {
  char path[512];
  fixture_path(path, sizeof(path), "valid.lore");
  LangDiag d;
  lang_diag_init(&d);
  int rc = lang_check_file(path, 0);
  CHECK(rc == 0);
  LangModule *mod = NULL;
  rc = lang_parse_file(path, &mod, &d);
  CHECK(rc == 0);
  if (rc == 0 && mod != NULL) {
    rc = lang_check_module(mod, &d);
    CHECK(rc == 0);
    if (rc != 0) {
      fprintf(stderr, "fixture diag: %s: %s\n", d.code, d.message);
    }
  }
  lang_module_free(mod);

  const char *errs[5][2] = {
      {"err_syntax.lore", "E0001"},
      {"err_unexpected_token.lore", "E0002"},
      {"err_undefined_name.lore", "E0100"},
      {"err_type_mismatch.lore", "E0200"},
      {"err_arity_mismatch.lore", "E0201"},
  };
  for (int i = 0; i < 5; i++) {
    char epath[512];
    fixture_path(epath, sizeof(epath), errs[i][0]);
    lang_diag_init(&d);
    mod = NULL;
    rc = lang_parse_file(epath, &mod, &d);
    if (rc == 0 && mod != NULL) {
      rc = lang_check_module(mod, &d);
    }
    lang_module_free(mod);
    CHECK(rc == 1);
    CHECK(d.has_error == 1);
    CHECK_STR(d.code, errs[i][1]);
    CHECK(d.span.line >= 1);
    CHECK(d.span.column >= 1);
  }

  /* Missing file is an I/O error (2), not a diagnostic. */
  lang_diag_init(&d);
  mod = NULL;
  rc = lang_parse_file("/nonexistent/lang/frontend/file.lore", &mod, &d);
  CHECK(rc == 2);
}

static void test_sema_valid(void) {
  CHECK(expect_ok("fn main() -> i32 { return 0; }"));
  CHECK(expect_ok("fn f() { }"));
  CHECK(expect_ok("fn f(a: i64, b: i64) -> i64 { return a + b; }"));
  CHECK(expect_ok("fn f(a: f32, b: f32) -> f32 { return a * b; }"));
  CHECK(expect_ok("fn f() -> bool { return true && !false || false; }"));
  CHECK(expect_ok("fn f() -> i32 { i64 x = 5; return 1; }"));
  CHECK(expect_ok("fn f() -> u8 { str s = \"abc\"; return s[1]; }"));
  CHECK(expect_ok("fn f() -> i32 { u8[3] a = [1, 2, 3]; return 0; }"));
  CHECK(expect_ok("struct P { x: i32, y: i32 }\n"
                  "fn f(p: P) -> i32 { return p.x + p.y; }"));
  /* Struct constructor calls and the builtin prelude surface. */
  CHECK(expect_ok("struct P { x: i32, y: i32 }\n"
                  "fn f() -> P { return P(1, 2); }"));
  CHECK(expect_ok("fn f() { print_i32(1); print_nl(); assert(true); "
                  "str s = str_concat(\"a\", \"b\"); "
                  "usize n = str_len(s); }"));
  expect_error("struct P { x: i32 }\nfn f() -> P { return P(); }",
               "E0201");
  expect_error("struct P { x: i32 }\nfn f() -> P { return P(true); }",
               "E0200");
  expect_error("struct Box[T] { v: T }\n"
               "fn g() { Box[i32] b = Box(1); }",
               "E0201");
  expect_error("enum E { A }\nfn f() -> i32 { E e = E(); return 0; }",
               "E0200");
  expect_error("fn f() { print_i32(\"x\"); }", "E0200");
  expect_error("fn f() { print_nl(1); }", "E0201");
  CHECK(expect_ok("struct S { a: i32 b: bool }\n"
                  "enum E { A B(i32) }\n"
                  "fn f(s: S) -> i32 { return s.a; }"));
  CHECK(expect_ok("struct Box[T] { value: T }\n"
                  "fn f(b: Box[i64]) -> i64 { return b.value; }"));
  CHECK(expect_ok("fn f(v: view i32, m: view mut i32) -> i32 { "
                  "return *v + *m; }"));
  /* Implicit view coercion: `view mut` weakens to `view`, sized slices widen
   * to `view [T]` / `T[]`, and the reverse is rejected. */
  CHECK(expect_ok("fn sink(xs: i32[]) -> i32 { return xs[0]; }\n"
                  "fn f(a: view mut [i32]) -> i32 { return sink(a); }"));
  CHECK(expect_ok("fn rd(x: view i32) -> i32 { return *x; }\n"
                  "fn f(m: view mut i32) -> i32 { view i32 r = m; "
                  "return rd(r); }"));
  CHECK(expect_ok("fn first(xs: view [i32]) -> i32 { return xs[0]; }\n"
                  "fn f(a: i32[2]) -> i32 { return first(&a); }"));
  expect_error("fn mw(x: view mut i32) { *x = 1; }\n"
               "fn f(r: view i32) { mw(r); }", "E0200");
  expect_error("fn want3(xs: view [i32; 3]) -> i32 { return 0; }", "E0001");
  CHECK(expect_ok("enum E { A, B(i32) }\n"
                  "fn f() -> E { return E::B(7); }\n"
                  "fn g(e: E) -> i32 { match e { E::A => { return 0; }, "
                  "E::B => { return 1; }, _ => { return 2; } } }"));
  CHECK(expect_ok("type A = i32; type B = A;\n"
                  "fn f(x: B) -> A { return x; }"));
  CHECK(expect_ok("const C: i32 = 4;\n"
                  "global G: bool = true;\n"
                  "fn f() -> i32 { return C; }"));
  CHECK(expect_ok("fn id[T](x: T) -> T { return x; }\n"
                  "fn f() -> i64 { return id[i64](42); }"));
  CHECK(expect_ok("fn f(x: i32) -> i32 { i32 y = x; y = y + 1; "
                  "return y; }"));
  CHECK(expect_ok("fn f(n: i32) -> i32 { match n { 0 => { return 0; }, "
                  "_ if n > 10 => { return 10; }, _ => { return 1; }, } }"));
  CHECK(expect_ok("fn f() { i32 x = 1; if true { i32 x = 2; x = 3; } "
                  "x = 4; }"));
  CHECK(expect_ok("fn f() -> i32 { i32[2] a = [1, 2]; for v in a { "
                  "if v == 1 { continue; } } while false { break; } "
                  "return a[0]; }"));
  /* ? / ?? propagation, From conversions, and drop declarations. */
  CHECK(expect_ok("enum R { Ok(i32), Err(i32) }\n"
                  "fn f(r: R) -> R { i32 v = r?; return R::Ok(v + 1); }"));
  CHECK(expect_ok("enum O { None, Some(i32) }\n"
                  "fn f(o: O) -> i32 { return o ?? 7; }\n"
                  "fn g(o: O) -> O { i32 v = o?; return O::Some(v); }"));
  CHECK(expect_ok("enum O { None, Some(i32) }\n"
                  "fn f() -> i32 { return O::None ?? O::Some(1) ?? 2; }"));
  CHECK(expect_ok("enum A { Bad }\n"
                  "enum B { Wrapped(A) }\n"
                  "impl From for B { fn from(e: A) -> B { "
                  "return B::Wrapped(e); } }\n"
                  "enum R1 { Ok(i32), Err(A) }\n"
                  "enum R2 { Ok(i32), Err(B) }\n"
                  "fn f(r: R1) -> R2 { i32 v = r?; return R2::Ok(v); }"));
  CHECK(expect_ok("struct S { x: i32 }\n"
                  "drop S { print_i32(self.x); }\n"
                  "fn f() -> i32 { S s = S(3); return s.x; }"));
}

static void test_sema_errors(void) {
  /* E0001 */
  expect_error("fn f() -> i32 {", "E0001");
  expect_error("fn f() -> i32 { str s = \"abc; return 0; }", "E0001");
  expect_error("fn broken( {", "E0001");
  expect_error("fn f() { i32 x; }", "E0001");
  expect_error("fn f() { break; }", "E0001");
  expect_error("fn f() { continue; }", "E0001");
  CHECK(expect_ok("fn f() { outer: while true { inner: loop { "
                  "break outer; } } }"));
  CHECK(expect_ok("fn f() { 'outer: for x in [1, 2] { "
                  "continue 'outer; } }"));
  CHECK(expect_ok("fn f() { defer { print_i32(1); } "
                  "errdefer { print_i32(2); } }"));
  expect_error("fn f() { while true { break nope; } }", "E0001");
  expect_error("fn f() { a: loop { a: loop { break a; } } }", "E0001");
  expect_error("fn f() { foo: if true { } }", "E0001");
  expect_error("fn f() { defer { return; } }", "E0001");
  expect_error("fn f() { while true { defer { break; } } }", "E0001");
  expect_error("fn f() -> i32 { return 1; ", "E0001");

  /* E0002 */
  expect_error("fn f() -> i32 { return ; ;; }", "E0002");
  expect_error("; fn f() {}", "E0002");
  expect_error("fn f() -> i32 { return +; }", "E0002");
  expect_error("fn f() { else { } }", "E0002");
  expect_error("fn f() -> i32 { return 1 @; }", "E0001");
  expect_error("fn f() { } @", "E0002");

  /* E0100 */
  expect_error("fn f() -> i32 { return missing_name; }", "E0100");
  expect_error("fn f(x: MissingType) {}", "E0100");
  expect_error("fn f() { i32 x = 1; i32 x = 2; }", "E0100");
  expect_error("fn f(x: i32, x: i32) {}", "E0100");
  expect_error("fn f() {} fn f() {}", "E0100");
  expect_error("fn f() -> i32 { if true { i32 y = 1; } return y; }",
               "E0100");
  expect_error("struct P { x: i32 }\nfn f(p: P) -> i32 { return p.z; }",
               "E0100");
  expect_error("enum E { A }\nfn f() -> i32 { return E::Z; }", "E0100");
  expect_error("fn f() -> i32 { return 1 + nope; }", "E0100");
  expect_error("type A = A; fn f(a: A) {}", "E0200");
  expect_error("type A = Missing; fn f(a: A) {}", "E0100");

  /* E0200 */
  expect_error("fn f() -> i32 { return \"not an int\"; }", "E0200");
  expect_error("fn f() -> i32 { return; }", "E0200");
  expect_error("fn f() { return 1; }", "E0200");
  expect_error("fn f() { if 1 { } }", "E0200");
  expect_error("fn f() { while 0 { } }", "E0200");
  expect_error("fn f() -> i32 { bool b = true; return b; }", "E0200");
  expect_error("fn f() -> i32 { i64 x = 1; i32 y = x; return y; }",
               "E0200");
  expect_error("fn f() { i32 x = 1; x = true; }", "E0200");
  expect_error("fn f() -> i32 { u8[2] a = [1, 2, 3]; return 0; }",
               "E0200");
  expect_error("fn f() -> i32 { i32 x = 1; return x[0]; }", "E0200");
  expect_error("fn f() -> i32 { i32 x = 1; return x.y; }", "E0200");
  expect_error("fn f() -> i32 { return true + 1; }", "E0200");
  expect_error("fn f() -> i32 { return 1 + 1i64; }", "E0200");
  expect_error("fn f() { bool b = true; i32 x = b; }", "E0200");
  expect_error("const C: i32 = 1;\nfn f() { C = 2; }", "E0200");
  expect_error("const C: i32 = \"x\";\nfn f() {}", "E0200");
  expect_error("struct P { x: i32 }\n"
               "fn f() -> i32 { u8[1] a = [1]; return a[0] + 1i32; }",
               "E0200");
  expect_error("fn f() -> i32 { i32[2] a = [true, false]; return 0; }",
               "E0200");
  expect_error("fn f(a: bool) -> i32 { return a; }", "E0200");
  expect_error("fn f() -> i32 { return -true; }", "E0200");
  expect_error("fn f() -> i32 { match 0 { true => { return 0; }, "
               "_ => { return 1; } } }",
               "E0200");
  expect_error("fn f() -> i32 { match 0 { _ if 1 => { return 0; }, "
               "_ => { return 1; } } }",
               "E0200");
  expect_error("fn f() -> i32 { i32 x = 1; return x || true; }",
               "E0200");
  expect_error("fn f() -> i32 { return \"a\" == 1; }", "E0200");
  expect_error("fn f() -> i32 { i32[2] a = [1, 2]; return a[true]; }",
               "E0200");
  expect_error("fn f() -> i32 { str s = \"x\"; return s + \"y\"; }",
               "E0200");

  /* E0201 */
  expect_error("fn g(a: i32) -> i32 { return a; }\n"
               "fn f() -> i32 { return g(1, 2); }",
               "E0201");
  expect_error("fn g(a: i32) -> i32 { return a; }\n"
               "fn f() -> i32 { return g(); }",
               "E0201");
  expect_error("fn g(a: i32) -> i32 { return a; }\n"
               "fn f() -> i32 { return g[i32](1); }",
               "E0201");
  expect_error("fn id[T](x: T) -> T { return x; }\n"
               "fn f() -> i64 { return id[i64, i64](1); }",
               "E0201");
  expect_error("enum E { B(i32) }\nfn f() -> E { return E::B(); }",
               "E0201");
  expect_error("struct Box[T] { v: T }\nfn f(b: Box) {}", "E0201");
  expect_error("struct Box[T] { v: T }\n"
               "fn f(b: Box[i32, i32]) {}",
               "E0201");

  /* Propagation, From conversion, and drop diagnostics. */
  expect_error("fn f() -> i32 { i32 x = 1; return x?; }", "E0200");
  expect_error("enum R { Ok(i32), Err(i32) }\n"
               "fn f() -> i32 { R r = R::Ok(1); return r?; }", "E0200");
  expect_error("enum R { Ok(i32), Err(i32) }\n"
               "enum Q { Ok(i64), Err(i32) }\n"
               "fn f(q: Q) -> R { i32 v = q?; return R::Ok(v); }", "E0200");
  expect_error("enum A { Bad }\n"
               "enum B { Wrapped(A) }\n"
               "enum R1 { Ok(i32), Err(A) }\n"
               "enum R2 { Ok(i32), Err(B) }\n"
               "fn f(r: R1) -> R2 { i32 v = r?; return R2::Ok(v); }",
               "E0200");
  expect_error("enum O { None, Some(i32) }\n"
               "fn f() -> i32 { return O::None ?? true; }", "E0200");
  expect_error("enum R { Ok(i32), Err(i32) }\n"
               "fn f() -> R { defer { R r = R::Ok(1); i32 x = r?; } "
               "return R::Ok(0); }", "E0200");
  expect_error("struct S { x: i32 }\n"
               "drop S { print_i32(self.x); }\n"
               "drop S { print_i32(self.x); }\n"
               "fn f() -> i32 { return 0; }", "E0100");
  expect_error("struct S { x: i32 }\n"
               "drop S { return; }\n"
               "fn f() -> i32 { return 0; }", "E0001");
  expect_error("copy struct S { x: i32 }\n"
               "drop S { print_i32(self.x); }\n"
               "fn f() -> i32 { return 0; }", "E0200");
}

/* ---- JSON output and lang_check_file tests ---------------------------- */

typedef struct CaptureCtx {
  const char *path;
  int json;
} CaptureCtx;

static int captured_check_file(void *ud) {
  CaptureCtx *ctx = (CaptureCtx *)ud;
  return lang_check_file(ctx->path, ctx->json);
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

static char *render_diag_to_string(const LangDiag *d) {
  FILE *tmp = tmpfile();
  if (tmp == NULL) {
    return NULL;
  }
  lang_diag_render_json(tmp, d);
  fflush(tmp);
  if (fseek(tmp, 0, SEEK_END) != 0) {
    fclose(tmp);
    return NULL;
  }
  long sz = ftell(tmp);
  if (sz < 0) {
    fclose(tmp);
    return NULL;
  }
  rewind(tmp);
  char *buf = (char *)malloc((size_t)sz + 1u);
  if (buf == NULL) {
    fclose(tmp);
    return NULL;
  }
  size_t got = fread(buf, 1, (size_t)sz, tmp);
  buf[got] = '\0';
  fclose(tmp);
  return buf;
}

static void test_json_and_cli(void) {
  LangDiag d;
  lang_diag_init(&d);
  const char *bad = "fn f() -> i32 {\n    return \"oops\";\n}\n";
  int rc = lang_check_source("bad/test.lore", bad, strlen(bad), &d);
  CHECK(rc == 1);
  CHECK_STR(d.code, "E0200");
  CHECK_EQ_U64(d.span.line, 2);
  CHECK_EQ_U64(d.span.column, 12);
  char *json = render_diag_to_string(&d);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(json_valid(json));
    CHECK(strstr(json, "\"schema_version\":1") != NULL);
    CHECK(strstr(json, "\"code\":\"E0200\"") != NULL);
    CHECK(strstr(json, "\"file\":\"bad/test.lore\"") != NULL);
    CHECK(strstr(json, "\"line\":2") != NULL);
    CHECK(strstr(json, "\"column\":12") != NULL);
    CHECK(strstr(json, "\"end_line\":2") != NULL);
    CHECK(strstr(json, "\"end_column\":") != NULL);
    CHECK(strstr(json, "\"severity\":\"error\"") != NULL);
    free(json);
  }
  LangDiag okd;
  lang_diag_init(&okd);
  json = render_diag_to_string(&okd);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(json_valid(json));
    CHECK(strstr(json, "\"schema_version\":1") != NULL);
    CHECK(strstr(json, "\"diagnostics\":[]") != NULL);
    free(json);
  }

  /* lang_check_file: valid fixture returns 0 with no human output. */
  char valid_path[512];
  fixture_path(valid_path, sizeof(valid_path), "valid.lore");
  char out[4096];
  CaptureCtx ctx;
  ctx.path = valid_path;
  ctx.json = 0;
  out[0] = '\0';
  rc = capture_stream(stdout, captured_check_file, &ctx, out, sizeof(out));
  CHECK(rc == 0);
  CHECK(out[0] == '\0');

  /* JSON file diagnostic goes to stdout and is valid JSON with the code. */
  char err_path[512];
  fixture_path(err_path, sizeof(err_path), "err_type_mismatch.lore");
  ctx.path = err_path;
  ctx.json = 1;
  out[0] = '\0';
  rc = capture_stream(stdout, captured_check_file, &ctx, out, sizeof(out));
  CHECK(rc == 1);
  CHECK(json_valid(out));
  CHECK(strstr(out, "\"code\":\"E0200\"") != NULL);
  CHECK(strstr(out, "err_type_mismatch.lore") != NULL);

  /* Human diagnostic goes to stderr: path:line:col + source line + caret. */
  fixture_path(err_path, sizeof(err_path), "err_undefined_name.lore");
  ctx.path = err_path;
  ctx.json = 0;
  out[0] = '\0';
  rc = capture_stream(stderr, captured_check_file, &ctx, out, sizeof(out));
  CHECK(rc == 1);
  CHECK(strstr(out, "err_undefined_name.lore:3:12: error:") != NULL);
  CHECK(strstr(out, "[E0100]") != NULL);
  CHECK(strstr(out, "return missing_name;") != NULL);
  CHECK(strstr(out, "^") != NULL);

  /* Missing file is a usage/I/O error (2), not a source diagnostic. */
  ctx.path = "/nonexistent/lang/frontend/nope.lore";
  ctx.json = 0;
  out[0] = '\0';
  rc = capture_stream(stderr, captured_check_file, &ctx, out, sizeof(out));
  CHECK(rc == 2);
  CHECK(strstr(out, "cannot read") != NULL);

  /* Human JSON render of nested comment source etc. */
  char *deep = NULL;
  size_t deep_n = 2000;
  size_t cap = deep_n * 2u + 128u;
  deep = (char *)malloc(cap);
  CHECK(deep != NULL);
  if (deep != NULL) {
    size_t used = 0;
    const char *pre = "fn f() -> i32 { return ";
    memcpy(deep, pre, strlen(pre));
    used += strlen(pre);
    for (size_t i = 0; i < deep_n; i++) {
      deep[used++] = '(';
    }
    deep[used++] = '1';
    for (size_t i = 0; i < deep_n; i++) {
      deep[used++] = ')';
    }
    const char *post = "; }\n";
    memcpy(deep + used, post, strlen(post));
    used += strlen(post);
    deep[used] = '\0';
    lang_diag_init(&d);
    rc = lang_check_source("deep.lore", deep, used, &d);
    CHECK(rc == 1);
    CHECK(d.has_error == 1);
    CHECK_STR(d.code, "E0001");
    CHECK(strstr(d.message, "nesting depth") != NULL);
    free(deep);
  }

  /* Deeply nested if/blocks are rejected cleanly (no stack overflow). */
  size_t blocks = 1200;
  cap = blocks * 12u + 256u;
  char *deep_blocks = (char *)malloc(cap);
  CHECK(deep_blocks != NULL);
  if (deep_blocks != NULL) {
    size_t used = 0;
    const char *pre = "fn f() { ";
    memcpy(deep_blocks, pre, strlen(pre));
    used += strlen(pre);
    for (size_t i = 0; i < blocks; i++) {
      const char *one = "if true { ";
      memcpy(deep_blocks + used, one, strlen(one));
      used += strlen(one);
    }
    for (size_t i = 0; i < blocks; i++) {
      deep_blocks[used++] = '}';
    }
    deep_blocks[used++] = '}';
    deep_blocks[used] = '\0';
    lang_diag_init(&d);
    rc = lang_check_source("deepblocks.lore", deep_blocks, used, &d);
    CHECK(rc == 1);
    CHECK(d.has_error == 1);
    CHECK_STR(d.code, "E0001");
    free(deep_blocks);
  }

  /* Deep unary prefix chain is rejected cleanly. */
  size_t unary_n = 2000;
  cap = unary_n + 128u;
  char *deep_unary = (char *)malloc(cap);
  CHECK(deep_unary != NULL);
  if (deep_unary != NULL) {
    size_t used = 0;
    const char *pre = "fn f() -> i32 { return ";
    memcpy(deep_unary, pre, strlen(pre));
    used += strlen(pre);
    for (size_t i = 0; i < unary_n; i++) {
      deep_unary[used++] = '-';
    }
    const char *post = "1; }";
    memcpy(deep_unary + used, post, strlen(post));
    used += strlen(post);
    deep_unary[used] = '\0';
    lang_diag_init(&d);
    rc = lang_check_source("deepunary.lore", deep_unary, used, &d);
    CHECK(rc == 1);
    CHECK_STR(d.code, "E0001");
    free(deep_unary);
  }
}

static void test_import_forms(void) {
  const char *src =
      "import foo;\n"
      "import foo::bar as baz;\n"
      "import foo::bar::*;\n"
      "pub import std::io as out;\n"
      "pub use util::*;\n"
      "use self::local;\n"
      "import super::parent;\n";
  LangModule *mod = NULL;
  LangDiag d;
  lang_diag_init(&d);
  int rc = lang_parse_source("imports.lore", src, strlen(src), &mod, &d);
  CHECK(rc == 0);
  if (rc == 0 && mod != NULL) {
    CHECK_EQ_U64(mod->n_imports, 7);
    if (mod->n_imports == 7) {
      const LangImport *im = mod->imports;
      CHECK(im[0].path.count == 1 && im[0].alias == NULL &&
            im[0].is_pub == 0 && im[0].is_wildcard == 0);
      CHECK_STR(im[0].path.parts[0], "foo");
      CHECK(im[1].path.count == 2 && im[1].path.parts[0] != NULL);
      CHECK_STR(im[1].path.parts[0], "foo");
      CHECK_STR(im[1].path.parts[1], "bar");
      CHECK_STR(im[1].alias, "baz");
      CHECK(im[1].is_wildcard == 0);
      CHECK(im[2].path.count == 2 && im[2].is_wildcard == 1 &&
            im[2].alias == NULL);
      CHECK_STR(im[2].path.parts[1], "bar");
      CHECK(im[3].is_pub == 1 && im[3].is_wildcard == 0);
      CHECK_STR(im[3].alias, "out");
      CHECK_EQ_U64(im[3].path.count, 2);
      CHECK_STR(im[3].path.parts[1], "io");
      CHECK(im[4].is_pub == 1 && im[4].is_wildcard == 1 &&
            im[4].is_use == 1);
      CHECK_STR(im[4].path.parts[0], "util");
      CHECK(im[5].is_use == 1 && im[5].is_wildcard == 0);
      CHECK_STR(im[5].path.parts[0], "self");
      CHECK_STR(im[5].path.parts[1], "local");
      CHECK_STR(im[6].path.parts[0], "super");
      CHECK_STR(im[6].path.parts[1], "parent");
    }
  }
  lang_module_free(mod);

  /* Invalid import forms are syntax errors. */
  {
    LangDiag bad;
    lang_diag_init(&bad);
    LangModule *m = NULL;
    const char *bad1 = "import foo as;\n";
    CHECK(lang_parse_source("bad1.lore", bad1, strlen(bad1), &m, &bad) == 1);
    CHECK_STR(bad.code, "E0001");
    lang_module_free(m);
  }
  {
    LangDiag bad;
    lang_diag_init(&bad);
    LangModule *m = NULL;
    const char *bad2 = "import foo::* as bar;\n";
    CHECK(lang_parse_source("bad2.lore", bad2, strlen(bad2), &m, &bad) == 1);
    CHECK_STR(bad.code, "E0001");
    lang_module_free(m);
  }
  /* `use` remains usable as an identifier inside declarations. */
  CHECK(expect_ok("fn f() -> i32 { i32 use = 3; return use; }\n"));
}

static void test_traits_and_impls(void) {
  CHECK(expect_ok(
      "trait Named { fn name() -> i32; }\n"
      "struct Point { x: i32 }\n"
      "impl Named for Point { fn name() -> i32 { return self.x + 1; } }\n"
      "fn use_it(p: Point) -> i32 { return p.name(); }\n"
      "fn main() -> i32 { Point p = Point(2); return use_it(p); }\n"));
  CHECK(expect_ok(
      "trait Base { fn base() -> i32; }\n"
      "trait Sub: Base {\n"
      "  fn extra() -> i32;\n"
      "  fn total() -> i32 { return self.base() + self.extra(); }\n"
      "}\n"
      "struct P { x: i32 }\n"
      "impl Base for P { fn base() -> i32 { return self.x; } }\n"
      "impl Sub for P { fn extra() -> i32 { return self.base() * 2; } }\n"
      "fn main() -> i32 { P p = P(3); return p.total(); }\n"));
  CHECK(expect_ok(
      "trait Named { fn name() -> i32; }\n"
      "struct Point { x: i32 }\n"
      "impl Named for Point {\n"
      "  fn name(self: Point) -> i32 { return self.x; }\n"
      "}\n"
      "fn ask[T: Named](v: T) -> i32 { return v.name(); }\n"
      "struct Box[T: Named] { v: T }\n"
      "fn unbox[T: Named](b: Box[T]) -> i32 { return b.v.name(); }\n"
      "fn main() -> i32 {\n"
      "  Point p = Point(4);\n"
      "  Box[Point] b = Box[Point](p);\n"
      "  return ask(p) + unbox(b);\n"
      "}\n"));
  CHECK(expect_ok(
      "trait Named { fn name() -> i32; fn loud() -> i32 { return self.name() * 10; } }\n"
      "struct A { x: i32 }\n"
      "struct B { y: i32 }\n"
      "impl Named for A { fn name() -> i32 { return self.x; } }\n"
      "impl Named for B { fn name() -> i32 { return self.y; } }\n"
      "fn main() -> i32 { A a = A(1); B b = B(2); return a.loud() + b.loud(); }\n"));
  /* Errors: trait/impl contract and coherence. */
  expect_error("trait T { fn f() -> i32; }\n"
               "struct S { x: i32 }\n"
               "impl T for S {}\n",
               "E0200");
  expect_error("trait T { fn f() -> i32; }\n"
               "struct S { x: i32 }\n"
               "impl T for S { fn f() -> i32 { return 1; } "
               "fn g() -> i32 { return 2; } }\n",
               "E0200");
  expect_error("trait T { fn f() -> i32; }\n"
               "struct S { x: i32 }\n"
               "impl T for S { fn f() -> bool { return true; } }\n",
               "E0200");
  expect_error("trait T { fn f() -> i32; }\n"
               "struct S { x: i32 }\n"
               "impl T for S { fn f() -> i32 { return 1; } }\n"
               "impl T for S { fn f() -> i32 { return 2; } }\n",
               "E0100");
  expect_error("trait T { fn f() -> i32; }\n"
               "struct S { x: i32 }\n"
               "impl Unknown for S { fn f() -> i32 { return 1; } }\n",
               "E0100");
  expect_error("trait Base { fn f() -> i32; }\n"
               "trait Sub: Base { fn g() -> i32; }\n"
               "struct S { x: i32 }\n"
               "impl Sub for S { fn g() -> i32 { return 1; } }\n",
               "E0200");
  expect_error("trait A: B { fn f() -> i32; }\n"
               "trait B: A { fn g() -> i32; }\n",
               "E0200");
  expect_error("trait T { fn f() -> i32; }\n"
               "struct S { x: i32 }\n"
               "impl T for S { fn f() -> i32 { return 1; } }\n"
               "struct O { y: i32 }\n"
               "impl T for O { fn f(self: S) -> i32 { return self.x; } }\n",
               "E0200");
  expect_error("struct S { x: i32 }\n"
               "fn main() -> i32 { S s = S(1); return s.missing(); }\n",
               "E0100");
  /* Bounds on generic functions/structs/enums and method operations. */
  expect_error("fn ask[T](v: T) -> i32 { return v.name(); }\n"
               "fn main() -> i32 { return 0; }\n",
               "E0200");
  expect_error("trait Named { fn name() -> i32; }\n"
               "struct Other { y: i32 }\n"
               "fn ask[T: Named](v: T) -> i32 { return v.name(); }\n"
               "fn main() -> i32 { Other o = Other(1); return ask(o); }\n",
               "E0200");
  expect_error("trait Named { fn name() -> i32; }\n"
               "struct Other { y: i32 }\n"
               "struct Box[T: Named] { v: T }\n"
               "fn main() -> i32 { Box[Other] b = Box[Other](Other(1)); "
               "return 0; }\n",
               "E0200");
  expect_error("fn f[T: Nope](x: T) -> T { return x; }\n"
               "fn main() -> i32 { return 0; }\n",
               "E0100");
}

static void test_array_returns_and_recursive_aggregates(void) {
  CHECK(expect_ok(
      "struct Pair { a: i32, b: i32 }\n"
      "struct Holder { xs: i32[2], tag: str }\n"
      "fn make() -> i32[2] { return [1, 2]; }\n"
      "fn swap(xs: i32[2]) -> i32[2] {\n"
      "  i32[2] ys = xs; ys[0] = xs[1]; ys[1] = xs[0]; return ys;\n"
      "}\n"
      "fn nested() -> i32[2][2] {\n"
      "  i32[2][2] m = [[1, 2], [3, 4]]; m[1][0] = 5; return m;\n"
      "}\n"
      "fn main() -> i32 { return 0; }\n"));
  /* By-value recursive aggregates are infinitely sized and rejected. */
  CHECK(expect_error("struct Node { next: Node, v: i32 }\n"
                     "fn main() -> i32 { return 0; }\n",
                     "E0200"));
  CHECK(expect_error("enum List { Nil, Cons(i32, List) }\n"
                     "fn main() -> i32 { return 0; }\n",
                     "E0200"));
  CHECK(expect_error("struct A { b: B }\nstruct B { a: A }\n"
                     "fn main() -> i32 { return 0; }\n",
                     "E0200"));
  CHECK(expect_error("struct Wrap[T] { v: T }\n"
                     "struct Loop { w: Wrap[Loop] }\n"
                     "fn main() -> i32 { return 0; }\n",
                     "E0200"));
  /* Recursion through an uninstantiated generic parameter is not a cycle. */
  CHECK(expect_ok("struct Box[T] { value: T }\n"
                  "struct Holder { xs: i32[2] }\n"
                  "struct Ph[T] { y: i32 }\n"
                  "struct Fine { p: Ph[Fine], h: Holder }\n"
                  "fn main() -> i32 { return 0; }\n"));
  /* Fixed-size arrays are valid extern C aggregate parameters/returns
   * (ABI lowering emits a C struct wrapper containing the array); unsized
   * array views and arrays of void remain invalid. */
  CHECK(expect_ok("extern \"C\" fn f() -> i32[2];\n"
                  "extern \"C\" fn g(xs: i32[2]) -> i32;\n"
                  "fn main() -> i32 { return 0; }\n"));
  CHECK(expect_error("extern \"C\" fn f(xs: i32[]) -> i32;\n"
                     "fn main() -> i32 { return 0; }\n",
                     "E0200"));
  CHECK(expect_error("extern \"C\" fn f() -> i32[];\n"
                     "fn main() -> i32 { return 0; }\n",
                     "E0200"));
  CHECK(expect_error("fn f() -> void[2] { return 0; }\n"
                     "fn main() -> i32 { return 0; }\n",
                     "E0200"));
  /* Recursive aggregates through Box[T] are supported; by-value cycles are
   * still rejected. */
  CHECK(expect_ok("enum Opt { None, Some(Box[Node]) }\n"
                  "struct Node { value: i32, next: Opt }\n"
                  "struct Wrap[T] { inner: Box[T] }\n"
                  "fn main() -> i32 { return 0; }\n"));
  CHECK(expect_error("fn f() -> i32[] { return [1]; }\n"
                     "fn main() -> i32 { return 0; }\n",
                     "E0200"));
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_fixture_dir = argv[1];
  }
  test_lexer();
  test_precedence();
  test_parser_syntax();
  test_pattern_ast_and_sema();
  test_linear_copy_markers();
  test_linear_copy_sema();
  test_test_declarations();
  test_fixture_check();
  test_sema_valid();
  test_sema_errors();
  test_json_and_cli();
  test_import_forms();
  test_traits_and_impls();
  test_array_returns_and_recursive_aggregates();
  if (g_failures != 0) {
    fprintf(stderr, "%d/%d checks failed\n", g_failures, g_checks);
    return 1;
  }
  printf("frontend tests: %d checks passed\n", g_checks);
  return 0;
}
