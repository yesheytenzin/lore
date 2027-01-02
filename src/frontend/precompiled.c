#define _POSIX_C_SOURCE 200809L

#include "precompiled.h"

#include "ast_codec.h"
#include "hash.h"
#include "iface.h"
#include "parser.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef LANG_VERSION
#define LANG_VERSION "0.0.1-scaffold"
#endif

#define LPH_MAGIC "LOREPHC1"
#define LPH_VERSION 1u
#define LPH_HEADER_SIZE 128u
#define LPH_MAX_FILE (64u * 1024u * 1024u)
#define LPH_MAX_COUNT 0x00100000u
#define LPH_MAX_STRING (16u * 1024u * 1024u)

typedef enum ArtifactState {
  ART_UNLOADED = 0,
  ART_OK = 1,
  ART_MISSING = 2,
  ART_STALE = 3,
  ART_CORRUPT = 4
} ArtifactState;

typedef struct PreEntry {
  char *module;
  unsigned char content_sha[32];
  unsigned char iface_sha[32];
  unsigned char ast_sha[32];
  char *interface_text;
  size_t interface_len;
  char **exports;
  char **export_kinds;
  size_t n_exports;
  size_t n_export_kinds;
  char **types;
  size_t n_types;
  char **imports;
  size_t n_imports;
  char **effects;
  size_t n_effects;
  char **derives;
  size_t n_derives;
  unsigned char *ast_data;
  size_t ast_len;
  int owns_ast;
} PreEntry;

typedef struct PreArtifact {
  unsigned char *file_buf;
  size_t file_len;
  PreEntry *entries;
  size_t n_entries;
  unsigned char payload_sha[32];
  char compiler_hash[65];
} PreArtifact;

typedef struct ReceiptEntry {
  char *module;
  char *status;
  unsigned char content_sha[32];
  unsigned char iface_sha[32];
  size_t exports;
  size_t imports;
  size_t effects;
  size_t derives;
} ReceiptEntry;

typedef struct PStrBuf {
  char *data;
  size_t len;
  size_t cap;
  int oom;
} PStrBuf;

typedef struct PBuf {
  unsigned char *data;
  size_t len;
  size_t cap;
  int oom;
} PBuf;

static atomic_flag g_lock = ATOMIC_FLAG_INIT;
static int g_enabled = 1;
static char *g_cache_path = NULL;
static ArtifactState g_art_state = ART_UNLOADED;
static char *g_loaded_path = NULL;
static char *g_loaded_compiler = NULL;
static PreArtifact g_art;
static uint64_t g_lookups = 0;
static uint64_t g_hits = 0;
static uint64_t g_misses = 0;
static uint64_t g_stale = 0;
static uint64_t g_corrupt = 0;
static uint64_t g_disabled = 0;
static uint64_t g_rebuilt = 0;
static ReceiptEntry *g_receipts = NULL;
static size_t g_n_receipts = 0;
static size_t g_cap_receipts = 0;
static int g_atexit_registered = 0;
static char g_compiler_hex[65];
static int g_compiler_hex_ready = 0;

static void lock_acquire(void) {
  while (atomic_flag_test_and_set_explicit(&g_lock, memory_order_acquire)) {
  }
}

static void lock_release(void) {
  atomic_flag_clear_explicit(&g_lock, memory_order_release);
}

/* ---- small helpers ---------------------------------------------------- */

static char *dup_str(const char *s) {
  if (s == NULL) {
    return NULL;
  }
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1u);
  if (out != NULL) {
    memcpy(out, s, n + 1u);
  }
  return out;
}

static void hex_encode(const unsigned char *bytes, size_t n, char *out) {
  static const char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) {
    out[i * 2u] = digits[(bytes[i] >> 4) & 0x0fu];
    out[i * 2u + 1u] = digits[bytes[i] & 0x0fu];
  }
  out[n * 2u] = '\0';
}

static int is_disable_token(const char *s) {
  if (s == NULL) {
    return 0;
  }
  return strcmp(s, "0") == 0 || strcmp(s, "false") == 0 ||
         strcmp(s, "off") == 0 || strcmp(s, "no") == 0 ||
         strcmp(s, "disabled") == 0 || strcmp(s, "none") == 0;
}

static char *dirname_dup_path(const char *path) {
  const char *slash = strrchr(path, '/');
  if (slash == NULL) {
    return dup_str(".");
  }
  if (slash == path) {
    return dup_str("/");
  }
  size_t n = (size_t)(slash - path);
  char *out = (char *)malloc(n + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, path, n);
  out[n] = '\0';
  return out;
}

static char *path_join2(const char *a, const char *b) {
  if (a == NULL || b == NULL) {
    return NULL;
  }
  size_t na = strlen(a);
  size_t nb = strlen(b);
  int slash = !(na > 0 && a[na - 1u] == '/');
  char *out = (char *)malloc(na + (size_t)slash + nb + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, a, na);
  size_t p = na;
  if (slash) {
    out[p++] = '/';
  }
  memcpy(out + p, b, nb + 1u);
  return out;
}

static int mkdir_p_path(const char *path) {
  if (path == NULL || path[0] == '\0') {
    errno = EINVAL;
    return -1;
  }
  char *tmp = dup_str(path);
  if (tmp == NULL) {
    errno = ENOMEM;
    return -1;
  }
  size_t n = strlen(tmp);
  while (n > 1u && tmp[n - 1u] == '/') {
    tmp[--n] = '\0';
  }
  for (char *p = tmp + 1; *p != '\0'; p++) {
    if (*p != '/') {
      continue;
    }
    *p = '\0';
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
      int saved = errno;
      free(tmp);
      errno = saved;
      return -1;
    }
    *p = '/';
  }
  if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
    int saved = errno;
    free(tmp);
    errno = saved;
    return -1;
  }
  free(tmp);
  return 0;
}

static int write_all_fd(int fd, const unsigned char *data, size_t len) {
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, data + off, len - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (n == 0) {
      errno = EIO;
      return -1;
    }
    off += (size_t)n;
  }
  return 0;
}

static int fsync_fd(int fd) {
  while (fsync(fd) != 0) {
    if (errno == EINTR) {
      continue;
    }
    if (errno == EINVAL || errno == EROFS || errno == ENOTSUP) {
      return 0;
    }
    return -1;
  }
  return 0;
}

static int atomic_write(const char *path, const unsigned char *data,
                        size_t len) {
  char *dir = dirname_dup_path(path);
  if (dir == NULL) {
    errno = ENOMEM;
    return -1;
  }
  if (mkdir_p_path(dir) != 0) {
    int saved = errno;
    free(dir);
    errno = saved;
    return -1;
  }
  size_t plen = strlen(path);
  static const char suffix[] = ".tmp-XXXXXX";
  char *tmpl = (char *)malloc(plen + sizeof(suffix) + 1u);
  if (tmpl == NULL) {
    free(dir);
    errno = ENOMEM;
    return -1;
  }
  memcpy(tmpl, path, plen);
  memcpy(tmpl + plen, suffix, sizeof(suffix));
  int fd = mkstemp(tmpl);
  if (fd < 0) {
    int saved = errno;
    free(tmpl);
    free(dir);
    errno = saved;
    return -1;
  }
  int rc = 0;
  int saved = 0;
  if (write_all_fd(fd, data, len) != 0 || fchmod(fd, 0644) != 0 ||
      fsync_fd(fd) != 0) {
    saved = errno != 0 ? errno : EIO;
    rc = -1;
  }
  if (close(fd) != 0 && rc == 0) {
    saved = errno != 0 ? errno : EIO;
    rc = -1;
  }
  if (rc == 0 && rename(tmpl, path) != 0) {
    saved = errno != 0 ? errno : EIO;
    rc = -1;
  }
  if (rc != 0) {
    (void)unlink(tmpl);
    errno = saved;
  }
  free(tmpl);
  free(dir);
  return rc;
}

static unsigned char *read_bounded(const char *path, size_t max_len,
                                   size_t *out_len, int *out_missing) {
  *out_len = 0;
  if (out_missing != NULL) {
    *out_missing = 0;
  }
  struct stat st;
  if (lstat(path, &st) != 0) {
    if (out_missing != NULL && errno == ENOENT) {
      *out_missing = 1;
    }
    return NULL;
  }
  if (!S_ISREG(st.st_mode) || st.st_size < 0 ||
      (unsigned long long)st.st_size > (unsigned long long)max_len) {
    return NULL;
  }
  size_t len = (size_t)st.st_size;
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    if (out_missing != NULL && errno == ENOENT) {
      *out_missing = 1;
    }
    return NULL;
  }
  unsigned char *buf = (unsigned char *)malloc(len == 0 ? 1u : len);
  if (buf == NULL) {
    (void)close(fd);
    return NULL;
  }
  size_t off = 0;
  while (off < len) {
    ssize_t n = read(fd, buf + off, len - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      free(buf);
      (void)close(fd);
      return NULL;
    }
    if (n == 0) {
      free(buf);
      (void)close(fd);
      return NULL;
    }
    off += (size_t)n;
  }
  if (close(fd) != 0) {
    free(buf);
    return NULL;
  }
  *out_len = len;
  return buf;
}

/* ---- deterministic byte / string buffers ----------------------------- */

static int pb_reserve(PBuf *b, size_t extra) {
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
  size_t ncap = b->cap == 0 ? 1024u : b->cap;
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

static void pb_bytes(PBuf *b, const void *data, size_t len) {
  if (len == 0 || !pb_reserve(b, len)) {
    return;
  }
  memcpy(b->data + b->len, data, len);
  b->len += len;
}

static void pb_u32(PBuf *b, uint32_t v) {
  unsigned char x[4];
  x[0] = (unsigned char)(v & 0xffu);
  x[1] = (unsigned char)((v >> 8) & 0xffu);
  x[2] = (unsigned char)((v >> 16) & 0xffu);
  x[3] = (unsigned char)((v >> 24) & 0xffu);
  pb_bytes(b, x, sizeof(x));
}


static void pb_str(PBuf *b, const char *s, size_t n) {
  if (n > LPH_MAX_STRING) {
    b->oom = 1;
    return;
  }
  pb_u32(b, (uint32_t)n);
  if (n > 0) {
    pb_bytes(b, s, n);
  }
}

static void pb_cstr(PBuf *b, const char *s) {
  pb_str(b, s != NULL ? s : "", s != NULL ? strlen(s) : 0);
}

static uint32_t get_le32(const unsigned char *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint64_t get_le64(const unsigned char *p) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 8u; i++) {
    v |= ((uint64_t)p[i]) << (8u * i);
  }
  return v;
}

static void set_le32(unsigned char *p, uint32_t v) {
  p[0] = (unsigned char)(v & 0xffu);
  p[1] = (unsigned char)((v >> 8) & 0xffu);
  p[2] = (unsigned char)((v >> 16) & 0xffu);
  p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static void set_le64(unsigned char *p, uint64_t v) {
  for (unsigned i = 0; i < 8u; i++) {
    p[i] = (unsigned char)((v >> (8u * i)) & 0xffu);
  }
}

static void psb_append(PStrBuf *b, const char *s, size_t n) {
  if (b->oom || n > SIZE_MAX - b->len - 1u) {
    b->oom = 1;
    return;
  }
  size_t need = b->len + n + 1u;
  if (need > b->cap) {
    size_t ncap = b->cap == 0 ? 256u : b->cap;
    while (ncap < need) {
      if (ncap > SIZE_MAX / 2u) {
        ncap = need;
        break;
      }
      ncap *= 2u;
    }
    char *nd = (char *)realloc(b->data, ncap);
    if (nd == NULL) {
      b->oom = 1;
      return;
    }
    b->data = nd;
    b->cap = ncap;
  }
  if (n > 0) {
    memcpy(b->data + b->len, s, n);
  }
  b->len += n;
  b->data[b->len] = '\0';
}

static void psb_cstr(PStrBuf *b, const char *s) {
  psb_append(b, s, strlen(s));
}

static void psb_u64(PStrBuf *b, uint64_t v) {
  char tmp[32];
  int n = snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long)v);
  if (n > 0) {
    psb_append(b, tmp, (size_t)n);
  }
}

/* ---- compiler hash ---------------------------------------------------- */

static void compute_compiler_hash(char out[65]) {
  if (g_compiler_hex_ready) {
    memcpy(out, g_compiler_hex, 65u);
    return;
  }
  LangHash h;
  lang_hash_init(&h);
  const char *tag = "LORE-COMPILER-v1\n";
  lang_hash_update(&h, tag, strlen(tag));
  int hashed = 0;
  int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
  if (fd >= 0) {
    unsigned char buf[65536];
    for (;;) {
      ssize_t n = read(fd, buf, sizeof(buf));
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }
      if (n == 0) {
        hashed = 1;
        break;
      }
      lang_hash_update(&h, buf, (size_t)n);
    }
    (void)close(fd);
  }
  if (!hashed) {
    lang_hash_update(&h, LANG_VERSION, strlen(LANG_VERSION));
    const char *codec = "AST-CODEC-v1";
    lang_hash_update(&h, codec, strlen(codec));
  }
  unsigned char digest[32];
  lang_hash_final(&h, digest);
  hex_encode(digest, 32, g_compiler_hex);
  g_compiler_hex_ready = 1;
  memcpy(out, g_compiler_hex, 65u);
}

/* ---- metadata extraction --------------------------------------------- */

static const char *item_kind_name(LangItemKind kind) {
  switch (kind) {
  case LANG_ITEM_FN:
    return "fn";
  case LANG_ITEM_STRUCT:
    return "struct";
  case LANG_ITEM_ENUM:
    return "enum";
  case LANG_ITEM_TRAIT:
    return "trait";
  case LANG_ITEM_IMPL:
    return "impl";
  case LANG_ITEM_TYPE:
    return "type";
  case LANG_ITEM_CONST:
    return "const";
  case LANG_ITEM_GLOBAL:
    return "global";
  case LANG_ITEM_EXTERN:
    return "extern";
  case LANG_ITEM_DROP:
    return "drop";
  case LANG_ITEM_TEST:
    return "test";
  case LANG_ITEM_SERVICE:
    return "service";
  case LANG_ITEM_PROVIDER:
    return "provider";
  }
  return "unknown";
}

static void path_text(const LangNamePath *p, PStrBuf *out) {
  for (size_t i = 0; i < p->count; i++) {
    if (i > 0) {
      psb_cstr(out, "::");
    }
    psb_cstr(out, p->parts != NULL && p->parts[i] != NULL ? p->parts[i]
                                                           : "?");
  }
}

static int list_push(char ***items, size_t *n, size_t *cap, const char *s) {
  if (*n == *cap) {
    size_t ncap = *cap == 0 ? 8u : *cap * 2u;
    char **grown = (char **)realloc(*items, ncap * sizeof(char *));
    if (grown == NULL) {
      return -1;
    }
    *items = grown;
    *cap = ncap;
  }
  char *copy = dup_str(s != NULL ? s : "");
  if (copy == NULL) {
    return -1;
  }
  (*items)[(*n)++] = copy;
  return 0;
}

static void free_list(char **items, size_t n) {
  for (size_t i = 0; i < n; i++) {
    free(items[i]);
  }
  free(items);
}

static void type_text(const LangType *t, PStrBuf *out) {
  char tmp[256];
  lang_type_format(t, tmp, sizeof(tmp));
  psb_cstr(out, tmp);
}

static int meta_from_module(const LangModule *mod, PreEntry *e) {
  memset(e, 0, sizeof(*e));
  e->interface_text = lang_module_interface_text(mod, &e->interface_len);
  if (e->interface_text == NULL) {
    return -1;
  }
  size_t cap_e = 0;
  size_t cap_k = 0;
  size_t cap_t = 0;
  size_t cap_i = 0;
  size_t cap_f = 0;
  size_t cap_d = 0;
  for (size_t i = 0; i < mod->n_imports; i++) {
    const LangImport *imp = &mod->imports[i];
    PStrBuf b;
    memset(&b, 0, sizeof(b));
    path_text(&imp->path, &b);
    if (imp->is_wildcard) {
      psb_cstr(&b, "::*");
    }
    if (b.oom || list_push(&e->imports, &e->n_imports, &cap_i,
                           b.data != NULL ? b.data : "") != 0) {
      free(b.data);
      return -1;
    }
    free(b.data);
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL || !it->is_pub || it->kind == LANG_ITEM_TEST) {
      continue;
    }
    const char *name = it->name != NULL ? it->name : "?";
    if (list_push(&e->exports, &e->n_exports, &cap_e, name) != 0 ||
        list_push(&e->export_kinds, &e->n_export_kinds, &cap_k,
                  item_kind_name(it->kind)) != 0) {
      return -1;
    }
    if (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM ||
        it->kind == LANG_ITEM_TYPE) {
      PStrBuf tb;
      memset(&tb, 0, sizeof(tb));
      psb_cstr(&tb, item_kind_name(it->kind));
      psb_cstr(&tb, " ");
      psb_cstr(&tb, name);
      if (it->kind == LANG_ITEM_STRUCT) {
        psb_cstr(&tb, "{");
        for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
          if (f > 0) {
            psb_cstr(&tb, ";");
          }
          const LangField *fd = &it->as.struct_decl.fields[f];
          psb_cstr(&tb, fd->name != NULL ? fd->name : "?");
          psb_cstr(&tb, ":");
          type_text(fd->type, &tb);
        }
        psb_cstr(&tb, "}");
      } else if (it->kind == LANG_ITEM_ENUM) {
        psb_cstr(&tb, "{");
        for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
          if (v > 0) {
            psb_cstr(&tb, ";");
          }
          const LangVariant *vr = &it->as.enum_decl.variants[v];
          psb_cstr(&tb, vr->name != NULL ? vr->name : "?");
          if (vr->n_payload > 0) {
            psb_cstr(&tb, "(");
            for (size_t p = 0; p < vr->n_payload; p++) {
              if (p > 0) {
                psb_cstr(&tb, ",");
              }
              type_text(vr->payload[p], &tb);
            }
            psb_cstr(&tb, ")");
          }
        }
        psb_cstr(&tb, "}");
      } else {
        psb_cstr(&tb, "=");
        type_text(it->as.type_decl.type, &tb);
      }
      if (tb.oom ||
          list_push(&e->types, &e->n_types, &cap_t,
                    tb.data != NULL ? tb.data : "") != 0) {
        free(tb.data);
        return -1;
      }
      free(tb.data);
    }
    if ((it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM) &&
        (it->derive_copy || it->derive_eq)) {
      PStrBuf db;
      memset(&db, 0, sizeof(db));
      psb_cstr(&db, name);
      psb_cstr(&db, ":");
      if (it->derive_copy) {
        psb_cstr(&db, "Copy");
      }
      if (it->derive_copy && it->derive_eq) {
        psb_cstr(&db, ",");
      }
      if (it->derive_eq) {
        psb_cstr(&db, "Eq");
      }
      if (db.oom ||
          list_push(&e->derives, &e->n_derives, &cap_d,
                    db.data != NULL ? db.data : "") != 0) {
        free(db.data);
        return -1;
      }
      free(db.data);
    }
    if (it->kind == LANG_ITEM_FN) {
      for (size_t k = 0; k < it->as.fn.n_needs; k++) {
        PStrBuf eb;
        memset(&eb, 0, sizeof(eb));
        psb_cstr(&eb, name);
        psb_cstr(&eb, " needs ");
        path_text(&it->as.fn.needs[k], &eb);
        if (eb.oom ||
            list_push(&e->effects, &e->n_effects, &cap_f,
                      eb.data != NULL ? eb.data : "") != 0) {
          free(eb.data);
          return -1;
        }
        free(eb.data);
      }
    }
  }
  return 0;
}

static void meta_free(PreEntry *e) {
  free(e->module);
  free(e->interface_text);
  free_list(e->exports, e->n_exports);
  free_list(e->export_kinds, e->n_export_kinds);
  free_list(e->types, e->n_types);
  free_list(e->imports, e->n_imports);
  free_list(e->effects, e->n_effects);
  free_list(e->derives, e->n_derives);
  if (e->owns_ast) {
    free(e->ast_data);
  }
  memset(e, 0, sizeof(*e));
}

static int lists_equal(char *const *a, size_t na, char *const *b,
                       size_t nb) {
  if (na != nb) {
    return 0;
  }
  for (size_t i = 0; i < na; i++) {
    if (strcmp(a[i], b[i]) != 0) {
      return 0;
    }
  }
  return 1;
}


/* ---- artifact serialization / parsing -------------------------------- */

static void free_artifact(PreArtifact *art) {
  if (art == NULL) {
    return;
  }
  for (size_t i = 0; i < art->n_entries; i++) {
    meta_free(&art->entries[i]);
  }
  free(art->entries);
  free(art->file_buf);
  memset(art, 0, sizeof(*art));
}

static void pb_list(PBuf *b, char *const *items, size_t n) {
  if (n > LPH_MAX_COUNT) {
    b->oom = 1;
    return;
  }
  pb_u32(b, (uint32_t)n);
  for (size_t i = 0; i < n; i++) {
    pb_cstr(b, items[i]);
  }
}

static int encode_entry_payload(PBuf *b, const PreEntry *e) {
  size_t mlen = strlen(e->module);
  if (mlen == 0 || mlen > 4096u) {
    return -1;
  }
  pb_str(b, e->module, mlen);
  pb_bytes(b, e->content_sha, 32);
  pb_bytes(b, e->iface_sha, 32);
  pb_bytes(b, e->ast_sha, 32);
  if (e->ast_len > LPH_MAX_FILE) {
    return -1;
  }
  pb_u32(b, (uint32_t)e->ast_len);
  pb_bytes(b, e->ast_data, e->ast_len);
  pb_str(b, e->interface_text, e->interface_len);
  pb_list(b, e->exports, e->n_exports);
  pb_list(b, e->export_kinds, e->n_export_kinds);
  pb_list(b, e->types, e->n_types);
  pb_list(b, e->imports, e->n_imports);
  pb_list(b, e->effects, e->n_effects);
  pb_list(b, e->derives, e->n_derives);
  return b->oom ? -1 : 0;
}

/* Decode a single entry from payload; advances *pos. `owned` is 0 for loaded
 * artifact slices (ast pointer points into file_buf). */
static int decode_entry_payload(const unsigned char *data, size_t len,
                                size_t *pos, PreEntry *e, int owned) {
  memset(e, 0, sizeof(*e));
  size_t p = *pos;
  if (p > len || len - p < 4u) {
    return -1;
  }
  uint32_t mlen = get_le32(data + p);
  p += 4u;
  if (mlen == 0 || mlen > 4096u || mlen > len - p) {
    return -1;
  }
  if (memchr(data + p, 0, mlen) != NULL || data[p] == '/') {
    return -1;
  }
  for (size_t i = 0; i + 1u < mlen; i++) {
    if (data[p + i] == '.' && data[p + i + 1u] == '.') {
      return -1;
    }
  }
  e->module = (char *)malloc((size_t)mlen + 1u);
  if (e->module == NULL) {
    return -1;
  }
  memcpy(e->module, data + p, mlen);
  e->module[mlen] = '\0';
  p += mlen;
  if (len - p < 32u + 32u + 32u + 4u) {
    goto fail;
  }
  memcpy(e->content_sha, data + p, 32);
  p += 32u;
  memcpy(e->iface_sha, data + p, 32);
  p += 32u;
  memcpy(e->ast_sha, data + p, 32);
  p += 32u;
  uint32_t alen = get_le32(data + p);
  p += 4u;
  if ((size_t)alen > len - p) {
    goto fail;
  }
  e->ast_data = (unsigned char *)(uintptr_t)(data + p);
  e->ast_len = alen;
  e->owns_ast = 0;
  (void)owned;
  p += alen;
  if (len - p < 4u) {
    goto fail;
  }
  uint32_t ilen = get_le32(data + p);
  p += 4u;
  if (ilen > LPH_MAX_STRING || (size_t)ilen > len - p) {
    goto fail;
  }
  e->interface_text = (char *)malloc((size_t)ilen + 1u);
  if (e->interface_text == NULL) {
    goto fail;
  }
  if (ilen > 0) {
    memcpy(e->interface_text, data + p, ilen);
  }
  e->interface_text[ilen] = '\0';
  e->interface_len = ilen;
  p += ilen;
  struct {
    char ***items;
    size_t *n;
  } lists[6] = {
      {&e->exports, &e->n_exports},
      {&e->export_kinds, &e->n_export_kinds},
      {&e->types, &e->n_types},
      {&e->imports, &e->n_imports},
      {&e->effects, &e->n_effects},
      {&e->derives, &e->n_derives},
  };
  for (size_t li = 0; li < 6u; li++) {
    if (len - p < 4u) {
      goto fail;
    }
    uint32_t n = get_le32(data + p);
    p += 4u;
    if (n > LPH_MAX_COUNT) {
      goto fail;
    }
    size_t cap = 0;
    for (size_t i = 0; i < (size_t)n; i++) {
      if (len - p < 4u) {
        goto fail;
      }
      uint32_t sl = get_le32(data + p);
      p += 4u;
      if (sl > LPH_MAX_STRING || (size_t)sl > len - p) {
        goto fail;
      }
      if (memchr(data + p, 0, sl) != NULL) {
        goto fail;
      }
      char *s = (char *)malloc((size_t)sl + 1u);
      if (s == NULL) {
        goto fail;
      }
      if (sl > 0) {
        memcpy(s, data + p, sl);
      }
      s[sl] = '\0';
      p += sl;
      if (list_push(lists[li].items, lists[li].n, &cap, s) != 0) {
        free(s);
        goto fail;
      }
      free(s);
    }
  }
  *pos = p;
  return 0;

fail:
  meta_free(e);
  return -1;
}

/* Parse an artifact file buffer into PreArtifact. Returns ART_OK,
 * ART_MISSING (not used here), ART_STALE (version/compiler mismatch), or
 * ART_CORRUPT. */
static ArtifactState parse_artifact(const unsigned char *buf, size_t len,
                                    const char *compiler_hash,
                                    PreArtifact *art) {
  memset(art, 0, sizeof(*art));
  if (len < LPH_HEADER_SIZE || memcmp(buf, LPH_MAGIC, 8) != 0) {
    return ART_CORRUPT;
  }
  uint32_t version = get_le32(buf + 8u);
  uint32_t header_size = get_le32(buf + 12u);
  uint64_t payload_len = get_le64(buf + 16u);
  uint32_t reserved = get_le32(buf + 24u);
  if (header_size != LPH_HEADER_SIZE || version != LPH_VERSION) {
    return ART_STALE;
  }
  if (reserved != 0) {
    return ART_CORRUPT;
  }
  if (memcmp(buf + 28u, compiler_hash, 64u) != 0) {
    return ART_STALE;
  }
  for (size_t i = 28u; i < 92u; i++) {
    unsigned char c = buf[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
      return ART_CORRUPT;
    }
  }
  uint32_t n_entries = get_le32(buf + 92u);
  if (n_entries > LPH_MAX_COUNT) {
    return ART_CORRUPT;
  }
  if (payload_len > (uint64_t)(len - LPH_HEADER_SIZE) ||
      (size_t)payload_len != len - LPH_HEADER_SIZE) {
    return ART_CORRUPT;
  }
  unsigned char digest[32];
  lang_hash_buf(buf + LPH_HEADER_SIZE, (size_t)payload_len, digest);
  /* Payload digest field is bytes 96..? layout fixed below:
   * 0 magic8, 8 version4, 12 header_size4, 16 payload_len8,
   * 24 reserved4, 28 compiler_hash64, 92 entry_count4, 96 payload_sha32,
   * 128 end. */
  if (memcmp(digest, buf + 96u, 32) != 0) {
    return ART_CORRUPT;
  }
  memcpy(art->compiler_hash, compiler_hash, 64u);
  art->compiler_hash[64] = '\0';
  memcpy(art->payload_sha, digest, 32);
  art->file_len = len;
  /* Keep a pointer to the file buffer; caller transfers ownership by
   * duplicating? We copy the whole buffer to own it. */
  art->file_buf = (unsigned char *)malloc(len);
  if (art->file_buf == NULL) {
    return ART_CORRUPT;
  }
  memcpy(art->file_buf, buf, len);
  const unsigned char *base = art->file_buf;
  const unsigned char *payload = base + LPH_HEADER_SIZE;
  if (n_entries > 0) {
    art->entries = (PreEntry *)calloc(n_entries, sizeof(PreEntry));
    if (art->entries == NULL) {
      free_artifact(art);
      return ART_CORRUPT;
    }
  }
  art->n_entries = n_entries;
  size_t pos = 0;
  for (size_t i = 0; i < n_entries; i++) {
    if (decode_entry_payload(payload, (size_t)payload_len, &pos,
                             &art->entries[i], 0) != 0) {
      free_artifact(art);
      return ART_CORRUPT;
    }
    if (i > 0 && strcmp(art->entries[i - 1].module,
                        art->entries[i].module) >= 0) {
      free_artifact(art);
      return ART_CORRUPT;
    }
    if (art->entries[i].n_exports != art->entries[i].n_export_kinds) {
      free_artifact(art);
      return ART_CORRUPT;
    }
    unsigned char adigest[32];
    lang_hash_buf(art->entries[i].ast_data, art->entries[i].ast_len,
                  adigest);
    if (memcmp(adigest, art->entries[i].ast_sha, 32) != 0) {
      free_artifact(art);
      return ART_CORRUPT;
    }
    unsigned char idigest[32];
    lang_hash_buf(art->entries[i].interface_text,
                  art->entries[i].interface_len, idigest);
    if (memcmp(idigest, art->entries[i].iface_sha, 32) != 0) {
      free_artifact(art);
      return ART_CORRUPT;
    }
  }
  if (pos != (size_t)payload_len) {
    free_artifact(art);
    return ART_CORRUPT;
  }
  return ART_OK;
}

/* Above header uses payload digest at offset 96 and entry count at 92; the
 * writer below must match exactly. */

int lang_precompiled_write_report(const char *path);

/* ---- artifact loading and lookup ------------------------------------- */

void lang_precompiled_default_path(char *buf, size_t cap) {
  if (buf == NULL || cap == 0) {
    return;
  }
  buf[0] = '\0';
  char exe[4096];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);
  if (n > 0) {
    exe[n] = '\0';
    char *dir = dirname_dup_path(exe);
    if (dir != NULL) {
      char *p = path_join2(dir, "cache/stdlib-headers.lph");
      free(dir);
      if (p != NULL) {
        (void)snprintf(buf, cap, "%s", p);
        free(p);
        return;
      }
    }
  }
  (void)snprintf(buf, cap, "build/cache/stdlib-headers.lph");
}

static char *resolve_cache_path(void) {
  if (g_cache_path != NULL && g_cache_path[0] != '\0') {
    return dup_str(g_cache_path);
  }
  const char *env = getenv("LANG_STDLIB_CACHE");
  if (env != NULL && env[0] != '\0' && !is_disable_token(env)) {
    return dup_str(env);
  }
  char def[4096];
  lang_precompiled_default_path(def, sizeof(def));
  return dup_str(def);
}

void lang_precompiled_set_cache_path(const char *path) {
  lock_acquire();
  free(g_cache_path);
  g_cache_path = path != NULL && path[0] != '\0' ? dup_str(path) : NULL;
  if (g_art_state != ART_UNLOADED) {
    free_artifact(&g_art);
    free(g_loaded_path);
    free(g_loaded_compiler);
    g_loaded_path = NULL;
    g_loaded_compiler = NULL;
    g_art_state = ART_UNLOADED;
  }
  lock_release();
}

void lang_precompiled_set_enabled(int enabled) {
  g_enabled = enabled != 0 ? 1 : 0;
}

int lang_precompiled_is_enabled(void) {
  if (!g_enabled) {
    return 0;
  }
  const char *env = getenv("LANG_STDLIB_CACHE");
  if (env != NULL && env[0] != '\0' && is_disable_token(env)) {
    return 0;
  }
  return 1;
}

static void unload_loaded(void) {
  if (g_art_state != ART_UNLOADED) {
    free_artifact(&g_art);
  }
  free(g_loaded_path);
  free(g_loaded_compiler);
  g_loaded_path = NULL;
  g_loaded_compiler = NULL;
  g_art_state = ART_UNLOADED;
}

static void ensure_artifact_locked(void) {
  char compiler[65];
  compute_compiler_hash(compiler);
  char *path = resolve_cache_path();
  if (path == NULL) {
    g_art_state = ART_MISSING;
    return;
  }
  if (g_art_state != ART_UNLOADED && g_loaded_path != NULL &&
      strcmp(g_loaded_path, path) == 0 && g_loaded_compiler != NULL &&
      strcmp(g_loaded_compiler, compiler) == 0) {
    free(path);
    return;
  }
  unload_loaded();
  g_loaded_path = path;
  g_loaded_compiler = dup_str(compiler);
  size_t flen = 0;
  int missing = 0;
  unsigned char *buf =
      read_bounded(path, LPH_MAX_FILE, &flen, &missing);
  if (buf == NULL) {
    g_art_state = missing ? ART_MISSING : ART_CORRUPT;
    return;
  }
  ArtifactState st = parse_artifact(buf, flen, compiler, &g_art);
  free(buf);
  g_art_state = st;
}

/* Extract relative module key if path is inside a stdlib tree. Returns
 * malloc'd key or NULL for non-stdlib paths. */
static char *module_key_from_path(const char *path) {
  if (path == NULL) {
    return NULL;
  }
  const char *env = getenv("LANG_STDLIB");
  if (env != NULL && env[0] != '\0') {
    char *canon = realpath(env, NULL);
    const char *base = canon != NULL ? canon : env;
    size_t n = strlen(base);
    while (n > 1u && base[n - 1u] == '/') {
      n--;
    }
    if (strncmp(path, base, n) == 0 && path[n] == '/' &&
        path[n + 1] != '\0') {
      char *rel = dup_str(path + n + 1);
      free(canon);
      return rel;
    }
    free(canon);
  }
  const char *needle = "/stdlib/";
  const char *found = NULL;
  const char *p = path;
  while ((p = strstr(p, needle)) != NULL) {
    found = p;
    p += 1;
  }
  if (found != NULL) {
    const char *rel = found + strlen(needle);
    if (rel[0] != '\0') {
      return dup_str(rel);
    }
  }
  return NULL;
}

static int find_entry_locked(const char *module, size_t *out_idx) {
  size_t lo = 0;
  size_t hi = g_art.n_entries;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2u;
    int c = strcmp(g_art.entries[mid].module, module);
    if (c == 0) {
      *out_idx = mid;
      return 1;
    }
    if (c < 0) {
      lo = mid + 1u;
    } else {
      hi = mid;
    }
  }
  return 0;
}

static void receipt_push(const char *module, const char *status,
                         const unsigned char content_sha[32],
                         const unsigned char iface_sha[32], size_t exports,
                         size_t imports, size_t effects, size_t derives) {
  if (g_n_receipts == g_cap_receipts) {
    size_t ncap = g_cap_receipts == 0 ? 16u : g_cap_receipts * 2u;
    ReceiptEntry *grown =
        (ReceiptEntry *)realloc(g_receipts, ncap * sizeof(ReceiptEntry));
    if (grown == NULL) {
      return;
    }
    g_receipts = grown;
    g_cap_receipts = ncap;
  }
  ReceiptEntry *r = &g_receipts[g_n_receipts];
  memset(r, 0, sizeof(*r));
  r->module = dup_str(module != NULL ? module : "?");
  r->status = dup_str(status);
  if (r->module == NULL || r->status == NULL) {
    free(r->module);
    free(r->status);
    memset(r, 0, sizeof(*r));
    return;
  }
  if (content_sha != NULL) {
    memcpy(r->content_sha, content_sha, 32);
  }
  if (iface_sha != NULL) {
    memcpy(r->iface_sha, iface_sha, 32);
  }
  r->exports = exports;
  r->imports = imports;
  r->effects = effects;
  r->derives = derives;
  g_n_receipts++;
}

static void record_status_locked(const char *module, const char *status,
                                 const unsigned char content_sha[32],
                                 const unsigned char iface_sha[32],
                                 const PreEntry *entry) {
  g_lookups++;
  if (strcmp(status, "hit") == 0) {
    g_hits++;
  } else if (strcmp(status, "miss") == 0) {
    g_misses++;
    g_rebuilt++;
  } else if (strcmp(status, "stale") == 0) {
    g_stale++;
    g_rebuilt++;
  } else if (strcmp(status, "corrupt") == 0) {
    g_corrupt++;
    g_rebuilt++;
  } else if (strcmp(status, "disabled") == 0) {
    g_disabled++;
  }
  receipt_push(module, status, content_sha, iface_sha,
               entry != NULL ? entry->n_exports : 0,
               entry != NULL ? entry->n_imports : 0,
               entry != NULL ? entry->n_effects : 0,
               entry != NULL ? entry->n_derives : 0);
}

static void report_atexit(void) {
  const char *path = getenv("LANG_STDLIB_CACHE_REPORT");
  if (path != NULL && path[0] != '\0') {
    (void)lang_precompiled_write_report(path);
  }
}

static void register_atexit_locked(void) {
  if (g_atexit_registered) {
    return;
  }
  const char *path = getenv("LANG_STDLIB_CACHE_REPORT");
  if (path == NULL || path[0] == '\0') {
    return;
  }
  g_atexit_registered = 1;
  (void)atexit(report_atexit);
}

/* Verify loaded metadata against decoded AST. */
static int validate_entry_ast(const PreEntry *entry, const LangModule *mod) {
  if (!entry->owns_ast && entry->ast_len == 0) {
    return 0;
  }
  unsigned char ihash[32];
  lang_module_interface_hash(mod, entry->content_sha, 0, ihash);
  if (memcmp(ihash, entry->iface_sha, 32) != 0) {
    return 0;
  }
  char *itext = lang_module_interface_text(mod, NULL);
  if (itext == NULL) {
    return 0;
  }
  size_t ilen = strlen(itext);
  int ok = ilen == entry->interface_len &&
           memcmp(itext, entry->interface_text, ilen) == 0;
  free(itext);
  return ok;
}

int lang_precompiled_parse_source(const char *path, const char *src,
                                  size_t len,
                                  const unsigned char content_sha[32],
                                  LangModule **out_mod) {
  if (out_mod != NULL) {
    *out_mod = NULL;
  }
  if (path == NULL || src == NULL) {
    return 0;
  }
  lock_acquire();
  register_atexit_locked();
  lock_release();

  char *module = module_key_from_path(path);
  if (module == NULL) {
    return 0;
  }
  unsigned char sha[32];
  if (content_sha != NULL) {
    memcpy(sha, content_sha, 32);
  } else {
    lang_hash_buf(src, len, sha);
  }
  if (!lang_precompiled_is_enabled()) {
    lock_acquire();
    record_status_locked(module, "disabled", sha, NULL, NULL);
    lock_release();
    free(module);
    return 0;
  }

  lock_acquire();
  ensure_artifact_locked();
  ArtifactState st = g_art_state;
  const PreEntry *found = NULL;
  size_t found_idx = 0;
  if (st == ART_OK && find_entry_locked(module, &found_idx)) {
    found = &g_art.entries[found_idx];
  }
  /* Copy what we need while holding lock; artifact stays immutable. */
  char *copied_ast = NULL;
  size_t copied_ast_len = 0;
  if (found != NULL) {
    copied_ast = (char *)found->ast_data;
    copied_ast_len = found->ast_len;
  }
  const PreEntry *entry = found;
  unsigned char entry_content[32];
  unsigned char entry_iface[32];
  int have_entry = entry != NULL;
  if (have_entry) {
    memcpy(entry_content, entry->content_sha, 32);
    memcpy(entry_iface, entry->iface_sha, 32);
  }
  lock_release();

  if (st != ART_OK) {
    const char *status = st == ART_MISSING
                             ? "miss"
                             : (st == ART_STALE ? "stale" : "corrupt");
    lock_acquire();
    record_status_locked(module, status, sha, NULL, NULL);
    lock_release();
    free(module);
    return 0;
  }
  if (entry == NULL) {
    lock_acquire();
    record_status_locked(module, "miss", sha, NULL, NULL);
    lock_release();
    free(module);
    return 0;
  }
  if (memcmp(entry_content, sha, 32) != 0) {
    lock_acquire();
    record_status_locked(module, "stale", sha, NULL, NULL);
    lock_release();
    free(module);
    return 0;
  }
  LangModule *mod =
      lang_ast_deserialize_module(path, (const unsigned char *)copied_ast,
                                  copied_ast_len);
  if (mod == NULL || !validate_entry_ast(entry, mod)) {
    if (mod != NULL) {
      lang_module_free(mod);
    }
    lock_acquire();
    record_status_locked(module, "corrupt", sha, NULL, NULL);
    lock_release();
    free(module);
    return 0;
  }
  lock_acquire();
  record_status_locked(module, "hit", sha, entry_iface, entry);
  lock_release();
  free(module);
  *out_mod = mod;
  return 1;
}

/* ---- stats / receipts ------------------------------------------------- */

void lang_precompiled_reset_stats(void) {
  lock_acquire();
  for (size_t i = 0; i < g_n_receipts; i++) {
    free(g_receipts[i].module);
    free(g_receipts[i].status);
  }
  free(g_receipts);
  g_receipts = NULL;
  g_n_receipts = 0;
  g_cap_receipts = 0;
  g_lookups = 0;
  g_hits = 0;
  g_misses = 0;
  g_stale = 0;
  g_corrupt = 0;
  g_disabled = 0;
  g_rebuilt = 0;
  unload_loaded();
  lock_release();
}

void lang_precompiled_get_stats(LangPrecompiledStats *out) {
  if (out == NULL) {
    return;
  }
  lock_acquire();
  memset(out, 0, sizeof(*out));
  out->lookups = g_lookups;
  out->hits = g_hits;
  out->misses = g_misses;
  out->stale = g_stale;
  out->corrupt = g_corrupt;
  out->disabled = g_disabled;
  out->rebuilt = g_rebuilt;
  out->artifact_entries =
      g_art_state == ART_OK ? g_art.n_entries : 0;
  lock_release();
}

static int receipt_cmp(const void *a, const void *b) {
  const ReceiptEntry *ra = (const ReceiptEntry *)a;
  const ReceiptEntry *rb = (const ReceiptEntry *)b;
  int c = strcmp(ra->module != NULL ? ra->module : "",
                 rb->module != NULL ? rb->module : "");
  if (c != 0) {
    return c;
  }
  c = strcmp(ra->status != NULL ? ra->status : "",
             rb->status != NULL ? rb->status : "");
  if (c != 0) {
    return c;
  }
  return memcmp(ra->content_sha, rb->content_sha, 32);
}

static void json_escape(PStrBuf *out, const char *s) {
  psb_cstr(out, "\"");
  if (s != NULL) {
    for (const unsigned char *p = (const unsigned char *)s; *p != 0; p++) {
      unsigned char c = *p;
      if (c == '"' || c == '\\') {
        char b[3] = {'\\', (char)c, 0};
        psb_append(out, b, 2);
      } else if (c == '\n') {
        psb_cstr(out, "\\n");
      } else if (c == '\r') {
        psb_cstr(out, "\\r");
      } else if (c == '\t') {
        psb_cstr(out, "\\t");
      } else if (c < 0x20u) {
        char b[8];
        int n = snprintf(b, sizeof(b), "\\u%04x", (unsigned)c);
        if (n > 0) {
          psb_append(out, b, (size_t)n);
        }
      } else {
        psb_append(out, (const char *)&c, 1);
      }
    }
  }
  psb_cstr(out, "\"");
}

static void json_sha(PStrBuf *out, const unsigned char sha[32]) {
  char hex[65];
  hex_encode(sha, 32, hex);
  json_escape(out, hex);
}

static void json_list(PStrBuf *out, char *const *items, size_t n) {
  psb_cstr(out, "[");
  for (size_t i = 0; i < n; i++) {
    if (i > 0) {
      psb_cstr(out, ",");
    }
    json_escape(out, items[i]);
  }
  psb_cstr(out, "]");
}

int lang_precompiled_write_report(const char *path) {
  if (path == NULL || path[0] == '\0') {
    errno = EINVAL;
    return 2;
  }
  lock_acquire();
  size_t n = g_n_receipts;
  ReceiptEntry *copy = NULL;
  if (n > 0) {
    copy = (ReceiptEntry *)calloc(n, sizeof(ReceiptEntry));
    if (copy != NULL) {
      for (size_t i = 0; i < n; i++) {
        copy[i] = g_receipts[i];
        copy[i].module = dup_str(g_receipts[i].module);
        copy[i].status = dup_str(g_receipts[i].status);
      }
    }
  }
  LangPrecompiledStats stats;
  memset(&stats, 0, sizeof(stats));
  stats.lookups = g_lookups;
  stats.hits = g_hits;
  stats.misses = g_misses;
  stats.stale = g_stale;
  stats.corrupt = g_corrupt;
  stats.disabled = g_disabled;
  stats.rebuilt = g_rebuilt;
  stats.artifact_entries = g_art_state == ART_OK ? g_art.n_entries : 0;
  char *resolved_path = resolve_cache_path();
  char compiler[65];
  compute_compiler_hash(compiler);
  int enabled = lang_precompiled_is_enabled();
  lock_release();

  if (copy != NULL && n > 0) {
    qsort(copy, n, sizeof(ReceiptEntry), receipt_cmp);
  }
  PStrBuf out;
  memset(&out, 0, sizeof(out));
  psb_cstr(&out, "{\"schema_version\":1,\"kind\":"
                 "\"stdlib-header-cache-receipt\",\"enabled\":");
  psb_cstr(&out, enabled ? "true" : "false");
  psb_cstr(&out, ",\"cache_path\":");
  json_escape(&out, resolved_path != NULL ? resolved_path : "");
  psb_cstr(&out, ",\"compiler_hash\":");
  json_escape(&out, compiler);
  psb_cstr(&out, ",\"summary\":{\"lookups\":");
  psb_u64(&out, stats.lookups);
  psb_cstr(&out, ",\"hits\":");
  psb_u64(&out, stats.hits);
  psb_cstr(&out, ",\"misses\":");
  psb_u64(&out, stats.misses);
  psb_cstr(&out, ",\"stale\":");
  psb_u64(&out, stats.stale);
  psb_cstr(&out, ",\"corrupt\":");
  psb_u64(&out, stats.corrupt);
  psb_cstr(&out, ",\"disabled\":");
  psb_u64(&out, stats.disabled);
  psb_cstr(&out, ",\"rebuilt\":");
  psb_u64(&out, stats.rebuilt);
  psb_cstr(&out, ",\"artifact_entries\":");
  psb_u64(&out, (uint64_t)stats.artifact_entries);
  psb_cstr(&out, "},\"entries\":[");
  for (size_t i = 0; i < n; i++) {
    if (i > 0) {
      psb_cstr(&out, ",");
    }
    psb_cstr(&out, "{\"module\":");
    json_escape(&out, copy[i].module);
    psb_cstr(&out, ",\"status\":");
    json_escape(&out, copy[i].status);
    psb_cstr(&out, ",\"content_sha256\":");
    json_sha(&out, copy[i].content_sha);
    psb_cstr(&out, ",\"interface_sha256\":");
    json_sha(&out, copy[i].iface_sha);
    psb_cstr(&out, ",\"exports\":");
    psb_u64(&out, (uint64_t)copy[i].exports);
    psb_cstr(&out, ",\"imports\":");
    psb_u64(&out, (uint64_t)copy[i].imports);
    psb_cstr(&out, ",\"effects\":");
    psb_u64(&out, (uint64_t)copy[i].effects);
    psb_cstr(&out, ",\"derives\":");
    psb_u64(&out, (uint64_t)copy[i].derives);
    psb_cstr(&out, "}");
  }
  psb_cstr(&out, "]}\n");
  int rc = 0;
  if (out.oom || out.data == NULL) {
    rc = 2;
  } else if (atomic_write(path, (const unsigned char *)out.data, out.len) != 0) {
    rc = 2;
  }
  free(out.data);
  for (size_t i = 0; i < n; i++) {
    free(copy[i].module);
    free(copy[i].status);
  }
  free(copy);
  free(resolved_path);
  return rc;
}

/* ---- build command ---------------------------------------------------- */

typedef struct StrVec {
  char **items;
  size_t n;
  size_t cap;
} StrVec;

static void strvec_free(StrVec *v) {
  for (size_t i = 0; i < v->n; i++) {
    free(v->items[i]);
  }
  free(v->items);
  memset(v, 0, sizeof(*v));
}

static int strvec_push(StrVec *v, const char *s) {
  if (v->n == v->cap) {
    size_t ncap = v->cap == 0 ? 16u : v->cap * 2u;
    char **g = (char **)realloc(v->items, ncap * sizeof(char *));
    if (g == NULL) {
      return -1;
    }
    v->items = g;
    v->cap = ncap;
  }
  char *c = dup_str(s);
  if (c == NULL) {
    return -1;
  }
  v->items[v->n++] = c;
  return 0;
}

static int has_suffix_lore(const char *name) {
  size_t n = strlen(name);
  return n >= 5u && strcmp(name + n - 5u, ".lore") == 0;
}

static int scan_dir_rel(const char *root, const char *rel, StrVec *out) {
  char *dir = rel[0] != '\0' ? path_join2(root, rel) : dup_str(root);
  if (dir == NULL) {
    return -1;
  }
  DIR *dp = opendir(dir);
  if (dp == NULL) {
    free(dir);
    return -1;
  }
  StrVec names;
  memset(&names, 0, sizeof(names));
  struct dirent *de;
  while ((de = readdir(dp)) != NULL) {
    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
      continue;
    }
    if (strvec_push(&names, de->d_name) != 0) {
      closedir(dp);
      free(dir);
      strvec_free(&names);
      return -1;
    }
  }
  closedir(dp);
  /* Deterministic lexical order regardless of filesystem enumeration. */
  for (size_t i = 0; i + 1u < names.n; i++) {
    for (size_t j = i + 1u; j < names.n; j++) {
      if (strcmp(names.items[i], names.items[j]) > 0) {
        char *tmp = names.items[i];
        names.items[i] = names.items[j];
        names.items[j] = tmp;
      }
    }
  }
  int rc = 0;
  for (size_t i = 0; i < names.n && rc == 0; i++) {
    char *child_rel = rel[0] != '\0' ? path_join2(rel, names.items[i])
                                     : dup_str(names.items[i]);
    if (child_rel == NULL) {
      rc = -1;
      break;
    }
    char *full = path_join2(root, child_rel);
    if (full == NULL) {
      free(child_rel);
      rc = -1;
      break;
    }
    struct stat st;
    if (lstat(full, &st) != 0) {
      free(full);
      free(child_rel);
      rc = -1;
      break;
    }
    if (S_ISDIR(st.st_mode)) {
      rc = scan_dir_rel(root, child_rel, out);
    } else if (S_ISREG(st.st_mode) && has_suffix_lore(names.items[i])) {
      rc = strvec_push(out, child_rel);
    }
    free(full);
    free(child_rel);
  }
  strvec_free(&names);
  free(dir);
  return rc;
}

static int str_cmp_qsort(const void *a, const void *b) {
  const char *const *sa = (const char *const *)a;
  const char *const *sb = (const char *const *)b;
  return strcmp(*sa, *sb);
}

static char *resolve_stdlib_dir(const char *explicit_dir) {
  if (explicit_dir != NULL && explicit_dir[0] != '\0') {
    return dup_str(explicit_dir);
  }
  const char *env = getenv("LANG_STDLIB");
  if (env != NULL && env[0] != '\0') {
    return dup_str(env);
  }
  char exe[4096];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);
  if (n > 0) {
    exe[n] = '\0';
    char *dir = dirname_dup_path(exe);
    if (dir != NULL) {
      char *parent = path_join2(dir, "..");
      free(dir);
      if (parent != NULL) {
        char *lib = path_join2(parent, "stdlib");
        free(parent);
        struct stat st;
        if (lib != NULL && stat(lib, &st) == 0 && S_ISDIR(st.st_mode)) {
          return lib;
        }
        free(lib);
      }
    }
  }
  return dup_str("stdlib");
}

typedef struct BuiltArtifact {
  PreEntry *entries;
  size_t n;
  unsigned char payload_sha[32];
  char compiler_hash[65];
} BuiltArtifact;

static void built_artifact_free(BuiltArtifact *b) {
  for (size_t i = 0; i < b->n; i++) {
    meta_free(&b->entries[i]);
  }
  free(b->entries);
  memset(b, 0, sizeof(*b));
}

static int build_artifact_data(const char *stdlib_dir, BuiltArtifact *out,
                               char *err, size_t err_cap) {
  memset(out, 0, sizeof(*out));
  char *root = resolve_stdlib_dir(stdlib_dir);
  if (root == NULL) {
    snprintf(err, err_cap, "out of memory");
    return -1;
  }
  struct stat st;
  if (stat(root, &st) != 0 || !S_ISDIR(st.st_mode)) {
    snprintf(err, err_cap, "stdlib directory '%s' is not readable", root);
    free(root);
    return -1;
  }
  StrVec files;
  memset(&files, 0, sizeof(files));
  if (scan_dir_rel(root, "", &files) != 0) {
    snprintf(err, err_cap, "cannot scan stdlib directory '%s'", root);
    strvec_free(&files);
    free(root);
    return -1;
  }
  qsort(files.items, files.n, sizeof(char *), str_cmp_qsort);
  if (files.n == 0) {
    snprintf(err, err_cap, "stdlib directory '%s' has no .lore modules",
             root);
    strvec_free(&files);
    free(root);
    return -1;
  }
  out->entries = (PreEntry *)calloc(files.n, sizeof(PreEntry));
  if (out->entries == NULL) {
    snprintf(err, err_cap, "out of memory");
    strvec_free(&files);
    free(root);
    return -1;
  }
  out->n = files.n;
  compute_compiler_hash(out->compiler_hash);
  for (size_t i = 0; i < files.n; i++) {
    char *full = path_join2(root, files.items[i]);
    if (full == NULL) {
      snprintf(err, err_cap, "out of memory");
      goto fail;
    }
    size_t len = 0;
    unsigned char *src = read_bounded(full, LANG_MAX_FILE_SIZE, &len, NULL);
    if (src == NULL) {
      snprintf(err, err_cap, "cannot read stdlib module '%s'", full);
      free(full);
      goto fail;
    }
    LangDiag diag;
    lang_diag_init(&diag);
    LangModule *mod = NULL;
    int prc = lang_parse_source(full, (const char *)src, len, &mod, &diag);
    if (prc != 0) {
      snprintf(err, err_cap, "stdlib module '%s' failed to parse: %s: %s",
               full, diag.has_error ? diag.code : "E0001",
               diag.has_error ? diag.message : "parse failed");
      free(src);
      free(full);
      goto fail;
    }
    PreEntry *e = &out->entries[i];
    if (meta_from_module(mod, e) != 0) {
      lang_module_free(mod);
      free(src);
      free(full);
      snprintf(err, err_cap, "out of memory building metadata for %s",
               files.items[i]);
      goto fail;
    }
    e->module = dup_str(files.items[i]);
    if (e->module == NULL) {
      lang_module_free(mod);
      free(src);
      free(full);
      snprintf(err, err_cap, "out of memory");
      goto fail;
    }
    lang_hash_buf(src, len, e->content_sha);
    lang_module_interface_hash(mod, e->content_sha, 0, e->iface_sha);
    unsigned char *ast = NULL;
    size_t ast_len = 0;
    if (lang_ast_serialize_module(mod, &ast, &ast_len) != 0) {
      lang_module_free(mod);
      free(src);
      free(full);
      snprintf(err, err_cap, "out of memory encoding AST for %s",
               files.items[i]);
      goto fail;
    }
    e->ast_data = ast;
    e->ast_len = ast_len;
    e->owns_ast = 1;
    lang_hash_buf(ast, ast_len, e->ast_sha);
    lang_module_free(mod);
    free(src);
    free(full);
  }
  strvec_free(&files);
  free(root);
  return 0;

fail:
  strvec_free(&files);
  free(root);
  built_artifact_free(out);
  return -1;
}

static int encode_artifact(const BuiltArtifact *b, unsigned char **out,
                           size_t *out_len) {
  PBuf payload;
  memset(&payload, 0, sizeof(payload));
  for (size_t i = 0; i < b->n; i++) {
    if (encode_entry_payload(&payload, &b->entries[i]) != 0) {
      free(payload.data);
      return -1;
    }
  }
  if (payload.oom) {
    free(payload.data);
    return -1;
  }
  PBuf file;
  memset(&file, 0, sizeof(file));
  unsigned char header[LPH_HEADER_SIZE];
  memset(header, 0, sizeof(header));
  memcpy(header, LPH_MAGIC, 8);
  set_le32(header + 8u, LPH_VERSION);
  set_le32(header + 12u, LPH_HEADER_SIZE);
  set_le64(header + 16u, (uint64_t)payload.len);
  set_le32(header + 24u, 0u);
  memcpy(header + 28u, b->compiler_hash, 64u);
  set_le32(header + 92u, (uint32_t)b->n);
  unsigned char psha[32];
  lang_hash_buf(payload.data != NULL ? payload.data : (const void *)"",
                payload.len, psha);
  memcpy(header + 96u, psha, 32);
  pb_bytes(&file, header, sizeof(header));
  pb_bytes(&file, payload.data, payload.len);
  free(payload.data);
  if (file.oom) {
    free(file.data);
    return -1;
  }
  *out = file.data;
  *out_len = file.len;
  return 0;
}

/* ---- metadata JSON helper --------------------------------------------- */

static void print_entry_json(PStrBuf *out, const PreEntry *e,
                             const char *module_override) {
  psb_cstr(out, "{\"module\":");
  json_escape(out, module_override != NULL ? module_override : e->module);
  psb_cstr(out, ",\"content_sha256\":");
  json_sha(out, e->content_sha);
  psb_cstr(out, ",\"interface_sha256\":");
  json_sha(out, e->iface_sha);
  psb_cstr(out, ",\"exports\":");
  json_list(out, e->exports, e->n_exports);
  psb_cstr(out, ",\"export_kinds\":");
  json_list(out, e->export_kinds, e->n_export_kinds);
  psb_cstr(out, ",\"types\":");
  json_list(out, e->types, e->n_types);
  psb_cstr(out, ",\"imports\":");
  json_list(out, e->imports, e->n_imports);
  psb_cstr(out, ",\"effects\":");
  json_list(out, e->effects, e->n_effects);
  psb_cstr(out, ",\"derives\":");
  json_list(out, e->derives, e->n_derives);
  psb_cstr(out, ",\"interface\":");
  json_escape(out, e->interface_text);
  psb_cstr(out, ",\"ast_bytes\":");
  psb_u64(out, (uint64_t)e->ast_len);
  psb_cstr(out, "}");
}

/* ---- CLI -------------------------------------------------------------- */

typedef struct CliOpts {
  int json;
  const char *stdlib_dir;
  const char *out_path;
  const char *cache_path;
} CliOpts;

static int parse_cli_opts(int argc, char **argv, int start, CliOpts *o,
                          const char *cmd) {
  memset(o, 0, sizeof(*o));
  for (int i = start; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "--json") == 0) {
      o->json = 1;
    } else if (strcmp(a, "--stdlib") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --stdlib requires a directory for %s\n",
                cmd);
        return 2;
      }
      o->stdlib_dir = argv[++i];
    } else if (strncmp(a, "--stdlib=", 9) == 0 && a[9] != '\0') {
      o->stdlib_dir = a + 9;
    } else if (strcmp(a, "--out") == 0 || strcmp(a, "--cache") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: %s requires a path for %s\n", a, cmd);
        return 2;
      }
      if (strcmp(a, "--out") == 0) {
        o->out_path = argv[++i];
      } else {
        o->cache_path = argv[++i];
      }
    } else if (strncmp(a, "--out=", 6) == 0 && a[6] != '\0') {
      o->out_path = a + 6;
    } else if (strncmp(a, "--cache=", 8) == 0 && a[8] != '\0') {
      o->cache_path = a + 8;
    } else {
      fprintf(stderr, "lang: error: unknown option '%s' for stdlib-cache %s\n",
              a, cmd);
      return 2;
    }
  }
  return 0;
}

static int cli_build(int argc, char **argv) {
  CliOpts o;
  int prc = parse_cli_opts(argc, argv, 2, &o, "build");
  if (prc != 0) {
    return prc;
  }
  if (o.out_path == NULL && o.cache_path != NULL) {
    o.out_path = o.cache_path;
  }
  BuiltArtifact built;
  char err[512];
  err[0] = '\0';
  if (build_artifact_data(o.stdlib_dir, &built, err, sizeof(err)) != 0) {
    fprintf(stderr, "lang: error: %s\n", err);
    return 1;
  }
  unsigned char *bytes = NULL;
  size_t len = 0;
  if (encode_artifact(&built, &bytes, &len) != 0) {
    built_artifact_free(&built);
    fprintf(stderr, "lang: error: out of memory encoding stdlib cache\n");
    return 2;
  }
  char *out_path = o.out_path != NULL ? dup_str(o.out_path)
                                      : resolve_cache_path();
  if (out_path == NULL) {
    free(bytes);
    built_artifact_free(&built);
    fprintf(stderr, "lang: error: out of memory resolving cache path\n");
    return 2;
  }
  int wrc = atomic_write(out_path, bytes, len);
  int saved_errno = errno;
  unsigned char artifact_sha[32];
  lang_hash_buf(bytes, len, artifact_sha);
  if (o.json) {
    PStrBuf out;
    memset(&out, 0, sizeof(out));
    psb_cstr(&out,
             "{\"schema_version\":1,\"command\":\"stdlib-cache\","
             "\"action\":\"build\",\"ok\":");
    psb_cstr(&out, wrc == 0 ? "true" : "false");
    psb_cstr(&out, ",\"cache_path\":");
    json_escape(&out, out_path);
    psb_cstr(&out, ",\"compiler_hash\":");
    json_escape(&out, built.compiler_hash);
    psb_cstr(&out, ",\"artifact_sha256\":");
    json_sha(&out, artifact_sha);
    psb_cstr(&out, ",\"artifact_bytes\":");
    psb_u64(&out, (uint64_t)len);
    psb_cstr(&out, ",\"entry_count\":");
    psb_u64(&out, (uint64_t)built.n);
    psb_cstr(&out, ",\"entries\":[");
    for (size_t i = 0; i < built.n; i++) {
      if (i > 0) {
        psb_cstr(&out, ",");
      }
      print_entry_json(&out, &built.entries[i], NULL);
    }
    psb_cstr(&out, "]}\n");
    if (out.data != NULL) {
      (void)fwrite(out.data, 1, out.len, stdout);
    }
    free(out.data);
  } else if (wrc == 0) {
    printf("stdlib-cache: wrote %zu entries (%zu bytes) to %s\n", built.n,
           len, out_path);
  }
  if (wrc != 0) {
    fprintf(stderr, "lang: error: cannot write stdlib cache '%s': %s\n",
            out_path, strerror(saved_errno));
  }
  free(out_path);
  free(bytes);
  built_artifact_free(&built);
  if (wrc != 0) {
    return 2;
  }
  return o.json && fflush(stdout) != 0 ? 2 : 0;
}

static int cli_verify_or_list(int argc, char **argv, int list_only) {
  CliOpts o;
  int prc = parse_cli_opts(argc, argv, 2, &o, list_only ? "list" : "verify");
  if (prc != 0) {
    return prc;
  }
  char *path =
      o.cache_path != NULL ? dup_str(o.cache_path)
                           : (o.out_path != NULL ? dup_str(o.out_path)
                                                 : resolve_cache_path());
  if (path == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    return 2;
  }
  char compiler[65];
  compute_compiler_hash(compiler);
  size_t flen = 0;
  int missing = 0;
  unsigned char *buf = read_bounded(path, LPH_MAX_FILE, &flen, &missing);
  const char *err_kind = NULL;
  PreArtifact art;
  memset(&art, 0, sizeof(art));
  ArtifactState st;
  if (buf == NULL) {
    st = missing ? ART_MISSING : ART_CORRUPT;
    err_kind = missing ? "missing" : "unreadable";
  } else {
    st = parse_artifact(buf, flen, compiler, &art);
    free(buf);
    if (st == ART_STALE) {
      err_kind = "compiler-or-version-mismatch";
    } else if (st == ART_CORRUPT) {
      err_kind = "corrupt";
    }
  }
  int entries_ok = st == ART_OK;
  char first_err[512];
  first_err[0] = '\0';
  if (st == ART_OK && !list_only) {
    /* Decode every AST and validate metadata/canonical interface. */
    for (size_t i = 0; i < art.n_entries && entries_ok; i++) {
      const PreEntry *e = &art.entries[i];
      LangModule *mod =
          lang_ast_deserialize_module(e->module, e->ast_data, e->ast_len);
      if (mod == NULL) {
        entries_ok = 0;
        snprintf(first_err, sizeof(first_err),
                 "entry '%s' AST decode failed", e->module);
        break;
      }
      char *itext = lang_module_interface_text(mod, NULL);
      unsigned char ihash[32];
      lang_module_interface_hash(mod, e->content_sha, 0, ihash);
      if (itext == NULL || strlen(itext) != e->interface_len ||
          memcmp(itext, e->interface_text, e->interface_len) != 0 ||
          memcmp(ihash, e->iface_sha, 32) != 0) {
        entries_ok = 0;
        snprintf(first_err, sizeof(first_err),
                 "entry '%s' interface metadata mismatch", e->module);
      }
      free(itext);
      if (entries_ok) {
        PreEntry expected;
        int mrc = meta_from_module(mod, &expected);
        if (mrc != 0) {
          entries_ok = 0;
          snprintf(first_err, sizeof(first_err),
                   "entry '%s' metadata recomputation out of memory",
                   e->module);
        } else {
          if (!lists_equal(expected.exports, expected.n_exports, e->exports,
                           e->n_exports) ||
              !lists_equal(expected.export_kinds, expected.n_export_kinds,
                           e->export_kinds, e->n_export_kinds) ||
              !lists_equal(expected.types, expected.n_types, e->types,
                           e->n_types) ||
              !lists_equal(expected.imports, expected.n_imports, e->imports,
                           e->n_imports) ||
              !lists_equal(expected.effects, expected.n_effects, e->effects,
                           e->n_effects) ||
              !lists_equal(expected.derives, expected.n_derives, e->derives,
                           e->n_derives)) {
            entries_ok = 0;
            snprintf(first_err, sizeof(first_err),
                     "entry '%s' metadata mismatch", e->module);
          }
          meta_free(&expected);
        }
      }
      lang_module_free(mod);
    }
  }
  if (o.stdlib_dir != NULL && st == ART_OK) {
    char *root = resolve_stdlib_dir(o.stdlib_dir);
    for (size_t i = 0; i < art.n_entries && entries_ok; i++) {
      const PreEntry *e = &art.entries[i];
      char *full = path_join2(root, e->module);
      size_t len = 0;
      unsigned char *src =
          full != NULL ? read_bounded(full, LANG_MAX_FILE_SIZE, &len, NULL)
                       : NULL;
      if (src == NULL) {
        entries_ok = 0;
        snprintf(first_err, sizeof(first_err),
                 "source '%s' missing or unreadable", full != NULL ? full : e->module);
        free(full);
        break;
      }
      unsigned char sha[32];
      lang_hash_buf(src, len, sha);
      if (memcmp(sha, e->content_sha, 32) != 0) {
        entries_ok = 0;
        snprintf(first_err, sizeof(first_err),
                 "source '%s' content hash changed", e->module);
        free(src);
        free(full);
        break;
      }
      LangDiag diag;
      lang_diag_init(&diag);
      LangModule *mod = NULL;
      if (lang_parse_source(full, (const char *)src, len, &mod, &diag) != 0) {
        entries_ok = 0;
        snprintf(first_err, sizeof(first_err),
                 "source '%s' no longer parses", e->module);
      } else {
        unsigned char isha[32];
        lang_module_interface_hash(mod, e->content_sha, 0, isha);
        if (memcmp(isha, e->iface_sha, 32) != 0) {
          entries_ok = 0;
          snprintf(first_err, sizeof(first_err),
                   "source '%s' interface hash changed", e->module);
        }
        lang_module_free(mod);
      }
      free(src);
      free(full);
    }
    free(root);
  }
  if (o.json) {
    PStrBuf out;
    memset(&out, 0, sizeof(out));
    psb_cstr(&out,
             "{\"schema_version\":1,\"command\":\"stdlib-cache\","
             "\"action\":");
    json_escape(&out, list_only ? "list" : "verify");
    psb_cstr(&out, ",\"ok\":");
    psb_cstr(&out, entries_ok ? "true" : "false");
    psb_cstr(&out, ",\"cache_path\":");
    json_escape(&out, path);
    psb_cstr(&out, ",\"compiler_hash\":");
    json_escape(&out, compiler);
    if (!entries_ok) {
      psb_cstr(&out, ",\"error\":");
      json_escape(&out, first_err[0] != '\0' ? first_err
                                             : (err_kind != NULL ? err_kind
                                                                 : "invalid"));
    }
    psb_cstr(&out, ",\"entry_count\":");
    psb_u64(&out, (uint64_t)(st == ART_OK ? art.n_entries : 0));
    if (entries_ok && st == ART_OK) {
      psb_cstr(&out, ",\"entries\":[");
      for (size_t i = 0; i < art.n_entries; i++) {
        if (i > 0) {
          psb_cstr(&out, ",");
        }
        print_entry_json(&out, &art.entries[i], NULL);
      }
      psb_cstr(&out, "]");
    } else {
      psb_cstr(&out, ",\"entries\":[]");
    }
    psb_cstr(&out, "}\n");
    if (out.data != NULL) {
      (void)fwrite(out.data, 1, out.len, stdout);
    }
    free(out.data);
    if (fflush(stdout) != 0) {
      entries_ok = 0;
    }
  } else if (entries_ok && st == ART_OK) {
    if (list_only) {
      for (size_t i = 0; i < art.n_entries; i++) {
        printf("%s\n", art.entries[i].module);
      }
    } else {
      printf("stdlib-cache: verified %zu entries in %s\n", art.n_entries,
             path);
    }
  } else {
    fprintf(stderr, "lang: error: stdlib cache verification failed: %s\n",
            first_err[0] != '\0'
                ? first_err
                : (err_kind != NULL ? err_kind : "unknown error"));
  }
  free_artifact(&art);
  free(path);
  if (!entries_ok) {
    return 1;
  }
  return 0;
}

int lang_precompiled_cli(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr,
            "usage: lang stdlib-cache <build|verify|list> [options]\n"
            "  build [--stdlib DIR] [--out PATH] [--json]\n"
            "  verify [--cache PATH] [--stdlib DIR] [--json]\n"
            "  list [--cache PATH] [--json]\n");
    return 2;
  }
  const char *sub = argv[1];
  if (strcmp(sub, "build") == 0) {
    return cli_build(argc, argv);
  }
  if (strcmp(sub, "verify") == 0) {
    return cli_verify_or_list(argc, argv, 0);
  }
  if (strcmp(sub, "list") == 0) {
    return cli_verify_or_list(argc, argv, 1);
  }
  if (strcmp(sub, "--help") == 0 || strcmp(sub, "-h") == 0 ||
      strcmp(sub, "help") == 0) {
    printf(
        "usage: lang stdlib-cache <build|verify|list> [options]\n"
        "  build [--stdlib DIR] [--out PATH] [--json]\n"
        "  verify [--cache PATH] [--stdlib DIR] [--json]\n"
        "  list [--cache PATH] [--json]\n");
    return 0;
  }
  fprintf(stderr, "lang: error: unknown stdlib-cache action '%s'\n", sub);
  return 2;
}
