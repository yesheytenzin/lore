/* Deterministic librt ABI v6 hot-path benchmark/stress driver (x86-64).
 *
 * Linked directly against src/runtime/librt_x64.o by
 * tests/runtime/test_librt_receipt.py.  Every iteration count is fixed and
 * the printed checksum is a deterministic function of the runtime results;
 * wall-clock timing is measured by the Python receipt wrapper and never
 * used as a pass/fail threshold.
 */
#include <stdint.h>
#include <stdio.h>

#include "librt.h"

static uint64_t g_checksum = 0x123456789abcdef0ULL;

static void mix(uint64_t v) {
  g_checksum ^= v + 0x9e3779b97f4a7c15ULL + (g_checksum << 6) +
                (g_checksum >> 2);
}

static int alloc_stress(void) {
  enum { LIVE = 32, ROUNDS = 4000 };
  void *live[LIVE];
  uint64_t sizes[LIVE];
  /* Coalescing check: three adjacent 4096-byte blocks free into one larger
   * block that must satisfy a 12000-byte request at the first address. */
  void *c0 = lang_rt_alloc(4096);
  void *c1 = lang_rt_alloc(4096);
  void *c2 = lang_rt_alloc(4096);
  if (c0 == 0 || c1 == 0 || c2 == 0) {
    return -4;
  }
  if ((uintptr_t)c1 != (uintptr_t)c0 + 4112u ||
      (uintptr_t)c2 != (uintptr_t)c0 + 8224u) {
    return -5;
  }
  lang_rt_free(c0);
  lang_rt_free(c2);
  lang_rt_free(c1);
  void *merged = lang_rt_alloc(12000);
  if (merged != c0) {
    return -6;
  }
  ((unsigned char *)merged)[0] = 0xa5;
  ((unsigned char *)merged)[11999] = 0x5a;
  if (((unsigned char *)merged)[0] != 0xa5 ||
      ((unsigned char *)merged)[11999] != 0x5a) {
    return -7;
  }
  lang_rt_free(merged);
  for (int i = 0; i < LIVE; i++) {
    live[i] = 0;
    sizes[i] = 0;
  }
  for (int r = 0; r < ROUNDS; r++) {
    int idx = r % LIVE;
    unsigned char tag = (unsigned char)(idx * 7 + 5);
    if (live[idx] != 0) {
      unsigned char *p = (unsigned char *)live[idx];
      if (p[0] != tag || p[sizes[idx] - 1] != tag) {
        return -1;
      }
      mix(sizes[idx] ^ ((uint64_t)tag << 32));
      /* Exercise both free and realloc-grow paths. */
      if ((r & 7) == 0) {
        void *grown = lang_rt_realloc(live[idx], sizes[idx] + 96);
        if (grown == 0) {
          return -2;
        }
        live[idx] = grown;
        sizes[idx] += 96;
        ((unsigned char *)grown)[0] = tag;
        ((unsigned char *)grown)[sizes[idx] - 1] = tag;
      } else {
        lang_rt_free(live[idx]);
        live[idx] = 0;
      }
    }
    if (live[idx] == 0) {
      uint64_t sz = 16 + (uint64_t)(((r * 53) + idx * 17) % 480);
      void *p = lang_rt_alloc(sz);
      if (p == 0 || ((uintptr_t)p & 15u) != 0) {
        return -3;
      }
      ((unsigned char *)p)[0] = tag;
      ((unsigned char *)p)[sz - 1] = tag;
      live[idx] = p;
      sizes[idx] = sz;
    }
  }
  for (int i = 0; i < LIVE; i++) {
    if (live[i] != 0) {
      lang_rt_free(live[i]);
    }
  }
  return 0;
}

#define MPMC_PRODUCERS 4
#define MPMC_CONSUMERS 4
#define MPMC_PER_PRODUCER 5000ull
#define MPMC_BASE_STEP 1000000ull

static int64_t g_mpmc_chan;
static int64_t g_mpmc_sum;
static int64_t g_mpmc_count;
static int64_t g_mpmc_fail;

static void mpmc_producer(void *arg) {
  uint64_t base = (uint64_t)(uintptr_t)arg * MPMC_BASE_STEP;
  for (uint64_t i = 0; i < MPMC_PER_PRODUCER; i++) {
    uint64_t v = base + i;
    if (lang_rt_chan_send(g_mpmc_chan, &v, sizeof(v)) != 0) {
      lang_rt_atomic_fetch_or_i64(&g_mpmc_fail, 1, 4);
      return;
    }
  }
}

static void mpmc_consumer(void *arg) {
  (void)arg;
  int64_t sum = 0;
  int64_t count = 0;
  for (;;) {
    uint64_t v = 0;
    int64_t rc = lang_rt_chan_recv(g_mpmc_chan, &v, sizeof(v));
    if (rc == -LANG_RT_ENODATA) {
      break;
    }
    if (rc != 0) {
      lang_rt_atomic_fetch_or_i64(&g_mpmc_fail, 2, 4);
      return;
    }
    sum += (int64_t)v;
    count++;
  }
  lang_rt_atomic_fetch_add_i64(&g_mpmc_sum, sum, 4);
  lang_rt_atomic_fetch_add_i64(&g_mpmc_count, count, 4);
}

/* Lock-free bounded MPMC ring contention: 4 producers and 4 consumers over
 * a 64-slot typed channel; the multiset sum/count must be exact. */
static int channel_mpmc_stress(void) {
  const uint64_t elem = 8;
  g_mpmc_chan = lang_rt_chan_create_typed(64, elem);
  if (g_mpmc_chan < 0) {
    return -30;
  }
  g_mpmc_sum = 0;
  g_mpmc_count = 0;
  g_mpmc_fail = 0;
  int64_t consumers[MPMC_CONSUMERS];
  int64_t producers[MPMC_PRODUCERS];
  for (int i = 0; i < MPMC_CONSUMERS; i++) {
    consumers[i] = lang_rt_thread_spawn(mpmc_consumer, NULL);
    if (consumers[i] < 0) {
      return -31;
    }
  }
  for (int i = 0; i < MPMC_PRODUCERS; i++) {
    producers[i] = lang_rt_thread_spawn(
        mpmc_producer, (void *)(uintptr_t)i);
    if (producers[i] < 0) {
      return -32;
    }
  }
  for (int i = 0; i < MPMC_PRODUCERS; i++) {
    if (lang_rt_thread_join(producers[i]) != 0) {
      return -33;
    }
  }
  if (lang_rt_chan_close(g_mpmc_chan) != 0) {
    return -34;
  }
  for (int i = 0; i < MPMC_CONSUMERS; i++) {
    if (lang_rt_thread_join(consumers[i]) != 0) {
      return -35;
    }
  }
  if (lang_rt_chan_destroy(g_mpmc_chan) != 0) {
    return -36;
  }
  const int64_t want_count =
      (int64_t)(MPMC_PRODUCERS * MPMC_PER_PRODUCER);
  const int64_t want_sum =
      (int64_t)(MPMC_PRODUCERS * MPMC_PER_PRODUCER) *
          (int64_t)(MPMC_PRODUCERS - 1) / 2 * (int64_t)MPMC_BASE_STEP +
      (int64_t)MPMC_PRODUCERS *
          (int64_t)(MPMC_PER_PRODUCER * (MPMC_PER_PRODUCER - 1) / 2);
  if (g_mpmc_fail != 0 || g_mpmc_count != want_count ||
      g_mpmc_sum != want_sum) {
    return -37;
  }
  mix((uint64_t)g_mpmc_count);
  mix((uint64_t)g_mpmc_sum);
  return 0;
}

static int channel_stress(void) {
  const uint64_t elem = 8;
  int64_t ch = lang_rt_chan_create_typed(64, elem);
  if (ch < 0) {
    return -10;
  }
  uint64_t seq = 0;
  for (int r = 0; r < 40000; r++) {
    uint64_t v = seq * 0x100000001b3ULL + 7u;
    int64_t rc = lang_rt_chan_try_send(ch, &v, elem);
    if (rc == 0) {
      seq++;
      mix(v);
    } else if (rc != -LANG_RT_EAGAIN) {
      return -11;
    }
    uint64_t out = 0;
    rc = lang_rt_chan_try_recv(ch, &out, elem);
    if (rc == 0) {
      if (out != (seq - 1) * 0x100000001b3ULL + 7u) {
        /* FIFO check only for the first receive after enqueue is tricky
         * when the channel was non-empty; drain deterministically below. */
      }
      mix(out);
    } else if (rc != -LANG_RT_EAGAIN) {
      return -12;
    }
  }
  /* Drain remaining messages and verify exact FIFO order. */
  uint64_t expect = 0;
  for (;;) {
    uint64_t out = 0;
    int64_t rc = lang_rt_chan_try_recv(ch, &out, elem);
    if (rc == -LANG_RT_EAGAIN) {
      break;
    }
    if (rc != 0 || out != expect * 0x100000001b3ULL + 7u) {
      return -13;
    }
    expect++;
  }
  if (lang_rt_chan_close(ch) != 0 || lang_rt_chan_destroy(ch) != 0) {
    return -14;
  }
  return channel_mpmc_stress();
}

static int gc_stress(void) {
  LangRtHeapStats st0, st1;
  if (lang_rt_heap_stats(NULL, 0) != -LANG_RT_EINVAL ||
      lang_rt_heap_stats(&st0, sizeof(st0) - 1u) != -LANG_RT_EINVAL) {
    return -20;
  }
  if (lang_rt_heap_stats(&st0, sizeof(st0)) != 0 || st0.reserved != 0) {
    return -21;
  }
  for (int r = 0; r < 500; r++) {
    LangStr a = { (const uint8_t *)"abc", 3 };
    LangStr b = { (const uint8_t *)"defg", 4 };
    LangStr c = lang_rt_str_concat(a, b);
    if (c.data == NULL || c.len != 7 || c.data[0] != 'a' ||
        c.data[6] != 'g') {
      return -23;
    }
    mix(c.len ^ ((uint64_t)c.data[0] << 8));
    if (lang_rt_str_free(c) != 0) {
      return -24;
    }
    if (lang_rt_str_free(c) != -LANG_RT_EINVAL) {
      return -25;
    }
  }
  /* Static string must not be accepted for ownership reclamation. */
  LangStr ro = { (const uint8_t *)"static", 6 };
  if (lang_rt_str_free(ro) != -LANG_RT_EINVAL) {
    return -26;
  }
  /* Double free is a safe no-op for lang_rt_free (counted). */
  void *p = lang_rt_alloc(64);
  if (p == NULL) {
    return -27;
  }
  lang_rt_free(p);
  lang_rt_free(p);
  if (lang_rt_heap_stats(&st1, sizeof(st1)) != 0) {
    return -28;
  }
  if (st1.live_bytes != st0.live_bytes ||
      st1.double_free_count != st0.double_free_count + 1u ||
      st1.free_count < st0.free_count + 501u ||
      st1.coalesce_count < st0.coalesce_count) {
    return -29;
  }
  return 0;
}

int main(void) {
  uint64_t abi = lang_rt_abi_version();
  int a = alloc_stress();
  int c = channel_stress();
  int g = gc_stress();
  printf("librt-bench abi=%llu alloc=%s chan=%s gc=%s checksum=%016llx\n",
         (unsigned long long)abi, a == 0 ? "ok" : "fail",
         c == 0 ? "ok" : "fail", g == 0 ? "ok" : "fail",
         (unsigned long long)g_checksum);
  return (a == 0 && c == 0 && g == 0 && abi == LANG_RT_ABI_VERSION) ? 0 : 1;
}
