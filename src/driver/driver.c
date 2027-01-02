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
#include "pkg/pkg.h"

#include "check/ownership.h"
#include "frontend/frontend.h"
#include "frontend/iface.h"
#include "frontend/precompiled.h"
#include "frontend/loader.h"
#include "query/qe.h"
#include "frontend/par.h"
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
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define DRIVER_REC_VERSION 3u
#define DRIVER_IDX_VERSION 1u
#define DRIVER_CACHE_KIND 2u
#define DRIVER_QE_KIND 1u
#define DRIVER_QE_VERSION 1u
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

static int pwrite_all_fd(int fd, const void *buf, size_t len, off_t off) {
  const unsigned char *p = (const unsigned char *)buf;
  size_t done = 0;
  while (done < len) {
    ssize_t n = pwrite(fd, p + done, len - done, off + (off_t)done);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return 0;
    }
    if (n == 0) {
      return 0;
    }
    done += (size_t)n;
  }
  return 1;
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
static int g_no_cache = 0;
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
  char *git;
  char *ref_kind;
  char *ref;
  char *version_req; /* registry dependency SemVer requirement */
  char *registry;    /* registry dependency name */
  int workspace; /* { workspace = true } resolves by workspace member name */
} ManifestDep;

typedef struct Manifest {
  int present;
  int parsed_ok;
  int is_workspace;
  int symlink_policy; /* LANG_PKG_SYMLINK_REJECT/FOLLOW */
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
    free(m->deps[i].git);
    free(m->deps[i].ref_kind);
    free(m->deps[i].ref);
    free(m->deps[i].version_req);
    free(m->deps[i].registry);
  }
  free(m->deps);
  m->deps = NULL;
  m->n_deps = 0;
  m->cap_deps = 0;
}

static int manifest_add_dep(Manifest *m, char *name, char *path, char *git,
                            char *ref_kind, char *ref, char *version_req,
                            char *registry, int workspace) {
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
  m->deps[m->n_deps].git = git;
  m->deps[m->n_deps].ref_kind = ref_kind;
  m->deps[m->n_deps].ref = ref;
  m->deps[m->n_deps].version_req = version_req;
  m->deps[m->n_deps].registry = registry;
  m->deps[m->n_deps].workspace = workspace;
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
  int section = 0; /* 0 top, 1 package, 2 dependencies, 3 workspace */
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
        } else if (strcmp(tname, "workspace") == 0) {
          section = 3;
          out->is_workspace = 1;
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
        if (section == 0 || section == 1 || section == 3) {
          if (section == 3 && (strcmp(key, "members") == 0 ||
                               strcmp(key, "exclude") == 0)) {
            if (*val != '[') {
              (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                  "invalid workspace array for '%s'", key);
              free(line);
              manifest_free(out);
              return 1;
            }
          } else if (strcmp(key, "symlink_policy") == 0) {
            char *sv = parse_toml_string(val);
            if (sv == NULL) {
              (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                  "invalid symlink_policy");
              free(line);
              manifest_free(out);
              return 1;
            }
            if (strcmp(sv, "reject") == 0) {
              out->symlink_policy = LANG_PKG_SYMLINK_REJECT;
            } else if (strcmp(sv, "follow") == 0) {
              out->symlink_policy = LANG_PKG_SYMLINK_FOLLOW;
            } else {
              (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                  "invalid symlink_policy '%s' "
                                  "(expected reject or follow)", sv);
              free(sv);
              free(line);
              manifest_free(out);
              return 1;
            }
            free(sv);
          } else if (strcmp(key, "name") == 0 ||
                     strcmp(key, "version") == 0 ||
                     strcmp(key, "edition") == 0 ||
                     strcmp(key, "entry") == 0) {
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
          /* [dependencies]: name = "path" | { path = "..." } |
           * { git = "...", rev|tag|branch = "..." } */
          char *dpath = NULL;
          char *dgit = NULL;
          char *dref_kind = NULL;
          char *dref = NULL;
          char *dversion = NULL;
          char *dregistry = NULL;
          int dworkspace = 0;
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
            char *cursor = inner;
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
              } else {
                while (*next != '\0' && *next != ',' && *next != '}' &&
                       *next != ' ' && *next != '\t') {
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
              } else if (strcmp(ik, "git") == 0 ||
                         strcmp(ik, "url") == 0) {
                free(dgit);
                dgit = parse_toml_string(iv);
                if (dgit == NULL) {
                  (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                      "invalid dependency git URL for '%s'",
                                      key);
                  *next = save;
                  free(dcopy);
                  free(line);
                  manifest_free(out);
                  return 1;
                }
              } else if (strcmp(ik, "rev") == 0 ||
                         strcmp(ik, "tag") == 0 ||
                         strcmp(ik, "branch") == 0) {
                char *rv = parse_toml_string(iv);
                if (rv == NULL || dref_kind != NULL) {
                  free(rv);
                  (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                      "invalid dependency git ref for '%s'",
                                      key);
                  *next = save;
                  free(dcopy);
                  free(line);
                  manifest_free(out);
                  return 1;
                }
                dref_kind = xstrdup(ik);
                dref = rv;
              } else if (strcmp(ik, "workspace") == 0) {
                if (strcmp(iv, "true") != 0 || dworkspace) {
                  (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                      "invalid dependency workspace value "
                                      "for '%s'", key);
                  *next = save;
                  free(dcopy);
                  free(line);
                  manifest_free(out);
                  return 1;
                }
                dworkspace = 1;
              } else if (strcmp(ik, "version") == 0 ||
                         strcmp(ik, "registry") == 0) {
                char *rv = parse_toml_string(iv);
                if (rv == NULL) {
                  (void)lang_diag_set(
                      out_diag, "E0001", manifest_path, sp,
                      "invalid dependency %s for '%s'", ik, key);
                  *next = save;
                  free(dcopy);
                  free(line);
                  manifest_free(out);
                  return 1;
                }
                if (strcmp(ik, "version") == 0) {
                  free(dversion);
                  dversion = rv;
                } else {
                  free(dregistry);
                  dregistry = rv;
                }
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
            int sources = (dpath != NULL) + (dgit != NULL) +
                          (dversion != NULL) + dworkspace;
            if (sources != 1 || (dregistry != NULL && dversion == NULL)) {
              (void)lang_diag_set(out_diag, "E0001", manifest_path, sp,
                                  "dependency '%s' must specify exactly one "
                                  "of path, git, version, or workspace = true",
                                  key);
              free(dcopy);
              free(line);
              manifest_free(out);
              return 1;
            }
            if (dversion != NULL && dregistry == NULL) {
              dregistry = xstrdup("default");
              if (dregistry == NULL) {
                free(dcopy);
                free(line);
                manifest_free(out);
                return 1;
              }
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
          if (kname == NULL ||
              !manifest_add_dep(out, kname, dpath, dgit, dref_kind, dref,
                                dversion, dregistry, dworkspace)) {
            free(kname);
            free(dpath);
            free(dgit);
            free(dref_kind);
            free(dref);
            free(dversion);
            free(dregistry);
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
  struct QDriveNode *qnode;
  unsigned char eval_dep_hash[32];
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
  char *workspace_root;
  LangPkgMember *ws_members;
  size_t n_ws_members;
} Run;

/* Persistent per-module query identity and latest materialized outcome.
 * The Qe engine owns only hashes/validation; this side table holds the
 * diagnostics/interface payloads that are applied to each Run's Modules. */
typedef struct QDriveNode {
  QeKey key;
  uint32_t input_tag;
  char *path;
  Module *cur;
  Run *run;
  unsigned char iface_hash[32];
  LangDiag *out_diags;
  size_t n_out_diags;
  uint64_t last_body_seq;
  int last_body_cached;
  int has_outcome;
} QDriveNode;

static QDriveNode **g_qnodes;
static size_t g_qnodes_n;
static size_t g_qnodes_cap;
static Qe *g_qe;
static unsigned g_qe_jobs;
static LangParPool *g_parse_pool;
static unsigned g_parse_pool_jobs;
static unsigned g_requested_jobs = 1u;
static uint32_t g_next_tag;
static uint64_t g_eval_seq;

static void append_driver_diag(Run *run, const char *code, const char *msg);

static LangParPool *driver_parse_pool_ensure(void) {
  if (g_parse_pool != NULL && g_parse_pool_jobs == g_requested_jobs) {
    return g_parse_pool;
  }
  if (g_parse_pool != NULL) {
    lang_par_pool_free(g_parse_pool);
    g_parse_pool = NULL;
  }
  g_parse_pool = lang_par_pool_new(g_requested_jobs);
  g_parse_pool_jobs = g_parse_pool != NULL ? g_requested_jobs : 0u;
  return g_parse_pool;
}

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
  LangModule *cached = NULL;
  if (lang_precompiled_parse_source(m->path, (const char *)m->src,
                                    m->src_len, m->content_hash, &cached)) {
    m->ast = cached;
    imports_free(m->imports, m->n_imports);
    m->imports = NULL;
    m->n_imports = 0;
    extract_imports(cached, &m->imports, &m->n_imports);
    lang_module_interface_hash(cached, m->content_hash, 0, m->iface_hash);
    return;
  }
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
    lang_module_interface_hash(NULL, m->content_hash, 1, m->iface_hash);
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
    lang_module_interface_hash(NULL, m->content_hash, 1, m->iface_hash);
    return;
  }
  m->ast = ast;
  imports_free(m->imports, m->n_imports);
  m->imports = NULL;
  m->n_imports = 0;
  extract_imports(ast, &m->imports, &m->n_imports);
  lang_module_interface_hash(ast, m->content_hash, 0, m->iface_hash);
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
  int fd = open(ipath, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
  free(ipath);
  if (fd < 0) {
    return;
  }
  while (flock(fd, LOCK_EX) != 0) {
    if (errno == EINTR) {
      continue;
    }
    close(fd);
    return;
  }
  unsigned char hdr[8];
  memcpy(hdr, "LDRV", 4);
  hdr[4] = (unsigned char)(DRIVER_IDX_VERSION & 0xffu);
  hdr[5] = 0;
  hdr[6] = 0;
  hdr[7] = 0;
  struct stat st;
  int ok = fstat(fd, &st) == 0 && st.st_size >= 0;
  off_t size = ok ? st.st_size : 0;
  /* Reject a wrong/legacy header and trim a partial trailing entry left by
   * a crashed writer so subsequent entries stay 72-byte aligned. */
  if (ok && size >= 8) {
    unsigned char old[8];
    ssize_t n = pread(fd, old, sizeof(old), 0);
    if (n != (ssize_t)sizeof(old) || memcmp(old, hdr, 4) != 0 ||
        old[4] != hdr[4] || old[5] != 0 || old[6] != 0 || old[7] != 0) {
      ok = ftruncate(fd, 0) == 0;
      size = 0;
    }
  } else if (ok) {
    ok = ftruncate(fd, 0) == 0;
    size = 0;
  }
  if (ok && size == 0) {
    ok = pwrite_all_fd(fd, hdr, sizeof(hdr), 0) != 0;
    if (ok) {
      size = 8;
    }
  }
  if (ok && size >= 8 && ((size - 8) % 72) != 0) {
    off_t aligned = 8 + ((size - 8) / 72) * 72;
    if (ftruncate(fd, aligned) != 0) {
      ok = 0;
    } else {
      size = aligned;
    }
  }
  if (ok) {
    unsigned char ent[72];
    memcpy(ent, chash, 32);
    memcpy(ent + 32, dhash, 32);
    for (unsigned i = 0; i < 8u; i++) {
      ent[64u + i] = (unsigned char)((key >> (i * 8u)) & 0xffu);
    }
    ok = pwrite_all_fd(fd, ent, sizeof(ent), size) != 0;
    if (ok && fsync(fd) != 0) {
      ok = 0;
    }
  }
  (void)flock(fd, LOCK_UN);
  close(fd);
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
  if (dep != NULL && (dep->path != NULL || dep->git != NULL ||
                      dep->version_req != NULL || dep->workspace)) {
    char *dep_root_raw = NULL;
    if (dep->workspace) {
      for (size_t wi = 0; wi < run->n_ws_members; wi++) {
        if (strcmp(run->ws_members[wi].name, dep->name) == 0) {
          dep_root_raw = xstrdup(run->ws_members[wi].abs_path);
          break;
        }
      }
    } else if (dep->path != NULL) {
      dep_root_raw = path_join(m->pkg_root, dep->path);
    } else {
      /* Git deps resolve strictly offline from the fetched cache or vendor
       * tree; the package manager writes these directories at the package
       * root and, for workspace packages, at the workspace root. */
      const char *roots[2];
      size_t nroots = 0;
      roots[nroots++] = m->pkg_root;
      if (run->workspace_root != NULL &&
          strcmp(run->workspace_root, m->pkg_root) != 0) {
        roots[nroots++] = run->workspace_root;
      }
      for (size_t ri = 0; ri < nroots && dep_root_raw == NULL; ri++) {
        char *cache = path_join(roots[ri], ".lang/pkg");
        char *cached = cache != NULL ? path_join(cache, dep->name) : NULL;
        if (cached != NULL && is_dir_path(cached)) {
          dep_root_raw = cached;
        } else {
          free(cached);
          char *vendor = path_join(roots[ri], "vendor");
          char *vend = vendor != NULL ? path_join(vendor, dep->name) : NULL;
          if (vend != NULL && is_dir_path(vend)) {
            dep_root_raw = vend;
          } else {
            free(vend);
          }
          free(vendor);
        }
        free(cache);
      }
    }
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

typedef struct {
  const char *root; /* canonical package root */
  int policy;
  int depth;
  char *ancestors[64];
} ScanCtx;

static int scan_path_within(const char *root, const char *target) {
  size_t rl = strlen(root);
  if (strncmp(root, target, rl) != 0) {
    return 0;
  }
  return target[rl] == '\0' || target[rl] == '/';
}

static int scan_push_dir(ScanCtx *ctx, const char *dir, char *err,
                         size_t err_sz) {
  if (ctx->depth >= 64) {
    snprintf(err, err_sz, "package source tree exceeds depth limit");
    return 0;
  }
  char canon[PATH_MAX];
  if (realpath(dir, canon) == NULL) {
    snprintf(err, err_sz, "cannot resolve directory %s: %s", dir,
             strerror(errno));
    return 0;
  }
  for (int i = 0; i < ctx->depth; i++) {
    if (strcmp(ctx->ancestors[i], canon) == 0) {
      snprintf(err, err_sz, "symlink cycle detected in package tree");
      return 0;
    }
  }
  char *dup = xstrdup(canon);
  if (dup == NULL) {
    snprintf(err, err_sz, "out of memory");
    return 0;
  }
  ctx->ancestors[ctx->depth++] = dup;
  return 1;
}

static void scan_pop_dir(ScanCtx *ctx) {
  if (ctx->depth > 0) {
    ctx->depth--;
    free(ctx->ancestors[ctx->depth]);
    ctx->ancestors[ctx->depth] = NULL;
  }
}

static int scan_lore_dir(ScanCtx *ctx, const char *dir, StrList *out,
                         char *err, size_t err_sz) {
  if (!scan_push_dir(ctx, dir, err, err_sz)) {
    return 0;
  }
  DIR *dp = opendir(dir);
  if (dp == NULL) {
    scan_pop_dir(ctx);
    return 1;
  }
  int ok = 1;
  struct dirent *de;
  while ((de = readdir(dp)) != NULL) {
    const char *name = de->d_name;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
      continue;
    }
    if (strcmp(name, ".lang") == 0 || strcmp(name, "build") == 0 ||
        strcmp(name, ".git") == 0) {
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
    int is_link = S_ISLNK(st.st_mode) ? 1 : 0;
    char target[PATH_MAX];
    struct stat resolved_st;
    if (is_link) {
      if (ctx->policy != LANG_PKG_SYMLINK_FOLLOW) {
        snprintf(err, err_sz,
                 "symlinks are not supported in package trees: %s", name);
        free(full);
        ok = 0;
        break;
      }
      if (realpath(full, target) == NULL) {
        snprintf(err, err_sz,
                 "broken symlink or symlink loop in package tree: %s", name);
        free(full);
        ok = 0;
        break;
      }
      if (!scan_path_within(ctx->root, target)) {
        snprintf(err, err_sz, "symlink escapes package tree: %s -> %s", name,
                 target);
        free(full);
        ok = 0;
        break;
      }
      if (lstat(target, &resolved_st) != 0) {
        snprintf(err, err_sz, "cannot stat symlink target %s: %s", name,
                 strerror(errno));
        free(full);
        ok = 0;
        break;
      }
    } else {
      resolved_st = st;
    }
    if (S_ISDIR(resolved_st.st_mode)) {
      if (!scan_lore_dir(ctx, full, out, err, err_sz)) {
        free(full);
        ok = 0;
        break;
      }
    } else if (S_ISREG(resolved_st.st_mode) && has_suffix(name, ".lore")) {
      char *rp = NULL;
      if (!file_exists_canonical(full, &rp)) {
        free(full);
        continue;
      }
      if (rp != NULL && !strlist_push(out, rp)) {
        free(rp);
      }
    }
    free(full);
  }
  closedir(dp);
  scan_pop_dir(ctx);
  return ok;
}

/* Parse deterministic unsigned decimal byte budget. No locale or floating
 * point: "N" (bytes) or "G" (GiB, up to 9 fractional digits, truncated to
 * whole bytes). Returns 1 valid set, 0 unset or -1 malformed/overflow. */
static int parse_u64_decimal(const char *s, uint64_t *out) {
  uint64_t v = 0;
  if (s == NULL || s[0] == '\0') {
    return -1;
  }
  for (const char *p = s; *p != '\0'; p++) {
    unsigned d;
    if (*p < '0' || *p > '9') {
      return -1;
    }
    d = (unsigned)(*p - '0');
    if (v > (UINT64_MAX - d) / 10u) {
      return -1;
    }
    v = v * 10u + d;
  }
  *out = v;
  return 1;
}

static int parse_gb_budget(const char *s, uint64_t *out) {
  const uint64_t gb = 1024ULL * 1024ULL * 1024ULL;
  uint64_t whole = 0;
  uint64_t frac = 0;
  uint64_t scale = 1;
  int frac_digits = 0;
  int seen_dot = 0;
  int any_digit = 0;
  if (s == NULL || s[0] == '\0') {
    return -1;
  }
  for (const char *p = s; *p != '\0'; p++) {
    if (*p == '.') {
      if (seen_dot) {
        return -1;
      }
      seen_dot = 1;
      continue;
    }
    if (*p < '0' || *p > '9') {
      return -1;
    }
    any_digit = 1;
    unsigned d = (unsigned)(*p - '0');
    if (!seen_dot) {
      if (whole > (UINT64_MAX / gb - d) / 10u) {
        return -1;
      }
      whole = whole * 10u + d;
    } else {
      if (frac_digits >= 9) {
        return -1;
      }
      frac = frac * 10u + d;
      scale *= 10u;
      frac_digits++;
    }
  }
  if (!any_digit) {
    return -1;
  }
  if (whole > UINT64_MAX / gb) {
    return -1;
  }
  {
    uint64_t bytes = whole * gb;
    uint64_t add = (frac / scale) * gb;
    uint64_t rem = frac % scale;
    if (rem > 0u) {
      /* Compute rem * gb / scale without overflow (gb*10 <= 2^63). */
      add += (rem * gb) / scale;
    }
    if (bytes > UINT64_MAX - add) {
      return -1;
    }
    *out = bytes + add;
  }
  return 1;
}

/* ---- store setup ------------------------------------------------------ */

static void run_setup_store(Run *run) {
  run->store = NULL;
  run->store_active = 0;
  run->store_dir = NULL;
  if (g_no_cache) {
    return;
  }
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
    uint64_t budget = 0;
    int have_budget = 0;
    int bad_budget = 0;
    const char *bytes_env = getenv("LANG_CACHE_MAX_BYTES");
    const char *gb_env = getenv("LANG_CACHE_MAX_GB");
    if (bytes_env != NULL && bytes_env[0] != '\0') {
      if (parse_u64_decimal(bytes_env, &budget) < 0) {
        bad_budget = 1;
      } else {
        have_budget = 1;
      }
    } else if (gb_env != NULL && gb_env[0] != '\0') {
      if (parse_gb_budget(gb_env, &budget) < 0) {
        bad_budget = 1;
      } else {
        have_budget = 1;
      }
    }
    if (bad_budget != 0) {
      append_driver_diag(run, "E0001",
                         "invalid LANG_CACHE_MAX_BYTES/LANG_CACHE_MAX_GB value");
    } else if (have_budget != 0) {
      if (store_set_budget(s, budget) != STORE_OK) {
        append_driver_diag(run, "E0001",
                           "cannot apply configured store cache budget");
      }
    }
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

static int module_read_source(Run *run, Module *m) {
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
    lang_module_interface_hash(NULL, m->content_hash, 1, m->iface_hash);
    return 0;
  }
  sha256_buf(m->src, m->src_len, m->content_hash);
  CachedRec *rec = memcache_find(m->content_hash);
  if (rec != NULL) {
    module_apply_cached(m, rec);
    return 1;
  }
  return 1;
}

static void parse_wave_task(void *ctx, size_t index) {
  Module **mods = (Module **)ctx;
  module_parse(mods[index]);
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
  /* Discovery runs in deterministic waves: read/parse every module known at
   * the start of the wave (parallel parse on the worker pool when jobs > 1),
   * then resolve its imports sequentially in module order. Import resolution
   * order, module indices, and diagnostics are therefore identical for any
   * worker count. */
  size_t wave_start = 0;
  while (wave_start < run->n_mods) {
    size_t wave_end = run->n_mods;
    size_t nparse = 0;
    Module **wave = (Module **)calloc(wave_end - wave_start,
                                      sizeof(Module *));
    if (wave == NULL) {
      append_driver_diag(run, "E0001",
                         "out of memory while scheduling module parses");
      return;
    }
    for (size_t idx = wave_start; idx < wave_end; idx++) {
      Module *m = run->mods[idx];
      if (!module_read_source(run, m)) {
        continue;
      }
      if (!m->parse_attempted && !m->has_cached && !m->parse_failed &&
          m->ast == NULL) {
        wave[nparse++] = m;
      }
    }
    if (nparse > 0) {
      run->stats.parse_modules += (uint64_t)nparse;
      run->stats.parse_waves++;
      run->stats.parse_threads = (uint64_t)g_requested_jobs;
      if (g_requested_jobs > 1u && nparse > 1u) {
        LangParPool *pool = driver_parse_pool_ensure();
        if (pool == NULL) {
          free(wave);
          append_driver_diag(run, "E0001",
                             "out of memory while creating parse worker pool");
          return;
        }
        lang_par_pool_map(pool, nparse, parse_wave_task, wave);
        run->stats.parse_parallel_modules += (uint64_t)nparse;
      } else {
        for (size_t i = 0; i < nparse; i++) {
          module_parse(wave[i]);
        }
      }
    }
    free(wave);
    for (size_t idx = wave_start; idx < wave_end; idx++) {
      Module *m = run->mods[idx];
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
    wave_start = wave_end;
  }
  /* Note: run->mods may have reallocated while processing a module; use
   * index access each iteration rather than caching pointers across
   * run_add_module calls. */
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

/* Evaluate one module's parse cache/check. Runs concurrently for independent
 * modules inside query bodies; only per-module state is touched. Global store
 * and memcache writes happen later on the scheduling thread. */
static void module_evaluate(Module *m, const unsigned char dep_hash[32],
                            int *out_cached) {
  if (m->has_cached && memcmp(m->cached_dep_hash, dep_hash, 32) == 0 &&
      !m->parse_failed) {
    *out_cached = 1;
    return;
  }
  *out_cached = 0;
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
}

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

/* ---- query-engine scheduling ------------------------------------------ */

static uint64_t load_le64(const unsigned char b[8]) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 8u; i++) {
    v |= ((uint64_t)b[i]) << (i * 8u);
  }
  return v;
}

static uint64_t iface_hash64(const unsigned char h[32]) {
  return load_le64(h);
}

static Qe *driver_qe_ensure(void) {
  if (g_qe != NULL && g_qe_jobs == g_requested_jobs) {
    return g_qe;
  }
  if (g_qe != NULL) {
    qe_free(g_qe);
    g_qe = NULL;
  }
  g_qe = qe_new_threads(g_requested_jobs);
  g_qe_jobs = g_requested_jobs;
  return g_qe;
}

static void driver_query_reset(void) {
  if (g_qe != NULL) {
    qe_free(g_qe);
    g_qe = NULL;
  }
  g_qe_jobs = 0;
  if (g_parse_pool != NULL) {
    lang_par_pool_free(g_parse_pool);
    g_parse_pool = NULL;
  }
  g_parse_pool_jobs = 0;
  for (size_t i = 0; i < g_qnodes_n; i++) {
    free(g_qnodes[i]->path);
    free(g_qnodes[i]->out_diags);
    free(g_qnodes[i]);
  }
  free(g_qnodes);
  g_qnodes = NULL;
  g_qnodes_n = 0;
  g_qnodes_cap = 0;
  g_next_tag = 0;
  g_eval_seq = 0;
  g_requested_jobs = 1u;
}

static QDriveNode *qnode_find(const char *path) {
  for (size_t i = 0; i < g_qnodes_n; i++) {
    if (strcmp(g_qnodes[i]->path, path) == 0) {
      return g_qnodes[i];
    }
  }
  return NULL;
}

static int qnode_key_used(QeKey key) {
  for (size_t i = 0; i < g_qnodes_n; i++) {
    if (g_qnodes[i]->key == key) {
      return 1;
    }
  }
  return 0;
}

static QDriveNode *qnode_ensure(const char *path) {
  QDriveNode *n = qnode_find(path);
  if (n != NULL) {
    return n;
  }
  if (g_qnodes_n == g_qnodes_cap) {
    size_t ncap = g_qnodes_cap == 0 ? 16u : g_qnodes_cap * 2u;
    QDriveNode **nn =
        (QDriveNode **)realloc(g_qnodes, ncap * sizeof(QDriveNode *));
    if (nn == NULL) {
      return NULL;
    }
    g_qnodes = nn;
    g_qnodes_cap = ncap;
  }
  n = (QDriveNode *)calloc(1, sizeof(QDriveNode));
  if (n == NULL) {
    return NULL;
  }
  n->path = xstrdup(path);
  if (n->path == NULL) {
    free(n);
    return NULL;
  }
  unsigned char digest[32];
  sha256_buf(path, strlen(path), digest);
  QeKey key = load_le64(digest);
  uint64_t salt = 1u;
  while (qnode_key_used(key)) {
    key = qe_mix(key ^ salt);
    salt++;
  }
  uint32_t tag = g_next_tag + 1u;
  if (tag == 0u) {
    free(n->path);
    free(n);
    return NULL;
  }
  g_next_tag = tag;
  n->key = key;
  n->input_tag = tag;
  g_qnodes[g_qnodes_n++] = n;
  return n;
}

static void qnode_set_outcome(QDriveNode *n, const unsigned char iface[32],
                              const LangDiag *diags, size_t n_diags) {
  memcpy(n->iface_hash, iface, 32);
  n->has_outcome = 1;
  free(n->out_diags);
  n->out_diags = NULL;
  n->n_out_diags = 0;
  if (n_diags == 0 || diags == NULL) {
    return;
  }
  n->out_diags = (LangDiag *)calloc(n_diags, sizeof(LangDiag));
  if (n->out_diags == NULL) {
    return;
  }
  memcpy(n->out_diags, diags, n_diags * sizeof(LangDiag));
  n->n_out_diags = n_diags;
}

static void module_apply_outcome(Module *m, const QDriveNode *n) {
  memcpy(m->iface_hash, n->iface_hash, 32);
  diaglist_free(&m->diags);
  if (n->n_out_diags == 0 || n->out_diags == NULL) {
    return;
  }
  for (size_t i = 0; i < n->n_out_diags; i++) {
    LangDiag d = n->out_diags[i];
    d.has_error = 1;
    (void)snprintf(d.file, sizeof(d.file), "%s", m->path);
    (void)diaglist_push(&m->diags, &d);
  }
}

/* Input version = content hash + imported interface hashes. An unchanged
 * public interface cuts off invalidation at the module boundary. */
static uint64_t query_input_version(const Module *m) {
  Sha256 s;
  sha256_init(&s);
  const char *tag = "LDR-QIN-v1\n";
  sha256_update(&s, tag, strlen(tag));
  sha256_update(&s, m->content_hash, 32);
  sha256_update(&s, m->eval_dep_hash, 32);
  sha256_update(&s, m->path, strlen(m->path));
  unsigned char out[32];
  sha256_final(&s, out);
  return load_le64(out);
}

static uint64_t drive_module_query(Qe *q, void *ud) {
  QDriveNode *n = (QDriveNode *)ud;
  Module *m = n->cur;
  Run *run = n->run;
  if (m == NULL || run == NULL) {
    return 0;
  }
  (void)qe_input(q, n->input_tag);
  int cached = 0;
  module_evaluate(m, m->eval_dep_hash, &cached);
  qnode_set_outcome(n, m->iface_hash, m->diags.items, m->diags.n);
  n->last_body_seq = g_eval_seq;
  n->last_body_cached = cached;
  return iface_hash64(m->iface_hash);
}

static void append_driver_diag(Run *run, const char *code, const char *msg) {
  LangSpan sp;
  memset(&sp, 0, sizeof(sp));
  sp.line = 1;
  sp.column = 1;
  sp.end_line = 1;
  sp.end_column = 1;
  LangDiag d;
  lang_diag_init(&d);
  (void)lang_diag_set(&d, code, "<driver>", sp, "%s", msg);
  (void)diaglist_push(&run->extra, &d);
}

static void run_eval_modules(Run *run) {
  if (run->n_mods == 0) {
    return;
  }
  Qe *qe = driver_qe_ensure();
  if (qe == NULL) {
    append_driver_diag(run, "E0001",
                       "out of memory while creating query engine");
    return;
  }
  qe_stats_reset(qe);
  g_eval_seq++;
  if (g_eval_seq == 0) {
    g_eval_seq = 1;
  }
  QeRequest *roots =
      (QeRequest *)calloc(run->n_mods, sizeof(QeRequest));
  if (roots == NULL) {
    append_driver_diag(run, "E0001",
                       "out of memory while scheduling module queries");
    return;
  }
  int persist_active = 0;
  if (run->store_active && run->store != NULL) {
    if (qe_persist_attach(qe, run->store, "driver-modules-v1") != 0) {
      free(roots);
      append_driver_diag(run, "E0001",
                         "cannot attach persistent query graph");
      return;
    }
    QePersistStats pload;
    memset(&pload, 0, sizeof(pload));
    if (qe_persist_load(qe, &pload) < 0) {
      qe_persist_detach(qe);
      free(roots);
      append_driver_diag(run, "E0001",
                         "cannot read persistent query graph");
      return;
    }
    persist_active = 1;
  }
  for (size_t i = 0; i < run->n_mods; i++) {
    Module *m = run->mods[i];
    QDriveNode *qn = qnode_ensure(m->path);
    if (qn == NULL) {
      if (persist_active) {
        qe_persist_detach(qe);
      }
      free(roots);
      append_driver_diag(run, "E0001",
                         "out of memory while interning module query");
      return;
    }
    m->qnode = qn;
    qn->cur = m;
    qn->run = run;
    qn->last_body_seq = 0;
    qn->last_body_cached = 0;
    compute_dep_hash(run, m, m->eval_dep_hash);
    qe_set_input(qe, qn->input_tag, query_input_version(m));
    if (!m->has_cached ||
        memcmp(m->cached_dep_hash, m->eval_dep_hash, 32) != 0) {
      qe_invalidate(qe, qn->key);
    }
    roots[i].key = qn->key;
    roots[i].fn = drive_module_query;
    roots[i].ud = qn;
    roots[i].kind = DRIVER_QE_KIND;
    roots[i].version = DRIVER_QE_VERSION;
  }
  uint64_t failures = qe_eval_roots(qe, roots, run->n_mods, NULL);
  free(roots);
  QeStats qs = qe_stats(qe);
  run->stats.query_hits = qs.hits;
  run->stats.query_recomputed = qs.recomputed;
  run->stats.query_early_cutoffs = qs.early_cutoffs;
  run->stats.query_threads = (uint64_t)qe_threads(qe);
  run->stats.query_cancelled = qs.cancelled;
  run->stats.query_steals = qs.steals;
  run->stats.query_help_waits = qs.help_waits;
  run->stats.query_help_tasks = qs.help_tasks;
  if (failures != 0) {
    append_driver_diag(run, "E0000",
                       "query evaluation failed for one or more modules");
  }
  for (size_t i = 0; i < run->n_mods; i++) {
    Module *m = run->mods[i];
    QDriveNode *qn = m->qnode;
    int body_ran = qn != NULL && qn->last_body_seq == g_eval_seq;
    if (qn != NULL && (body_ran || qn->has_outcome)) {
      module_apply_outcome(m, qn);
    } else if (!m->has_cached ||
               memcmp(m->cached_dep_hash, m->eval_dep_hash, 32) != 0) {
      append_driver_diag(run, "E0001",
                         "query cache hit without materialized module outcome");
    }
    if (body_ran && qn != NULL && !qn->last_body_cached) {
      m->checked_now = 1;
      run->stats.files_checked++;
    } else {
      m->from_cache = 1;
      run->stats.files_cached++;
    }
  }
  for (size_t i = 0; i < run->n_mods; i++) {
    Module *m = run->mods[i];
    if (m->checked_now) {
      cache_store_result(run, m, m->eval_dep_hash);
    }
  }
  if (persist_active) {
    QePersistStats psave;
    memset(&psave, 0, sizeof(psave));
    if (qe_persist_save(qe, &psave) != 0 || psave.write_errors != 0) {
      append_driver_diag(run, "E0001",
                         "cannot persist query graph metadata");
    }
    qe_persist_detach(qe);
  }
  for (size_t i = 0; i < run->n_mods; i++) {
    Module *m = run->mods[i];
    if (m->qnode != NULL) {
      m->qnode->cur = NULL;
      m->qnode->run = NULL;
      m->qnode = NULL;
    }
  }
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
  int lrc = lang_program_load_source_jobs(
      canon, (const char *)root_mod->src, root_mod->src_len,
      g_requested_jobs, &prog, &ldiag);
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
    run_eval_modules(run);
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

/* Check whether an external dependency package is present in the offline
 * cache or vendor tree under root. */
static int driver_offline_dep_present(const char *root, const char *name) {
  if (root == NULL || name == NULL) {
    return 0;
  }
  char *cache = path_join(root, ".lang/pkg");
  char *cached = cache != NULL ? path_join(cache, name) : NULL;
  int found = cached != NULL && is_dir_path(cached);
  free(cached);
  free(cache);
  if (found) {
    return 1;
  }
  char *vendor = path_join(root, "vendor");
  char *vend = vendor != NULL ? path_join(vendor, name) : NULL;
  found = vend != NULL && is_dir_path(vend);
  free(vend);
  free(vendor);
  return found;
}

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
  if (has_manifest) {
    char werr[512];
    werr[0] = '\0';
    int ws_root_flag = 0;
    if (!lang_pkg_workspace_info(root, &run->workspace_root, &ws_root_flag,
                                 &run->ws_members, &run->n_ws_members, werr,
                                 sizeof(werr))) {
      fprintf(stderr, "lang: error: %s\n", werr);
      manifest_free(&manifest);
      free(mpath);
      free(root);
      run->root = NULL;
      return 1;
    }
    (void)ws_root_flag;
    for (size_t di = 0; di < manifest.n_deps; di++) {
      const ManifestDep *dep = &manifest.deps[di];
      if (dep->git == NULL && dep->version_req == NULL) {
        continue;
      }
      int present = driver_offline_dep_present(root, dep->name);
      if (!present && run->workspace_root != NULL &&
          strcmp(run->workspace_root, root) != 0) {
        present = driver_offline_dep_present(run->workspace_root, dep->name);
      }
      if (!present) {
        fprintf(stderr,
                "lang: error: %s dependency '%s' needs fetch: not present in "
                ".lang/pkg or vendor (build/check/test never access the "
                "network; run `lang pkg fetch` first)\n",
                dep->version_req != NULL ? "registry" : "git", dep->name);
        manifest_free(&manifest);
        free(mpath);
        free(root);
        run->root = NULL;
        return 1;
      }
    }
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
  {
    ScanCtx sctx;
    memset(&sctx, 0, sizeof(sctx));
    sctx.root = root;
    sctx.policy = pkg->manifest.symlink_policy;
    char serr[512];
    serr[0] = '\0';
    const char *start_dir = is_dir_path(scan_root) ? scan_root : root;
    int sok = scan_lore_dir(&sctx, start_dir, &roots, serr, sizeof(serr));
    while (sctx.depth > 0) {
      scan_pop_dir(&sctx);
    }
    if (!sok) {
      fprintf(stderr, "lang: error: %s\n", serr);
      free(scan_root);
      strlist_free(&roots);
      free(mpath);
      run_finish_store(run);
      return 1;
    }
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
    run_eval_modules(run);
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
  driver_query_reset();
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

void lang_driver_set_no_cache(int no_cache) {
  g_no_cache = no_cache != 0;
}

int lang_check_path(const char *path, int json) {
  return lang_check_path_jobs(path, json, 1u);
}

int lang_check_path_jobs(const char *path, int json, unsigned jobs) {
  return lang_check_path_jobs_opts(path, json, jobs, g_no_cache);
}

int lang_check_path_jobs_opts(const char *path, int json, unsigned jobs,
                              int no_cache) {
  if (jobs < 1u) {
    jobs = 1u;
  }
  g_requested_jobs = jobs;
  g_no_cache = no_cache != 0;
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
