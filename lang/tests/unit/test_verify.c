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
  CHECK(o != NULL && strcmp(o->status, "runtime-checked") == 0);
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
  lang_verify_report_free(&rep);

  char bad[1024];
  fixture_path(bad, sizeof(bad), "bad_waivers.json");
  rc = collect_fixture("failed.lore", bad, &rep);
  CHECK(rc == 2);
  lang_verify_report_free(&rep);

  rc = collect_fixture("failed.lore", "/nonexistent/waivers.json", &rep);
  CHECK(rc == 2);
  lang_verify_report_free(&rep);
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
    CHECK(strstr(out, "\"obligations\":[") != NULL);
    CHECK(strstr(out, "\"id\":\"fn.bump.requires.0\"") != NULL);
    CHECK(strstr(out, "\"kind\":\"requires\"") != NULL);
    CHECK(strstr(out, "\"status\":\"proved\"") != NULL);
    CHECK(strstr(out, "\"status\":\"runtime-checked\"") != NULL);
    CHECK(strstr(out, "\"line\":2,\"column\":3") != NULL);
    CHECK(strstr(out, "\"message\":") != NULL);
    CHECK(strstr(out, "\"summary\":{\"proved\":3,\"runtime_checked\":1,"
                     "\"unproved\":0,\"failed\":0,\"waived\":0}") != NULL);
  }
  free(out);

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
  test_json_and_list_output();
  fprintf(stderr, "test_verify: %d checks, %d failures\n", g_checks,
          g_failures);
  return g_failures == 0 ? 0 : 1;
}
