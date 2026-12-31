/* Incremental multi-file driver for the Lang compiler scaffold.
 *
 * Pipeline:
 *   1. resolve input (single file / package manifest / directory of files)
 *   2. discover the module graph from roots + `import path;` declarations
 *   3. check modules in topological order (parse/lex only on cache misses,
 *      semantic check in dependency order)
 *   4. cache per-file results content-addressed in the store + a small
 *      content->result index so unchanged files are never re-parsed.
 */
#include "driver/driver.h"

#include "check/ownership.h"
#include "frontend/frontend.h"
#include "frontend/loader.h"
#include "store/sha256.h"
#include "store/store.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define DRIVER_REC_VERSION 3u
#define DRIVER_IDX_VERSION 1u
#define DRIVER_CACHE_KIND 2u
#define DRIVER_STORE_SUBDIR ".lang/store"
#define DRIVER_IDX_NAME "driver.idx"

/* ---- small utilities -------------------------------------------------- */

typedef struct StrList {
  char **items;
  size_t n;
  size_t cap;
} StrList;

static void strlist_free(StrList *l) {
  if (l == NULL) {
    return;
  }
  for (size_t i = 0; i < l->n; i++) {
    free(l->items[i]);
  }
  free(l->items);
  l->items = NULL;
  l->n = 0;
  l->cap = 0;
}

static int strlist_push(StrList *l, char *s) {
  if (l->n == l->cap) {
    size_t ncap = l->cap == 0 ? 8u : l->cap * 2u;
    char **ni = (char **)realloc(l->items, ncap * sizeof(char *));
    if (ni == NULL) {
      return 0;
    }
    l->items = ni;
    l->cap = ncap;
  }
  l->items[l->n++] = s;
  return 1;
}

static int cmp_str_ptr(const void *a, const void *b) {
  const char *sa = *(const char *const *)a;
  const char *sb = *(const char *const *)b;
  return strcmp(sa, sb);
}

static void strlist_sort(StrList *l) {
  if (l->n > 1) {
    qsort(l->items, l->n, sizeof(char *), cmp_str_ptr);
  }
}

static char *xstrdup(const char *s) {
  size_t n = strlen(s);
  char *p = (char *)malloc(n + 1u);
  if (p != NULL) {
    memcpy(p, s, n + 1u);
  }
  return p;
}

static char *path_join(const char *a, const char *b) {
  if (a == NULL) {
    a = "";
  }
  if (b == NULL) {
    b = "";
  }
  size_t na = strlen(a);
  size_t nb = strlen(b);
  int need_slash = na > 0 && a[na - 1] != '/';
  char *out = (char *)malloc(na + (size_t)need_slash + nb + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, a, na);
  size_t pos = na;
  if (need_slash) {
    out[pos++] = '/';
  }
  memcpy(out + pos, b, nb);
  out[pos + nb] = '\0';
  return out;
}

static int is_dir_path(const char *p) {
  struct stat st;
  return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static int is_file_path(const char *p) {
  struct stat st;
  return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int has_suffix(const char *s, const char *suf) {
  size_t ns = strlen(s);
  size_t nf = strlen(suf);
  return ns >= nf && strcmp(s + ns - nf, suf) == 0;
}

static char *canonical_or_dup(const char *p) {
  char *rp = realpath(p, NULL);
  if (rp != NULL) {
    return rp;
  }
  return xstrdup(p);
}

static char *dirname_dup(const char *p) {
  const char *slash = strrchr(p, '/');
  if (slash == NULL) {
    return xstrdup(".");
  }
  if (slash == p) {
    return xstrdup("/");
  }
  size_t n = (size_t)(slash - p);
  char *out = (char *)malloc(n + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, p, n);
  out[n] = '\0';
  return out;
}

static int mkdir_p(const char *path) {
  char *tmp = xstrdup(path);
  if (tmp == NULL) {
    return -1;
  }
  size_t n = strlen(tmp);
  if (n == 0) {
    free(tmp);
    return -1;
  }
  if (n > 1 && tmp[n - 1] == '/') {
    tmp[n - 1] = '\0';
  }
  for (char *p = tmp + 1; *p != '\0'; p++) {
    if (*p == '/') {
      *p = '\0';
      if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        free(tmp);
        return -1;
      }
      *p = '/';
    }
  }
  if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
    free(tmp);
    return -1;
  }
  free(tmp);
  return 0;
}

/* ---- diagnostic list -------------------------------------------------- */

typedef struct DiagList {
  LangDiag *items;
  size_t n;
  size_t cap;
} DiagList;

static void diaglist_free(DiagList *l) {
  free(l->items);
  l->items = NULL;
  l->n = 0;
  l->cap = 0;
}

static int diaglist_push(DiagList *l, const LangDiag *d) {
  if (l->n == l->cap) {
    size_t ncap = l->cap == 0 ? 8u : l->cap * 2u;
    LangDiag *ni = (LangDiag *)realloc(l->items, ncap * sizeof(LangDiag));
    if (ni == NULL) {
      return 0;
    }
    l->items = ni;
    l->cap = ncap;
  }
  l->items[l->n++] = *d;
  return 1;
}

/* ---- byte buffer / reader --------------------------------------------- */

typedef struct ByteBuf {
  unsigned char *data;
  size_t len;
  size_t cap;
  int oom;
} ByteBuf;

static void bb_free(ByteBuf *b) {
  free(b->data);
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
}

static int bb_reserve(ByteBuf *b, size_t extra) {
  if (b->oom) {
    return 0;
  }
  if (extra > SIZE_MAX - b->len) {
    b->oom = 1;
    return 0;
  }
  size_t need = b->len + extra;
  if (need <= b->cap) {
    return 1;
  }
  size_t ncap = b->cap == 0 ? 256u : b->cap;
  while (ncap < need) {
    if (ncap > SIZE_MAX / 2u) {
      ncap = need;
      break;
    }
    ncap *= 2u;
  }
  unsigned char *nd = (unsigned char *)realloc(b->data, ncap);
  if (nd == NULL) {
    b->oom = 1;
    return 0;
  }
  b->data = nd;
  b->cap = ncap;
  return 1;
}

static void bb_bytes(ByteBuf *b, const void *data, size_t len) {
  if (!bb_reserve(b, len)) {
    return;
  }
  if (len > 0) {
    memcpy(b->data + b->len, data, len);
  }
  b->len += len;
}

static void bb_str(ByteBuf *b, const char *s) {
  bb_bytes(b, s, strlen(s));
}

static void bb_u32(ByteBuf *b, uint32_t v) {
  unsigned char out[4];
  out[0] = (unsigned char)(v & 0xffu);
  out[1] = (unsigned char)((v >> 8) & 0xffu);
  out[2] = (unsigned char)((v >> 16) & 0xffu);
  out[3] = (unsigned char)((v >> 24) & 0xffu);
  bb_bytes(b, out, 4);
}

static void bb_u16(ByteBuf *b, uint16_t v) {
  unsigned char out[2];
  out[0] = (unsigned char)(v & 0xffu);
  out[1] = (unsigned char)((v >> 8) & 0xffu);
  bb_bytes(b, out, 2);
}

static void bb_str16(ByteBuf *b, const char *s) {
  size_t n = strlen(s);
  if (n > 65535u) {
    n = 65535u;
  }
  bb_u16(b, (uint16_t)n);
  bb_bytes(b, s, n);
}

static void bb_span(ByteBuf *b, const LangSpan *sp) {
  bb_u32(b, sp->line);
  bb_u32(b, sp->column);
  bb_u32(b, sp->end_line);
  bb_u32(b, sp->end_column);
  bb_u32(b, sp->offset);
  bb_u32(b, sp->length);
}

typedef struct Reader {
  const unsigned char *data;
  size_t len;
  size_t pos;
  int bad;
} Reader;

static int rd_bytes(Reader *r, void *out, size_t len) {
  if (r->bad || len > r->len - r->pos) {
    r->bad = 1;
    return 0;
  }
  if (len > 0) {
    memcpy(out, r->data + r->pos, len);
  }
  r->pos += len;
  return 1;
}

static uint32_t rd_u32(Reader *r) {
  unsigned char b[4];
  if (!rd_bytes(r, b, 4)) {
    return 0;
  }
  return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
         ((uint32_t)b[3] << 24);
}

static uint16_t rd_u16(Reader *r) {
  unsigned char b[2];
  if (!rd_bytes(r, b, 2)) {
    return 0;
  }
  return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
}

static int rd_str16(Reader *r, char *out, size_t cap) {
  uint16_t n = rd_u16(r);
  if (r->bad || (size_t)n > r->len - r->pos) {
    r->bad = 1;
    return 0;
  }
  size_t copy = (size_t)n;
  if (copy >= cap) {
    copy = cap > 0 ? cap - 1u : 0u;
  }
  if (copy > 0) {
    memcpy(out, r->data + r->pos, copy);
  }
  if (cap > 0) {
    out[copy] = '\0';
  }
  r->pos += (size_t)n;
  return 1;
}

static void rd_span(Reader *r, LangSpan *sp) {
  sp->line = rd_u32(r);
  sp->column = rd_u32(r);
  sp->end_line = rd_u32(r);
  sp->end_column = rd_u32(r);
  sp->offset = rd_u32(r);
  sp->length = rd_u32(r);
}

/* ---- cache record ----------------------------------------------------- */

typedef struct ImportRec {
  char *path; /* joined with "::" */
  LangSpan span;
} ImportRec;

typedef struct CachedRec {
  unsigned char content_hash[32];
  unsigned char dep_hash[32];
  unsigned char iface_hash[32];
  LangDiag *diags;
  size_t n_diags;
  ImportRec *imports;
  size_t n_imports;
} CachedRec;

static void imports_free(ImportRec *imps, size_t n) {
  if (imps == NULL) {
    return;
  }
  for (size_t i = 0; i < n; i++) {
    free(imps[i].path);
  }
  free(imps);
}

static void cached_rec_free(CachedRec *r) {
  if (r == NULL) {
    return;
  }
  free(r->diags);
  r->diags = NULL;
  r->n_diags = 0;
  imports_free(r->imports, r->n_imports);
  free(r);
}

static int cached_rec_copy_diags(CachedRec *rec, const LangDiag *diags,
                                 size_t n_diags) {
  free(rec->diags);
  rec->diags = NULL;
  rec->n_diags = 0;
  if (n_diags == 0) {
    return 1;
  }
  rec->diags = (LangDiag *)calloc(n_diags, sizeof(LangDiag));
  if (rec->diags == NULL) {
    return 0;
  }
  for (size_t i = 0; i < n_diags; i++) {
    rec->diags[i] = diags[i];
    rec->diags[i].file[0] = '\0';
  }
  rec->n_diags = n_diags;
  return 1;
}

static void rec_copy_from_module(CachedRec *rec, const unsigned char content[32],
                                 const unsigned char dep[32],
                                 const unsigned char iface[32],
                                 const LangDiag *diags, size_t n_diags,
                                 const ImportRec *imps, size_t n_imps) {
  memset(rec, 0, sizeof(*rec));
  memcpy(rec->content_hash, content, 32);
  memcpy(rec->dep_hash, dep, 32);
  memcpy(rec->iface_hash, iface, 32);
  (void)cached_rec_copy_diags(rec, diags, n_diags);
  if (n_imps > 0 && imps != NULL) {
    rec->imports = (ImportRec *)calloc(n_imps, sizeof(ImportRec));
    if (rec->imports != NULL) {
      rec->n_imports = n_imps;
      for (size_t i = 0; i < n_imps; i++) {
        rec->imports[i] = imps[i];
        rec->imports[i].path = xstrdup(imps[i].path != NULL ? imps[i].path : "");
      }
    }
  }
}

/* Binary encode of the per-file result. The payload is a pure function of
 * the source content (diagnostics/interface/imports), so store_put keys it
 * content-addressed. dep_hash is kept in the side index, not the payload. */
static int serialize_record(const CachedRec *rec, unsigned char **out,
                            size_t *out_len) {
  ByteBuf b;
  memset(&b, 0, sizeof(b));
  bb_bytes(&b, "LDR3", 4);
  bb_u32(&b, DRIVER_REC_VERSION);
  bb_bytes(&b, rec->content_hash, 32);
  bb_bytes(&b, rec->iface_hash, 32);
  bb_u32(&b, (uint32_t)rec->n_diags);
  for (size_t i = 0; i < rec->n_diags; i++) {
    const LangDiag *d = &rec->diags[i];
    bb_str16(&b, d->code);
    bb_str16(&b, d->message);
    bb_span(&b, &d->span);
  }
  bb_u32(&b, (uint32_t)rec->n_imports);
  for (size_t i = 0; i < rec->n_imports; i++) {
    bb_str16(&b, rec->imports[i].path);
    bb_span(&b, &rec->imports[i].span);
  }
  if (b.oom) {
    bb_free(&b);
    return 0;
  }
  *out = b.data;
  *out_len = b.len;
  return 1;
}

static CachedRec *deserialize_record(const unsigned char *data, size_t len) {
  if (data == NULL || len < 8u) {
    return NULL;
  }
  Reader r;
  r.data = data;
  r.len = len;
  r.pos = 0;
  r.bad = 0;
  char magic[4];
  if (!rd_bytes(&r, magic, 4) || memcmp(magic, "LDR3", 4) != 0) {
    return NULL;
  }
  if (rd_u32(&r) != DRIVER_REC_VERSION) {
    return NULL;
  }
  CachedRec *rec = (CachedRec *)calloc(1, sizeof(CachedRec));
  if (rec == NULL) {
    return NULL;
  }
  if (!rd_bytes(&r, rec->content_hash, 32) ||
      !rd_bytes(&r, rec->iface_hash, 32)) {
    cached_rec_free(rec);
    return NULL;
  }
  uint32_t n_diags = rd_u32(&r);
  if (r.bad || (uint64_t)n_diags > (uint64_t)(len / 4u) + 1u) {
    cached_rec_free(rec);
    return NULL;
  }
  if (n_diags > 0) {
    rec->diags = (LangDiag *)calloc((size_t)n_diags, sizeof(LangDiag));
    if (rec->diags == NULL) {
      cached_rec_free(rec);
      return NULL;
    }
    rec->n_diags = (size_t)n_diags;
    for (size_t i = 0; i < rec->n_diags; i++) {
      lang_diag_init(&rec->diags[i]);
      rec->diags[i].has_error = 1;
      if (!rd_str16(&r, rec->diags[i].code, sizeof(rec->diags[i].code)) ||
          !rd_str16(&r, rec->diags[i].message,
                    sizeof(rec->diags[i].message))) {
        cached_rec_free(rec);
        return NULL;
      }
      rd_span(&r, &rec->diags[i].span);
    }
  }
  uint32_t n_imps = rd_u32(&r);
  if (r.bad || (uint64_t)n_imps > (uint64_t)(len / 4u) + 1u) {
    cached_rec_free(rec);
    return NULL;
  }
  if (n_imps > 0) {
    rec->imports = (ImportRec *)calloc((size_t)n_imps, sizeof(ImportRec));
    if (rec->imports == NULL) {
      cached_rec_free(rec);
      return NULL;
    }
    rec->n_imports = (size_t)n_imps;
    for (size_t i = 0; i < rec->n_imports; i++) {
      char pathbuf[512];
      if (!rd_str16(&r, pathbuf, sizeof(pathbuf))) {
        cached_rec_free(rec);
        return NULL;
      }
      rec->imports[i].path = xstrdup(pathbuf);
      if (rec->imports[i].path == NULL) {
        cached_rec_free(rec);
        return NULL;
      }
      rd_span(&r, &rec->imports[i].span);
    }
  }
  if (r.bad) {
    cached_rec_free(rec);
    return NULL;
  }
  return rec;
}

/* ---- global in-memory cache and stats --------------------------------- */

typedef struct MemCache {
  CachedRec **recs;
  size_t n;
  size_t cap;
} MemCache;

static MemCache g_cache;
static LangDriverStats g_stats;
static int g_driver_init = 0;

static void memcache_clear(void) {
  for (size_t i = 0; i < g_cache.n; i++) {
    cached_rec_free(g_cache.recs[i]);
  }
  free(g_cache.recs);
  g_cache.recs = NULL;
  g_cache.n = 0;
  g_cache.cap = 0;
}

static CachedRec *memcache_find(const unsigned char content[32]) {
  for (size_t i = 0; i < g_cache.n; i++) {
    if (memcmp(g_cache.recs[i]->content_hash, content, 32) == 0) {
      return g_cache.recs[i];
    }
  }
  return NULL;
}

static void memcache_put(CachedRec *rec) {
  for (size_t i = 0; i < g_cache.n; i++) {
    if (memcmp(g_cache.recs[i]->content_hash, rec->content_hash, 32) == 0) {
      cached_rec_free(g_cache.recs[i]);
      g_cache.recs[i] = rec;
      return;
    }
  }
  if (g_cache.n == g_cache.cap) {
    size_t ncap = g_cache.cap == 0 ? 16u : g_cache.cap * 2u;
    CachedRec **nr =
        (CachedRec **)realloc(g_cache.recs, ncap * sizeof(CachedRec *));
    if (nr == NULL) {
      cached_rec_free(rec);
      return;
    }
    g_cache.recs = nr;
    g_cache.cap = ncap;
  }
  g_cache.recs[g_cache.n++] = rec;
}

/* ---- manifest and package model --------------------------------------- */

typedef struct ManifestDep {
  char *name;
  char *path;
} ManifestDep;

typedef struct Manifest {
  int present;
  int parsed_ok;
  char *entry; /* NULL when absent */
  ManifestDep *deps;
  size_t n_deps;
  size_t cap_deps;
} Manifest;

static void manifest_free(Manifest *m) {
  free(m->entry);
  m->entry = NULL;
  for (size_t i = 0; i < m->n_deps; i++) {
    free(m->deps[i].name);
    free(m->deps[i].path);
  }
  free(m->deps);
  m->deps = NULL;
  m->n_deps = 0;
  m->cap_deps = 0;
}

static int manifest_add_dep(Manifest *m, char *name, char *path) {
  if (m->n_deps == m->cap_deps) {
    size_t ncap = m->cap_deps == 0 ? 8u : m->cap_deps * 2u;
    ManifestDep *nd =
        (ManifestDep *)realloc(m->deps, ncap * sizeof(ManifestDep));
    if (nd == NULL) {
      return 0;
    }
    m->deps = nd;
    m->cap_deps = ncap;
  }
  m->deps[m->n_deps].name = name;
  m->deps[m->n_deps].path = path;
  m->n_deps++;
  return 1;
}

static const ManifestDep *manifest_find_dep(const Manifest *m,
                                            const char *name) {
  if (m == NULL || !m->parsed_ok) {
    return NULL;
  }
  for (size_t i = 0; i < m->n_deps; i++) {
    if (strcmp(m->deps[i].name, name) == 0) {
      return &m->deps[i];
    }
  }
  return NULL;
}

typedef struct Package {
  char *root; /* canonical package root */
  Manifest manifest;
} Package;

/* Trim leading/trailing ASCII whitespace in place; returns pointer. */
static char *trim_inplace(char *s) {
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
    s++;
  }
  size_t n = strlen(s);
  while (n > 0) {
    char c = s[n - 1];
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
      break;
    }
    s[--n] = '\0';
  }
  return s;
}

static int is_ident_key(const char *s) {
  if (*s == '\0') {
    return 0;
  }
  for (const char *p = s; *p != '\0'; p++) {
    unsigned char c = (unsigned char)*p;
    if (!(isalnum(c) || c == '_' || c == '-')) {
      return 0;
    }
  }
  return 1;
}

/* Parse a simple double-quoted TOML string; returns malloc'd value or NULL.
 * Rejects trailing garbage and unterminated quotes. */
static char *parse_toml_string(const char *v) {
  while (*v == ' ' || *v == '\t') {
    v++;
  }
  if (*v != '"') {
    return NULL;
  }
  v++;
  size_t cap = strlen(v) + 1u;
  char *out = (char *)malloc(cap);
  if (out == NULL) {
    return NULL;
  }
  size_t n = 0;
  int closed = 0;
  while (*v != '\0') {
    char c = *v++;
    if (c == '"') {
      closed = 1;
      break;
    }
    if (c == '\\') {
      char e = *v++;
      if (e == '\0') {
        free(out);
        return NULL;
      }
      switch (e) {
      case 'n':
        c = '\n';
        break;
      case 'r':
        c = '\r';
        break;
      case 't':
        c = '\t';
        break;
      case '\\':
        c = '\\';
        break;
      case '"':
        c = '"';
        break;
      default:
        free(out);
        return NULL;
      }
    }
    out[n++] = c;
  }
  if (!closed) {
    free(out);
    return NULL;
  }
  while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n') {
    v++;
  }
  if (*v != '\0') {
    free(out);
    return NULL;
  }
  out[n] = '\0';
  return out;
}

/* Parse a manifest body. Returns 0 on success, 1 on schema syntax error with
 * a diagnostic stored in out_diag (file path already set by caller). */
static int parse_manifest_text(const char *manifest_path, const char *text,
                               Manifest *out, LangDiag *out_diag) {
  memset(out, 0, sizeof(*out));
  out->present = 1;
  out->parsed_ok = 0;
  int section = 0; /* 0 top, 1 package, 2 dependencies */
  size_t line_no = 0;
  const char *p = text;
  while (*p != '\0' || line_no == 0) {
    line_no++;
    const char *nl = strchr(p, '\n');
    size_t line_len = nl != NULL ? (size_t)(nl - p) : strlen(p);
    char *line = (char *)malloc(line_len + 1u);
    if (line == NULL) {
      return 1;
    }
    memcpy(line, p, line_len);
    line[line_len] = '\0';
    if (line_len > 0 && line[line_len - 1] == '\r') {
      line[line_len - 1] = '\0';
    }
    /* Strip comments outside quotes. */
    int in_quote = 0;
    for (char *q = line; *q != '\0'; q++) {
      if (*q == '"' && (q == line || q[-1] != '\\')) {
        in_quote = !in_quote;
      } else if (*q == '#' && !in_quote) {
        *q = '\0';
        break;
      }
    }
    char *s = trim_inplace(line);
    if (*s != '\0') {
      LangSpan sp;
      memset(&sp, 0, sizeof(sp));
      sp.line = (uint32_t)line_no;
      sp.column = 1;
      sp.end_line = (uint32_t)line_no;
      sp.end_column = (uint32_t)(strlen(s) + 1u);
      if (*s == '[') {
        size_t len = strlen(s);
        if (len < 3u || s[len - 1] != ']') {
          (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                              "malformed lang.toml table header");
          free(line);
          manifest_free(out);
          return 1;
        }
        s[len - 1] = '\0';
        char *tname = trim_inplace(s + 1);
        if (strcmp(tname, "dependencies") == 0) {
          section = 2;
        } else if (strcmp(tname, "package") == 0) {
          section = 1;
        } else {
          (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                              "unknown lang.toml table '[%s]'", tname);
          free(line);
          manifest_free(out);
          return 1;
        }
      } else {
        char *eq = strchr(s, '=');
        if (eq == NULL) {
          (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                              "malformed lang.toml line (expected key = value)");
          free(line);
          manifest_free(out);
          return 1;
        }
        *eq = '\0';
        char *key = trim_inplace(s);
        char *val = trim_inplace(eq + 1);
        if (!is_ident_key(key)) {
          (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                              "invalid lang.toml key '%s'", key);
          free(line);
          manifest_free(out);
          return 1;
        }
        if (*val == '\0') {
          (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                              "missing value for manifest key '%s'", key);
          free(line);
          manifest_free(out);
          return 1;
        }
        if (section == 0 || section == 1) {
          if (strcmp(key, "name") == 0 || strcmp(key, "version") == 0 ||
              strcmp(key, "edition") == 0 || strcmp(key, "entry") == 0) {
            char *sv = parse_toml_string(val);
            if (sv == NULL) {
              (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                  "invalid string for manifest key '%s'", key);
              free(line);
              manifest_free(out);
              return 1;
            }
            if (strcmp(key, "entry") == 0) {
              free(out->entry);
              out->entry = sv;
            } else {
              free(sv);
            }
          } else if (strcmp(key, "schema_version") == 0) {
            char *endp = NULL;
            errno = 0;
            long v = strtol(val, &endp, 10);
            if (errno != 0 || endp == val || *trim_inplace(endp) != '\0' ||
                v != 1) {
              (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                  "unsupported manifest schema_version");
              free(line);
              manifest_free(out);
              return 1;
            }
          } else {
            (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                "unknown manifest key '%s'", key);
            free(line);
            manifest_free(out);
            return 1;
          }
        } else {
          /* [dependencies]: name = "path" | { path = "..." } */
          char *dpath = NULL;
          char *dcopy = xstrdup(val);
          if (dcopy == NULL) {
            free(line);
            manifest_free(out);
            return 1;
          }
          char *dv = trim_inplace(dcopy);
          if (*dv == '{') {
            size_t dl = strlen(dv);
            if (dl < 3u || dv[dl - 1] != '}') {
              (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                  "malformed dependency table for '%s'", key);
              free(dcopy);
              free(line);
              manifest_free(out);
              return 1;
            }
            dv[dl - 1] = '\0';
            char *inner = trim_inplace(dv + 1);
            /* Parse comma/space separated key = "value" entries; only path
             * is part of the scaffold manifest schema. */
            char *cursor = inner;
            int found_path = 0;
            while (*cursor != '\0') {
              while (*cursor == ' ' || *cursor == '\t' || *cursor == ',') {
                cursor++;
              }
              if (*cursor == '\0') {
                break;
              }
              char *peq = strchr(cursor, '=');
              if (peq == NULL) {
                (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                    "malformed dependency entry for '%s'", key);
                free(dcopy);
                free(line);
                manifest_free(out);
                return 1;
              }
              *peq = '\0';
              char *ik = trim_inplace(cursor);
              char *iv = trim_inplace(peq + 1);
              /* Find end of the quoted value (if any) or comma. */
              char *next = iv;
              if (*iv == '"') {
                int esc = 0;
                next = iv + 1;
                while (*next != '\0') {
                  if (!esc && *next == '"') {
                    next++;
                    break;
                  }
                  if (!esc && *next == '\\') {
                    esc = 1;
                  } else {
                    esc = 0;
                  }
                  next++;
                }
              }
              char save = *next;
              *next = '\0';
              if (strcmp(ik, "path") == 0) {
                free(dpath);
                dpath = parse_toml_string(iv);
                if (dpath == NULL) {
                  (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                      "invalid dependency path for '%s'", key);
                  *next = save;
                  free(dcopy);
                  free(line);
                  manifest_free(out);
                  return 1;
                }
                found_path = 1;
              } else if (strcmp(ik, "version") == 0 ||
                         strcmp(ik, "registry") == 0) {
                /* accepted metadata; not resolved in the scaffold */
              } else {
                (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                    "unknown dependency key '%s'", ik);
                *next = save;
                free(dcopy);
                free(line);
                manifest_free(out);
                return 1;
              }
              *next = save;
              cursor = next;
            }
            if (!found_path || dpath == NULL) {
              (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                  "dependency '%s' is missing path", key);
              free(dcopy);
              free(line);
              manifest_free(out);
              return 1;
            }
          } else {
            dpath = parse_toml_string(dv);
            if (dpath == NULL) {
              (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                  "invalid dependency path for '%s'", key);
              free(dcopy);
              free(line);
              manifest_free(out);
              return 1;
            }
          }
          free(dcopy);
          char *kname = xstrdup(key);
          if (kname == NULL || !manifest_add_dep(out, kname, dpath)) {
            free(kname);
            free(dpath);
            free(line);
            manifest_free(out);
            return 1;
          }
        }
      }
    }
    free(line);
    if (nl == NULL) {
      break;
    }
    p = nl + 1;
  }
  out->parsed_ok = 1;
  return 0;
}

static int parse_manifest_file(const char *manifest_path, Manifest *out,
                               LangDiag *out_diag) {
  memset(out, 0, sizeof(*out));
  lang_diag_init(out_diag);
  if (!is_file_path(manifest_path)) {
    return 0;
  }
  out->present = 1;
  FILE *f = fopen(manifest_path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0 || sz > 1024L * 1024L) {
    fclose(f);
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 2;
    (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                        "lang.toml exceeds maximum size");
    return 1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  char *buf = (char *)malloc((size_t)sz + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, f) : 0;
  fclose(f);
  if (got != (size_t)sz) {
    free(buf);
    return -1;
  }
  buf[sz] = '\0';
  int rc = parse_manifest_text(manifest_path, buf, out, out_diag);
  free(buf);
  return rc;
}

/* ---- module graph ----------------------------------------------------- */

typedef struct Module {
  char *path;     /* canonical path */
  char *pkg_root; /* canonical owning package root */
  unsigned char *src;
  size_t src_len;
  unsigned char content_hash[32];

  ImportRec *imports;
  size_t n_imports;
  int *targets; /* module index or -1 */
  int *edge_missing;

  int has_cached;
  unsigned char cached_dep_hash[32];
  unsigned char iface_hash[32];
  DiagList diags;

  LangModule *ast;
  int parse_attempted;
  int parse_failed;
  int from_cache;
  int checked_now;
} Module;

typedef struct Run {
  Module **mods;
  size_t n_mods;
  size_t cap_mods;
  Package **pkgs;
  size_t n_pkgs;
  size_t cap_pkgs;
  char *root;
  int single_file;
  LangDriverStats stats;
  DiagList extra;
  Store *store;
  char *store_dir;
  int store_active;
} Run;

static Package *run_find_package(Run *run, const char *root) {
  for (size_t i = 0; i < run->n_pkgs; i++) {
    if (strcmp(run->pkgs[i]->root, root) == 0) {
      return run->pkgs[i];
    }
  }
  return NULL;
}

static Package *run_get_package(Run *run, const char *root,
                                const LangDiag *manifest_diag) {
  Package *p = run_find_package(run, root);
  if (p != NULL) {
    return p;
  }
  p = (Package *)calloc(1, sizeof(Package));
  if (p == NULL) {
    return NULL;
  }
  p->root = xstrdup(root);
  if (p->root == NULL) {
    free(p);
    return NULL;
  }
  char *mpath = path_join(root, "lang.toml");
  if (mpath == NULL) {
    free(p->root);
    free(p);
    return NULL;
  }
  LangDiag d;
  lang_diag_init(&d);
  int rc = parse_manifest_file(mpath, &p->manifest, &d);
  if (rc < 0) {
    /* unreadable manifest: treat as absent for dependency packages */
    manifest_free(&p->manifest);
    memset(&p->manifest, 0, sizeof(p->manifest));
  }
  (void)manifest_diag;
  free(mpath);
  if (run->n_pkgs == run->cap_pkgs) {
    size_t ncap = run->cap_pkgs == 0 ? 4u : run->cap_pkgs * 2u;
    Package **np = (Package **)realloc(run->pkgs, ncap * sizeof(Package *));
    if (np == NULL) {
      manifest_free(&p->manifest);
      free(p->root);
      free(p);
      return NULL;
    }
    run->pkgs = np;
    run->cap_pkgs = ncap;
  }
  run->pkgs[run->n_pkgs++] = p;
  return p;
}

static void module_free(Module *m) {
  if (m == NULL) {
    return;
  }
  free(m->path);
  free(m->pkg_root);
  free(m->src);
  diaglist_free(&m->diags);
  imports_free(m->imports, m->n_imports);
  free(m->targets);
  free(m->edge_missing);
  if (m->ast != NULL) {
    lang_module_free(m->ast);
  }
  free(m);
}

static void run_free(Run *run) {
  for (size_t i = 0; i < run->n_mods; i++) {
    module_free(run->mods[i]);
  }
  free(run->mods);
  for (size_t i = 0; i < run->n_pkgs; i++) {
    manifest_free(&run->pkgs[i]->manifest);
    free(run->pkgs[i]->root);
    free(run->pkgs[i]);
  }
  free(run->pkgs);
  free(run->root);
  free(run->store_dir);
  diaglist_free(&run->extra);
}

static int run_module_index(const Run *run, const Module *m) {
  for (size_t i = 0; i < run->n_mods; i++) {
    if (run->mods[i] == m) {
      return (int)i;
    }
  }
  return -1;
}

static Module *run_find_module(Run *run, const char *path) {
  for (size_t i = 0; i < run->n_mods; i++) {
    if (strcmp(run->mods[i]->path, path) == 0) {
      return run->mods[i];
    }
  }
  return NULL;
}

static Module *run_add_module(Run *run, const char *path,
                              const char *pkg_root) {
  Module *existing = run_find_module(run, path);
  if (existing != NULL) {
    return existing;
  }
  if (run->n_mods == run->cap_mods) {
    size_t ncap = run->cap_mods == 0 ? 16u : run->cap_mods * 2u;
    Module **nm = (Module **)realloc(run->mods, ncap * sizeof(Module *));
    if (nm == NULL) {
      return NULL;
    }
    run->mods = nm;
    run->cap_mods = ncap;
  }
  Module *m = (Module *)calloc(1, sizeof(Module));
  if (m == NULL) {
    return NULL;
  }
  m->path = xstrdup(path);
  m->pkg_root = xstrdup(pkg_root);
  if (m->path == NULL || m->pkg_root == NULL) {
    module_free(m);
    return NULL;
  }
  run->mods[run->n_mods++] = m;
  return m;
}

/* ---- reading source and building modules ------------------------------ */

static int read_whole_file(const char *path, unsigned char **out,
                           size_t *out_len) {
  *out = NULL;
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
  if (sz < 0 || (unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return sz < 0 ? -1 : -2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t len = (size_t)sz;
  unsigned char *buf = (unsigned char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = len > 0 ? fread(buf, 1, len, f) : 0;
  if (got != len || ferror(f)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  buf[len] = '\0';
  *out = buf;
  *out_len = len;
  return 0;
}

/* ---- interface hash --------------------------------------------------- */

static const char *prim_type_name(LangTypeKind kind) {
  switch (kind) {
  case LANG_TYPE_VOID:
    return "void";
  case LANG_TYPE_BOOL:
    return "bool";
  case LANG_TYPE_I8:
    return "i8";
  case LANG_TYPE_I16:
    return "i16";
  case LANG_TYPE_I32:
    return "i32";
  case LANG_TYPE_I64:
    return "i64";
  case LANG_TYPE_U8:
    return "u8";
  case LANG_TYPE_U16:
    return "u16";
  case LANG_TYPE_U32:
    return "u32";
  case LANG_TYPE_U64:
    return "u64";
  case LANG_TYPE_ISIZE:
    return "isize";
  case LANG_TYPE_USIZE:
    return "usize";
  case LANG_TYPE_F32:
    return "f32";
  case LANG_TYPE_F64:
    return "f64";
  case LANG_TYPE_STR:
    return "str";
  case LANG_TYPE_ERROR:
    return "<error>";
  default:
    return NULL;
  }
}

static void iface_type(ByteBuf *b, const LangType *t, int depth) {
  if (t == NULL) {
    bb_str(b, "<void>");
    return;
  }
  if (depth > 32) {
    bb_str(b, "<deep>");
    return;
  }
  if (t->is_view) {
    bb_str(b, t->view_mut ? "view mut " : "view ");
  }
  const char *prim = prim_type_name(t->kind);
  if (prim != NULL) {
    bb_str(b, prim);
    return;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    for (size_t i = 0; i < t->path.count; i++) {
      if (i > 0) {
        bb_str(b, "::");
      }
      bb_str(b, t->path.parts[i] != NULL ? t->path.parts[i] : "?");
    }
    if (t->n_generic_args > 0) {
      bb_str(b, "<");
      for (size_t i = 0; i < t->n_generic_args; i++) {
        if (i > 0) {
          bb_str(b, ",");
        }
        iface_type(b, t->generic_args[i], depth + 1);
      }
      bb_str(b, ">");
    }
    return;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    iface_type(b, t->elem, depth + 1);
    if (t->array_len < 0) {
      bb_str(b, "[]");
    } else {
      char num[32];
      (void)snprintf(num, sizeof(num), "[%lld]", (long long)t->array_len);
      bb_str(b, num);
    }
    return;
  }
  if (t->kind == LANG_TYPE_FN) {
    bb_str(b, "fn(");
    for (size_t i = 0; i < t->n_param_types; i++) {
      if (i > 0) {
        bb_str(b, ",");
      }
      iface_type(b, t->param_types[i], depth + 1);
    }
    bb_str(b, ")");
    if (t->return_type != NULL) {
      bb_str(b, "->");
      iface_type(b, t->return_type, depth + 1);
    }
    return;
  }
  bb_str(b, "<type>");
}

static void iface_path(ByteBuf *b, const LangNamePath *p) {
  for (size_t i = 0; i < p->count; i++) {
    if (i > 0) {
      bb_str(b, "::");
    }
    bb_str(b, p->parts[i] != NULL ? p->parts[i] : "?");
  }
}

static void iface_generics(ByteBuf *b, const LangItem *it) {
  if (it->n_generics == 0) {
    return;
  }
  bb_str(b, "<");
  for (size_t i = 0; i < it->n_generics; i++) {
    if (i > 0) {
      bb_str(b, ",");
    }
    bb_str(b, it->generics[i].name != NULL ? it->generics[i].name : "?");
    for (size_t j = 0; j < it->generics[i].n_bounds; j++) {
      bb_str(b, j == 0 ? ":" : "+");
      iface_path(b, &it->generics[i].bounds[j].path);
    }
  }
  bb_str(b, ">");
}

static void iface_fn_sig(ByteBuf *b, const LangItem *it) {
  const char *name = it->name != NULL ? it->name : "?";
  bb_str(b, "fn ");
  bb_str(b, name);
  iface_generics(b, it);
  bb_str(b, "(");
  for (size_t i = 0; i < it->as.fn.n_params; i++) {
    if (i > 0) {
      bb_str(b, ",");
    }
    if (it->as.fn.params[i].is_move) {
      bb_str(b, "move ");
    }
    if (it->as.fn.params[i].is_mut) {
      bb_str(b, "mut ");
    }
    iface_type(b, it->as.fn.params[i].type, 0);
  }
  bb_str(b, ")");
  if (it->as.fn.return_type != NULL) {
    bb_str(b, "->");
    iface_type(b, it->as.fn.return_type, 0);
  }
  if (it->as.fn.n_needs > 0) {
    bb_str(b, " needs{");
    for (size_t i = 0; i < it->as.fn.n_needs; i++) {
      if (i > 0) {
        bb_str(b, ",");
      }
      iface_path(b, &it->as.fn.needs[i]);
    }
    bb_str(b, "}");
  }
  if (it->as.fn.n_contracts > 0) {
    bb_str(b, " contracts{");
    for (size_t i = 0; i < it->as.fn.n_contracts; i++) {
      if (i > 0) {
        bb_str(b, ";");
      }
      bb_str(b, it->as.fn.contracts[i].keyword != NULL
                     ? it->as.fn.contracts[i].keyword
                     : "");
    }
    bb_str(b, "}");
  }
}

static void iface_item(ByteBuf *b, const LangItem *it, int depth);

static void iface_methods(ByteBuf *b, const LangItem *it, int depth) {
  const char *name = it->name != NULL ? it->name : "?";
  bb_str(b, " type? ");
  bb_str(b, name);
  for (size_t i = 0; i < it->as.methods.n_methods; i++) {
    bb_str(b, " {");
    iface_item(b, it->as.methods.methods[i], depth + 1);
    bb_str(b, "}");
  }
}

static void iface_item(ByteBuf *b, const LangItem *it, int depth) {
  if (it == NULL || depth > 8) {
    return;
  }
  if (!it->is_pub) {
    return;
  }
  switch (it->kind) {
  case LANG_ITEM_FN:
    iface_fn_sig(b, it);
    break;
  case LANG_ITEM_STRUCT: {
    bb_str(b, "struct ");
    bb_str(b, it->name != NULL ? it->name : "?");
    iface_generics(b, it);
    bb_str(b, "{");
    for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
      if (i > 0) {
        bb_str(b, ";");
      }
      bb_str(b, it->as.struct_decl.fields[i].name != NULL
                     ? it->as.struct_decl.fields[i].name
                     : "?");
      bb_str(b, ":");
      iface_type(b, it->as.struct_decl.fields[i].type, 0);
    }
    bb_str(b, "}");
    break;
  }
  case LANG_ITEM_ENUM: {
    bb_str(b, "enum ");
    bb_str(b, it->name != NULL ? it->name : "?");
    iface_generics(b, it);
    bb_str(b, "{");
    for (size_t i = 0; i < it->as.enum_decl.n_variants; i++) {
      if (i > 0) {
        bb_str(b, ";");
      }
      bb_str(b, it->as.enum_decl.variants[i].name != NULL
                     ? it->as.enum_decl.variants[i].name
                     : "?");
      if (it->as.enum_decl.variants[i].n_payload > 0) {
        bb_str(b, "(");
        for (size_t j = 0; j < it->as.enum_decl.variants[i].n_payload; j++) {
          if (j > 0) {
            bb_str(b, ",");
          }
          iface_type(b, it->as.enum_decl.variants[i].payload[j], 0);
        }
        bb_str(b, ")");
      }
    }
    bb_str(b, "}");
    break;
  }
  case LANG_ITEM_TYPE:
    bb_str(b, "type ");
    bb_str(b, it->name != NULL ? it->name : "?");
    bb_str(b, "=");
    iface_type(b, it->as.type_decl.type, 0);
    break;
  case LANG_ITEM_CONST:
  case LANG_ITEM_GLOBAL:
    bb_str(b, it->kind == LANG_ITEM_GLOBAL ? "global " : "const ");
    bb_str(b, it->name != NULL ? it->name : "?");
    bb_str(b, ":");
    iface_type(b, it->as.const_decl.type, 0);
    break;
  case LANG_ITEM_EXTERN:
    bb_str(b, "extern ");
    bb_str(b, it->as.extern_decl.extern_name != NULL
                   ? it->as.extern_decl.extern_name
                   : "?");
    bb_str(b, "(");
    for (size_t i = 0; i < it->as.extern_decl.n_params; i++) {
      if (i > 0) {
        bb_str(b, ",");
      }
      iface_type(b, it->as.extern_decl.params[i].type, 0);
    }
    bb_str(b, ")");
    if (it->as.extern_decl.return_type != NULL) {
      bb_str(b, "->");
      iface_type(b, it->as.extern_decl.return_type, 0);
    }
    break;
  case LANG_ITEM_DROP:
    bb_str(b, "drop ");
    bb_str(b, it->name != NULL ? it->name : "?");
    bb_str(b, " ");
    iface_type(b, it->as.drop_decl.type, 0);
    break;
  case LANG_ITEM_TRAIT:
  case LANG_ITEM_IMPL:
    bb_str(b, it->kind == LANG_ITEM_TRAIT ? "trait " : "impl ");
    bb_str(b, it->name != NULL ? it->name : "?");
    if (it->kind == LANG_ITEM_IMPL) {
      iface_type(b, it->as.methods.for_type, 0);
    } else {
      iface_generics(b, it);
    }
    iface_methods(b, it, depth);
    break;
  case LANG_ITEM_TEST:
    /* tests are not part of the public interface */
    break;
  }
}

static void compute_interface_hash(const LangModule *mod,
                                   const unsigned char content_hash[32],
                                   int parse_error, unsigned char out[32]) {
  if (parse_error || mod == NULL) {
    Sha256 s;
    sha256_init(&s);
    const char *tag = "LDR-ERROR-IFACE";
    sha256_update(&s, tag, strlen(tag));
    sha256_update(&s, content_hash, 32);
    sha256_final(&s, out);
    return;
  }
  ByteBuf b;
  memset(&b, 0, sizeof(b));
  bb_str(&b, "LDR-IFACE-v1\n");
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL || !it->is_pub) {
      continue;
    }
    iface_item(&b, it, 0);
    bb_str(&b, "\n");
  }
  Sha256 s;
  sha256_init(&s);
  if (b.len > 0 && b.data != NULL) {
    sha256_update(&s, b.data, b.len);
  }
  sha256_final(&s, out);
  bb_free(&b);
}

/* ---- import extraction and parse -------------------------------------- */

static void extract_imports(const LangModule *mod, ImportRec **out,
                            size_t *out_n) {
  *out = NULL;
  *out_n = 0;
  if (mod == NULL || mod->n_imports == 0) {
    return;
  }
  ImportRec *imps =
      (ImportRec *)calloc(mod->n_imports, sizeof(ImportRec));
  if (imps == NULL) {
    return;
  }
  size_t count = 0;
  for (size_t i = 0; i < mod->n_imports; i++) {
    const LangImport *imp = &mod->imports[i];
    size_t total = 0;
    for (size_t j = 0; j < imp->path.count; j++) {
      const char *part = imp->path.parts[j] != NULL ? imp->path.parts[j] : "?";
      total += strlen(part) + (j > 0 ? 2u : 0u);
    }
    char *joined = (char *)malloc(total + 1u);
    if (joined == NULL) {
      break;
    }
    size_t pos = 0;
    for (size_t j = 0; j < imp->path.count; j++) {
      const char *part = imp->path.parts[j] != NULL ? imp->path.parts[j] : "?";
      if (j > 0) {
        joined[pos++] = ':';
        joined[pos++] = ':';
      }
      size_t pn = strlen(part);
      memcpy(joined + pos, part, pn);
      pos += pn;
    }
    joined[pos] = '\0';
    imps[count].path = joined;
    imps[count].span = imp->span;
    count++;
  }
  *out = imps;
  *out_n = count;
}

static void module_apply_cached(Module *m, const CachedRec *rec) {
  m->has_cached = 1;
  memcpy(m->cached_dep_hash, rec->dep_hash, 32);
  memcpy(m->iface_hash, rec->iface_hash, 32);
  diaglist_free(&m->diags);
  for (size_t i = 0; i < rec->n_diags; i++) {
    LangDiag d = rec->diags[i];
    d.has_error = 1;
    (void)snprintf(d.file, sizeof(d.file), "%s", m->path);
    (void)diaglist_push(&m->diags, &d);
  }
  imports_free(m->imports, m->n_imports);
  m->imports = NULL;
  m->n_imports = 0;
  if (rec->n_imports > 0) {
    m->imports = (ImportRec *)calloc(rec->n_imports, sizeof(ImportRec));
    if (m->imports != NULL) {
      m->n_imports = rec->n_imports;
      for (size_t i = 0; i < rec->n_imports; i++) {
        m->imports[i] = rec->imports[i];
        m->imports[i].path =
            xstrdup(rec->imports[i].path != NULL ? rec->imports[i].path : "");
      }
    }
  }
}

/* Parse source into m->ast (parse only, no sema). Updates imports/iface/diag. */
static void module_parse(Module *m) {
  m->parse_attempted = 1;
  m->parse_failed = 0;
  diaglist_free(&m->diags);
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  LangDiag d;
  lang_diag_init(&d);
  int lex_rc = lang_lex_buffer((const char *)m->src, m->src_len, m->path,
                               &tokens, &n_tokens, &d);
  if (lex_rc != 0) {
    m->parse_failed = 1;
    if (d.has_error) {
      (void)diaglist_push(&m->diags, &d);
    }
    imports_free(m->imports, m->n_imports);
    m->imports = NULL;
    m->n_imports = 0;
    compute_interface_hash(NULL, m->content_hash, 1, m->iface_hash);
    return;
  }
  LangModule *ast = NULL;
  int parse_rc = lang_parse_tokens(m->path, (const char *)m->src, tokens,
                                   n_tokens, &ast, &d);
  lang_tokens_free(tokens);
  if (parse_rc != 0) {
    m->parse_failed = 1;
    if (d.has_error) {
      (void)diaglist_push(&m->diags, &d);
    }
    imports_free(m->imports, m->n_imports);
    m->imports = NULL;
    m->n_imports = 0;
    compute_interface_hash(NULL, m->content_hash, 1, m->iface_hash);
    return;
  }
  m->ast = ast;
  imports_free(m->imports, m->n_imports);
  m->imports = NULL;
  m->n_imports = 0;
  extract_imports(ast, &m->imports, &m->n_imports);
  compute_interface_hash(ast, m->content_hash, 0, m->iface_hash);
}

/* ---- persistent index ------------------------------------------------- */

static int load_persistent_cache(Run *run) {
  if (!run->store_active || run->store == NULL || run->store_dir == NULL) {
    return 0;
  }
  char *ipath = path_join(run->store_dir, DRIVER_IDX_NAME);
  if (ipath == NULL) {
    return 0;
  }
  int fd = open(ipath, O_RDONLY | O_CLOEXEC);
  free(ipath);
  if (fd < 0) {
    return 0;
  }
  unsigned char hdr[8];
  ssize_t hn = read(fd, hdr, sizeof(hdr));
  if (hn != (ssize_t)sizeof(hdr) || memcmp(hdr, "LDRV", 4) != 0) {
    close(fd);
    return 0;
  }
  uint32_t ver = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) |
                 ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
  if (ver != DRIVER_IDX_VERSION) {
    close(fd);
    return 0;
  }
  unsigned char ent[72];
  for (;;) {
    ssize_t n = read(fd, ent, sizeof(ent));
    if (n != (ssize_t)sizeof(ent)) {
      break;
    }
    const unsigned char *chash = ent;
    const unsigned char *dhash = ent + 32;
    uint64_t key = 0;
    for (unsigned i = 0; i < 8u; i++) {
      key |= ((uint64_t)ent[64u + i]) << (i * 8u);
    }
    uint32_t kind = 0;
    void *payload = NULL;
    size_t plen = 0;
    int gr = store_get(run->store, key, &kind, &payload, &plen);
    if (gr == 1 && payload != NULL && kind == DRIVER_CACHE_KIND) {
      CachedRec *rec = deserialize_record((const unsigned char *)payload, plen);
      if (rec != NULL && memcmp(rec->content_hash, chash, 32) == 0) {
        memcpy(rec->dep_hash, dhash, 32);
        for (size_t i = 0; i < rec->n_diags; i++) {
          rec->diags[i].has_error = 1;
        }
        memcache_put(rec);
      } else {
        cached_rec_free(rec);
      }
    }
    free(payload);
  }
  close(fd);
  return 1;
}

static void append_index_entry(Run *run, const unsigned char chash[32],
                               const unsigned char dhash[32], uint64_t key) {
  if (!run->store_active || run->store_dir == NULL) {
    return;
  }
  char *ipath = path_join(run->store_dir, DRIVER_IDX_NAME);
  if (ipath == NULL) {
    return;
  }
  int fd = open(ipath, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
  if (fd < 0) {
    free(ipath);
    return;
  }
  struct stat st;
  if (fstat(fd, &st) == 0 && st.st_size == 0) {
    unsigned char hdr[8];
    memcpy(hdr, "LDRV", 4);
    hdr[4] = (unsigned char)(DRIVER_IDX_VERSION & 0xffu);
    hdr[5] = 0;
    hdr[6] = 0;
    hdr[7] = 0;
    (void)write(fd, hdr, sizeof(hdr));
  }
  unsigned char ent[72];
  memcpy(ent, chash, 32);
  memcpy(ent + 32, dhash, 32);
  for (unsigned i = 0; i < 8u; i++) {
    ent[64u + i] = (unsigned char)((key >> (i * 8u)) & 0xffu);
  }
  (void)write(fd, ent, sizeof(ent));
  close(fd);
  free(ipath);
}

/* ---- import resolution ------------------------------------------------ */

/* Split "a::b::c" into parts (malloc'd array of indices into a copy). The
 * returned copy is mutable; parts point into it. */
static int split_import_path(const char *path, char ***out_parts,
                             size_t *out_n) {
  char *copy = xstrdup(path);
  if (copy == NULL) {
    return 0;
  }
  size_t count = 1;
  for (const char *p = path; *p != '\0'; p++) {
    if (p[0] == ':' && p[1] == ':') {
      count++;
      p++;
    }
  }
  char **parts = (char **)calloc(count, sizeof(char *));
  if (parts == NULL) {
    free(copy);
    return 0;
  }
  size_t idx = 0;
  char *p = copy;
  while (p != NULL && idx < count) {
    parts[idx++] = p;
    char *sep = strstr(p, "::");
    if (sep != NULL) {
      *sep = '\0';
      p = sep + 2;
    } else {
      p = NULL;
    }
  }
  *out_parts = parts;
  *out_n = idx;
  return 1;
}

static char *join_parts_lore(char **parts, size_t start, size_t n) {
  size_t total = 0;
  for (size_t i = start; i < n; i++) {
    total += strlen(parts[i]) + 1u;
  }
  total += 5u; /* ".lore" */
  char *out = (char *)malloc(total + 1u);
  if (out == NULL) {
    return NULL;
  }
  size_t pos = 0;
  for (size_t i = start; i < n; i++) {
    if (i > start) {
      out[pos++] = '/';
    }
    size_t pn = strlen(parts[i]);
    memcpy(out + pos, parts[i], pn);
    pos += pn;
  }
  memcpy(out + pos, ".lore", 6u);
  return out;
}

static int file_exists_canonical(const char *candidate, char **out_canon) {
  if (!is_file_path(candidate)) {
    return 0;
  }
  char *rp = realpath(candidate, NULL);
  if (rp != NULL) {
    *out_canon = rp;
    return 1;
  }
  *out_canon = xstrdup(candidate);
  return *out_canon != NULL;
}

static char *try_pkg_candidate(const char *srcroot, char **parts, size_t n) {
  char *rel = join_parts_lore(parts, 0, n);
  if (rel == NULL) {
    return NULL;
  }
  char *cand = path_join(srcroot, rel);
  free(rel);
  if (cand == NULL) {
    return NULL;
  }
  char *canon = NULL;
  if (file_exists_canonical(cand, &canon)) {
    free(cand);
    return canon;
  }
  free(cand);
  if (n > 1) {
    char *rel1 = join_parts_lore(parts, 0, 1);
    if (rel1 != NULL) {
      char *cand1 = path_join(srcroot, rel1);
      free(rel1);
      if (cand1 != NULL) {
        if (file_exists_canonical(cand1, &canon)) {
          free(cand1);
          return canon;
        }
        free(cand1);
      }
    }
  }
  return NULL;
}

/* Resolve one import of module m. Returns 1 with target path + pkg root, or
 * 0 when unresolved. */
static int resolve_import(Run *run, Module *m, const char *imp_path,
                          char **out_path, char **out_pkg_root) {
  (void)run;
  char **parts = NULL;
  size_t nparts = 0;
  if (!split_import_path(imp_path, &parts, &nparts) || nparts == 0) {
    free(parts);
    return 0;
  }
  /* Resolve leading self::/super:: relative prefixes against the importing
   * module's directory before module-root/package/stdlib lookup. */
  size_t start = 0;
  int relative = 0;
  char *base_dir = dirname_dup(m->path);
  while (start < nparts && strcmp(parts[start], "self") == 0) {
    relative = 1;
    start++;
  }
  while (start < nparts && strcmp(parts[start], "super") == 0) {
    relative = 1;
    start++;
    if (base_dir != NULL) {
      char *parent = dirname_dup(base_dir);
      free(base_dir);
      base_dir = parent;
    }
  }
  if (start < nparts && relative && base_dir != NULL) {
    char *rfound = try_pkg_candidate(base_dir, parts + start,
                                     nparts - start);
    if (rfound != NULL) {
      *out_path = rfound;
      *out_pkg_root = xstrdup(m->pkg_root);
      free(base_dir);
      free(parts[0]);
      free(parts);
      return *out_pkg_root != NULL;
    }
  }
  free(base_dir);
  if (relative) {
    free(parts[0]);
    free(parts);
    return 0;
  }
  Package *pkg = run_find_package(run, m->pkg_root);
  if (pkg == NULL) {
    pkg = run_get_package(run, m->pkg_root, NULL);
  }
  char *srcroot = path_join(m->pkg_root, "src");
  if (srcroot == NULL) {
    for (size_t i = 0; i < nparts; i++) {
      (void)i;
    }
    free(parts[0]);
    free(parts);
    return 0;
  }
  const char *local_srcroot = is_dir_path(srcroot) ? srcroot : m->pkg_root;
  char *found = try_pkg_candidate(local_srcroot, parts, nparts);
  if (found == NULL) {
    char *fdir = dirname_dup(m->path);
    if (fdir != NULL) {
      found = try_pkg_candidate(fdir, parts, nparts);
      free(fdir);
    }
  }
  if (found != NULL) {
    *out_path = found;
    *out_pkg_root = xstrdup(m->pkg_root);
    free(srcroot);
    free(parts[0]);
    free(parts);
    return *out_pkg_root != NULL;
  }
  /* Dependency packages declared in the current package manifest. */
  const ManifestDep *dep =
      pkg != NULL ? manifest_find_dep(&pkg->manifest, parts[0]) : NULL;
  if (dep != NULL && dep->path != NULL) {
    char *dep_root_raw = path_join(m->pkg_root, dep->path);
    if (dep_root_raw != NULL) {
      char *dep_root = canonical_or_dup(dep_root_raw);
      free(dep_root_raw);
      if (dep_root != NULL && is_dir_path(dep_root)) {
        Package *dpkg = run_find_package(run, dep_root);
        if (dpkg == NULL) {
          dpkg = run_get_package(run, dep_root, NULL);
        }
        char *dres = NULL;
        if (nparts == 1) {
          /* Importing the dependency package root: use its entry, else
           * src/mod_00.lore, else first sorted .lore. */
          if (dpkg != NULL && dpkg->manifest.entry != NULL) {
            char *cand = path_join(dep_root, dpkg->manifest.entry);
            if (cand != NULL) {
              if (!file_exists_canonical(cand, &dres)) {
                dres = NULL;
              }
              free(cand);
            }
          }
          if (dres == NULL) {
            char *cand = path_join(dep_root, "src/mod_00.lore");
            if (cand != NULL) {
              if (!file_exists_canonical(cand, &dres)) {
                dres = NULL;
              }
              free(cand);
            }
          }
        } else {
          char *dsrc = path_join(dep_root, "src");
          if (dsrc != NULL) {
            const char *dsroot = is_dir_path(dsrc) ? dsrc : dep_root;
            dres = try_pkg_candidate(dsroot, parts + 1, nparts - 1);
            free(dsrc);
          }
        }
        if (dres != NULL) {
          *out_path = dres;
          *out_pkg_root = dep_root;
          free(srcroot);
          free(parts[0]);
          free(parts);
          return 1;
        }
      }
      free(dep_root);
    }
  }
  free(srcroot);
  free(parts[0]);
  free(parts);
  return 0;
}

/* ---- directory scan --------------------------------------------------- */

static void scan_lore_dir(const char *dir, StrList *out, int depth) {
  if (depth > 64) {
    return;
  }
  DIR *dp = opendir(dir);
  if (dp == NULL) {
    return;
  }
  struct dirent *de;
  while ((de = readdir(dp)) != NULL) {
    const char *name = de->d_name;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
      continue;
    }
    if (strcmp(name, ".lang") == 0 || strcmp(name, "build") == 0) {
      continue;
    }
    char *full = path_join(dir, name);
    if (full == NULL) {
      continue;
    }
    struct stat st;
    if (lstat(full, &st) != 0) {
      free(full);
      continue;
    }
    if (S_ISLNK(st.st_mode)) {
      free(full);
      continue;
    }
    if (S_ISDIR(st.st_mode)) {
      scan_lore_dir(full, out, depth + 1);
    } else if (S_ISREG(st.st_mode) && has_suffix(name, ".lore")) {
      char *rp = realpath(full, NULL);
      char *use = rp != NULL ? rp : xstrdup(full);
      if (use != NULL) {
        if (file_exists_canonical(use, &rp)) {
          free(use);
          use = rp;
        }
        if (!strlist_push(out, use)) {
          free(use);
        }
      }
    }
    free(full);
  }
  closedir(dp);
}

/* ---- store setup ------------------------------------------------------ */

static void run_setup_store(Run *run) {
  run->store = NULL;
  run->store_active = 0;
  run->store_dir = NULL;
  const char *env_store = getenv("LANG_STORE");
  if (env_store != NULL && env_store[0] != '\0') {
    run->store_dir = xstrdup(env_store);
  } else {
    char *sub = path_join(run->root, DRIVER_STORE_SUBDIR);
    run->store_dir = sub;
  }
  if (run->store_dir == NULL) {
    return;
  }
  /* store_open creates only its own final directory; make parents. */
  char *parent = dirname_dup(run->store_dir);
  if (parent != NULL) {
    (void)mkdir_p(parent);
    free(parent);
  }
  (void)mkdir_p(run->store_dir);
  Store *s = NULL;
  int rc = store_open(&s, run->store_dir, 1);
  if (rc == STORE_OK && s != NULL) {
    run->store = s;
    run->store_active = 1;
  }
}

static void run_finish_store(Run *run) {
  if (run->store != NULL) {
    store_close(run->store);
    run->store = NULL;
  }
  run->store_active = 0;
}

/* ---- discovery, dependency hashes, topological order ------------------ */

static int module_read_and_cache(Run *run, Module *m) {
  (void)run;
  int rr = read_whole_file(m->path, &m->src, &m->src_len);
  if (rr != 0) {
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 1;
    LangDiag d;
    lang_diag_init(&d);
    (void)lang_diag_set(&d, "E0001", m->path, sp,
                        rr == -2 ? "file exceeds maximum size (256 MiB)"
                                 : "cannot read source file");
    (void)diaglist_push(&m->diags, &d);
    m->parse_attempted = 1;
    m->parse_failed = 1;
    sha256_buf(m->path, strlen(m->path), m->content_hash);
    compute_interface_hash(NULL, m->content_hash, 1, m->iface_hash);
    return 0;
  }
  sha256_buf(m->src, m->src_len, m->content_hash);
  CachedRec *rec = memcache_find(m->content_hash);
  if (rec != NULL) {
    module_apply_cached(m, rec);
    return 1;
  }
  module_parse(m);
  return 1;
}

static void discover_modules(Run *run, StrList *roots, const char *root_dir) {
  for (size_t i = 0; i < roots->n; i++) {
    char *canon = canonical_or_dup(roots->items[i]);
    if (canon == NULL) {
      continue;
    }
    Module *m = run_add_module(run, canon, root_dir);
    free(canon);
    if (m == NULL) {
      continue;
    }
  }
  /* Queue grows as imports resolve; run->mods is a stable array of pointers. */
  for (size_t idx = 0; idx < run->n_mods; idx++) {
    Module *m = run->mods[idx];
    if (!module_read_and_cache(run, m)) {
      continue;
    }
    if (run->single_file) {
      continue;
    }
    if (m->n_imports == 0) {
      continue;
    }
    m->targets = (int *)malloc(m->n_imports * sizeof(int));
    m->edge_missing = (int *)calloc(m->n_imports, sizeof(int));
    if (m->targets == NULL || m->edge_missing == NULL) {
      free(m->targets);
      m->targets = NULL;
      free(m->edge_missing);
      m->edge_missing = NULL;
      continue;
    }
    for (size_t i = 0; i < m->n_imports; i++) {
      m->targets[i] = -1;
      char *tpath = NULL;
      char *tpkg = NULL;
      if (resolve_import(run, m, m->imports[i].path, &tpath, &tpkg)) {
        Module *tm = run_add_module(run, tpath, tpkg);
        if (tm != NULL) {
          int ti = run_module_index(run, tm);
          m->targets[i] = ti;
          run->stats.imports_resolved++;
        }
        free(tpath);
        free(tpkg);
      } else {
        m->edge_missing[i] = 1;
      }
    }
  }
  /* Note: run->mods may have reallocated while processing a module; use
   * index access each iteration (done above) rather than caching pointers
   * across run_add_module calls. */
}

static void compute_dep_hash(const Run *run, const Module *m,
                             unsigned char out[32]) {
  Sha256 s;
  sha256_init(&s);
  const char *tag = "LDR-DEP-v1";
  sha256_update(&s, tag, strlen(tag));
  uint32_t n = (uint32_t)m->n_imports;
  unsigned char nb[4];
  nb[0] = (unsigned char)(n & 0xffu);
  nb[1] = (unsigned char)((n >> 8) & 0xffu);
  nb[2] = (unsigned char)((n >> 16) & 0xffu);
  nb[3] = (unsigned char)((n >> 24) & 0xffu);
  sha256_update(&s, nb, 4);
  for (size_t i = 0; i < m->n_imports; i++) {
    const char *p = m->imports[i].path != NULL ? m->imports[i].path : "";
    sha256_update(&s, p, strlen(p) + 1u);
    unsigned char present = 0;
    if (m->targets != NULL && m->targets[i] >= 0 &&
        (size_t)m->targets[i] < run->n_mods) {
      present = 1;
      sha256_update(&s, &present, 1);
      sha256_update(&s, run->mods[m->targets[i]]->iface_hash, 32);
    } else {
      unsigned char zero[32];
      memset(zero, 0, sizeof(zero));
      sha256_update(&s, &present, 1);
      sha256_update(&s, zero, 32);
    }
  }
  sha256_final(&s, out);
}

typedef struct TopoCtx {
  Run *run;
  unsigned char *state; /* 0 white, 1 grey, 2 black */
  size_t *stack;
  size_t stack_n;
  size_t *order;
  size_t n_order;
} TopoCtx;

static const char *module_short_name(const Module *m) {
  const char *slash = strrchr(m->path, '/');
  return slash != NULL ? slash + 1 : m->path;
}

static void emit_cycle_diag(TopoCtx *tc, size_t from_idx, size_t cur_idx,
                            size_t edge_idx) {
  Run *run = tc->run;
  Module *cur = run->mods[cur_idx];
  size_t pos = 0;
  int found = 0;
  for (size_t i = 0; i < tc->stack_n; i++) {
    if (tc->stack[i] == from_idx) {
      pos = i;
      found = 1;
      break;
    }
  }
  char msg[LANG_DIAG_MAX_MESSAGE];
  size_t used = 0;
  int n = snprintf(msg, sizeof(msg), "import cycle:");
  if (n > 0) {
    used = (size_t)n < sizeof(msg) ? (size_t)n : sizeof(msg) - 1u;
  }
  if (found) {
    for (size_t i = pos; i < tc->stack_n && used < sizeof(msg) - 1u; i++) {
      const char *nm = module_short_name(run->mods[tc->stack[i]]);
      n = snprintf(msg + used, sizeof(msg) - used, " %s ->", nm);
      if (n > 0) {
        size_t add = (size_t)n;
        used = used + add < sizeof(msg) ? used + add : sizeof(msg) - 1u;
      }
    }
  }
  if (used < sizeof(msg) - 1u) {
    (void)snprintf(msg + used, sizeof(msg) - used, " %s",
                   module_short_name(cur));
  }
  LangDiag d;
  lang_diag_init(&d);
  LangSpan sp;
  memset(&sp, 0, sizeof(sp));
  if (cur->imports != NULL && edge_idx < cur->n_imports) {
    sp = cur->imports[edge_idx].span;
  }
  (void)lang_diag_set(&d, "E0340", cur->path, sp, "%s", msg);
  (void)diaglist_push(&run->extra, &d);
}

static void topo_visit(TopoCtx *tc, size_t idx) {
  Run *run = tc->run;
  if (tc->state[idx] == 2 || tc->state[idx] == 1) {
    return;
  }
  tc->state[idx] = 1;
  tc->stack[tc->stack_n++] = idx;
  Module *m = run->mods[idx];
  for (size_t i = 0; i < m->n_imports; i++) {
    int t = m->targets != NULL ? m->targets[i] : -1;
    if (t < 0 || (size_t)t >= run->n_mods) {
      continue;
    }
    if (tc->state[t] == 0) {
      topo_visit(tc, (size_t)t);
    } else if (tc->state[t] == 1) {
      emit_cycle_diag(tc, (size_t)t, idx, i);
    }
  }
  tc->stack_n--;
  tc->state[idx] = 2;
  tc->order[tc->n_order++] = idx;
}

/* ---- checking and caching --------------------------------------------- */

static void cache_store_result(Run *run, Module *m,
                               const unsigned char dep_hash[32]) {
  CachedRec rec;
  memset(&rec, 0, sizeof(rec));
  memcpy(rec.content_hash, m->content_hash, 32);
  memcpy(rec.dep_hash, dep_hash, 32);
  memcpy(rec.iface_hash, m->iface_hash, 32);
  (void)cached_rec_copy_diags(&rec, m->diags.items, m->diags.n);
  rec.imports = m->imports;
  rec.n_imports = m->n_imports;
  if (run->store_active && run->store != NULL) {
    unsigned char *payload = NULL;
    size_t plen = 0;
    if (serialize_record(&rec, &payload, &plen)) {
      uint64_t key = 0;
      int pr = store_put(run->store, DRIVER_CACHE_KIND, payload, plen, &key);
      free(payload);
      if (pr == STORE_OK) {
        append_index_entry(run, m->content_hash, dep_hash, key);
      } else {
        run->store_active = 0;
      }
    }
  } else {
    /* keep computing with the in-memory cache */
  }
  free(rec.diags);
  CachedRec *mem = (CachedRec *)calloc(1, sizeof(CachedRec));
  if (mem != NULL) {
    rec_copy_from_module(mem, m->content_hash, dep_hash, m->iface_hash,
                         m->diags.items, m->diags.n, m->imports,
                         m->n_imports);
    memcache_put(mem);
  }
}

static void module_check(Run *run, Module *m) {
  unsigned char dep_hash[32];
  compute_dep_hash(run, m, dep_hash);
  int cache_hit = 0;
  if (m->has_cached && memcmp(m->cached_dep_hash, dep_hash, 32) == 0 &&
      !m->parse_failed) {
    cache_hit = 1;
  }
  if (cache_hit) {
    m->from_cache = 1;
    run->stats.files_cached++;
    return;
  }
  /* Cache miss: ensure we have a freshly parsed AST (cached entries with a
   * changed dependency interface must be re-parsed and re-checked). */
  if (!m->parse_attempted) {
    m->has_cached = 0;
    module_parse(m);
  }
  if (!m->parse_failed && m->ast != NULL) {
    LangDiag d;
    lang_diag_init(&d);
    int rc = lang_check_module(m->ast, &d);
    diaglist_free(&m->diags);
    if (rc != 0 && d.has_error) {
      (void)diaglist_push(&m->diags, &d);
    } else {
      /* Frontend check succeeded: run ownership/origin/linearity checking on
       * the already-parsed module (it recovers source markers/directives). */
      LangOwnResult ores;
      lang_own_result_init(&ores);
      int orc = lang_own_check_module(m->ast, m->path,
                                      (const char *)m->src, m->src_len,
                                      &ores);
      if (orc == 1 || orc == 0) {
        for (size_t i = 0; i < ores.count; i++) {
          if (ores.diags[i].has_error) {
            LangDiag od = ores.diags[i];
            od.has_error = 1;
            (void)snprintf(od.file, sizeof(od.file), "%s", m->path);
            (void)diaglist_push(&m->diags, &od);
          }
        }
      }
    }
  }
  if (m->ast != NULL) {
    lang_module_free(m->ast);
    m->ast = NULL;
  }
  m->checked_now = 1;
  run->stats.files_checked++;
  /* Ensure targets/diags consistent if cached entry had dep mismatch and we
   * re-parsed: imports and iface should match discovery, targets already
   * resolved. */
  cache_store_result(run, m, dep_hash);
}

/* ---- diagnostics / output --------------------------------------------- */

static int cmp_diag(const void *a, const void *b) {
  const LangDiag *da = (const LangDiag *)a;
  const LangDiag *db = (const LangDiag *)b;
  int c = strcmp(da->file, db->file);
  if (c != 0) {
    return c;
  }
  if (da->span.line != db->span.line) {
    return da->span.line < db->span.line ? -1 : 1;
  }
  if (da->span.column != db->span.column) {
    return da->span.column < db->span.column ? -1 : 1;
  }
  c = strcmp(da->code, db->code);
  if (c != 0) {
    return c;
  }
  c = strcmp(da->message, db->message);
  if (c != 0) {
    return c;
  }
  if (da->span.end_line != db->span.end_line) {
    return da->span.end_line < db->span.end_line ? -1 : 1;
  }
  if (da->span.end_column != db->span.end_column) {
    return da->span.end_column < db->span.end_column ? -1 : 1;
  }
  return 0;
}

static void print_json_string(FILE *out, const char *s) {
  fputc('"', out);
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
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

static void emit_diag_json(FILE *out, const LangDiag *d) {
  fputs("{\"code\":", out);
  print_json_string(out, d->code);
  fputs(",\"message\":", out);
  print_json_string(out, d->message);
  fputs(",\"file\":", out);
  print_json_string(out, d->file);
  fprintf(out, ",\"line\":%lu,\"column\":%lu,\"end_line\":%lu,"
               "\"end_column\":%lu,\"severity\":\"error\"}",
          (unsigned long)d->span.line, (unsigned long)d->span.column,
          (unsigned long)d->span.end_line,
          (unsigned long)d->span.end_column);
}

static const unsigned char *find_source_for(const Run *run, const char *file,
                                            size_t *out_len) {
  for (size_t i = 0; i < run->n_mods; i++) {
    if (strcmp(run->mods[i]->path, file) == 0) {
      *out_len = run->mods[i]->src_len;
      return run->mods[i]->src;
    }
  }
  *out_len = 0;
  return NULL;
}

static void emit_results(Run *run, DiagList *diags, int json) {
  int ok = (diags->n == 0);
  if (json) {
    printf("{\"schema_version\":1,\"ok\":%s,\"files_total\":%llu,"
           "\"files_checked\":%llu,\"files_cached\":%llu,\"diagnostics\":[",
           ok ? "true" : "false",
           (unsigned long long)run->stats.files_total,
           (unsigned long long)run->stats.files_checked,
           (unsigned long long)run->stats.files_cached);
    for (size_t i = 0; i < diags->n; i++) {
      if (i > 0) {
        fputc(',', stdout);
      }
      emit_diag_json(stdout, &diags->items[i]);
    }
    fputs("]}\n", stdout);
  } else {
    for (size_t i = 0; i < diags->n; i++) {
      const LangDiag *d = &diags->items[i];
      size_t slen = 0;
      const unsigned char *src = find_source_for(run, d->file, &slen);
      lang_diag_render_human(stderr, d, (const char *)src, slen);
    }
    if (!ok) {
      fprintf(stderr, "lang: check failed: %lu error(s)\n",
              (unsigned long)diags->n);
    }
  }
}

static void collect_diagnostics(Run *run, DiagList *out) {
  for (size_t i = 0; i < run->extra.n; i++) {
    (void)diaglist_push(out, &run->extra.items[i]);
  }
  for (size_t i = 0; i < run->n_mods; i++) {
    Module *m = run->mods[i];
    for (size_t j = 0; j < m->diags.n; j++) {
      LangDiag d = m->diags.items[j];
      if (!d.has_error) {
        continue;
      }
      (void)snprintf(d.file, sizeof(d.file), "%s", m->path);
      d.has_error = 1;
      (void)diaglist_push(out, &d);
    }
  }
  if (run->single_file) {
    return;
  }
  for (size_t i = 0; i < run->n_mods; i++) {
    Module *m = run->mods[i];
    if (m->imports == NULL) {
      continue;
    }
    for (size_t j = 0; j < m->n_imports; j++) {
      if (m->targets == NULL || m->targets[j] >= 0) {
        continue;
      }
      LangDiag d;
      lang_diag_init(&d);
      (void)lang_diag_set(&d, "E0341", m->path, m->imports[j].span,
                          "cannot resolve import '%s'",
                          m->imports[j].path != NULL ? m->imports[j].path
                                                     : "");
      (void)diaglist_push(out, &d);
    }
  }
  if (out->n > 1) {
    qsort(out->items, out->n, sizeof(LangDiag), cmp_diag);
  }
}

/* ---- single-file setup ------------------------------------------------ */

/* Linked check for a single root file with imports. The driver graph does not
 * rewrite qualified imported names, so hand the source to the module loader;
 * it resolves relative and stdlib imports, links namespaces, and reports
 * E0340/E0341 before the merged module is checked. */
static int check_single_file_linked(Run *run, Module *root_mod,
                                    const char *canon, int json) {
  LangProgram *prog = NULL;
  LangDiag ldiag;
  lang_diag_init(&ldiag);
  int lrc = lang_program_load_source(canon, (const char *)root_mod->src,
                                     root_mod->src_len, &prog, &ldiag);
  run->stats.files_total = 1;
  run->stats.modules = 1;
  if (lrc != 0) {
    DiagList diags;
    memset(&diags, 0, sizeof(diags));
    if (ldiag.has_error) {
      (void)diaglist_push(&diags, &ldiag);
    }
    run->stats.files_checked = ldiag.has_error ? 1 : 0;
    emit_results(run, &diags, json);
    g_stats = run->stats;
    int rc = diags.n == 0 ? (lrc == 2 ? 2 : 1) : 1;
    diaglist_free(&diags);
    lang_program_free(prog);
    return rc;
  }
  size_t nmods = lang_program_module_count(prog);
  if (nmods == 0) {
    nmods = 1;
  }
  run->stats.files_total = (uint64_t)nmods;
  run->stats.modules = (uint64_t)nmods;
  run->stats.imports_resolved = (uint64_t)lang_program_import_count(prog);
  DiagList diags;
  memset(&diags, 0, sizeof(diags));
  LangModule *merged = lang_program_module(prog);
  LangDiag d;
  lang_diag_init(&d);
  int crc = lang_check_module(merged, &d);
  if (crc != 0 && d.has_error) {
    (void)diaglist_push(&diags, &d);
  } else {
    LangOwnResult ores;
    lang_own_result_init(&ores);
    int orc = lang_own_check_module(merged, canon,
                                    (const char *)root_mod->src,
                                    root_mod->src_len, &ores);
    if (orc == 1 || orc == 0) {
      for (size_t i = 0; i < ores.count; i++) {
        if (ores.diags[i].has_error) {
          LangDiag od = ores.diags[i];
          od.has_error = 1;
          (void)snprintf(od.file, sizeof(od.file), "%s", canon);
          (void)diaglist_push(&diags, &od);
        }
      }
    }
  }
  run->stats.files_checked = (uint64_t)nmods;
  emit_results(run, &diags, json);
  g_stats = run->stats;
  int rc = diags.n == 0 ? 0 : 1;
  diaglist_free(&diags);
  lang_program_free(prog);
  return rc;
}

static int check_single_file(Run *run, const char *path, int json) {
  char *canon = canonical_or_dup(path);
  if (canon == NULL) {
    return 2;
  }
  char *root = dirname_dup(canon);
  run->root = root;
  run->single_file = 1;
  run_setup_store(run);
  load_persistent_cache(run);
  StrList roots;
  memset(&roots, 0, sizeof(roots));
  char *dup = xstrdup(canon);
  if (dup != NULL && strlist_push(&roots, dup)) {
    discover_modules(run, &roots, run->root);
  } else {
    free(dup);
  }
  strlist_free(&roots);
  if (run->n_mods == 1 && run->mods[0]->n_imports > 0 &&
      !run->mods[0]->parse_failed) {
    int irc = check_single_file_linked(run, run->mods[0], canon, json);
    free(canon);
    run_finish_store(run);
    return irc;
  }
  free(canon);
  run->stats.files_total = (uint64_t)run->n_mods;
  run->stats.modules = (uint64_t)run->n_mods;
  TopoCtx tc;
  memset(&tc, 0, sizeof(tc));
  tc.run = run;
  tc.state = (unsigned char *)calloc(run->n_mods == 0 ? 1 : run->n_mods, 1);
  tc.stack = (size_t *)calloc(run->n_mods == 0 ? 1 : run->n_mods,
                              sizeof(size_t));
  tc.order = (size_t *)calloc(run->n_mods == 0 ? 1 : run->n_mods,
                              sizeof(size_t));
  if (tc.state != NULL && tc.stack != NULL && tc.order != NULL) {
    for (size_t i = 0; i < run->n_mods; i++) {
      topo_visit(&tc, i);
    }
    for (size_t i = 0; i < tc.n_order; i++) {
      module_check(run, run->mods[tc.order[i]]);
    }
  }
  free(tc.state);
  free(tc.stack);
  free(tc.order);
  DiagList diags;
  memset(&diags, 0, sizeof(diags));
  collect_diagnostics(run, &diags);
  emit_results(run, &diags, json);
  g_stats = run->stats;
  int rc = diags.n == 0 ? 0 : 1;
  diaglist_free(&diags);
  run_finish_store(run);
  return rc;
}

/* ---- directory / package driver --------------------------------------- */

static int check_directory(Run *run, const char *dir_path, int json) {
  char *root = canonical_or_dup(dir_path);
  if (root == NULL) {
    return 2;
  }
  run->root = root;
  run->single_file = 0;
  char *mpath = path_join(root, "lang.toml");
  if (mpath == NULL) {
    free(root);
      run->root = NULL;
    return 2;
  }
  Manifest manifest;
  LangDiag mdiag;
  int has_manifest = is_file_path(mpath);
  int mrc = 0;
  if (has_manifest) {
    mrc = parse_manifest_file(mpath, &manifest, &mdiag);
    if (mrc < 0) {
      fprintf(stderr, "lang: error: cannot read '%s': %s\n", mpath,
              strerror(errno));
      free(mpath);
      free(root);
      run->root = NULL;
      return 2;
    }
    if (mrc > 0) {
      /* Malformed manifest: report through the standard diagnostic shape. */
      DiagList diags;
      memset(&diags, 0, sizeof(diags));
      (void)diaglist_push(&diags, &mdiag);
      run->stats.files_total = 0;
      run->stats.modules = 0;
      emit_results(run, &diags, json);
      g_stats = run->stats;
      diaglist_free(&diags);
      manifest_free(&manifest);
      free(mpath);
      free(root);
      run->root = NULL;
      return 1;
    }
  } else {
    memset(&manifest, 0, sizeof(manifest));
  }
  run_setup_store(run);
  load_persistent_cache(run);

  Package *pkg = (Package *)calloc(1, sizeof(Package));
  if (pkg == NULL) {
    manifest_free(&manifest);
    free(mpath);
    free(root);
      run->root = NULL;
    run_finish_store(run);
    return 2;
  }
  pkg->root = xstrdup(root);
  pkg->manifest = manifest;
  memset(&manifest, 0, sizeof(manifest));
  if (run->n_pkgs == run->cap_pkgs) {
    size_t ncap = run->cap_pkgs == 0 ? 4u : run->cap_pkgs * 2u;
    Package **np = (Package **)realloc(run->pkgs, ncap * sizeof(Package *));
    if (np == NULL) {
      manifest_free(&pkg->manifest);
      free(pkg->root);
      free(pkg);
      free(mpath);
      free(root);
      run->root = NULL;
      run_finish_store(run);
      return 2;
    }
    run->pkgs = np;
    run->cap_pkgs = ncap;
  }
  run->pkgs[run->n_pkgs++] = pkg;

  StrList roots;
  memset(&roots, 0, sizeof(roots));
  char *scan_root = path_join(root, "src");
  if (scan_root == NULL) {
    free(mpath);
    free(root);
      run->root = NULL;
    run_finish_store(run);
    return 2;
  }
  if (is_dir_path(scan_root)) {
    scan_lore_dir(scan_root, &roots, 0);
  } else {
    scan_lore_dir(root, &roots, 0);
  }
  free(scan_root);

  LangDiag entry_diag;
  int have_entry_diag = 0;
  lang_diag_init(&entry_diag);
  if (has_manifest && pkg->manifest.entry != NULL &&
      pkg->manifest.entry[0] != '\0') {
    char *ep = path_join(root, pkg->manifest.entry);
    if (ep != NULL) {
      if (is_file_path(ep)) {
        char *rp = realpath(ep, NULL);
        char *use = rp != NULL ? rp : xstrdup(ep);
        if (use != NULL) {
          int found = 0;
          for (size_t i = 0; i < roots.n; i++) {
            if (strcmp(roots.items[i], use) == 0) {
              found = 1;
              break;
            }
          }
          if (!found && !strlist_push(&roots, use)) {
            free(use);
          } else if (found) {
            free(use);
          }
        }
      } else {
        LangSpan sp;
        memset(&sp, 0, sizeof(sp));
        sp.line = 1;
        sp.column = 1;
        sp.end_line = 1;
        sp.end_column = 2;
        (void)lang_diag_set(&entry_diag, "E0001", mpath, sp,
                            "manifest entry '%s' does not exist",
                            pkg->manifest.entry);
        have_entry_diag = 1;
      }
      free(ep);
    }
  }
  strlist_sort(&roots);
  discover_modules(run, &roots, root);
  strlist_free(&roots);
  free(mpath);

  if (have_entry_diag) {
    (void)diaglist_push(&run->extra, &entry_diag);
  }

  /* Compute dependency hashes (all module iface hashes known after parse). */
  for (size_t i = 0; i < run->n_mods; i++) {
    Module *m = run->mods[i];
    if (m->targets == NULL && m->n_imports > 0) {
      /* allocation failure fallback: treat imports missing */
      m->targets = (int *)malloc(m->n_imports * sizeof(int));
      if (m->targets != NULL) {
        for (size_t j = 0; j < m->n_imports; j++) {
          m->targets[j] = -1;
        }
      }
    }
  }

  TopoCtx tc;
  memset(&tc, 0, sizeof(tc));
  tc.run = run;
  tc.state = (unsigned char *)calloc(run->n_mods == 0 ? 1 : run->n_mods, 1);
  tc.stack = (size_t *)calloc(run->n_mods == 0 ? 1 : run->n_mods,
                              sizeof(size_t));
  tc.order = (size_t *)calloc(run->n_mods == 0 ? 1 : run->n_mods,
                              sizeof(size_t));
  if (tc.state != NULL && tc.stack != NULL && tc.order != NULL) {
    for (size_t i = 0; i < run->n_mods; i++) {
      topo_visit(&tc, i);
    }
    for (size_t i = 0; i < tc.n_order; i++) {
      module_check(run, run->mods[tc.order[i]]);
    }
  }
  free(tc.state);
  free(tc.stack);
  free(tc.order);

  run->stats.files_total = (uint64_t)run->n_mods;
  run->stats.modules = (uint64_t)run->n_mods;
  DiagList diags;
  memset(&diags, 0, sizeof(diags));
  collect_diagnostics(run, &diags);
  emit_results(run, &diags, json);
  g_stats = run->stats;
  int rc = diags.n == 0 ? 0 : 1;
  diaglist_free(&diags);
  run_finish_store(run);
  return rc;
}

/* ---- public API ------------------------------------------------------- */

void lang_driver_reset(void) {
  memcache_clear();
  memset(&g_stats, 0, sizeof(g_stats));
  g_driver_init = 1;
}

LangDriverStats lang_driver_stats(void) {
  if (!g_driver_init) {
    memset(&g_stats, 0, sizeof(g_stats));
    g_driver_init = 1;
  }
  return g_stats;
}

int lang_check_path(const char *path, int json) {
  if (!g_driver_init) {
    memset(&g_cache, 0, sizeof(g_cache));
    memset(&g_stats, 0, sizeof(g_stats));
    g_driver_init = 1;
  }
  if (path == NULL || path[0] == '\0') {
    fprintf(stderr, "lang: error: missing input path\n");
    return 2;
  }
  struct stat st;
  if (stat(path, &st) != 0) {
    fprintf(stderr, "lang: error: cannot access '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  Run run;
  memset(&run, 0, sizeof(run));
  int rc;
  if (S_ISREG(st.st_mode)) {
    rc = check_single_file(&run, path, json);
  } else if (S_ISDIR(st.st_mode)) {
    rc = check_directory(&run, path, json);
  } else {
    fprintf(stderr, "lang: error: unsupported input '%s'\n", path);
    rc = 2;
  }
  if (rc == 2) {
    run_finish_store(&run);
  }
  run_free(&run);
  return rc;
}
