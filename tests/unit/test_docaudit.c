/* Standalone unit tests for the Lang doc and audit tools.
 *
 * Build (from lang/):
 *   cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
 *      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
 *      -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
 *      -fno-common -Werror=implicit-function-declaration -Werror \
 *      tests/unit/test_docaudit.c src/tools/doc.c src/tools/audit.c \
 *      src/frontend/all.c -o /tmp/docaudit_test
 *   /tmp/docaudit_test [fixture_dir]
 *
 * Default fixture_dir is "tests/tools/doc". */
#include "tools/audit.h"
#include "tools/doc.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks;
static int g_failures;
static const char *g_fixture_dir = "tests/tools/doc";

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
    (void)snprintf(tmpl, sizeof(tmpl), "%s/lang_docaudit_XXXXXX", dirs[i]);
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

typedef struct Cap {
  FILE *tmp;
  int saved;
  int target;
} Cap;

static int cap_begin(Cap *c, int target) {
  fflush(stdout);
  fflush(stderr);
  c->tmp = tmpfile();
  if (c->tmp == NULL) {
    return 0;
  }
  c->target = target;
  c->saved = dup(target);
  if (c->saved < 0) {
    fclose(c->tmp);
    return 0;
  }
  if (dup2(fileno(c->tmp), target) < 0) {
    close(c->saved);
    fclose(c->tmp);
    return 0;
  }
  return 1;
}

static char *cap_end(Cap *c) {
  fflush(stdout);
  fflush(stderr);
  (void)dup2(c->saved, c->target);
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

static void test_doc_extract(void) {
  char path[512];
  fixture_path(path, sizeof(path), "documented.lore");
  size_t len = 0;
  char *src = read_file(path, &len);
  CHECK(src != NULL);
  if (src != NULL) {
    size_t md_len = 0;
    int items = -1;
    int docs = -1;
    char *md = lang_doc_extract_source(src, len, path, &md_len, &items, &docs);
    CHECK(md != NULL);
    CHECK(items == 11);
    CHECK(docs == 10);
    if (md != NULL) {
      CHECK(md_len == strlen(md));
      CHECK(strstr(md, "# documented\n") != NULL);
      CHECK(strstr(md, "Module documentation for documented.lore.") != NULL);
      CHECK(strstr(md, "caf\xC3\xA9 \xE2\x9C\x93") != NULL);
      CHECK(strstr(md, "## const LIMIT") != NULL);
      CHECK(strstr(md, "## struct Point") != NULL);
      CHECK(strstr(md, "## enum Shape") != NULL);
      CHECK(strstr(md, "## type Count") != NULL);
      CHECK(strstr(md, "## global counter") != NULL);
      CHECK(strstr(md, "## fn add") != NULL);
      CHECK(strstr(md, "## fn private_helper") != NULL);
      CHECK(strstr(md, "## trait Named") != NULL);
      CHECK(strstr(md, "## extern puts") != NULL);
      CHECK(strstr(md, "## test \"documented test\"") != NULL);
      CHECK(strstr(md, "pub fn add(a: i32, b: i32) -> i32") != NULL);
      CHECK(strstr(md, "Point in 2D space.\nSecond line of the struct docs.") !=
            NULL);
      CHECK(strstr(md, "```lang\nadd(1, 2)\n```") != NULL);
      CHECK(strstr(md, "pub struct Point") != NULL);
      CHECK(strstr(md, "pub enum Shape") != NULL);
      CHECK(strstr(md, "pub type Count = i32") != NULL);
      CHECK(strstr(md, "pub const LIMIT: i32") != NULL);
      CHECK(strstr(md, "extern \"C\" fn puts(s: str) -> i32") != NULL);

      size_t md_len2 = 0;
      int items2 = 0;
      int docs2 = 0;
      char *md2 =
          lang_doc_extract_source(src, len, path, &md_len2, &items2, &docs2);
      CHECK(md2 != NULL);
      if (md2 != NULL) {
        CHECK(md_len2 == md_len && memcmp(md, md2, md_len) == 0);
        CHECK(items2 == items && docs2 == docs);
      }
      free(md2);
    }
    free(md);

    /* Output headings use the basename, never host paths. */
    const char *inline_src = "//! Mod docs.\n/// Doc.\npub fn f() -> i32 { return 0; }\n";
    size_t ilen = strlen(inline_src);
    size_t olen = 0;
    int nitems = 0;
    int ndocs = 0;
    char *imd = lang_doc_extract_source(inline_src, ilen,
                                        "/home/secret/dir/foo.lore", &olen,
                                        &nitems, &ndocs);
    CHECK(imd != NULL);
    if (imd != NULL) {
      CHECK(nitems == 1 && ndocs == 1);
      CHECK(strstr(imd, "# foo\n") != NULL);
      CHECK(strstr(imd, "/home/secret") == NULL);
      CHECK(strstr(imd, "Mod docs.") != NULL);
      CHECK(strstr(imd, "## fn f") != NULL);
    }
    free(imd);

    /* Undocumented pub and private items are extracted, with counts. */
    fixture_path(path, sizeof(path), "undocumented_pub.lore");
    char *undoc = read_file(path, &len);
    CHECK(undoc != NULL);
    if (undoc != NULL) {
      size_t umd_len = 0;
      int uitems = 0;
      int udocs = 0;
      char *umd = lang_doc_extract_source(undoc, len, path, &umd_len,
                                          &uitems, &udocs);
      CHECK(umd != NULL);
      CHECK(uitems == 2 && udocs == 0);
      if (umd != NULL) {
        CHECK(strstr(umd, "## fn undocumented") != NULL);
        CHECK(strstr(umd, "## fn private_undocumented") != NULL);
        CHECK(strstr(umd, "pub fn undocumented(x: i32) -> i32") != NULL);
      }
      free(umd);
    }
    free(undoc);

    /* Empty doc comments do not count as documented. */
    fixture_path(path, sizeof(path), "empty_doc.lore");
    char *empty = read_file(path, &len);
    CHECK(empty != NULL);
    if (empty != NULL) {
      size_t emd_len = 0;
      int eitems = 0;
      int edocs = 0;
      char *emd = lang_doc_extract_source(empty, len, path, &emd_len,
                                          &eitems, &edocs);
      CHECK(emd != NULL);
      CHECK(eitems == 1 && edocs == 0);
      free(emd);
    }
    free(empty);
  }
  free(src);

  /* Syntax errors and invalid UTF-8 return NULL with zeroed outputs. */
  const char *bad = "pub fn broken( -> i32 { return 0; }\n";
  size_t olen = 99;
  int items = 99;
  int docs = 99;
  char *out = lang_doc_extract_source(bad, strlen(bad), "bad.lore", &olen,
                                      &items, &docs);
  CHECK(out == NULL);
  CHECK(olen == 0 && items == 0 && docs == 0);
  free(out);

  const char invalid_utf8[] = "/// doc\npub fn \xFF() {}\n";
  olen = 99;
  items = 99;
  docs = 99;
  out = lang_doc_extract_source(invalid_utf8, sizeof(invalid_utf8) - 1u,
                                "bad.lore", &olen, &items, &docs);
  CHECK(out == NULL);
  CHECK(olen == 0 && items == 0 && docs == 0);
  free(out);
}

static void test_doc_check(void) {
  char path[512];
  fixture_path(path, sizeof(path), "documented.lore");
  Cap cap;
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  int rc = lang_doc_check_file(path, 1);
  char *json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"schema_version\":1") != NULL);
    CHECK(strstr(json, "\"command\":\"doc\"") != NULL);
    CHECK(strstr(json, "\"ok\":true") != NULL);
    CHECK(strstr(json, "\"module_doc\":\"Module documentation") != NULL);
    CHECK(strstr(json, "\"name\":\"add\"") != NULL);
    CHECK(strstr(json, "\"kind\":\"fn\"") != NULL);
    CHECK(strstr(json, "\"is_pub\":true") != NULL);
    CHECK(strstr(json, "\"line\":") != NULL);
    CHECK(count_substr(json, "\"has_docs\":") == 11);
    CHECK(count_substr(json, "\"has_docs\":true") == 10);
    CHECK(count_substr(json, "\"has_docs\":false") == 1);
    CHECK(strstr(json, "caf\xC3\xA9 \xE2\x9C\x93") != NULL);
    CHECK(strstr(json, "Add two integers.\\n\\nExample:") != NULL);
  }
  free(json);

  /* Human mode succeeds quietly on documented input. */
  CHECK(cap_begin(&cap, STDERR_FILENO));
  rc = lang_doc_check_file(path, 0);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL && json[0] == '\0');
  free(json);

  fixture_path(path, sizeof(path), "undocumented_pub.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_doc_check_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":false") != NULL);
    CHECK(strstr(json, "\"name\":\"undocumented\"") != NULL);
    CHECK(count_substr(json, "\"has_docs\":false") == 2);
  }
  free(json);

  CHECK(cap_begin(&cap, STDERR_FILENO));
  rc = lang_doc_check_file(path, 0);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL &&
        strstr(json, "missing doc comment for pub fn 'undocumented'") != NULL);
  free(json);

  fixture_path(path, sizeof(path), "private_only.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_doc_check_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":true") != NULL);
    CHECK(count_substr(json, "\"has_docs\":false") == 2);
  }
  free(json);

  fixture_path(path, sizeof(path), "empty_doc.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_doc_check_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL && strstr(json, "\"ok\":false") != NULL &&
        strstr(json, "\"has_docs\":false") != NULL);
  free(json);

  /* Invalid syntax: exit 1, JSON still well-formed with ok false. */
  fixture_path(path, sizeof(path), "syntax_error.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_doc_check_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"schema_version\":1") != NULL);
    CHECK(strstr(json, "\"ok\":false") != NULL);
    CHECK(strstr(json, "\"diagnostics\":[") != NULL);
    CHECK(strstr(json, "\"items\":[]") != NULL);
  }
  free(json);

  CHECK(cap_begin(&cap, STDERR_FILENO));
  rc = lang_doc_check_file(path, 0);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL && strstr(json, "error:") != NULL);
  free(json);

  /* Missing file is a usage/I/O error (2). */
  rc = lang_doc_check_file("/tmp/opencode/definitely_missing_doc.lore", 1);
  CHECK(rc == 2);

  /* Invalid UTF-8 is handled as a source error (1), not a crash. */
  const char bad_bytes[] = {(char)0xFF, (char)0xFE, '\n'};
  char *tmp = make_temp_from(bad_bytes, sizeof(bad_bytes));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    rc = lang_doc_check_file(tmp, 1);
    json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL && strstr(json, "\"ok\":false") != NULL &&
          strstr(json, "\"diagnostics\":[") != NULL);
    free(json);
    unlink(tmp);
    free(tmp);
  }

  /* lang_doc_file: Markdown and JSON generation. */
  fixture_path(path, sizeof(path), "documented.lore");
  size_t flen = 0;
  char *src = read_file(path, &flen);
  CHECK(src != NULL);
  if (src != NULL) {
    size_t elen = 0;
    int eitems = 0;
    int edocs = 0;
    char *expected =
        lang_doc_extract_source(src, flen, path, &elen, &eitems, &edocs);
    CHECK(expected != NULL);
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    rc = lang_doc_file(path, 0);
    char *md = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(md != NULL && expected != NULL);
    if (md != NULL && expected != NULL) {
      CHECK(elen == strlen(md) && memcmp(md, expected, elen) == 0);
    }
    free(md);
    free(expected);
  }
  free(src);

  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_doc_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":true") != NULL);
    CHECK(strstr(json, "\"signature\":\"pub fn add(a: i32, b: i32) -> i32\"") !=
          NULL);
  }
  free(json);

  CHECK(lang_doc_file("/tmp/opencode/definitely_missing_doc.lore", 0) == 2);

  fixture_path(path, sizeof(path), "syntax_error.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_doc_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL && strstr(json, "\"ok\":false") != NULL);
  free(json);
}


static int write_text(const char *path, const char *text) {
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    return 0;
  }
  size_t n = strlen(text);
  size_t wrote = n > 0 ? fwrite(text, 1, n, f) : 0;
  int rc = fclose(f);
  return wrote == n && rc == 0;
}

static void test_doc_reference_tree(void) {
  char dir_tmpl[256];
  const char *dirs[2] = {"/tmp/opencode/lang_doc_tree_XXXXXX",
                         "/tmp/lang_doc_tree_XXXXXX"};
  char *out_dir = NULL;
  for (int i = 0; i < 2; i++) {
    (void)snprintf(dir_tmpl, sizeof(dir_tmpl), "%s", dirs[i]);
    out_dir = mkdtemp(dir_tmpl);
    if (out_dir != NULL) {
      break;
    }
  }
  CHECK(out_dir != NULL);
  if (out_dir != NULL) {
    char sentinel[512];
    (void)snprintf(sentinel, sizeof(sentinel), "%s/unrelated.txt", out_dir);
    CHECK(write_text(sentinel, "keep me\n"));

    char path[512];
    fixture_path(path, sizeof(path), "documented.lore");
    int rc = lang_doc_reference_tree(path, out_dir);
    CHECK(rc == 0);

    char index_path[512];
    char module_path[512];
    char item_path[512];
    (void)snprintf(index_path, sizeof(index_path), "%s/index.md", out_dir);
    (void)snprintf(module_path, sizeof(module_path), "%s/documented.md",
                   out_dir);
    (void)snprintf(item_path, sizeof(item_path),
                   "%s/documented.fn.add.md", out_dir);
    char *index_md = read_file(index_path, NULL);
    char *module_md = read_file(module_path, NULL);
    char *item_md = read_file(item_path, NULL);
    char *kept = read_file(sentinel, NULL);
    CHECK(index_md != NULL && module_md != NULL && item_md != NULL &&
          kept != NULL);
    if (index_md != NULL) {
      CHECK(strstr(index_md, "generated by lang doc") != NULL);
      CHECK(strstr(index_md, "[documented](documented.md)") != NULL);
      CHECK(strstr(index_md, "(documented.fn.add.md)") != NULL);
      const char *p_const = strstr(index_md, "documented.const.LIMIT.md");
      const char *p_fn = strstr(index_md, "documented.fn.add.md");
      CHECK(p_const != NULL && p_fn != NULL && p_const < p_fn);
    }
    if (module_md != NULL) {
      CHECK(strstr(module_md, "# documented\n") != NULL);
      CHECK(strstr(module_md, "Module documentation for documented.lore.") !=
            NULL);
    }
    if (item_md != NULL) {
      CHECK(strstr(item_md, "# fn add\n") != NULL);
      CHECK(strstr(item_md, "pub fn add(a: i32, b: i32) -> i32") != NULL);
      CHECK(strstr(item_md, "Add two integers.") != NULL);
    }
    CHECK(kept != NULL && strcmp(kept, "keep me\n") == 0);

    /* Regenerating over generated files is deterministic and updates them. */
    rc = lang_doc_reference_tree(path, out_dir);
    CHECK(rc == 0);
    char *index_md2 = read_file(index_path, NULL);
    CHECK(index_md2 != NULL && index_md != NULL &&
          strcmp(index_md2, index_md) == 0);
    free(index_md2);
    free(index_md);
    free(module_md);
    free(item_md);
    free(kept);

    /* Existing non-generated target files are never overwritten. */
    char bad_tmpl[256];
    char *bad_dir = NULL;
    const char *bad_dirs[2] = {"/tmp/opencode/lang_doc_guard_XXXXXX",
                               "/tmp/lang_doc_guard_XXXXXX"};
    for (int i = 0; i < 2; i++) {
      (void)snprintf(bad_tmpl, sizeof(bad_tmpl), "%s", bad_dirs[i]);
      bad_dir = mkdtemp(bad_tmpl);
      if (bad_dir != NULL) {
        break;
      }
    }
    CHECK(bad_dir != NULL);
    if (bad_dir != NULL) {
      char guarded[512];
      (void)snprintf(guarded, sizeof(guarded), "%s/index.md", bad_dir);
      CHECK(write_text(guarded, "hand written\n"));
      rc = lang_doc_reference_tree(path, bad_dir);
      CHECK(rc == 2);
      char *after = read_file(guarded, NULL);
      CHECK(after != NULL && strcmp(after, "hand written\n") == 0);
      free(after);
      unlink(guarded);
      rmdir(bad_dir);
    }
    unlink(index_path);
    unlink(module_path);
    unlink(item_path);
    unlink(sentinel);
    rmdir(out_dir);
  }

  /* Directory input scans sorted .lore files and ignores other files. */
  char dir_path[512];
  fixture_path(dir_path, sizeof(dir_path), "audit_dir");
  char tree_dir[256];
  (void)snprintf(tree_dir, sizeof(tree_dir), "/tmp/lang_doc_dir_XXXXXX");
  char *tree = mkdtemp(tree_dir);
  CHECK(tree != NULL);
  if (tree != NULL) {
    int rc = lang_doc_reference_tree(dir_path, tree);
    CHECK(rc == 0);
    char idx[512];
    (void)snprintf(idx, sizeof(idx), "%s/index.md", tree);
    char *md = read_file(idx, NULL);
    CHECK(md != NULL);
    if (md != NULL) {
      const char *pa = strstr(md, "[a](a.md)");
      const char *pb = strstr(md, "[b](b.md)");
      CHECK(pa != NULL && pb != NULL && pa < pb);
      CHECK(strstr(md, "not_lore") == NULL);
    }
    free(md);
    char p[512];
    (void)snprintf(p, sizeof(p), "%s/a.md", tree);
    unlink(p);
    (void)snprintf(p, sizeof(p), "%s/b.md", tree);
    unlink(p);
    (void)snprintf(p, sizeof(p), "%s/a.fn.a.md", tree);
    unlink(p);
    (void)snprintf(p, sizeof(p), "%s/b.fn.b.md", tree);
    unlink(p);
    (void)snprintf(p, sizeof(p), "%s/index.md", tree);
    unlink(p);
    rmdir(tree);
  }
}

static void test_doc_tests(void) {
  const char *src =
      "/// ```lang-doc-test check\n"
      "/// pub fn good(x: i32) -> i32 { return x + 1; }\n"
      "/// ```\n"
      "pub fn good(x: i32) -> i32 { return x + 1; }\n"
      "\n"
      "/// ```lang-doc-test run\n"
      "/// fn main() -> i32 { return 0; }\n"
      "/// ```\n"
      "fn runnable() {}\n"
      "\n"
      "/// ```lang-doc-test run\n"
      "/// fn main() -> i32 { return 3; }\n"
      "/// ```\n"
      "fn bad_run() {}\n"
      "\n"
      "/// ```lang\n"
      "/// definitely not valid lang\n"
      "/// ```\n"
      "fn ignored() {}\n"
      "\n"
      "/// ```lang-doc-test skip\n"
      "/// garbage\n"
      "/// ```\n"
      "fn skipped() {}\n";
  char *tmp = make_temp_from(src, strlen(src));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    Cap cap;
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    int rc = lang_doc_test_path(tmp, 0);
    char *out = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(out != NULL);
    if (out != NULL) {
      CHECK(strstr(out, " check ok") != NULL);
      CHECK(strstr(out, " run ok") != NULL);
      CHECK(strstr(out, " run FAIL:") != NULL);
      CHECK(strstr(out, " skip skipped") != NULL);
      CHECK(strstr(out, "doc-tests: 2 passed, 1 failed, 1 skipped") != NULL);
    }
    free(out);

    CHECK(cap_begin(&cap, STDOUT_FILENO));
    rc = lang_doc_test_path(tmp, 1);
    char *json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL);
    if (json != NULL) {
      CHECK(strstr(json, "\"schema_version\":1") != NULL);
      CHECK(strstr(json, "\"command\":\"doc-test\"") != NULL);
      CHECK(strstr(json, "\"ok\":false") != NULL);
      CHECK(strstr(json, "\"passed\":2,\"failed\":1,\"skipped\":1") !=
            NULL);
    }
    free(json);
    unlink(tmp);
    free(tmp);
  }

  const char *pass_src =
      "/// ```lang-doc-test\n"
      "/// fn main() -> i32 { return 0; }\n"
      "/// ```\n"
      "/// ```lang-doc-test compile\n"
      "/// pub fn f() -> i32 { return 1; }\n"
      "/// ```\n"
      "/// ```c\n"
      "/// int x = ;\n"
      "/// ```\n"
      "fn f() {}\n";
  tmp = make_temp_from(pass_src, strlen(pass_src));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    Cap cap;
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    int rc = lang_doc_test_path(tmp, 0);
    char *out = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(out != NULL &&
          strstr(out, "doc-tests: 2 passed, 0 failed, 0 skipped") != NULL);
    free(out);
    unlink(tmp);
    free(tmp);
  }
  CHECK(lang_doc_test_path("/tmp/opencode/missing_doc_test.lore", 0) == 2);
}

static void test_audit(void) {
  char path[512];
  fixture_path(path, sizeof(path), "audit_justified.lore");
  Cap cap;
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  int rc = lang_audit_file(path, 1);
  char *json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"schema_version\":1") != NULL);
    CHECK(strstr(json, "\"command\":\"audit\"") != NULL);
    CHECK(strstr(json, "\"ok\":true") != NULL);
    CHECK(strstr(json, "\"summary\":{\"unchecked\":3,\"extern\":1,"
                      "\"raw_ptr\":5,\"waivers\":4}") != NULL);
    CHECK(count_substr(json, "\"kind\":\"unchecked\"") == 3);
    CHECK(count_substr(json, "\"kind\":\"extern\"") == 1);
    CHECK(count_substr(json, "\"kind\":\"raw_ptr\"") == 5);
    CHECK(count_substr(json, "\"kind\":\"waiver\"") == 4);
    CHECK(strstr(json, "pointer deref guarded by requires") != NULL);
    CHECK(strstr(json, "invariant: length checked by test_bounds") != NULL);
    CHECK(strstr(json, "waiver: UNCHK-2 inner waiver has reason") != NULL);
    CHECK(strstr(json, "@allow(W0101)") != NULL);
    CHECK(strstr(json, "@suppress(W0101)") != NULL);
    CHECK(strstr(json, "*mut i32") != NULL);
    CHECK(strstr(json, "extern \\\"C\\\" fn c_puts") != NULL);
    CHECK(strstr(json, "fake reason") == NULL);
    CHECK(strstr(json, "unjustified") == NULL);
    CHECK(strstr(json, "\"diagnostics\"") == NULL);
  }
  free(json);

  CHECK(cap_begin(&cap, STDERR_FILENO));
  rc = lang_audit_file(path, 0);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, ": unchecked: ") != NULL);
    CHECK(strstr(json, "audit: unchecked=3 extern=1 raw_ptr=5 waivers=4 (ok)") !=
          NULL);
  }
  free(json);

  /* Unjustified unchecked exits 1 and is marked. */
  fixture_path(path, sizeof(path), "audit_unjustified.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":false") != NULL);
    CHECK(strstr(json, "\"summary\":{\"unchecked\":2,\"extern\":1,"
                      "\"raw_ptr\":1,\"waivers\":0}") != NULL);
    CHECK(strstr(json, "\"detail\":\"unjustified\"") != NULL);
    CHECK(strstr(json, "justified reason") != NULL);
    CHECK(strstr(json, "@allow") == NULL);
  }
  free(json);

  CHECK(cap_begin(&cap, STDERR_FILENO));
  rc = lang_audit_file(path, 0);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL && strstr(json, "(failed)") != NULL);
  free(json);

  /* Malformed waiver (missing reason/id) exits 1 even with justified blocks. */
  fixture_path(path, sizeof(path), "audit_malformed_waiver.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":false") != NULL);
    CHECK(strstr(json, "\"summary\":{\"unchecked\":2,\"extern\":0,"
                      "\"raw_ptr\":0,\"waivers\":2}") != NULL);
    CHECK(strstr(json, "malformed waiver (missing reason)") != NULL);
    CHECK(strstr(json, "malformed waiver (missing id and reason)") != NULL);
  }
  free(json);

  /* Strings and comments containing keywords/directives are not counted. */
  fixture_path(path, sizeof(path), "audit_keywords_in_strings.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":true") != NULL);
    CHECK(strstr(json, "\"sites\":[]") != NULL);
    CHECK(strstr(json, "\"summary\":{\"unchecked\":0,\"extern\":0,"
                      "\"raw_ptr\":0,\"waivers\":0}") != NULL);
  }
  free(json);

  /* Directory scan is recursive, *.lore only, and deterministically sorted. */
  fixture_path(path, sizeof(path), "audit_dir");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"summary\":{\"unchecked\":1,\"extern\":1,"
                      "\"raw_ptr\":0,\"waivers\":0}") != NULL);
    CHECK(strstr(json, "not_lore.txt") == NULL);
    const char *pa = strstr(json, "a.lore");
    const char *pb = strstr(json, "b.lore");
    CHECK(pa != NULL && pb != NULL && pa < pb);
  }
  free(json);

  /* Missing path exits 2. */
  rc = lang_audit_file("/tmp/opencode/definitely_missing_audit.lore", 1);
  CHECK(rc == 2);

  /* Invalid UTF-8: exit 1 with an error diagnostic, still valid JSON. */
  const char bad_bytes[] = {(char)0xFF, (char)0xFE, '\n'};
  char *tmp = make_temp_from(bad_bytes, sizeof(bad_bytes));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    rc = lang_audit_file(tmp, 1);
    json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL);
    if (json != NULL) {
      CHECK(strstr(json, "\"ok\":false") != NULL);
      CHECK(strstr(json, "\"diagnostics\":[") != NULL);
      CHECK(strstr(json, "E0001") != NULL);
    }
    free(json);
    unlink(tmp);
    free(tmp);
  }

  /* Multiplication and lowercase dereference are not raw pointer types. */
  const char *arith =
      "fn f(a: i32, b: i32) -> i32 {\n"
      "    i32 x = a * b;\n"
      "    i32 y = *p;\n"
      "    return x + y;\n"
      "}\n";
  tmp = make_temp_from(arith, strlen(arith));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    rc = lang_audit_file(tmp, 1);
    json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL &&
          strstr(json, "\"summary\":{\"unchecked\":0,\"extern\":0,"
                       "\"raw_ptr\":0,\"waivers\":0}") != NULL);
    free(json);
    unlink(tmp);
    free(tmp);
  }
}

static void test_audit_policy(void) {
  char path[512];
  Cap cap;
  char *json = NULL;
  int rc = 0;
  LangAuditPolicy policy;
  lang_audit_policy_init(&policy);
  CHECK(policy.require_justifications == 1);
  CHECK(policy.allow_unproved_unchecked == 0);
  CHECK(policy.waiver_budget == -1);
  CHECK(policy.waiver_id_count == 0);

  /* allow_unproved_unchecked permits unjustified unchecked blocks and is
   * reported as non-default in JSON. */
  policy.allow_unproved_unchecked = 1;
  fixture_path(path, sizeof(path), "audit_unjustified.lore");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file_with_policy(path, 1, &policy);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":true") != NULL);
    CHECK(strstr(json, "\"allow_unproved_unchecked\":true") != NULL);
    CHECK(strstr(json, "\"non_default\":true") != NULL);
    CHECK(strstr(json, "\"detail\":\"unjustified\"") != NULL);
    CHECK(strstr(json, "policy_violations") == NULL);
  }
  free(json);
  lang_audit_policy_free(&policy);

  /* Disabling require_justifications also permits unproved blocks. */
  lang_audit_policy_init(&policy);
  policy.require_justifications = 0;
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file_with_policy(path, 1, &policy);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":true") != NULL);
    CHECK(strstr(json, "\"require_justifications\":false") != NULL);
    CHECK(strstr(json, "\"non_default\":true") != NULL);
  }
  free(json);
  lang_audit_policy_free(&policy);

  /* Waiver budget is enforced against summary.waivers. */
  fixture_path(path, sizeof(path), "audit_justified.lore");
  lang_audit_policy_init(&policy);
  policy.waiver_budget = 3;
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file_with_policy(path, 1, &policy);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":false") != NULL);
    CHECK(strstr(json, "\"waiver_budget\":3") != NULL);
    CHECK(strstr(json, "\"rule\":\"waiver_budget\"") != NULL);
    CHECK(strstr(json, "waiver count 4 exceeds budget 3") != NULL);
  }
  free(json);
  lang_audit_policy_free(&policy);

  lang_audit_policy_init(&policy);
  policy.waiver_budget = 4;
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file_with_policy(path, 1, &policy);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL && strstr(json, "\"ok\":true") != NULL);
  free(json);

  /* Waiver ID allowlist restricts source `// waiver: <id>` directives. */
  CHECK(lang_audit_policy_add_waiver_id(&policy, "UNCHK-1") == 0);
  CHECK(lang_audit_policy_add_waiver_id(&policy, "UNCHK-2") == 0);
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file_with_policy(path, 1, &policy);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL && strstr(json, "\"ok\":true") != NULL);
  free(json);
  lang_audit_policy_free(&policy);

  lang_audit_policy_init(&policy);
  CHECK(lang_audit_policy_add_waiver_id(&policy, "UNCHK-1") == 0);
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file_with_policy(path, 1, &policy);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":false") != NULL);
    CHECK(strstr(json, "\"rule\":\"waiver_id\"") != NULL);
    CHECK(strstr(json, "UNCHK-2") != NULL);
    CHECK(strstr(json, "not allowed by policy") != NULL);
  }
  free(json);
  lang_audit_policy_free(&policy);

  /* Deterministic config file parsing and application. */
  const char *cfg =
      "# audit policy\n"
      "[audit]\n"
      "require_justifications = false\n"
      "allow_unproved_unchecked = true\n"
      "waiver_budget = 4\n"
      "waiver_ids = [\"UNCHK-1\", \"UNCHK-2\"]\n";
  char *cfg_path = make_temp_from(cfg, strlen(cfg));
  CHECK(cfg_path != NULL);
  if (cfg_path != NULL) {
    lang_audit_policy_init(&policy);
    char err[256];
    err[0] = '\0';
    CHECK(lang_audit_policy_load_file(&policy, cfg_path, err, sizeof(err)) ==
          0);
    CHECK(policy.require_justifications == 0);
    CHECK(policy.allow_unproved_unchecked == 1);
    CHECK(policy.waiver_budget == 4);
    CHECK(policy.waiver_id_count == 2);
    CHECK(policy.waiver_id_count == 2 &&
          strcmp(policy.waiver_ids[0], "UNCHK-1") == 0 &&
          strcmp(policy.waiver_ids[1], "UNCHK-2") == 0);

    fixture_path(path, sizeof(path), "audit_unjustified.lore");
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    rc = lang_audit_file_with_policy(path, 1, &policy);
    json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL && strstr(json, "\"ok\":true") != NULL);
    free(json);

    fixture_path(path, sizeof(path), "audit_justified.lore");
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    rc = lang_audit_file_with_policy(path, 1, &policy);
    json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL && strstr(json, "\"ok\":true") != NULL);
    free(json);
    lang_audit_policy_free(&policy);
    unlink(cfg_path);
    free(cfg_path);
  }

  /* Malformed config fails deterministically with a diagnostic. */
  const char *bad_cfg = "allow_unproved_unchecked = maybe\n";
  char *bad_path = make_temp_from(bad_cfg, strlen(bad_cfg));
  CHECK(bad_path != NULL);
  if (bad_path != NULL) {
    lang_audit_policy_init(&policy);
    char err[256];
    err[0] = '\0';
    CHECK(lang_audit_policy_load_file(&policy, bad_path, err, sizeof(err)) ==
          -2);
    CHECK(err[0] != '\0');
    lang_audit_policy_free(&policy);
    unlink(bad_path);
    free(bad_path);
  }
  const char *unknown_cfg = "strict_mode = true\n";
  char *unknown_path = make_temp_from(unknown_cfg, strlen(unknown_cfg));
  CHECK(unknown_path != NULL);
  if (unknown_path != NULL) {
    lang_audit_policy_init(&policy);
    char err[256];
    err[0] = '\0';
    CHECK(lang_audit_policy_load_file(&policy, unknown_path, err,
                                      sizeof(err)) == -2);
    CHECK(strstr(err, "unknown key") != NULL);
    lang_audit_policy_free(&policy);
    unlink(unknown_path);
    free(unknown_path);
  }
}

static void test_audit_raw_ptr_heuristics(void) {
  Cap cap;
  char *json = NULL;
  LangAuditPolicy policy;
  lang_audit_policy_init(&policy);

  const char *src =
      "type NodePtr = *Node;\n"
      "struct Holder {\n"
      "    next: *Node,\n"
      "}\n"
      "fn takes(p: *i32, q: *mut Node,\n"
      "         cb: fn(*i32, *mut Node) -> *Node) -> *Node {\n"
      "    i32 a = 1 * 2;\n"
      "    i32 b = *p;\n"
      "    i32 c = *Ptr;\n"
      "    i32 d = **Ptr;\n"
      "    i32 e = (a) * Ptr;\n"
      "    call(*Ptr);\n"
      "    return *Ptr;\n"
      "}\n";
  char *tmp = make_temp_from(src, strlen(src));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    int rc = lang_audit_file_with_policy(tmp, 1, &policy);
    json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL);
    if (json != NULL) {
      /* 8 genuine raw pointer types in type positions; no deref/mul hits. */
      CHECK(strstr(json, "\"summary\":{\"unchecked\":0,\"extern\":0,"
                         "\"raw_ptr\":8,\"waivers\":0}") != NULL);
      CHECK(count_substr(json, "\"kind\":\"raw_ptr\"") == 8);
      CHECK(strstr(json, "\"detail\":\"*mut Node\"") != NULL);
      CHECK(strstr(json, "\"detail\":\"*Node\"") != NULL);
      CHECK(strstr(json, "**Ptr") == NULL);
      CHECK(strstr(json, "*Ptr") == NULL);
    }
    free(json);
    unlink(tmp);
    free(tmp);
  }

  const char *chain =
      "fn chains(p: **Node, q: **mut i32) -> *fn(i32) -> i32;\n"
      "fn generic(b: buf[*Node]) -> i32 {\n"
      "    i32 x = arr[*Ptr];\n"
      "    return x;\n"
      "}\n";
  tmp = make_temp_from(chain, strlen(chain));
  CHECK(tmp != NULL);
  if (tmp != NULL) {
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    int rc = lang_audit_file_with_policy(tmp, 1, &policy);
    json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL);
    if (json != NULL) {
      /* **Node, **mut i32, *fn, and buf[*Node] count; arr[*Ptr] does not. */
      CHECK(strstr(json, "\"summary\":{\"unchecked\":0,\"extern\":0,"
                         "\"raw_ptr\":4,\"waivers\":0}") != NULL);
      CHECK(strstr(json, "\"detail\":\"**Node\"") != NULL);
      CHECK(strstr(json, "\"detail\":\"**mut i32\"") != NULL);
      CHECK(strstr(json, "\"detail\":\"*fn\"") != NULL);
      CHECK(strstr(json, "*Ptr") == NULL);
    }
    free(json);
    unlink(tmp);
    free(tmp);
  }
  lang_audit_policy_free(&policy);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_fixture_dir = argv[1];
  }
  test_doc_extract();
  test_doc_check();
  test_doc_reference_tree();
  test_doc_tests();
  test_audit();
  test_audit_policy();
  test_audit_raw_ptr_heuristics();
  printf("doc/audit tests: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
