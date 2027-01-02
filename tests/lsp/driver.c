/* Test harness for the Lang LSP library.
 *
 * Default mode serves JSON-RPC on stdin/stdout. `--utf16-test` runs the
 * built-in UTF-16 conversion and single-message API self tests. */
#include "lsp/lsp.h"
#include "tools/fmt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int check_utf16(const char *line, size_t len, uint32_t scalar_col,
                       uint32_t want, const char *label) {
  uint32_t got = lang_lsp_utf16_col(line, len, scalar_col);
  if (got != want) {
    fprintf(stderr, "utf16 test %s: got %u want %u\n", label,
            (unsigned)got, (unsigned)want);
    return 1;
  }
  return 0;
}

static int cancel_now(void *ud) {
  int *calls = (int *)ud;
  (*calls)++;
  return 1;
}

static int cancel_never(void *ud) {
  int *calls = (int *)ud;
  (*calls)++;
  return 0;
}

static int run_self_tests(void) {
  int failures = 0;
  failures += check_utf16("abc", 3, 0, 0, "ascii col 0");
  failures += check_utf16("abc", 3, 3, 3, "ascii full");
  failures += check_utf16("abc", 3, 99, 3, "ascii clamp");
  /* é = U+00E9 (2 UTF-8 bytes, 1 UTF-16 unit) */
  failures += check_utf16("a\xC3\xA9z", 4, 0, 0, "2byte col 0");
  failures += check_utf16("a\xC3\xA9z", 4, 1, 1, "2byte col 1");
  failures += check_utf16("a\xC3\xA9z", 4, 2, 2, "2byte col 2");
  failures += check_utf16("a\xC3\xA9z", 4, 3, 3, "2byte col 3");
  /* € = U+20AC (3 UTF-8 bytes, 1 UTF-16 unit) */
  failures += check_utf16("\xE2\x82\xACx", 4, 1, 1, "3byte col 1");
  failures += check_utf16("\xE2\x82\xACx", 4, 2, 2, "3byte col 2");
  /* emoji U+1F600 (4 UTF-8 bytes, 2 UTF-16 units) */
  failures += check_utf16("a\xF0\x9F\x98\x80z", 6, 1, 1, "emoji before");
  failures += check_utf16("a\xF0\x9F\x98\x80z", 6, 2, 3, "emoji span");
  failures += check_utf16("a\xF0\x9F\x98\x80z", 6, 3, 4, "emoji after");
  /* invalid byte counts as one replacement scalar */
  failures += check_utf16("\xFFq", 2, 1, 1, "invalid byte");
  failures += check_utf16("", 0, 5, 0, "empty");

  char *out = NULL;
  int rc = lang_lsp_handle_message(
      "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"initialize\","
      "\"params\":{}}",
      &out);
  if (rc != 0 || out == NULL || strstr(out, "\"textDocumentSync\":2") == NULL ||
      strstr(out, "\"id\":7") == NULL) {
    fprintf(stderr, "single-message initialize test failed\n");
    failures++;
  }
  free(out);
  out = NULL;
  rc = lang_lsp_handle_message("{bad json", &out);
  if (rc != 0 || out == NULL || strstr(out, "-32700") == NULL) {
    fprintf(stderr, "single-message parse error test failed\n");
    failures++;
  }
  free(out);

  const char *src = "fn f() -> i32 {\nreturn 1;\n}\n";
  size_t run_len = 0;
  int run_changed = 0;
  int run_cancelled = 0;
  int calls = 0;
  char *canceled = lang_fmt_source_cancellable(
      src, strlen(src), &run_len, &run_changed, &run_cancelled, cancel_now,
      &calls);
  if (canceled != NULL || run_cancelled != 1 || calls != 1) {
    fprintf(stderr, "fmt cancellation test failed\n");
    failures++;
  }
  free(canceled);
  calls = 0;
  run_len = 0;
  run_changed = 0;
  run_cancelled = 0;
  char *formatted = lang_fmt_source_cancellable(
      src, strlen(src), &run_len, &run_changed, &run_cancelled, cancel_never,
      &calls);
  if (formatted == NULL || run_cancelled != 0 || run_changed != 1 ||
      calls == 0) {
    fprintf(stderr, "fmt cancellation success-path test failed\n");
    failures++;
  }
  free(formatted);
  return failures == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
  if (argc > 1 && strcmp(argv[1], "--utf16-test") == 0) {
    return run_self_tests();
  }
  return lang_lsp_run(STDIN_FILENO, STDOUT_FILENO);
}
