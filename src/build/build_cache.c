#define _POSIX_C_SOURCE 200809L

#include "build_cache.h"

#include "../ir/layout.h"
#include "../frontend/hash.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdatomic.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef LANG_VERSION
#define LANG_VERSION "0.0.1-scaffold"
#endif

#define LBC_FORMAT_TAG "LORE-BUILD-CACHE-v1"
#define LBC_META_MAGIC "LBCMETA1"
#define LBC_META_SIZE 88u

static unsigned char g_compiler_digest[32];
static int g_compiler_digest_valid = 0;
static pthread_once_t g_compiler_once = PTHREAD_ONCE_INIT;

static void compiler_digest_init(void) {
  char exe[PATH_MAX];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);
  if (n <= 0 || (size_t)n >= sizeof(exe)) {
    return;
  }
  exe[(size_t)n] = '\0';
  int fd = open(exe, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return;
  }
  LangHash h;
  lang_hash_init(&h);
  unsigned char buf[65536];
  ssize_t got;
  int ok = 0;
  while ((got = read(fd, buf, sizeof(buf))) > 0) {
    lang_hash_update(&h, buf, (size_t)got);
  }
  if (got == 0) {
    lang_hash_final(&h, g_compiler_digest);
    g_compiler_digest_valid = 1;
    ok = 1;
  }
  close(fd);
  (void)ok;
}

static char *g_cache_dir = NULL;
static int g_cache_enabled = 1;
static _Atomic uint64_t g_lookups = 0;
static _Atomic uint64_t g_hits = 0;
static _Atomic uint64_t g_misses = 0;
static _Atomic uint64_t g_stale = 0;
static _Atomic uint64_t g_corrupt = 0;
static _Atomic uint64_t g_writes = 0;

const char *lang_build_cache_status_name(LangBuildCacheStatus status) {
  switch (status) {
  case LANG_BUILD_CACHE_DISABLED:
    return "disabled";
  case LANG_BUILD_CACHE_HIT:
    return "hit";
  case LANG_BUILD_CACHE_MISS:
    return "miss";
  case LANG_BUILD_CACHE_STALE:
    return "stale";
  case LANG_BUILD_CACHE_CORRUPT:
    return "corrupt";
  }
  return "unknown";
}

const char *lang_build_cache_backend_name(int backend) {
  switch (backend) {
  case 0:
    return "direct";
  case 1:
    return "fast";
  case 2:
    return "arm64";
  case 3:
    return "fast-arm64";
  case 4:
    return "riscv64";
  case 5:
    return "llvm";
  }
  return "unknown";
}

const char *lang_build_cache_target_name(int target) {
  switch (target) {
  case 0:
    return "x86_64";
  case 1:
    return "aarch64";
  case 2:
    return "riscv64";
  }
  return "unknown";
}

const char *lang_build_cache_runtime_name(int runtime_mode) {
  return runtime_mode == 1 ? "shared" : "inline";
}

const char *lang_build_cache_layout_name(int layout_mode) {
  return layout_mode == LANG_IR_LAYOUT_COMPACT ? "compact" : "decl";
}

void lang_build_set_cache_dir(const char *dir) {
  free(g_cache_dir);
  g_cache_dir = NULL;
  if (dir != NULL && dir[0] != '\0') {
    size_t n = strlen(dir);
    g_cache_dir = (char *)malloc(n + 1u);
    if (g_cache_dir != NULL) {
      memcpy(g_cache_dir, dir, n + 1u);
    }
  }
}

void lang_build_set_cache_enabled(int enabled) {
  g_cache_enabled = enabled != 0 ? 1 : 0;
}

int lang_build_cache_is_enabled(void) { return g_cache_enabled; }

const char *lang_build_cache_dir(void) {
  if (g_cache_dir != NULL && g_cache_dir[0] != '\0') {
    return g_cache_dir;
  }
  const char *env = getenv("LANG_BUILD_CACHE_DIR");
  if (env != NULL && env[0] != '\0') {
    return env;
  }
  return ".lang-cache/build";
}

/* ---- small helpers ---------------------------------------------------- */

static char *xstrdup(const char *s) {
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

static char *path_join(const char *a, const char *b) {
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

static int mkdir_p(const char *path) {
  if (path == NULL || path[0] == '\0') {
    errno = EINVAL;
    return -1;
  }
  char *tmp = xstrdup(path);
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

static char *dirname_copy(const char *path) {
  const char *slash = strrchr(path, '/');
  if (slash == NULL) {
    return xstrdup(".");
  }
  if (slash == path) {
    return xstrdup("/");
  }
  size_t n = (size_t)(slash - path);
  char *out = (char *)malloc(n + 1u);
  if (out != NULL) {
    memcpy(out, path, n);
    out[n] = '\0';
  }
  return out;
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

static int atomic_write_file(const char *path, const unsigned char *data,
                             size_t len, int verbose_warning) {
  char *dir = dirname_copy(path);
  if (dir == NULL) {
    errno = ENOMEM;
    return -1;
  }
  if (mkdir_p(dir) != 0) {
    int saved = errno;
    if (verbose_warning) {
      fprintf(stderr,
              "lang: warning: cannot create build cache directory '%s': %s\n",
              dir, strerror(saved));
    }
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
    if (verbose_warning) {
      fprintf(stderr,
              "lang: warning: cannot create build cache temp in '%s': %s\n",
              dir, strerror(saved));
    }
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
    if (verbose_warning) {
      fprintf(stderr,
              "lang: warning: cannot write build cache entry '%s': %s\n",
              path, strerror(saved));
    }
    errno = saved;
  }
  free(tmpl);
  free(dir);
  return rc;
}

static unsigned char *read_file_bounded(const char *path, size_t max_len,
                                        size_t *out_len) {
  *out_len = 0;
  struct stat st;
  if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
    return NULL;
  }
  if ((unsigned long long)st.st_size > (unsigned long long)max_len) {
    return NULL;
  }
  size_t len = (size_t)st.st_size;
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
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

static int sha256_file(const char *path, unsigned char out[32]) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  LangHash s;
  lang_hash_init(&s);
  unsigned char buf[65536];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
    lang_hash_update(&s, buf, n);
  }
  int bad = ferror(f);
  (void)fclose(f);
  if (bad) {
    return -1;
  }
  lang_hash_final(&s, out);
  return 0;
}

static void hex_encode(const unsigned char *bytes, size_t n, char *out) {
  static const char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) {
    out[i * 2u] = digits[(bytes[i] >> 4) & 0x0fu];
    out[i * 2u + 1u] = digits[bytes[i] & 0x0fu];
  }
  out[n * 2u] = '\0';
}

static int hex_decode32(const char *hex, unsigned char out[32]) {
  if (hex == NULL || strlen(hex) < 64u) {
    return -1;
  }
  for (size_t i = 0; i < 32u; i++) {
    int hi = -1;
    int lo = -1;
    char a = hex[i * 2u];
    char b = hex[i * 2u + 1u];
    if (a >= '0' && a <= '9') {
      hi = a - '0';
    } else if (a >= 'a' && a <= 'f') {
      hi = a - 'a' + 10;
    }
    if (b >= '0' && b <= '9') {
      lo = b - '0';
    } else if (b >= 'a' && b <= 'f') {
      lo = b - 'a' + 10;
    }
    if (hi < 0 || lo < 0) {
      return -1;
    }
    out[i] = (unsigned char)((hi << 4) | lo);
  }
  return 0;
}

static void put_u32(unsigned char *p, uint32_t v) {
  p[0] = (unsigned char)(v & 0xffu);
  p[1] = (unsigned char)((v >> 8) & 0xffu);
  p[2] = (unsigned char)((v >> 16) & 0xffu);
  p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static uint32_t get_u32(const unsigned char *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_u64(unsigned char *p, uint64_t v) {
  for (unsigned i = 0; i < 8u; i++) {
    p[i] = (unsigned char)((v >> (8u * i)) & 0xffu);
  }
}

static uint64_t get_u64(const unsigned char *p) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 8u; i++) {
    v |= (uint64_t)p[i] << (8u * i);
  }
  return v;
}

static void hash_str(LangHash *s, const char *str) {
  uint32_t n = str != NULL ? (uint32_t)strlen(str) : 0u;
  unsigned char nb[4];
  put_u32(nb, n);
  lang_hash_update(s, nb, 4u);
  if (n > 0) {
    lang_hash_update(s, str, n);
  }
}

static void hash_u32(LangHash *s, uint32_t v) {
  unsigned char b[4];
  put_u32(b, v);
  lang_hash_update(s, b, 4u);
}

/* ---- public incremental key builder ---------------------------------- */

void lang_build_cache_key_init(LangBuildCacheKey *key) {
  lang_hash_init(&key->h);
  hash_str(&key->h, LBC_FORMAT_TAG);
  hash_str(&key->h, LANG_VERSION);
  (void)pthread_once(&g_compiler_once, compiler_digest_init);
  if (g_compiler_digest_valid) {
    hash_str(&key->h, "compiler-exe-sha256");
    lang_hash_update(&key->h, g_compiler_digest, 32u);
  } else {
    hash_str(&key->h, "compiler-exe-unavailable");
  }
}

void lang_build_cache_key_str(LangBuildCacheKey *key, const char *text) {
  hash_str(&key->h, text);
}

void lang_build_cache_key_bytes(LangBuildCacheKey *key, const void *data,
                                size_t len) {
  if (key == NULL) {
    return;
  }
  hash_u32(&key->h, (uint32_t)len);
  if (len > 0 && data != NULL) {
    lang_hash_update(&key->h, data, len);
  }
}

void lang_build_cache_key_u32(LangBuildCacheKey *key, uint32_t value) {
  if (key == NULL) {
    return;
  }
  hash_u32(&key->h, value);
}

void lang_build_cache_key_file(LangBuildCacheKey *key, const char *path) {
  if (key == NULL) {
    return;
  }
  hash_str(&key->h, "file");
  hash_str(&key->h, path != NULL ? path : "");
  if (path != NULL && path[0] != '\0') {
    unsigned char digest[32];
    if (sha256_file(path, digest) == 0) {
      hash_str(&key->h, "sha256");
      lang_hash_update(&key->h, digest, 32u);
      return;
    }
  }
  hash_str(&key->h, "missing");
}

void lang_build_cache_key_path_state(LangBuildCacheKey *key,
                                     const char *path) {
  if (key == NULL) {
    return;
  }
  hash_str(&key->h, "path-state");
  hash_str(&key->h, path != NULL ? path : "");
  if (path == NULL || path[0] == '\0') {
    hash_str(&key->h, "empty");
    return;
  }
  char *real = realpath(path, NULL);
  hash_str(&key->h, real != NULL ? real : "unresolved");
  free(real);
  struct stat st;
  if (stat(path, &st) != 0) {
    hash_str(&key->h, "missing");
    return;
  }
  hash_str(&key->h, "present");
  hash_u32(&key->h, (uint32_t)st.st_mode);
  unsigned char b[8];
  put_u64(b, (uint64_t)st.st_size);
  lang_hash_update(&key->h, b, 8u);
  put_u64(b, (uint64_t)st.st_mtime);
  lang_hash_update(&key->h, b, 8u);
#if defined(__linux__)
  put_u64(b, (uint64_t)st.st_mtim.tv_nsec);
  lang_hash_update(&key->h, b, 8u);
#endif
  put_u64(b, (uint64_t)st.st_ino);
  lang_hash_update(&key->h, b, 8u);
}

void lang_build_cache_key_final(LangBuildCacheKey *key,
                                unsigned char out_key[32]) {
  lang_hash_final(&key->h, out_key);
}

static char *cache_subpath(const char *artifact, const char *key_hex,
                           const char *suffix) {
  char *base = path_join(lang_build_cache_dir(), "v1");
  if (base == NULL) {
    return NULL;
  }
  char *adir = path_join(base, artifact);
  free(base);
  if (adir == NULL) {
    return NULL;
  }
  char name[80];
  int n = snprintf(name, sizeof(name), "%.64s.%s", key_hex, suffix);
  if (n < 0 || (size_t)n >= sizeof(name)) {
    free(adir);
    return NULL;
  }
  char *out = path_join(adir, name);
  free(adir);
  return out;
}

static char *unit_ref_path(const char *artifact, const char *unit_path) {
  char *base = path_join(lang_build_cache_dir(), "v1");
  if (base == NULL) {
    return NULL;
  }
  char *udir = path_join(base, "units");
  free(base);
  if (udir == NULL) {
    return NULL;
  }
  char *canon = realpath(unit_path, NULL);
  const char *label = canon != NULL ? canon : (unit_path != NULL ? unit_path : "");
  size_t len = strlen(artifact) + 1u + strlen(label);
  char *material = (char *)malloc(len);
  if (material == NULL) {
    free(canon);
    free(udir);
    return NULL;
  }
  memcpy(material, artifact, strlen(artifact) + 1u);
  memcpy(material + strlen(artifact) + 1u, label, strlen(label));
  unsigned char digest[32];
  lang_hash_buf(material, len, digest);
  free(material);
  free(canon);
  char hex[65];
  hex_encode(digest, 32, hex);
  char name[80];
  int n = snprintf(name, sizeof(name), "%.64s.ref", hex);
  if (n < 0 || (size_t)n >= sizeof(name)) {
    free(udir);
    return NULL;
  }
  char *out = path_join(udir, name);
  free(udir);
  return out;
}

/* ---- key -------------------------------------------------------------- */

int lang_build_cache_compute_key(const LangProgram *prog,
                                 const LangBuildCacheOptions *opts,
                                 unsigned char out_key[32]) {
  if (prog == NULL || opts == NULL || out_key == NULL) {
    return -1;
  }
  LangBuildCacheKey key;
  lang_build_cache_key_init(&key);
  lang_build_cache_key_str(&key,
                           opts->extra_tag != NULL ? opts->extra_tag : "");
  lang_build_cache_key_u32(&key, (uint32_t)opts->backend);
  lang_build_cache_key_u32(&key, (uint32_t)opts->opt_level);
  lang_build_cache_key_u32(&key, (uint32_t)(opts->min_size != 0));
  lang_build_cache_key_u32(&key, (uint32_t)opts->layout_mode);
  lang_build_cache_key_u32(&key, (uint32_t)opts->target);
  lang_build_cache_key_u32(&key, (uint32_t)opts->runtime_mode);
  lang_build_cache_key_u32(&key, (uint32_t)opts->debug_mode);
  lang_build_cache_key_u32(&key, opts->extra_flags);
  lang_build_cache_key_str(&key,
                           opts->sysroot != NULL ? opts->sysroot : "");
  if (opts->sysroot != NULL && opts->sysroot[0] != '\0') {
    lang_build_cache_key_path_state(&key, opts->sysroot);
  }
  lang_build_cache_key_str(&key, opts->toolchain_tag != NULL
                                       ? opts->toolchain_tag
                                       : "");
  lang_build_cache_key_file(&key, opts->toolchain_path);
  lang_build_cache_key_file(&key, opts->runtime_path);
  lang_build_cache_key_file(&key, opts->pgo_profile_path);
  if (opts->ir_profile_path != NULL && opts->ir_profile_path[0] != '\0') {
    lang_build_cache_key_file(&key, opts->ir_profile_path);
  } else {
    lang_build_cache_key_str(&key, "profile-none");
  }
  lang_build_cache_key_str(&key, opts->profile_out_path != NULL
                                       ? opts->profile_out_path
                                       : "");
  size_t nmods = lang_program_module_count(prog);
  lang_build_cache_key_u32(&key, (uint32_t)nmods);
  for (size_t i = 0; i < nmods; i++) {
    const char *p = lang_program_module_path(prog, i);
    unsigned char csha[32];
    unsigned char iface[32];
    if (!lang_program_module_content_sha256(prog, i, csha) ||
        !lang_program_module_interface_hash(prog, i, iface)) {
      return -1;
    }
    lang_build_cache_key_str(&key, p != NULL ? p : "");
    lang_build_cache_key_bytes(&key, csha, 32u);
    lang_build_cache_key_bytes(&key, iface, 32u);
  }
  size_t nedges = lang_program_import_edge_count(prog);
  lang_build_cache_key_u32(&key, (uint32_t)nedges);
  for (size_t i = 0; i < nedges; i++) {
    size_t from = 0;
    size_t to = 0;
    if (lang_program_import_edge(prog, i, &from, &to) == 0) {
      lang_build_cache_key_u32(&key, (uint32_t)from);
      lang_build_cache_key_u32(&key, (uint32_t)to);
    }
  }
  lang_build_cache_key_final(&key, out_key);
  return 0;
}

/* ---- fetch / store ---------------------------------------------------- */

static void corrupt_warning(const char *artifact, const char *key_hex,
                            const char *reason) {
  fprintf(stderr,
          "lang: warning: build cache %s entry %.16s... is corrupt (%s); "
          "rebuilding\n",
          artifact, key_hex, reason);
}

static void remove_if_exists(const char *path) {
  if (path != NULL) {
    (void)unlink(path);
  }
}

int lang_build_cache_fetch(const unsigned char key[32], const char *artifact,
                           const char *unit_path, uint8_t **out_data,
                           size_t *out_len, LangBuildCacheStatus *out_status) {
  if (out_data != NULL) {
    *out_data = NULL;
  }
  if (out_len != NULL) {
    *out_len = 0;
  }
  if (out_status != NULL) {
    *out_status = LANG_BUILD_CACHE_MISS;
  }
  atomic_fetch_add_explicit(&g_lookups, 1u, memory_order_relaxed);
  if (!g_cache_enabled) {
    if (out_status != NULL) {
      *out_status = LANG_BUILD_CACHE_DISABLED;
    }
    return 0;
  }
  if (key == NULL || artifact == NULL || out_data == NULL || out_len == NULL) {
    return -1;
  }
  char key_hex[65];
  hex_encode(key, 32, key_hex);
  char *data_path = cache_subpath(artifact, key_hex, "data");
  char *meta_path = cache_subpath(artifact, key_hex, "meta");
  char *ref_path = unit_ref_path(artifact, unit_path);
  if (data_path == NULL || meta_path == NULL) {
    free(data_path);
    free(meta_path);
    free(ref_path);
    return -1;
  }
  struct stat dst;
  struct stat mst;
  int have_data = lstat(data_path, &dst) == 0;
  int have_meta = lstat(meta_path, &mst) == 0;
  LangBuildCacheStatus status = LANG_BUILD_CACHE_MISS;
  if (!have_data && !have_meta) {
    if (ref_path != NULL) {
      size_t rlen = 0;
      unsigned char *rdata = read_file_bounded(ref_path, 128u, &rlen);
      if (rdata != NULL) {
        char ref_hex[65];
        int valid = 0;
        if (rlen >= 64u && rlen <= 65u) {
          memcpy(ref_hex, rdata, 64u);
          ref_hex[64] = '\0';
          unsigned char tmp[32];
          if (hex_decode32(ref_hex, tmp) == 0 &&
              (rlen == 64u || rdata[64] == '\n')) {
            valid = 1;
          }
        }
        free(rdata);
        if (!valid) {
          corrupt_warning(artifact, key_hex, "malformed unit reference");
          remove_if_exists(ref_path);
          status = LANG_BUILD_CACHE_CORRUPT;
        } else if (strcmp(ref_hex, key_hex) != 0) {
          status = LANG_BUILD_CACHE_STALE;
        } else {
          corrupt_warning(artifact, key_hex, "referenced entry is missing");
          remove_if_exists(ref_path);
          status = LANG_BUILD_CACHE_CORRUPT;
        }
      }
    }
    goto done;
  }
  if (!have_data || !have_meta || !S_ISREG(dst.st_mode) ||
      !S_ISREG(mst.st_mode)) {
    corrupt_warning(artifact, key_hex,
                    have_data ? "meta missing or not regular"
                              : "data missing or not regular");
    remove_if_exists(data_path);
    remove_if_exists(meta_path);
    status = LANG_BUILD_CACHE_CORRUPT;
    goto done;
  }
  size_t mlen = 0;
  unsigned char *meta = read_file_bounded(meta_path, LBC_META_SIZE, &mlen);
  if (meta == NULL || mlen != LBC_META_SIZE ||
      memcmp(meta, LBC_META_MAGIC, 8u) != 0 ||
      get_u32(meta + 8u) != 1u || get_u32(meta + 12u) != 0u) {
    free(meta);
    corrupt_warning(artifact, key_hex, "malformed metadata");
    remove_if_exists(data_path);
    remove_if_exists(meta_path);
    status = LANG_BUILD_CACHE_CORRUPT;
    goto done;
  }
  uint64_t stored_len = get_u64(meta + 16u);
  unsigned char stored_sha[32];
  memcpy(stored_sha, meta + 56u, 32u);
  if (memcmp(meta + 24u, key, 32u) != 0 ||
      stored_len != (uint64_t)dst.st_size) {
    free(meta);
    corrupt_warning(artifact, key_hex, "key or size mismatch");
    remove_if_exists(data_path);
    remove_if_exists(meta_path);
    status = LANG_BUILD_CACHE_CORRUPT;
    goto done;
  }
  free(meta);
  size_t dlen = 0;
  unsigned char *data = read_file_bounded(data_path, (size_t)stored_len + 1u,
                                          &dlen);
  if (data == NULL || (uint64_t)dlen != stored_len) {
    free(data);
    corrupt_warning(artifact, key_hex, "truncated or unreadable data");
    remove_if_exists(data_path);
    remove_if_exists(meta_path);
    status = LANG_BUILD_CACHE_CORRUPT;
    goto done;
  }
  unsigned char actual_sha[32];
  lang_hash_buf(data, dlen, actual_sha);
  if (memcmp(actual_sha, stored_sha, 32u) != 0) {
    free(data);
    corrupt_warning(artifact, key_hex, "payload digest mismatch");
    remove_if_exists(data_path);
    remove_if_exists(meta_path);
    status = LANG_BUILD_CACHE_CORRUPT;
    goto done;
  }
  status = LANG_BUILD_CACHE_HIT;
  *out_data = data;
  *out_len = dlen;

done:
  if (status == LANG_BUILD_CACHE_HIT) {
    atomic_fetch_add_explicit(&g_hits, 1u, memory_order_relaxed);
  } else if (status == LANG_BUILD_CACHE_STALE) {
    atomic_fetch_add_explicit(&g_stale, 1u, memory_order_relaxed);
  } else if (status == LANG_BUILD_CACHE_CORRUPT) {
    atomic_fetch_add_explicit(&g_corrupt, 1u, memory_order_relaxed);
  } else {
    atomic_fetch_add_explicit(&g_misses, 1u, memory_order_relaxed);
  }
  if (out_status != NULL) {
    *out_status = status;
  }
  free(data_path);
  free(meta_path);
  free(ref_path);
  return 0;
}

int lang_build_cache_store(const unsigned char key[32], const char *artifact,
                           const char *unit_path, const uint8_t *data,
                           size_t len) {
  if (!g_cache_enabled) {
    return 0;
  }
  if (key == NULL || artifact == NULL || (data == NULL && len > 0)) {
    return -1;
  }
  char key_hex[65];
  hex_encode(key, 32, key_hex);
  char *data_path = cache_subpath(artifact, key_hex, "data");
  char *meta_path = cache_subpath(artifact, key_hex, "meta");
  char *ref_path = unit_ref_path(artifact, unit_path);
  if (data_path == NULL || meta_path == NULL || ref_path == NULL) {
    free(data_path);
    free(meta_path);
    free(ref_path);
    return -1;
  }
  unsigned char digest[32];
  lang_hash_buf(data != NULL ? data : (const uint8_t *)"", len, digest);
  unsigned char meta[LBC_META_SIZE];
  memset(meta, 0, sizeof(meta));
  memcpy(meta, LBC_META_MAGIC, 8u);
  put_u32(meta + 8u, 1u);
  put_u32(meta + 12u, 0u);
  put_u64(meta + 16u, (uint64_t)len);
  memcpy(meta + 24u, key, 32u);
  memcpy(meta + 56u, digest, 32u);
  int rc = 0;
  if (atomic_write_file(data_path, data != NULL ? data : (const uint8_t *)"",
                        len, 1) != 0 ||
      atomic_write_file(meta_path, meta, sizeof(meta), 1) != 0) {
    rc = -1;
    goto done;
  }
  char ref[66];
  memcpy(ref, key_hex, 64u);
  ref[64] = '\n';
  ref[65] = '\0';
  if (atomic_write_file(ref_path, (const unsigned char *)ref, 65u, 1) != 0) {
    rc = -1;
    goto done;
  }
  atomic_fetch_add_explicit(&g_writes, 1u, memory_order_relaxed);
done:
  free(data_path);
  free(meta_path);
  free(ref_path);
  return rc;
}

/* ---- receipts --------------------------------------------------------- */

typedef struct ReceiptModule {
  char *path;
  unsigned char content[32];
  unsigned char iface[32];
} ReceiptModule;

typedef struct ReceiptEntry {
  char *artifact;
  char *unit_path;
  unsigned char key[32];
  char key_hex[65];
  LangBuildCacheStatus status;
  LangBuildCacheOptions opts;
  char *ir_profile;
  char *extra_tag;
  char *toolchain_tag;
  char *toolchain_path;
  char *runtime_path;
  char *pgo_profile_path;
  char *sysroot;
  int has_opts;
  size_t artifact_bytes;
  int relinked;
  ReceiptModule *modules;
  size_t n_modules;
} ReceiptEntry;

static ReceiptEntry *g_receipts = NULL;
static size_t g_receipt_n = 0;
static size_t g_receipt_cap = 0;

static void free_receipt_entry(ReceiptEntry *e) {
  free(e->artifact);
  free(e->unit_path);
  free(e->ir_profile);
  free(e->extra_tag);
  free(e->toolchain_tag);
  free(e->toolchain_path);
  free(e->runtime_path);
  free(e->pgo_profile_path);
  free(e->sysroot);
  for (size_t i = 0; i < e->n_modules; i++) {
    free(e->modules[i].path);
  }
  free(e->modules);
  memset(e, 0, sizeof(*e));
}

void lang_build_cache_reset_receipts(void) {
  for (size_t i = 0; i < g_receipt_n; i++) {
    free_receipt_entry(&g_receipts[i]);
  }
  free(g_receipts);
  g_receipts = NULL;
  g_receipt_n = 0;
  g_receipt_cap = 0;
  atomic_store_explicit(&g_lookups, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_hits, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_misses, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_stale, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_corrupt, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_writes, 0u, memory_order_relaxed);
}

void lang_build_cache_record(const char *artifact, const char *unit_path,
                             const LangProgram *prog,
                             const LangBuildCacheOptions *opts,
                             const unsigned char key[32],
                             LangBuildCacheStatus status, size_t artifact_bytes,
                             int relinked) {
  if ((status == LANG_BUILD_CACHE_MISS ||
       status == LANG_BUILD_CACHE_DISABLED) &&
      g_cache_enabled == 0) {
    status = LANG_BUILD_CACHE_DISABLED;
  }
  if (g_receipt_n == g_receipt_cap) {
    size_t ncap = g_receipt_cap == 0 ? 8u : g_receipt_cap * 2u;
    ReceiptEntry *grown =
        (ReceiptEntry *)realloc(g_receipts, ncap * sizeof(ReceiptEntry));
    if (grown == NULL) {
      return;
    }
    g_receipts = grown;
    g_receipt_cap = ncap;
  }
  ReceiptEntry *e = &g_receipts[g_receipt_n++];
  memset(e, 0, sizeof(*e));
  e->artifact = xstrdup(artifact != NULL ? artifact : "");
  e->unit_path = xstrdup(unit_path != NULL ? unit_path : "");
  if (key != NULL) {
    memcpy(e->key, key, 32u);
    hex_encode(key, 32, e->key_hex);
  }
  e->status = status;
  if (opts != NULL) {
    e->has_opts = 1;
    e->opts = *opts;
    e->ir_profile = xstrdup(opts->ir_profile_path != NULL
                                ? opts->ir_profile_path
                                : "");
    e->extra_tag =
        xstrdup(opts->extra_tag != NULL ? opts->extra_tag : "");
    e->toolchain_tag =
        xstrdup(opts->toolchain_tag != NULL ? opts->toolchain_tag : "");
    e->toolchain_path =
        xstrdup(opts->toolchain_path != NULL ? opts->toolchain_path : "");
    e->runtime_path =
        xstrdup(opts->runtime_path != NULL ? opts->runtime_path : "");
    e->pgo_profile_path =
        xstrdup(opts->pgo_profile_path != NULL ? opts->pgo_profile_path : "");
    e->sysroot = xstrdup(opts->sysroot != NULL ? opts->sysroot : "");
    e->opts.ir_profile_path = e->ir_profile;
    e->opts.extra_tag = e->extra_tag;
    e->opts.toolchain_tag = e->toolchain_tag;
    e->opts.toolchain_path = e->toolchain_path;
    e->opts.runtime_path = e->runtime_path;
    e->opts.pgo_profile_path = e->pgo_profile_path;
    e->opts.sysroot = e->sysroot;
  }
  e->artifact_bytes = artifact_bytes;
  e->relinked = relinked;
  if (prog != NULL) {
    size_t n = lang_program_module_count(prog);
    e->modules = (ReceiptModule *)calloc(n == 0 ? 1u : n,
                                         sizeof(ReceiptModule));
    if (e->modules != NULL) {
      e->n_modules = n;
      for (size_t i = 0; i < n; i++) {
        const char *p = lang_program_module_path(prog, i);
        e->modules[i].path = xstrdup(p != NULL ? p : "");
        (void)lang_program_module_content_sha256(
            prog, i, e->modules[i].content);
        (void)lang_program_module_interface_hash(prog, i,
                                                 e->modules[i].iface);
      }
    }
  }
}

int lang_build_cache_receipt_count(void) { return (int)g_receipt_n; }

void lang_build_cache_global_stats(uint64_t *lookups, uint64_t *hits,
                                   uint64_t *misses, uint64_t *stale,
                                   uint64_t *corrupt, uint64_t *writes) {
  if (lookups != NULL) {
    *lookups = atomic_load_explicit(&g_lookups, memory_order_relaxed);
  }
  if (hits != NULL) {
    *hits = atomic_load_explicit(&g_hits, memory_order_relaxed);
  }
  if (misses != NULL) {
    *misses = atomic_load_explicit(&g_misses, memory_order_relaxed);
  }
  if (stale != NULL) {
    *stale = atomic_load_explicit(&g_stale, memory_order_relaxed);
  }
  if (corrupt != NULL) {
    *corrupt = atomic_load_explicit(&g_corrupt, memory_order_relaxed);
  }
  if (writes != NULL) {
    *writes = atomic_load_explicit(&g_writes, memory_order_relaxed);
  }
}

static void json_string(FILE *out, const char *s) {
  fputc('"', out);
  for (const unsigned char *p =
           (const unsigned char *)(s != NULL ? s : "");
       *p != '\0'; p++) {
    switch (*p) {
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
    default:
      if (*p < 0x20u) {
        fprintf(out, "\\u%04x", (unsigned)*p);
      } else {
        fputc((int)*p, out);
      }
      break;
    }
  }
  fputc('"', out);
}

int lang_build_cache_write_report(const char *path, int ok, unsigned jobs) {
  if (path == NULL || path[0] == '\0') {
    return 0;
  }
  char *buf = NULL;
  size_t len = 0;
  FILE *f = open_memstream(&buf, &len);
  if (f == NULL) {
    fprintf(stderr, "lang: error: cannot write build cache report: %s\n",
            strerror(errno != 0 ? errno : ENOMEM));
    return 2;
  }
  uint64_t hits = 0;
  uint64_t misses = 0;
  uint64_t stale = 0;
  uint64_t corrupt = 0;
  uint64_t disabled = 0;
  uint64_t relinked = 0;
  for (size_t i = 0; i < g_receipt_n; i++) {
    switch (g_receipts[i].status) {
    case LANG_BUILD_CACHE_HIT:
      hits++;
      break;
    case LANG_BUILD_CACHE_MISS:
      misses++;
      break;
    case LANG_BUILD_CACHE_STALE:
      stale++;
      break;
    case LANG_BUILD_CACHE_CORRUPT:
      corrupt++;
      break;
    case LANG_BUILD_CACHE_DISABLED:
      disabled++;
      break;
    }
    if (g_receipts[i].relinked) {
      relinked++;
    }
  }
  fprintf(f, "{\n  \"schema_version\": 1,\n  \"kind\": \"build-cache-receipt\",\n");
  fprintf(f, "  \"ok\": %s,\n", ok ? "true" : "false");
  fprintf(f, "  \"enabled\": %s,\n", g_cache_enabled ? "true" : "false");
  fputs("  \"cache_dir\": ", f);
  json_string(f, lang_build_cache_dir());
  fprintf(f, ",\n  \"jobs\": %u,\n", jobs);
  fprintf(f,
          "  \"summary\": {\"lookups\": %llu, \"hits\": %llu, \"misses\": %llu, "
          "\"stale\": %llu, \"corrupt\": %llu, \"disabled\": %llu, "
          "\"writes\": %llu, \"relinked\": %llu},\n",
          (unsigned long long)atomic_load_explicit(&g_lookups, memory_order_relaxed), (unsigned long long)hits,
          (unsigned long long)misses, (unsigned long long)stale,
          (unsigned long long)corrupt, (unsigned long long)disabled,
          (unsigned long long)atomic_load_explicit(&g_writes, memory_order_relaxed), (unsigned long long)relinked);
  fputs("  \"entries\": [", f);
  for (size_t i = 0; i < g_receipt_n; i++) {
    const ReceiptEntry *e = &g_receipts[i];
    fputs(i == 0 ? "\n" : ",\n", f);
    fputs("    {\"artifact\": ", f);
    json_string(f, e->artifact);
    fputs(", \"unit\": ", f);
    json_string(f, e->unit_path);
    fputs(", \"key\": ", f);
    json_string(f, e->key_hex);
    fputs(", \"status\": ", f);
    json_string(f, lang_build_cache_status_name(e->status));
    fputs(", \"backend\": ", f);
    json_string(f, lang_build_cache_backend_name(e->has_opts ? e->opts.backend
                                                             : -1));
    fprintf(f, ", \"opt\": %d, \"min_size\": %s, \"layout\": ",
            e->has_opts ? e->opts.opt_level : 0,
            e->has_opts && e->opts.min_size ? "true" : "false");
    json_string(f, lang_build_cache_layout_name(
                      e->has_opts ? e->opts.layout_mode : 0));
    fputs(", \"target\": ", f);
    json_string(f, lang_build_cache_target_name(e->has_opts ? e->opts.target
                                                             : -1));
    fputs(", \"runtime\": ", f);
    json_string(f, lang_build_cache_runtime_name(
                      e->has_opts ? e->opts.runtime_mode : 0));
    fprintf(f, ", \"module_count\": %zu, \"artifact_bytes\": %zu, "
               "\"relinked\": %s, \"modules\": [",
            e->n_modules, e->artifact_bytes, e->relinked ? "true" : "false");
    for (size_t m = 0; m < e->n_modules; m++) {
      char chex[65];
      char ihex[65];
      hex_encode(e->modules[m].content, 32, chex);
      hex_encode(e->modules[m].iface, 32, ihex);
      fputs(m == 0 ? "{\"path\": " : ", {\"path\": ", f);
      json_string(f, e->modules[m].path);
      fputs(", \"content_sha256\": ", f);
      json_string(f, chex);
      fputs(", \"interface_sha256\": ", f);
      json_string(f, ihex);
      fputs(", \"root\": ", f);
      fputs(m == 0 ? "true}" : "false}", f);
    }
    fputs("]}", f);
  }
  fputs(g_receipt_n == 0 ? "]\n}\n" : "\n  ]\n}\n", f);
  if (fflush(f) != 0 || ferror(f)) {
    (void)fclose(f);
    free(buf);
    fprintf(stderr,
            "lang: error: failed to render build cache report: %s\n",
            strerror(errno != 0 ? errno : EIO));
    return 2;
  }
  (void)fclose(f);
  int rc = atomic_write_file(path, (const unsigned char *)(buf != NULL ? buf : ""),
                             len, 1);
  free(buf);
  if (rc != 0) {
    fprintf(stderr, "lang: error: cannot write build cache report '%s': %s\n",
            path, strerror(errno != 0 ? errno : EIO));
    return 2;
  }
  return 0;
}
