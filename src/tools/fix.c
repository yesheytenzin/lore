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
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void lang_fix_edits_free(LangFixEdit *edits) { free(edits); }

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

typedef struct FixOp {
  size_t start;
  size_t end;
  char *replacement;
  size_t replacement_len;
} FixOp;

/* Compute edits removing the statements in W0101 findings.  Edits are
 * returned in ascending order and merged/de-duplicated. */
int lang_fix_unused_value_edits(const char *src, size_t len,
                                const LangLintFinding *findings, size_t count,
                                LangFixEdit **out, size_t *out_count) {
  *out = NULL;
  *out_count = 0;
  if (count == 0) {
    return 0;
  }
  LangFixEdit *edits = (LangFixEdit *)calloc(count, sizeof(*edits));
  if (edits == NULL) {
    return -1;
  }
  size_t ne = 0;
  for (size_t i = 0; i < count; i++) {
    if (findings[i].code == NULL ||
        strcmp(findings[i].code, "W0101") != 0) {
      continue;
    }
    size_t start = 0;
    size_t end = 0;
    if (!lang_lint_statement_removal_range(src, len, findings[i].offset,
                                           findings[i].length, &start, &end)) {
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
    return 0;
  }
  *out = edits;
  *out_count = ne;
  return 0;
}

typedef struct FixRuleConfig {
  int unused_value;
  int unused_local;
  int unreachable;
  int unused_import;
  int redundant_cast;
  int deprecated;
  int format;
  const char *canon;
} FixRuleConfig;

static int parse_fix_rule(const char *rule, FixRuleConfig *cfg) {
  memset(cfg, 0, sizeof(*cfg));
  if (rule == NULL || strcmp(rule, "all") == 0) {
    cfg->unused_value = 1;
    cfg->unused_local = 1;
    cfg->unreachable = 1;
    cfg->unused_import = 1;
    cfg->redundant_cast = 1;
    cfg->deprecated = 1;
    cfg->format = 1;
    cfg->canon = "all";
    return 0;
  }
  if (strcmp(rule, "unused-value") == 0) {
    cfg->unused_value = 1;
    cfg->canon = "unused-value";
    return 0;
  }
  if (strcmp(rule, "unused-local") == 0) {
    cfg->unused_local = 1;
    cfg->canon = "unused-local";
    return 0;
  }
  if (strcmp(rule, "unreachable") == 0) {
    cfg->unreachable = 1;
    cfg->canon = "unreachable";
    return 0;
  }
  if (strcmp(rule, "unused-import") == 0) {
    cfg->unused_import = 1;
    cfg->canon = "unused-import";
    return 0;
  }
  if (strcmp(rule, "redundant-cast") == 0) {
    cfg->redundant_cast = 1;
    cfg->canon = "redundant-cast";
    return 0;
  }
  if (strcmp(rule, "deprecated") == 0 || strcmp(rule, "migration") == 0) {
    cfg->deprecated = 1;
    cfg->canon = "deprecated";
    return 0;
  }
  if (strcmp(rule, "lint") == 0) {
    cfg->unused_value = 1;
    cfg->unused_local = 1;
    cfg->unreachable = 1;
    cfg->unused_import = 1;
    cfg->redundant_cast = 1;
    cfg->deprecated = 1;
    cfg->canon = "lint";
    return 0;
  }
  if (strcmp(rule, "whitespace") == 0 || strcmp(rule, "format") == 0) {
    cfg->format = 1;
    cfg->canon = strcmp(rule, "format") == 0 ? "format" : "whitespace";
    return 0;
  }
  return -1;
}

static int finding_selected(const FixRuleConfig *cfg, const char *code) {
  if (code == NULL) {
    return 0;
  }
  if (strcmp(code, "W0101") == 0) {
    return cfg->unused_value;
  }
  if (strcmp(code, "W0102") == 0) {
    return cfg->unused_local;
  }
  if (strcmp(code, "W0104") == 0) {
    return cfg->unreachable;
  }
  if (strcmp(code, "W0105") == 0) {
    return cfg->unused_import;
  }
  if (strcmp(code, "W0106") == 0) {
    return cfg->redundant_cast;
  }
  if (strcmp(code, "W0200") == 0) {
    return cfg->deprecated;
  }
  return 0;
}

static int cmp_fix_ops(const void *a, const void *b) {
  const FixOp *oa = (const FixOp *)a;
  const FixOp *ob = (const FixOp *)b;
  if (oa->start != ob->start) {
    return oa->start < ob->start ? -1 : 1;
  }
  if (oa->end != ob->end) {
    return oa->end < ob->end ? -1 : 1;
  }
  return 0;
}

static void free_fix_ops(FixOp *ops, size_t n) {
  if (ops == NULL) {
    return;
  }
  for (size_t i = 0; i < n; i++) {
    free(ops[i].replacement);
  }
  free(ops);
}

/* Returns 0 ok, -1 allocation error, -2 conflicting edits. */
static int collect_fix_ops(const char *src, size_t len,
                           const LangLintFinding *findings, size_t count,
                           const FixRuleConfig *cfg, FixOp **out,
                           size_t *out_count) {
  *out = NULL;
  *out_count = 0;
  if (count == 0) {
    return 0;
  }
  FixOp *ops = (FixOp *)calloc(count, sizeof(*ops));
  if (ops == NULL) {
    return -1;
  }
  size_t n = 0;
  for (size_t i = 0; i < count; i++) {
    const LangLintFinding *f = &findings[i];
    if (!finding_selected(cfg, f->code)) {
      continue;
    }
    size_t start = 0;
    size_t end = 0;
    const char *repl = NULL;
    size_t repl_len = 0;
    if (f->has_fix) {
      start = f->fix_start;
      end = f->fix_end;
      repl = f->fix_replacement;
      repl_len = f->fix_replacement_len;
    } else if (f->code != NULL && strcmp(f->code, "W0101") == 0) {
      if (!lang_lint_statement_removal_range(src, len, f->offset, f->length,
                                             &start, &end)) {
        continue;
      }
    } else {
      continue;
    }
    if (start > end || end > len) {
      continue;
    }
    if (repl != NULL && repl_len > 0) {
      char *copy = (char *)malloc(repl_len + 1u);
      if (copy == NULL) {
        free_fix_ops(ops, n);
        return -1;
      }
      memcpy(copy, repl, repl_len);
      copy[repl_len] = '\0';
      ops[n].replacement = copy;
      ops[n].replacement_len = repl_len;
    }
    ops[n].start = start;
    ops[n].end = end;
    n++;
  }
  if (n == 0) {
    free(ops);
    return 0;
  }
  qsort(ops, n, sizeof(*ops), cmp_fix_ops);
  size_t merged = 0;
  for (size_t i = 0; i < n; i++) {
    FixOp cur = ops[i];
    if (merged > 0) {
      FixOp *prev = &ops[merged - 1u];
      if (cur.start < prev->end) {
        int both_delete = prev->replacement == NULL && cur.replacement == NULL;
        int same_range = cur.start == prev->start && cur.end == prev->end;
        int same_repl = same_range && prev->replacement_len == cur.replacement_len &&
                        ((cur.replacement == NULL && prev->replacement == NULL) ||
                         (cur.replacement != NULL && prev->replacement != NULL &&
                          memcmp(cur.replacement, prev->replacement,
                                 cur.replacement_len) == 0));
        if (both_delete) {
          if (cur.end > prev->end) {
            prev->end = cur.end;
          }
          free(cur.replacement);
          continue;
        }
        if (same_repl) {
          free(cur.replacement);
          continue;
        }
        free(cur.replacement);
        free_fix_ops(ops, n);
        return -2;
      }
      if (cur.start == prev->end && cur.replacement == NULL &&
          prev->replacement == NULL) {
        prev->end = cur.end;
        continue;
      }
    }
    ops[merged++] = cur;
  }
  if (merged == 0) {
    free(ops);
    return 0;
  }
  *out = ops;
  *out_count = merged;
  return 0;
}

static char *apply_fix_ops(const char *src, size_t len, const FixOp *ops,
                           size_t n_ops, size_t *out_len) {
  size_t new_len = len;
  for (size_t i = 0; i < n_ops; i++) {
    size_t removed = ops[i].end - ops[i].start;
    if (removed > new_len) {
      return NULL;
    }
    new_len -= removed;
    if (ops[i].replacement_len > SIZE_MAX - new_len) {
      return NULL;
    }
    new_len += ops[i].replacement_len;
  }
  char *out = (char *)malloc(new_len + 1u);
  if (out == NULL) {
    return NULL;
  }
  size_t pos = 0;
  size_t w = 0;
  for (size_t i = 0; i < n_ops; i++) {
    size_t chunk = ops[i].start - pos;
    if (chunk > 0) {
      memcpy(out + w, src + pos, chunk);
      w += chunk;
    }
    if (ops[i].replacement_len > 0) {
      memcpy(out + w, ops[i].replacement, ops[i].replacement_len);
      w += ops[i].replacement_len;
    }
    pos = ops[i].end;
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
                            const LangDiag *diag, const char *rule, int json);

static int apply_lint_fixes_loop(const FixRuleConfig *cfg, const char *path,
                                 char **cur_io, size_t *len_io, int *owned_io,
                                 int canon_json, int *rc_out) {
  for (unsigned pass = 0; pass < 8; pass++) {
    LangLintFinding *findings = NULL;
    size_t nfind = 0;
    LangDiag diag;
    lang_diag_init(&diag);
    if (lang_lint_findings(*cur_io, *len_io, path, &findings, &nfind,
                           &diag) != 0) {
      emit_diag_error(path, *cur_io, *len_io, &diag, cfg->canon, canon_json);
      lang_lint_findings_free(findings, nfind);
      return 1;
    }
    FixOp *ops = NULL;
    size_t nops = 0;
    int crc = collect_fix_ops(*cur_io, *len_io, findings, nfind, cfg, &ops,
                              &nops);
    if (crc == -2) {
      fprintf(stderr, "lang: error: conflicting fixes for '%s'\n", path);
      if (canon_json) {
        emit_fix_json(0, 0, cfg->canon, path, 1);
      }
      lang_lint_findings_free(findings, nfind);
      *rc_out = 1;
      return 1;
    }
    lang_lint_findings_free(findings, nfind);
    if (crc != 0) {
      return 2;
    }
    if (nops == 0) {
      free_fix_ops(ops, nops);
      break;
    }
    size_t new_len = 0;
    char *edited = apply_fix_ops(*cur_io, *len_io, ops, nops, &new_len);
    free_fix_ops(ops, nops);
    if (edited == NULL) {
      return 2;
    }
    if (*owned_io) {
      free(*cur_io);
    }
    *cur_io = edited;
    *len_io = new_len;
    *owned_io = 1;
    if (pass == 7) {
      fprintf(stderr, "lang: error: lint fixes for '%s' did not converge\n",
              path);
      if (canon_json) {
        emit_fix_json(0, 0, cfg->canon, path, 1);
      }
      *rc_out = 1;
      return 1;
    }
  }
  return 0;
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
  FixRuleConfig cfg;
  if (parse_fix_rule(rule, &cfg) != 0) {
    fprintf(stderr, "lang: error: unknown fix rule '%s'\n", rule);
    return 2;
  }
  const char *canon_rule = cfg.canon;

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

  if (cfg.unused_value || cfg.unused_local || cfg.unreachable ||
      cfg.unused_import || cfg.redundant_cast || cfg.deprecated) {
    int loop_rc = 0;
    int lrc = apply_lint_fixes_loop(&cfg, path, &cur, &cur_len, &cur_owned,
                                    json, &loop_rc);
    if (lrc != 0) {
      if (cur_owned) {
        free(cur);
      }
      free(src);
      return lrc;
    }
  }

  if (cfg.format) {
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
