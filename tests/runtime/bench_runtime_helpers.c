/* Deterministic microbenchmark/driver for shared runtime helper fast paths.
 *
 * Prints one line with a deterministic checksum over all results and
 * elapsed nanoseconds for each operation family.  Timing is informational;
 * the Python receipt wrapper requires byte-identical checksums across all
 * repeats and (when supplied) between a baseline and current runtime.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "librt.h"

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint64_t mix(uint64_t h, uint64_t v) {
  h ^= v;
  h *= 0x100000001b3ull;
  return h;
}

static void fill(unsigned char *a, unsigned char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    a[i] = (unsigned char)(i * 131u + 7u);
    b[i] = a[i];
  }
}

int main(void) {
  enum { MEM_N = 1 << 18, STR_N = 1 << 19, CONCAT_N = 65536,
         ALLOC_N = 200000, SMALL_N = 400000, CHAN_N = 50000,
         CHAN_ROUNDS = 4, MUTEX_N = 200000 };
  unsigned char *a = (unsigned char *)malloc(8192);
  unsigned char *b = (unsigned char *)malloc(8192);
  if (a == NULL || b == NULL) {
    return 2;
  }
  unsigned char ref[8192];
  fill(a, b, 8192);
  memcpy(ref, a, sizeof(ref));
  uint64_t h = 0;

  uint64_t t0 = now_ns();
  for (int it = 0; it < MEM_N; it++) {
    size_t len = (size_t)((it * 37) % 4096) + 1u;
    memcpy(b, ref, sizeof(ref));
    lang_rt_memcpy(b, a, len);
    h = mix(h, (uint64_t)b[len - 1u] ^ (uint64_t)b[0] ^ (uint64_t)len);
  }
  uint64_t t1 = now_ns();

  for (int it = 0; it < MEM_N; it++) {
    size_t len = (size_t)((it * 53) % 4096) + 1u;
    memset(a, 0, sizeof(ref));
    lang_rt_memset(a, it & 0xff, len);
    h = mix(h, (uint64_t)a[len - 1u] ^ (uint64_t)a[0] ^ (uint64_t)len);
  }
  uint64_t t2 = now_ns();

  fill(a, b, 8192);
  uint64_t eqh = 0;
  uint64_t t3 = now_ns();
  for (int it = 0; it < STR_N; it++) {
    size_t len = (size_t)((it * 29) % 4096) + 1u;
    LangStr x = {a, len};
    LangStr y = {b, len};
    uint64_t r = (uint64_t)lang_rt_str_eq(x, y);
    b[len - 1u] ^= (unsigned char)(it & 1);
    uint64_t r2 = (uint64_t)lang_rt_str_eq(x, y);
    b[len - 1u] ^= (unsigned char)(it & 1);
    eqh = mix(eqh, r + (r2 << 1) + (uint64_t)len);
  }
  uint64_t t4 = now_ns();

  uint64_t cmph = 0;
  for (int it = 0; it < STR_N; it++) {
    size_t len = (size_t)((it * 31) % 4096) + 1u;
    LangStr x = {a, len};
    LangStr y = {b, len};
    int64_t r = lang_rt_str_cmp(x, y);
    b[len - 1u] ^= (unsigned char)(it & 1);
    int64_t r2 = lang_rt_str_cmp(x, y);
    b[len - 1u] ^= (unsigned char)(it & 1);
    cmph = mix(cmph, (uint64_t)r + (uint64_t)(r2 + 1) * 3u + (uint64_t)len);
  }
  uint64_t t5 = now_ns();

  fill(a, b, 8192);
  uint64_t ch = 0;
  for (int it = 0; it < CONCAT_N; it++) {
    size_t la = (size_t)((it * 17) % 512) + 1u;
    size_t lb = (size_t)((it * 23) % 512) + 1u;
    LangStr x = {a, la};
    LangStr y = {b, lb};
    LangStr c = lang_rt_str_concat(x, y);
    if (c.data == NULL) {
      return 3;
    }
    ch = mix(ch, (uint64_t)c.data[0] + (uint64_t)c.data[c.len - 1u] +
                    (uint64_t)c.len);
    lang_rt_free((void *)c.data);
  }
  uint64_t t6 = now_ns();

  uint64_t ah = 0;
  for (int it = 0; it < ALLOC_N; it++) {
    size_t sz = (size_t)(16 + (it % 32) * 16);
    void *p = lang_rt_alloc(sz);
    if (p == NULL) {
      return 4;
    }
    unsigned char *u = (unsigned char *)p;
    u[0] = (unsigned char)it;
    ah = mix(ah, (uint64_t)u[0] + (uint64_t)sz);
    lang_rt_free(p);
  }
  uint64_t t7 = now_ns();

  uint64_t smallh = 0;
  uint64_t t8 = now_ns();
  for (int it = 0; it < SMALL_N; it++) {
    size_t len = (size_t)(it % 33);
    size_t off = (size_t)((it * 7) % 8);
    unsigned char last = (unsigned char)(len ? len - 1u : 0u);
    memset(b, 0xa5, 64);
    if (lang_rt_memcpy(b + off, a + off, len) != b + off) {
      return 5;
    }
    smallh = mix(smallh, (uint64_t)b[off + last] ^ ((uint64_t)len << 8));
    memset(b, 0x5a, 64);
    if (lang_rt_memset(b + off, it & 0xff, len) != b + off) {
      return 6;
    }
    smallh = mix(smallh, (uint64_t)b[off + last] ^ ((uint64_t)len << 16));
  }
  uint64_t t9 = now_ns();

  uint64_t chanh = 0;
  uint64_t t10 = now_ns();
  for (int round = 0; round < CHAN_ROUNDS; round++) {
    int64_t ch_id = lang_rt_chan_create_typed(37, 8);
    if (ch_id < 0) {
      return 7;
    }
    for (int it = 0; it < CHAN_N; it++) {
      uint64_t v = ((uint64_t)round << 32) ^ (uint64_t)it;
      uint64_t out = 0;
      if (lang_rt_chan_try_send(ch_id, &v, 8) != 0) {
        return 8;
      }
      if (lang_rt_chan_try_recv(ch_id, &out, 8) != 0) {
        return 9;
      }
      chanh = mix(chanh, out ^ ((uint64_t)it * 3u));
    }
    if (lang_rt_chan_close(ch_id) != 0 ||
        lang_rt_chan_destroy(ch_id) != 0) {
      return 10;
    }
  }
  uint64_t t11 = now_ns();

  uint64_t mh = 0;
  uint64_t t12 = now_ns();
  int64_t mtx = lang_rt_mutex_create();
  if (mtx < 0) {
    return 11;
  }
  for (int it = 0; it < MUTEX_N; it++) {
    if (lang_rt_mutex_lock(mtx) != 0) {
      return 12;
    }
    mh = mix(mh, (uint64_t)it ^ 0x5a5au);
    if (lang_rt_mutex_unlock(mtx) != 0) {
      return 13;
    }
  }
  if (lang_rt_mutex_destroy(mtx) != 0) {
    return 14;
  }
  uint64_t t13 = now_ns();

  h ^= eqh ^ cmph ^ ch ^ ah ^ smallh ^ chanh ^ mh;
  printf("checksum=%016llx memcpy_ns=%llu memset_ns=%llu eq_ns=%llu "
         "cmp_ns=%llu concat_ns=%llu alloc_ns=%llu smallcopy_ns=%llu "
         "chan_ns=%llu mutex_ns=%llu\n",
         (unsigned long long)h, (unsigned long long)(t1 - t0),
         (unsigned long long)(t2 - t1), (unsigned long long)(t4 - t3),
         (unsigned long long)(t5 - t4), (unsigned long long)(t6 - t5),
         (unsigned long long)(t7 - t6), (unsigned long long)(t9 - t8),
         (unsigned long long)(t11 - t10), (unsigned long long)(t13 - t12));
  free(a);
  free(b);
  return 0;
}
