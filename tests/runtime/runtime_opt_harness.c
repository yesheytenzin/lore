/* Runtime optimization safety harness for src/runtime/librt_x64.S.
 *
 * Exercises the 8-byte-chunk string/memory fast paths across length and
 * alignment boundaries with canary bytes, verifies allocator magazine
 * accounting and realloc/double-free behavior, and checks trap/fatal exit
 * codes and diagnostic text in forked children.  Prints a deterministic
 * checksum line on success; any failure prints a short diagnostic and
 * exits non-zero.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "librt.h"

static uint64_t g_checksum = 0xcbf29ce484222325ULL;
static int g_failures = 0;

static void mix(uint64_t v) {
  g_checksum ^= v;
  g_checksum *= 0x100000001b3ULL;
}

static void check(int cond, const char *what, uint64_t value) {
  if (!cond) {
    fprintf(stderr, "runtime-opt: FAIL %s (value=%llu)\n", what,
            (unsigned long long)value);
    g_failures++;
  }
}

static unsigned char pattern(size_t i, unsigned seed) {
  return (unsigned char)(((i * 131u) + (seed * 17u) + 0x5au) & 0xffu);
}

static void test_memcpy_memset(void) {
  unsigned char src[160];
  unsigned char dst[160];
  for (size_t i = 0; i < sizeof(src); i++) {
    src[i] = pattern(i, 3);
  }
  for (size_t len = 0; len <= 96; len++) {
    for (size_t soff = 0; soff < 8; soff += 3) {
      for (size_t doff = 0; doff < 8; doff += 5) {
        for (size_t i = 0; i < sizeof(dst); i++) {
          dst[i] = 0xa5u;
        }
        void *ret = lang_rt_memcpy(dst + doff, src + soff, len);
        check(ret == dst + doff, "memcpy return", len);
        for (size_t i = 0; i < sizeof(dst); i++) {
          unsigned char want = 0xa5u;
          if (i >= doff && i < doff + len) {
            want = src[soff + (i - doff)];
          }
          if (dst[i] != want) {
            check(0, "memcpy canary/content", (uint64_t)len * 1000u + i);
            break;
          }
        }
        mix((uint64_t)dst[doff + (len ? len - 1u : 0u)] ^ len);
      }
    }
    for (size_t off = 0; off < 8; off += 3) {
      for (size_t i = 0; i < sizeof(dst); i++) {
        dst[i] = 0x3cu;
      }
      int byte = (int)(0x41u + (len & 31u));
      void *ret = lang_rt_memset(dst + off, byte, len);
      check(ret == dst + off, "memset return", len);
      for (size_t i = 0; i < sizeof(dst); i++) {
        unsigned char want = 0x3cu;
        if (i >= off && i < off + len) {
          want = (unsigned char)byte;
        }
        if (dst[i] != want) {
          check(0, "memset canary/content", (uint64_t)len * 1000u + i);
          break;
        }
      }
      mix((uint64_t)dst[off + (len ? len - 1u : 0u)] ^ (uint64_t)byte);
    }
  }
}

static int ref_cmp(const unsigned char *a, size_t alen,
                   const unsigned char *b, size_t blen) {
  size_t n = alen < blen ? alen : blen;
  for (size_t i = 0; i < n; i++) {
    if (a[i] < b[i]) {
      return -1;
    }
    if (a[i] > b[i]) {
      return 1;
    }
  }
  if (alen < blen) {
    return -1;
  }
  if (alen > blen) {
    return 1;
  }
  return 0;
}

static void test_str_eq_cmp(void) {
  unsigned char a[160];
  unsigned char b[160];
  for (size_t len = 0; len <= 96; len++) {
    for (unsigned variant = 0; variant < 5u; variant++) {
      for (size_t i = 0; i < sizeof(a); i++) {
        a[i] = pattern(i, 11);
        b[i] = pattern(i, 11);
      }
      if (variant == 1u && len > 0u) {
        b[0] ^= 1u;
      } else if (variant == 2u && len > 0u) {
        b[len / 2u] ^= 0x80u;
      } else if (variant == 3u && len > 0u) {
        b[len - 1u] ^= 0x01u;
      }
      for (size_t off = 0; off < 8; off += 2) {
        size_t blen = variant == 4u && len > 0u ? len - 1u : len;
        LangStr x = {a + off, len};
        LangStr y = {b + off, blen};
        int64_t eq = lang_rt_str_eq(x, y);
        int64_t want_eq = len == blen &&
                          memcmp(a + off, b + off, len) == 0;
        check(eq == want_eq, "str_eq", len);
        int64_t cmp = lang_rt_str_cmp(x, y);
        int want_cmp = ref_cmp(a + off, len, b + off, blen);
        check(cmp == want_cmp, "str_cmp", len);
        mix((uint64_t)(eq + cmp + 2) * 257u + len + off);
      }
    }
  }
}

static void test_str_concat(void) {
  LangRtHeapStats before;
  LangRtHeapStats after;
  check(lang_rt_heap_stats(&before, sizeof(before)) == 0, "stats before", 0);
  unsigned char a[80];
  unsigned char b[80];
  for (size_t i = 0; i < sizeof(a); i++) {
    a[i] = pattern(i, 23);
    b[i] = pattern(i, 47);
  }
  for (size_t alen = 0; alen <= 40; alen += 3) {
    for (size_t blen = 0; blen <= 40; blen += 5) {
      LangStr x = {a, alen};
      LangStr y = {b, blen};
      LangStr c = lang_rt_str_concat(x, y);
      check(c.len == alen + blen, "concat len", alen + blen);
      check(c.data != NULL, "concat data", alen + blen);
      if (c.data != NULL) {
        check(alen == 0 || memcmp(c.data, a, alen) == 0,
              "concat prefix", alen);
        check(blen == 0 || memcmp(c.data + alen, b, blen) == 0,
              "concat suffix", blen);
        mix((uint64_t)c.data[c.len ? c.len - 1u : 0u] + c.len);
      }
      lang_rt_free((void *)c.data);
    }
  }
  check(lang_rt_heap_stats(&after, sizeof(after)) == 0, "stats after", 0);
  check(after.live_bytes == before.live_bytes, "concat live_bytes",
        after.live_bytes);
}

static void test_channels(void) {
  static const uint64_t caps[] = {1u, 2u, 3u, 5u, 7u, 16u, 37u};
  static const uint64_t elem_sizes[] = {1u, 4u, 8u, 12u, 16u, 24u};
  LangRtHeapStats before;
  LangRtHeapStats after;
  check(lang_rt_heap_stats(&before, sizeof(before)) == 0,
        "chan stats before", 0);
  for (size_t si = 0; si < sizeof(elem_sizes) / sizeof(elem_sizes[0]); si++) {
    uint64_t esize = elem_sizes[si];
    uint64_t cap = 5u;
    int64_t ch = lang_rt_chan_create_typed(cap, esize);
    check(ch >= 0, "chan typed create", esize);
    if (ch < 0) {
      continue;
    }
    unsigned char values[5][24];
    unsigned char out[24];
    for (uint64_t i = 0; i < cap; i++) {
      for (uint64_t j = 0; j < esize; j++) {
        values[i][j] = pattern((size_t)(i * 31u + j), (unsigned)esize);
      }
      check(lang_rt_chan_try_send(ch, values[i], esize) == 0,
            "chan typed send", esize);
    }
    for (uint64_t i = 0; i < cap; i++) {
      memset(out, 0, sizeof(out));
      check(lang_rt_chan_try_recv(ch, out, esize) == 0,
            "chan typed recv", esize);
      check(memcmp(out, values[i], esize) == 0, "chan typed bytes", esize);
      mix((uint64_t)out[0] ^ ((uint64_t)out[esize - 1u] << 8) ^ esize);
    }
    check(lang_rt_chan_close(ch) == 0, "chan typed close", esize);
    check(lang_rt_chan_destroy(ch) == 0, "chan typed destroy", esize);
  }
  for (size_t ci = 0; ci < sizeof(caps) / sizeof(caps[0]); ci++) {
    uint64_t cap = caps[ci];
    int64_t ch = lang_rt_chan_create_typed(cap, 8u);
    check(ch >= 0, "chan create", cap);
    if (ch < 0) {
      continue;
    }
    for (uint64_t i = 0; i < cap; i++) {
      uint64_t v = (cap << 32) ^ (i * 0x10001u + 3u);
      check(lang_rt_chan_try_send(ch, &v, 8u) == 0, "chan fill", i);
      mix(v ^ cap);
    }
    uint64_t extra = 0xdeadbeefu;
    check(lang_rt_chan_try_send(ch, &extra, 8u) == -LANG_RT_EAGAIN,
          "chan full eagain", cap);
    for (uint64_t i = 0; i < cap; i++) {
      uint64_t want = (cap << 32) ^ (i * 0x10001u + 3u);
      uint64_t out = 0;
      check(lang_rt_chan_try_recv(ch, &out, 8u) == 0, "chan drain", i);
      check(out == want, "chan fifo", i);
      mix(out);
    }
    uint64_t out = 0;
    check(lang_rt_chan_try_recv(ch, &out, 8u) == -LANG_RT_EAGAIN,
          "chan empty eagain", cap);
    /* Wrap the ring several times past the capacity boundary. */
    for (uint64_t i = 0; i < cap * 3u + 1u; i++) {
      uint64_t v = (cap << 24) ^ (i * 7u + 1u);
      check(lang_rt_chan_try_send(ch, &v, 8u) == 0, "chan wrap send", i);
      out = 0;
      check(lang_rt_chan_try_recv(ch, &out, 8u) == 0, "chan wrap recv", i);
      check(out == v, "chan wrap fifo", i);
      mix(out);
    }
    check(lang_rt_chan_close(ch) == 0, "chan close", cap);
    check(lang_rt_chan_destroy(ch) == 0, "chan destroy", cap);
  }
  check(lang_rt_heap_stats(&after, sizeof(after)) == 0,
        "chan stats after", 0);
  check(after.live_bytes == before.live_bytes, "chan live_bytes",
        after.live_bytes);
}

static void test_channel_edges(void) {
  int64_t ch = lang_rt_chan_create_typed(2u, 8u);
  check(ch >= 0, "edge typed create", 0);
  uint64_t in = 0x1122334455667788ULL;
  uint64_t out = 0;
  check(lang_rt_chan_try_send(ch, &in, 8u) == 0, "edge typed send", 0);
  check(lang_rt_chan_try_send(ch, &in, 4u) == -LANG_RT_EINVAL,
        "edge typed send mismatch", 0);
  memset(&out, 0xaa, sizeof(out));
  check(lang_rt_chan_try_recv(ch, &out, 4u) == -LANG_RT_EINVAL,
        "edge typed recv mismatch", 0);
  check(out == 0xaaaaaaaaaaaaaaaaULL, "edge recv mismatch untouched", 0);
  check(lang_rt_chan_try_recv(ch, &out, 8u) == 0,
        "edge recv after mismatch", 0);
  check(out == in, "edge recv after mismatch value", 0);
  check(lang_rt_chan_recv_timeout(ch, &out, 8u, 0) == -LANG_RT_ETIMEDOUT,
        "edge recv timeout empty", 0);
  check(lang_rt_chan_try_recv(ch, &out, 8u) == -LANG_RT_EAGAIN,
        "edge try recv empty", 0);

  uint64_t in2 = 0x8877665544332211ULL;
  uint64_t in3 = 0xdeadbeefULL;
  check(lang_rt_chan_try_send(ch, &in, 8u) == 0, "edge fill1", 0);
  check(lang_rt_chan_try_send(ch, &in2, 8u) == 0, "edge fill2", 0);
  check(lang_rt_chan_send_timeout(ch, &in3, 8u, 0) == -LANG_RT_ETIMEDOUT,
        "edge send timeout full", 0);
  check(lang_rt_chan_try_send(ch, &in3, 8u) == -LANG_RT_EAGAIN,
        "edge try send full", 0);
  check(lang_rt_chan_recv_timeout(ch, &out, 8u, 0) == 0 && out == in,
        "edge drain timeout1", 0);
  check(lang_rt_chan_recv_timeout(ch, &out, 8u, 0) == 0 && out == in2,
        "edge drain timeout2", 0);

  check(lang_rt_chan_try_send(999, &in, 8u) == -LANG_RT_EINVAL,
        "edge send bad handle", 0);
  check(lang_rt_chan_try_recv(999, &out, 8u) == -LANG_RT_EINVAL,
        "edge recv bad handle", 0);
  check(lang_rt_chan_send_timeout(999, &in, 8u, 0) == -LANG_RT_EINVAL,
        "edge send timeout bad handle", 0);
  check(lang_rt_chan_recv_timeout(999, &out, 8u, 0) == -LANG_RT_EINVAL,
        "edge recv timeout bad handle", 0);
  check(lang_rt_chan_create_typed(1u, 0u) == -LANG_RT_EINVAL,
        "edge typed create zero size", 0);

  check(lang_rt_chan_try_send(ch, &in, 8u) == 0, "edge pre-close send", 0);
  check(lang_rt_chan_close(ch) == 0, "edge close", 0);
  check(lang_rt_chan_close(ch) == 0, "edge close idempotent", 0);
  check(lang_rt_chan_try_send(ch, &in, 8u) == -LANG_RT_EPIPE,
        "edge send closed", 0);
  check(lang_rt_chan_send_timeout(ch, &in, 8u, 0) == -LANG_RT_EPIPE,
        "edge send timeout closed", 0);
  check(lang_rt_chan_recv_timeout(ch, &out, 8u, 0) == 0 && out == in,
        "edge drain after close", 0);
  check(lang_rt_chan_try_recv(ch, &out, 8u) == -LANG_RT_ENODATA,
        "edge try recv closed empty", 0);
  check(lang_rt_chan_recv_timeout(ch, &out, 8u, 0) == -LANG_RT_ENODATA,
        "edge recv timeout closed empty", 0);
  check(lang_rt_chan_destroy(ch) == 0, "edge destroy closed", 0);
  check(lang_rt_chan_destroy(ch) == -LANG_RT_EINVAL,
        "edge double destroy", 0);

  int64_t open = lang_rt_chan_create(1u);
  check(open >= 0, "edge untyped create", 0);
  if (open >= 0) {
    check(lang_rt_chan_destroy(open) == -LANG_RT_EBUSY,
          "edge destroy open busy", 0);
    check(lang_rt_chan_try_send(open, NULL, 8u) == -LANG_RT_EFAULT,
          "edge send null value", 0);
    check(lang_rt_chan_try_recv(open, NULL, 8u) == -LANG_RT_EFAULT,
          "edge recv null out", 0);
    check(lang_rt_chan_close(open) == 0, "edge open close", 0);
    check(lang_rt_chan_destroy(open) == 0, "edge open destroy", 0);
  }
  mix((uint64_t)ch ^ (uint64_t)open ^ 0x101u);
}

static void test_atomics_futex(void) {
  _Alignas(8) uint64_t v = 0;
  check(lang_rt_atomic_store_i64(&v, 0x123456789ULL,
                                 LANG_RT_ORDERING_SEQCST) == 0,
        "atomic store64", 0);
  check(lang_rt_atomic_load_i64(&v, LANG_RT_ORDERING_ACQUIRE) ==
            0x123456789LL,
        "atomic load64", 0);
  check(lang_rt_atomic_load_i64(&v, LANG_RT_ORDERING_RELEASE) ==
            -LANG_RT_EINVAL,
        "atomic load release invalid", 0);
  check(lang_rt_atomic_store_i64(&v, 1, LANG_RT_ORDERING_ACQUIRE) ==
            -LANG_RT_EINVAL,
        "atomic store acquire invalid", 0);
  check(lang_rt_atomic_load_i64(&v, LANG_RT_ORDERING_ACQREL) ==
            -LANG_RT_EINVAL,
        "atomic load acqrel invalid", 0);
  check(lang_rt_atomic_store_i64(&v, 12, LANG_RT_ORDERING_RELAXED) == 0,
        "atomic store reset", 0);
  check(lang_rt_atomic_fetch_or_i64(&v, 3, LANG_RT_ORDERING_ACQREL) == 12,
        "atomic fetch_or", 0);
  check(lang_rt_atomic_load_i64(&v, LANG_RT_ORDERING_SEQCST) == 15,
        "atomic or result", 0);
  check(lang_rt_atomic_fetch_and_i64(&v, 10, LANG_RT_ORDERING_ACQREL) == 15,
        "atomic fetch_and", 0);
  check(lang_rt_atomic_fetch_xor_i64(&v, 15, LANG_RT_ORDERING_ACQREL) == 10,
        "atomic fetch_xor", 0);
  check(lang_rt_atomic_load_i64(&v, LANG_RT_ORDERING_SEQCST) == 5,
        "atomic xor result", 0);
  check(lang_rt_atomic_cas_i64(&v, 5, 21, LANG_RT_ORDERING_SEQCST) == 5,
        "atomic cas success old", 0);
  check(lang_rt_atomic_cas_i64(&v, 5, 99, LANG_RT_ORDERING_SEQCST) == 21,
        "atomic cas failure old", 0);
  check(lang_rt_atomic_cas_i64(&v, 21, 99, 5u) == -LANG_RT_EINVAL,
        "atomic cas bad ordering", 0);
  check(lang_rt_atomic_load_i64(&v, LANG_RT_ORDERING_SEQCST) == 21,
        "atomic cas failed unchanged", 0);
  check(lang_rt_atomic_fetch_sub_i64(&v, 4, LANG_RT_ORDERING_ACQREL) == 21,
        "atomic fetch_sub", 0);
  check(lang_rt_atomic_swap_i64(&v, 0, LANG_RT_ORDERING_RELEASE) == 17,
        "atomic swap release", 0);
  check(lang_rt_atomic_fetch_add_i64(&v, 5, 9u) == -LANG_RT_EINVAL,
        "atomic fetch_add bad ordering", 0);
  check(lang_rt_atomic_load_i64(&v, LANG_RT_ORDERING_RELAXED) == 0,
        "atomic bad ordering unchanged", 0);

  int32_t w = 0;
  check(lang_rt_atomic_store_i32(&w, 7, LANG_RT_ORDERING_SEQCST) == 0,
        "atomic store32", 0);
  check(lang_rt_atomic_load_i32(&w, LANG_RT_ORDERING_RELAXED) == 7,
        "atomic load32", 0);
  check(lang_rt_atomic_fetch_add_i32(&w, 10, LANG_RT_ORDERING_ACQREL) == 7,
        "atomic fetch_add32", 0);
  check(w == 17, "atomic add32 result", 0);
  check(lang_rt_atomic_fetch_and_i32(&w, 0xf, LANG_RT_ORDERING_ACQREL) == 17,
        "atomic and32", 0);
  check(w == 1, "atomic and32 result", 0);
  check(lang_rt_atomic_fetch_add_i32(&w, 5, 9u) == -LANG_RT_EINVAL,
        "atomic fetch_add32 bad ordering", 0);
  check(w == 1, "atomic add32 unchanged", 0);

  int32_t word = 0;
  check(lang_rt_futex_wake(&word, 1) == 0, "futex wake no waiters", 0);
  check(lang_rt_futex_wait(&word, 1, 0) == -LANG_RT_EAGAIN,
        "futex wait mismatch", 0);
  check(lang_rt_futex_wait(&word, 0, 0) == -LANG_RT_ETIMEDOUT,
        "futex wait zero timeout", 0);
  mix(v ^ (uint64_t)(uint32_t)w ^ (uint64_t)(uint32_t)word);
}

static void test_allocator(void) {
  LangRtHeapStats s0;
  LangRtHeapStats s1;
  void *blocks[64];
  check(lang_rt_heap_stats(&s0, sizeof(s0)) == 0, "alloc stats0", 0);
  uint64_t bytes0 = lang_rt_heap_alloc_bytes();
  for (size_t i = 0; i < 64; i++) {
    size_t sz = (i * 23u) % 520u;
    blocks[i] = lang_rt_alloc(sz);
    check(blocks[i] != NULL, "alloc non-null", i);
    check(((uintptr_t)blocks[i] & 15u) == 0, "alloc alignment", i);
    unsigned char *p = (unsigned char *)blocks[i];
    p[0] = (unsigned char)(i ^ 0x5au);
    p[(sz ? sz : 16u) - 1u] = (unsigned char)(i * 3u + 1u);
  }
  for (size_t i = 0; i < 64; i++) {
    size_t sz = (i * 23u) % 520u;
    unsigned char *p = (unsigned char *)blocks[i];
    check(p[0] == (unsigned char)(i ^ 0x5au), "alloc front canary", i);
    check(p[(sz ? sz : 16u) - 1u] == (unsigned char)(i * 3u + 1u),
          "alloc end canary", i);
  }
  for (size_t i = 0; i < 64; i++) {
    if ((i & 1u) == 0u) {
      size_t oldsz = (i * 23u) % 520u;
      unsigned char expect = (unsigned char)(i ^ 0x5au);
      void *grown = lang_rt_realloc(blocks[i], oldsz + 96u);
      check(grown != NULL, "realloc non-null", i);
      if (grown != NULL) {
        check(((unsigned char *)grown)[0] == expect, "realloc preserve", i);
        lang_rt_free(grown);
      }
    } else {
      lang_rt_free(blocks[i]);
    }
  }
  check(lang_rt_heap_stats(&s1, sizeof(s1)) == 0, "alloc stats1", 0);
  check(s1.live_bytes == s0.live_bytes, "alloc live_bytes", s1.live_bytes);
  check(lang_rt_heap_alloc_bytes() > bytes0, "alloc bytes counter", 0);

  void *p = lang_rt_alloc(32);
  check(p != NULL, "double free setup", 0);
  LangRtHeapStats d0;
  LangRtHeapStats d1;
  LangRtHeapStats d2;
  check(lang_rt_heap_stats(&d0, sizeof(d0)) == 0, "dfree stats0", 0);
  lang_rt_free(p);
  check(lang_rt_heap_stats(&d1, sizeof(d1)) == 0, "dfree stats1", 0);
  lang_rt_free(p);
  check(lang_rt_heap_stats(&d2, sizeof(d2)) == 0, "dfree stats2", 0);
  check(d2.double_free_count == d1.double_free_count + 1u,
        "double_free_count", d2.double_free_count);
  check(d2.live_bytes == d1.live_bytes, "double free live_bytes",
        d2.live_bytes);
  check(d1.live_bytes < d0.live_bytes, "first free live_bytes",
        d1.live_bytes);
  lang_rt_free(NULL);
}

typedef void (*TrapFn)(void);

static void do_bounds(void) {
  lang_rt_bounds(5u, 5u);
}

static void do_overflow(void) {
  (void)lang_rt_add_i64(INT64_MAX, 1);
}

static void do_divzero(void) {
  (void)lang_rt_div_u64(7u, 0u);
}

static void do_assert(void) {
  lang_rt_assert(false);
}

static void do_concat_overflow(void) {
  LangStr a = {(const uint8_t *)"x", UINT64_MAX};
  LangStr b = {(const uint8_t *)"y", 1u};
  LangStr c = lang_rt_str_concat(a, b);
  (void)c;
}

static void expect_exit(TrapFn fn, int want_code, const char *needle,
                        const char *what) {
  int pipefd[2];
  if (pipe(pipefd) != 0) {
    check(0, "pipe", (uint64_t)errno);
    return;
  }
  pid_t pid = fork();
  if (pid < 0) {
    close(pipefd[0]);
    close(pipefd[1]);
    check(0, "fork", (uint64_t)errno);
    return;
  }
  if (pid == 0) {
    close(pipefd[0]);
    if (dup2(pipefd[1], 2) < 0) {
      _exit(126);
    }
    close(pipefd[1]);
    fn();
    _exit(0);
  }
  close(pipefd[1]);
  char buf[512];
  size_t used = 0;
  for (;;) {
    ssize_t n = read(pipefd[0], buf + used, sizeof(buf) - 1u - used);
    if (n <= 0) {
      break;
    }
    used += (size_t)n;
    if (used >= sizeof(buf) - 1u) {
      break;
    }
  }
  buf[used] = '\0';
  close(pipefd[0]);
  int status = 0;
  if (waitpid(pid, &status, 0) < 0) {
    check(0, "waitpid", (uint64_t)errno);
    return;
  }
  int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  check(code == want_code, what, (uint64_t)(unsigned)code);
  if (strstr(buf, needle) == NULL) {
    check(0, what, 0);
  }
  mix((uint64_t)code ^ (uint64_t)used);
}

int main(void) {
  test_memcpy_memset();
  test_str_eq_cmp();
  test_str_concat();
  test_channels();
  test_channel_edges();
  test_atomics_futex();
  test_allocator();
  expect_exit(do_bounds, 101, "R0001", "trap_bounds");
  expect_exit(do_overflow, 101, "R0002", "trap_overflow");
  expect_exit(do_divzero, 101, "R0003", "trap_divzero");
  expect_exit(do_assert, 1, "assertion failed", "fatal_assert");
  expect_exit(do_concat_overflow, 1, "string too large", "fatal_concat");
  printf("runtime-opt: %s checksum=%016llx\n",
         g_failures == 0 ? "OK" : "FAIL",
         (unsigned long long)g_checksum);
  return g_failures == 0 ? 0 : 1;
}
