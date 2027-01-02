#include "query/qe.h"

#include "store/sha256.h"
#include "store/store.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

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
  uint32_t kind;    /* persisted query classification */
  uint64_t version; /* persisted query implementation/schema version */
  int invalidated;  /* DONE result must be recomputed on next evaluation */
  NodeState state;
  QeCtx *owner; /* valid while state == NODE_RUNNING */
  uint64_t hash;
  QeNodeDep *deps;
  size_t ndeps, capdeps;
  QeInputDep *inputs;
  size_t ninputs, capinputs;
  _Atomic uint64_t cancel_epoch; /* evaluation epoch that cancelled this key */
  int failed_cancelled;          /* last NODE_FAILED transition was cancellation */
} Node;

typedef struct {
  uint32_t tag;
  uint64_t version;
} InputSlot;

typedef struct {
  QeKey key;
  uint64_t epoch;
} CancelKey;

/* Per-worker/per-root evaluation context. Lives on the worker's stack while
 * a root (and all its nested query bodies) is being evaluated. */
struct QeCtx {
  Qe *q;
  size_t *stack; /* body execution stack (node indices), top is "current" */
  size_t nstack, capstack;
  size_t waiting_node; /* node this context is blocked on, or QE_NO_NODE */
  int failed;          /* a cycle/dependency failed during this root */
  int cancelled;       /* failure was cooperative cancellation */
  uint32_t worker_id;
  uint32_t help_depth;
  uint64_t eval_epoch;        /* top-level evaluation epoch */
  uint64_t base_cancel_epoch; /* global cancel epoch at evaluation start */
  uint64_t job_epoch;         /* non-zero while evaluating a pool task */
};

typedef struct {
  Qe *q;
  uint32_t id;
} WorkerArg;

#define QE_NO_NODE ((size_t)-1)
#define QE_NO_TASK ((size_t)-1)
#define QE_RANK_NONE UINT64_MAX
#define QE_MAX_HELP_DEPTH 8u

/* Per-worker work queue used by the work-stealing scheduler. Tasks are
 * ranks into job_order, sorted by (priority, request index); head is the
 * most urgent remaining task. `front` mirrors the rank at `head` for
 * lock-free global minimum selection (monotonically increasing). */
typedef struct {
  pthread_mutex_t mu;
  size_t *tasks;
  size_t n;
  size_t head;
  _Atomic uint64_t front;
} WorkQueue;

typedef struct {
  size_t root;
  uint32_t priority;
} JobItem;

struct Qe {
  pthread_mutex_t mu;      /* protects node/input/metrics/job metadata */
  pthread_cond_t cond;     /* node state transitions */
  pthread_cond_t job_cv;   /* worker pool job availability */
  pthread_cond_t done_cv;  /* worker pool batch completion */
  pthread_mutex_t eval_mu; /* serializes qe_eval_roots batches */

  Node *nodes;
  size_t nnodes, capnodes;
  /* open-addressing map from key -> node index + 1 (0 = empty slot) */
  size_t *map;
  size_t mapcap;
  InputSlot *inputs;
  size_t ninputs, capinputs;
  CancelKey *cancel_keys;
  size_t n_cancel_keys, cap_cancel_keys;

  _Atomic uint64_t a_hits;
  _Atomic uint64_t a_recomputed;
  _Atomic uint64_t a_early_cutoffs;
  _Atomic uint64_t a_cycle_errors;
  _Atomic uint64_t a_max_depth;
  _Atomic uint64_t a_cancelled;
  _Atomic uint64_t a_steals;
  _Atomic uint64_t a_help_waits;
  _Atomic uint64_t a_help_tasks;
  _Atomic int a_cycle_seen;
  _Atomic int a_cancel_seen;
  _Atomic uint64_t a_cancel_epoch;
  uint64_t next_eval_epoch;        /* protected by mu */
  _Atomic uint64_t a_active_epoch; /* latest top-level evaluation epoch */
  _Atomic int a_job_active;
  _Atomic uint64_t a_job_epoch;

  uint32_t nthreads;
  pthread_t *threads;
  WorkerArg *wargs;
  uint32_t npool;

  /* Active qe_eval_roots batch state, guarded by mu + eval_mu. */
  const QeRequest *job_roots;
  uint64_t *job_out;
  size_t *job_order; /* rank -> root request index */
  WorkQueue *job_queues;
  uint32_t job_nqueues;
  size_t job_n;
  size_t job_remaining;
  uint64_t job_failures;
  uint64_t job_cancelled;
  uint64_t job_gen;
  uint64_t job_epoch;
  uint64_t job_base_epoch;
  int job_active;
  int job_finishing;
  uint32_t claim_refs;
  int shutdown;

  /* Persistent query-node graph binding (attached store is borrowed). */
  Store *p_store;
  char *p_ns;
  char *p_ns_hash; /* 64 hex chars */
  char *p_index_path;
  char *p_lock_path;
  uint64_t p_ns_id;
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

static void ctx_init(QeCtx *ctx, Qe *q, uint32_t worker_id, uint64_t epoch,
                     uint64_t base_cancel_epoch, uint64_t job_epoch,
                     uint32_t help_depth) {
  memset(ctx, 0, sizeof(*ctx));
  ctx->q = q;
  ctx->waiting_node = QE_NO_NODE;
  ctx->worker_id = worker_id;
  ctx->help_depth = help_depth;
  ctx->eval_epoch = epoch;
  ctx->base_cancel_epoch = base_cancel_epoch;
  ctx->job_epoch = job_epoch;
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
static size_t intern_node_locked(Qe *q, QeKey key, QeQueryFn fn, void *ud,
                                 uint32_t kind, uint64_t version) {
  size_t idx = find_node_locked(q, key);
  if (idx != QE_NO_NODE) {
    Node *existing = &q->nodes[idx];
    if (fn != NULL) {
      existing->fn = fn;
      existing->ud = ud;
    }
    if (existing->kind != kind || existing->version != version) {
      existing->kind = kind;
      existing->version = version;
      if (existing->state == NODE_DONE) {
        existing->invalidated = 1;
      }
    }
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
  q->nodes[idx].kind = kind;
  q->nodes[idx].version = version;
  q->nodes[idx].state = NODE_UNCOMPUTED;
  atomic_init(&q->nodes[idx].cancel_epoch, 0);
  /* Apply a cancellation requested before this key was interned. */
  for (size_t i = 0; i < q->n_cancel_keys; i++) {
    if (q->cancel_keys[i].key == key) {
      atomic_store_explicit(&q->nodes[idx].cancel_epoch,
                            q->cancel_keys[i].epoch, memory_order_relaxed);
    }
  }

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
static uint64_t eval_root_ctx(Qe *q, QeCtx *ctx, const QeRequest *req,
                              int *ok_out);
static int try_help_task(Qe *q, QeCtx *parent);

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
  if (fn == NULL) {
    n->state = NODE_FAILED;
    n->owner = NULL;
    n->ndeps = 0;
    n->ninputs = 0;
    n->failed_cancelled = 0;
    n->invalidated = 0;
    pthread_cond_broadcast(&q->cond);
    pthread_mutex_unlock(&q->mu);
    *ok = 0;
    return 0;
  }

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
  int cancel_now =
      atomic_load_explicit(&q->a_cancel_epoch, memory_order_acquire) !=
          ctx->base_cancel_epoch ||
      atomic_load_explicit(&n->cancel_epoch, memory_order_relaxed) ==
          ctx->eval_epoch;
  if (cancel_now) {
    ctx->cancelled = 1;
    ctx->failed = 1;
  }
  if (ctx->failed) {
    /* Never publish a failed/cancelled result. */
    n->state = NODE_FAILED;
    n->owner = NULL;
    n->ndeps = 0;
    n->ninputs = 0;
    n->failed_cancelled = ctx->cancelled;
    n->invalidated = 0;
    pthread_cond_broadcast(&q->cond);
    pthread_mutex_unlock(&q->mu);
    *ok = 0;
    return 0;
  }
  n->state = NODE_DONE;
  n->owner = NULL;
  n->failed_cancelled = 0;
  n->invalidated = 0;
  n->hash = hash;
  if (had_old && old_hash == hash) {
    atomic_fetch_add_explicit(&q->a_early_cutoffs, 1, memory_order_relaxed);
  }
  pthread_cond_broadcast(&q->cond);
  pthread_mutex_unlock(&q->mu);
  *ok = 1;
  return hash;
}

static void note_cycle(Qe *q, QeCtx *ctx) {
  atomic_fetch_add_explicit(&q->a_cycle_errors, 1, memory_order_relaxed);
  atomic_store_explicit(&q->a_cycle_seen, 1, memory_order_relaxed);
  ctx->failed = 1;
}

static uint64_t eval_node(Qe *q, QeCtx *ctx, size_t idx, int *ok) {
  pthread_mutex_lock(&q->mu);
  int waited = 0;
  for (;;) {
    if (atomic_load_explicit(&q->a_cancel_epoch, memory_order_acquire) !=
        ctx->base_cancel_epoch) {
      ctx->failed = 1;
      ctx->cancelled = 1;
      pthread_mutex_unlock(&q->mu);
      *ok = 0;
      return 0;
    }
    Node *n = &q->nodes[idx];
    if (atomic_load_explicit(&n->cancel_epoch, memory_order_relaxed) ==
        ctx->eval_epoch) {
      ctx->failed = 1;
      ctx->cancelled = 1;
      pthread_mutex_unlock(&q->mu);
      *ok = 0;
      return 0;
    }
    NodeState st = n->state;

    if (st == NODE_RUNNING) {
      if (n->owner == ctx) {
        /* Same worker re-entering an active node: cycle. */
        note_cycle(q, ctx);
        pthread_mutex_unlock(&q->mu);
        *ok = 0;
        return 0;
      }
      if (would_deadlock_locked(q, ctx, n->owner)) {
        /* Cross-thread wait-for cycle: fail this waiter, never block. */
        note_cycle(q, ctx);
        pthread_mutex_unlock(&q->mu);
        *ok = 0;
        return 0;
      }
      ctx->waiting_node = idx;
      int can_help = ctx->job_epoch != 0 && ctx->help_depth < QE_MAX_HELP_DEPTH &&
                     atomic_load_explicit(&q->a_job_active,
                                          memory_order_acquire) &&
                     atomic_load_explicit(&q->a_job_epoch,
                                          memory_order_acquire) ==
                         ctx->job_epoch;
      if (can_help) {
        pthread_mutex_unlock(&q->mu);
        int helped = try_help_task(q, ctx);
        pthread_mutex_lock(&q->mu);
        ctx->waiting_node = QE_NO_NODE;
        if (helped) {
          continue;
        }
        /* No stealable task: re-check state/cancellation before sleeping. */
        if (atomic_load_explicit(&q->a_cancel_epoch, memory_order_acquire) !=
            ctx->base_cancel_epoch) {
          continue;
        }
        n = &q->nodes[idx];
        if (n->state != NODE_RUNNING || n->owner == ctx) {
          continue;
        }
        ctx->waiting_node = idx;
      }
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
      int forced_invalid = n->invalidated;
      pthread_mutex_unlock(&q->mu);

      int valid = forced_invalid ? 0 : validate_node(q, ctx, idx);

      pthread_mutex_lock(&q->mu);
      if (atomic_load_explicit(&q->a_cancel_epoch, memory_order_acquire) !=
              ctx->base_cancel_epoch ||
          atomic_load_explicit(&q->nodes[idx].cancel_epoch,
                               memory_order_relaxed) == ctx->eval_epoch) {
        n = &q->nodes[idx];
        n->state = NODE_FAILED;
        n->owner = NULL;
        n->ndeps = 0;
        n->ninputs = 0;
        n->failed_cancelled = 1;
        ctx->failed = 1;
        ctx->cancelled = 1;
        pthread_cond_broadcast(&q->cond);
        pthread_mutex_unlock(&q->mu);
        *ok = 0;
        return 0;
      }
      if (valid) {
        n = &q->nodes[idx];
        n->state = NODE_DONE;
        n->owner = NULL;
        n->invalidated = 0;
        atomic_fetch_add_explicit(&q->a_hits, 1, memory_order_relaxed);
        pthread_cond_broadcast(&q->cond);
        uint64_t h = n->hash;
        pthread_mutex_unlock(&q->mu);
        *ok = 1;
        return h;
      }
      /* Invalid (or a dependency failed): recompute, preserving old_hash for
       * early-cutoff accounting. Node stays RUNNING owned by ctx. A loaded
       * dependency with no body attached yet cannot recompute itself; mark it
       * uncomputed so the dependent body supplies its function via qe_dep. */
      if (q->nodes[idx].fn == NULL) {
        n = &q->nodes[idx];
        n->state = NODE_DONE;
        n->owner = NULL;
        n->invalidated = 1;
        pthread_cond_broadcast(&q->cond);
        pthread_mutex_unlock(&q->mu);
        *ok = 0;
        return 0;
      }
      return compute_body(q, ctx, idx, 1, old_hash, ok);
    }

    if (st == NODE_FAILED && waited) {
      /* The computation we waited on failed/unpublished. Propagate. */
      if (n->failed_cancelled) {
        ctx->cancelled = 1;
      }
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

/* ---- work-stealing task scheduler ----------------------------------- */

static void job_clear_locked(Qe *q) {
  if (q->job_queues != NULL) {
    for (uint32_t i = 0; i < q->job_nqueues; i++) {
      pthread_mutex_destroy(&q->job_queues[i].mu);
      free(q->job_queues[i].tasks);
    }
    free(q->job_queues);
    q->job_queues = NULL;
  }
  q->job_nqueues = 0;
  free(q->job_order);
  q->job_order = NULL;
  q->job_roots = NULL;
  q->job_out = NULL;
  q->job_n = 0;
  q->job_remaining = 0;
  q->job_failures = 0;
  q->job_cancelled = 0;
}

/* Claim the globally most urgent task (smallest (priority,index) rank),
 * preferring nothing local: every worker/help waits on the global minimum,
 * so task claim order is deterministic while queues are still stolen across
 * workers. Returns QE_NO_TASK when all queues are empty. */
static size_t claim_task(Qe *q, uint32_t self, int *stolen) {
  for (;;) {
    uint32_t best_v = UINT32_MAX;
    uint64_t best_rank = QE_RANK_NONE;
    for (uint32_t v = 0; v < q->job_nqueues; v++) {
      uint64_t r = atomic_load_explicit(&q->job_queues[v].front,
                                        memory_order_seq_cst);
      if (r < best_rank) {
        best_rank = r;
        best_v = v;
      }
    }
    if (best_v == UINT32_MAX) {
      return QE_NO_TASK;
    }
    WorkQueue *wq = &q->job_queues[best_v];
    pthread_mutex_lock(&wq->mu);
    uint64_t actual = QE_RANK_NONE;
    if (wq->head < wq->n) {
      actual = (uint64_t)wq->tasks[wq->head];
    }
    if (actual == QE_RANK_NONE) {
      pthread_mutex_unlock(&wq->mu);
      continue;
    }
    int has_better = 0;
    for (uint32_t v = 0; v < q->job_nqueues; v++) {
      uint64_t r = atomic_load_explicit(&q->job_queues[v].front,
                                        memory_order_seq_cst);
      if (r < actual) {
        has_better = 1;
        break;
      }
    }
    if (has_better) {
      pthread_mutex_unlock(&wq->mu);
      continue;
    }
    wq->head++;
    uint64_t next = wq->head < wq->n ? (uint64_t)wq->tasks[wq->head]
                                     : QE_RANK_NONE;
    atomic_store_explicit(&wq->front, next, memory_order_seq_cst);
    pthread_mutex_unlock(&wq->mu);
    if (stolen != NULL) {
      *stolen = best_v != self;
    }
    if (best_v != self) {
      atomic_fetch_add_explicit(&q->a_steals, 1, memory_order_relaxed);
    }
    if (actual >= (uint64_t)q->job_n) {
      return QE_NO_TASK;
    }
    return q->job_order[(size_t)actual];
  }
}

/* Evaluate one pooled root task and apply its completion bookkeeping. */
static void run_job_task(Qe *q, uint32_t worker_id, size_t root_idx,
                         int is_help, uint64_t epoch, uint64_t base_epoch,
                         uint32_t help_depth) {
  QeRequest req = q->job_roots[root_idx];
  if (is_help) {
    atomic_fetch_add_explicit(&q->a_help_tasks, 1, memory_order_relaxed);
  }
  QeCtx ctx;
  ctx_init(&ctx, q, worker_id, epoch, base_epoch, epoch, help_depth);
  int ok = 1;
  uint64_t h = eval_root_ctx(q, &ctx, &req, &ok);
  int cancelled = ctx.cancelled;
  ctx_destroy(&ctx);

  pthread_mutex_lock(&q->mu);
  if (q->job_out != NULL) {
    q->job_out[root_idx] = ok ? h : 0;
  }
  if (!ok) {
    q->job_failures++;
    if (cancelled) {
      q->job_cancelled++;
      atomic_fetch_add_explicit(&q->a_cancelled, 1, memory_order_relaxed);
      atomic_store_explicit(&q->a_cancel_seen, 1, memory_order_relaxed);
    }
  }
  q->job_remaining--;
  if (q->job_remaining == 0) {
    pthread_cond_broadcast(&q->done_cv);
  }
  pthread_mutex_unlock(&q->mu);
}

/* Help-on-wait: called by a worker blocked on a node owned by another
 * worker, with q->mu released. Steals/runs one pending root task. */
static int try_help_task(Qe *q, QeCtx *parent) {
  if (parent->job_epoch == 0 || parent->help_depth >= QE_MAX_HELP_DEPTH) {
    return 0;
  }
  if (!atomic_load_explicit(&q->a_job_active, memory_order_acquire) ||
      atomic_load_explicit(&q->a_job_epoch, memory_order_acquire) !=
          parent->job_epoch) {
    return 0;
  }
  atomic_fetch_add_explicit(&q->a_help_waits, 1, memory_order_relaxed);
  size_t task = claim_task(q, parent->worker_id, NULL);
  if (task == QE_NO_TASK) {
    return 0;
  }
  run_job_task(q, parent->worker_id, task, 1, parent->eval_epoch,
               parent->base_cancel_epoch, parent->help_depth + 1);
  return 1;
}

/* ---- engine setup / teardown ---------------------------------------- */

/* Evaluate one root request with a fresh context and TLS binding. The
 * context's epoch/cancellation fields must already be initialized. */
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

  if (atomic_load_explicit(&q->a_cancel_epoch, memory_order_acquire) !=
      ctx->base_cancel_epoch) {
    ctx->failed = 1;
    ctx->cancelled = 1;
    g_tls_ctx = prev_ctx;
    g_tls_q = prev_q;
    *ok_out = 0;
    return 0;
  }
  pthread_mutex_lock(&q->mu);
  size_t idx = intern_node_locked(q, req->key, req->fn, req->ud, req->kind,
                                  req->version);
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

static void worker_main_loop(Qe *q, uint32_t worker_id) {
  uint64_t seen_gen = 0;
  pthread_mutex_lock(&q->mu);
  for (;;) {
    while (!q->shutdown &&
           (!q->job_active || q->job_gen == seen_gen)) {
      pthread_cond_wait(&q->job_cv, &q->mu);
    }
    if (q->shutdown) {
      break;
    }
    seen_gen = q->job_gen;
    uint64_t epoch = q->job_epoch;
    uint64_t base_epoch = q->job_base_epoch;
    for (;;) {
      if (!q->job_active || q->job_gen != seen_gen) {
        break;
      }
      q->claim_refs++;
      pthread_mutex_unlock(&q->mu);
      size_t task = claim_task(q, worker_id, NULL);
      pthread_mutex_lock(&q->mu);
      q->claim_refs--;
      if (q->claim_refs == 0 && q->job_finishing) {
        pthread_cond_broadcast(&q->done_cv);
      }
      if (task == QE_NO_TASK) {
        break;
      }
      pthread_mutex_unlock(&q->mu);
      run_job_task(q, worker_id, task, 0, epoch, base_epoch, 0);
      pthread_mutex_lock(&q->mu);
    }
  }
  pthread_mutex_unlock(&q->mu);
}

static void *worker_main(void *arg) {
  WorkerArg *wa = (WorkerArg *)arg;
  worker_main_loop(wa->q, wa->id);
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

  pthread_mutex_lock(&q->mu);
  job_clear_locked(q);
  pthread_mutex_unlock(&q->mu);
  for (size_t i = 0; i < q->nnodes; i++) {
    free(q->nodes[i].deps);
    free(q->nodes[i].inputs);
  }
  free(q->nodes);
  free(q->map);
  free(q->inputs);
  free(q->cancel_keys);
  free(q->p_ns);
  free(q->p_ns_hash);
  free(q->p_index_path);
  free(q->p_lock_path);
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
  atomic_store_explicit(&q->a_cancelled, 0, memory_order_relaxed);
  atomic_store_explicit(&q->a_steals, 0, memory_order_relaxed);
  atomic_store_explicit(&q->a_help_waits, 0, memory_order_relaxed);
  atomic_store_explicit(&q->a_help_tasks, 0, memory_order_relaxed);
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
  s.cancelled = load_u64(&q->a_cancelled);
  s.steals = load_u64(&q->a_steals);
  s.help_waits = load_u64(&q->a_help_waits);
  s.help_tasks = load_u64(&q->a_help_tasks);
  return s;
}

int qe_cycle_hit(const Qe *q) { return load_int(&q->a_cycle_seen); }
int qe_cancel_hit(const Qe *q) { return load_int(&q->a_cancel_seen); }

/* ---- public evaluation API ------------------------------------------ */

static uint64_t begin_eval_locked(Qe *q, uint64_t *base_epoch_out) {
  uint64_t ep = ++q->next_eval_epoch;
  if (ep == 0) {
    ep = ++q->next_eval_epoch;
  }
  atomic_store_explicit(&q->a_active_epoch, ep, memory_order_release);
  atomic_store_explicit(&q->a_cycle_seen, 0, memory_order_relaxed);
  atomic_store_explicit(&q->a_cancel_seen, 0, memory_order_relaxed);
  if (base_epoch_out != NULL) {
    *base_epoch_out =
        atomic_load_explicit(&q->a_cancel_epoch, memory_order_acquire);
  }
  return ep;
}

uint64_t qe_get_meta(Qe *q, QeKey key, uint32_t kind, uint64_t version,
                     QeQueryFn fn, void *ud) {
  if (!q) {
    return 0;
  }
  int nested = (g_tls_q == q && g_tls_ctx != NULL);
  if (nested) {
    QeRequest req = {.key = key, .fn = fn, .ud = ud, .kind = kind,
                     .version = version};
    int ok = 1;
    QeCtx *ctx = g_tls_ctx;
    uint64_t h = eval_root_ctx(q, ctx, &req, &ok);
    return ok ? h : 0;
  }

  uint64_t base_epoch = 0;
  pthread_mutex_lock(&q->mu);
  uint64_t epoch = begin_eval_locked(q, &base_epoch);
  pthread_mutex_unlock(&q->mu);

  QeCtx ctx;
  ctx_init(&ctx, q, 0, epoch, base_epoch, 0, 0);
  QeRequest req = {.key = key, .fn = fn, .ud = ud, .kind = kind,
                   .version = version};
  int ok = 1;
  uint64_t h = eval_root_ctx(q, &ctx, &req, &ok);
  int cancelled = ctx.cancelled;
  ctx_destroy(&ctx);
  if (!ok && cancelled) {
    atomic_fetch_add_explicit(&q->a_cancelled, 1, memory_order_relaxed);
    atomic_store_explicit(&q->a_cancel_seen, 1, memory_order_relaxed);
  }
  return ok ? h : 0;
}

uint64_t qe_get(Qe *q, QeKey key, QeQueryFn fn, void *ud) {
  return qe_get_meta(q, key, 0u, 0u, fn, ud);
}

static int job_item_cmp(const void *pa, const void *pb) {
  const JobItem *a = (const JobItem *)pa;
  const JobItem *b = (const JobItem *)pb;
  if (a->priority != b->priority) {
    return a->priority < b->priority ? -1 : 1;
  }
  if (a->root != b->root) {
    return a->root < b->root ? -1 : 1;
  }
  return 0;
}

static uint64_t eval_roots_sequential(Qe *q, const QeRequest *roots,
                                      const uint32_t *priorities, size_t n,
                                      uint64_t *out_hashes) {
  JobItem *items = xcalloc(n, sizeof(JobItem));
  for (size_t i = 0; i < n; i++) {
    items[i].root = i;
    items[i].priority = priorities != NULL ? priorities[i] : 0u;
  }
  qsort(items, n, sizeof(JobItem), job_item_cmp);

  uint64_t base_epoch = 0;
  pthread_mutex_lock(&q->mu);
  uint64_t epoch = begin_eval_locked(q, &base_epoch);
  pthread_mutex_unlock(&q->mu);

  uint64_t failures = 0;
  for (size_t r = 0; r < n; r++) {
    size_t i = items[r].root;
    QeCtx ctx;
    ctx_init(&ctx, q, 0, epoch, base_epoch, 0, 0);
    int ok = 1;
    uint64_t h = eval_root_ctx(q, &ctx, &roots[i], &ok);
    int cancelled = ctx.cancelled;
    ctx_destroy(&ctx);
    if (!ok) {
      failures++;
      if (cancelled) {
        atomic_fetch_add_explicit(&q->a_cancelled, 1, memory_order_relaxed);
        atomic_store_explicit(&q->a_cancel_seen, 1, memory_order_relaxed);
      }
      if (out_hashes != NULL) {
        out_hashes[i] = 0;
      }
    } else if (out_hashes != NULL) {
      out_hashes[i] = h;
    }
  }
  free(items);
  return failures;
}

static uint64_t eval_roots_parallel(Qe *q, const QeRequest *roots,
                                    const uint32_t *priorities, size_t n,
                                    uint64_t *out_hashes) {
  JobItem *items = xcalloc(n, sizeof(JobItem));
  for (size_t i = 0; i < n; i++) {
    items[i].root = i;
    items[i].priority = priorities != NULL ? priorities[i] : 0u;
  }
  qsort(items, n, sizeof(JobItem), job_item_cmp);

  size_t *order = xcalloc(n, sizeof(size_t));
  size_t *counts = xcalloc(q->nthreads, sizeof(size_t));
  for (size_t r = 0; r < n; r++) {
    order[r] = items[r].root;
    counts[r % q->nthreads]++;
  }
  WorkQueue *queues = xcalloc(q->nthreads, sizeof(WorkQueue));
  size_t *fill = xcalloc(q->nthreads, sizeof(size_t));
  for (uint32_t k = 0; k < q->nthreads; k++) {
    pthread_mutex_init(&queues[k].mu, NULL);
    queues[k].n = counts[k];
    queues[k].head = 0;
    queues[k].tasks =
        counts[k] != 0 ? xcalloc(counts[k], sizeof(size_t)) : NULL;
    atomic_init(&queues[k].front, QE_RANK_NONE);
  }
  for (size_t r = 0; r < n; r++) {
    uint32_t k = (uint32_t)(r % q->nthreads);
    queues[k].tasks[fill[k]++] = r;
  }
  for (uint32_t k = 0; k < q->nthreads; k++) {
    uint64_t front = queues[k].n != 0 ? (uint64_t)queues[k].tasks[0]
                                      : QE_RANK_NONE;
    atomic_store_explicit(&queues[k].front, front, memory_order_seq_cst);
  }
  free(counts);
  free(fill);
  free(items);

  pthread_mutex_lock(&q->eval_mu);
  pthread_mutex_lock(&q->mu);
  uint64_t base_epoch = 0;
  uint64_t epoch = begin_eval_locked(q, &base_epoch);
  q->job_roots = roots;
  q->job_out = out_hashes;
  q->job_order = order;
  q->job_queues = queues;
  q->job_nqueues = q->nthreads;
  q->job_n = n;
  q->job_remaining = n;
  q->job_failures = 0;
  q->job_cancelled = 0;
  q->job_gen++;
  q->job_epoch = epoch;
  q->job_base_epoch = base_epoch;
  q->job_active = 1;
  q->job_finishing = 0;
  q->claim_refs = 0;
  atomic_store_explicit(&q->a_job_epoch, epoch, memory_order_release);
  atomic_store_explicit(&q->a_job_active, 1, memory_order_release);
  pthread_cond_broadcast(&q->job_cv);
  pthread_mutex_unlock(&q->mu);

  for (;;) {
    size_t task = claim_task(q, 0, NULL);
    if (task == QE_NO_TASK) {
      pthread_mutex_lock(&q->mu);
      while (q->job_remaining > 0) {
        pthread_cond_wait(&q->done_cv, &q->mu);
      }
      pthread_mutex_unlock(&q->mu);
      break;
    }
    run_job_task(q, 0, task, 0, epoch, base_epoch, 0);
  }

  pthread_mutex_lock(&q->mu);
  q->job_finishing = 1;
  while (q->claim_refs > 0) {
    pthread_cond_wait(&q->done_cv, &q->mu);
  }
  q->job_finishing = 0;
  q->job_active = 0;
  atomic_store_explicit(&q->a_job_active, 0, memory_order_release);
  uint64_t failures = q->job_failures;
  job_clear_locked(q);
  pthread_mutex_unlock(&q->mu);
  pthread_mutex_unlock(&q->eval_mu);
  return failures;
}

uint64_t qe_eval_roots_prio(Qe *q, const QeRequest *roots,
                            const uint32_t *priorities, size_t n,
                            uint64_t *out_hashes) {
  if (!q || !roots || n == 0) {
    return 0;
  }
  if (q->nthreads <= 1 || n == 1) {
    return eval_roots_sequential(q, roots, priorities, n, out_hashes);
  }
  return eval_roots_parallel(q, roots, priorities, n, out_hashes);
}

uint64_t qe_eval_roots(Qe *q, const QeRequest *roots, size_t n,
                       uint64_t *out_hashes) {
  return qe_eval_roots_prio(q, roots, NULL, n, out_hashes);
}

/* ---- preview -------------------------------------------------------- */

typedef struct {
  QeKey key;
  QeQueryFn fn;
  void *ud;
  uint32_t kind;
  uint64_t version;
  uint64_t hash;
  QeNodeDep *deps;
  size_t ndeps;
  QeInputDep *inputs;
  size_t ninputs;
} NodeSnap;

uint64_t qe_preview_roots(Qe *q, const QeRequest *roots, size_t n,
                          uint64_t *out_hashes) {
  if (!q || !roots || n == 0) {
    return 0;
  }
  pthread_mutex_lock(&q->mu);
  size_t n_inputs = q->ninputs;
  InputSlot *saved_inputs =
      n_inputs != 0 ? xcalloc(n_inputs, sizeof(InputSlot)) : NULL;
  if (n_inputs != 0) {
    memcpy(saved_inputs, q->inputs, n_inputs * sizeof(InputSlot));
  }
  size_t n_done = 0;
  for (size_t i = 0; i < q->nnodes; i++) {
    if (q->nodes[i].state == NODE_DONE && q->nodes[i].invalidated == 0) {
      n_done++;
    }
  }
  NodeSnap *snaps = n_done != 0 ? xcalloc(n_done, sizeof(NodeSnap)) : NULL;
  size_t si = 0;
  for (size_t i = 0; i < q->nnodes && si < n_done; i++) {
    Node *node = &q->nodes[i];
    if (node->state != NODE_DONE || node->invalidated != 0) {
      continue;
    }
    NodeSnap *s = &snaps[si++];
    s->key = node->key;
    s->fn = node->fn;
    s->ud = node->ud;
    s->kind = node->kind;
    s->version = node->version;
    s->hash = node->hash;
    s->ndeps = node->ndeps;
    if (node->ndeps != 0) {
      s->deps = xcalloc(node->ndeps, sizeof(QeNodeDep));
      memcpy(s->deps, node->deps, node->ndeps * sizeof(QeNodeDep));
    }
    s->ninputs = node->ninputs;
    if (node->ninputs != 0) {
      s->inputs = xcalloc(node->ninputs, sizeof(QeInputDep));
      memcpy(s->inputs, node->inputs, node->ninputs * sizeof(QeInputDep));
    }
  }
  pthread_mutex_unlock(&q->mu);

  Qe *tmp = qe_new();
  pthread_mutex_lock(&tmp->mu);
  if (n_inputs != 0) {
    if (tmp->capinputs < n_inputs) {
      tmp->capinputs = n_inputs;
      tmp->inputs = xrealloc(tmp->inputs, tmp->capinputs * sizeof(InputSlot));
    }
    memcpy(tmp->inputs, saved_inputs, n_inputs * sizeof(InputSlot));
    tmp->ninputs = n_inputs;
  }
  for (size_t i = 0; i < si; i++) {
    NodeSnap *s = &snaps[i];
    size_t idx =
        intern_node_locked(tmp, s->key, s->fn, s->ud, s->kind, s->version);
    Node *node = &tmp->nodes[idx];
    node->state = NODE_DONE;
    node->hash = s->hash;
    if (s->ndeps != 0) {
      node->deps = xcalloc(s->ndeps, sizeof(QeNodeDep));
      memcpy(node->deps, s->deps, s->ndeps * sizeof(QeNodeDep));
      node->ndeps = s->ndeps;
      node->capdeps = s->ndeps;
    }
    if (s->ninputs != 0) {
      node->inputs = xcalloc(s->ninputs, sizeof(QeInputDep));
      memcpy(node->inputs, s->inputs, s->ninputs * sizeof(QeInputDep));
      node->ninputs = s->ninputs;
      node->capinputs = s->ninputs;
    }
  }
  pthread_mutex_unlock(&tmp->mu);

  uint64_t failures = qe_eval_roots(tmp, roots, n, out_hashes);
  qe_free(tmp);

  for (size_t i = 0; i < si; i++) {
    free(snaps[i].deps);
    free(snaps[i].inputs);
  }
  free(snaps);
  free(saved_inputs);
  return failures;
}

/* ---- query body helpers --------------------------------------------- */

uint64_t qe_dep_meta(Qe *q, QeKey key, uint32_t kind, uint64_t version,
                     QeQueryFn fn, void *ud) {
  QeCtx *ctx = (g_tls_q == q) ? g_tls_ctx : NULL;
  if (!ctx) {
    return qe_get_meta(q, key, kind, version, fn, ud);
  }
  pthread_mutex_lock(&q->mu);
  size_t idx = intern_node_locked(q, key, fn, ud, kind, version);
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

uint64_t qe_dep(Qe *q, QeKey key, QeQueryFn fn, void *ud) {
  return qe_dep_meta(q, key, 0u, 0u, fn, ud);
}

void qe_invalidate(Qe *q, QeKey key) {
  if (!q) {
    return;
  }
  pthread_mutex_lock(&q->mu);
  size_t idx = find_node_locked(q, key);
  if (idx != QE_NO_NODE && q->nodes[idx].state == NODE_DONE) {
    q->nodes[idx].invalidated = 1;
  }
  pthread_mutex_unlock(&q->mu);
}

void qe_fail_current(Qe *q) {
  if (!q) {
    return;
  }
  QeCtx *ctx = (g_tls_q == q) ? g_tls_ctx : NULL;
  if (ctx != NULL) {
    ctx->failed = 1;
  }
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

void qe_cancel(Qe *q) {
  if (!q) {
    return;
  }
  pthread_mutex_lock(&q->mu);
  atomic_fetch_add_explicit(&q->a_cancel_epoch, 1, memory_order_acq_rel);
  atomic_store_explicit(&q->a_cancel_seen, 1, memory_order_relaxed);
  pthread_cond_broadcast(&q->cond);
  pthread_mutex_unlock(&q->mu);
}

void qe_cancel_key(Qe *q, QeKey key) {
  if (!q) {
    return;
  }
  uint64_t epoch = 0;
  if (g_tls_q == q && g_tls_ctx != NULL) {
    epoch = g_tls_ctx->eval_epoch;
  } else {
    epoch = atomic_load_explicit(&q->a_active_epoch, memory_order_acquire);
  }
  pthread_mutex_lock(&q->mu);
  if (epoch != 0) {
    size_t idx = find_node_locked(q, key);
    if (idx != QE_NO_NODE) {
      atomic_store_explicit(&q->nodes[idx].cancel_epoch, epoch,
                            memory_order_relaxed);
    } else {
      if (q->n_cancel_keys == q->cap_cancel_keys) {
        q->cap_cancel_keys = q->cap_cancel_keys ? q->cap_cancel_keys * 2 : 16;
        q->cancel_keys =
            xrealloc(q->cancel_keys,
                     q->cap_cancel_keys * sizeof(CancelKey));
      }
      q->cancel_keys[q->n_cancel_keys].key = key;
      q->cancel_keys[q->n_cancel_keys].epoch = epoch;
      q->n_cancel_keys++;
    }
  }
  atomic_store_explicit(&q->a_cancel_seen, 1, memory_order_relaxed);
  pthread_cond_broadcast(&q->cond);
  pthread_mutex_unlock(&q->mu);
}

int qe_cancel_requested(Qe *q) {
  if (!q) {
    return 0;
  }
  QeCtx *ctx = (g_tls_q == q) ? g_tls_ctx : NULL;
  if (ctx == NULL) {
    return 0;
  }
  if (atomic_load_explicit(&q->a_cancel_epoch, memory_order_acquire) !=
      ctx->base_cancel_epoch) {
    return 1;
  }
  if (ctx->cancelled) {
    return 1;
  }
  if (ctx->nstack > 0) {
    size_t idx = ctx->stack[ctx->nstack - 1];
    pthread_mutex_lock(&q->mu);
    int cancelled =
        idx < q->nnodes &&
        atomic_load_explicit(&q->nodes[idx].cancel_epoch,
                             memory_order_relaxed) == ctx->eval_epoch;
    pthread_mutex_unlock(&q->mu);
    if (cancelled) {
      return 1;
    }
  }
  return 0;
}

/* ---- persistent query node metadata graph --------------------------- */

#define QE_PERSIST_RECORD_KIND 16u
#define QE_PERSIST_FMT_VERSION 1u
#define QE_PERSIST_INDEX_VERSION 1u
#define QE_PERSIST_MAX_INDEX_BYTES ((size_t)64u * 1024u * 1024u)
#define QE_PERSIST_MAX_ITEMS ((size_t)1u << 20)

typedef struct {
  QeKey key;
  uint64_t store_key;
  uint32_t kind;
} QeIdxEntry;

typedef struct {
  QeIdxEntry *items;
  size_t n;
  size_t cap;
} QeIdx;

typedef struct {
  QeKey key;
  uint32_t kind;
  uint64_t version;
  uint64_t hash;
  QeNodeDep *deps;
  size_t ndeps;
  QeInputDep *inputs;
  size_t ninputs;
} QePersistNode;

static _Atomic uint64_t g_qe_tmp_seq;

static void qe_put_le32(unsigned char *p, uint32_t v) {
  for (unsigned i = 0; i < 4u; i++) {
    p[i] = (unsigned char)((v >> (i * 8u)) & 0xffu);
  }
}

static void qe_put_le64(unsigned char *p, uint64_t v) {
  for (unsigned i = 0; i < 8u; i++) {
    p[i] = (unsigned char)((v >> (i * 8u)) & 0xffu);
  }
}

static uint32_t qe_get_le32(const unsigned char *p) {
  uint32_t v = 0;
  for (unsigned i = 0; i < 4u; i++) {
    v |= ((uint32_t)p[i]) << (i * 8u);
  }
  return v;
}

static uint64_t qe_get_le64(const unsigned char *p) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 8u; i++) {
    v |= ((uint64_t)p[i]) << (i * 8u);
  }
  return v;
}

static void qe_persist_node_free(QePersistNode *n) {
  if (n == NULL) {
    return;
  }
  free(n->deps);
  free(n->inputs);
  n->deps = NULL;
  n->inputs = NULL;
  n->ndeps = 0;
  n->ninputs = 0;
}

static int qe_dep_cmp(const void *a, const void *b) {
  const QeNodeDep *da = (const QeNodeDep *)a;
  const QeNodeDep *db = (const QeNodeDep *)b;
  if (da->key < db->key) {
    return -1;
  }
  if (da->key > db->key) {
    return 1;
  }
  return 0;
}

static int qe_input_cmp(const void *a, const void *b) {
  const QeInputDep *ia = (const QeInputDep *)a;
  const QeInputDep *ib = (const QeInputDep *)b;
  if (ia->tag < ib->tag) {
    return -1;
  }
  if (ia->tag > ib->tag) {
    return 1;
  }
  return 0;
}

static int qe_pnode_cmp(const void *a, const void *b) {
  const QePersistNode *na = (const QePersistNode *)a;
  const QePersistNode *nb = (const QePersistNode *)b;
  if (na->key < nb->key) {
    return -1;
  }
  if (na->key > nb->key) {
    return 1;
  }
  return 0;
}

static int qe_idx_cmp(const void *a, const void *b) {
  const QeIdxEntry *ea = (const QeIdxEntry *)a;
  const QeIdxEntry *eb = (const QeIdxEntry *)b;
  if (ea->key < eb->key) {
    return -1;
  }
  if (ea->key > eb->key) {
    return 1;
  }
  return 0;
}

static int qe_idx_push(QeIdx *idx, QeKey key, uint64_t store_key,
                       uint32_t kind) {
  if (idx->n == idx->cap) {
    size_t ncap = idx->cap == 0 ? 16u : idx->cap * 2u;
    if (ncap > QE_PERSIST_MAX_ITEMS) {
      return -1;
    }
    QeIdxEntry *ni =
        (QeIdxEntry *)realloc(idx->items, ncap * sizeof(QeIdxEntry));
    if (ni == NULL) {
      return -1;
    }
    idx->items = ni;
    idx->cap = ncap;
  }
  idx->items[idx->n].key = key;
  idx->items[idx->n].store_key = store_key;
  idx->items[idx->n].kind = kind;
  idx->n++;
  return 0;
}

static int qe_read_whole(const char *path, size_t max, unsigned char **out,
                         size_t *out_len) {
  *out = NULL;
  *out_len = 0;
  int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    return errno == ENOENT ? 0 : -1;
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
      (uint64_t)st.st_size > (uint64_t)max) {
    close(fd);
    return -1;
  }
  size_t len = (size_t)st.st_size;
  unsigned char *buf = (unsigned char *)malloc(len > 0 ? len : 1u);
  if (buf == NULL) {
    close(fd);
    return -1;
  }
  size_t done = 0;
  while (done < len) {
    ssize_t n = read(fd, buf + done, len - done);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      free(buf);
      close(fd);
      return -1;
    }
    if (n == 0) {
      free(buf);
      close(fd);
      return -1;
    }
    done += (size_t)n;
  }
  close(fd);
  *out = buf;
  *out_len = len;
  return 1;
}

static int qe_write_all_fd(int fd, const unsigned char *buf, size_t len) {
  size_t done = 0;
  while (done < len) {
    ssize_t n = write(fd, buf + done, len - done);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (n == 0) {
      return -1;
    }
    done += (size_t)n;
  }
  return 0;
}

static void qe_fsync_parent(const char *path) {
  const char *slash = strrchr(path, '/');
  if (slash == NULL) {
    return;
  }
  size_t n = (size_t)(slash - path);
  if (n == 0) {
    n = 1;
  }
  char *dir = (char *)malloc(n + 1u);
  if (dir == NULL) {
    return;
  }
  memcpy(dir, path, n);
  dir[n] = '\0';
  int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd >= 0) {
    (void)fsync(fd);
    close(fd);
  }
  free(dir);
}

static int qe_write_atomic(const char *path, const unsigned char *buf,
                           size_t len) {
  uint64_t seq = atomic_fetch_add_explicit(&g_qe_tmp_seq, 1,
                                           memory_order_relaxed);
  size_t plen = strlen(path);
  size_t tlen = plen + 48u;
  char *tmp = (char *)malloc(tlen);
  if (tmp == NULL) {
    return -1;
  }
  int n = snprintf(tmp, tlen, "%s.tmp.%ld.%llu", path, (long)getpid(),
                   (unsigned long long)seq);
  if (n < 0 || (size_t)n >= tlen) {
    free(tmp);
    return -1;
  }
  int fd = open(tmp, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) {
    free(tmp);
    return -1;
  }
  int ok = qe_write_all_fd(fd, buf, len) == 0;
  if (ok && fsync(fd) != 0) {
    ok = 0;
  }
  if (close(fd) != 0) {
    ok = 0;
  }
  if (!ok || rename(tmp, path) != 0) {
    (void)unlink(tmp);
    free(tmp);
    return -1;
  }
  free(tmp);
  qe_fsync_parent(path);
  return 0;
}

static void qe_idx_parse(const unsigned char *buf, size_t len,
                         uint64_t ns_id, QeIdx *out, int *corrupt) {
  memset(out, 0, sizeof(*out));
  *corrupt = 0;
  if (len < 32u + 32u || memcmp(buf, "LQEGRPH1", 8u) != 0 ||
      qe_get_le32(buf + 8) != QE_PERSIST_INDEX_VERSION ||
      qe_get_le32(buf + 12) != 0u || qe_get_le64(buf + 16) != ns_id) {
    *corrupt = 1;
    return;
  }
  uint64_t count = qe_get_le64(buf + 24);
  if (count > (uint64_t)QE_PERSIST_MAX_ITEMS) {
    *corrupt = 1;
    return;
  }
  if (count > ((uint64_t)SIZE_MAX - 64u) / 24u) {
    *corrupt = 1;
    return;
  }
  size_t expected = 32u + (size_t)count * 24u + 32u;
  if (expected != len) {
    *corrupt = 1;
    return;
  }
  unsigned char digest[32];
  sha256_buf(buf, len - 32u, digest);
  if (memcmp(digest, buf + len - 32u, 32u) != 0) {
    *corrupt = 1;
    return;
  }
  uint64_t prev = 0;
  for (size_t i = 0; i < (size_t)count; i++) {
    const unsigned char *e = buf + 32u + i * 24u;
    uint64_t key = qe_get_le64(e);
    uint64_t store_key = qe_get_le64(e + 8);
    uint32_t kind = qe_get_le32(e + 16);
    uint32_t reserved = qe_get_le32(e + 20);
    if (reserved != 0u || (i > 0 && key <= prev)) {
      *corrupt = 1;
      break;
    }
    prev = key;
    if (qe_idx_push(out, key, store_key, kind) != 0) {
      *corrupt = 1;
      break;
    }
  }
  if (*corrupt != 0) {
    free(out->items);
    memset(out, 0, sizeof(*out));
  }
}

static int qe_idx_encode_write(const char *path, uint64_t ns_id,
                               QeIdxEntry *entries, size_t n) {
  if (n > QE_PERSIST_MAX_ITEMS) {
    return -1;
  }
  if (n > (SIZE_MAX - 64u) / 24u) {
    return -1;
  }
  size_t len = 32u + n * 24u + 32u;
  unsigned char *buf = (unsigned char *)malloc(len);
  if (buf == NULL) {
    return -1;
  }
  memcpy(buf, "LQEGRPH1", 8u);
  qe_put_le32(buf + 8, QE_PERSIST_INDEX_VERSION);
  qe_put_le32(buf + 12, 0u);
  qe_put_le64(buf + 16, ns_id);
  qe_put_le64(buf + 24, (uint64_t)n);
  for (size_t i = 0; i < n; i++) {
    unsigned char *e = buf + 32u + i * 24u;
    qe_put_le64(e, entries[i].key);
    qe_put_le64(e + 8, entries[i].store_key);
    qe_put_le32(e + 16, entries[i].kind);
    qe_put_le32(e + 20, 0u);
  }
  sha256_buf(buf, len - 32u, buf + len - 32u);
  int rc = qe_write_atomic(path, buf, len);
  free(buf);
  return rc;
}

static int qe_record_encode(const QePersistNode *node, uint64_t ns_id,
                            unsigned char **out, size_t *out_len) {
  if (node->ndeps > QE_PERSIST_MAX_ITEMS ||
      node->ninputs > QE_PERSIST_MAX_ITEMS) {
    return -1;
  }
  if (node->ndeps > (SIZE_MAX - 64u) / 16u) {
    return -1;
  }
  size_t rem = (SIZE_MAX - 64u) - node->ndeps * 16u;
  if (node->ninputs > rem / 16u) {
    return -1;
  }
  size_t len = 64u + node->ndeps * 16u + node->ninputs * 16u;
  unsigned char *buf = (unsigned char *)malloc(len);
  if (buf == NULL) {
    return -1;
  }
  memset(buf, 0, 64u);
  memcpy(buf, "LQENODE1", 8u);
  qe_put_le32(buf + 8, QE_PERSIST_FMT_VERSION);
  qe_put_le32(buf + 12, node->kind);
  qe_put_le64(buf + 16, node->version);
  qe_put_le64(buf + 24, ns_id);
  qe_put_le64(buf + 32, node->key);
  qe_put_le64(buf + 40, node->hash);
  qe_put_le32(buf + 48, (uint32_t)node->ndeps);
  qe_put_le32(buf + 52, (uint32_t)node->ninputs);
  qe_put_le32(buf + 56, 0u);
  qe_put_le32(buf + 60, 0u);
  size_t pos = 64u;
  for (size_t i = 0; i < node->ndeps; i++) {
    qe_put_le64(buf + pos, node->deps[i].key);
    qe_put_le64(buf + pos + 8, node->deps[i].hash);
    pos += 16u;
  }
  for (size_t i = 0; i < node->ninputs; i++) {
    qe_put_le32(buf + pos, node->inputs[i].tag);
    qe_put_le32(buf + pos + 4, 0u);
    qe_put_le64(buf + pos + 8, node->inputs[i].version);
    pos += 16u;
  }
  *out = buf;
  *out_len = len;
  return 0;
}

static int qe_record_decode(const unsigned char *buf, size_t len,
                            uint64_t ns_id, QePersistNode *out) {
  memset(out, 0, sizeof(*out));
  if (len < 64u || memcmp(buf, "LQENODE1", 8u) != 0 ||
      qe_get_le32(buf + 8) != QE_PERSIST_FMT_VERSION ||
      qe_get_le32(buf + 56) != 0u || qe_get_le32(buf + 60) != 0u) {
    return -1;
  }
  uint32_t kind = qe_get_le32(buf + 12);
  uint64_t version = qe_get_le64(buf + 16);
  uint64_t rec_ns = qe_get_le64(buf + 24);
  uint64_t key = qe_get_le64(buf + 32);
  uint64_t hash = qe_get_le64(buf + 40);
  uint32_t ndeps = qe_get_le32(buf + 48);
  uint32_t ninputs = qe_get_le32(buf + 52);
  if (rec_ns != ns_id || (size_t)ndeps > QE_PERSIST_MAX_ITEMS ||
      (size_t)ninputs > QE_PERSIST_MAX_ITEMS) {
    return -1;
  }
  uint64_t expected64 =
      64u + (uint64_t)ndeps * 16u + (uint64_t)ninputs * 16u;
  if (expected64 != (uint64_t)len) {
    return -1;
  }
  size_t expected = (size_t)expected64;
  if (expected != len) {
    return -1;
  }
  out->key = key;
  out->kind = kind;
  out->version = version;
  out->hash = hash;
  out->ndeps = (size_t)ndeps;
  out->ninputs = (size_t)ninputs;
  if (out->ndeps > 0) {
    out->deps = (QeNodeDep *)calloc(out->ndeps, sizeof(QeNodeDep));
    if (out->deps == NULL) {
      qe_persist_node_free(out);
      return -1;
    }
  }
  if (out->ninputs > 0) {
    out->inputs = (QeInputDep *)calloc(out->ninputs, sizeof(QeInputDep));
    if (out->inputs == NULL) {
      qe_persist_node_free(out);
      return -1;
    }
  }
  size_t pos = 64u;
  for (size_t i = 0; i < out->ndeps; i++) {
    out->deps[i].key = qe_get_le64(buf + pos);
    out->deps[i].hash = qe_get_le64(buf + pos + 8);
    if (i > 0 && out->deps[i].key <= out->deps[i - 1u].key) {
      qe_persist_node_free(out);
      return -1;
    }
    pos += 16u;
  }
  for (size_t i = 0; i < out->ninputs; i++) {
    out->inputs[i].tag = qe_get_le32(buf + pos);
    uint32_t reserved = qe_get_le32(buf + pos + 4);
    out->inputs[i].version = qe_get_le64(buf + pos + 8);
    if (reserved != 0u ||
        (i > 0 && out->inputs[i].tag <= out->inputs[i - 1u].tag)) {
      qe_persist_node_free(out);
      return -1;
    }
    pos += 16u;
  }
  return 0;
}

static int qe_apply_loaded_locked(Qe *q, QePersistNode *rec) {
  size_t idx = find_node_locked(q, rec->key);
  if (idx != QE_NO_NODE) {
    Node *existing = &q->nodes[idx];
    if (existing->state == NODE_DONE || existing->state == NODE_RUNNING) {
      return 0;
    }
  }
  idx = intern_node_locked(q, rec->key, NULL, NULL, rec->kind, rec->version);
  Node *node = &q->nodes[idx];
  if (node->state == NODE_DONE || node->state == NODE_RUNNING) {
    return 0;
  }
  free(node->deps);
  free(node->inputs);
  node->deps = rec->deps;
  node->ndeps = rec->ndeps;
  node->capdeps = rec->ndeps;
  node->inputs = rec->inputs;
  node->ninputs = rec->ninputs;
  node->capinputs = rec->ninputs;
  rec->deps = NULL;
  rec->inputs = NULL;
  rec->ndeps = 0;
  rec->ninputs = 0;
  node->kind = rec->kind;
  node->version = rec->version;
  node->hash = rec->hash;
  node->state = NODE_DONE;
  node->owner = NULL;
  node->failed_cancelled = 0;
  node->invalidated = 0;
  return 1;
}

static void qe_persist_stats_copy(QePersistStats *dst,
                                  const QePersistStats *src) {
  if (dst != NULL) {
    *dst = *src;
  }
}

int qe_persist_attach(Qe *q, Store *store, const char *namespace_id) {
  if (q == NULL || store == NULL || namespace_id == NULL ||
      namespace_id[0] == '\0') {
    return -1;
  }
  const char *root = store_root(store);
  if (root == NULL || root[0] == '\0') {
    return -1;
  }
  static const char ns_tag[] = "LoreQE-NS-v1\n";
  Sha256 sha;
  unsigned char digest[32];
  sha256_init(&sha);
  sha256_update(&sha, ns_tag, sizeof(ns_tag) - 1u);
  sha256_update(&sha, namespace_id, strlen(namespace_id));
  sha256_final(&sha, digest);
  char hex[65];
  static const char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < 32u; i++) {
    hex[i * 2u] = digits[digest[i] >> 4];
    hex[i * 2u + 1u] = digits[digest[i] & 0x0fu];
  }
  hex[64] = '\0';
  size_t rlen = strlen(root);
  size_t psize = rlen + 1u + 9u + 64u + 4u + 1u;
  char *idx_path = (char *)malloc(psize);
  char *lock_path = (char *)malloc(psize + 8u);
  char *ns_copy = (char *)malloc(strlen(namespace_id) + 1u);
  char *hex_copy = (char *)malloc(65u);
  if (idx_path == NULL || lock_path == NULL || ns_copy == NULL ||
      hex_copy == NULL) {
    free(idx_path);
    free(lock_path);
    free(ns_copy);
    free(hex_copy);
    return -1;
  }
  int n1 = snprintf(idx_path, psize, "%s/qe-graph-%s.idx", root, hex);
  int n2 = snprintf(lock_path, psize + 8u, "%s/qe-graph-%s.lock", root, hex);
  if (n1 < 0 || (size_t)n1 >= psize || n2 < 0 || (size_t)n2 >= psize + 8u) {
    free(idx_path);
    free(lock_path);
    free(ns_copy);
    free(hex_copy);
    return -1;
  }
  memcpy(ns_copy, namespace_id, strlen(namespace_id) + 1u);
  memcpy(hex_copy, hex, 65u);

  pthread_mutex_lock(&q->mu);
  free(q->p_ns);
  free(q->p_ns_hash);
  free(q->p_index_path);
  free(q->p_lock_path);
  q->p_store = store;
  q->p_ns = ns_copy;
  q->p_ns_hash = hex_copy;
  q->p_ns_id = qe_get_le64(digest);
  q->p_index_path = idx_path;
  q->p_lock_path = lock_path;
  pthread_mutex_unlock(&q->mu);
  return 0;
}

void qe_persist_detach(Qe *q) {
  if (q == NULL) {
    return;
  }
  pthread_mutex_lock(&q->mu);
  q->p_store = NULL;
  free(q->p_ns);
  free(q->p_ns_hash);
  free(q->p_index_path);
  free(q->p_lock_path);
  q->p_ns = NULL;
  q->p_ns_hash = NULL;
  q->p_index_path = NULL;
  q->p_lock_path = NULL;
  q->p_ns_id = 0;
  pthread_mutex_unlock(&q->mu);
}

int qe_persist_load(Qe *q, QePersistStats *stats) {
  QePersistStats st;
  memset(&st, 0, sizeof(st));
  if (q == NULL) {
    qe_persist_stats_copy(stats, &st);
    return -1;
  }
  pthread_mutex_lock(&q->mu);
  Store *store = q->p_store;
  char *path_copy =
      q->p_index_path != NULL ? strdup(q->p_index_path) : NULL;
  uint64_t ns_id = q->p_ns_id;
  pthread_mutex_unlock(&q->mu);
  if (store == NULL || path_copy == NULL) {
    free(path_copy);
    qe_persist_stats_copy(stats, &st);
    return -1;
  }
  unsigned char *buf = NULL;
  size_t blen = 0;
  int rr = qe_read_whole(path_copy, QE_PERSIST_MAX_INDEX_BYTES, &buf, &blen);
  if (rr <= 0) {
    if (rr < 0) {
      free(path_copy);
      qe_persist_stats_copy(stats, &st);
      return -1;
    }
    free(path_copy);
    qe_persist_stats_copy(stats, &st);
    return 0;
  }
  QeIdx idx;
  int corrupt = 0;
  qe_idx_parse(buf, blen, ns_id, &idx, &corrupt);
  free(buf);
  if (corrupt != 0) {
    st.corrupt_index = 1u;
    (void)unlink(path_copy);
    free(path_copy);
    qe_persist_stats_copy(stats, &st);
    return 0;
  }
  for (size_t i = 0; i < idx.n; i++) {
    uint32_t rkind = 0;
    void *payload = NULL;
    size_t plen = 0;
    int gr = store_get(store, idx.items[i].store_key, &rkind, &payload, &plen);
    if (gr != 1) {
      if (gr == 0) {
        st.records_stale++;
      } else {
        st.corrupt_records++;
      }
      free(payload);
      continue;
    }
    if (rkind != QE_PERSIST_RECORD_KIND || payload == NULL || plen == 0) {
      st.corrupt_records++;
      free(payload);
      continue;
    }
    QePersistNode rec;
    if (qe_record_decode((const unsigned char *)payload, plen, ns_id,
                         &rec) != 0 ||
        rec.key != idx.items[i].key || rec.kind != idx.items[i].kind) {
      st.corrupt_records++;
      free(payload);
      continue;
    }
    free(payload);
    st.records_valid++;
    pthread_mutex_lock(&q->mu);
    int applied = qe_apply_loaded_locked(q, &rec);
    pthread_mutex_unlock(&q->mu);
    if (applied != 0) {
      st.nodes_loaded++;
    }
    qe_persist_node_free(&rec);
  }
  free(idx.items);
  free(path_copy);
  qe_persist_stats_copy(stats, &st);
  return 0;
}

int qe_persist_save(Qe *q, QePersistStats *stats) {
  QePersistStats st;
  memset(&st, 0, sizeof(st));
  if (q == NULL) {
    qe_persist_stats_copy(stats, &st);
    return -1;
  }
  pthread_mutex_lock(&q->mu);
  Store *store = q->p_store;
  char *path_copy =
      q->p_index_path != NULL ? strdup(q->p_index_path) : NULL;
  char *lock_copy =
      q->p_lock_path != NULL ? strdup(q->p_lock_path) : NULL;
  uint64_t ns_id = q->p_ns_id;
  if (store == NULL || path_copy == NULL || lock_copy == NULL) {
    pthread_mutex_unlock(&q->mu);
    free(path_copy);
    free(lock_copy);
    qe_persist_stats_copy(stats, &st);
    return -1;
  }
  size_t nsnap = 0;
  for (size_t i = 0; i < q->nnodes; i++) {
    if (q->nodes[i].state == NODE_DONE && q->nodes[i].invalidated == 0) {
      nsnap++;
    }
  }
  QePersistNode *snap =
      nsnap > 0 ? (QePersistNode *)calloc(nsnap, sizeof(QePersistNode)) : NULL;
  if (nsnap > 0 && snap == NULL) {
    pthread_mutex_unlock(&q->mu);
    free(path_copy);
    free(lock_copy);
    qe_persist_stats_copy(stats, &st);
    return -1;
  }
  size_t si = 0;
  for (size_t i = 0; i < q->nnodes && si < nsnap; i++) {
    Node *node = &q->nodes[i];
    if (node->state != NODE_DONE || node->invalidated != 0) {
      continue;
    }
    QePersistNode *p = &snap[si];
    memset(p, 0, sizeof(*p));
    p->key = node->key;
    p->kind = node->kind;
    p->version = node->version;
    p->hash = node->hash;
    p->ndeps = node->ndeps;
    p->ninputs = node->ninputs;
    if (p->ndeps > 0) {
      p->deps = (QeNodeDep *)calloc(p->ndeps, sizeof(QeNodeDep));
      if (p->deps == NULL) {
        p->ndeps = 0;
        p->ninputs = 0;
        break;
      }
      memcpy(p->deps, node->deps, p->ndeps * sizeof(QeNodeDep));
      qsort(p->deps, p->ndeps, sizeof(QeNodeDep), qe_dep_cmp);
    }
    if (p->ninputs > 0) {
      p->inputs = (QeInputDep *)calloc(p->ninputs, sizeof(QeInputDep));
      if (p->inputs == NULL) {
        free(p->deps);
        p->deps = NULL;
        p->ndeps = 0;
        p->ninputs = 0;
        break;
      }
      memcpy(p->inputs, node->inputs, p->ninputs * sizeof(QeInputDep));
      qsort(p->inputs, p->ninputs, sizeof(QeInputDep), qe_input_cmp);
    }
    si++;
  }
  nsnap = si;
  pthread_mutex_unlock(&q->mu);
  if (nsnap > 1) {
    qsort(snap, nsnap, sizeof(QePersistNode), qe_pnode_cmp);
  }

  int result = 0;
  int lock_fd = open(lock_copy, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW,
                     0600);
  if (lock_fd < 0) {
    st.write_errors++;
    result = -1;
    goto out;
  }
  while (flock(lock_fd, LOCK_EX) != 0) {
    if (errno == EINTR) {
      continue;
    }
    close(lock_fd);
    st.write_errors++;
    result = -1;
    goto out;
  }
  {
    QeIdx existing;
    memset(&existing, 0, sizeof(existing));
    int had_corrupt_index = 0;
    unsigned char *buf = NULL;
    size_t blen = 0;
    int rr = qe_read_whole(path_copy, QE_PERSIST_MAX_INDEX_BYTES, &buf, &blen);
    if (rr < 0) {
      st.write_errors++;
      result = -1;
    } else if (rr > 0) {
      int corrupt = 0;
      qe_idx_parse(buf, blen, ns_id, &existing, &corrupt);
      if (corrupt != 0) {
        st.corrupt_index++;
        had_corrupt_index = 1;
      }
    }
    free(buf);
    if (result == 0) {
      QeIdx out;
      memset(&out, 0, sizeof(out));
      size_t oi = 0;
      size_t sn = 0;
      while (oi < existing.n || sn < nsnap) {
        int take_snap;
        if (oi >= existing.n) {
          take_snap = 1;
        } else if (sn >= nsnap) {
          take_snap = 0;
        } else if (snap[sn].key < existing.items[oi].key) {
          take_snap = 1;
        } else if (snap[sn].key == existing.items[oi].key) {
          oi++;
          take_snap = 1;
        } else {
          take_snap = 0;
        }
        if (take_snap) {
          QePersistNode *p = &snap[sn++];
          unsigned char *payload = NULL;
          size_t plen = 0;
          if (qe_record_encode(p, ns_id, &payload, &plen) != 0) {
            st.write_errors++;
            continue;
          }
          uint64_t skey = 0;
          int pr = store_put(store, QE_PERSIST_RECORD_KIND, payload, plen,
                             &skey);
          free(payload);
          if (pr != STORE_OK) {
            st.write_errors++;
            continue;
          }
          st.nodes_saved++;
          if (qe_idx_push(&out, p->key, skey, p->kind) != 0) {
            st.write_errors++;
            free(out.items);
            out.items = NULL;
            out.n = 0;
            break;
          }
        } else {
          QeIdxEntry *e = &existing.items[oi++];
          uint32_t rkind = 0;
          void *payload = NULL;
          size_t plen = 0;
          int gr = store_get(store, e->store_key, &rkind, &payload, &plen);
          int keep = 0;
          if (gr == 1 && rkind == QE_PERSIST_RECORD_KIND && payload != NULL &&
              plen > 0) {
            QePersistNode rec;
            if (qe_record_decode((const unsigned char *)payload, plen, ns_id,
                                 &rec) == 0 &&
                rec.key == e->key && rec.kind == e->kind) {
              keep = 1;
            }
            qe_persist_node_free(&rec);
          }
          free(payload);
          if (keep) {
            if (qe_idx_push(&out, e->key, e->store_key, e->kind) != 0) {
              st.write_errors++;
              free(out.items);
              out.items = NULL;
              out.n = 0;
              break;
            }
          } else if (gr == 0) {
            st.records_stale++;
          } else {
            st.corrupt_records++;
          }
        }
      }
      if (out.n > 1) {
        qsort(out.items, out.n, sizeof(QeIdxEntry), qe_idx_cmp);
      }
      /* The store budget may have evicted older records while writing new
       * snapshot records above; drop index entries whose record is no longer
       * live so the saved index never references an evicted payload. */
      {
        size_t live_n = 0;
        for (size_t i = 0; i < out.n; i++) {
          uint32_t rkind = 0;
          void *payload = NULL;
          size_t plen = 0;
          int gr = store_get(store, out.items[i].store_key, &rkind, &payload,
                             &plen);
          int ok = gr == 1 && rkind == QE_PERSIST_RECORD_KIND &&
                   payload != NULL && plen > 0;
          free(payload);
          if (ok) {
            out.items[live_n++] = out.items[i];
          } else if (gr == 0) {
            st.records_stale++;
          } else {
            st.corrupt_records++;
          }
        }
        out.n = live_n;
      }
      if (out.n > 0 || existing.n > 0 || nsnap > 0 || had_corrupt_index) {
        st.entries_written = (uint64_t)out.n;
        if (qe_idx_encode_write(path_copy, ns_id, out.items, out.n) != 0) {
          st.write_errors++;
          result = -1;
        }
      }
      free(out.items);
    }
    free(existing.items);
  }
  (void)flock(lock_fd, LOCK_UN);
  close(lock_fd);
out:
  for (size_t i = 0; i < nsnap; i++) {
    qe_persist_node_free(&snap[i]);
  }
  free(snap);
  free(path_copy);
  free(lock_copy);
  qe_persist_stats_copy(stats, &st);
  return result;
}
