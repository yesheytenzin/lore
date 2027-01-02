#define _POSIX_C_SOURCE 200809L

#include "par.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  LangParPool *pool;
  unsigned id;
} ParWorker;

typedef struct {
  pthread_mutex_t mu;
  size_t *tasks;
  size_t head;
  size_t tail;
} ParQueue;

struct LangParPool {
  unsigned jobs;
  unsigned npool;
  pthread_t *threads;
  ParWorker *workers;
  pthread_mutex_t mu;     /* protects job state / parking barrier */
  pthread_mutex_t map_mu; /* serializes map calls */
  pthread_cond_t job_cv;  /* workers wake for a new map generation */
  pthread_cond_t done_cv; /* caller wakes when all tasks finish */
  pthread_cond_t parked_cv; /* caller waits for workers to park */
  size_t job_remaining;
  size_t parked;
  uint64_t job_gen;
  LangParFn job_fn;
  void *job_ctx;
  int shutdown;
  ParQueue *queues; /* `jobs` per-worker deques (caller is id 0) */
  _Atomic uint64_t steals;
};

static void *xcalloc(size_t n, size_t sz) {
  void *p = calloc(n ? n : 1, sz ? sz : 1);
  if (p == NULL) {
    abort();
  }
  return p;
}

/* Claim one task: pop this worker's own deque from the back, or steal from
 * the front of another worker's deque (round-robin victim order). */
static int par_claim(LangParPool *p, unsigned self, size_t *out_idx) {
  ParQueue *own = &p->queues[self];
  pthread_mutex_lock(&own->mu);
  if (own->head < own->tail) {
    *out_idx = own->tasks[--own->tail];
    pthread_mutex_unlock(&own->mu);
    return 1;
  }
  pthread_mutex_unlock(&own->mu);
  for (unsigned off = 1; off < p->jobs; off++) {
    unsigned victim = (self + off) % p->jobs;
    ParQueue *vq = &p->queues[victim];
    pthread_mutex_lock(&vq->mu);
    if (vq->head < vq->tail) {
      *out_idx = vq->tasks[vq->head++];
      pthread_mutex_unlock(&vq->mu);
      atomic_fetch_add_explicit(&p->steals, 1, memory_order_relaxed);
      return 1;
    }
    pthread_mutex_unlock(&vq->mu);
  }
  return 0;
}

static void *par_worker_main(void *arg) {
  ParWorker *pw = (ParWorker *)arg;
  LangParPool *p = pw->pool;
  uint64_t seen_gen = 0;
  pthread_mutex_lock(&p->mu);
  for (;;) {
    while (!p->shutdown && p->job_gen == seen_gen) {
      pthread_cond_wait(&p->job_cv, &p->mu);
    }
    if (p->shutdown) {
      break;
    }
    seen_gen = p->job_gen;
    LangParFn fn = p->job_fn;
    void *ctx = p->job_ctx;
    pthread_mutex_unlock(&p->mu);

    for (;;) {
      size_t idx = 0;
      if (!par_claim(p, pw->id, &idx)) {
        break;
      }
      fn(ctx, idx);
      pthread_mutex_lock(&p->mu);
      p->job_remaining--;
      if (p->job_remaining == 0) {
        pthread_cond_broadcast(&p->done_cv);
      }
      pthread_mutex_unlock(&p->mu);
    }

    pthread_mutex_lock(&p->mu);
    p->parked++;
    if (p->parked == (size_t)p->npool) {
      pthread_cond_broadcast(&p->parked_cv);
    }
  }
  pthread_mutex_unlock(&p->mu);
  return NULL;
}

LangParPool *lang_par_pool_new(unsigned jobs) {
  if (jobs == 0) {
    jobs = 1;
  }
  LangParPool *p = (LangParPool *)calloc(1, sizeof(LangParPool));
  if (p == NULL) {
    return NULL;
  }
  p->jobs = jobs;
  pthread_mutex_init(&p->mu, NULL);
  pthread_mutex_init(&p->map_mu, NULL);
  pthread_cond_init(&p->job_cv, NULL);
  pthread_cond_init(&p->done_cv, NULL);
  pthread_cond_init(&p->parked_cv, NULL);
  atomic_init(&p->steals, 0);
  if (jobs <= 1) {
    return p;
  }
  p->queues = (ParQueue *)calloc(jobs, sizeof(ParQueue));
  p->npool = jobs - 1u;
  p->threads = (pthread_t *)calloc(p->npool, sizeof(pthread_t));
  p->workers = (ParWorker *)calloc(p->npool, sizeof(ParWorker));
  if (p->queues == NULL || p->threads == NULL || p->workers == NULL) {
    free(p->queues);
    free(p->threads);
    free(p->workers);
    pthread_cond_destroy(&p->parked_cv);
    pthread_cond_destroy(&p->done_cv);
    pthread_cond_destroy(&p->job_cv);
    pthread_mutex_destroy(&p->map_mu);
    pthread_mutex_destroy(&p->mu);
    free(p);
    return NULL;
  }
  for (unsigned i = 0; i < jobs; i++) {
    pthread_mutex_init(&p->queues[i].mu, NULL);
  }
  unsigned started = 0;
  for (unsigned i = 0; i < p->npool; i++) {
    p->workers[i].pool = p;
    p->workers[i].id = i + 1u;
    if (pthread_create(&p->threads[i], NULL, par_worker_main,
                       &p->workers[i]) != 0) {
      break;
    }
    started++;
  }
  if (started != p->npool) {
    pthread_mutex_lock(&p->mu);
    p->shutdown = 1;
    pthread_cond_broadcast(&p->job_cv);
    pthread_mutex_unlock(&p->mu);
    for (unsigned i = 0; i < started; i++) {
      pthread_join(p->threads[i], NULL);
    }
    for (unsigned i = 0; i < jobs; i++) {
      pthread_mutex_destroy(&p->queues[i].mu);
    }
    free(p->queues);
    free(p->threads);
    free(p->workers);
    pthread_cond_destroy(&p->parked_cv);
    pthread_cond_destroy(&p->done_cv);
    pthread_cond_destroy(&p->job_cv);
    pthread_mutex_destroy(&p->map_mu);
    pthread_mutex_destroy(&p->mu);
    free(p);
    return NULL;
  }
  return p;
}

void lang_par_pool_free(LangParPool *pool) {
  if (pool == NULL) {
    return;
  }
  if (pool->npool > 0) {
    pthread_mutex_lock(&pool->mu);
    pool->shutdown = 1;
    pthread_cond_broadcast(&pool->job_cv);
    pthread_mutex_unlock(&pool->mu);
    for (unsigned i = 0; i < pool->npool; i++) {
      pthread_join(pool->threads[i], NULL);
    }
    for (unsigned i = 0; i < pool->jobs; i++) {
      pthread_mutex_destroy(&pool->queues[i].mu);
    }
    free(pool->queues);
    free(pool->threads);
    free(pool->workers);
  }
  pthread_cond_destroy(&pool->parked_cv);
  pthread_cond_destroy(&pool->done_cv);
  pthread_cond_destroy(&pool->job_cv);
  pthread_mutex_destroy(&pool->map_mu);
  pthread_mutex_destroy(&pool->mu);
  free(pool);
}

unsigned lang_par_pool_jobs(const LangParPool *pool) {
  return pool != NULL ? pool->jobs : 0u;
}

/* Load atomics through const pointer (keeps -Wcast-qual clean). */
uint64_t lang_par_pool_steals(const LangParPool *pool) {
  if (pool == NULL) {
    return 0;
  }
  _Atomic uint64_t *mp = (_Atomic uint64_t *)(uintptr_t)&pool->steals;
  return (uint64_t)atomic_load_explicit(mp, memory_order_relaxed);
}

void lang_par_pool_map(LangParPool *pool, size_t count, LangParFn fn,
                       void *ctx) {
  if (count == 0 || fn == NULL) {
    return;
  }
  if (pool == NULL || pool->npool == 0) {
    for (size_t i = 0; i < count; i++) {
      fn(ctx, i);
    }
    return;
  }
  pthread_mutex_lock(&pool->map_mu);

  /* Allocate per-worker deques and assign tasks round-robin. */
  size_t *pos = (size_t *)xcalloc(pool->jobs, sizeof(size_t));
  for (unsigned k = 0; k < pool->jobs; k++) {
    size_t cap = count / pool->jobs +
                 ((size_t)k < count % pool->jobs ? 1u : 0u);
    pool->queues[k].tasks =
        cap != 0 ? (size_t *)xcalloc(cap, sizeof(size_t)) : NULL;
    pool->queues[k].head = 0;
    pool->queues[k].tail = 0;
  }
  for (size_t i = 0; i < count; i++) {
    unsigned k = (unsigned)(i % pool->jobs);
    pool->queues[k].tasks[pos[k]++] = i;
  }
  for (unsigned k = 0; k < pool->jobs; k++) {
    pool->queues[k].tail = pos[k];
  }
  free(pos);

  pthread_mutex_lock(&pool->mu);
  pool->job_fn = fn;
  pool->job_ctx = ctx;
  pool->job_remaining = count;
  pool->parked = 0;
  pool->job_gen++;
  pthread_cond_broadcast(&pool->job_cv);
  pthread_mutex_unlock(&pool->mu);

  for (;;) {
    size_t idx = 0;
    if (!par_claim(pool, 0, &idx)) {
      break;
    }
    fn(ctx, idx);
    pthread_mutex_lock(&pool->mu);
    pool->job_remaining--;
    if (pool->job_remaining == 0) {
      pthread_cond_broadcast(&pool->done_cv);
    }
    pthread_mutex_unlock(&pool->mu);
  }

  pthread_mutex_lock(&pool->mu);
  while (pool->job_remaining > 0) {
    pthread_cond_wait(&pool->done_cv, &pool->mu);
  }
  while (pool->parked < (size_t)pool->npool) {
    pthread_cond_wait(&pool->parked_cv, &pool->mu);
  }
  pool->parked = 0;
  for (unsigned k = 0; k < pool->jobs; k++) {
    free(pool->queues[k].tasks);
    pool->queues[k].tasks = NULL;
    pool->queues[k].head = 0;
    pool->queues[k].tail = 0;
  }
  pool->job_fn = NULL;
  pool->job_ctx = NULL;
  pool->job_remaining = 0;
  pthread_mutex_unlock(&pool->mu);
  pthread_mutex_unlock(&pool->map_mu);
}
