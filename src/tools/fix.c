#include "fix.h"

#include "fmt.h"
#include "lint.h"

#include "../frontend/diag.h"
#include "../frontend/lexer.h"
#include "../frontend/parser.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct TextEdit {
  size_t start;
  size_t end;
} TextEdit;

/* Read a whole file. Returns 0 ok, -1 I/O error, -2 too large. */
static int read_whole_file(const char *path, char **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return -1;
  }
  if ((unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return -2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t n = (size_t)sz;
  char *buf = (char *)malloc(n + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = 0;
  if (n > 0) {
    got = fread(buf, 1, n, f);
  }
  if (got != n || ferror(f)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  buf[n] = '\0';
  *out_buf = buf;
  *out_len = n;
  return 0;
}

static int write_whole_file_atomic(const char *path, const char *data,
                                   size_t len) {
  size_t plen = strlen(path);
  const char *suffix = ".tmp.XXXXXX";
  size_t slen = strlen(suffix);
  char *tmp = (char *)malloc(plen + slen + 1u);
  if (tmp == NULL) {
    return 0;
  }
  memcpy(tmp, path, plen);
  memcpy(tmp + plen, suffix, slen + 1u);
  int fd = mkstemp(tmp);
  if (fd < 0) {
    free(tmp);
    return 0;
  }
  mode_t mode = 0;
  struct stat st;
  int have_mode = stat(path, &st) == 0;
  if (have_mode) {
    mode = st.st_mode & 07777;
  }
  size_t off = 0;
  int ok = 1;
  while (off < len) {
    ssize_t w = write(fd, data + off, len - off);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      ok = 0;
      break;
    }
    off += (size_t)w;
  }
  if (ok && have_mode) {
    if (fchmod(fd, mode) != 0) {
      ok = 0;
    }
  }
  if (ok && fsync(fd) != 0) {
    ok = 0;
  }
  if (close(fd) != 0) {
    ok = 0;
  }
  if (ok) {
    if (rename(tmp, path) != 0) {
      ok = 0;
    }
  }
  if (!ok) {
    unlink(tmp);
  }
  free(tmp);
  return ok;
}

static void print_json_string(FILE *out, const char *s) {
  fputc('"', out);
  for (const unsigned char *p = (const unsigned char *)s; p != NULL && *p != '\0';
       p++) {
    unsigned char c = *p;
    switch (c) {
      case '"':
        fputs("\\\"", out);
        break;
      case '\\':
        fputs("\\\\", out);
        break;
      case '\n':
        fputs("\\n", out);
        break;
      case '\r':
        fputs("\\r", out);
        break;
      case '\t':
        fputs("\\t", out);
        break;
      case '\b':
        fputs("\\b", out);
        break;
      case '\f':
        fputs("\\f", out);
        break;
      default:
        if (c < 0x20u) {
          fprintf(out, "\\u%04x", (unsigned)c);
        } else {
          fputc((int)c, out);
        }
        break;
    }
  }
  fputc('"', out);
}

static void emit_fix_json(int ok, int changed, const char *rule,
                          const char *path, int json) {
  if (!json) {
    return;
  }
  fputs("{\"schema_version\":1,\"command\":\"fix\",\"ok\":", stdout);
  fputs(ok ? "true" : "false", stdout);
  fputs(",\"changed\":", stdout);
  fputs(changed ? "true" : "false", stdout);
  fputs(",\"rule\":", stdout);
  print_json_string(stdout, rule != NULL ? rule : "all");
  fputs(",\"files\":[{\"path\":", stdout);
  print_json_string(stdout, path != NULL ? path : "");
  fputs(",\"changed\":", stdout);
  fputs(changed ? "true" : "false", stdout);
  fputs("}]}\n", stdout);
}

static int is_space_or_tab(char c) { return c == ' ' || c == '\t'; }

/* Compute edits removing the statements in findings.  Edits are returned in
 * ascending order and merged/de-duplicated. */
static int build_unused_edits(const char *src, size_t len,
                              const LangLintFinding *findings, size_t count,
                              TextEdit **out, size_t *out_count) {
  *out = NULL;
  *out_count = 0;
  if (count == 0) {
    return 1;
  }
  TextEdit *edits = (TextEdit *)calloc(count, sizeof(*edits));
  if (edits == NULL) {
    return 0;
  }
  size_t ne = 0;
  for (size_t i = 0; i < count; i++) {
    size_t start = findings[i].offset;
    size_t end = findings[i].offset + findings[i].length;
    if (start > len || end > len || start > end) {
      continue;
    }
    size_t line_start = start;
    while (line_start > 0 && src[line_start - 1u] != '\n' &&
           src[line_start - 1u] != '\r') {
      line_start--;
    }
    size_t line_end = end;
    while (line_end < len && src[line_end] != '\n' && src[line_end] != '\r') {
      line_end++;
    }
    int prefix_ws = 1;
    for (size_t p = line_start; p < start; p++) {
      if (!is_space_or_tab(src[p])) {
        prefix_ws = 0;
        break;
      }
    }
    int suffix_ws = 1;
    for (size_t p = end; p < line_end; p++) {
      if (!is_space_or_tab(src[p])) {
        suffix_ws = 0;
        break;
      }
    }
    if (prefix_ws && suffix_ws) {
      start = line_start;
      end = line_end;
      if (end < len) {
        if (src[end] == '\r') {
          end++;
          if (end < len && src[end] == '\n') {
            end++;
          }
        } else if (src[end] == '\n') {
          end++;
        }
      }
    } else if (start > 0 && end < len && src[start - 1u] == ' ' &&
               src[end] == ' ') {
      end++;
    }
    if (end <= start) {
      continue;
    }
    if (ne > 0 && start <= edits[ne - 1u].end) {
      if (end > edits[ne - 1u].end) {
        edits[ne - 1u].end = end;
      }
    } else {
      edits[ne].start = start;
      edits[ne].end = end;
      ne++;
    }
  }
  if (ne == 0) {
    free(edits);
    return 1;
  }
  *out = edits;
  *out_count = ne;
  return 1;
}

static char *apply_edits(const char *src, size_t len, const TextEdit *edits,
                         size_t n_edits, size_t *out_len) {
  size_t removed = 0;
  for (size_t i = 0; i < n_edits; i++) {
    removed += edits[i].end - edits[i].start;
  }
  size_t new_len = len - removed;
  char *out = (char *)malloc(new_len + 1u);
  if (out == NULL) {
    return NULL;
  }
  size_t pos = 0;
  size_t w = 0;
  for (size_t i = 0; i < n_edits; i++) {
    size_t chunk = edits[i].start - pos;
    if (chunk > 0) {
      memcpy(out + w, src + pos, chunk);
      w += chunk;
    }
    pos = edits[i].end;
  }
  if (pos < len) {
    memcpy(out + w, src + pos, len - pos);
    w += len - pos;
  }
  out[w] = '\0';
  *out_len = w;
  return out;
}

static void emit_diag_error(const char *path, const char *src, size_t len,
                            const LangDiag *diag, const char *rule, int json) {
  if (json) {
    emit_fix_json(0, 0, rule, path, 1);
  } else if (diag != NULL && diag->has_error) {
    lang_diag_render_human(stderr, diag, src, len);
  } else {
    fprintf(stderr, "lang: error: cannot fix '%s'\n", path);
  }
}

int lang_fix_file(const char *path, const char *rule, int check, int write,
                  int json) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file for 'fix'\n");
    return 2;
  }
  int do_unused = 0;
  int do_fmt = 0;
  const char *canon_rule = "all";
  if (rule == NULL || strcmp(rule, "all") == 0) {
    do_unused = 1;
    do_fmt = 1;
    canon_rule = "all";
  } else if (strcmp(rule, "unused-value") == 0) {
    do_unused = 1;
    canon_rule = "unused-value";
  } else if (strcmp(rule, "whitespace") == 0) {
    do_fmt = 1;
    canon_rule = "whitespace";
  } else if (strcmp(rule, "format") == 0) {
    do_fmt = 1;
    canon_rule = "format";
  } else {
    fprintf(stderr, "lang: error: unknown fix rule '%s'\n", rule);
    return 2;
  }

  char *src = NULL;
  size_t len = 0;
  int rr = read_whole_file(path, &src, &len);
  if (rr == -2) {
    LangDiag d;
    lang_diag_init(&d);
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 2;
    (void)lang_diag_set(&d, "E0001", path, sp,
                        "file exceeds maximum size (256 MiB)");
    emit_diag_error(path, NULL, 0, &d, canon_rule, json);
    return 1;
  }
  if (rr != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    return 2;
  }

  /* Current working copy (may be replaced by edits). */
  char *cur = src;
  size_t cur_len = len;
  int cur_owned = 0;

  if (do_unused) {
    LangLintFinding *findings = NULL;
    size_t nfind = 0;
    LangDiag diag;
    lang_diag_init(&diag);
    if (lang_lint_findings(cur, cur_len, path, &findings, &nfind, &diag) !=
        0) {
      emit_diag_error(path, cur, cur_len, &diag, canon_rule, json);
      lang_lint_findings_free(findings);
      if (cur_owned) {
        free(cur);
      }
      free(src);
      return 1;
    }
    TextEdit *edits = NULL;
    size_t nedits = 0;
    (void)build_unused_edits(cur, cur_len, findings, nfind, &edits, &nedits);
    lang_lint_findings_free(findings);
    if (nedits > 0) {
      size_t new_len = 0;
      char *edited = apply_edits(cur, cur_len, edits, nedits, &new_len);
      if (edited == NULL) {
        free(edits);
        if (cur_owned) {
          free(cur);
        }
        free(src);
        return 2;
      }
      if (cur_owned) {
        free(cur);
      }
      cur = edited;
      cur_len = new_len;
      cur_owned = 1;
    }
    free(edits);
  }

  if (do_fmt) {
    size_t out_len = 0;
    int changed_ignored = 0;
    char *formatted =
        lang_fmt_source(cur, cur_len, &out_len, &changed_ignored);
    if (formatted == NULL) {
      LangDiag diag;
      lang_diag_init(&diag);
      LangModule *mod = NULL;
      int prc = lang_parse_source(path, cur, cur_len, &mod, &diag);
      if (mod != NULL) {
        lang_module_free(mod);
      }
      if (prc != 0 && diag.has_error) {
        emit_diag_error(path, cur, cur_len, &diag, canon_rule, json);
      } else {
        emit_diag_error(path, cur, cur_len, NULL, canon_rule, json);
      }
      if (cur_owned) {
        free(cur);
      }
      free(src);
      return 1;
    }
    if (cur_owned) {
      free(cur);
    }
    cur = formatted;
    cur_len = out_len;
    cur_owned = 1;
  }

  int changed =
      (cur_len != len) || (len > 0 && memcmp(cur, src, len) != 0);
  int do_write = write && !check;
  int rc = 0;
  if (do_write) {
    if (changed && !write_whole_file_atomic(path, cur, cur_len)) {
      fprintf(stderr, "lang: error: cannot write '%s': %s\n", path,
              strerror(errno));
      rc = 2;
    }
  } else {
    rc = changed ? 1 : 0;
    if (changed && check && !json) {
      fprintf(stderr, "%s: would apply fixes (%s)\n", path, canon_rule);
    }
  }
  if (rc != 2) {
    emit_fix_json(1, changed, canon_rule, path, json);
  }
  if (cur_owned) {
    free(cur);
  }
  free(src);
  return rc;
}
