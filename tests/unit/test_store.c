#include "store/store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks;
static int g_failures;

#define CHECK(cond)                                                           \
  do {                                                                        \
    g_checks++;                                                               \
    if (!(cond)) {                                                            \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
    }                                                                         \
  } while (0)

#define CHECK_EQ_U64(got, want)                                               \
  do {                                                                        \
    uint64_t g_ = (uint64_t)(got);                                            \
    uint64_t w_ = (uint64_t)(want);                                           \
    g_checks++;                                                               \
    if (g_ != w_) {                                                           \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: got %llu, want %llu\n", __FILE__,          \
              __LINE__, (unsigned long long)g_, (unsigned long long)w_);      \
    }                                                                         \
  } while (0)

#define CHECK_EQ_INT(got, want)                                               \
  do {                                                                        \
    int g_ = (int)(got);                                                      \
    int w_ = (int)(want);                                                     \
    g_checks++;                                                               \
    if (g_ != w_) {                                                           \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: got %d, want %d\n", __FILE__, __LINE__, g_, \
              w_);                                                            \
    }                                                                         \
  } while (0)

static int make_dir(char *tmpl) {
  if (mkdtemp(tmpl) == NULL) {
    return -1;
  }
  return 0;
}

static void rm_rf(const char *dir) {
  DIR *d = opendir(dir);
  if (d != NULL) {
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
      char path[512];
      int n;
      if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
        continue;
      }
      n = snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
      if (n > 0 && (size_t)n < sizeof(path)) {
        (void)unlink(path);
      }
    }
    closedir(d);
  }
  (void)rmdir(dir);
}

static int join_path(char *out, size_t out_sz, const char *dir,
                     const char *name) {
  int n = snprintf(out, out_sz, "%s/%s", dir, name);
  if (n < 0 || (size_t)n >= out_sz) {
    return -1;
  }
  return 0;
}

static uint64_t read_file(const char *path, uint8_t **out, size_t *len_out) {
  int fd = open(path, O_RDONLY);
  struct stat st;
  uint8_t *buf;
  size_t done = 0;
  if (fd < 0) {
    return 1;
  }
  if (fstat(fd, &st) != 0 || st.st_size < 0) {
    close(fd);
    return 1;
  }
  buf = (uint8_t *)malloc(st.st_size > 0 ? (size_t)st.st_size : 1u);
  if (buf == NULL) {
    close(fd);
    return 1;
  }
  while (done < (size_t)st.st_size) {
    ssize_t n = read(fd, buf + done, (size_t)st.st_size - done);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      free(buf);
      close(fd);
      return 1;
    }
    if (n == 0) {
      break;
    }
    done += (size_t)n;
  }
  close(fd);
  *out = buf;
  *len_out = (size_t)st.st_size;
  return 0;
}

static int write_file(const char *path, const uint8_t *buf, size_t len) {
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  size_t done = 0;
  if (fd < 0) {
    return -1;
  }
  while (done < len) {
    ssize_t n = write(fd, buf + done, len - done);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      close(fd);
      return -1;
    }
    if (n == 0) {
      close(fd);
      return -1;
    }
    done += (size_t)n;
  }
  if (close(fd) != 0) {
    return -1;
  }
  return 0;
}

static int append_file(const char *path, const uint8_t *buf, size_t len) {
  int fd = open(path, O_WRONLY | O_APPEND);
  size_t done = 0;
  if (fd < 0) {
    return -1;
  }
  while (done < len) {
    ssize_t n = write(fd, buf + done, len - done);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      close(fd);
      return -1;
    }
    if (n == 0) {
      close(fd);
      return -1;
    }
    done += (size_t)n;
  }
  if (close(fd) != 0) {
    return -1;
  }
  return 0;
}

static int truncate_file(const char *path, size_t new_len) {
  return truncate(path, (off_t)new_len);
}

static uint32_t rng_state = 0x12345678u;

static uint32_t rng_next(void) {
  uint32_t x = rng_state;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  rng_state = x;
  return x;
}

static void fill_payload(uint8_t *buf, size_t len, uint32_t seed) {
  uint32_t x = seed == 0u ? 0x9e3779b9u : seed;
  size_t i;
  for (i = 0; i < len; i++) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    buf[i] = (uint8_t)x;
  }
}

/* ---- tests ------------------------------------------------------------ */

static void test_roundtrip(void) {
  char dir[] = "/tmp/langstore-rt-XXXXXX";
  Store *s = NULL;
  uint8_t small[37];
  uint8_t *large;
  uint8_t *out = NULL;
  size_t out_len = 0;
  uint32_t kind = 0;
  uint64_t k_small = 0;
  uint64_t k_empty = 0;
  uint64_t k_large = 0;
  size_t i;

  CHECK_EQ_INT(make_dir(dir), 0);
  CHECK_EQ_INT(store_open(&s, dir, 1), STORE_OK);
  CHECK(s != NULL);
  CHECK_EQ_INT(store_open(NULL, dir, 1), STORE_ERR_RANGE);

  /* Missing key. */
  CHECK_EQ_INT(store_get(s, 0xdeadbeefULL, &kind, (void **)&out, &out_len),
               0);
  CHECK(out == NULL);
  CHECK_EQ_U64(out_len, 0);
  CHECK_EQ_INT(store_has(s, 0xdeadbeefULL), 0);
  CHECK_EQ_INT(store_remove(s, 0xdeadbeefULL), 0);

  /* Zero-length payload. */
  CHECK_EQ_INT(store_put(s, 7u, NULL, 0, &k_empty), STORE_OK);
  CHECK_EQ_INT(store_has(s, k_empty), 1);
  CHECK_EQ_INT(store_bytes(s), 0);
  out = NULL;
  out_len = 99;
  kind = 0;
  CHECK_EQ_INT(store_get(s, k_empty, &kind, (void **)&out, &out_len), 1);
  CHECK(kind == 7u);
  CHECK(out != NULL);
  CHECK_EQ_U64(out_len, 0);
  free(out);
  out = NULL;

  /* Small binary payload with embedded NULs. */
  for (i = 0; i < sizeof(small); i++) {
    small[i] = (uint8_t)i;
  }
  small[0] = 0u;
  small[5] = 0u;
  small[6] = 0u;
  CHECK_EQ_INT(store_put(s, 3u, small, sizeof(small), &k_small), STORE_OK);
  CHECK_EQ_INT(store_has(s, k_small), 1);
  CHECK_EQ_U64(store_bytes(s), sizeof(small));
  out = NULL;
  CHECK_EQ_INT(store_get(s, k_small, &kind, (void **)&out, &out_len), 1);
  CHECK(kind == 3u);
  CHECK_EQ_U64(out_len, sizeof(small));
  CHECK(memcmp(out, small, sizeof(small)) == 0);
  free(out);
  out = NULL;

  /* Large 1 MiB payload. */
  large = (uint8_t *)malloc(1024u * 1024u);
  CHECK(large != NULL);
  fill_payload(large, 1024u * 1024u, 0xabcdef01u);
  CHECK_EQ_INT(store_put(s, 11u, large, 1024u * 1024u, &k_large),
               STORE_OK);
  CHECK_EQ_U64(store_bytes(s), sizeof(small) + 1024u * 1024u);
  out = NULL;
  CHECK_EQ_INT(store_get(s, k_large, &kind, (void **)&out, &out_len), 1);
  CHECK(kind == 11u);
  CHECK_EQ_U64(out_len, 1024u * 1024u);
  CHECK(memcmp(out, large, 1024u * 1024u) == 0);
  free(out);
  out = NULL;

  /* Remove. */
  CHECK_EQ_INT(store_remove(s, k_small), 1);
  CHECK_EQ_INT(store_has(s, k_small), 0);
  CHECK_EQ_INT(store_remove(s, k_small), 0);
  CHECK_EQ_U64(store_bytes(s), 1024u * 1024u);

  store_close(s);
  s = NULL;

  /* Persistence across reopen. */
  CHECK_EQ_INT(store_open(&s, dir, 0), STORE_OK);
  CHECK_EQ_INT(store_has(s, k_empty), 1);
  CHECK_EQ_INT(store_has(s, k_small), 0);
  out = NULL;
  CHECK_EQ_INT(store_get(s, k_large, &kind, (void **)&out, &out_len), 1);
  CHECK(kind == 11u);
  CHECK_EQ_U64(out_len, 1024u * 1024u);
  CHECK(memcmp(out, large, 1024u * 1024u) == 0);
  free(out);
  CHECK_EQ_INT(store_get(s, k_small, &kind, (void **)&out, &out_len), 0);
  store_close(s);
  free(large);
  rm_rf(dir);
}

static void test_dedupe_determinism(void) {
  char dir1[] = "/tmp/langstore-dd1-XXXXXX";
  char dir2[] = "/tmp/langstore-dd2-XXXXXX";
  char log1[512];
  struct stat st1;
  struct stat st2;
  Store *s1 = NULL;
  Store *s2 = NULL;
  const char *msg = "hello deterministic store";
  uint8_t *out = NULL;
  size_t out_len = 0;
  uint32_t kind = 0;
  uint64_t k1 = 0;
  uint64_t k2 = 0;
  uint64_t k_empty = 0;
  uint64_t k3 = 0;

  CHECK_EQ_INT(make_dir(dir1), 0);
  CHECK_EQ_INT(make_dir(dir2), 0);
  CHECK_EQ_INT(store_open(&s1, dir1, 1), STORE_OK);
  CHECK_EQ_INT(store_open(&s2, dir2, 1), STORE_OK);
  CHECK_EQ_INT(join_path(log1, sizeof(log1), dir1, "store.log"), 0);

  /* Known SHA-256("") prefix: e3 b0 c4 42 98 fc 1c 14 (LE u64). */
  CHECK_EQ_INT(store_put(s1, 1u, "", 0, &k_empty), STORE_OK);
  CHECK_EQ_U64(k_empty, 0x141cfc9842c4b0e3ULL);
  CHECK_EQ_INT(store_put(s2, 1u, "", 0, &k3), STORE_OK);
  CHECK_EQ_U64(k3, k_empty);

  CHECK_EQ_INT(store_put(s1, 2u, msg, strlen(msg), &k1), STORE_OK);
  CHECK_EQ_INT(stat(log1, &st1), 0);
  /* Dedupe: same payload/kind returns same key and appends nothing. */
  CHECK_EQ_INT(store_put(s1, 2u, msg, strlen(msg), &k2), STORE_OK);
  CHECK_EQ_U64(k1, k2);
  CHECK_EQ_INT(stat(log1, &st2), 0);
  CHECK_EQ_U64(st2.st_size, st1.st_size);
  CHECK_EQ_U64(store_bytes(s1), strlen(msg));

  /* Different store, same key; kind is per-store metadata. */
  CHECK_EQ_INT(store_put(s2, 9u, msg, strlen(msg), &k3), STORE_OK);
  CHECK_EQ_U64(k3, k1);
  CHECK_EQ_INT(store_get(s2, k3, &kind, (void **)&out, &out_len), 1);
  CHECK(kind == 9u);
  CHECK_EQ_U64(out_len, strlen(msg));
  CHECK(memcmp(out, msg, strlen(msg)) == 0);
  free(out);
  out = NULL;

  store_close(s1);
  s1 = NULL;
  store_close(s2);
  s2 = NULL;

  /* Key stable across reopen. */
  CHECK_EQ_INT(store_open(&s1, dir1, 0), STORE_OK);
  CHECK_EQ_INT(store_put(s1, 4u, msg, strlen(msg), &k3), STORE_OK);
  CHECK_EQ_U64(k3, k1);
  store_close(s1);
  rm_rf(dir1);
  rm_rf(dir2);
}

static void test_remove_compact(void) {
  char dir[] = "/tmp/langstore-cp-XXXXXX";
  char logpath[512];
  struct stat st_before;
  struct stat st_after;
  Store *s = NULL;
  uint8_t payloads[5][64];
  uint64_t keys[5];
  uint32_t i;
  uint8_t *out = NULL;
  size_t out_len = 0;
  uint32_t kind = 0;
  uint64_t k_extra = 0;
  uint8_t extra[64];

  CHECK_EQ_INT(make_dir(dir), 0);
  CHECK_EQ_INT(join_path(logpath, sizeof(logpath), dir, "store.log"), 0);
  CHECK_EQ_INT(store_open(&s, dir, 1), STORE_OK);

  for (i = 0; i < 5u; i++) {
    fill_payload(payloads[i], sizeof(payloads[i]), 100u + i);
    CHECK_EQ_INT(store_put(s, i + 1u, payloads[i], sizeof(payloads[i]),
                           &keys[i]),
                 STORE_OK);
  }
  CHECK_EQ_INT(store_remove(s, keys[1]), 1);
  fill_payload(extra, sizeof(extra), 999u);
  CHECK_EQ_INT(store_put(s, 42u, extra, sizeof(extra), &k_extra), STORE_OK);
  CHECK_EQ_U64(store_bytes(s), 5u * sizeof(payloads[0]));

  /* Removing a key keeps it gone across reopen via tombstone. */
  store_close(s);
  s = NULL;
  CHECK_EQ_INT(store_open(&s, dir, 0), STORE_OK);
  CHECK_EQ_INT(store_has(s, keys[1]), 0);
  CHECK_EQ_INT(store_has(s, keys[0]), 1);

  CHECK_EQ_INT(stat(logpath, &st_before), 0);
  CHECK_EQ_INT(store_compact(s), STORE_OK);
  CHECK_EQ_INT(stat(logpath, &st_after), 0);
  CHECK(st_after.st_size < st_before.st_size);
  CHECK_EQ_U64(store_bytes(s), 5u * sizeof(payloads[0]));

  for (i = 0; i < 5u; i++) {
    if (i == 1u) {
      CHECK_EQ_INT(store_has(s, keys[i]), 0);
      continue;
    }
    out = NULL;
    CHECK_EQ_INT(store_get(s, keys[i], &kind, (void **)&out, &out_len), 1);
    CHECK(kind == i + 1u);
    CHECK_EQ_U64(out_len, sizeof(payloads[i]));
    CHECK(memcmp(out, payloads[i], sizeof(payloads[i])) == 0);
    free(out);
    out = NULL;
  }
  out = NULL;
  CHECK_EQ_INT(store_get(s, k_extra, &kind, (void **)&out, &out_len), 1);
  CHECK(kind == 42u);
  CHECK(memcmp(out, extra, sizeof(extra)) == 0);
  free(out);
  out = NULL;

  store_close(s);
  s = NULL;
  CHECK_EQ_INT(store_open(&s, dir, 0), STORE_OK);
  CHECK_EQ_INT(store_has(s, keys[1]), 0);
  for (i = 0; i < 5u; i++) {
    if (i != 1u) {
      CHECK_EQ_INT(store_has(s, keys[i]), 1);
    }
  }
  CHECK_EQ_INT(store_has(s, k_extra), 1);
  /* Compact empty-ish store works repeatedly. */
  CHECK_EQ_INT(store_compact(s), STORE_OK);
  CHECK_EQ_INT(store_compact(s), STORE_OK);
  store_close(s);

  /* Compact an empty new store. */
  {
    char dir2[] = "/tmp/langstore-cp2-XXXXXX";
    CHECK_EQ_INT(make_dir(dir2), 0);
    CHECK_EQ_INT(store_open(&s, dir2, 1), STORE_OK);
    CHECK_EQ_INT(store_compact(s), STORE_OK);
    store_close(s);
    rm_rf(dir2);
  }
  rm_rf(dir);
}

static void test_budget(void) {
  char dir[] = "/tmp/langstore-bg-XXXXXX";
  Store *s = NULL;
  uint8_t pa[400];
  uint8_t pb[400];
  uint8_t pc[400];
  uint8_t big[1001];
  uint8_t *out = NULL;
  size_t out_len = 0;
  uint32_t kind = 0;
  uint64_t ka = 0;
  uint64_t kb = 0;
  uint64_t kc = 0;
  uint64_t kbig = 0;

  fill_payload(pa, sizeof(pa), 1u);
  fill_payload(pb, sizeof(pb), 2u);
  fill_payload(pc, sizeof(pc), 3u);
  fill_payload(big, sizeof(big), 4u);
  CHECK_EQ_INT(make_dir(dir), 0);
  CHECK_EQ_INT(store_open(&s, dir, 1), STORE_OK);
  CHECK_EQ_INT(store_set_budget(s, 1000u), STORE_OK);

  CHECK_EQ_INT(store_put(s, 1u, pa, sizeof(pa), &ka), STORE_OK);
  CHECK_EQ_INT(store_put(s, 1u, pb, sizeof(pb), &kb), STORE_OK);
  /* Touch A so B is least-recently-used. */
  CHECK_EQ_INT(store_get(s, ka, &kind, (void **)&out, &out_len), 1);
  free(out);
  out = NULL;
  CHECK_EQ_INT(store_put(s, 1u, pc, sizeof(pc), &kc), STORE_OK);
  CHECK_EQ_INT(store_has(s, ka), 1);
  CHECK_EQ_INT(store_has(s, kb), 0);
  CHECK_EQ_INT(store_has(s, kc), 1);
  CHECK(store_bytes(s) <= 1000u);
  CHECK_EQ_U64(store_bytes(s), 800u);

  /* Oversized payload is rejected without changing state. */
  CHECK_EQ_INT(store_put(s, 2u, big, sizeof(big), &kbig),
               STORE_ERR_BUDGET);
  CHECK_EQ_INT(store_has(s, kbig), 0);

  store_close(s);
  s = NULL;
  /* Evictions are persisted as tombstones. */
  CHECK_EQ_INT(store_open(&s, dir, 0), STORE_OK);
  CHECK_EQ_INT(store_has(s, ka), 1);
  CHECK_EQ_INT(store_has(s, kb), 0);
  CHECK_EQ_INT(store_has(s, kc), 1);

  /* Lowering the budget evicts immediately; 0 disables the budget. */
  CHECK_EQ_INT(store_set_budget(s, 400u), STORE_OK);
  CHECK(store_bytes(s) <= 400u);
  CHECK_EQ_INT(store_set_budget(s, 0u), STORE_OK);
  CHECK_EQ_INT(store_put(s, 2u, big, sizeof(big), &kbig), STORE_OK);
  CHECK_EQ_INT(store_has(s, kbig), 1);
  store_close(s);
  rm_rf(dir);
}

static void test_corruption_recovery(void) {
  char dir[] = "/tmp/langstore-cr1-XXXXXX";
  char logpath[512];
  char idxpath[512];
  Store *s = NULL;
  uint8_t p1[100];
  uint8_t p2[120];
  uint8_t p3[80];
  uint8_t *out = NULL;
  size_t out_len = 0;
  uint32_t kind = 0;
  uint64_t k1 = 0;
  uint64_t k2 = 0;
  uint64_t k3 = 0;
  uint64_t k4 = 0;
  uint8_t *filebuf = NULL;
  size_t filelen = 0;

  fill_payload(p1, sizeof(p1), 11u);
  fill_payload(p2, sizeof(p2), 22u);
  fill_payload(p3, sizeof(p3), 33u);
  CHECK_EQ_INT(make_dir(dir), 0);
  CHECK_EQ_INT(join_path(logpath, sizeof(logpath), dir, "store.log"), 0);
  CHECK_EQ_INT(join_path(idxpath, sizeof(idxpath), dir, "store.idx"), 0);

  /* (a) Truncated trailing record: earlier entries survive. */
  CHECK_EQ_INT(store_open(&s, dir, 1), STORE_OK);
  CHECK_EQ_INT(store_put(s, 1u, p1, sizeof(p1), &k1), STORE_OK);
  CHECK_EQ_INT(store_put(s, 2u, p2, sizeof(p2), &k2), STORE_OK);
  CHECK_EQ_INT(store_put(s, 3u, p3, sizeof(p3), &k3), STORE_OK);
  store_close(s);
  s = NULL;
  {
    struct stat st;
    CHECK_EQ_INT(stat(logpath, &st), 0);
    CHECK_EQ_INT(truncate_file(logpath, (size_t)st.st_size - 30u), 0);
  }
  CHECK_EQ_INT(store_open(&s, dir, 0), STORE_OK);
  CHECK_EQ_INT(store_has(s, k1), 1);
  CHECK_EQ_INT(store_has(s, k2), 1);
  CHECK_EQ_INT(store_has(s, k3) >= 0, 1);
  {
    int r = store_get(s, k3, &kind, (void **)&out, &out_len);
    CHECK(r == 0 || r < 0);
    free(out);
    out = NULL;
  }
  CHECK_EQ_INT(store_put(s, 4u, p3, sizeof(p3), &k4), STORE_OK);
  CHECK_EQ_INT(store_has(s, k4), 1);
  store_close(s);
  s = NULL;

  /* (b) Garbage tail is ignored and truncated; store remains writable. */
  {
    uint8_t garbage[37];
    fill_payload(garbage, sizeof(garbage), 0x5555u);
    CHECK_EQ_INT(append_file(logpath, garbage, sizeof(garbage)), 0);
  }
  CHECK_EQ_INT(store_open(&s, dir, 0), STORE_OK);
  CHECK_EQ_INT(store_has(s, k1), 1);
  CHECK_EQ_INT(store_has(s, k2), 1);
  CHECK_EQ_INT(store_has(s, k4), 1);
  CHECK_EQ_INT(store_put(s, 5u, p1, sizeof(p1), &k3), STORE_OK);
  CHECK_EQ_U64(k3, k1);
  store_close(s);
  s = NULL;

  /* (c) Flip a bit in the payload of the last record. */
  CHECK_EQ_INT(read_file(logpath, &filebuf, &filelen), 0);
  CHECK(filelen > 0);
  {
    uint64_t k_last = k4;
    int r;
    filebuf[filelen - 5u] ^= 0x01u;
    CHECK_EQ_INT(write_file(logpath, filebuf, filelen), 0);
    free(filebuf);
    filebuf = NULL;
    CHECK_EQ_INT(store_open(&s, dir, 0), STORE_OK);
    CHECK_EQ_INT(store_has(s, k1), 1);
    CHECK_EQ_INT(store_has(s, k2), 1);
    r = store_get(s, k_last, &kind, (void **)&out, &out_len);
    CHECK(r == 0 || r < 0);
    free(out);
    out = NULL;
    /* Compaction drops the corrupt record. */
    CHECK_EQ_INT(store_compact(s), STORE_OK);
    CHECK_EQ_INT(store_has(s, k_last), 0);
    store_close(s);
    s = NULL;
  }

  /* (d) Corrupt index is ignored and rebuilt from the log. */
  {
    uint8_t junk[256];
    fill_payload(junk, sizeof(junk), 0x7777u);
    CHECK_EQ_INT(write_file(idxpath, junk, sizeof(junk)), 0);
    CHECK_EQ_INT(store_open(&s, dir, 0), STORE_OK);
    CHECK_EQ_INT(store_has(s, k1), 1);
    CHECK_EQ_INT(store_has(s, k2), 1);
    store_close(s);
    s = NULL;
  }

  /* (e) Absurd trailing record header (huge payload length) ignored. */
  {
    uint8_t hdr[64];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "LSR1", 4);
    hdr[4] = 0; /* data flag */
    hdr[8] = 1; /* kind */
    /* key = 0x1122334455667788, length = UINT64_MAX */
    hdr[16] = 0x88;
    hdr[17] = 0x77;
    hdr[18] = 0x66;
    hdr[19] = 0x55;
    hdr[20] = 0x44;
    hdr[21] = 0x33;
    hdr[22] = 0x22;
    hdr[23] = 0x11;
    memset(hdr + 24, 0xff, 8);
    CHECK_EQ_INT(append_file(logpath, hdr, sizeof(hdr)), 0);
    CHECK_EQ_INT(store_open(&s, dir, 0), STORE_OK);
    CHECK_EQ_INT(store_has(s, k1), 1);
    CHECK_EQ_INT(store_get(s, 0x1122334455667788ULL, &kind,
                           (void **)&out, &out_len),
                 0);
    CHECK_EQ_INT(store_compact(s), STORE_OK);
    store_close(s);
    s = NULL;
  }

  /* (f) Wrong version / bad magic rejected without modification. */
  {
    struct stat st_before;
    struct stat st_after;
    uint8_t *buf2 = NULL;
    size_t len2 = 0;
    CHECK_EQ_INT(read_file(logpath, &buf2, &len2), 0);
    CHECK(len2 >= 16u);
    /* Patch version to 999. */
    buf2[4] = 0xe7;
    buf2[5] = 0x03;
    buf2[6] = 0x00;
    buf2[7] = 0x00;
    CHECK_EQ_INT(write_file(logpath, buf2, len2), 0);
    CHECK_EQ_INT(stat(logpath, &st_before), 0);
    CHECK_EQ_INT(store_open(&s, dir, 0), STORE_ERR_VERSION);
    CHECK(s == NULL);
    CHECK_EQ_INT(stat(logpath, &st_after), 0);
    CHECK_EQ_U64(st_after.st_size, st_before.st_size);
    /* Bad magic. */
    buf2[0] = 'X';
    CHECK_EQ_INT(write_file(logpath, buf2, len2), 0);
    CHECK_EQ_INT(store_open(&s, dir, 0), STORE_ERR_FORMAT);
    CHECK(s == NULL);
    free(buf2);
  }

  /* (g) Missing store with create == 0 fails cleanly. */
  {
    char sub[512];
    CHECK_EQ_INT(join_path(sub, sizeof(sub), dir, "nope"), 0);
    CHECK_EQ_INT(store_open(&s, sub, 0), STORE_ERR_NOENT);
    CHECK(s == NULL);
  }

  rm_rf(dir);
}

static void test_random_bytes(void) {
  uint32_t iter;
  for (iter = 0; iter < 80u; iter++) {
    char dir[] = "/tmp/langstore-rnd-XXXXXX";
    char logpath[512];
    char idxpath[512];
    uint8_t buf[512];
    size_t len = iter == 0u ? 0u : (size_t)((iter * 37u) % 400u) + 1u;
    Store *s = NULL;
    uint32_t j;
    int r;

    CHECK_EQ_INT(make_dir(dir), 0);
    CHECK_EQ_INT(join_path(logpath, sizeof(logpath), dir, "store.log"), 0);
    CHECK_EQ_INT(join_path(idxpath, sizeof(idxpath), dir, "store.idx"), 0);

    for (j = 0; j < len; j++) {
      buf[j] = (uint8_t)rng_next();
    }
    if ((iter % 2u) == 0u && len >= 16u) {
      /* Valid magic/version header followed by random record bytes. */
      memcpy(buf, "LSTR", 4);
      buf[4] = 1;
      buf[5] = 0;
      buf[6] = 0;
      buf[7] = 0;
      buf[8] = 16;
      buf[9] = 0;
      buf[10] = 0;
      buf[11] = 0;
      buf[12] = 0;
      buf[13] = 0;
      buf[14] = 0;
      buf[15] = 0;
    }
    CHECK_EQ_INT(write_file(logpath, buf, len), 0);
    /* Random index bytes too. */
    for (j = 0; j < len && j < 128u; j++) {
      buf[j] = (uint8_t)rng_next();
    }
    CHECK_EQ_INT(write_file(idxpath, buf, len < 128u ? len : 128u), 0);

    r = store_open(&s, dir, 0);
    CHECK(r == STORE_OK || r < 0);
    if (r == STORE_OK) {
      uint64_t key;
      for (j = 0; j < 8u; j++) {
        uint8_t kb[8];
        size_t q;
        for (q = 0; q < 8u; q++) {
          kb[q] = (uint8_t)rng_next();
        }
        memcpy(&key, kb, sizeof(key));
        (void)store_has(s, key);
        {
          void *out = NULL;
          size_t out_len = 0;
          uint32_t kind = 0;
          int gr = store_get(s, key, &kind, &out, &out_len);
          CHECK(gr == 0 || gr == 1 || gr < 0);
          free(out);
        }
      }
      /* Store must still be able to accept new data. */
      {
        uint64_t k = 0;
        int pr = store_put(s, 1u, "post-random", 11u, &k);
        CHECK(pr == STORE_OK || pr == STORE_ERR_CORRUPT ||
              pr == STORE_ERR_FORMAT);
      }
      store_close(s);
    }
    rm_rf(dir);
  }
}

typedef struct {
  Store *s;
  uint32_t tid;
  int iters;
  int errors;
  uint64_t keys[64];
  uint32_t kinds[64];
  uint8_t payloads[64][96];
  size_t lens[64];
} ThreadArg;

static void *thread_put_get(void *ud) {
  ThreadArg *a = (ThreadArg *)ud;
  int i;
  for (i = 0; i < a->iters; i++) {
    uint32_t kind = a->tid + 100u;
    size_t len = 16u + ((size_t)(a->tid * 13u + (uint32_t)i * 7u) % 80u);
    uint64_t key = 0;
    uint8_t *out = NULL;
    size_t out_len = 0;
    uint32_t got_kind = 0;
    int r;
    fill_payload(a->payloads[i], len, a->tid * 1000u + (uint32_t)i + 1u);
    a->lens[i] = len;
    a->kinds[i] = kind;
    r = store_put(a->s, kind, a->payloads[i], len, &key);
    if (r != STORE_OK) {
      a->errors++;
      continue;
    }
    a->keys[i] = key;
    r = store_get(a->s, key, &got_kind, (void **)&out, &out_len);
    if (r != 1 || got_kind != kind || out_len != len ||
        memcmp(out, a->payloads[i], len) != 0) {
      a->errors++;
    }
    free(out);
  }
  return NULL;
}

static void test_concurrent(void) {
  char dir[] = "/tmp/langstore-th-XXXXXX";
  Store *s = NULL;
  pthread_t threads[4];
  ThreadArg args[4];
  uint32_t t;
  uint64_t all_bytes = 0;

  CHECK_EQ_INT(make_dir(dir), 0);
  CHECK_EQ_INT(store_open(&s, dir, 1), STORE_OK);
  memset(args, 0, sizeof(args));
  for (t = 0; t < 4u; t++) {
    args[t].s = s;
    args[t].tid = t;
    args[t].iters = 50;
    CHECK_EQ_INT(pthread_create(&threads[t], NULL, thread_put_get, &args[t]),
                 0);
  }
  for (t = 0; t < 4u; t++) {
    (void)pthread_join(threads[t], NULL);
  }
  for (t = 0; t < 4u; t++) {
    int i;
    CHECK_EQ_INT(args[t].errors, 0);
    for (i = 0; i < args[t].iters; i++) {
      uint8_t *out = NULL;
      size_t out_len = 0;
      uint32_t kind = 0;
      CHECK_EQ_INT(store_get(s, args[t].keys[i], &kind, (void **)&out,
                             &out_len),
                   1);
      CHECK(kind == args[t].kinds[i]);
      CHECK_EQ_U64(out_len, args[t].lens[i]);
      CHECK(memcmp(out, args[t].payloads[i], args[t].lens[i]) == 0);
      all_bytes += args[t].lens[i];
      free(out);
    }
  }
  CHECK_EQ_U64(store_bytes(s), all_bytes);
  CHECK_EQ_INT(store_compact(s), STORE_OK);
  CHECK_EQ_INT(store_has(s, args[0].keys[0]), 1);
  store_close(s);
  rm_rf(dir);

  /* Two Store instances on the same directory must not corrupt. */
  {
    char dir2[] = "/tmp/langstore-mi-XXXXXX";
    Store *a = NULL;
    Store *b = NULL;
    ThreadArg ta;
    ThreadArg tb;
    pthread_t th1;
    pthread_t th2;
    int i;

    CHECK_EQ_INT(make_dir(dir2), 0);
    CHECK_EQ_INT(store_open(&a, dir2, 1), STORE_OK);
    CHECK_EQ_INT(store_open(&b, dir2, 0), STORE_OK);
    memset(&ta, 0, sizeof(ta));
    memset(&tb, 0, sizeof(tb));
    ta.s = a;
    ta.tid = 1u;
    ta.iters = 30;
    tb.s = b;
    tb.tid = 2u;
    tb.iters = 30;
    CHECK_EQ_INT(pthread_create(&th1, NULL, thread_put_get, &ta), 0);
    CHECK_EQ_INT(pthread_create(&th2, NULL, thread_put_get, &tb), 0);
    (void)pthread_join(th1, NULL);
    (void)pthread_join(th2, NULL);
    CHECK_EQ_INT(ta.errors, 0);
    CHECK_EQ_INT(tb.errors, 0);
    for (i = 0; i < ta.iters; i++) {
      CHECK_EQ_INT(store_has(a, ta.keys[i]), 1);
      CHECK_EQ_INT(store_has(b, ta.keys[i]), 1);
      CHECK_EQ_INT(store_has(a, tb.keys[i]), 1);
      CHECK_EQ_INT(store_has(b, tb.keys[i]), 1);
    }
    store_close(a);
    store_close(b);

    CHECK_EQ_INT(store_open(&a, dir2, 0), STORE_OK);
    for (i = 0; i < ta.iters; i++) {
      CHECK_EQ_INT(store_has(a, ta.keys[i]), 1);
      CHECK_EQ_INT(store_has(a, tb.keys[i]), 1);
    }
    store_close(a);
    rm_rf(dir2);
  }
}

int main(void) {
  test_roundtrip();
  test_dedupe_determinism();
  test_remove_compact();
  test_budget();
  test_corruption_recovery();
  test_random_bytes();
  test_concurrent();

  printf("test_store: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
