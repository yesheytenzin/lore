// expect-error: E0346  (waiver registry / safety inventory audit diagnostics
// expect-error: E0352  (docs freshness validation diagnostic)
// expect-error: E0354  (docs heading-anchor validation diagnostic)
// exercised in test_audit_waiver_binding_and_inventory below)

/* Standalone unit tests for the Lang doc and audit tools.
 *
 * Build (from lang/):
 *   cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
 *      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
 *      -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
 *      -fno-common -Werror=implicit-function-declaration -Werror \
 *      tests/unit/test_docaudit.c src/tools/doc.c src/tools/audit.c \
 *      src/tools/waiver.c src/vm/vm.c src/frontend sources src/query sources \
 *      src/store sources -o /tmp/docaudit_test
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

static void write_text_file(const char *path, const char *content) {
  FILE *f = fopen(path, "wb");
  CHECK(f != NULL);
  if (f != NULL) {
    size_t n = strlen(content);
    CHECK(fwrite(content, 1, n, f) == n);
    CHECK(fclose(f) == 0);
  }
}

static void test_doc_check_docs_tree(void) {
  /* The repository docs tree must pass freshness validation. */
  Cap cap;
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  int rc = lang_doc_check_file("docs", 1);
  char *json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"schema_version\":1") != NULL);
    CHECK(strstr(json, "\"command\":\"doc-check\"") != NULL);
    CHECK(strstr(json, "\"ok\":true") != NULL);
    CHECK(strstr(json, "\"errors\":0") != NULL);
  }
  free(json);

  /* Build a temporary repo with deliberately stale references. */
  const char *dirs[2] = {"/tmp/opencode/lang_doc_check_XXXXXX",
                         "/tmp/lang_doc_check_XXXXXX"};
  char tmpl[256];
  char *root = NULL;
  for (int i = 0; i < 2; i++) {
    (void)snprintf(tmpl, sizeof(tmpl), "%s", dirs[i]);
    root = mkdtemp(tmpl);
    if (root != NULL) {
      break;
    }
  }
  CHECK(root != NULL);
  if (root == NULL) {
    return;
  }
  char cwd[1024];
  CHECK(getcwd(cwd, sizeof(cwd)) != NULL);
  char docs_dir[1024];
  (void)snprintf(docs_dir, sizeof(docs_dir), "%s/docs", root);
  CHECK(mkdir(docs_dir, 0755) == 0);
  const char *links[7] = {"spec", "src", "scripts", "benchmarks", "tests",
                          "stdlib", "Makefile"};
  for (size_t i = 0; i < 7; i++) {
    char src_link[2048];
    char dst_link[2048];
    (void)snprintf(src_link, sizeof(src_link), "%s/%s", cwd, links[i]);
    (void)snprintf(dst_link, sizeof(dst_link), "%s/%s", root, links[i]);
    CHECK(symlink(src_link, dst_link) == 0);
  }
  char readme[2048];
  char olddoc[2048];
  char unindexed[2048];
  (void)snprintf(readme, sizeof(readme), "%s/README.md", docs_dir);
  (void)snprintf(olddoc, sizeof(olddoc), "%s/old.md", docs_dir);
  (void)snprintf(unindexed, sizeof(unindexed), "%s/unindexed.md", docs_dir);
  write_text_file(readme,
                  "# Index\n\n[Old](old.md) [Missing](missing.md)\n"
                  "[Good anchor](#index) [Bad anchor](#no-such-heading)\n"
                  "[Cross bad](old.md#no-such-anchor)\n");
  char old_body[1024];
  (void)snprintf(old_body, sizeof(old_body),
                 "# Old\n\n"
                 "## Section One\n\n## Section One\n\n"
                 "[Self good](#section-one-1) [Self bad](#section-one-2)\n\n"
                 "Codes E9999, opcode `push.nope`, flag `--no-such-%s`,\n"
                 "command `lang bogus`, target `make no-such-target`,\n"
                 "tool `scripts/missing.py`.\n",
                 "flag");
  write_text_file(olddoc, old_body);
  write_text_file(unindexed, "# Unindexed\n");

  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_doc_check_file(root, 1);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":false") != NULL);
    CHECK(strstr(json, "\"rule\":\"stale-link\"") != NULL);
    CHECK(strstr(json, "\"rule\":\"stale-anchor\"") != NULL);
    CHECK(strstr(json, "\"code\":\"E0354\"") != NULL);
    CHECK(strstr(json, "\"code\":\"E0352\"") != NULL);
    CHECK(strstr(json, "no-such-heading") != NULL);
    CHECK(strstr(json, "no-such-anchor") != NULL);
    CHECK(strstr(json, "section-one-2") != NULL);
    CHECK(strstr(json, "section-one-1") == NULL);
    CHECK(strstr(json, "\"rule\":\"unindexed-doc\"") != NULL);
    CHECK(strstr(json, "\"rule\":\"unknown-diagnostic-code\"") != NULL);
    CHECK(strstr(json, "\"rule\":\"unknown-opcode\"") != NULL);
    CHECK(strstr(json, "\"rule\":\"unknown-flag\"") != NULL);
    CHECK(strstr(json, "\"rule\":\"unknown-command\"") != NULL);
    CHECK(strstr(json, "\"rule\":\"unknown-make-target\"") != NULL);
    CHECK(strstr(json, "\"rule\":\"stale-tool\"") != NULL);
    CHECK(strstr(json, "\"code\":\"E0352\"") != NULL);
  }
  free(json);
  CHECK(cap_begin(&cap, STDERR_FILENO));
  rc = lang_doc_check_file(root, 0);
  char *human = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(human != NULL && strstr(human, "E0352") != NULL);
  free(human);

  char p[2048];
  const char *files[3] = {"README.md", "old.md", "unindexed.md"};
  for (size_t i = 0; i < 3; i++) {
    (void)snprintf(p, sizeof(p), "%s/%s", docs_dir, files[i]);
    CHECK(unlink(p) == 0);
  }
  CHECK(rmdir(docs_dir) == 0);
  for (size_t i = 0; i < 7; i++) {
    (void)snprintf(p, sizeof(p), "%s/%s", root, links[i]);
    CHECK(unlink(p) == 0);
  }
  CHECK(rmdir(root) == 0);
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
                      "\"raw_ptr\":5,\"inline_asm\":0,\"ffi\":0,"
                      "\"runtime\":0,\"waivers\":4,\"apis\":0}") != NULL);
    CHECK(count_substr(json, "\"kind\":\"unchecked\"") == 3);
    CHECK(count_substr(json, "\"kind\":\"extern\"") == 1);
    CHECK(count_substr(json, "\"kind\":\"raw_ptr\"") == 5);
    CHECK(count_substr(json, "\"kind\":\"waiver\"") == 4);
    CHECK(strstr(json, "pointer deref guarded by requires") != NULL);
    CHECK(strstr(json, "invariant: length checked by test_bounds") != NULL);
    CHECK(strstr(json, "waiver: fn.good.unchecked.2 inner waiver has reason") != NULL);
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
                      "\"raw_ptr\":1,\"inline_asm\":0,\"ffi\":0,"
                      "\"runtime\":0,\"waivers\":0,\"apis\":0}") != NULL);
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
                      "\"raw_ptr\":0,\"inline_asm\":0,\"ffi\":0,"
                      "\"runtime\":0,\"waivers\":2,\"apis\":0}") != NULL);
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
                      "\"raw_ptr\":0,\"inline_asm\":0,\"ffi\":0,"
                      "\"runtime\":0,\"waivers\":0,\"apis\":0}") != NULL);
  }
  free(json);

  /* Unchecked impl opt-ins are recorded as justified unchecked sites. */
  const char *ui_src =
      "struct H { p: ptr[i32] }\n"
      "unchecked \"tested invariant\" requires 1 == 1 impl Send for H {}\n"
      "fn main() -> i32 { return 0; }\n";
  char *ui_tmp = make_temp_from(ui_src, strlen(ui_src));
  CHECK(ui_tmp != NULL);
  if (ui_tmp != NULL) {
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    rc = lang_audit_file(ui_tmp, 1);
    json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL);
    if (json != NULL) {
      CHECK(strstr(json, "\"summary\":{\"unchecked\":1,\"extern\":0,"
                        "\"raw_ptr\":0,\"inline_asm\":0,"
                        "\"ffi\":0,\"runtime\":0,\"waivers\":0,"
                        "\"apis\":0}") != NULL);
      CHECK(strstr(json, "tested invariant") != NULL);
      CHECK(strstr(json, "unjustified") == NULL);
    }
    free(json);
    unlink(ui_tmp);
    free(ui_tmp);
  }

  /* Directory scan is recursive, *.lore only, and deterministically sorted. */
  fixture_path(path, sizeof(path), "audit_dir");
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file(path, 1);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"summary\":{\"unchecked\":1,\"extern\":1,"
                      "\"raw_ptr\":0,\"inline_asm\":0,\"ffi\":0,"
                      "\"runtime\":0,\"waivers\":0,\"apis\":0}") != NULL);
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
                       "\"raw_ptr\":0,\"inline_asm\":0,\"ffi\":0,"
                       "\"runtime\":0,\"waivers\":0,\"apis\":0}") != NULL);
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
  CHECK(lang_audit_policy_add_waiver_id(&policy, "fn.good.unchecked.0") == 0);
  CHECK(lang_audit_policy_add_waiver_id(&policy, "fn.good.unchecked.2") == 0);
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file_with_policy(path, 1, &policy);
  json = cap_end(&cap);
  CHECK(rc == 0);
  CHECK(json != NULL && strstr(json, "\"ok\":true") != NULL);
  free(json);
  lang_audit_policy_free(&policy);

  lang_audit_policy_init(&policy);
  CHECK(lang_audit_policy_add_waiver_id(&policy, "fn.good.unchecked.0") == 0);
  CHECK(cap_begin(&cap, STDOUT_FILENO));
  rc = lang_audit_file_with_policy(path, 1, &policy);
  json = cap_end(&cap);
  CHECK(rc == 1);
  CHECK(json != NULL);
  if (json != NULL) {
    CHECK(strstr(json, "\"ok\":false") != NULL);
    CHECK(strstr(json, "\"rule\":\"waiver_id\"") != NULL);
    CHECK(strstr(json, "fn.good.unchecked.2") != NULL);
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
      "waiver_ids = [\"fn.good.unchecked.0\", \"fn.good.unchecked.2\"]\n";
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
          strcmp(policy.waiver_ids[0], "fn.good.unchecked.0") == 0 &&
          strcmp(policy.waiver_ids[1], "fn.good.unchecked.2") == 0);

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
      "// reason: raw pointer alias fixture\n"
      "type NodePtr = *Node;\n"
      "// reason: raw pointer field fixture\n"
      "struct Holder {\n"
      "    // reason: raw pointer field fixture\n"
      "    next: *Node,\n"
      "}\n"
      "// reason: raw pointer heuristic fixture\n"
      "fn takes(p: *i32, q: *mut Node,\n"
      "         // reason: raw pointer callback fixture\n"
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
                         "\"raw_ptr\":8,\"inline_asm\":0,\"ffi\":0,"
                         "\"runtime\":0,\"waivers\":0,\"apis\":0}") != NULL);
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
      "// reason: raw pointer heuristic fixture\n"
      "fn chains(p: **Node, q: **mut i32) -> *fn(i32) -> i32;\n"
      "// reason: raw pointer generic fixture\n"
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
                         "\"raw_ptr\":4,\"inline_asm\":0,\"ffi\":0,"
                         "\"runtime\":0,\"waivers\":0,\"apis\":0}") != NULL);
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


static void test_audit_waiver_binding_and_inventory(void) {
  Cap cap;
  char *json = NULL;
  LangAuditPolicy policy;
  lang_audit_policy_init(&policy);

  /* Registry waiver binds to a deterministic site ID. */
  const char *unchecked_src =
      "fn f() -> i32 {\n"
      "    unchecked {\n"
      "        return 1;\n"
      "    }\n"
      "}\n";
  char *src_path = make_temp_from(unchecked_src, strlen(unchecked_src));
  CHECK(src_path != NULL);
  const char *good_reg =
      "{\"fn.f.unchecked.0\":\"reviewed invariant covered by test_binding\"}";
  char *reg_path = make_temp_from(good_reg, strlen(good_reg));
  CHECK(reg_path != NULL);
  if (src_path != NULL && reg_path != NULL) {
    CHECK(lang_audit_policy_set_waivers_file(&policy, reg_path) == 0);
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    int rc = lang_audit_file_with_policy(src_path, 1, &policy);
    json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL && strstr(json, "\"ok\":true") != NULL);
    CHECK(json != NULL && strstr(json, "\"id\":\"fn.f.unchecked.0\"") != NULL);
    CHECK(json != NULL &&
          strstr(json, "reviewed invariant covered by test_binding") != NULL);
    free(json);
    lang_audit_policy_free(&policy);

    /* Missing registry entry leaves the unchecked site unjustified. */
    lang_audit_policy_init(&policy);
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    rc = lang_audit_file_with_policy(src_path, 1, &policy);
    json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL && strstr(json, "\"justified\":false") != NULL);
    CHECK(json != NULL && strstr(json, "E0346") != NULL);
    free(json);

    /* Duplicate registry IDs fail closed at load (exit 2). */
    const char *dup_reg =
        "{\"fn.f.unchecked.0\":\"one\",\"fn.f.unchecked.0\":\"two\"}";
    char *dup_path = make_temp_from(dup_reg, strlen(dup_reg));
    CHECK(dup_path != NULL);
    if (dup_path != NULL) {
      lang_audit_policy_init(&policy);
      CHECK(lang_audit_policy_set_waivers_file(&policy, dup_path) == 0);
      CHECK(cap_begin(&cap, STDOUT_FILENO));
      rc = lang_audit_file_with_policy(src_path, 1, &policy);
      json = cap_end(&cap);
      CHECK(rc == 2);
      CHECK(json != NULL && strstr(json, "duplicate waiver ID") != NULL);
      CHECK(json != NULL && strstr(json, "\"E0346\"") != NULL);
      free(json);
      lang_audit_policy_free(&policy);
      unlink(dup_path);
      free(dup_path);
    }

    /* Blanket/wildcard waiver IDs are rejected. */
    const char *wild_reg = "{\"fn.*\":\"too broad\"}";
    char *wild_path = make_temp_from(wild_reg, strlen(wild_reg));
    CHECK(wild_path != NULL);
    if (wild_path != NULL) {
      lang_audit_policy_init(&policy);
      CHECK(lang_audit_policy_set_waivers_file(&policy, wild_path) == 0);
      CHECK(cap_begin(&cap, STDOUT_FILENO));
      rc = lang_audit_file_with_policy(src_path, 1, &policy);
      json = cap_end(&cap);
      CHECK(rc == 2);
      CHECK(json != NULL && strstr(json, "blanket/wildcard") != NULL);
      free(json);
      lang_audit_policy_free(&policy);
      unlink(wild_path);
      free(wild_path);
    }

    /* Unknown/stale registry IDs fail closed with E0346. */
    const char *stale_reg = "{\"fn.missing.unchecked.0\":\"stale\"}";
    char *stale_path = make_temp_from(stale_reg, strlen(stale_reg));
    CHECK(stale_path != NULL);
    if (stale_path != NULL) {
      lang_audit_policy_init(&policy);
      CHECK(lang_audit_policy_set_waivers_file(&policy, stale_path) == 0);
      CHECK(cap_begin(&cap, STDOUT_FILENO));
      rc = lang_audit_file_with_policy(src_path, 1, &policy);
      json = cap_end(&cap);
      CHECK(rc == 1);
      CHECK(json != NULL && strstr(json, "\"rule\":\"waiver_unknown\"") != NULL);
      CHECK(json != NULL && strstr(json, "\"code\":\"E0346\"") != NULL);
      free(json);
      lang_audit_policy_free(&policy);
      unlink(stale_path);
      free(stale_path);
    }
  }
  if (reg_path != NULL) {
    unlink(reg_path);
    free(reg_path);
  }

  /* Source waiver ID must match its site ID; mismatches and duplicates fail. */
  const char *bad_src =
      "fn g() {\n"
      "    // waiver: fn.wrong.unchecked.0 reason\n"
      "    unchecked { i32 x = 1; }\n"
      "    // waiver: fn.g.dup reason\n"
      "    // waiver: fn.g.dup reason\n"
      "    unchecked { i32 y = 2; }\n"
      "}\n";
  char *bad_path = make_temp_from(bad_src, strlen(bad_src));
  CHECK(bad_path != NULL);
  if (bad_path != NULL) {
    lang_audit_policy_init(&policy);
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    int rc = lang_audit_file_with_policy(bad_path, 1, &policy);
    json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL && strstr(json, "\"rule\":\"waiver_unbound\"") != NULL);
    CHECK(json != NULL && strstr(json, "\"rule\":\"waiver_duplicate\"") != NULL);
    CHECK(json != NULL && strstr(json, "\"code\":\"E0346\"") != NULL);
    free(json);
    lang_audit_policy_free(&policy);
    unlink(bad_path);
    free(bad_path);
  }

  /* New surface kinds are discovered with deterministic IDs. */
  const char *surface =
      "// reason: reviewed FFI layout fixture\n"
      "@repr(c) struct P { x: i32 }\n"
      "// reason: reviewed runtime primitive fixture\n"
      "extern \"lang\" fn rt_probe(x: i32) -> i32;\n"
      "// reason: reviewed inline asm fixture\n"
      "fn asm_probe() { asm(\"nop\"); }\n";
  char *surface_path = make_temp_from(surface, strlen(surface));
  CHECK(surface_path != NULL);
  if (surface_path != NULL) {
    lang_audit_policy_init(&policy);
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    int rc = lang_audit_file_with_policy(surface_path, 1, &policy);
    json = cap_end(&cap);
    CHECK(rc == 0);
    CHECK(json != NULL &&
          strstr(json, "\"inline_asm\":1,\"ffi\":1,\"runtime\":1") != NULL);
    CHECK(json != NULL && strstr(json, "\"rule\":") == NULL);
    free(json);
    lang_audit_policy_free(&policy);
    unlink(surface_path);
    free(surface_path);
  }

  /* Stdlib API discovery + inventory enforcement: missing entry fails. */
  const char *api_src =
      "pub fn wrapper() -> i32 {\n"
      "    return os_args_count();\n"
      "}\n";
  char *api_path = make_temp_from(api_src, strlen(api_src));
  CHECK(api_path != NULL);
  const char *empty_inv = "{\"schema_version\":1,\"entries\":[]}";
  char *inv_path = make_temp_from(empty_inv, strlen(empty_inv));
  CHECK(inv_path != NULL);
  if (api_path != NULL && inv_path != NULL) {
    lang_audit_policy_init(&policy);
    CHECK(lang_audit_policy_set_inventory_file(&policy, inv_path) == 0);
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    int rc = lang_audit_file_with_policy(api_path, 1, &policy);
    json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL && strstr(json, "\"apis\":1") != NULL);
    CHECK(json != NULL && strstr(json, "\"rule\":\"inventory_missing\"") != NULL);
    CHECK(json != NULL && strstr(json, "os_args_count") != NULL);
    free(json);
    lang_audit_policy_free(&policy);

    /* Compute the same deterministic API id as the audit tool, then build a
     * matching audited inventory entry (reason + evidence) that passes. */
    char api_id[512];
    {
      const char *norm = api_path;
      while (norm[0] == '.' && norm[1] == '/') {
        norm += 2;
      }
      size_t n = strlen(norm);
      if (n > 5u && strcmp(norm + n - 5u, ".lore") == 0) {
        n -= 5u;
      }
      size_t u = (size_t)snprintf(api_id, sizeof(api_id), "api.");
      for (size_t i = 0; i < n && u + 2u < sizeof(api_id); i++) {
        char c = norm[i] == '/' ? '.' : norm[i];
        api_id[u++] = c;
      }
      api_id[u++] = '.';
      (void)snprintf(api_id + u, sizeof(api_id) - u, "wrapper");
    }
    char inv_buf[2048];
    (void)snprintf(inv_buf, sizeof(inv_buf),
                   "{\"schema_version\":1,\"entries\":[{"
                   "\"id\":\"%s\",\"status\":\"audited\","
                   "\"reason\":\"thin wrapper over os_args_count\","
                   "\"evidence\":\"test_audit_waiver_binding_and_inventory\"}]}",
                   api_id);
    char *one_path = make_temp_from(inv_buf, strlen(inv_buf));
    CHECK(one_path != NULL);
    if (one_path != NULL) {
      lang_audit_policy_init(&policy);
      CHECK(lang_audit_policy_set_inventory_file(&policy, one_path) == 0);
      CHECK(cap_begin(&cap, STDOUT_FILENO));
      rc = lang_audit_file_with_policy(api_path, 1, &policy);
      json = cap_end(&cap);
      CHECK(rc == 0);
      CHECK(json != NULL && strstr(json, "\"ok\":true") != NULL);
      free(json);
      lang_audit_policy_free(&policy);

      /* Waived inventory entries require a matching waiver registry entry. */
      char waived_buf[2048];
      (void)snprintf(waived_buf, sizeof(waived_buf),
                     "{\"schema_version\":1,\"entries\":[{"
                     "\"id\":\"%s\",\"status\":\"waived\","
                     "\"reason\":\"explicit policy waiver fixture\","
                     "\"evidence\":\"test_audit_waiver_binding_and_inventory\"}]}",
                     api_id);
      char *waived_path = make_temp_from(waived_buf, strlen(waived_buf));
      CHECK(waived_path != NULL);
      if (waived_path != NULL) {
        lang_audit_policy_init(&policy);
        CHECK(lang_audit_policy_set_inventory_file(&policy, waived_path) == 0);
        CHECK(cap_begin(&cap, STDOUT_FILENO));
        rc = lang_audit_file_with_policy(api_path, 1, &policy);
        json = cap_end(&cap);
        CHECK(rc == 1);
        CHECK(json != NULL &&
              strstr(json, "\"rule\":\"inventory_waiver_missing\"") != NULL);
        free(json);
        char reg_buf[1024];
        (void)snprintf(reg_buf, sizeof(reg_buf),
                       "{\"%s\":\"waiver reason for inventory fixture\"}",
                       api_id);
        char *reg2 = make_temp_from(reg_buf, strlen(reg_buf));
        CHECK(reg2 != NULL);
        if (reg2 != NULL) {
          CHECK(lang_audit_policy_set_waivers_file(&policy, reg2) == 0);
          CHECK(cap_begin(&cap, STDOUT_FILENO));
          rc = lang_audit_file_with_policy(api_path, 1, &policy);
          json = cap_end(&cap);
          CHECK(rc == 0);
          CHECK(json != NULL && strstr(json, "\"ok\":true") != NULL);
          free(json);
          unlink(reg2);
          free(reg2);
        }
        lang_audit_policy_free(&policy);
        unlink(waived_path);
        free(waived_path);
      }
      unlink(one_path);
      free(one_path);
    }
  }
  if (api_path != NULL) {
    unlink(api_path);
    free(api_path);
  }
  if (inv_path != NULL) {
    unlink(inv_path);
    free(inv_path);
  }

  /* Inventory loader rejects malformed status/fields and stale entries. */
  const char *bad_inv =
      "{\"schema_version\":1,\"entries\":[{\"id\":\"api.nope\","
      "\"status\":\"maybe\",\"reason\":\"\",\"evidence\":\"\"}]}";
  char *bad_inv_path = make_temp_from(bad_inv, strlen(bad_inv));
  CHECK(bad_inv_path != NULL);
  if (bad_inv_path != NULL && src_path != NULL) {
    lang_audit_policy_init(&policy);
    CHECK(lang_audit_policy_set_inventory_file(&policy, bad_inv_path) == 0);
    CHECK(cap_begin(&cap, STDOUT_FILENO));
    int rc = lang_audit_file_with_policy(src_path, 1, &policy);
    json = cap_end(&cap);
    CHECK(rc == 1);
    CHECK(json != NULL && strstr(json, "\"rule\":\"inventory_unknown\"") != NULL);
    CHECK(json != NULL && strstr(json, "\"rule\":\"inventory_status\"") != NULL);
    CHECK(json != NULL && strstr(json, "\"rule\":\"inventory_reason\"") != NULL);
    free(json);
    lang_audit_policy_free(&policy);
    unlink(bad_inv_path);
    free(bad_inv_path);
  }
  if (src_path != NULL) {
    unlink(src_path);
    free(src_path);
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
  test_doc_check_docs_tree();
  test_audit();
  test_audit_policy();
  test_audit_raw_ptr_heuristics();
  test_audit_waiver_binding_and_inventory();
  printf("doc/audit tests: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
