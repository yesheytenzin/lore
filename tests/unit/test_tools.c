/* Standalone unit tests for the Lang formatting, lint and fix tools.
 *
 * Build (from lang/):
 *   cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
 *      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
 *      -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
 *      -fno-common -Werror=implicit-function-declaration -Werror \
 *      tests/unit/test_tools.c src/tools/fmt.c src/tools/lint.c \
 *      src/tools/fix.c src/frontend/all.c -o /tmp/tools_test
 *   /tmp/tools_test [fixture_dir]
 *
 * Default fixture_dir is "tests/tools". */
#include "tools/fix.h"
#include "tools/fmt.h"
#include "tools/lint.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_checks;
static int g_failures;
static const char *g_fixture_dir = "tests/tools";

#define CHECK(cond)                                                           \
  do {                                                                        \
    g_checks++;                                                               \
    if (!(cond)) {                                                            \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
    }                                                                         \
  } while (0)

static void fixture_path(char *buf, size_t cap, const char *name) {
  (void)snprintf(buf, cap, "%s/%s", g_fixture_dir, name);
}

static void tests_root_path(char *buf, size_t cap, const char *rel) {
  (void)snprintf(buf, cap, "%s/../%s", g_fixture_dir, rel);
}

static char *read_file(const char *path, size_t *out_len) {
  if (out_len != NULL) {
    *out_len = 0;
  }
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return NULL;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return NULL;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return NULL;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return NULL;
  }
  size_t n = (size_t)sz;
  char *buf = (char *)malloc(n + 1u);
  if (buf == NULL) {
    fclose(f);
    return NULL;
  }
  size_t got = 0;
  if (n > 0) {
    got = fread(buf, 1, n, f);
  }
  fclose(f);
  if (got != n) {
    free(buf);
    return NULL;
  }
  buf[n] = '\0';
  if (out_len != NULL) {
    *out_len = n;
  }
  return buf;
}

static char *make_temp_from(const char *content, size_t len) {
  const char *dirs[2] = {"/tmp/opencode", "/tmp"};
  char tmpl[256];
  int fd = -1;
  for (int i = 0; i < 2; i++) {
    (void)snprintf(tmpl, sizeof(tmpl), "%s/lang_tools_XXXXXX", dirs[i]);
    fd = mkstemp(tmpl);
    if (fd >= 0) {
      break;
    }
  }
  if (fd < 0) {
    return NULL;
  }
  size_t off = 0;
  while (off < len) {
    ssize_t w = write(fd, content + off, len - off);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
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

static char *make_temp_copy(const char *src_path) {
  size_t len = 0;
  char *content = read_file(src_path, &len);
  if (content == NULL) {
    return NULL;
  }
  char *path = make_temp_from(content, len);
  free(content);
  return path;
}

static int count_substr(const char *haystack, const char *needle) {
  int count = 0;
  size_t nlen = strlen(needle);
  if (nlen == 0) {
    return 0;
  }
  const char *p = haystack;
  while ((p = strstr(p, needle)) != NULL) {
    count++;
    p += nlen;
  }
  return count;
}

typedef struct StdoutCap {
  FILE *tmp;
  int saved;
} StdoutCap;

static int cap_begin(StdoutCap *c, const char *path) {
  (void)path;
  fflush(stdout);
  c->tmp = tmpfile();
  if (c->tmp == NULL) {
    return 0;
  }
  c->saved = dup(STDOUT_FILENO);
  if (c->saved < 0) {
    fclose(c->tmp);
    return 0;
  }
  if (dup2(fileno(c->tmp), STDOUT_FILENO) < 0) {
    close(c->saved);
    fclose(c->tmp);
    return 0;
  }
  return 1;
}

static char *cap_end(StdoutCap *c) {
  fflush(stdout);
  (void)dup2(c->saved, STDOUT_FILENO);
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
  size_t n = (size_t)sz;
  char *buf = (char *)malloc(n + 1u);
  if (buf == NULL) {
    fclose(c->tmp);
    return NULL;
  }
  size_t got = 0;
  if (n > 0) {
    got = fread(buf, 1, n, c->tmp);
  }
  fclose(c->tmp);
  if (got != n) {
    free(buf);
    return NULL;
  }
  buf[n] = '\0';
  return buf;
}

static void test_fmt_source(void) {
  char path[512];
  fixture_path(path, sizeof(path), "formatted.lore");
  size_t flen = 0;
  char *formatted = read_file(path, &flen);
  CHECK(formatted != NULL);
  if (formatted == NULL) {
    return;
  }
  size_t olen = 0;
  int changed = 1;
  char *out = lang_fmt_source(formatted, flen, &olen, &changed);
  CHECK(out != NULL);
  CHECK(changed == 0);
  CHECK(out != NULL && olen == flen && memcmp(out, formatted, flen) == 0);
  free(out);
  free(formatted);

  fixture_path(path, sizeof(path), "messy.lore");
  size_t mlen = 0;
  char *messy = read_file(path, &mlen);
  CHECK(messy != NULL);
  fixture_path(path, sizeof(path), "expected_formatted.lore");
  size_t elen = 0;
  char *expected = read_file(path, &elen);
  CHECK(expected != NULL);
  if (messy != NULL && expected != NULL) {
    changed = 0;
    olen = 0;
    out = lang_fmt_source(messy, mlen, &olen, &changed);
    CHECK(out != NULL);
    CHECK(changed == 1);
    if (out != NULL) {
      CHECK(olen == elen && memcmp(out, expected, elen) == 0);
      CHECK(strstr(out, "// leading comment") != NULL);
      CHECK(strstr(out, "// line comment attached") != NULL);
      CHECK(strstr(out, "// trailing comment") != NULL);
      CHECK(strstr(out, "/* block comment") != NULL);
      CHECK(strstr(out, "\"a + b // not a comment /* nope */\"") != NULL);
      CHECK(strchr(out, '\r') == NULL);
      /* Re-formatting is idempotent. */
      size_t olen2 = 0;
      int changed2 = 1;
      char *out2 = lang_fmt_source(out, olen, &olen2, &changed2);
      CHECK(out2 != NULL);
      CHECK(changed2 == 0);
      CHECK(out2 != NULL && olen2 == olen && memcmp(out2, out, olen) == 0);
      free(out2);
    }
    free(out);
  }
  free(messy);
  free(expected);

  /* CRLF normalization + final newline. */
  const char *crlf = "fn main() -> i32 {\r\n\treturn 1;\r\n}";
  changed = 0;
  olen = 0;
  out = lang_fmt_source(crlf, strlen(crlf), &olen, &changed);
  CHECK(out != NULL);
  CHECK(changed == 1);
  if (out != NULL) {
    const char *want = "fn main() -> i32 {\n    return 1;\n}\n";
    CHECK(strcmp(out, want) == 0);
  }
  free(out);

  /* Excess blank lines collapse to at most one blank line. */
  const char *blanks = "fn main() -> i32 {\n\n\n\n    return 0;\n}\n";
  changed = 0;
  olen = 0;
  out = lang_fmt_source(blanks, strlen(blanks), &olen, &changed);
  CHECK(out != NULL);
  if (out != NULL) {
    const char *want = "fn main() -> i32 {\n\n    return 0;\n}\n";
    CHECK(strcmp(out, want) == 0);
  }
  free(out);

  /* Trailing whitespace trimming and no-final-newline handling. */
  const char *ws = "const X: i32 = 1;   \n";
  changed = 0;
  olen = 0;
  out = lang_fmt_source(ws, strlen(ws), &olen, &changed);
  CHECK(out != NULL);
  CHECK(out != NULL && strcmp(out, "const X: i32 = 1;\n") == 0);
  free(out);

  /* Syntax errors are refused. */
  const char *bad = "fn main( -> i32 { return 0; }\n";
  changed = 0;
  olen = 0;
  out = lang_fmt_source(bad, strlen(bad), &olen, &changed);
  CHECK(out == NULL);
  CHECK(changed == 0);
  free(out);
}

static void test_fmt_file(void) {
  char path[512];
  fixture_path(path, sizeof(path), "formatted.lore");
  char *tmp = make_temp_copy(path);
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    StdoutCap cap;
    CHECK(cap_begin(&cap, tmp));
    int rc = lang_fmt_file(tmp, 1, 0, 1);
    char *json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL);
    if (json != NULL) {
      CHECK(strstr(json, "\"schema_version\":1") != NULL);
      CHECK(strstr(json, "\"command\":\"fmt\"") != NULL);
      CHECK(strstr(json, "\"ok\":true") != NULL);
      CHECK(strstr(json, "\"changed\":false") != NULL);
    }
    free(json);
    unlink(tmp);
    free(tmp);
  }

  fixture_path(path, sizeof(path), "messy.lore");
  size_t mlen = 0;
  char *messy = read_file(path, &mlen);
  fixture_path(path, sizeof(path), "expected_formatted.lore");
  size_t elen = 0;
  char *expected = read_file(path, &elen);
  tmp = make_temp_copy(path);
  fixture_path(path, sizeof(path), "messy.lore");
  char *tmp_messy = make_temp_copy(path);
  CHECK(tmp != NULL && tmp_messy != NULL);
  if (tmp != NULL && tmp_messy != NULL && messy != NULL && expected != NULL) {
    StdoutCap cap;
    CHECK(cap_begin(&cap, tmp_messy));
    int rc = lang_fmt_file(tmp_messy, 1, 0, 1);
    char *json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL);
    if (json != NULL) {
      CHECK(strstr(json, "\"changed\":true") != NULL);
      CHECK(strstr(json, "\"ok\":true") != NULL);
    }
    free(json);
    size_t unchanged_len = 0;
    char *unchanged = read_file(tmp_messy, &unchanged_len);
    CHECK(unchanged != NULL && unchanged_len == mlen &&
          memcmp(unchanged, messy, mlen) == 0);
    free(unchanged);

    CHECK(lang_fmt_file(tmp_messy, 0, 1, 0) == 0);
    size_t got_len = 0;
    char *got = read_file(tmp_messy, &got_len);
    CHECK(got != NULL && got_len == elen && memcmp(got, expected, elen) == 0);
    free(got);
    CHECK(lang_fmt_file(tmp_messy, 1, 0, 0) == 0);

    /* Write mode on an already formatted file succeeds without changes. */
    CHECK(lang_fmt_file(tmp, 0, 1, 0) == 0);
  }
  free(tmp);
  free(tmp_messy);
  free(messy);
  free(expected);

  /* Missing file is an I/O error (2). */
  CHECK(lang_fmt_file("/tmp/opencode/definitely_missing_lang_tools.lore", 1, 0,
                      0) == 2);

  /* Invalid UTF-8 / binary input is refused and left untouched. */
  const char bin[] = {(char)0xFF, (char)0xFE, '\n'};
  char *bt = make_temp_from(bin, sizeof(bin));
  CHECK(bt != NULL);
  if (bt != NULL) {
    StdoutCap cap;
    CHECK(cap_begin(&cap, bt));
    int rc = lang_fmt_file(bt, 0, 1, 1);
    char *json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL && strstr(json, "\"ok\":false") != NULL);
    free(json);
    size_t blen = 0;
    char *after = read_file(bt, &blen);
    CHECK(after != NULL && blen == sizeof(bin) &&
          memcmp(after, bin, sizeof(bin)) == 0);
    free(after);
    unlink(bt);
    free(bt);
  }
}

static void test_lint(void) {
  char valid[512];
  tests_root_path(valid, sizeof(valid), "frontend/valid.lore");
  StdoutCap cap;
  CHECK(cap_begin(&cap, valid));
  int rc = lang_lint_file(valid, 1);
  char *json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
  }
  free(json);

  char conf[512];
  tests_root_path(conf, sizeof(conf), "conformance/lint_unused_value.lore");
  CHECK(cap_begin(&cap, conf));
  rc = lang_lint_file(conf, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"schema_version\":1") != NULL);
    CHECK(strstr(json, "\"code\":\"W0101\"") != NULL);
    CHECK(strstr(json, "\"severity\":\"warning\"") != NULL);
    CHECK(strstr(json, "\"line\":3") != NULL);
    CHECK(strstr(json, "\"end_line\":3") != NULL);
    CHECK(strstr(json, "\"file\":") != NULL);
    CHECK(strstr(json, "\"message\":\"unused value") != NULL);
  }
  free(json);

  char path[512];
  fixture_path(path, sizeof(path), "lint_unused.lore");
  CHECK(cap_begin(&cap, path));
  rc = lang_lint_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(count_substr(json, "\"code\":\"W0101\"") == 4);
    CHECK(strstr(json, "\"line\":2") != NULL);
    CHECK(strstr(json, "\"line\":4") != NULL);
    CHECK(strstr(json, "\"line\":5") != NULL);
    CHECK(strstr(json, "\"line\":6") != NULL);
    CHECK(strstr(json, "\"line\":8") == NULL);
    CHECK(strstr(json, "\"line\":9") == NULL);
    CHECK(strstr(json, "\"line\":11") == NULL);
  }
  free(json);

  /* Human mode returns the same warning status. */
  rc = lang_lint_file(path, 0);
  CHECK(rc == 1);

  fixture_path(path, sizeof(path), "lint_suppressed.lore");
  CHECK(cap_begin(&cap, path));
  rc = lang_lint_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL &&
        strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
  free(json);

  fixture_path(path, sizeof(path), "lint_syntax.lore");
  CHECK(cap_begin(&cap, path));
  rc = lang_lint_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"severity\":\"error\"") != NULL);
    CHECK(strstr(json, "\"code\":\"E000") != NULL);
    CHECK(strstr(json, "\"W0101\"") == NULL);
  }
  free(json);

  /* Direct findings API. */
  size_t src_len = 0;
  fixture_path(path, sizeof(path), "lint_unused.lore");
  char *src = read_file(path, &src_len);
  CHECK(src != NULL);
  if (src != NULL) {
    LangLintFinding *findings = NULL;
    size_t nfind = 0;
    LangDiag diag;
    lang_diag_init(&diag);
    rc = lang_lint_findings(src, src_len, path, &findings, &nfind, &diag);
    CHECK(rc == 0);
    CHECK(nfind == 4);
    CHECK(findings != NULL && findings[0].code != NULL &&
          strcmp(findings[0].code, "W0101") == 0);
    lang_lint_findings_free(findings);
  }
  free(src);

  CHECK(lang_lint_file("/tmp/opencode/definitely_missing_lang_tools.lore", 1) ==
        2);
}

static void test_fix(void) {
  char path[512];
  fixture_path(path, sizeof(path), "lint_unused.lore");
  size_t orig_len = 0;
  char *orig = read_file(path, &orig_len);
  char *tmp = make_temp_copy(path);
  CHECK(orig != NULL && tmp != NULL);
  if (orig != NULL && tmp != NULL) {
    StdoutCap cap;
    CHECK(cap_begin(&cap, tmp));
    int rc = lang_fix_file(tmp, "unused-value", 1, 0, 1);
    char *json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL);
    if (json != NULL) {
      CHECK(strstr(json, "\"schema_version\":1") != NULL);
      CHECK(strstr(json, "\"command\":\"fix\"") != NULL);
      CHECK(strstr(json, "\"rule\":\"unused-value\"") != NULL);
      CHECK(strstr(json, "\"changed\":true") != NULL);
    }
    free(json);
    size_t after_len = 0;
    char *after = read_file(tmp, &after_len);
    CHECK(after != NULL && after_len == orig_len &&
          memcmp(after, orig, orig_len) == 0);
    free(after);

    CHECK(cap_begin(&cap, tmp));
    rc = lang_fix_file(tmp, "unused-value", 0, 1, 1);
    json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL && strstr(json, "\"changed\":true") != NULL);
    free(json);

    size_t fixed_len = 0;
    char *fixed = read_file(tmp, &fixed_len);
    CHECK(fixed != NULL);
    if (fixed != NULL) {
      CHECK(strstr(fixed, "1 + 2") == NULL);
      CHECK(strstr(fixed, "x * 2") == NULL);
      CHECK(strstr(fixed, "-x;") == NULL);
      CHECK(strstr(fixed, "true;") == NULL);
      CHECK(strstr(fixed, "x = x + 1;") != NULL);
      CHECK(strstr(fixed, "helper(x);") != NULL);
      CHECK(strstr(fixed, "return x;") != NULL);
      CHECK(count_substr(fixed, "@allow(") == 3);
      /* Suppressed statements are retained; fixes respect @allow. */
      CHECK(strstr(fixed, "4 + 5;") != NULL);
      CHECK(strstr(fixed, "6 + 7;") != NULL);
      CHECK(strstr(fixed, "8 + 9;") != NULL);
    }
    free(fixed);

    /* Fixed file is clean for the linter and a second fix is a no-op. */
    CHECK(cap_begin(&cap, tmp));
    rc = lang_lint_file(tmp, 1);
    json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL &&
          strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
    free(json);
    CHECK(lang_fix_file(tmp, "unused-value", 1, 0, 0) == 0);
    CHECK(lang_fix_file(tmp, "unused-value", 0, 1, 0) == 0);
    unlink(tmp);
    free(tmp);
  }
  free(orig);

  /* Whitespace/format rule. */
  fixture_path(path, sizeof(path), "messy.lore");
  size_t mlen = 0;
  char *messy = read_file(path, &mlen);
  fixture_path(path, sizeof(path), "expected_formatted.lore");
  size_t elen = 0;
  char *expected = read_file(path, &elen);
  fixture_path(path, sizeof(path), "messy.lore");
  tmp = make_temp_copy(path);
  CHECK(tmp != NULL && messy != NULL && expected != NULL);
  if (tmp != NULL && messy != NULL && expected != NULL) {
    CHECK(lang_fix_file(tmp, "whitespace", 1, 0, 0) == 1);
    CHECK(lang_fix_file(tmp, "format", 1, 0, 0) == 1);
    size_t before_len = 0;
    char *before = read_file(tmp, &before_len);
    CHECK(before != NULL && before_len == mlen &&
          memcmp(before, messy, mlen) == 0);
    free(before);
    CHECK(lang_fix_file(tmp, "whitespace", 0, 1, 0) == 0);
    size_t got_len = 0;
    char *got = read_file(tmp, &got_len);
    CHECK(got != NULL && got_len == elen && memcmp(got, expected, elen) == 0);
    free(got);
    CHECK(lang_fix_file(tmp, "format", 1, 0, 0) == 0);
    unlink(tmp);
    free(tmp);
  }
  free(messy);
  free(expected);

  /* "all" removes unused values then formats. */
  const char *inline_src = "fn main() -> i32 { 1 + 2; return 0; }";
  tmp = make_temp_from(inline_src, strlen(inline_src));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    CHECK(lang_fix_file(tmp, "all", 1, 0, 0) == 1);
    CHECK(lang_fix_file(tmp, "all", 0, 1, 0) == 0);
    size_t got_len = 0;
    char *got = read_file(tmp, &got_len);
    CHECK(got != NULL);
    if (got != NULL) {
      CHECK(strcmp(got, "fn main() -> i32 {\n    return 0;\n}\n") == 0);
    }
    free(got);
    CHECK(lang_fix_file(tmp, "all", 1, 0, 0) == 0);
    unlink(tmp);
    free(tmp);
  }

  /* Syntax error: report error and leave file untouched. */
  fixture_path(path, sizeof(path), "lint_syntax.lore");
  tmp = make_temp_copy(path);
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    size_t slen = 0;
    char *sorig = read_file(tmp, &slen);
    StdoutCap cap;
    CHECK(cap_begin(&cap, tmp));
    int rc = lang_fix_file(tmp, "unused-value", 0, 1, 1);
    char *json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL && strstr(json, "\"ok\":false") != NULL);
    free(json);
    size_t alen = 0;
    char *after = read_file(tmp, &alen);
    CHECK(sorig != NULL && after != NULL && alen == slen &&
          memcmp(sorig, after, slen) == 0);
    free(sorig);
    free(after);
    unlink(tmp);
    free(tmp);
  }

  /* Unknown rule / missing file / binary input. */
  CHECK(lang_fix_file(path, "no-such-rule", 0, 1, 0) == 2);
  CHECK(lang_fix_file("/tmp/opencode/definitely_missing_lang_tools.lore",
                      "unused-value", 1, 0, 0) == 2);
  const char bin[] = {(char)0xFF, '\n'};
  tmp = make_temp_from(bin, sizeof(bin));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    CHECK(lang_fix_file(tmp, "all", 0, 1, 0) == 1);
    size_t blen = 0;
    char *after = read_file(tmp, &blen);
    CHECK(after != NULL && blen == sizeof(bin) &&
          memcmp(after, bin, sizeof(bin)) == 0);
    free(after);
    unlink(tmp);
    free(tmp);
  }
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_fixture_dir = argv[1];
  }
  test_fmt_source();
  test_fmt_file();
  test_lint();
  test_fix();
  printf("tools tests: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
