/* Query engine core: demand-driven memoization with red-green
 * invalidation, early cutoff, input-version tracking, cycle detection,
 * and a multithreaded incremental scheduler.
 *
 * Semantics preserved from the single-threaded prototype:
 *
 *   - a query is a pure function of its inputs (tags + dependency hashes);
 *   - unchanged inputs/dependencies => memoized result reused;
 *   - recomputation that yields the same output hash cuts off propagation
 *     to dependents (early cutoff);
 *   - cycles are detected and reported, never looped on;
 *   - failed computations are never published (no stale value cached);
 *   - results and statistics are deterministic for a given input state.
 *
 * Threading:
 *   - qe_new() creates an engine with one worker (the calling thread); all
 *     existing single-threaded call sites keep working unchanged.
 *   - qe_new_threads(n) creates a persistent POSIX thread pool of n workers
 *     (n >= 1; the caller participates as one of the workers during
 *     qe_eval_roots). Node states, the intern table, input versions, and
 *     wait/cycle bookkeeping are protected by one mutex + condition variable.
 *   - Query bodies execute without the database lock held. Dependencies are
 *     evaluated recursively by the owning worker; other workers needing the
 *     same node wait on the condition variable and then validate/count it as
 *     a hit, matching sequential evaluation.
 *   - A cross-thread wait-for cycle is detected from the per-worker wait
 *     chain before blocking, fails the waiter, and propagates failure, so
 *     parallel evaluation never deadlocks on cyclic graphs.
 *   - qe_set_input may be called between evaluations; changing inputs while
 *     an evaluation is running is memory-safe but that in-flight evaluation
 *     may observe a mix of old/new versions (no snapshot isolation yet).
 *   - qe_free must not race with active evaluations on the engine.
 */
#ifndef LANG_QE_H
#define LANG_QE_H

#include <stddef.h>
#include <stdint.h>

typedef struct Qe Qe;

/* Query key: content-derived 64-bit id (file hash, DefId, ...). */
typedef uint64_t QeKey;

/* Query function. Inside the body, call qe_dep() to obtain dependency
 * values (recording the dependency) and qe_input() to depend on a tag's
 * current version. Returns the query's output hash. */
typedef uint64_t (*QeQueryFn)(Qe *q, void *ud);

/* A root query request for qe_eval_roots(). */
typedef struct {
  QeKey key;
  QeQueryFn fn;
  void *ud;
} QeRequest;

typedef struct {
  uint64_t hits;          /* valid memo entries reused */
  uint64_t recomputed;    /* query bodies executed */
  uint64_t early_cutoffs; /* recomputations with unchanged output hash */
  uint64_t cycle_errors;  /* cycles detected */
  uint64_t max_depth;     /* deepest dependency stack observed */
} QeStats;

/* Create/destroy an engine. qe_new() uses a single worker (calling thread). */
Qe *qe_new(void);
/* Create an engine with a pool of `nthreads` workers (0 is treated as 1). */
Qe *qe_new_threads(uint32_t nthreads);
void qe_free(Qe *q);

/* Configured worker count. */
uint32_t qe_threads(const Qe *q);

/* Reset statistics counters (node cache is kept). */
void qe_stats_reset(Qe *q);
QeStats qe_stats(const Qe *q);

/* Mix a value into a deterministic 64-bit hash (splitmix64 finalizer). */
uint64_t qe_mix(uint64_t x);
/* Combine two hashes deterministically. */
uint64_t qe_combine(uint64_t a, uint64_t b);

/* Evaluate a query, recomputing only if inputs/dependencies changed.
 * Returns the cached or newly computed output hash. If a cycle is hit,
 * increments cycle_errors and returns 0 without recursing forever. */
uint64_t qe_get(Qe *q, QeKey key, QeQueryFn fn, void *ud);

/* Evaluate `n` root requests, possibly in parallel on the engine's worker
 * pool. Independent roots run concurrently; shared dependencies are computed
 * exactly once. Results are written to out_hashes[i] (if out_hashes != NULL)
 * and duplicate the sequential qe_get results/statistics for the same input
 * state. cycle_hit reflects whether any root in this batch hit a cycle.
 *
 * Returns the number of roots that failed (0 means all roots succeeded); a
 * failed root's entry in out_hashes is 0. */
uint64_t qe_eval_roots(Qe *q, const QeRequest *roots, size_t n,
                       uint64_t *out_hashes);

/* Inside a query body: depend on `key` (evaluating it on demand) and return
 * its current output hash. Equivalent to qe_get; named separately for
 * clarity at call sites. */
uint64_t qe_dep(Qe *q, QeKey key, QeQueryFn fn, void *ud);

/* Inside a query body: read input tag `tag` and record a dependency on its
 * current version. Returns the tag's current version (0 if never set). */
uint64_t qe_input(Qe *q, uint32_t tag);

/* Bump an input tag's version (source changed). Nodes that recorded the
 * tag become stale on next evaluation. */
void qe_set_input(Qe *q, uint32_t tag, uint64_t version);

/* True if the last qe_get/qe_eval_roots hit a cycle. */
int qe_cycle_hit(const Qe *q);

#endif /* LANG_QE_H */
