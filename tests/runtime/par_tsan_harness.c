/* ThreadSanitizer harness for the work-stealing LangParPool used by the
 * frontend discovery/loader parse waves. Runs repeated maps with a blocking
 * task so idle workers must steal from another worker's deque. */
#include "frontend/par.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef struct {
  _Atomic int *done;
  int wait_idx;
} ParTsanCtx;

static int wait_done(_Atomic int *done, int want) {
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
    return 0;
  }
  long long deadline = (long long)now.tv_sec * 1000LL +
                       (long long)now.tv_nsec / 1000000LL + 5000;
  while (atomic_load_explicit(done, memory_order_acquire) < want) {
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
      return 0;
    }
    long long cur = (long long)now.tv_sec * 1000LL +
                    (long long)now.tv_nsec / 1000000LL;
    if (cur >= deadline) {
      return 0;
    }
    struct timespec nap = {0, 100000L};
    (void)nanosleep(&nap, NULL);
  }
  return 1;
}

static void par_tsan_task(void *ud, size_t index) {
  ParTsanCtx *ctx = (ParTsanCtx *)ud;
  if ((int)index == ctx->wait_idx) {
    (void)wait_done(ctx->done, 4);
  } else {
    atomic_fetch_add_explicit(ctx->done, 1, memory_order_release);
  }
}

int main(void) {
  LangParPool *p = lang_par_pool_new(4);
  if (p == NULL) {
    return 2;
  }
  uint64_t before = lang_par_pool_steals(p);
  for (int round = 0; round < 20; round++) {
    _Atomic int done = 0;
    ParTsanCtx ctx = {&done, 4};
    lang_par_pool_map(p, 5, par_tsan_task, &ctx);
    if (atomic_load_explicit(&done, memory_order_acquire) != 4) {
      lang_par_pool_free(p);
      return 3;
    }
  }
  if (lang_par_pool_steals(p) <= before) {
    lang_par_pool_free(p);
    return 4;
  }
  lang_par_pool_free(p);
  printf("par-tsan-ok\n");
  return 0;
}
