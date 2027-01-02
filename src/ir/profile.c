#define _POSIX_C_SOURCE 200809L

#include "profile.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LANG_IR_PROFILE_MAX_BYTES (16u * 1024u * 1024u)

static void profile_err(char *err, size_t cap, const char *name, size_t line,
                        const char *msg) {
  if (err == NULL || cap == 0u) {
    return;
  }
  if (name != NULL && name[0] != '\0') {
    if (line > 0u) {
      (void)snprintf(err, cap, "%s:%zu: %s", name, line, msg);
    } else {
      (void)snprintf(err, cap, "%s: %s", name, msg);
    }
  } else if (line > 0u) {
    (void)snprintf(err, cap, "line %zu: %s", line, msg);
  } else {
    (void)snprintf(err, cap, "%s", msg);
  }
}

static char *profile_strdup(const char *s) {
  if (s == NULL) {
    s = "";
  }
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1u);
  if (out != NULL) {
    memcpy(out, s, n + 1u);
  }
  return out;
}

static int profile_parse_u64(const char *s, uint64_t *out) {
  if (s == NULL || s[0] == '\0') {
    return 0;
  }
  uint64_t v = 0;
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
    if (*p < '0' || *p > '9') {
      return 0;
    }
    unsigned d = (unsigned)(*p - '0');
    if (v > (UINT64_MAX - d) / 10u) {
      return 0;
    }
    v = v * 10u + d;
  }
  *out = v;
  return 1;
}

static int profile_parse_u32(const char *s, uint32_t *out) {
  uint64_t v = 0;
  if (!profile_parse_u64(s, &v) || v > UINT32_MAX) {
    return 0;
  }
  *out = (uint32_t)v;
  return 1;
}

/* Split one line into at most `max_tokens` whitespace-separated tokens,
 * modifying a local copy. Returns token count or -1 when too many tokens. */
static int profile_split(char *line, char **tokens, size_t max_tokens) {
  size_t n = 0;
  char *p = line;
  while (*p != '\0') {
    while (*p == ' ' || *p == '\t') {
      p++;
    }
    if (*p == '\0') {
      break;
    }
    if (n >= max_tokens) {
      return -1;
    }
    tokens[n++] = p;
    while (*p != '\0' && *p != ' ' && *p != '\t') {
      p++;
    }
    if (*p != '\0') {
      *p++ = '\0';
    }
  }
  return (int)n;
}

static int profile_contains_func(const LangIrProfile *p, const char *name) {
  for (size_t i = 0; i < p->n_funcs; i++) {
    if (p->funcs[i].name != NULL && strcmp(p->funcs[i].name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static int profile_func_has_label(const LangIrProfileFunction *f,
                                  uint32_t label) {
  for (size_t i = 0; i < f->n_blocks; i++) {
    if (f->blocks[i].label == label) {
      return 1;
    }
  }
  return 0;
}

static int profile_func_has_edge(const LangIrProfileFunction *f, uint32_t from,
                                 uint32_t to) {
  for (size_t i = 0; i < f->n_edges; i++) {
    if (f->edges[i].from == from && f->edges[i].to == to) {
      return 1;
    }
  }
  return 0;
}

static int profile_func_has_call(const LangIrProfileFunction *f,
                                 const char *callee) {
  for (size_t i = 0; i < f->n_calls; i++) {
    if (f->calls[i].callee != NULL && strcmp(f->calls[i].callee, callee) == 0) {
      return 1;
    }
  }
  return 0;
}

void lang_ir_profile_free(LangIrProfile *profile) {
  if (profile == NULL) {
    return;
  }
  for (size_t i = 0; i < profile->n_funcs; i++) {
    free(profile->funcs[i].name);
    free(profile->funcs[i].blocks);
    free(profile->funcs[i].edges);
    for (size_t ci = 0; ci < profile->funcs[i].n_calls; ci++) {
      free(profile->funcs[i].calls[ci].callee);
    }
    free(profile->funcs[i].calls);
  }
  free(profile->funcs);
  free(profile);
}

int lang_ir_profile_parse_text(const char *text, size_t len, const char *name,
                               LangIrProfile **out, char *err,
                               size_t err_cap) {
  if (out != NULL) {
    *out = NULL;
  }
  if (err != NULL && err_cap > 0u) {
    err[0] = '\0';
  }
  if (text == NULL || out == NULL) {
    profile_err(err, err_cap, name, 0u, "null profile input");
    return 1;
  }
  if (len > LANG_IR_PROFILE_MAX_BYTES) {
    profile_err(err, err_cap, name, 0u,
                "profile exceeds maximum size (16 MiB)");
    return 1;
  }
  for (size_t i = 0; i < len; i++) {
    if (text[i] == '\0') {
      profile_err(err, err_cap, name, 0u, "profile contains NUL byte");
      return 1;
    }
  }
  LangIrProfile *p = (LangIrProfile *)calloc(1, sizeof(*p));
  char *copy = (char *)malloc(len + 1u);
  if (p == NULL || copy == NULL) {
    free(p);
    free(copy);
    profile_err(err, err_cap, name, 0u, "out of memory reading profile");
    return 1;
  }
  memcpy(copy, text, len);
  copy[len] = '\0';
  int have_header = 0;
  int in_func = 0;
  LangIrProfileFunction *cur = NULL;
  size_t line_no = 0;
  size_t pos = 0;
  int failed = 1;
  char msg[256];
  char *linebuf = (char *)malloc(len + 1u);
  if (linebuf == NULL) {
    profile_err(err, err_cap, name, 0u, "out of memory");
    goto done;
  }
  while (pos < len) {
    size_t end = pos;
    while (end < len && copy[end] != '\n') {
      end++;
    }
    line_no++;
    size_t line_len = end - pos;
    if (line_len > 0u && copy[end - 1u] == '\r') {
      line_len--;
    }
    memcpy(linebuf, copy + pos, line_len);
    linebuf[line_len] = '\0';
    char *s = linebuf;
    while (*s == ' ' || *s == '\t') {
      s++;
    }
    size_t sl = strlen(s);
    while (sl > 0u && (s[sl - 1u] == ' ' || s[sl - 1u] == '\t')) {
      s[--sl] = '\0';
    }
    pos = end < len ? end + 1u : len;
    if (s[0] == '\0' || s[0] == '#') {
      continue;
    }
    char *tok[4];
    int nt = profile_split(s, tok, 4u);
    if (nt < 0) {
      profile_err(err, err_cap, name, line_no, "too many tokens on line");
      goto done;
    }
    if (!have_header) {
      if (nt != 2 || strcmp(tok[0], "lore-ir-profile") != 0 ||
          strcmp(tok[1], "v1") != 0) {
        profile_err(err, err_cap, name, line_no,
                    "expected header 'lore-ir-profile v1'");
        goto done;
      }
      have_header = 1;
      continue;
    }
    if (!in_func) {
      if (nt == 2 && strcmp(tok[0], "function") == 0) {
        if (tok[1][0] == '\0') {
          profile_err(err, err_cap, name, line_no, "empty function name");
          goto done;
        }
        if (profile_contains_func(p, tok[1])) {
          (void)snprintf(msg, sizeof(msg), "duplicate function '%s'", tok[1]);
          profile_err(err, err_cap, name, line_no, msg);
          goto done;
        }
        if (p->n_funcs == p->cap_funcs) {
          size_t nc = p->cap_funcs == 0u ? 8u : p->cap_funcs * 2u;
          LangIrProfileFunction *grown = (LangIrProfileFunction *)realloc(
              p->funcs, nc * sizeof(LangIrProfileFunction));
          if (grown == NULL) {
            profile_err(err, err_cap, name, line_no, "out of memory");
            goto done;
          }
          p->funcs = grown;
          p->cap_funcs = nc;
        }
        cur = &p->funcs[p->n_funcs++];
        memset(cur, 0, sizeof(*cur));
        cur->name = profile_strdup(tok[1]);
        if (cur->name == NULL) {
          profile_err(err, err_cap, name, line_no, "out of memory");
          goto done;
        }
        in_func = 1;
      } else {
        profile_err(err, err_cap, name, line_no,
                    "expected 'function <name>' or end of file");
        goto done;
      }
    } else {
      if (nt == 1 && strcmp(tok[0], "end") == 0) {
        if (!cur->has_entry && cur->n_blocks == 0u &&
            cur->n_edges == 0u && cur->n_calls == 0u) {
          profile_err(err, err_cap, name, line_no,
                      "function section has no count records");
          goto done;
        }
        in_func = 0;
        cur = NULL;
      } else if (nt == 2 && strcmp(tok[0], "entry") == 0) {
        if (cur->has_entry) {
          profile_err(err, err_cap, name, line_no,
                      "duplicate entry block count");
          goto done;
        }
        uint64_t count = 0;
        if (!profile_parse_u64(tok[1], &count)) {
          profile_err(err, err_cap, name, line_no,
                      "invalid unsigned entry count");
          goto done;
        }
        cur->has_entry = 1;
        cur->entry_count = count;
      } else if (nt == 3 && strcmp(tok[0], "block") == 0) {
        uint32_t label = 0;
        uint64_t count = 0;
        if (!profile_parse_u32(tok[1], &label)) {
          profile_err(err, err_cap, name, line_no,
                      "invalid unsigned label id");
          goto done;
        }
        if (!profile_parse_u64(tok[2], &count)) {
          profile_err(err, err_cap, name, line_no,
                      "invalid unsigned block count");
          goto done;
        }
        if (profile_func_has_label(cur, label)) {
          (void)snprintf(msg, sizeof(msg), "duplicate block L%u",
                         (unsigned)label);
          profile_err(err, err_cap, name, line_no, msg);
          goto done;
        }
        if (cur->n_blocks == cur->cap_blocks) {
          size_t nc = cur->cap_blocks == 0u ? 8u : cur->cap_blocks * 2u;
          LangIrProfileBlock *grown = (LangIrProfileBlock *)realloc(
              cur->blocks, nc * sizeof(LangIrProfileBlock));
          if (grown == NULL) {
            profile_err(err, err_cap, name, line_no, "out of memory");
            goto done;
          }
          cur->blocks = grown;
          cur->cap_blocks = nc;
        }
        cur->blocks[cur->n_blocks].label = label;
        cur->blocks[cur->n_blocks].count = count;
        cur->n_blocks++;
      } else if (nt == 4 && strcmp(tok[0], "edge") == 0) {
        uint32_t from = 0;
        uint32_t to = 0;
        uint64_t count = 0;
        if (!profile_parse_u32(tok[1], &from)) {
          profile_err(err, err_cap, name, line_no,
                      "invalid unsigned edge source label id");
          goto done;
        }
        if (!profile_parse_u32(tok[2], &to)) {
          profile_err(err, err_cap, name, line_no,
                      "invalid unsigned edge target label id");
          goto done;
        }
        if (!profile_parse_u64(tok[3], &count)) {
          profile_err(err, err_cap, name, line_no,
                      "invalid unsigned edge count");
          goto done;
        }
        if (profile_func_has_edge(cur, from, to)) {
          (void)snprintf(msg, sizeof(msg), "duplicate edge L%u -> L%u",
                         (unsigned)from, (unsigned)to);
          profile_err(err, err_cap, name, line_no, msg);
          goto done;
        }
        if (cur->n_edges == cur->cap_edges) {
          size_t nc = cur->cap_edges == 0u ? 8u : cur->cap_edges * 2u;
          LangIrProfileEdge *grown = (LangIrProfileEdge *)realloc(
              cur->edges, nc * sizeof(LangIrProfileEdge));
          if (grown == NULL) {
            profile_err(err, err_cap, name, line_no, "out of memory");
            goto done;
          }
          cur->edges = grown;
          cur->cap_edges = nc;
        }
        cur->edges[cur->n_edges].from = from;
        cur->edges[cur->n_edges].to = to;
        cur->edges[cur->n_edges].count = count;
        cur->n_edges++;
      } else if (nt == 3 && strcmp(tok[0], "call") == 0) {
        if (tok[1][0] == '\0') {
          profile_err(err, err_cap, name, line_no, "empty call target name");
          goto done;
        }
        uint64_t count = 0;
        if (!profile_parse_u64(tok[2], &count)) {
          profile_err(err, err_cap, name, line_no,
                      "invalid unsigned call count");
          goto done;
        }
        if (profile_func_has_call(cur, tok[1])) {
          (void)snprintf(msg, sizeof(msg), "duplicate call target '%s'",
                         tok[1]);
          profile_err(err, err_cap, name, line_no, msg);
          goto done;
        }
        if (cur->n_calls == cur->cap_calls) {
          size_t nc = cur->cap_calls == 0u ? 8u : cur->cap_calls * 2u;
          LangIrProfileCall *grown = (LangIrProfileCall *)realloc(
              cur->calls, nc * sizeof(LangIrProfileCall));
          if (grown == NULL) {
            profile_err(err, err_cap, name, line_no, "out of memory");
            goto done;
          }
          cur->calls = grown;
          cur->cap_calls = nc;
        }
        char *callee = profile_strdup(tok[1]);
        if (callee == NULL) {
          profile_err(err, err_cap, name, line_no, "out of memory");
          goto done;
        }
        cur->calls[cur->n_calls].callee = callee;
        cur->calls[cur->n_calls].count = count;
        cur->n_calls++;
      } else {
        profile_err(err, err_cap, name, line_no,
                    "expected 'entry <count>', 'block <label> <count>', "
                    "'edge <from> <to> <count>', 'call <callee> <count>' or "
                    "'end'");
        goto done;
      }
    }
  }
  if (!have_header) {
    profile_err(err, err_cap, name, 0u,
                "missing header 'lore-ir-profile v1'");
    goto done;
  }
  if (in_func) {
    profile_err(err, err_cap, name, line_no,
                "unterminated function section (missing 'end')");
    goto done;
  }
  if (p->n_funcs == 0u) {
    profile_err(err, err_cap, name, 0u, "profile contains no functions");
    goto done;
  }
  failed = 0;
  *out = p;
  p = NULL;
done:
  free(linebuf);
  free(copy);
  lang_ir_profile_free(p);
  return failed;
}

int lang_ir_profile_parse_file(const char *path, LangIrProfile **out,
                               LangIrIssueList *issues) {
  if (out != NULL) {
    *out = NULL;
  }
  char err[384];
  err[0] = '\0';
  if (path == NULL || path[0] == '\0') {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "IR profile path is empty");
    }
    return 1;
  }
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    int saved = errno != 0 ? errno : EIO;
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "IR profile '%s': cannot open: %s", path,
                              strerror(saved));
    }
    return 1;
  }
  int saved = 0;
  if (fseek(f, 0, SEEK_END) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "IR profile '%s': cannot seek: %s", path,
                              strerror(saved));
    }
    return 1;
  }
  long sz = ftell(f);
  if (sz < 0 || (unsigned long long)sz > LANG_IR_PROFILE_MAX_BYTES) {
    (void)fclose(f);
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "IR profile '%s': file too large (max 16 MiB)",
                              path);
    }
    return 1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "IR profile '%s': cannot seek: %s", path,
                              strerror(saved));
    }
    return 1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    (void)fclose(f);
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "out of memory reading IR profile '%s'", path);
    }
    return 1;
  }
  size_t got = len > 0u ? fread(buf, 1u, len, f) : 0u;
  if (got != len || ferror(f)) {
    saved = errno != 0 ? errno : EIO;
    free(buf);
    (void)fclose(f);
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "IR profile '%s': read failed: %s", path,
                              strerror(saved));
    }
    return 1;
  }
  if (fclose(f) != 0) {
    saved = errno != 0 ? errno : EIO;
    free(buf);
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "IR profile '%s': close failed: %s", path,
                              strerror(saved));
    }
    return 1;
  }
  buf[len] = '\0';
  int rc = lang_ir_profile_parse_text(buf, len, NULL, out, err,
                                      sizeof(err));
  free(buf);
  if (rc != 0) {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "IR profile '%s': %s", path,
                              err[0] != '\0' ? err : "malformed profile");
    }
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Deterministic profile merging                                          */
/* ---------------------------------------------------------------------- */

static int profile_add_sat_u64(uint64_t a, uint64_t b, uint64_t *out) {
  if (a > UINT64_MAX - b) {
    return -1;
  }
  *out = a + b;
  return 0;
}

static LangIrProfileFunction *profile_find_func(LangIrProfile *p,
                                                const char *name) {
  for (size_t i = 0; i < p->n_funcs; i++) {
    if (p->funcs[i].name != NULL && strcmp(p->funcs[i].name, name) == 0) {
      return &p->funcs[i];
    }
  }
  return NULL;
}

static LangIrProfileBlock *profile_find_block(LangIrProfileFunction *f,
                                              uint32_t label) {
  for (size_t i = 0; i < f->n_blocks; i++) {
    if (f->blocks[i].label == label) {
      return &f->blocks[i];
    }
  }
  return NULL;
}

static LangIrProfileEdge *profile_find_edge(LangIrProfileFunction *f,
                                            uint32_t from, uint32_t to) {
  for (size_t i = 0; i < f->n_edges; i++) {
    if (f->edges[i].from == from && f->edges[i].to == to) {
      return &f->edges[i];
    }
  }
  return NULL;
}

static LangIrProfileCall *profile_find_call(LangIrProfileFunction *f,
                                            const char *callee) {
  for (size_t i = 0; i < f->n_calls; i++) {
    if (f->calls[i].callee != NULL &&
        strcmp(f->calls[i].callee, callee) == 0) {
      return &f->calls[i];
    }
  }
  return NULL;
}

static int profile_func_block_cmp(const void *a, const void *b) {
  const LangIrProfileBlock *ba = (const LangIrProfileBlock *)a;
  const LangIrProfileBlock *bb = (const LangIrProfileBlock *)b;
  if (ba->label < bb->label) {
    return -1;
  }
  if (ba->label > bb->label) {
    return 1;
  }
  return 0;
}

static int profile_func_edge_cmp(const void *a, const void *b) {
  const LangIrProfileEdge *ea = (const LangIrProfileEdge *)a;
  const LangIrProfileEdge *eb = (const LangIrProfileEdge *)b;
  if (ea->from < eb->from) {
    return -1;
  }
  if (ea->from > eb->from) {
    return 1;
  }
  if (ea->to < eb->to) {
    return -1;
  }
  if (ea->to > eb->to) {
    return 1;
  }
  return 0;
}

static int profile_call_cmp(const void *a, const void *b) {
  const LangIrProfileCall *ca = (const LangIrProfileCall *)a;
  const LangIrProfileCall *cb = (const LangIrProfileCall *)b;
  const char *na = ca->callee != NULL ? ca->callee : "";
  const char *nb = cb->callee != NULL ? cb->callee : "";
  return strcmp(na, nb);
}

static int profile_func_cmp(const void *a, const void *b) {
  const LangIrProfileFunction *fa = (const LangIrProfileFunction *)a;
  const LangIrProfileFunction *fb = (const LangIrProfileFunction *)b;
  const char *na = fa->name != NULL ? fa->name : "";
  const char *nb = fb->name != NULL ? fb->name : "";
  return strcmp(na, nb);
}

/* Merge parsed profiles by summing entry/block counts. Missing records in
 * other inputs contribute zero. The result is normalized: functions sorted by
 * name and blocks sorted by label id. Any count overflow, duplicate record in
 * one input (already rejected by the parser), or allocation failure returns 1
 * with a deterministic error message. */
int lang_ir_profile_merge(const LangIrProfile *const *inputs, size_t n_inputs,
                          LangIrProfile **out, char *err, size_t err_cap) {
  if (out != NULL) {
    *out = NULL;
  }
  if (err != NULL && err_cap > 0u) {
    err[0] = '\0';
  }
  if (inputs == NULL || n_inputs == 0u) {
    if (err != NULL && err_cap > 0u) {
      (void)snprintf(err, err_cap, "profile merge requires at least one input");
    }
    return 1;
  }
  for (size_t i = 0; i < n_inputs; i++) {
    if (inputs[i] == NULL) {
      if (err != NULL && err_cap > 0u) {
        (void)snprintf(err, err_cap, "profile merge input %zu is null", i);
      }
      return 1;
    }
  }
  LangIrProfile *res = (LangIrProfile *)calloc(1, sizeof(*res));
  if (res == NULL) {
    if (err != NULL && err_cap > 0u) {
      (void)snprintf(err, err_cap, "out of memory merging profiles");
    }
    return 1;
  }
  for (size_t i = 0; i < n_inputs; i++) {
    const LangIrProfile *src = inputs[i];
    for (size_t fi = 0; fi < src->n_funcs; fi++) {
      const LangIrProfileFunction *sf = &src->funcs[fi];
      if (sf->name == NULL || sf->name[0] == '\0') {
        if (err != NULL && err_cap > 0u) {
          (void)snprintf(err, err_cap, "profile merge input %zu has an "
                                        "unnamed function", i);
        }
        goto fail;
      }
      LangIrProfileFunction *df = profile_find_func(res, sf->name);
      if (df == NULL) {
        if (res->n_funcs == res->cap_funcs) {
          size_t nc = res->cap_funcs == 0u ? 8u : res->cap_funcs * 2u;
          LangIrProfileFunction *grown = (LangIrProfileFunction *)realloc(
              res->funcs, nc * sizeof(LangIrProfileFunction));
          if (grown == NULL) {
            if (err != NULL && err_cap > 0u) {
              (void)snprintf(err, err_cap, "out of memory merging profiles");
            }
            goto fail;
          }
          res->funcs = grown;
          res->cap_funcs = nc;
        }
        df = &res->funcs[res->n_funcs++];
        memset(df, 0, sizeof(*df));
        df->name = profile_strdup(sf->name);
        if (df->name == NULL) {
          if (err != NULL && err_cap > 0u) {
            (void)snprintf(err, err_cap, "out of memory merging profiles");
          }
          goto fail;
        }
      }
      if (sf->has_entry) {
        if (df->has_entry) {
          uint64_t sum = 0;
          if (profile_add_sat_u64(df->entry_count, sf->entry_count, &sum) !=
              0) {
            if (err != NULL && err_cap > 0u) {
              (void)snprintf(err, err_cap,
                             "profile merge counter overflow for function "
                             "'%s' entry",
                             df->name);
            }
            goto fail;
          }
          df->entry_count = sum;
        } else {
          df->has_entry = 1;
          df->entry_count = sf->entry_count;
        }
      }
      for (size_t bi = 0; bi < sf->n_blocks; bi++) {
        const LangIrProfileBlock *sb = &sf->blocks[bi];
        LangIrProfileBlock *db = profile_find_block(df, sb->label);
        if (db != NULL) {
          uint64_t sum = 0;
          if (profile_add_sat_u64(db->count, sb->count, &sum) != 0) {
            if (err != NULL && err_cap > 0u) {
              (void)snprintf(err, err_cap,
                             "profile merge counter overflow for function "
                             "'%s' block L%u",
                             df->name, (unsigned)sb->label);
            }
            goto fail;
          }
          db->count = sum;
        } else {
          if (df->n_blocks == df->cap_blocks) {
            size_t nc = df->cap_blocks == 0u ? 8u : df->cap_blocks * 2u;
            LangIrProfileBlock *grown = (LangIrProfileBlock *)realloc(
                df->blocks, nc * sizeof(LangIrProfileBlock));
            if (grown == NULL) {
              if (err != NULL && err_cap > 0u) {
                (void)snprintf(err, err_cap, "out of memory merging profiles");
              }
              goto fail;
            }
            df->blocks = grown;
            df->cap_blocks = nc;
          }
          df->blocks[df->n_blocks].label = sb->label;
          df->blocks[df->n_blocks].count = sb->count;
          df->n_blocks++;
        }
      }
      for (size_t ei = 0; ei < sf->n_edges; ei++) {
        const LangIrProfileEdge *se = &sf->edges[ei];
        LangIrProfileEdge *de = profile_find_edge(df, se->from, se->to);
        if (de != NULL) {
          uint64_t sum = 0;
          if (profile_add_sat_u64(de->count, se->count, &sum) != 0) {
            if (err != NULL && err_cap > 0u) {
              (void)snprintf(err, err_cap,
                             "profile merge counter overflow for function "
                             "'%s' edge L%u -> L%u",
                             df->name, (unsigned)se->from,
                             (unsigned)se->to);
            }
            goto fail;
          }
          de->count = sum;
        } else {
          if (df->n_edges == df->cap_edges) {
            size_t nc = df->cap_edges == 0u ? 8u : df->cap_edges * 2u;
            LangIrProfileEdge *grown = (LangIrProfileEdge *)realloc(
                df->edges, nc * sizeof(LangIrProfileEdge));
            if (grown == NULL) {
              if (err != NULL && err_cap > 0u) {
                (void)snprintf(err, err_cap, "out of memory merging profiles");
              }
              goto fail;
            }
            df->edges = grown;
            df->cap_edges = nc;
          }
          df->edges[df->n_edges].from = se->from;
          df->edges[df->n_edges].to = se->to;
          df->edges[df->n_edges].count = se->count;
          df->n_edges++;
        }
      }
      for (size_t ci = 0; ci < sf->n_calls; ci++) {
        const LangIrProfileCall *sc = &sf->calls[ci];
        if (sc->callee == NULL || sc->callee[0] == '\0') {
          if (err != NULL && err_cap > 0u) {
            (void)snprintf(err, err_cap,
                           "profile merge input %zu has an unnamed call "
                           "target",
                           i);
          }
          goto fail;
        }
        LangIrProfileCall *dc = profile_find_call(df, sc->callee);
        if (dc != NULL) {
          uint64_t sum = 0;
          if (profile_add_sat_u64(dc->count, sc->count, &sum) != 0) {
            if (err != NULL && err_cap > 0u) {
              (void)snprintf(err, err_cap,
                             "profile merge counter overflow for function "
                             "'%s' call '%s'",
                             df->name, sc->callee);
            }
            goto fail;
          }
          dc->count = sum;
        } else {
          if (df->n_calls == df->cap_calls) {
            size_t nc = df->cap_calls == 0u ? 8u : df->cap_calls * 2u;
            LangIrProfileCall *grown = (LangIrProfileCall *)realloc(
                df->calls, nc * sizeof(LangIrProfileCall));
            if (grown == NULL) {
              if (err != NULL && err_cap > 0u) {
                (void)snprintf(err, err_cap, "out of memory merging profiles");
              }
              goto fail;
            }
            df->calls = grown;
            df->cap_calls = nc;
          }
          char *callee = profile_strdup(sc->callee);
          if (callee == NULL) {
            if (err != NULL && err_cap > 0u) {
              (void)snprintf(err, err_cap, "out of memory merging profiles");
            }
            goto fail;
          }
          df->calls[df->n_calls].callee = callee;
          df->calls[df->n_calls].count = sc->count;
          df->n_calls++;
        }
      }
    }
  }
  for (size_t fi = 0; fi < res->n_funcs; fi++) {
    if (res->funcs[fi].n_blocks > 1u) {
      qsort(res->funcs[fi].blocks, res->funcs[fi].n_blocks,
            sizeof(LangIrProfileBlock), profile_func_block_cmp);
    }
    if (res->funcs[fi].n_edges > 1u) {
      qsort(res->funcs[fi].edges, res->funcs[fi].n_edges,
            sizeof(LangIrProfileEdge), profile_func_edge_cmp);
    }
    if (res->funcs[fi].n_calls > 1u) {
      qsort(res->funcs[fi].calls, res->funcs[fi].n_calls,
            sizeof(LangIrProfileCall), profile_call_cmp);
    }
  }
  if (res->n_funcs > 1u) {
    qsort(res->funcs, res->n_funcs, sizeof(LangIrProfileFunction),
          profile_func_cmp);
  }
  *out = res;
  return 0;
fail:
  lang_ir_profile_free(res);
  return 1;
}

int lang_ir_profile_merge_files(const char *const *paths, size_t n_paths,
                                LangIrProfile **out, LangIrIssueList *issues) {
  if (out != NULL) {
    *out = NULL;
  }
  if (paths == NULL || n_paths == 0u) {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "profile merge requires at least one input file");
    }
    return 1;
  }
  LangIrProfile **parsed =
      (LangIrProfile **)calloc(n_paths, sizeof(LangIrProfile *));
  if (parsed == NULL) {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "out of memory merging profiles");
    }
    return 1;
  }
  int failed = 0;
  for (size_t i = 0; i < n_paths; i++) {
    if (lang_ir_profile_parse_file(paths[i], &parsed[i], issues) != 0) {
      failed = 1;
      break;
    }
  }
  if (!failed) {
    char err[384];
    err[0] = '\0';
    LangIrProfile *merged = NULL;
    if (lang_ir_profile_merge((const LangIrProfile *const *)parsed, n_paths,
                              &merged, err, sizeof(err)) != 0) {
      if (issues != NULL) {
        (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX, "%s",
                                err[0] != '\0' ? err : "profile merge failed");
      }
      failed = 1;
    } else {
      *out = merged;
    }
  }
  for (size_t i = 0; i < n_paths; i++) {
    lang_ir_profile_free(parsed[i]);
  }
  free(parsed);
  return failed;
}

int lang_ir_profile_emit_text(const LangIrProfile *profile, FILE *out) {
  if (profile == NULL || out == NULL) {
    return -1;
  }
  if (fputs("lore-ir-profile v1\n", out) == EOF) {
    return -1;
  }
  for (size_t fi = 0; fi < profile->n_funcs; fi++) {
    const LangIrProfileFunction *f = &profile->funcs[fi];
    if (fprintf(out, "function %s\n", f->name != NULL ? f->name : "") < 0) {
      return -1;
    }
    if (f->has_entry) {
      if (fprintf(out, "entry %llu\n",
                  (unsigned long long)f->entry_count) < 0) {
        return -1;
      }
    }
    for (size_t bi = 0; bi < f->n_blocks; bi++) {
      if (fprintf(out, "block %u %llu\n",
                  (unsigned)f->blocks[bi].label,
                  (unsigned long long)f->blocks[bi].count) < 0) {
        return -1;
      }
    }
    for (size_t ei = 0; ei < f->n_edges; ei++) {
      if (fprintf(out, "edge %u %u %llu\n",
                  (unsigned)f->edges[ei].from,
                  (unsigned)f->edges[ei].to,
                  (unsigned long long)f->edges[ei].count) < 0) {
        return -1;
      }
    }
    for (size_t ci = 0; ci < f->n_calls; ci++) {
      if (fprintf(out, "call %s %llu\n",
                  f->calls[ci].callee != NULL ? f->calls[ci].callee : "",
                  (unsigned long long)f->calls[ci].count) < 0) {
        return -1;
      }
    }
    if (fputs("end\n", out) == EOF) {
      return -1;
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Runtime profile instrumentation                                        */
/* ---------------------------------------------------------------------- */

typedef enum ProfileRecKind {
  PROFILE_REC_ENTRY = 0,
  PROFILE_REC_BLOCK,
  PROFILE_REC_EDGE,
  PROFILE_REC_CALL
} ProfileRecKind;

typedef struct ProfileRec {
  char *func;
  int kind;
  uint32_t label;
  uint32_t label_to;
  char *callee;
  uint32_t global;
} ProfileRec;

typedef struct ProfileBuild {
  ProfileRec *recs;
  size_t n_recs;
  size_t cap_recs;
} ProfileBuild;

typedef struct ProfileEvent {
  size_t pos;
  int phase;
  int is_label;
  uint32_t global;
  uint32_t label;
  uint32_t line;
  uint32_t col;
  size_t seq;
} ProfileEvent;

typedef struct ProfileEventList {
  ProfileEvent *items;
  size_t count;
  size_t cap;
} ProfileEventList;

static void profile_build_free(ProfileBuild *b) {
  for (size_t i = 0; i < b->n_recs; i++) {
    free(b->recs[i].func);
    free(b->recs[i].callee);
  }
  free(b->recs);
  memset(b, 0, sizeof(*b));
}

static int profile_build_add_rec(ProfileBuild *b, const char *func,
                                 int kind, uint32_t label, uint32_t label_to,
                                 const char *callee, uint32_t global) {
  if (b->n_recs == b->cap_recs) {
    size_t nc = b->cap_recs == 0u ? 32u : b->cap_recs * 2u;
    ProfileRec *grown =
        (ProfileRec *)realloc(b->recs, nc * sizeof(ProfileRec));
    if (grown == NULL) {
      return -1;
    }
    b->recs = grown;
    b->cap_recs = nc;
  }
  ProfileRec *r = &b->recs[b->n_recs++];
  memset(r, 0, sizeof(*r));
  r->func = profile_strdup(func);
  r->kind = kind;
  r->label = label;
  r->label_to = label_to;
  r->callee = callee != NULL ? profile_strdup(callee) : NULL;
  if (r->func == NULL || (callee != NULL && r->callee == NULL)) {
    free(r->func);
    free(r->callee);
    b->n_recs--;
    return -1;
  }
  r->global = global;
  return 0;
}

static int profile_event_push(ProfileEventList *l, size_t pos, int phase,
                              int is_label, uint32_t global, uint32_t label,
                              uint32_t line, uint32_t col, size_t seq) {
  if (l->count == l->cap) {
    size_t nc = l->cap == 0u ? 32u : l->cap * 2u;
    if (nc > SIZE_MAX / sizeof(ProfileEvent)) {
      return -1;
    }
    ProfileEvent *grown =
        (ProfileEvent *)realloc(l->items, nc * sizeof(ProfileEvent));
    if (grown == NULL) {
      return -1;
    }
    l->items = grown;
    l->cap = nc;
  }
  ProfileEvent *e = &l->items[l->count++];
  e->pos = pos;
  e->phase = phase;
  e->is_label = is_label;
  e->global = global;
  e->label = label;
  e->line = line;
  e->col = col;
  e->seq = seq;
  return 0;
}

static int profile_event_cmp(const void *a, const void *b) {
  const ProfileEvent *ea = (const ProfileEvent *)a;
  const ProfileEvent *eb = (const ProfileEvent *)b;
  if (ea->pos < eb->pos) {
    return -1;
  }
  if (ea->pos > eb->pos) {
    return 1;
  }
  if (ea->phase < eb->phase) {
    return -1;
  }
  if (ea->phase > eb->phase) {
    return 1;
  }
  if (ea->seq < eb->seq) {
    return -1;
  }
  if (ea->seq > eb->seq) {
    return 1;
  }
  return 0;
}

static int profile_add_string(LangIrModule *mod, const char *data, size_t len,
                              uint32_t *out_idx) {
  for (size_t i = 0; i < mod->n_strings; i++) {
    if (mod->strings[i].len == len &&
        (len == 0u || memcmp(mod->strings[i].data, data, len) == 0)) {
      if (out_idx != NULL) {
        *out_idx = (uint32_t)i;
      }
      return 0;
    }
  }
  if (mod->n_strings == mod->cap_strings) {
    size_t nc = mod->cap_strings == 0u ? 16u : mod->cap_strings * 2u;
    LangIrString *grown = (LangIrString *)realloc(
        mod->strings, nc * sizeof(LangIrString));
    if (grown == NULL) {
      return -1;
    }
    mod->strings = grown;
    mod->cap_strings = nc;
  }
  size_t alloc = len == 0u ? 1u : len;
  unsigned char *copy = (unsigned char *)malloc(alloc);
  if (copy == NULL) {
    return -1;
  }
  if (len > 0u) {
    memcpy(copy, data, len);
  } else {
    copy[0] = 0u;
  }
  uint32_t idx = (uint32_t)mod->n_strings;
  mod->strings[mod->n_strings].data = copy;
  mod->strings[mod->n_strings].len = len;
  mod->n_strings++;
  if (out_idx != NULL) {
    *out_idx = idx;
  }
  return 0;
}

static int profile_name_exists_func(const LangIrModule *mod,
                                    const char *name) {
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (mod->funcs[i].name != NULL &&
        strcmp(mod->funcs[i].name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static int profile_name_exists_global(const LangIrModule *mod,
                                      const char *name) {
  for (size_t i = 0; i < mod->n_globals; i++) {
    if (mod->globals[i].name != NULL &&
        strcmp(mod->globals[i].name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static int profile_add_global(LangIrModule *mod, uint32_t type,
                              uint32_t *out_idx) {
  if (mod->n_globals == mod->cap_globals) {
    size_t nc = mod->cap_globals == 0u ? 16u : mod->cap_globals * 2u;
    LangIrGlobal *grown =
        (LangIrGlobal *)realloc(mod->globals, nc * sizeof(LangIrGlobal));
    if (grown == NULL) {
      return -1;
    }
    mod->globals = grown;
    mod->cap_globals = nc;
  }
  char name[96];
  size_t serial = mod->n_globals;
  for (;;) {
    (void)snprintf(name, sizeof(name), "__lang_profile_ctr_%zu", serial);
    if (!profile_name_exists_global(mod, name)) {
      break;
    }
    serial++;
  }
  char *copy = profile_strdup(name);
  if (copy == NULL) {
    return -1;
  }
  uint32_t idx = (uint32_t)mod->n_globals;
  mod->globals[mod->n_globals].name = copy;
  mod->globals[mod->n_globals].type = type;
  mod->n_globals++;
  if (out_idx != NULL) {
    *out_idx = idx;
  }
  return 0;
}

static void profile_mkinstr(LangIrInstr *in, LangIrOp op, uint32_t type,
                            uint32_t a, uint32_t b, uint64_t u64,
                            int64_t i64, uint32_t line, uint32_t col) {
  memset(in, 0, sizeof(*in));
  in->op = op;
  in->type = type;
  in->a = a;
  in->b = b;
  in->u64 = u64;
  in->i64 = i64;
  in->line = line;
  in->col = col;
}

static int profile_push_instr(LangIrInstr **arr, size_t *n, size_t *cap,
                              const LangIrInstr *in) {
  if (*n == *cap) {
    size_t nc = *cap == 0u ? 32u : *cap * 2u;
    if (nc > SIZE_MAX / sizeof(LangIrInstr)) {
      return -1;
    }
    LangIrInstr *grown =
        (LangIrInstr *)realloc(*arr, nc * sizeof(LangIrInstr));
    if (grown == NULL) {
      return -1;
    }
    *arr = grown;
    *cap = nc;
  }
  (*arr)[(*n)++] = *in;
  return 0;
}

/* Insert the counter increment for one profile record before original
 * instruction index `pos`: load count; check count < UINT64_MAX via the
 * registered R0004 contract trap; push 1; add; store. Net stack effect 0. */
static int profile_emit_increment(LangIrInstr **arr, size_t *n, size_t *cap,
                                  uint32_t global, uint32_t line,
                                  uint32_t col) {
  LangIrInstr in;
  profile_mkinstr(&in, LIR_LOAD_GLOBAL, LIR_T_U64, global,
                  LANG_IR_NO_INDEX, 0, 0, line, col);
  if (profile_push_instr(arr, n, cap, &in) != 0) {
    return -1;
  }
  profile_mkinstr(&in, LIR_PUSH_U64, LIR_T_U64, LANG_IR_NO_INDEX,
                  LANG_IR_NO_INDEX, UINT64_MAX, 0, line, col);
  if (profile_push_instr(arr, n, cap, &in) != 0) {
    return -1;
  }
  profile_mkinstr(&in, LIR_LT, LIR_T_U64, LANG_IR_NO_INDEX,
                  LANG_IR_NO_INDEX, 0, 0, line, col);
  if (profile_push_instr(arr, n, cap, &in) != 0) {
    return -1;
  }
  profile_mkinstr(&in, LIR_CALL_BUILTIN, LIR_T_VOID, LIR_B_CONTRACT, 1u, 0,
                  0, line, col);
  if (profile_push_instr(arr, n, cap, &in) != 0) {
    return -1;
  }
  profile_mkinstr(&in, LIR_PUSH_U64, LIR_T_U64, LANG_IR_NO_INDEX,
                  LANG_IR_NO_INDEX, 1, 0, line, col);
  if (profile_push_instr(arr, n, cap, &in) != 0) {
    return -1;
  }
  profile_mkinstr(&in, LIR_LOAD_GLOBAL, LIR_T_U64, global,
                  LANG_IR_NO_INDEX, 0, 0, line, col);
  if (profile_push_instr(arr, n, cap, &in) != 0) {
    return -1;
  }
  profile_mkinstr(&in, LIR_ADD, LIR_T_U64, LANG_IR_NO_INDEX,
                  LANG_IR_NO_INDEX, 0, 0, line, col);
  if (profile_push_instr(arr, n, cap, &in) != 0) {
    return -1;
  }
  profile_mkinstr(&in, LIR_STORE_GLOBAL, LIR_T_U64, global,
                  LANG_IR_NO_INDEX, 0, 0, line, col);
  return profile_push_instr(arr, n, cap, &in);
}

typedef struct ProfileRawBlock {
  size_t start;
  size_t end;
  int has_label;
  uint32_t label;
  int transparent;
  uint32_t transparent_target;
} ProfileRawBlock;

typedef struct ProfileTramp {
  uint32_t label;
  uint32_t global;
  uint32_t target;
  uint32_t line;
  uint32_t col;
} ProfileTramp;

typedef struct ProfileCallSlot {
  char *callee;
  uint32_t global;
} ProfileCallSlot;

static int profile_emit_event(LangIrInstr **out, size_t *out_n,
                              size_t *out_cap, const ProfileEvent *ev) {
  if (ev->is_label) {
    LangIrInstr lab;
    profile_mkinstr(&lab, LIR_LABEL, LANG_IR_NO_INDEX, ev->label,
                    LANG_IR_NO_INDEX, 0, 0, ev->line, ev->col);
    return profile_push_instr(out, out_n, out_cap, &lab);
  }
  return profile_emit_increment(out, out_n, out_cap, ev->global, ev->line,
                                ev->col);
}

static int profile_instrument_function(LangIrModule *mod, size_t fi,
                                       ProfileBuild *b) {
  LangIrFunction *fn = &mod->funcs[fi];
  if (fn->is_extern || fn->n_instrs == 0u || fn->name == NULL) {
    return 0;
  }
  size_t n = fn->n_instrs;
  size_t *starts = (size_t *)malloc((n + 1u) * sizeof(size_t));
  if (starts == NULL) {
    return -1;
  }
  size_t ns = 0u;
  starts[ns++] = 0u;
  for (size_t i = 0u; i < n; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op == LIR_LABEL && i > 0u && starts[ns - 1u] != i) {
      starts[ns++] = i;
    }
    int term = in->op == LIR_JMP || in->op == LIR_JZ ||
               in->op == LIR_JNZ || in->op == LIR_RET;
    if (term && i + 1u < n && starts[ns - 1u] != i + 1u) {
      starts[ns++] = i + 1u;
    }
  }
  ProfileRawBlock *raw =
      (ProfileRawBlock *)calloc(ns, sizeof(ProfileRawBlock));
  if (raw == NULL) {
    free(starts);
    return -1;
  }
  for (size_t r = 0u; r < ns; r++) {
    raw[r].start = starts[r];
    raw[r].end = r + 1u < ns ? starts[r + 1u] : n;
    if (raw[r].start < raw[r].end &&
        fn->instrs[raw[r].start].op == LIR_LABEL) {
      raw[r].has_label = 1;
      raw[r].label = fn->instrs[raw[r].start].a;
    }
  }
  free(starts);
  /* Mirror layout transparent fallthrough folding so fresh block keys match
   * the guided layout pass exactly. */
  for (size_t r = 1u; r < ns; r++) {
    ProfileRawBlock *pr = &raw[r - 1u];
    ProfileRawBlock *br = &raw[r];
    if (pr->transparent || br->has_label || br->end != br->start + 1u ||
        fn->instrs[br->start].op != LIR_JMP) {
      continue;
    }
    const LangIrInstr *last = &fn->instrs[pr->end - 1u];
    if (last->op != LIR_JZ && last->op != LIR_JNZ) {
      continue;
    }
    br->transparent = 1;
    br->transparent_target = fn->instrs[br->start].a;
  }
  uint32_t next_label = fn->n_labels;
  for (size_t r = 0u; r < ns; r++) {
    if (!raw[r].transparent && !raw[r].has_label) {
      raw[r].label = next_label++;
    }
  }
  ProfileEventList ev;
  memset(&ev, 0, sizeof(ev));
  ProfileTramp *tramps = NULL;
  size_t n_tramps = 0u, cap_tramps = 0u;
  ProfileCallSlot *calls = NULL;
  size_t n_calls = 0u, cap_calls = 0u;
  uint32_t *retarget = (uint32_t *)malloc((n == 0u ? 1u : n) *
                                          sizeof(uint32_t));
  size_t seq = 0u;
  int failed = 0;
  if (retarget == NULL) {
    failed = 1;
  }
  if (!failed) {
    for (size_t i = 0u; i < n; i++) {
      retarget[i] = LANG_IR_NO_INDEX;
    }
  }
  for (size_t r = 0u; r < ns && !failed; r++) {
    if (raw[r].transparent) {
      continue;
    }
    size_t s = raw[r].start;
    uint32_t line = fn->instrs[s].line;
    uint32_t col = fn->instrs[s].col;
    uint32_t label = raw[r].label;
    if (!raw[r].has_label) {
      if (profile_event_push(&ev, s, 1, 1, 0u, label, line, col, seq++) != 0) {
        failed = 1;
        break;
      }
    }
    if (r == 0u || raw[r].has_label) {
      uint32_t global = 0u;
      if (profile_add_global(mod, LIR_T_U64, &global) != 0 ||
          profile_build_add_rec(b, fn->name,
                                r == 0u ? PROFILE_REC_ENTRY
                                        : PROFILE_REC_BLOCK,
                                raw[r].has_label ? label : 0u, 0u, NULL,
                                global) != 0 ||
          profile_event_push(&ev, s, 2, 0, global, 0u, line, col, seq++) !=
              0) {
        failed = 1;
        break;
      }
    }
    size_t last_idx = raw[r].end - 1u;
    const LangIrInstr *last = &fn->instrs[last_idx];
    if (last->op == LIR_JZ || last->op == LIR_JNZ) {
      uint32_t target_label = last->a;
      uint32_t fall_label = LANG_IR_NO_INDEX;
      size_t nr = r + 1u;
      if (nr < ns) {
        if (raw[nr].transparent) {
          fall_label = raw[nr].transparent_target;
        } else {
          fall_label = raw[nr].label;
        }
      }
      if (fall_label != LANG_IR_NO_INDEX && fall_label != target_label) {
        uint32_t g_target = 0u, g_fall = 0u;
        if (profile_add_global(mod, LIR_T_U64, &g_target) != 0 ||
            profile_add_global(mod, LIR_T_U64, &g_fall) != 0 ||
            profile_build_add_rec(b, fn->name, PROFILE_REC_EDGE, label,
                                  target_label, NULL, g_target) != 0 ||
            profile_build_add_rec(b, fn->name, PROFILE_REC_EDGE, label,
                                  fall_label, NULL, g_fall) != 0 ||
            profile_event_push(&ev, last_idx + 1u, 0, 0, g_fall, 0u,
                               last->line, last->col, seq++) != 0) {
          failed = 1;
          break;
        }
        uint32_t tramp_label = next_label++;
        retarget[last_idx] = tramp_label;
        if (n_tramps == cap_tramps) {
          size_t nc = cap_tramps == 0u ? 8u : cap_tramps * 2u;
          ProfileTramp *grown = (ProfileTramp *)realloc(
              tramps, nc * sizeof(ProfileTramp));
          if (grown == NULL) {
            failed = 1;
            break;
          }
          tramps = grown;
          cap_tramps = nc;
        }
        tramps[n_tramps].label = tramp_label;
        tramps[n_tramps].global = g_target;
        tramps[n_tramps].target = target_label;
        tramps[n_tramps].line = last->line;
        tramps[n_tramps].col = last->col;
        n_tramps++;
      }
    }
  }
  /* Direct call-site counters, one global per (caller, callee) pair. */
  for (size_t i = 0u; i < n && !failed; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op != LIR_CALL) {
      continue;
    }
    if (in->a >= mod->n_funcs || mod->funcs[in->a].name == NULL) {
      failed = 1;
      break;
    }
    const char *callee = mod->funcs[in->a].name;
    uint32_t global = 0u;
    int found = 0;
    for (size_t ci = 0u; ci < n_calls; ci++) {
      if (strcmp(calls[ci].callee, callee) == 0) {
        global = calls[ci].global;
        found = 1;
        break;
      }
    }
    if (!found) {
      if (profile_add_global(mod, LIR_T_U64, &global) != 0 ||
          profile_build_add_rec(b, fn->name, PROFILE_REC_CALL, 0u, 0u,
                                callee, global) != 0) {
        failed = 1;
        break;
      }
      if (n_calls == cap_calls) {
        size_t nc = cap_calls == 0u ? 8u : cap_calls * 2u;
        ProfileCallSlot *grown =
            (ProfileCallSlot *)realloc(calls, nc * sizeof(ProfileCallSlot));
        if (grown == NULL) {
          failed = 1;
          break;
        }
        calls = grown;
        cap_calls = nc;
      }
      calls[n_calls].callee = profile_strdup(callee);
      if (calls[n_calls].callee == NULL) {
        failed = 1;
        break;
      }
      calls[n_calls].global = global;
      n_calls++;
    }
    if (profile_event_push(&ev, i, 3, 0, global, 0u, in->line, in->col,
                           seq++) != 0) {
      failed = 1;
      break;
    }
  }
  LangIrInstr *out = NULL;
  size_t out_n = 0u, out_cap = 0u;
  if (!failed && ev.count > 1u) {
    qsort(ev.items, ev.count, sizeof(ProfileEvent), profile_event_cmp);
  }
  size_t ei = 0u;
  for (size_t i = 0u; i <= n && !failed; i++) {
    while (ei < ev.count && ev.items[ei].pos == i &&
           ev.items[ei].phase < 2 && !failed) {
      if (profile_emit_event(&out, &out_n, &out_cap, &ev.items[ei]) != 0) {
        failed = 1;
      }
      ei++;
    }
    int orig_is_label =
        (i < n && fn->instrs[i].op == LIR_LABEL);
    if (i < n && orig_is_label) {
      if (profile_push_instr(&out, &out_n, &out_cap, &fn->instrs[i]) != 0) {
        failed = 1;
        break;
      }
      while (ei < ev.count && ev.items[ei].pos == i &&
             (ev.items[ei].phase == 2 || ev.items[ei].phase == 3) &&
             !failed) {
        if (profile_emit_event(&out, &out_n, &out_cap, &ev.items[ei]) != 0) {
          failed = 1;
        }
        ei++;
      }
      continue;
    }
    while (ei < ev.count && ev.items[ei].pos == i &&
           (ev.items[ei].phase == 2 || ev.items[ei].phase == 3) && !failed) {
      if (profile_emit_event(&out, &out_n, &out_cap, &ev.items[ei]) != 0) {
        failed = 1;
      }
      ei++;
    }
    if (!failed && i < n) {
      LangIrInstr copy = fn->instrs[i];
      if (retarget[i] != LANG_IR_NO_INDEX) {
        if (copy.op != LIR_JZ && copy.op != LIR_JNZ) {
          failed = 1;
          break;
        }
        copy.a = retarget[i];
      }
      if (profile_push_instr(&out, &out_n, &out_cap, &copy) != 0) {
        failed = 1;
      }
    }
  }
  if (!failed && ei != ev.count) {
    failed = 1;
  }
  for (size_t ti = 0u; ti < n_tramps && !failed; ti++) {
    LangIrInstr lab, jmp;
    profile_mkinstr(&lab, LIR_LABEL, LANG_IR_NO_INDEX, tramps[ti].label,
                    LANG_IR_NO_INDEX, 0, 0, tramps[ti].line, tramps[ti].col);
    if (profile_push_instr(&out, &out_n, &out_cap, &lab) != 0 ||
        profile_emit_increment(&out, &out_n, &out_cap, tramps[ti].global,
                               tramps[ti].line, tramps[ti].col) != 0) {
      failed = 1;
      break;
    }
    profile_mkinstr(&jmp, LIR_JMP, LANG_IR_NO_INDEX, tramps[ti].target,
                    LANG_IR_NO_INDEX, 0, 0, tramps[ti].line, tramps[ti].col);
    if (profile_push_instr(&out, &out_n, &out_cap, &jmp) != 0) {
      failed = 1;
      break;
    }
  }
  for (size_t ci = 0u; ci < n_calls; ci++) {
    free(calls[ci].callee);
  }
  free(calls);
  free(tramps);
  free(retarget);
  free(ev.items);
  free(raw);
  if (failed) {
    free(out);
    return -1;
  }
  free(fn->instrs);
  fn->instrs = out;
  fn->n_instrs = out_n;
  fn->n_labels = next_label;
  return 0;
}

static int profile_append_helper(LangIrModule *mod, uint32_t *out_idx,
                                 uint32_t str_zero, uint32_t str_empty,
                                 uint32_t str_digit[10]) {
  char name[64];
  size_t serial = 0u;
  for (;;) {
    (void)snprintf(name, sizeof(name), "__lang_profile_u64_str");
    if (serial > 0u) {
      (void)snprintf(name, sizeof(name), "__lang_profile_u64_str_%zu",
                     serial);
    }
    if (!profile_name_exists_func(mod, name)) {
      break;
    }
    serial++;
  }
  if (mod->n_funcs == mod->cap_funcs) {
    size_t nc = mod->cap_funcs == 0u ? 16u : mod->cap_funcs * 2u;
    LangIrFunction *grown =
        (LangIrFunction *)realloc(mod->funcs, nc * sizeof(LangIrFunction));
    if (grown == NULL) {
      return -1;
    }
    mod->funcs = grown;
    mod->cap_funcs = nc;
  }
  uint32_t idx = (uint32_t)mod->n_funcs;
  LangIrFunction *fn = &mod->funcs[mod->n_funcs++];
  memset(fn, 0, sizeof(*fn));
  fn->name = profile_strdup(name);
  fn->ret_type = LIR_T_STR;
  fn->param_types = (uint32_t *)malloc(sizeof(uint32_t));
  fn->locals = (LangIrLocal *)calloc(4u, sizeof(LangIrLocal));
  if (fn->name == NULL || fn->param_types == NULL || fn->locals == NULL) {
    return -1;
  }
  fn->n_params = 1u;
  fn->param_types[0] = LIR_T_U64;
  fn->n_locals = 4u;
  fn->locals[0].name = profile_strdup("x");
  fn->locals[0].type = LIR_T_U64;
  fn->locals[1].name = profile_strdup("buf");
  fn->locals[1].type = LIR_T_STR;
  fn->locals[2].name = profile_strdup("ch");
  fn->locals[2].type = LIR_T_STR;
  fn->locals[3].name = profile_strdup("d");
  fn->locals[3].type = LIR_T_U64;
  for (size_t i = 0; i < 4u; i++) {
    if (fn->locals[i].name == NULL) {
      return -1;
    }
  }
  /* Labels: 0 = loop, 1 = done, 2..10 = digit skip targets. */
  fn->n_labels = 11u;
  LangIrInstr *instrs = NULL;
  size_t n = 0u;
  size_t cap = 0u;
  LangIrInstr in;
  int ok = 1;
#define PROF_EMIT(op, ty, a, b, u64, i64)                                    \
  do {                                                                       \
    profile_mkinstr(&in, (op), (ty), (a), (b), (u64), (i64), 0u, 0u);        \
    if (profile_push_instr(&instrs, &n, &cap, &in) != 0) {                   \
      ok = 0;                                                                \
    }                                                                        \
  } while (0)
  /* buf = "0"; if x == 0 return buf; buf = ""; */
  PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, str_zero, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_STORE_LOCAL, LIR_T_STR, 1u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_U64, 0u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_PUSH_U64, LIR_T_U64, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0,
            0);
  PROF_EMIT(LIR_EQ, LIR_T_U64, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_JNZ, LIR_T_BOOL, 1u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, str_empty, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_STORE_LOCAL, LIR_T_STR, 1u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_LABEL, LANG_IR_NO_INDEX, 0u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_U64, 0u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_PUSH_U64, LIR_T_U64, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0,
            0);
  PROF_EMIT(LIR_EQ, LIR_T_U64, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_JNZ, LIR_T_BOOL, 1u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_U64, 0u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_PUSH_U64, LIR_T_U64, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 10,
            0);
  PROF_EMIT(LIR_MOD, LIR_T_U64, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_STORE_LOCAL, LIR_T_U64, 3u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, str_digit[0], LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_STORE_LOCAL, LIR_T_STR, 2u, LANG_IR_NO_INDEX, 0, 0);
  for (uint32_t d = 1u; d <= 9u && ok; d++) {
    PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_U64, 3u, LANG_IR_NO_INDEX, 0, 0);
    PROF_EMIT(LIR_PUSH_U64, LIR_T_U64, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, d,
              0);
    PROF_EMIT(LIR_EQ, LIR_T_U64, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0, 0);
    PROF_EMIT(LIR_JZ, LIR_T_BOOL, 1u + d, LANG_IR_NO_INDEX, 0, 0);
    PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, str_digit[d], LANG_IR_NO_INDEX, 0, 0);
    PROF_EMIT(LIR_STORE_LOCAL, LIR_T_STR, 2u, LANG_IR_NO_INDEX, 0, 0);
    PROF_EMIT(LIR_LABEL, LANG_IR_NO_INDEX, 1u + d, LANG_IR_NO_INDEX, 0, 0);
  }
  /* buf = concat(ch, buf); x = x / 10; loop. */
  PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_STR, 2u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_STR, 1u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_CALL_BUILTIN, LIR_T_STR, LIR_B_STR_CONCAT, 2u, 0, 0);
  PROF_EMIT(LIR_STORE_LOCAL, LIR_T_STR, 1u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_U64, 0u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_PUSH_U64, LIR_T_U64, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 10,
            0);
  PROF_EMIT(LIR_DIV, LIR_T_U64, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_STORE_LOCAL, LIR_T_U64, 0u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_JMP, LANG_IR_NO_INDEX, 0u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_LABEL, LANG_IR_NO_INDEX, 1u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_STR, 1u, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_RET, LIR_T_STR, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0, 0);
#undef PROF_EMIT
  if (!ok) {
    free(instrs);
    return -1;
  }
  fn->instrs = instrs;
  fn->n_instrs = n;
  if (out_idx != NULL) {
    *out_idx = idx;
  }
  return 0;
}

static int profile_append_wrapper(LangIrModule *mod, uint32_t main_idx,
                                  uint32_t helper_idx, const ProfileBuild *b,
                                  uint32_t path_idx, uint32_t header_idx,
                                  uint32_t newline_idx) {
  LangIrFunction *orig = &mod->funcs[main_idx];
  uint32_t ret_type = orig->ret_type;
  size_t orig_params = orig->n_params;
  uint32_t *orig_param_types = NULL;
  if (orig_params > 0u) {
    orig_param_types =
        (uint32_t *)malloc(orig_params * sizeof(uint32_t));
    if (orig_param_types == NULL) {
      return -1;
    }
    memcpy(orig_param_types, orig->param_types,
           orig_params * sizeof(uint32_t));
  }
  char orig_name[96];
  size_t serial = 0u;
  for (;;) {
    if (serial == 0u) {
      (void)snprintf(orig_name, sizeof(orig_name),
                     "__lang_profile_orig_main");
    } else {
      (void)snprintf(orig_name, sizeof(orig_name),
                     "__lang_profile_orig_main_%zu", serial);
    }
    if (!profile_name_exists_func(mod, orig_name)) {
      break;
    }
    serial++;
  }
  char *renamed = profile_strdup(orig_name);
  if (renamed == NULL) {
    free(orig_param_types);
    return -1;
  }
  free(orig->name);
  orig->name = renamed;

  if (mod->n_funcs == mod->cap_funcs) {
    size_t nc = mod->cap_funcs == 0u ? 16u : mod->cap_funcs * 2u;
    LangIrFunction *grown =
        (LangIrFunction *)realloc(mod->funcs, nc * sizeof(LangIrFunction));
    if (grown == NULL) {
      free(orig_param_types);
      return -1;
    }
    mod->funcs = grown;
    mod->cap_funcs = nc;
  }
  LangIrFunction *w = &mod->funcs[mod->n_funcs++];
  memset(w, 0, sizeof(*w));
  w->name = profile_strdup("main");
  if (w->name == NULL) {
    free(orig_param_types);
    return -1;
  }
  w->ret_type = ret_type;
  w->n_params = orig_params;
  if (orig_params > 0u) {
    w->param_types = orig_param_types;
  } else {
    free(orig_param_types);
  }
  size_t n_locals = orig_params + (ret_type != LIR_T_VOID ? 1u : 0u) + 2u;
  w->locals = (LangIrLocal *)calloc(n_locals, sizeof(LangIrLocal));
  if (w->locals == NULL) {
    return -1;
  }
  for (size_t i = 0; i < orig_params; i++) {
    char lname[32];
    (void)snprintf(lname, sizeof(lname), "p%zu", i);
    w->locals[i].name = profile_strdup(lname);
    w->locals[i].type = w->param_types[i];
    if (w->locals[i].name == NULL) {
      return -1;
    }
  }
  size_t li = orig_params;
  size_t res_local = 0u;
  if (ret_type != LIR_T_VOID) {
    res_local = li;
    w->locals[li].name = profile_strdup("__prof_res");
    w->locals[li].type = ret_type;
    if (w->locals[li].name == NULL) {
      return -1;
    }
    li++;
  }
  size_t acc_local = li++;
  w->locals[acc_local].name = profile_strdup("__prof_acc");
  w->locals[acc_local].type = LIR_T_STR;
  size_t wr_local = li++;
  w->locals[wr_local].name = profile_strdup("__prof_wr");
  w->locals[wr_local].type = LIR_T_I32;
  if (w->locals[acc_local].name == NULL || w->locals[wr_local].name == NULL) {
    return -1;
  }
  w->n_locals = n_locals;

  LangIrInstr *instrs = NULL;
  size_t n = 0u;
  size_t cap = 0u;
  LangIrInstr in;
  int ok = 1;
#define PROF_EMIT(op, ty, a, b, u64, i64)                                    \
  do {                                                                       \
    profile_mkinstr(&in, (op), (ty), (a), (b), (u64), (i64), 0u, 0u);        \
    if (profile_push_instr(&instrs, &n, &cap, &in) != 0) {                   \
      ok = 0;                                                                \
    }                                                                        \
  } while (0)
  /* Remove any stale profile file before entering original main so a
   * trapping/normal-early-exit run cannot leave an old profile behind. */
  PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, path_idx, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_CALL_BUILTIN, LIR_T_I32, LIR_B_OS_FILE_REMOVE, 1u, 0, 0);
  PROF_EMIT(LIR_POP, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0,
            0);
  for (size_t i = 0; i < orig_params && ok; i++) {
    PROF_EMIT(LIR_LOAD_LOCAL, w->param_types[i], (uint32_t)i,
              LANG_IR_NO_INDEX, 0, 0);
  }
  PROF_EMIT(LIR_CALL, ret_type, main_idx, (uint32_t)orig_params, 0, 0);
  if (ret_type != LIR_T_VOID) {
    PROF_EMIT(LIR_STORE_LOCAL, ret_type, (uint32_t)res_local,
              LANG_IR_NO_INDEX, 0, 0);
  }
  PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, header_idx, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_STORE_LOCAL, LIR_T_STR, (uint32_t)acc_local,
            LANG_IR_NO_INDEX, 0, 0);
  /* Group profile records by their original function order. */
  size_t ri = 0u;
  while (ri < b->n_recs && ok) {
    const char *fname = b->recs[ri].func;
    size_t rj = ri;
    while (rj < b->n_recs &&
           strcmp(b->recs[rj].func, fname) == 0) {
      rj++;
    }
    size_t flen = strlen(fname);
    char *ftext = (char *)malloc(flen + 16u);
    if (ftext == NULL) {
      ok = 0;
      break;
    }
    int fn_written = snprintf(ftext, flen + 16u, "function %s\n", fname);
    if (fn_written < 0) {
      free(ftext);
      ok = 0;
      break;
    }
    uint32_t fstr = 0u;
    if (profile_add_string(mod, ftext, (size_t)fn_written, &fstr) != 0) {
      free(ftext);
      ok = 0;
      break;
    }
    free(ftext);
    PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_STR, (uint32_t)acc_local,
              LANG_IR_NO_INDEX, 0, 0);
    PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, fstr, LANG_IR_NO_INDEX, 0, 0);
    PROF_EMIT(LIR_CALL_BUILTIN, LIR_T_STR, LIR_B_STR_CONCAT, 2u, 0, 0);
    PROF_EMIT(LIR_STORE_LOCAL, LIR_T_STR, (uint32_t)acc_local,
              LANG_IR_NO_INDEX, 0, 0);
    for (size_t k = ri; k < rj && ok; k++) {
      const ProfileRec *rec = &b->recs[k];
      size_t pcap = 96u;
      if (rec->kind == PROFILE_REC_CALL && rec->callee != NULL) {
        pcap += strlen(rec->callee);
      }
      char *pbuf = (char *)malloc(pcap);
      if (pbuf == NULL) {
        ok = 0;
        break;
      }
      int plen;
      if (rec->kind == PROFILE_REC_ENTRY) {
        plen = snprintf(pbuf, pcap, "entry ");
      } else if (rec->kind == PROFILE_REC_BLOCK) {
        plen = snprintf(pbuf, pcap, "block %u ",
                        (unsigned)rec->label);
      } else if (rec->kind == PROFILE_REC_EDGE) {
        plen = snprintf(pbuf, pcap, "edge %u %u ",
                        (unsigned)rec->label, (unsigned)rec->label_to);
      } else {
        plen = snprintf(pbuf, pcap, "call %s ",
                        rec->callee != NULL ? rec->callee : "");
      }
      if (plen < 0 || (size_t)plen >= pcap) {
        free(pbuf);
        ok = 0;
        break;
      }
      uint32_t pstr = 0u;
      if (profile_add_string(mod, pbuf, (size_t)plen, &pstr) != 0) {
        free(pbuf);
        ok = 0;
        break;
      }
      free(pbuf);
      /* acc = concat(concat(concat(acc, prefix), decimal(count)), "\n") */
      PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_STR, (uint32_t)acc_local,
                LANG_IR_NO_INDEX, 0, 0);
      PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, pstr, LANG_IR_NO_INDEX, 0, 0);
      PROF_EMIT(LIR_LOAD_GLOBAL, LIR_T_U64, b->recs[k].global,
                LANG_IR_NO_INDEX, 0, 0);
      PROF_EMIT(LIR_CALL, LIR_T_STR, helper_idx, 1u, 0, 0);
      PROF_EMIT(LIR_CALL_BUILTIN, LIR_T_STR, LIR_B_STR_CONCAT, 2u, 0, 0);
      PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, newline_idx, LANG_IR_NO_INDEX, 0, 0);
      PROF_EMIT(LIR_CALL_BUILTIN, LIR_T_STR, LIR_B_STR_CONCAT, 2u, 0, 0);
      PROF_EMIT(LIR_CALL_BUILTIN, LIR_T_STR, LIR_B_STR_CONCAT, 2u, 0, 0);
      PROF_EMIT(LIR_STORE_LOCAL, LIR_T_STR, (uint32_t)acc_local,
                LANG_IR_NO_INDEX, 0, 0);
    }
    if (ok) {
      uint32_t endstr = 0u;
      if (profile_add_string(mod, "end\n", 4u, &endstr) != 0) {
        ok = 0;
      } else {
        PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_STR, (uint32_t)acc_local,
                  LANG_IR_NO_INDEX, 0, 0);
        PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, endstr, LANG_IR_NO_INDEX, 0, 0);
        PROF_EMIT(LIR_CALL_BUILTIN, LIR_T_STR, LIR_B_STR_CONCAT, 2u, 0, 0);
        PROF_EMIT(LIR_STORE_LOCAL, LIR_T_STR, (uint32_t)acc_local,
                  LANG_IR_NO_INDEX, 0, 0);
      }
    }
    ri = rj;
  }
  /* write(path, acc); fail loudly via R0004 if write returns negative. */
  PROF_EMIT(LIR_PUSH_STR, LIR_T_STR, path_idx, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_STR, (uint32_t)acc_local,
            LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_CALL_BUILTIN, LIR_T_I32, LIR_B_OS_FILE_WRITE, 2u, 0, 0);
  PROF_EMIT(LIR_STORE_LOCAL, LIR_T_I32, (uint32_t)wr_local,
            LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_LOAD_LOCAL, LIR_T_I32, (uint32_t)wr_local,
            LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_PUSH_I32, LIR_T_I32, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0,
            0);
  PROF_EMIT(LIR_LT, LIR_T_I32, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_NOT, LIR_T_BOOL, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0, 0);
  PROF_EMIT(LIR_CALL_BUILTIN, LIR_T_VOID, LIR_B_CONTRACT, 1u, 0, 0);
  if (ret_type != LIR_T_VOID) {
    PROF_EMIT(LIR_LOAD_LOCAL, ret_type, (uint32_t)res_local,
              LANG_IR_NO_INDEX, 0, 0);
  }
  PROF_EMIT(LIR_RET, ret_type, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, 0, 0);
#undef PROF_EMIT
  if (!ok) {
    free(instrs);
    return -1;
  }
  w->instrs = instrs;
  w->n_instrs = n;
  return 0;
}

int lang_ir_instrument_profile(LangIrModule *mod, const char *out_path,
                               LangIrIssueList *issues) {
  if (mod == NULL || out_path == NULL || out_path[0] == '\0') {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "profile output path is missing or empty");
    }
    return 1;
  }
  if (strlen(out_path) > 4096u) {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "profile output path exceeds 4096 bytes");
    }
    return 1;
  }
  if (mod->n_types <= LIR_T_STR) {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "IR module is missing primitive types for "
                              "profile instrumentation");
    }
    return 1;
  }
  uint32_t main_idx = LANG_IR_NO_INDEX;
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (!mod->funcs[i].is_extern && mod->funcs[i].name != NULL &&
        strcmp(mod->funcs[i].name, "main") == 0) {
      if (main_idx != LANG_IR_NO_INDEX) {
        if (issues != NULL) {
          (void)lang_ir_issue_add(issues, "E0372", "main", SIZE_MAX,
                                  "profile instrumentation found duplicate "
                                  "main functions");
        }
        return 1;
      }
      main_idx = (uint32_t)i;
    }
  }
  if (main_idx == LANG_IR_NO_INDEX) {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                              "profile instrumentation requires a main "
                              "function");
    }
    return 1;
  }
  ProfileBuild b;
  memset(&b, 0, sizeof(b));
  size_t orig_n = mod->n_funcs;
  for (size_t fi = 0; fi < orig_n; fi++) {
    if (profile_instrument_function(mod, fi, &b) != 0) {
      profile_build_free(&b);
      if (issues != NULL) {
        (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                                "out of memory instrumenting IR profile");
      }
      return 1;
    }
  }
  uint32_t header = 0u, newline = 0u, path = 0u, empty = 0u, zero = 0u;
  uint32_t digits[10];
  int strs_ok = profile_add_string(mod, "lore-ir-profile v1\n", 19u,
                                   &header) == 0 &&
                profile_add_string(mod, "\n", 1u, &newline) == 0 &&
                profile_add_string(mod, out_path, strlen(out_path), &path) ==
                    0 &&
                profile_add_string(mod, "", 0u, &empty) == 0 &&
                profile_add_string(mod, "0", 1u, &zero) == 0;
  static const char *const digit_text[10] = {"0", "1", "2", "3", "4",
                                             "5", "6", "7", "8", "9"};
  for (size_t d = 0; d < 10u && strs_ok; d++) {
    strs_ok = profile_add_string(mod, digit_text[d], 1u, &digits[d]) == 0;
  }
  uint32_t helper_idx = 0u;
  if (strs_ok) {
    strs_ok = profile_append_helper(mod, &helper_idx, zero, empty, digits) ==
              0;
  }
  if (!strs_ok ||
      profile_append_wrapper(mod, main_idx, helper_idx, &b, path, header,
                             newline) != 0) {
    profile_build_free(&b);
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "out of memory instrumenting IR profile");
    }
    return 1;
  }
  profile_build_free(&b);
  return 0;
}
