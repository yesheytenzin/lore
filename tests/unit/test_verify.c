// expect-error: E0346  (waiver registry duplicate/blanket/stale diagnostics
// exercised in test_waiver_registry_validation below)
// expect-error: E0353  (malformed/unsupported predicate formula diagnostics
// exercised in test_formula_validation_diagnostics below)

/* Standalone unit tests for the Lang contract / refinement verifier.
 *
 * Build (from lang/):
 *   cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
 *      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
 *      -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
 *      -fno-common -Werror=implicit-function-declaration -Werror \
 *      tests/unit/test_verify.c src/verify/verify.c src/frontend/diag.c \
 *      src/frontend/lexer.c src/frontend/ast.c src/frontend/parser.c \
 *      src/frontend/sema.c src/frontend/frontend.c -o /tmp/verify_test
 *   /tmp/verify_test [fixture_dir]
 *
 * Default fixture_dir is "tests/verify". */
#include "verify/verify.h"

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

static const char *g_fixture_dir = "tests/verify";

static void fixture_path(char *buf, size_t cap, const char *name) {
  (void)snprintf(buf, cap, "%s/%s", g_fixture_dir, name);
}

static const LangVerifyObligation *find_ob(const LangVerifyReport *r,
                                           const char *id) {
  for (size_t i = 0; i < r->count; i++) {
    if (strcmp(r->obligations[i].id, id) == 0) {
      return &r->obligations[i];
    }
  }
  return NULL;
}

static int collect_fixture(const char *name, const char *waivers,
                           LangVerifyReport *rep) {
  char path[1024];
  fixture_path(path, sizeof(path), name);
  return lang_verify_collect(path, waivers, rep);
}

static char *write_temp_json(const char *content) {
  const char *dirs[2] = {"/tmp/opencode", "/tmp"};
  char tmpl[256];
  int fd = -1;
  for (int i = 0; i < 2; i++) {
    (void)snprintf(tmpl, sizeof(tmpl), "%s/lang_verify_waiver_XXXXXX", dirs[i]);
    fd = mkstemp(tmpl);
    if (fd >= 0) {
      break;
    }
  }
  if (fd < 0) {
    return NULL;
  }
  size_t len = strlen(content);
  size_t off = 0;
  while (off < len) {
    ssize_t w = write(fd, content + off, len - off);
    if (w <= 0) {
      close(fd);
      unlink(tmpl);
      return NULL;
    }
    off += (size_t)w;
  }
  close(fd);
  char *path = (char *)malloc(strlen(tmpl) + 1u);
  if (path == NULL) {
    unlink(tmpl);
    return NULL;
  }
  strcpy(path, tmpl);
  return path;
}

/* ---- stdout/stderr capture ----------------------------------------- */

typedef struct Capture {
  FILE *tmp;
  int saved;
  int fd;
} Capture;

static int cap_begin(Capture *c, int fd) {
  fflush(NULL);
  c->fd = fd;
  c->tmp = tmpfile();
  if (c->tmp == NULL) {
    return 0;
  }
  c->saved = dup(fd);
  if (c->saved < 0) {
    fclose(c->tmp);
    return 0;
  }
  if (dup2(fileno(c->tmp), fd) < 0) {
    close(c->saved);
    fclose(c->tmp);
    return 0;
  }
  return 1;
}

static char *cap_end(Capture *c) {
  fflush(NULL);
  (void)dup2(c->saved, c->fd);
  close(c->saved);
  if (fseek(c->tmp, 0, SEEK_END) != 0) {
    fclose(c->tmp);
    return NULL;
  }
  long sz = ftell(c->tmp);
  if (sz < 0) {
    fclose(c->tmp);
    return NULL;
  }
  if (fseek(c->tmp, 0, SEEK_SET) != 0) {
    fclose(c->tmp);
    return NULL;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(c->tmp);
    return NULL;
  }
  size_t got = len > 0 ? fread(buf, 1, len, c->tmp) : 0;
  buf[got] = '\0';
  fclose(c->tmp);
  return buf;
}

/* ---- tests --------------------------------------------------------- */

static void test_proved(void) {
  LangVerifyReport rep;
  int rc = collect_fixture("proved.lore", NULL, &rep);
  CHECK(rc == 0);
  CHECK(rep.ok == 1);
  CHECK(rep.count == 4);
  CHECK(rep.proved == 3);
  CHECK(rep.runtime_checked == 1);
  CHECK(rep.failed == 0);
  CHECK(rep.unproved == 0);
  const LangVerifyObligation *req =
      find_ob(&rep, "fn.bump.requires.0");
  const LangVerifyObligation *ens =
      find_ob(&rep, "fn.bump.ensures.0");
  CHECK(req != NULL && strcmp(req->status, "runtime-checked") == 0);
  CHECK(req != NULL && strcmp(req->kind, "requires") == 0);
  CHECK(req != NULL && req->line == 2 && req->column == 3);
  CHECK(ens != NULL && strcmp(ens->status, "proved") == 0);
  CHECK(ens != NULL && strcmp(ens->kind, "ensures") == 0);
  const LangVerifyObligation *creq =
      find_ob(&rep, "fn.constant.requires.0");
  const LangVerifyObligation *cens =
      find_ob(&rep, "fn.constant.ensures.0");
  CHECK(creq != NULL && strcmp(creq->status, "proved") == 0);
  CHECK(cens != NULL && strcmp(cens->status, "proved") == 0);
  lang_verify_report_free(&rep);
}

static void test_linear_and_if_guards(void) {
  const char *src =
      "fn bigger(x: i32) -> i32\n"
      "  requires x + 1 > x\n"
      "  ensures result >= x\n"
      "{ return x; }\n"
      "fn guarded(x: i32) -> i32\n"
      "  requires x > 0\n"
      "  ensures result >= 1\n"
      "{ if x > 5 { return x; } else { return x + 1; } }\n"
      "fn bad(x: i32) -> i32\n"
      "  requires x > 0\n"
      "  requires x <= 0\n"
      "{ return x; }\n"
      "fn measured(x: i32) -> i32\n"
      "  requires x >= 0\n"
      "  invariant x >= 0\n"
      "  decreases x\n"
      "{ return x; }\n";
  LangVerifyReport rep;
  int rc = lang_verify_collect_source("inline.lore", src, strlen(src), NULL,
                                      &rep);
  CHECK(rc == 1);
  CHECK(rep.ok == 0);
  const LangVerifyObligation *o = find_ob(&rep, "fn.bigger.requires.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  o = find_ob(&rep, "fn.bigger.ensures.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  o = find_ob(&rep, "fn.guarded.ensures.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  o = find_ob(&rep, "fn.bad.requires.1");
  CHECK(o != NULL && strcmp(o->status, "failed") == 0);
  o = find_ob(&rep, "fn.measured.invariant.0");
  CHECK(o != NULL && strcmp(o->kind, "invariant") == 0);
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  o = find_ob(&rep, "fn.measured.decreases.0");
  CHECK(o != NULL && strcmp(o->kind, "decreases") == 0);
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  lang_verify_report_free(&rep);
}

static void test_failed(void) {
  LangVerifyReport rep;
  int rc = collect_fixture("failed.lore", NULL, &rep);
  CHECK(rc == 1);
  CHECK(rep.ok == 0);
  CHECK(rep.failed == 2);
  const LangVerifyObligation *o =
      find_ob(&rep, "fn.impossible.requires.0");
  CHECK(o != NULL && strcmp(o->status, "failed") == 0);
  o = find_ob(&rep, "fn.zero.ensures.0");
  CHECK(o != NULL && strcmp(o->status, "failed") == 0);
  lang_verify_report_free(&rep);
}

static void test_refinement(void) {
  LangVerifyReport rep;
  int rc = collect_fixture("refinement.lore", NULL, &rep);
  CHECK(rc == 0);
  CHECK(rep.ok == 1);
  const LangVerifyObligation *month =
      find_ob(&rep, "type.Month.where.0");
  CHECK(month != NULL);
  CHECK(month != NULL && strcmp(month->kind, "refinement") == 0);
  CHECK(month != NULL && strcmp(month->status, "runtime-checked") == 0);
  CHECK(month != NULL && strcmp(month->subject, "Month") == 0);
  CHECK(month != NULL && month->line == 1);
  const LangVerifyObligation *bounded =
      find_ob(&rep, "type.Bounded.where.0");
  CHECK(bounded != NULL && strcmp(bounded->status, "proved") == 0);
  /* Param type Month carries 1 <= self <= 12 into the return analysis. */
  const LangVerifyObligation *ens =
      find_ob(&rep, "fn.month_ge.ensures.0");
  CHECK(ens != NULL && strcmp(ens->status, "proved") == 0);
  lang_verify_report_free(&rep);

  rc = collect_fixture("refinement_fail.lore", NULL, &rep);
  CHECK(rc == 1);
  CHECK(rep.ok == 0);
  const LangVerifyObligation *imp =
      find_ob(&rep, "type.Impossible.where.0");
  CHECK(imp != NULL && strcmp(imp->status, "failed") == 0);
  CHECK(rep.failed == 1);
  lang_verify_report_free(&rep);

  const char *fsrc = "type Unit = f64 where self >= 0.0 && self <= 1.0;\n";
  rc = lang_verify_collect_source("float.lore", fsrc, strlen(fsrc), NULL,
                                  &rep);
  CHECK(rc == 0);
  const LangVerifyObligation *unit = find_ob(&rep, "type.Unit.where.0");
  CHECK(unit != NULL && strcmp(unit->status, "runtime-checked") == 0);
  lang_verify_report_free(&rep);
}

static void test_no_contracts(void) {
  LangVerifyReport rep;
  int rc = collect_fixture("no_contracts.lore", NULL, &rep);
  CHECK(rc == 0);
  CHECK(rep.ok == 1);
  CHECK(rep.count == 0);
  CHECK(rep.proved == 0 && rep.failed == 0 && rep.unproved == 0);
  lang_verify_report_free(&rep);
}

static void test_unproved_and_malformed(void) {
  LangVerifyReport rep;
  int rc = collect_fixture("unsupported_refinement.lore", NULL, &rep);
  CHECK(rc == 1);
  CHECK(rep.ok == 0);
  CHECK(rep.unproved == 1);
  const LangVerifyObligation *w =
      find_ob(&rep, "type.Weird.where.0");
  CHECK(w != NULL && strcmp(w->status, "unproved") == 0);
  lang_verify_report_free(&rep);

  rc = collect_fixture("malformed.lore", NULL, &rep);
  CHECK(rc == 1);
  CHECK(rep.count == 0);
  CHECK(rep.ok == 0);
  lang_verify_report_free(&rep);

  rc = collect_fixture("does_not_exist.lore", NULL, &rep);
  CHECK(rc == 2);
  lang_verify_report_free(&rep);
}

static void test_waivers(void) {
  char wpath[1024];
  fixture_path(wpath, sizeof(wpath), "waivers.json");
  LangVerifyReport rep;
  int rc = collect_fixture("failed.lore", wpath, &rep);
  CHECK(rc == 0);
  CHECK(rep.ok == 1);
  CHECK(rep.failed == 0);
  CHECK(rep.waived == 2);
  const LangVerifyObligation *o =
      find_ob(&rep, "fn.impossible.requires.0");
  CHECK(o != NULL && strcmp(o->status, "waived") == 0);
  CHECK(o != NULL &&
        strstr(o->message, "deliberately unsatisfiable") != NULL);
  CHECK(o != NULL && strcmp(o->solver, "waiver") == 0);
  CHECK(o != NULL &&
        strcmp(o->waiver_reason,
               "deliberately unsatisfiable test fixture") == 0);
  CHECK(o != NULL &&
        strcmp(o->receipt,
               "solver=verify-v1;method=waiver;verdict=waived") == 0);
  lang_verify_report_free(&rep);

  char fpath[1024];
  fixture_path(fpath, sizeof(fpath), "failed.lore");
  Capture cap;
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_verify_file_ex(fpath, 1, 0, wpath);
  char *first = cap_end(&cap);
  CHECK(rc == 0 && first != NULL);
  CHECK(first != NULL && strstr(first, "\"status\":\"waived\"") != NULL);
  CHECK(first != NULL &&
        strstr(first, "\"waiver_reason\":\"deliberately unsatisfiable "
                      "test fixture\"") != NULL);
  CHECK(first != NULL &&
        strstr(first, "\"solver\":\"waiver\"") != NULL);
  CHECK(first != NULL &&
        strstr(first, "\"summary\":{\"proved\":1,\"runtime_checked\":0,"
                      "\"unproved\":0,\"failed\":0,\"waived\":2}") != NULL);
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_verify_file_ex(fpath, 1, 0, wpath);
  char *second = cap_end(&cap);
  CHECK(rc == 0 && second != NULL && first != NULL &&
        strcmp(first, second) == 0);
  free(first);
  free(second);

  char bad[1024];
  fixture_path(bad, sizeof(bad), "bad_waivers.json");
  rc = collect_fixture("failed.lore", bad, &rep);
  CHECK(rc == 2);
  lang_verify_report_free(&rep);

  rc = collect_fixture("failed.lore", "/nonexistent/waivers.json", &rep);
  CHECK(rc == 2);
  lang_verify_report_free(&rep);
}

static void test_unchecked_obligations(void) {
  LangVerifyReport rep;
  int rc = collect_fixture("unchecked_block.lore", NULL, &rep);
  CHECK(rc == 0);
  CHECK(rep.ok == 1);
  CHECK(rep.count == 3);
  CHECK(rep.proved == 1);
  CHECK(rep.runtime_checked == 2);
  const LangVerifyObligation *o =
      find_ob(&rep, "fn.guarded.unchecked.0");
  CHECK(o != NULL && strcmp(o->kind, "unchecked") == 0);
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  o = find_ob(&rep, "fn.guarded.unchecked.1");
  CHECK(o != NULL && strcmp(o->status, "runtime-checked") == 0);
  o = find_ob(&rep, "fn.guarded.unchecked.2");
  CHECK(o != NULL && strcmp(o->status, "runtime-checked") == 0);
  lang_verify_report_free(&rep);

  rc = collect_fixture("unchecked_impl.lore", NULL, &rep);
  CHECK(rc == 1);
  CHECK(rep.ok == 0);
  CHECK(rep.count == 3);
  CHECK(rep.proved == 1);
  CHECK(rep.unproved == 1);
  CHECK(rep.failed == 1);
  o = find_ob(&rep, "impl.Send.Holder.unchecked.0");
  CHECK(o != NULL && strcmp(o->kind, "unchecked") == 0);
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  o = find_ob(&rep, "impl.Share.Boxed.unchecked.0");
  CHECK(o != NULL && strcmp(o->status, "unproved") == 0);
  o = find_ob(&rep, "impl.Send.Broken.unchecked.0");
  CHECK(o != NULL && strcmp(o->status, "failed") == 0);
  lang_verify_report_free(&rep);

  char wpath[1024];
  fixture_path(wpath, sizeof(wpath), "unchecked_waivers.json");
  rc = collect_fixture("unchecked_impl.lore", wpath, &rep);
  CHECK(rc == 0);
  CHECK(rep.ok == 1);
  CHECK(rep.count == 3);
  CHECK(rep.proved == 1);
  CHECK(rep.waived == 2);
  CHECK(rep.unproved == 0);
  CHECK(rep.failed == 0);
  o = find_ob(&rep, "impl.Share.Boxed.unchecked.0");
  CHECK(o != NULL && strcmp(o->status, "waived") == 0);
  CHECK(o != NULL && strstr(o->message, "test_unchecked_waiver") != NULL);
  o = find_ob(&rep, "impl.Send.Broken.unchecked.0");
  CHECK(o != NULL && strcmp(o->status, "waived") == 0);
  lang_verify_report_free(&rep);
}

static void test_bounded_solver(void) {
  const char *positive =
      "type Split = u8 where self < 10 || self > 200;\n"
      "fn linear_implication(x: i32, y: i32) -> i32\n"
      "  requires x >= 0 && y >= 0 && x + y <= 10\n"
      "  requires x <= 10\n"
      "  ensures result <= 10\n"
      "{ return x + y; }\n"
      "fn disjunction(x: i32) -> i32\n"
      "  requires (x > 10) || (x <= 10)\n"
      "  ensures (x > 10) || (x <= 10)\n"
      "{ return x; }\n"
      "fn equality_prop(x: i32, y: i32) -> i32\n"
      "  requires x == y && y >= 0\n"
      "  ensures result == x\n"
      "{ return y; }\n"
      "fn split_prop(s: Split) -> u8\n"
      "  ensures result < 10 || result > 200\n"
      "{ return s; }\n"
      "fn measured(x: i32) -> i32\n"
      "  requires x >= 0\n"
      "  decreases x\n"
      "{ return x; }\n";
  LangVerifyReport rep;
  int rc = lang_verify_collect_source("solver_ok.lore", positive,
                                      strlen(positive), NULL, &rep);
  CHECK(rc == 0);
  CHECK(rep.ok == 1);
  CHECK(rep.diagnostic_count == 0);
  const LangVerifyObligation *o =
      find_ob(&rep, "fn.linear_implication.requires.1");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  CHECK(o != NULL && strcmp(o->solver, "linear-dnf") == 0);
  CHECK(o != NULL && strstr(o->receipt, "verdict=proved") != NULL);
  o = find_ob(&rep, "fn.linear_implication.ensures.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  CHECK(o != NULL && strcmp(o->solver, "linear-dnf") == 0);
  CHECK(o != NULL && strstr(o->formula, "result <= 10") != NULL);
  o = find_ob(&rep, "fn.disjunction.requires.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  CHECK(o != NULL && strcmp(o->solver, "linear-dnf") == 0);
  o = find_ob(&rep, "fn.disjunction.ensures.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  o = find_ob(&rep, "fn.equality_prop.ensures.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  CHECK(o != NULL && strcmp(o->solver, "linear-dnf") == 0);
  o = find_ob(&rep, "fn.split_prop.ensures.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  CHECK(o != NULL && strcmp(o->solver, "linear-dnf") == 0);
  o = find_ob(&rep, "fn.measured.decreases.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  const LangVerifyObligation *split = find_ob(&rep, "type.Split.where.0");
  CHECK(split != NULL && strcmp(split->status, "runtime-checked") == 0);
  CHECK(split != NULL && strstr(split->formula, "||") != NULL);
  lang_verify_report_free(&rep);

  const char *failure =
      "fn neq_contradiction(x: i32) -> i32\n"
      "  requires x == 5 && x != 5\n"
      "{ return x; }\n"
      "fn false_post(x: i32) -> i32\n"
      "  requires x >= 0 && x <= 10\n"
      "  ensures result > 100\n"
      "{ return x; }\n"
      "fn negative_decrease(x: i32) -> i32\n"
      "  decreases -1\n"
      "{ return x; }\n";
  rc = lang_verify_collect_source("solver_fail.lore", failure,
                                  strlen(failure), NULL, &rep);
  CHECK(rc == 1);
  CHECK(rep.ok == 0);
  o = find_ob(&rep, "fn.neq_contradiction.requires.0");
  CHECK(o != NULL && strcmp(o->status, "failed") == 0);
  CHECK(o != NULL && strcmp(o->solver, "linear-dnf") == 0);
  o = find_ob(&rep, "fn.false_post.ensures.0");
  CHECK(o != NULL && strcmp(o->status, "failed") == 0);
  o = find_ob(&rep, "fn.negative_decrease.decreases.0");
  CHECK(o != NULL && strcmp(o->status, "failed") == 0);
  lang_verify_report_free(&rep);
}

static void test_call_contracts(void) {
  const char *src =
      "fn positive(x: i32) -> i32\n"
      "  requires x > 0\n"
      "  ensures result > 0\n"
      "{ return x; }\n"
      "fn caller_ok(y: i32) -> i32\n"
      "  requires y > 0\n"
      "  ensures result > 0\n"
      "{ i32 z = positive(y); return z; }\n"
      "fn caller_bad(y: i32) -> i32\n"
      "  requires y < 0\n"
      "{ i32 z = positive(y); return z; }\n"
      "fn caller_ret(y: i32) -> i32\n"
      "  requires y > 0\n"
      "  ensures result > 0\n"
      "{ return positive(y); }\n";
  LangVerifyReport rep;
  int rc = lang_verify_collect_source("calls.lore", src, strlen(src), NULL,
                                      &rep);
  CHECK(rc == 1);
  CHECK(rep.ok == 0);
  const LangVerifyObligation *o =
      find_ob(&rep, "fn.caller_ok.call.positive.0.requires.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  CHECK(o != NULL && strcmp(o->kind, "requires") == 0);
  CHECK(o != NULL && strcmp(o->subject, "positive") == 0);
  CHECK(o != NULL && strcmp(o->formula, "(y > 0)") == 0);
  o = find_ob(&rep, "fn.caller_ok.ensures.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  CHECK(o != NULL && strcmp(o->solver, "linear-dnf") == 0);
  o = find_ob(&rep, "fn.caller_bad.call.positive.0.requires.0");
  CHECK(o != NULL && strcmp(o->status, "failed") == 0);
  o = find_ob(&rep, "fn.caller_bad.requires.0");
  CHECK(o != NULL && strcmp(o->status, "runtime-checked") == 0);
  o = find_ob(&rep, "fn.caller_ret.call.positive.0.requires.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  o = find_ob(&rep, "fn.caller_ret.ensures.0");
  CHECK(o != NULL && strcmp(o->status, "proved") == 0);
  CHECK(o != NULL && strcmp(o->solver, "linear-dnf") == 0);
  lang_verify_report_free(&rep);
}

static void test_formula_validation_diagnostics(void) {
  const char *src =
      "fn is_ok(v: i32) -> bool { return v > 0; }\n"
      "fn bad_call(x: i32) -> i32\n"
      "  requires is_ok(x)\n"
      "{ return x; }\n"
      "fn divzero(x: i32) -> i32\n"
      "  requires 1 / 0 == 0\n"
      "{ return x; }\n"
      "fn overflow(x: i32) -> i32\n"
      "  requires 18446744073709551615 * 18446744073709551615 > 0\n"
      "{ return x; }\n"
      "fn addmax(x: i32) -> i32\n"
      "  requires 2147483647i32 + 1i32 > 0\n"
      "{ return x; }\n"
      "type BadDiv = i32 where self / 0 > 1;\n"
      "type BadParse = i32 where opaque(self);\n";
  LangVerifyReport rep;
  int rc = lang_verify_collect_source("formula_errors.lore", src,
                                      strlen(src), NULL, &rep);
  CHECK(rc == 1);
  CHECK(rep.ok == 0);
  CHECK(rep.diagnostic_count == 6);
  int saw_call = 0;
  int saw_div = 0;
  int saw_overflow = 0;
  int saw_parse = 0;
  for (size_t i = 0; i < rep.diagnostic_count; i++) {
    const LangVerifyDiagnostic *d = &rep.diagnostics[i];
    CHECK(strcmp(d->code, "E0353") == 0);
    if (strstr(d->message, "call expression") != NULL) {
      saw_call = 1;
    }
    if (strstr(d->message, "division or modulo by zero") != NULL) {
      saw_div = 1;
    }
    if (strstr(d->message, "constant overflow") != NULL) {
      saw_overflow = 1;
    }
    if (strstr(d->message, "malformed or unsupported refinement") != NULL) {
      saw_parse = 1;
    }
  }
  CHECK(saw_call && saw_div && saw_overflow && saw_parse);
  const char *ids[] = {"fn.bad_call.requires.0", "fn.divzero.requires.0",
                       "fn.overflow.requires.0", "fn.addmax.requires.0",
                       "type.BadDiv.where.0", "type.BadParse.where.0"};
  for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
    const LangVerifyObligation *o = find_ob(&rep, ids[i]);
    CHECK(o != NULL && strcmp(o->status, "unproved") == 0);
    CHECK(o != NULL && strcmp(o->solver, "formula-rejected") == 0);
    CHECK(o != NULL && strcmp(o->formula, "<rejected>") == 0);
  }
  lang_verify_report_free(&rep);

  /* JSON query output carries E0353 diagnostics alongside obligations. */
  Capture cap;
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_verify_source("formula_errors.lore", src, strlen(src), 1, 0,
                          NULL);
  char *out = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(out != NULL && strstr(out, "\"diagnostics\":[{") != NULL);
  CHECK(out != NULL && strstr(out, "\"code\":\"E0353\"") != NULL);
  CHECK(out != NULL && strstr(out, "\"solver\":\"formula-rejected\"") !=
                          NULL);
  free(out);
}

static void test_json_and_list_output(void) {
  char path[1024];
  fixture_path(path, sizeof(path), "proved.lore");
  Capture cap;
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  int rc = lang_verify_file(path, 1, 0);
  char *out = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(out != NULL);
  if (out != NULL) {
    CHECK(strstr(out, "\"schema_version\":1") != NULL);
    CHECK(strstr(out, "\"ok\":true") != NULL);
    CHECK(strstr(out, "\"diagnostics\":[]") != NULL);
    CHECK(strstr(out, "\"obligations\":[") != NULL);
    CHECK(strstr(out, "\"id\":\"fn.bump.requires.0\"") != NULL);
    CHECK(strstr(out, "\"kind\":\"requires\"") != NULL);
    CHECK(strstr(out, "\"subject\":\"bump\"") != NULL);
    CHECK(strstr(out, "\"status\":\"proved\"") != NULL);
    CHECK(strstr(out, "\"status\":\"runtime-checked\"") != NULL);
    CHECK(strstr(out, "\"line\":2,\"column\":3") != NULL);
    CHECK(strstr(out, "\"message\":") != NULL);
    CHECK(strstr(out, "\"formula\":\"(x > 0)\"") != NULL);
    CHECK(strstr(out, "\"solver\":\"residual\"") != NULL);
    CHECK(strstr(out, "\"receipt\":\"solver=verify-v1;method=residual;"
                     "verdict=runtime-checked\"") != NULL);
    CHECK(strstr(out, "\"waiver_reason\":\"\"") != NULL);
    CHECK(strstr(out, "\"summary\":{\"proved\":3,\"runtime_checked\":1,"
                     "\"unproved\":0,\"failed\":0,\"waived\":0}") != NULL);
    CHECK(strstr(out, "\"receipt\":{\"solver\":\"verify-v1\","
                     "\"limits\":{\"variables\":12,\"constraints\":160,"
                     "\"branches\":24,\"literals\":48}") != NULL);
  }
  /* Byte-identical repeated query output (determinism). */
  char *first_json = out;
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_verify_file(path, 1, 0);
  char *second_json = cap_end(&cap);
  CHECK(rc == 0 && first_json != NULL && second_json != NULL &&
        strcmp(first_json, second_json) == 0);
  free(second_json);
  free(first_json);

  /* --list human report goes to stderr and includes all obligations. */
  fixture_path(path, sizeof(path), "refinement.lore");
  CHECK(cap_begin(&cap, STDERR_FILENO));
  rc = lang_verify_file(path, 0, 1);
  out = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(out != NULL);
  if (out != NULL) {
    CHECK(strstr(out, "runtime-checked type.Month.where.0") != NULL);
    CHECK(strstr(out, "proved          type.Bounded.where.0") != NULL);
    CHECK(strstr(out, "proved          fn.month_ge.ensures.0") != NULL);
    CHECK(strstr(out, "[residual]") != NULL);
    CHECK(strstr(out, "[interval]") != NULL);
    CHECK(strstr(out, "verify: ok") != NULL);
  }
  free(out);

  /* Non-list human output omits proved/runtime-checked rows. */
  CHECK(cap_begin(&cap, STDERR_FILENO));
  rc = lang_verify_file(path, 0, 0);
  out = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(out != NULL);
  if (out != NULL) {
    CHECK(strstr(out, "type.Month.where.0") == NULL);
    CHECK(strstr(out, "verify: ok") != NULL);
  }
  free(out);

  /* Failed obligations produce exit 1 in JSON mode too. */
  fixture_path(path, sizeof(path), "failed.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_verify_file(path, 1, 0);
  out = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(out != NULL && strstr(out, "\"ok\":false") != NULL);
  free(out);

  /* Parse errors in JSON mode report diagnostics and exit 1. */
  fixture_path(path, sizeof(path), "malformed.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_verify_file(path, 1, 0);
  out = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(out != NULL && strstr(out, "\"diagnostics\":[") != NULL);
  free(out);
}


static void test_waiver_registry_validation(void) {
  LangVerifyReport rep;
  char wpath[1024];

  /* Duplicate IDs fail closed at registry load (exit 2). */
  char *dup = write_temp_json(
      "{\"fn.guarded.unchecked.0\":\"a\",\"fn.guarded.unchecked.0\":\"b\"}");
  CHECK(dup != NULL);
  if (dup != NULL) {
    int rc = collect_fixture("unchecked_block.lore", dup, &rep);
    CHECK(rc == 2);
    lang_verify_report_free(&rep);
    unlink(dup);
    free(dup);
  }

  /* Blanket/wildcard IDs are rejected. */
  char *wild = write_temp_json("{\"fn.*\":\"too broad\"}");
  CHECK(wild != NULL);
  if (wild != NULL) {
    int rc = collect_fixture("unchecked_block.lore", wild, &rep);
    CHECK(rc == 2);
    lang_verify_report_free(&rep);
    unlink(wild);
    free(wild);
  }

  /* Empty reasons are rejected. */
  char *empty = write_temp_json("{\"fn.guarded.unchecked.0\":\"\"}");
  CHECK(empty != NULL);
  if (empty != NULL) {
    int rc = collect_fixture("unchecked_block.lore", empty, &rep);
    CHECK(rc == 2);
    lang_verify_report_free(&rep);
    unlink(empty);
    free(empty);
  }

  /* Unknown/stale IDs fail verification with registered E0346. */
  char *stale = write_temp_json(
      "{\"fn.guarded.unchecked.99\":\"stale site binding\"}");
  CHECK(stale != NULL);
  if (stale != NULL) {
    int rc = collect_fixture("unchecked_block.lore", stale, &rep);
    CHECK(rc == 1);
    lang_verify_report_free(&rep);

    fixture_path(wpath, sizeof(wpath), "unchecked_block.lore");
    Capture cap;
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    rc = lang_verify_file_ex(wpath, 1, 0, stale);
    char *out = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(out != NULL && strstr(out, "\"code\":\"E0346\"") != NULL);
    CHECK(out != NULL && strstr(out, "does not bind") != NULL);
    free(out);
    unlink(stale);
    free(stale);
  }
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_fixture_dir = argv[1];
  }
  test_proved();
  test_linear_and_if_guards();
  test_failed();
  test_refinement();
  test_no_contracts();
  test_unproved_and_malformed();
  test_waivers();
  test_unchecked_obligations();
  test_bounded_solver();
  test_call_contracts();
  test_formula_validation_diagnostics();
  test_json_and_list_output();
  test_waiver_registry_validation();
  fprintf(stderr, "test_verify: %d checks, %d failures\n", g_checks,
          g_failures);
  return g_failures == 0 ? 0 : 1;
}
