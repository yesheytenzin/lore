/* Standalone unit tests for the Lang formatting, lint and fix tools.
 *
 * Build (from lang/):
 *   cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
 *      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
 *      -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
 *      -fno-common -Werror=implicit-function-declaration -Werror \
 *      tests/unit/test_tools.c src/tools/fmt.c src/tools/lint.c \
 *      src/tools/fix.c src/frontend sources src/query sources src/store sources \
 *      -o /tmp/tools_test
 *   /tmp/tools_test [fixture_dir]
 *
 * Default fixture_dir is "tests/tools". */
#include "tools/fix.h"
#include "tools/fmt.h"
#include "tools/lint.h"

#include <dirent.h>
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

static char *make_temp_dir(void) {
  const char *dirs[2] = {"/tmp/opencode", "/tmp"};
  char tmpl[256];
  for (int i = 0; i < 2; i++) {
    (void)snprintf(tmpl, sizeof(tmpl), "%s/lang_tools_dir_XXXXXX", dirs[i]);
    if (mkdtemp(tmpl) != NULL) {
      char *out = (char *)malloc(strlen(tmpl) + 1u);
      if (out != NULL) {
        strcpy(out, tmpl);
      }
      return out;
    }
  }
  return NULL;
}

static int write_text_file(const char *path, const char *content) {
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    return 0;
  }
  size_t len = strlen(content);
  size_t wrote = len > 0 ? fwrite(content, 1, len, f) : 0;
  int ok = (wrote == len) && fclose(f) == 0;
  return ok;
}

static void remove_temp_dir_files(const char *dir, const char *names[],
                                  size_t n_names) {
  char path[512];
  for (size_t i = 0; i < n_names; i++) {
    (void)snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
    unlink(path);
  }
  rmdir(dir);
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

static void test_fmt_config_and_options(void) {
  LangFmtOptions opts;
  lang_fmt_options_init(&opts);
  CHECK(opts.line_width == 0);
  CHECK(opts.indent_width == 4);
  CHECK(opts.organize_imports == 0);
  CHECK(opts.trailing_newline == 1);

  /* Strict config parser: supported keys/section/comments and aliases. */
  char err[256];
  const char *cfg =
      "# langfmt config\r\n[fmt]\r\nline_width = 60 # inline\r\n"
      "indent = 2\norganize_imports = true\ntrailing_newline = false\n";
  CHECK(lang_fmt_parse_config(cfg, strlen(cfg), &opts, err,
                              sizeof(err)) == 0);
  CHECK(opts.line_width == 60);
  CHECK(opts.indent_width == 2);
  CHECK(opts.organize_imports == 1);
  CHECK(opts.trailing_newline == 0);

  LangFmtOptions alias;
  lang_fmt_options_init(&alias);
  const char *cfg_alias =
      "[format]\nwidth = 72\nindent_width = 8\n"
      "organize_imports = false\ntrailing_newline = true\n";
  CHECK(lang_fmt_parse_config(cfg_alias, strlen(cfg_alias), &alias, err,
                              sizeof(err)) == 0);
  CHECK(alias.line_width == 72);
  CHECK(alias.indent_width == 8);
  CHECK(alias.organize_imports == 0);
  CHECK(alias.trailing_newline == 1);

  /* Malformed/unknown/duplicate config entries are rejected deterministically
   * and leave the target options unchanged. */
  const char *bad_configs[] = {
      "line_width = many\n",
      "line_width = 10\nwidth = 20\n",
      "indent = 99\n",
      "organize_imports = yes\n",
      "unknown_option = 1\n",
      "[other]\nwidth = 80\n",
      "width\n",
      "= 10\n",
  };
  for (size_t i = 0; i < sizeof(bad_configs) / sizeof(bad_configs[0]); i++) {
    LangFmtOptions bad;
    lang_fmt_options_init(&bad);
    err[0] = '\0';
    CHECK(lang_fmt_parse_config(bad_configs[i], strlen(bad_configs[i]),
                                &bad, err, sizeof(err)) == -1);
    CHECK(err[0] != '\0');
    CHECK(bad.line_width == 0);
    CHECK(bad.indent_width == 4);
    CHECK(bad.organize_imports == 0);
    CHECK(bad.trailing_newline == 1);
  }

  /* Config file loading (and explicit I/O / parse errors). */
  const char *cfg_file_text =
      "width = 25\nindent_width = 2\norganize_imports = true\n";
  char *cfg_path = make_temp_from(cfg_file_text, strlen(cfg_file_text));
  CHECK(cfg_path != NULL);
  if (cfg_path != NULL) {
    LangFmtOptions loaded;
    lang_fmt_options_init(&loaded);
    CHECK(lang_fmt_load_config(cfg_path, &loaded, err, sizeof(err)) == 0);
    CHECK(loaded.line_width == 25);
    CHECK(loaded.indent_width == 2);
    CHECK(loaded.organize_imports == 1);
    CHECK(loaded.trailing_newline == 1);

    const char *bad_file_text = "line_width = nope\n";
    char *bad_path = make_temp_from(bad_file_text, strlen(bad_file_text));
    CHECK(bad_path != NULL);
    if (bad_path != NULL) {
      LangFmtOptions bad_loaded;
      lang_fmt_options_init(&bad_loaded);
      CHECK(lang_fmt_load_config(bad_path, &bad_loaded, err, sizeof(err)) ==
            -2);
      CHECK(err[0] != '\0');
      CHECK(bad_loaded.line_width == 0);
      unlink(bad_path);
      free(bad_path);
    }
    unlink(cfg_path);
    free(cfg_path);
  }
  CHECK(lang_fmt_load_config(
            "/tmp/opencode/definitely_missing_langfmt.toml", &opts, err,
            sizeof(err)) == -1);

  /* Indent width option. */
  LangFmtOptions indent2;
  lang_fmt_options_init(&indent2);
  indent2.indent_width = 2;
  const char *inline_fn = "fn main()->i32{ if true { return 1; } return 0; }\n";
  size_t olen = 0;
  int changed = 1;
  char *out = lang_fmt_source_with_options(inline_fn, strlen(inline_fn),
                                           &indent2, &olen, &changed);
  const char *want_indent =
      "fn main() -> i32 {\n  if true {\n    return 1;\n  }\n  return 0;\n}\n";
  CHECK(out != NULL);
  CHECK(changed == 1);
  if (out != NULL) {
    CHECK(strcmp(out, want_indent) == 0);
    size_t olen2 = 0;
    int changed2 = 1;
    char *out2 = lang_fmt_source_with_options(out, olen, &indent2, &olen2,
                                              &changed2);
    CHECK(out2 != NULL && changed2 == 0 && olen2 == olen &&
          memcmp(out2, out, olen) == 0);
    free(out2);
  }
  free(out);

  /* Line width soft wrapping into deterministic continuation indentation. */
  LangFmtOptions width30;
  lang_fmt_options_init(&width30);
  width30.line_width = 30;
  const char *long_call =
      "fn main() -> i32 { return add(111111, 222222, 333333); }\n";
  out = lang_fmt_source_with_options(long_call, strlen(long_call), &width30,
                                     &olen, &changed);
  const char *want_wrap =
      "fn main() -> i32 {\n    return add(111111, 222222,\n"
      "        333333);\n}\n";
  CHECK(out != NULL);
  if (out != NULL) {
    CHECK(strcmp(out, want_wrap) == 0);
    size_t olen2 = 0;
    int changed2 = 1;
    char *out2 = lang_fmt_source_with_options(out, olen, &width30, &olen2,
                                              &changed2);
    CHECK(out2 != NULL && changed2 == 0 && olen2 == olen &&
          memcmp(out2, out, olen) == 0);
    free(out2);
  }
  free(out);

  /* Trailing newline toggle. */
  LangFmtOptions no_nl;
  lang_fmt_options_init(&no_nl);
  no_nl.trailing_newline = 0;
  const char *fn_nl = "fn main() -> i32 { return 0; }\n";
  out = lang_fmt_source_with_options(fn_nl, strlen(fn_nl), &no_nl, &olen,
                                     &changed);
  CHECK(out != NULL);
  if (out != NULL) {
    CHECK(strcmp(out, "fn main() -> i32 {\n    return 0;\n}") == 0);
    size_t olen2 = 0;
    int changed2 = 1;
    char *out2 = lang_fmt_source_with_options(out, olen, &no_nl, &olen2,
                                              &changed2);
    CHECK(out2 != NULL && changed2 == 0 && olen2 == olen &&
          memcmp(out2, out, olen) == 0);
    free(out2);
  }
  free(out);

  /* Comment preservation combined with non-default indent width. */
  const char *commented =
      "// lead\nfn main()->i32{\n\t// inside\n\ti32 x=1+2; // trail\n"
      "\t/* block */\n\treturn x;\n}\n";
  out = lang_fmt_source_with_options(commented, strlen(commented), &indent2,
                                     &olen, &changed);
  const char *want_commented =
      "// lead\nfn main() -> i32 {\n  // inside\n  i32 x = 1 + 2; // trail\n"
      "  /* block */\n  return x;\n}\n";
  CHECK(out != NULL);
  if (out != NULL) {
    CHECK(strcmp(out, want_commented) == 0);
    CHECK(strstr(out, "// lead") != NULL);
    CHECK(strstr(out, "// inside") != NULL);
    CHECK(strstr(out, "// trail") != NULL);
    CHECK(strstr(out, "/* block */") != NULL);
  }
  free(out);

  /* Import organization: sort + dedupe leading contiguous block, preserving
   * header and following comments and blank lines, idempotently. */
  LangFmtOptions org;
  lang_fmt_options_init(&org);
  org.organize_imports = 1;
  const char *imports =
      "// header\nimport z::b;\nimport a::c;\nimport z::b;\n\n"
      "// note\nfn main() -> i32 { return 0; }\n";
  out = lang_fmt_source_with_options(imports, strlen(imports), &org, &olen,
                                     &changed);
  const char *want_imports =
      "// header\nimport a::c;\nimport z::b;\n\n// note\n"
      "fn main() -> i32 {\n    return 0;\n}\n";
  CHECK(out != NULL);
  CHECK(changed == 1);
  if (out != NULL) {
    CHECK(strcmp(out, want_imports) == 0);
    size_t olen2 = 0;
    int changed2 = 1;
    char *out2 = lang_fmt_source_with_options(out, olen, &org, &olen2,
                                              &changed2);
    CHECK(out2 != NULL && changed2 == 0 && olen2 == olen &&
          memcmp(out2, out, olen) == 0);
    free(out2);
  }
  free(out);

  /* A comment between imports makes the block unsafe to reorder. */
  const char *unsafe_imports =
      "import z;\n// keep grouping\nimport a;\n";
  out = lang_fmt_source_with_options(unsafe_imports, strlen(unsafe_imports),
                                     &org, &olen, &changed);
  CHECK(out != NULL);
  CHECK(changed == 0);
  if (out != NULL) {
    CHECK(strcmp(out, "import z;\n// keep grouping\nimport a;\n") == 0);
    CHECK(strstr(out, "import z;") < strstr(out, "import a;"));
  }
  free(out);

  /* Trailing comments inside the import region also block reordering. */
  const char *trailing_import_comment =
      "import z; // keep\nimport a;\n";
  out = lang_fmt_source_with_options(trailing_import_comment,
                                     strlen(trailing_import_comment), &org,
                                     &olen, &changed);
  CHECK(out != NULL);
  if (out != NULL) {
    CHECK(strcmp(out, "import z; // keep\nimport a;\n") == 0);
  }
  free(out);

  /* Dedupe-only case (already sorted with a duplicate). */
  const char *dup_imports = "import a;\nimport b;\nimport a;\n";
  out = lang_fmt_source_with_options(dup_imports, strlen(dup_imports), &org,
                                     &olen, &changed);
  CHECK(out != NULL);
  CHECK(changed == 1);
  if (out != NULL) {
    CHECK(strcmp(out, "import a;\nimport b;\n") == 0);
  }
  free(out);

  /* File-level API honors options (config-driven style). */
  const char *file_src = "import z;\nimport a;\nimport z;\nfn main()->i32{return 0;}\n";
  char *tmp = make_temp_from(file_src, strlen(file_src));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    LangFmtOptions file_opts;
    lang_fmt_options_init(&file_opts);
    file_opts.indent_width = 2;
    file_opts.organize_imports = 1;
    CHECK(lang_fmt_file_with_options(tmp, 1, 0, 0, &file_opts) == 1);
    CHECK(lang_fmt_file_with_options(tmp, 0, 1, 0, &file_opts) == 0);
    size_t got_len = 0;
    char *got = read_file(tmp, &got_len);
    CHECK(got != NULL);
    if (got != NULL) {
      CHECK(strcmp(got, "import a;\nimport z;\nfn main() -> i32 {\n"
                        "  return 0;\n}\n") == 0);
    }
    free(got);
    CHECK(lang_fmt_file_with_options(tmp, 1, 0, 0, &file_opts) == 0);
    unlink(tmp);
    free(tmp);
  }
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
        strcmp(json, "{\"schema_version\":1,\"diagnostics\":[],"
                     "\"suppressed\":2}\n") == 0);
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
    lang_lint_findings_free(findings, nfind);
  }
  free(src);

  /* New rules on a mixed fixture: W0102 local, W0103 parameter, W0104
   * unreachable, W0200 deprecated, per-code suppression, and structured fixes. */
  fixture_path(path, sizeof(path), "lint_rules.lore");
  CHECK(cap_begin(&cap, path));
  rc = lang_lint_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(count_substr(json, "\"code\":\"W0102\"") == 3);
    CHECK(count_substr(json, "\"code\":\"W0103\"") == 1);
    CHECK(count_substr(json, "\"code\":\"W0104\"") == 1);
    CHECK(count_substr(json, "\"code\":\"W0200\"") == 1);
    CHECK(strstr(json, "unused local variable 'stale'") != NULL);
    CHECK(strstr(json, "unused local variable 'impure_unused'") != NULL);
    CHECK(strstr(json, "hidden_unused") == NULL);
    CHECK(strstr(json, "\"suppressed\":1") != NULL);
    CHECK(strstr(json, "\"fix\":{\"label\":\"Remove unused local\"") != NULL);
    CHECK(strstr(json, "\"fix\":{\"label\":\"Apply deprecated replacement\"") != NULL);
    CHECK(strstr(json, "\"replacement\":\"replacement\"") != NULL);
    /* The impure unused local has no structured fix. */
    const char *impure = strstr(json, "unused local variable 'impure_unused'");
    const char *next = impure != NULL ? strstr(impure, "\"code\":") : NULL;
    const char *impure_fix = impure != NULL ? strstr(impure, "\"fix\"") : NULL;
    CHECK(impure != NULL && next != NULL &&
          (impure_fix == NULL || impure_fix > next));
  }
  free(json);

  /* Per-code suppression does not hide other rules on the same line. */
  const char *mixed_suppress =
      "@deprecated(NewT)\nstruct OldT { x: i32 }\nstruct NewT { x: i32 }\n"
      "fn main() -> i32 {\n"
      "    // @allow(W0102)\n"
      "    i32 unused = OldT(1).x;\n"
      "    return 0;\n"
      "}\n";
  char *supp_path = make_temp_from(mixed_suppress, strlen(mixed_suppress));
  CHECK(supp_path != NULL);
  if (supp_path != NULL) {
    LangLintFinding *findings = NULL;
    size_t nfind = 0;
    LangDiag diag;
    lang_diag_init(&diag);
    CHECK(lang_lint_findings(mixed_suppress, strlen(mixed_suppress), supp_path,
                             &findings, &nfind, &diag) == 0);
    CHECK(nfind == 1);
    int saw_local = 0;
    int saw_dep = 0;
    for (size_t i = 0; i < nfind; i++) {
      if (strcmp(findings[i].code, "W0102") == 0) {
        saw_local++;
      } else if (strcmp(findings[i].code, "W0200") == 0) {
        saw_dep++;
      }
    }
    CHECK(saw_local == 0);
    CHECK(saw_dep == 1);
    lang_lint_findings_free(findings, nfind);
    unlink(supp_path);
    free(supp_path);
  }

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
          strcmp(json, "{\"schema_version\":1,\"diagnostics\":[],"
                       "\"suppressed\":3}\n") == 0);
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

  /* New structured fixes: unused-local, unreachable, deprecated, lint/all. */
  fixture_path(path, sizeof(path), "lint_fixable.lore");
  tmp = make_temp_copy(path);
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    StdoutCap cap;
    /* unused-local only removes the W0102 declaration, not other warnings. */
    CHECK(cap_begin(&cap, tmp));
    CHECK(lang_fix_file(tmp, "unused-local", 0, 1, 1) == 0);
    char *json = cap_end(&cap);
    CHECK(json != NULL && strstr(json, "\"rule\":\"unused-local\"") != NULL &&
          strstr(json, "\"changed\":true") != NULL);
    free(json);
    size_t partial_len = 0;
    char *partial = read_file(tmp, &partial_len);
    CHECK(partial != NULL && strstr(partial, "i32 unused") == NULL &&
          strstr(partial, "old_api(2)") != NULL &&
          strstr(partial, "i32 dead") != NULL);
    free(partial);
    CHECK(lang_fix_file(tmp, "unused-local", 1, 0, 0) == 0);

    /* deprecated rewrites reference sites to the replacement name. */
    CHECK(lang_fix_file(tmp, "deprecated", 0, 1, 0) == 0);
    size_t dep_len = 0;
    char *after_dep = read_file(tmp, &dep_len);
    CHECK(after_dep != NULL && strstr(after_dep, "return old_api(2);") == NULL &&
          strstr(after_dep, "@deprecated(replacement)") != NULL &&
          strstr(after_dep, "fn old_api(") != NULL);
    free(after_dep);
    CHECK(lang_fix_file(tmp, "deprecated", 1, 0, 0) == 0);

    /* unreachable removes the dead statement. */
    CHECK(lang_fix_file(tmp, "unreachable", 0, 1, 0) == 0);
    size_t unr_len = 0;
    char *after_unr = read_file(tmp, &unr_len);
    CHECK(after_unr != NULL && strstr(after_unr, "i32 dead") == NULL);
    free(after_unr);
    CHECK(lang_fix_file(tmp, "unreachable", 1, 0, 0) == 0);

    /* Lint is clean and repeated fixes converge. */
    CHECK(cap_begin(&cap, tmp));
    CHECK(lang_lint_file(tmp, 1) == 0);
    json = cap_end(&cap);
    CHECK(json != NULL &&
          strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
    free(json);
    CHECK(lang_fix_file(tmp, "lint", 1, 0, 0) == 0);
    unlink(tmp);
    free(tmp);
  }

  /* "all" applies all structured lint fixes then formatting; idempotent. */
  fixture_path(path, sizeof(path), "lint_fixable.lore");
  tmp = make_temp_copy(path);
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    StdoutCap cap;
    CHECK(lang_fix_file(tmp, "all", 1, 0, 0) == 1);
    CHECK(lang_fix_file(tmp, "all", 0, 1, 0) == 0);
    size_t all_len = 0;
    char *all_fixed = read_file(tmp, &all_len);
    CHECK(all_fixed != NULL && strstr(all_fixed, "i32 unused") == NULL &&
          strstr(all_fixed, "old_api(2)") == NULL &&
          strstr(all_fixed, "i32 dead") == NULL &&
          strstr(all_fixed, "@deprecated(replacement)") != NULL);
    free(all_fixed);
    CHECK(lang_fix_file(tmp, "all", 1, 0, 0) == 0);
    CHECK(cap_begin(&cap, tmp));
    CHECK(lang_lint_file(tmp, 1) == 0);
    char *json = cap_end(&cap);
    CHECK(json != NULL &&
          strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
    free(json);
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

static void test_lint_cross_module(void) {
  char *dir = make_temp_dir();
  CHECK(dir != NULL);
  if (dir == NULL) {
    return;
  }
  char lib_path[512];
  char lib2_path[512];
  char main_path[512];
  (void)snprintf(lib_path, sizeof(lib_path), "%s/lib.lore", dir);
  (void)snprintf(lib2_path, sizeof(lib2_path), "%s/lib2.lore", dir);
  (void)snprintf(main_path, sizeof(main_path), "%s/main.lore", dir);
  const char *lib_src =
      "@deprecated(new_fn)\n"
      "pub fn old_fn() -> i32 { return 1; }\n"
      "pub fn new_fn() -> i32 { return 2; }\n";
  const char *lib2_src =
      "@deprecated(missing_fn)\n"
      "pub fn old_fn() -> i32 { return 1; }\n";
  CHECK(write_text_file(lib_path, lib_src));
  CHECK(write_text_file(lib2_path, lib2_src));

  /* Imported deprecated declaration through an explicit alias: warn and
   * rewrite the qualified reference to the replacement. */
  const char *alias_src =
      "import lib as l;\n"
      "fn main() -> i32 {\n"
      "    return l::old_fn();\n"
      "}\n";
  CHECK(write_text_file(main_path, alias_src));
  StdoutCap cap;
  CHECK(cap_begin(&cap, main_path));
  int rc = lang_lint_file(main_path, 1);
  char *json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(count_substr(json, "\"code\":\"W0200\"") == 1);
    CHECK(strstr(json, "\"code\":\"W0105\"") == NULL);
    CHECK(strstr(json, "\"replacement\":\"new_fn\"") != NULL);
    CHECK(strstr(json,
                 "\"fix\":{\"label\":\"Apply deprecated replacement\"") !=
          NULL);
  }
  free(json);
  CHECK(lang_fix_file(main_path, "deprecated", 0, 1, 0) == 0);
  char *after = read_file(main_path, NULL);
  CHECK(after != NULL && strstr(after, "l::new_fn()") != NULL &&
        strstr(after, "l::old_fn()") == NULL);
  free(after);
  CHECK(cap_begin(&cap, main_path));
  CHECK(lang_lint_file(main_path, 1) == 0);
  json = cap_end(&cap);
  CHECK(json != NULL &&
        strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
  free(json);

  /* Imported deprecated declaration through a wildcard import: unqualified
   * reference is rewritten to the replacement identifier. */
  const char *wild_src =
      "import lib::*;\n"
      "fn main() -> i32 {\n"
      "    return old_fn();\n"
      "}\n";
  CHECK(write_text_file(main_path, wild_src));
  CHECK(cap_begin(&cap, main_path));
  rc = lang_lint_file(main_path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL &&
        strstr(json, "\"code\":\"W0200\"") != NULL &&
        strstr(json, "\"replacement\":\"new_fn\"") != NULL);
  free(json);
  CHECK(lang_fix_file(main_path, "migration", 0, 1, 0) == 0);
  after = read_file(main_path, NULL);
  CHECK(after != NULL && strstr(after, "return new_fn();") != NULL &&
        strstr(after, "old_fn") == NULL);
  free(after);
  CHECK(cap_begin(&cap, main_path));
  CHECK(lang_lint_file(main_path, 1) == 0);
  json = cap_end(&cap);
  CHECK(json != NULL &&
        strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
  free(json);

  /* Replacement resolves across an import for a root-local deprecation. */
  const char *root_rep_src =
      "import lib::*;\n"
      "@deprecated(new_fn)\n"
      "fn old_local() -> i32 { return 1; }\n"
      "fn main() -> i32 { return old_local() + new_fn(); }\n";
  CHECK(write_text_file(main_path, root_rep_src));
  CHECK(cap_begin(&cap, main_path));
  rc = lang_lint_file(main_path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL &&
        strstr(json, "\"code\":\"W0200\"") != NULL &&
        strstr(json, "\"replacement\":\"new_fn\"") != NULL);
  free(json);
  CHECK(lang_fix_file(main_path, "deprecated", 0, 1, 0) == 0);
  after = read_file(main_path, NULL);
  CHECK(after != NULL && strstr(after, "return new_fn() + new_fn();") != NULL);
  free(after);
  CHECK(cap_begin(&cap, main_path));
  CHECK(lang_lint_file(main_path, 1) == 0);
  json = cap_end(&cap);
  CHECK(json != NULL &&
        strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
  free(json);

  /* Unresolvable replacement still warns, without a structured fix. */
  const char *unresolved_src =
      "import lib2::*;\n"
      "fn main() -> i32 { return old_fn(); }\n";
  CHECK(write_text_file(main_path, unresolved_src));
  CHECK(cap_begin(&cap, main_path));
  rc = lang_lint_file(main_path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL &&
        strstr(json, "\"code\":\"W0200\"") != NULL &&
        strstr(json, "missing_fn") != NULL &&
        strstr(json, "\"fix\"") == NULL);
  free(json);
  CHECK(lang_fix_file(main_path, "deprecated", 1, 0, 0) == 0);
  after = read_file(main_path, NULL);
  CHECK(after != NULL && strstr(after, "old_fn()") != NULL);
  free(after);

  /* Unused explicit alias import: W0105 with statement-removal fix. */
  const char *unused_alias_src =
      "import lib as unused;\n"
      "fn main() -> i32 { return 0; }\n";
  CHECK(write_text_file(main_path, unused_alias_src));
  CHECK(cap_begin(&cap, main_path));
  rc = lang_lint_file(main_path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"code\":\"W0105\"") != NULL);
    CHECK(strstr(json, "unused import alias 'unused'") != NULL);
    CHECK(strstr(json, "\"label\":\"Remove unused import\"") != NULL);
    CHECK(strstr(json, "\"replacement\":\"\"") != NULL);
  }
  free(json);
  CHECK(lang_fix_file(main_path, "unused-import", 0, 1, 0) == 0);
  after = read_file(main_path, NULL);
  CHECK(after != NULL && strstr(after, "import lib") == NULL &&
        strstr(after, "fn main()") != NULL);
  free(after);
  CHECK(cap_begin(&cap, main_path));
  CHECK(lang_lint_file(main_path, 1) == 0);
  json = cap_end(&cap);
  CHECK(json != NULL &&
        strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
  free(json);

  /* Unused wildcard import warning, deterministic JSON, and fix. */
  const char *unused_wild_src =
      "import lib::*;\n"
      "fn main() -> i32 { return 0; }\n";
  CHECK(write_text_file(main_path, unused_wild_src));
  char *json1 = NULL;
  char *json2 = NULL;
  CHECK(cap_begin(&cap, main_path));
  rc = lang_lint_file(main_path, 1);
  json1 = cap_end(&cap);
  CHECK(cap_begin(&cap, main_path));
  CHECK(lang_lint_file(main_path, 1) == rc);
  json2 = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json1 != NULL && json2 != NULL && strcmp(json1, json2) == 0);
  if (json1 != NULL) {
    CHECK(strstr(json1, "\"code\":\"W0105\"") != NULL);
    CHECK(strstr(json1, "unused wildcard import 'lib::*'") != NULL);
  }
  free(json1);
  free(json2);
  CHECK(lang_fix_file(main_path, "unused-import", 0, 1, 0) == 0);
  after = read_file(main_path, NULL);
  CHECK(after != NULL && strstr(after, "import lib") == NULL);
  free(after);

  /* Plain (non-alias, non-wildcard) and pub imports are not warned. */
  const char *plain_src =
      "import lib;\n"
      "fn main() -> i32 { return 0; }\n";
  CHECK(write_text_file(main_path, plain_src));
  CHECK(cap_begin(&cap, main_path));
  CHECK(lang_lint_file(main_path, 1) == 0);
  json = cap_end(&cap);
  CHECK(json != NULL &&
        strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
  free(json);
  const char *pub_src =
      "pub import lib as reexported;\n"
      "fn main() -> i32 { return 0; }\n";
  CHECK(write_text_file(main_path, pub_src));
  CHECK(cap_begin(&cap, main_path));
  CHECK(lang_lint_file(main_path, 1) == 0);
  json = cap_end(&cap);
  CHECK(json != NULL &&
        strcmp(json, "{\"schema_version\":1,\"diagnostics\":[]}\n") == 0);
  free(json);

  /* Suppression directives apply per-code to W0105 and cross-module W0200. */
  const char *supp_import_src =
      "// @allow(W0105)\n"
      "import lib::*;\n"
      "fn main() -> i32 { return 0; }\n";
  CHECK(write_text_file(main_path, supp_import_src));
  CHECK(cap_begin(&cap, main_path));
  rc = lang_lint_file(main_path, 1);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL &&
        strcmp(json, "{\"schema_version\":1,\"diagnostics\":[],"
                     "\"suppressed\":1}\n") == 0);
  free(json);
  CHECK(lang_fix_file(main_path, "unused-import", 1, 0, 0) == 0);

  const char *supp_dep_src =
      "import lib as l;\n"
      "fn main() -> i32 {\n"
      "    // @allow(W0200)\n"
      "    return l::old_fn();\n"
      "}\n";
  CHECK(write_text_file(main_path, supp_dep_src));
  CHECK(cap_begin(&cap, main_path));
  rc = lang_lint_file(main_path, 1);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL &&
        strcmp(json, "{\"schema_version\":1,\"diagnostics\":[],"
                     "\"suppressed\":1}\n") == 0);
  free(json);
  CHECK(lang_fix_file(main_path, "deprecated", 1, 0, 0) == 0);

  /* A '*' inside a quoted reason is not a wildcard code selector. */
  const char *reason_star_src =
      "import lib as l;\n"
      "fn main() -> i32 {\n"
      "    // @allow(W0105, \"keep * literal\")\n"
      "    1 + 2;\n"
      "    return l::old_fn();\n"
      "}\n";
  CHECK(write_text_file(main_path, reason_star_src));
  CHECK(cap_begin(&cap, main_path));
  rc = lang_lint_file(main_path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"code\":\"W0101\"") != NULL);
    CHECK(strstr(json, "\"code\":\"W0200\"") != NULL);
  }
  free(json);

  const char *names[] = {"lib.lore", "lib2.lore", "main.lore"};
  remove_temp_dir_files(dir, names, 3);
  free(dir);
}

static void test_lint_semantic_overlays(void) {
  /* W0106 redundant cast is semantic/type-aware and structured-fixable. */
  const char *cast_src =
      "fn main() -> i32 {\n"
      "    i32 x = 1;\n"
      "    i32 y = 2;\n"
      "    return (x as i32) + ((x + y) as i32);\n"
      "}\n";
  LangLintFinding *findings = NULL;
  size_t nfind = 0;
  LangDiag diag;
  lang_diag_init(&diag);
  CHECK(lang_lint_findings(cast_src, strlen(cast_src),
                           "/tmp/opencode/cast_lint.lore", &findings, &nfind,
                           &diag) == 0);
  CHECK(nfind == 2);
  int saw_parenthesized = 0;
  for (size_t i = 0; i < nfind; i++) {
    CHECK(strcmp(findings[i].code, "W0106") == 0);
    CHECK(findings[i].has_fix);
    CHECK(findings[i].fix_replacement_len == 0);
    if (findings[i].fix_start > (size_t)findings[i].span.offset &&
        findings[i].fix_end ==
            (size_t)findings[i].span.offset + (size_t)findings[i].span.length) {
      saw_parenthesized = 1;
    }
  }
  CHECK(saw_parenthesized == 1);
  lang_lint_findings_free(findings, nfind);

  char *tmp = make_temp_from(cast_src, strlen(cast_src));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    CHECK(lang_fix_file(tmp, "redundant-cast", 0, 1, 0) == 0);
    char *fixed = read_file(tmp, NULL);
    CHECK(fixed != NULL && strstr(fixed, "(x) + ((x + y))") != NULL &&
          strstr(fixed, " as i32") == NULL);
    free(fixed);
    CHECK(lang_fix_file(tmp, "redundant-cast", 1, 0, 0) == 0);
    CHECK(lang_lint_file(tmp, 1) == 0);
    unlink(tmp);
    free(tmp);
  }

  /* Overlay-aware cross-module analysis and content hashes. */
  char *dir = make_temp_dir();
  CHECK(dir != NULL);
  if (dir == NULL) {
    return;
  }
  char lib_path[512];
  char main_path[512];
  char virt_path[512];
  (void)snprintf(lib_path, sizeof(lib_path), "%s/lib.lore", dir);
  (void)snprintf(main_path, sizeof(main_path), "%s/main.lore", dir);
  (void)snprintf(virt_path, sizeof(virt_path), "%s/virtual.lore", dir);
  const char *lib_dep =
      "@deprecated(new_fn)\n"
      "pub fn old_fn() -> i32 { return 1; }\n"
      "pub fn new_fn() -> i32 { return 2; }\n";
  const char *lib_plain =
      "pub fn old_fn() -> i32 { return 1; }\n"
      "pub fn new_fn() -> i32 { return 2; }\n";
  const char *main_src =
      "import lib as l;\n"
      "fn main() -> i32 { return l::old_fn(); }\n";
  CHECK(write_text_file(lib_path, lib_dep));
  CHECK(write_text_file(main_path, main_src));

  /* Disk (no overlay): deprecated warning. */
  CHECK(lang_lint_findings(main_src, strlen(main_src), main_path, &findings,
                           &nfind, &diag) == 0);
  CHECK(nfind == 1 && strcmp(findings[0].code, "W0200") == 0);
  lang_lint_findings_free(findings, nfind);

  /* Safer overlay removes @deprecated even though disk still has it. */
  LangOverlay ov_lib = {lib_path, lib_plain, strlen(lib_plain)};
  findings = NULL;
  nfind = 0;
  CHECK(lang_lint_findings_overlay(main_src, strlen(main_src), main_path,
                                   &ov_lib, 1, &findings, &nfind, &diag) == 0);
  CHECK(nfind == 0);
  lang_lint_findings_free(findings, nfind);

  /* Reverse: disk is clean but unsaved overlay marks old_fn deprecated. */
  CHECK(write_text_file(lib_path, lib_plain));
  LangOverlay ov_dep = {lib_path, lib_dep, strlen(lib_dep)};
  findings = NULL;
  nfind = 0;
  CHECK(lang_lint_findings_overlay(main_src, strlen(main_src), main_path,
                                   &ov_dep, 1, &findings, &nfind, &diag) == 0);
  CHECK(nfind == 1 && strcmp(findings[0].code, "W0200") == 0);
  CHECK(nfind == 1 && findings[0].has_fix &&
        strcmp(findings[0].fix_replacement, "new_fn") == 0);
  lang_lint_findings_free(findings, nfind);

  /* Overlay-only imported file resolves without existing on disk. */
  const char *virt_src =
      "@deprecated(new_v)\n"
      "pub fn old_v() -> i32 { return 1; }\n"
      "pub fn new_v() -> i32 { return 2; }\n";
  const char *virt_main =
      "import virtual::*;\n"
      "fn main() -> i32 { return old_v(); }\n";
  const char *virt_main_path = main_path;
  LangOverlay ov_virt = {virt_path, virt_src, strlen(virt_src)};
  CHECK(lang_lint_findings_overlay(virt_main, strlen(virt_main),
                                   virt_main_path, &ov_virt, 1, &findings,
                                   &nfind, &diag) == 0);
  CHECK(nfind == 1 && strcmp(findings[0].code, "W0200") == 0 &&
        strcmp(findings[0].fix_replacement, "new_v") == 0);
  lang_lint_findings_free(findings, nfind);

  /* Content hashes change with overlaid source and stay deterministic. */
  LangProgram *prog_a = NULL;
  LangProgram *prog_b = NULL;
  LangProgram *prog_c = NULL;
  LangDiag ldiag;
  lang_diag_init(&ldiag);
  CHECK(lang_program_load_source_overlays(virt_main_path, virt_main,
                                          strlen(virt_main), &ov_virt, 1, 1u,
                                          &prog_a, &ldiag) == 0);
  CHECK(prog_a != NULL && lang_program_content_hash(prog_a) != 0);
  CHECK(lang_program_load_source_overlays(virt_main_path, virt_main,
                                          strlen(virt_main), &ov_virt, 1, 1u,
                                          &prog_b, &ldiag) == 0);
  CHECK(prog_b != NULL &&
        lang_program_content_hash(prog_a) ==
            lang_program_content_hash(prog_b));
  const char *virt_changed =
      "pub fn old_v() -> i32 { return 9; }\n"
      "pub fn new_v() -> i32 { return 2; }\n";
  LangOverlay ov_virt2 = {virt_path, virt_changed, strlen(virt_changed)};
  CHECK(lang_program_load_source_overlays(virt_main_path, virt_main,
                                          strlen(virt_main), &ov_virt2, 1, 1u,
                                          &prog_c, &ldiag) == 0);
  CHECK(prog_c != NULL &&
        lang_program_content_hash(prog_a) !=
            lang_program_content_hash(prog_c));
  CHECK(lang_program_module_hash(prog_a, 0) ==
        lang_program_module_hash(prog_b, 0));
  CHECK(lang_program_module_hash(prog_a, 1) !=
        lang_program_module_hash(prog_c, 1));
  lang_program_free(prog_a);
  lang_program_free(prog_b);
  lang_program_free(prog_c);

  const char *names[] = {"lib.lore", "main.lore"};
  remove_temp_dir_files(dir, names, 2);
  free(dir);
}

static int tools_lint_cancel_now(void *ud) {
  int *calls = (int *)ud;
  (*calls)++;
  return 1;
}

static void test_self_assignment_and_cancellable_lint(void) {
  const char *src =
      "fn main() -> i32 {\n"
      "    i32 x = 3;\n"
      "    x = x;\n"
      "    return x;\n"
      "}\n";
  LangLintFinding *findings = NULL;
  size_t nfind = 0;
  LangDiag diag;
  lang_diag_init(&diag);
  CHECK(lang_lint_findings(src, strlen(src), "self.lore", &findings, &nfind,
                           &diag) == 0);
  CHECK(nfind == 1 && findings != NULL);
  if (nfind == 1) {
    CHECK(strcmp(findings[0].code, "W0107") == 0);
    CHECK(findings[0].has_fix != 0);
    CHECK(findings[0].fix_start < findings[0].fix_end);
  }
  lang_lint_findings_free(findings, nfind);

  findings = NULL;
  nfind = 0;
  int calls = 0;
  CHECK(lang_lint_findings_overlay_cancellable(
            src, strlen(src), "self.lore", NULL, 0, &findings, &nfind, &diag,
            tools_lint_cancel_now, &calls) == 2);
  CHECK(calls > 0);
  CHECK(findings == NULL && nfind == 0);

  /* lint/fix activate the persistent source query graph: with LANG_STORE set,
   * running lint creates the store/query graph as a side effect of reading
   * the source through the cache. */
  char dir[] = "/tmp/opencode/lang_tools_graph_XXXXXX";
  char *tmp = mkdtemp(dir);
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    char file[1024];
    (void)snprintf(file, sizeof(file), "%s/self.lore", tmp);
    CHECK(write_text_file(file, src) == 1);
    CHECK(setenv("LANG_STORE", tmp, 1) == 0);
    int lrc = lang_lint_file(file, 0);
    CHECK(lrc == 1);
    char store_log[1024];
    (void)snprintf(store_log, sizeof(store_log), "%s/store.log", tmp);
    FILE *sf = fopen(store_log, "rb");
    CHECK(sf != NULL);
    if (sf != NULL) {
      fclose(sf);
    }
    CHECK(unsetenv("LANG_STORE") == 0);
    DIR *d = opendir(tmp);
    CHECK(d != NULL);
    if (d != NULL) {
      struct dirent *ent;
      while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
          continue;
        }
        char path[1200];
        (void)snprintf(path, sizeof(path), "%s/%s", tmp, ent->d_name);
        CHECK(unlink(path) == 0);
      }
      closedir(d);
    }
    CHECK(rmdir(tmp) == 0);
  }
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_fixture_dir = argv[1];
  }
  test_fmt_source();
  test_fmt_config_and_options();
  test_fmt_file();
  test_lint();
  test_fix();
  test_lint_cross_module();
  test_lint_semantic_overlays();
  test_self_assignment_and_cancellable_lint();
  printf("tools tests: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
