#include "query/qe.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/* ---- node storage ---------------------------------------------------- */

typedef struct {
  uint32_t tag;
  uint64_t version;
} QeInputDep;

typedef struct {
  QeKey key;
  uint64_t hash;
} QeNodeDep;

typedef enum {
  NODE_UNCOMPUTED = 0,
  NODE_RUNNING = 1,
  NODE_DONE = 2,
  NODE_FAILED = 3
} NodeState;

typedef struct QeCtx QeCtx;

typedef struct {
  QeKey key;
  QeQueryFn fn;
  void *ud;
  NodeState state;
  QeCtx *owner; /* valid while state == NODE_RUNNING */
  uint64_t hash;
  QeNodeDep *deps;
  size_t ndeps, capdeps;
  QeInputDep *inputs;
  size_t ninputs, capinputs;
} Node;

typedef struct {
  uint32_t tag;
  uint64_t version;
} InputSlot;

/* Per-worker/per-root evaluation context. Lives on the worker's stack while
 * a root (and all its nested query bodies) is being evaluated. */
struct QeCtx {
  Qe *q;
  size_t *stack; /* body execution stack (node indices), top is "current" */
  size_t nstack, capstack;
  size_t waiting_node; /* node this context is blocked on, or QE_NO_NODE */
  int failed;          /* a cycle/dependency failed during this root */
};

typedef struct {
  Qe *q;
  uint32_t id;
} WorkerArg;

#define QE_NO_NODE ((size_t)-1)

struct Qe {
  pthread_mutex_t mu; /* protects all node/table/input/state/job metadata */
  pthread_cond_t cond;    /* node state transitions */
  pthread_cond_t job_cv;  /* worker pool job availability */
  pthread_cond_t done_cv; /* worker pool batch completion */
  pthread_mutex_t eval_mu; /* serializes qe_eval_roots batches */

  Node *nodes;
  size_t nnodes, capnodes;
  /* open-addressing map from key -> node index + 1 (0 = empty slot) */
  size_t *map;
  size_t mapcap;
  InputSlot *inputs;
  size_t ninputs, capinputs;

  _Atomic uint64_t a_hits;
  _Atomic uint64_t a_recomputed;
  _Atomic uint64_t a_early_cutoffs;
  _Atomic uint64_t a_cycle_errors;
  _Atomic uint64_t a_max_depth;
  _Atomic int a_cycle_seen;

  uint32_t nthreads;
  pthread_t *threads;
  WorkerArg *wargs;
  uint32_t npool;

  const QeRequest *job_roots;
  uint64_t *job_out;
  size_t job_n;
  size_t job_next;
  size_t job_remaining;
  uint64_t job_failures;
  int job_active;
  int shutdown;
};

/* Context of the currently executing top-level call on this OS thread. */
static _Thread_local QeCtx *g_tls_ctx;
static _Thread_local Qe *g_tls_q;

static void *xcalloc(size_t n, size_t sz) {
  void *p = calloc(n ? n : 1, sz ? sz : 1);
  if (!p) {
    abort();
  }
  return p;
}

static void *xrealloc(void *p, size_t n) {
  void *r = realloc(p, n ? n : 1);
  if (!r) {
    abort();
  }
  return r;
}

static size_t hash_key(QeKey k) {
  uint64_t m = qe_mix(k);
  return (size_t)(m ^ (m >> 32));
}

uint64_t qe_mix(uint64_t x) {
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

uint64_t qe_combine(uint64_t a, uint64_t b) {
  return qe_mix(a ^ (qe_mix(b) + 0x9e3779b97f4a7c15ULL));
}

/* ---- worker context helpers ----------------------------------------- */

static void ctx_init(QeCtx *ctx, Qe *q) {
  memset(ctx, 0, sizeof(*ctx));
  ctx->q = q;
  ctx->waiting_node = QE_NO_NODE;
}

static void ctx_destroy(QeCtx *ctx) {
  free(ctx->stack);
  ctx->stack = NULL;
  ctx->nstack = 0;
  ctx->capstack = 0;
}

static void ctx_push(QeCtx *ctx, size_t idx) {
  if (ctx->nstack == ctx->capstack) {
    ctx->capstack = ctx->capstack ? ctx->capstack * 2 : 16;
    ctx->stack = xrealloc(ctx->stack, ctx->capstack * sizeof(size_t));
  }
  ctx->stack[ctx->nstack++] = idx;
}

static void ctx_pop(QeCtx *ctx) {
  if (ctx->nstack > 0) {
    ctx->nstack--;
  }
}

/* ---- input version tracking (caller holds q->mu) --------------------- */

static uint64_t input_version_locked(const Qe *q, uint32_t tag) {
  for (size_t i = 0; i < q->ninputs; i++) {
    if (q->inputs[i].tag == tag) {
      return q->inputs[i].version;
    }
  }
  return 0;
}

static void map_grow_locked(Qe *q) {
  size_t ncap = q->mapcap * 2;
  size_t *nmap = xcalloc(ncap, sizeof(size_t));
  size_t mask = ncap - 1;
  for (size_t i = 0; i < q->nnodes; i++) {
    size_t h = hash_key(q->nodes[i].key) & mask;
    while (nmap[h] != 0) {
      h = (h + 1) & mask;
    }
    nmap[h] = i + 1;
  }
  free(q->map);
  q->map = nmap;
  q->mapcap = ncap;
}

static size_t find_node_locked(const Qe *q, QeKey key) {
  size_t mask = q->mapcap - 1;
  size_t h = hash_key(key) & mask;
  while (q->map[h] != 0) {
    size_t idx = q->map[h] - 1;
    if (q->nodes[idx].key == key) {
      return idx;
    }
    h = (h + 1) & mask;
  }
  return QE_NO_NODE;
}

/* Caller holds q->mu. May reallocate q->nodes; callers use indices. */
static size_t intern_node_locked(Qe *q, QeKey key, QeQueryFn fn, void *ud) {
  size_t idx = find_node_locked(q, key);
  if (idx != QE_NO_NODE) {
    return idx;
  }
  if (q->nnodes == q->capnodes) {
    q->capnodes *= 2;
    q->nodes = xrealloc(q->nodes, q->capnodes * sizeof(Node));
    memset(q->nodes + q->nnodes, 0,
           (q->capnodes - q->nnodes) * sizeof(Node));
  }
  if ((q->nnodes + 1) * 4 >= q->mapcap * 3) {
    map_grow_locked(q);
  }
  idx = q->nnodes++;
  memset(&q->nodes[idx], 0, sizeof(Node));
  q->nodes[idx].key = key;
  q->nodes[idx].fn = fn;
  q->nodes[idx].ud = ud;
  q->nodes[idx].state = NODE_UNCOMPUTED;

  size_t mask = q->mapcap - 1;
  size_t h = hash_key(key) & mask;
  while (q->map[h] != 0) {
    h = (h + 1) & mask;
  }
  q->map[h] = idx + 1;
  return idx;
}

/* ---- dependency recording (caller holds q->mu) ----------------------- */

static void record_dep_locked(Qe *q, size_t parent_idx, QeKey key,
                              uint64_t hash) {
  Node *parent = &q->nodes[parent_idx];
  for (size_t i = 0; i < parent->ndeps; i++) {
    if (parent->deps[i].key == key) {
      parent->deps[i].hash = hash;
      return;
    }
  }
  if (parent->ndeps == parent->capdeps) {
    parent->capdeps = parent->capdeps ? parent->capdeps * 2 : 8;
    parent->deps = xrealloc(parent->deps, parent->capdeps * sizeof(QeNodeDep));
    parent = &q->nodes[parent_idx];
  }
  parent->deps[parent->ndeps].key = key;
  parent->deps[parent->ndeps].hash = hash;
  parent->ndeps++;
}

static void record_input_locked(Qe *q, size_t node_idx, uint32_t tag,
                                uint64_t ver) {
  Node *node = &q->nodes[node_idx];
  for (size_t i = 0; i < node->ninputs; i++) {
    if (node->inputs[i].tag == tag) {
      node->inputs[i].version = ver;
      return;
    }
  }
  if (node->ninputs == node->capinputs) {
    node->capinputs = node->capinputs ? node->capinputs * 2 : 4;
    node->inputs =
        xrealloc(node->inputs, node->capinputs * sizeof(QeInputDep));
    node = &q->nodes[node_idx];
  }
  node->inputs[node->ninputs].tag = tag;
  node->inputs[node->ninputs].version = ver;
  node->ninputs++;
}

/* ---- evaluation ------------------------------------------------------ */

static uint64_t eval_node(Qe *q, QeCtx *ctx, size_t idx, int *ok);

/* If `self` would wait on a node owned by `owner`, follow the wait-for
 * chain starting at owner. Returning 1 means owner (transitively) waits on
 * something owned by self, so blocking would deadlock. Caller holds q->mu. */
static int would_deadlock_locked(Qe *q, QeCtx *self, QeCtx *owner) {
  QeCtx *c = owner;
  size_t hops = 0;
  size_t limit = q->nnodes + 2;
  while (c != NULL && hops++ < limit) {
    if (c == self) {
      return 1;
    }
    if (c->waiting_node == QE_NO_NODE) {
      return 0;
    }
    Node *n = &q->nodes[c->waiting_node];
    if (n->state != NODE_RUNNING || n->owner == NULL) {
      return 0;
    }
    c = n->owner;
  }
  return 0;
}

/* Validate a DONE node after it has been marked RUNNING by its current
 * owner (ctx). Checks recorded input versions and recursively evaluates
 * dependencies, comparing each dependency's current hash with the recorded
 * hash. Caller does not hold q->mu. */
static int validate_node(Qe *q, QeCtx *ctx, size_t idx) {
  pthread_mutex_lock(&q->mu);
  Node *n = &q->nodes[idx];
  size_t nin = n->ninputs;
  for (size_t i = 0; i < nin; i++) {
    uint32_t tag = n->inputs[i].tag;
    uint64_t ver = n->inputs[i].version;
    if (input_version_locked(q, tag) != ver) {
      pthread_mutex_unlock(&q->mu);
      return 0;
    }
  }
  size_t ndeps = n->ndeps;
  pthread_mutex_unlock(&q->mu);

  for (size_t i = 0; i < ndeps; i++) {
    QeKey dkey;
    uint64_t dhash;
    pthread_mutex_lock(&q->mu);
    /* Our node remains RUNNING owned by us, so its dependency list is
     * stable; re-fetch Node because q->nodes may have moved while unlocked. */
    Node *nn = &q->nodes[idx];
    dkey = nn->deps[i].key;
    dhash = nn->deps[i].hash;
    size_t didx = find_node_locked(q, dkey);
    pthread_mutex_unlock(&q->mu);
    if (didx == QE_NO_NODE) {
      return 0;
    }
    int dok = 1;
    uint64_t cur = eval_node(q, ctx, didx, &dok);
    if (!dok || cur != dhash) {
      return 0;
    }
  }
  return 1;
}

/* Execute the query body for node `idx`. On entry q->mu is held and the
 * node is RUNNING owned by ctx. On return q->mu is released, the node is
 * DONE or FAILED, *ok is set, and the result hash is returned. */
static uint64_t compute_body(Qe *q, QeCtx *ctx, size_t idx, int had_old,
                             uint64_t old_hash, int *ok) {
  Node *n = &q->nodes[idx];
  n->ndeps = 0;
  n->ninputs = 0;
  QeQueryFn fn = n->fn;
  void *ud = n->ud;

  ctx_push(ctx, idx);
  size_t depth = ctx->nstack;
  atomic_fetch_add_explicit(&q->a_recomputed, 1, memory_order_relaxed);
  uint64_t md = atomic_load_explicit(&q->a_max_depth, memory_order_relaxed);
  if ((uint64_t)depth > md) {
    atomic_store_explicit(&q->a_max_depth, (uint64_t)depth,
                          memory_order_relaxed);
  }
  pthread_mutex_unlock(&q->mu);

  uint64_t hash = fn(q, ud);

  ctx_pop(ctx);
  pthread_mutex_lock(&q->mu);
  n = &q->nodes[idx];
  if (ctx->failed) {
    /* Never publish a failed/cycled result. */
    n->state = NODE_FAILED;
    n->owner = NULL;
    n->ndeps = 0;
    n->ninputs = 0;
    pthread_cond_broadcast(&q->cond);
    pthread_mutex_unlock(&q->mu);
    *ok = 0;
    return 0;
  }
  n->state = NODE_DONE;
  n->owner = NULL;
  n->hash = hash;
  if (had_old && old_hash == hash) {
    atomic_fetch_add_explicit(&q->a_early_cutoffs, 1, memory_order_relaxed);
  }
  pthread_cond_broadcast(&q->cond);
  pthread_mutex_unlock(&q->mu);
  *ok = 1;
  return hash;
}

static uint64_t eval_node(Qe *q, QeCtx *ctx, size_t idx, int *ok) {
  pthread_mutex_lock(&q->mu);
  int waited = 0;
  for (;;) {
    Node *n = &q->nodes[idx];
    NodeState st = n->state;

    if (st == NODE_RUNNING) {
      if (n->owner == ctx) {
        /* Same worker re-entering an active node: cycle. */
        atomic_fetch_add_explicit(&q->a_cycle_errors, 1, memory_order_relaxed);
        atomic_store_explicit(&q->a_cycle_seen, 1, memory_order_relaxed);
        ctx->failed = 1;
        pthread_mutex_unlock(&q->mu);
        *ok = 0;
        return 0;
      }
      if (would_deadlock_locked(q, ctx, n->owner)) {
        /* Cross-thread wait-for cycle: fail this waiter, never block. */
        atomic_fetch_add_explicit(&q->a_cycle_errors, 1, memory_order_relaxed);
        atomic_store_explicit(&q->a_cycle_seen, 1, memory_order_relaxed);
        ctx->failed = 1;
        pthread_mutex_unlock(&q->mu);
        *ok = 0;
        return 0;
      }
      ctx->waiting_node = idx;
      waited = 1;
      pthread_cond_wait(&q->cond, &q->mu);
      ctx->waiting_node = QE_NO_NODE;
      continue;
    }

    if (st == NODE_DONE) {
      /* Claim this node for validation so concurrent workers wait instead of
       * duplicating validation/recomputation. */
      uint64_t old_hash = n->hash;
      n->state = NODE_RUNNING;
      n->owner = ctx;
      pthread_mutex_unlock(&q->mu);

      int valid = validate_node(q, ctx, idx);

      pthread_mutex_lock(&q->mu);
      if (valid) {
        n = &q->nodes[idx];
        n->state = NODE_DONE;
        n->owner = NULL;
        atomic_fetch_add_explicit(&q->a_hits, 1, memory_order_relaxed);
        pthread_cond_broadcast(&q->cond);
        uint64_t h = n->hash;
        pthread_mutex_unlock(&q->mu);
        *ok = 1;
        return h;
      }
      /* Invalid (or a dependency failed): recompute, preserving old_hash for
       * early-cutoff accounting. Node stays RUNNING owned by ctx. */
      return compute_body(q, ctx, idx, 1, old_hash, ok);
    }

    if (st == NODE_FAILED && waited) {
      /* The computation we waited on failed/unpublished. Propagate. */
      ctx->failed = 1;
      pthread_mutex_unlock(&q->mu);
      *ok = 0;
      return 0;
    }

    /* NODE_UNCOMPUTED, or NODE_FAILED seen without waiting: recompute. */
    n->state = NODE_RUNNING;
    n->owner = ctx;
    n->ndeps = 0;
    n->ninputs = 0;
    return compute_body(q, ctx, idx, 0, 0, ok);
  }
}

/* ---- engine setup / teardown ---------------------------------------- */

/* Evaluate one root request with a fresh context and TLS binding. */
static uint64_t eval_root_ctx(Qe *q, QeCtx *ctx, const QeRequest *req,
                              int *ok_out) {
  if (!req || !req->fn) {
    *ok_out = 0;
    return 0;
  }
  QeCtx *prev_ctx = g_tls_ctx;
  Qe *prev_q = g_tls_q;
  g_tls_ctx = ctx;
  g_tls_q = q;

  pthread_mutex_lock(&q->mu);
  size_t idx = intern_node_locked(q, req->key, req->fn, req->ud);
  pthread_mutex_unlock(&q->mu);

  int ok = 1;
  uint64_t h = eval_node(q, ctx, idx, &ok);

  g_tls_ctx = prev_ctx;
  g_tls_q = prev_q;
  if (ok) {
    *ok_out = 1;
    return h;
  }
  *ok_out = 0;
  return 0;
}

static void *worker_main(void *arg) {
  WorkerArg *wa = (WorkerArg *)arg;
  Qe *q = wa->q;

  pthread_mutex_lock(&q->mu);
  for (;;) {
    while (!q->shutdown &&
           (!q->job_active || q->job_next >= q->job_n)) {
      pthread_cond_wait(&q->job_cv, &q->mu);
    }
    if (q->shutdown) {
      break;
    }
    if (!q->job_active || q->job_next >= q->job_n) {
      continue;
    }
    size_t i = q->job_next++;
    QeRequest req = q->job_roots[i];
    uint64_t *out = q->job_out;
    pthread_mutex_unlock(&q->mu);

    QeCtx ctx;
    ctx_init(&ctx, q);
    int ok = 1;
    uint64_t h = eval_root_ctx(q, &ctx, &req, &ok);
    ctx_destroy(&ctx);

    pthread_mutex_lock(&q->mu);
    if (out) {
      out[i] = ok ? h : 0;
    }
    if (!ok) {
      q->job_failures++;
    }
    q->job_remaining--;
    if (q->job_remaining == 0) {
      pthread_cond_broadcast(&q->done_cv);
    }
  }
  pthread_mutex_unlock(&q->mu);
  return NULL;
}

Qe *qe_new(void) { return qe_new_threads(1); }

Qe *qe_new_threads(uint32_t nthreads) {
  if (nthreads == 0) {
    nthreads = 1;
  }
  Qe *q = xcalloc(1, sizeof(Qe));
  pthread_mutex_init(&q->mu, NULL);
  pthread_cond_init(&q->cond, NULL);
  pthread_cond_init(&q->job_cv, NULL);
  pthread_cond_init(&q->done_cv, NULL);
  pthread_mutex_init(&q->eval_mu, NULL);

  q->nthreads = nthreads;
  q->mapcap = 1024;
  q->map = xcalloc(q->mapcap, sizeof(size_t));
  q->capnodes = 64;
  q->nodes = xcalloc(q->capnodes, sizeof(Node));

  if (nthreads > 1) {
    q->npool = nthreads - 1;
    q->threads = xcalloc(q->npool, sizeof(pthread_t));
    q->wargs = xcalloc(q->npool, sizeof(WorkerArg));
    for (uint32_t i = 0; i < q->npool; i++) {
      q->wargs[i].q = q;
      q->wargs[i].id = i + 1;
      int rc = pthread_create(&q->threads[i], NULL, worker_main, &q->wargs[i]);
      if (rc != 0) {
        abort();
      }
    }
  }
  return q;
}

void qe_free(Qe *q) {
  if (!q) {
    return;
  }
  pthread_mutex_lock(&q->mu);
  q->shutdown = 1;
  pthread_cond_broadcast(&q->job_cv);
  pthread_mutex_unlock(&q->mu);
  for (uint32_t i = 0; i < q->npool; i++) {
    pthread_join(q->threads[i], NULL);
  }
  free(q->threads);
  free(q->wargs);

  for (size_t i = 0; i < q->nnodes; i++) {
    free(q->nodes[i].deps);
    free(q->nodes[i].inputs);
  }
  free(q->nodes);
  free(q->map);
  free(q->inputs);
  pthread_cond_destroy(&q->cond);
  pthread_cond_destroy(&q->job_cv);
  pthread_cond_destroy(&q->done_cv);
  pthread_mutex_destroy(&q->eval_mu);
  pthread_mutex_destroy(&q->mu);
  free(q);
}

uint32_t qe_threads(const Qe *q) { return q ? q->nthreads : 0; }

void qe_stats_reset(Qe *q) {
  pthread_mutex_lock(&q->mu);
  atomic_store_explicit(&q->a_hits, 0, memory_order_relaxed);
  atomic_store_explicit(&q->a_recomputed, 0, memory_order_relaxed);
  atomic_store_explicit(&q->a_early_cutoffs, 0, memory_order_relaxed);
  atomic_store_explicit(&q->a_cycle_errors, 0, memory_order_relaxed);
  atomic_store_explicit(&q->a_max_depth, 0, memory_order_relaxed);
  pthread_mutex_unlock(&q->mu);
}

/* Load atomics through const pointers without dropping const in a C cast
 * (keeps -Wcast-qual clean; the object itself is not actually const). */
static uint64_t load_u64(const _Atomic uint64_t *p) {
  _Atomic uint64_t *mp = (_Atomic uint64_t *)(uintptr_t)p;
  return (uint64_t)atomic_load_explicit(mp, memory_order_relaxed);
}

static int load_int(const _Atomic int *p) {
  _Atomic int *mp = (_Atomic int *)(uintptr_t)p;
  return atomic_load_explicit(mp, memory_order_relaxed);
}

QeStats qe_stats(const Qe *q) {
  QeStats s;
  s.hits = load_u64(&q->a_hits);
  s.recomputed = load_u64(&q->a_recomputed);
  s.early_cutoffs = load_u64(&q->a_early_cutoffs);
  s.cycle_errors = load_u64(&q->a_cycle_errors);
  s.max_depth = load_u64(&q->a_max_depth);
  return s;
}

int qe_cycle_hit(const Qe *q) { return load_int(&q->a_cycle_seen); }

/* ---- public evaluation API ------------------------------------------ */

uint64_t qe_get(Qe *q, QeKey key, QeQueryFn fn, void *ud) {
  int nested = (g_tls_q == q && g_tls_ctx != NULL);
  if (nested) {
    QeRequest req = {.key = key, .fn = fn, .ud = ud};
    int ok = 1;
    uint64_t h = eval_root_ctx(q, g_tls_ctx, &req, &ok);
    return ok ? h : 0;
  }

  pthread_mutex_lock(&q->mu);
  atomic_store_explicit(&q->a_cycle_seen, 0, memory_order_relaxed);
  pthread_mutex_unlock(&q->mu);

  QeCtx ctx;
  ctx_init(&ctx, q);
  QeRequest req = {.key = key, .fn = fn, .ud = ud};
  int ok = 1;
  uint64_t h = eval_root_ctx(q, &ctx, &req, &ok);
  ctx_destroy(&ctx);
  return ok ? h : 0;
}

uint64_t qe_eval_roots(Qe *q, const QeRequest *roots, size_t n,
                       uint64_t *out_hashes) {
  if (!q || !roots || n == 0) {
    return 0;
  }
  if (q->nthreads <= 1 || n == 1) {
    pthread_mutex_lock(&q->mu);
    atomic_store_explicit(&q->a_cycle_seen, 0, memory_order_relaxed);
    pthread_mutex_unlock(&q->mu);
    uint64_t failures = 0;
    for (size_t i = 0; i < n; i++) {
      QeCtx ctx;
      ctx_init(&ctx, q);
      int ok = 1;
      uint64_t h = eval_root_ctx(q, &ctx, &roots[i], &ok);
      ctx_destroy(&ctx);
      if (!ok) {
        failures++;
        if (out_hashes) {
          out_hashes[i] = 0;
        }
      } else if (out_hashes) {
        out_hashes[i] = h;
      }
    }
    return failures;
  }

  pthread_mutex_lock(&q->eval_mu);
  pthread_mutex_lock(&q->mu);
  atomic_store_explicit(&q->a_cycle_seen, 0, memory_order_relaxed);
  q->job_roots = roots;
  q->job_out = out_hashes;
  q->job_n = n;
  q->job_next = 0;
  q->job_remaining = n;
  q->job_failures = 0;
  q->job_active = 1;
  pthread_cond_broadcast(&q->job_cv);

  for (;;) {
    while (q->job_next >= q->job_n && q->job_remaining > 0) {
      pthread_cond_wait(&q->done_cv, &q->mu);
    }
    if (q->job_next >= q->job_n && q->job_remaining == 0) {
      break;
    }
    if (q->job_next < q->job_n) {
      size_t i = q->job_next++;
      QeRequest req = q->job_roots[i];
      pthread_mutex_unlock(&q->mu);

      QeCtx ctx;
      ctx_init(&ctx, q);
      int ok = 1;
      uint64_t h = eval_root_ctx(q, &ctx, &req, &ok);
      ctx_destroy(&ctx);

      pthread_mutex_lock(&q->mu);
      if (out_hashes) {
        q->job_out[i] = ok ? h : 0;
      }
      if (!ok) {
        q->job_failures++;
      }
      q->job_remaining--;
      if (q->job_remaining == 0) {
        pthread_cond_broadcast(&q->done_cv);
      }
    }
  }

  uint64_t failures = q->job_failures;
  q->job_active = 0;
  q->job_roots = NULL;
  q->job_out = NULL;
  q->job_n = 0;
  q->job_next = 0;
  q->job_failures = 0;
  pthread_mutex_unlock(&q->mu);
  pthread_mutex_unlock(&q->eval_mu);
  return failures;
}

uint64_t qe_dep(Qe *q, QeKey key, QeQueryFn fn, void *ud) {
  QeCtx *ctx = (g_tls_q == q) ? g_tls_ctx : NULL;
  if (!ctx) {
    return qe_get(q, key, fn, ud);
  }
  pthread_mutex_lock(&q->mu);
  size_t idx = intern_node_locked(q, key, fn, ud);
  pthread_mutex_unlock(&q->mu);

  int ok = 1;
  uint64_t h = eval_node(q, ctx, idx, &ok);
  if (ok && ctx->nstack > 0) {
    size_t parent = ctx->stack[ctx->nstack - 1];
    pthread_mutex_lock(&q->mu);
    record_dep_locked(q, parent, key, h);
    pthread_mutex_unlock(&q->mu);
  }
  if (!ok) {
    ctx->failed = 1;
  }
  return ok ? h : 0;
}

uint64_t qe_input(Qe *q, uint32_t tag) {
  QeCtx *ctx = (g_tls_q == q) ? g_tls_ctx : NULL;
  pthread_mutex_lock(&q->mu);
  uint64_t ver = input_version_locked(q, tag);
  if (ctx && ctx->nstack > 0) {
    size_t node_idx = ctx->stack[ctx->nstack - 1];
    record_input_locked(q, node_idx, tag, ver);
  }
  pthread_mutex_unlock(&q->mu);
  return ver;
}

void qe_set_input(Qe *q, uint32_t tag, uint64_t version) {
  pthread_mutex_lock(&q->mu);
  for (size_t i = 0; i < q->ninputs; i++) {
    if (q->inputs[i].tag == tag) {
      q->inputs[i].version = version;
      pthread_mutex_unlock(&q->mu);
      return;
    }
  }
  if (q->ninputs == q->capinputs) {
    q->capinputs = q->capinputs ? q->capinputs * 2 : 16;
    q->inputs = xrealloc(q->inputs, q->capinputs * sizeof(InputSlot));
  }
  q->inputs[q->ninputs].tag = tag;
  q->inputs[q->ninputs].version = version;
  q->ninputs++;
  pthread_mutex_unlock(&q->mu);
}
