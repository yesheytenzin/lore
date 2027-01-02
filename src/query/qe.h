/* Query engine core: demand-driven memoization with red-green
 * invalidation, early cutoff, input-version tracking, cycle detection,
 * and a work-stealing multithreaded incremental scheduler with
 * help-on-wait, cooperative cancellation, preview and priorities.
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
 *     qe_eval_roots). Each worker owns a work queue ordered by
 *     (priority, request index); workers claim their highest-priority local
 *     task or steal the globally most urgent task from another worker's
 *     queue. A worker blocked on a node owned by another worker first helps
 *     by stealing/running a pending root task before sleeping. Node states,
 *     the intern table, input versions, and wait/cycle bookkeeping are
 *     protected by the engine mutex plus per-queue locks.
 *   - Query bodies execute without the database lock held. Dependencies are
 *     evaluated recursively by the owning worker; other workers needing the
 *     same node wait (helping pending root tasks while blocked) and then
 *     validate/count it as a hit, matching sequential evaluation.
 *   - A cross-thread wait-for cycle is detected from the per-worker wait
 *     chain before blocking, fails the waiter, and propagates failure, so
 *     parallel evaluation never deadlocks on cyclic graphs.
 *   - qe_cancel()/qe_cancel_key() are cooperative: unstarted roots are
 *     skipped, in-flight bodies may poll qe_cancel_requested(), and
 *     cancelled nodes are never published. The next evaluation starts
 *     uncancelled.
 *   - qe_preview_roots() evaluates roots against a private snapshot of
 *     inputs and published results without mutating the engine cache/stats.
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
struct Store;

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
  /* Query metadata persisted with the node. `kind` classifies the query
   * (module check, LSP summary, ...) and `version` identifies the query
   * implementation/output schema. Loaded metadata is reused only when both
   * match the request; otherwise the node is invalidated and recomputed. */
  uint32_t kind;
  uint64_t version;
} QeRequest;

typedef struct {
  uint64_t hits;          /* valid memo entries reused */
  uint64_t recomputed;    /* query bodies executed */
  uint64_t early_cutoffs; /* recomputations with unchanged output hash */
  uint64_t cycle_errors;  /* cycles detected */
  uint64_t max_depth;     /* deepest dependency stack observed */
  /* Scheduling/cancellation receipts (timing-dependent in parallel runs;
   * the core evaluation fields above stay deterministic for acyclic graphs).
   */
  uint64_t cancelled;     /* roots cancelled (no value produced) */
  uint64_t steals;        /* root tasks claimed from another worker queue */
  uint64_t help_waits;    /* blocked waits that attempted help-on-wait */
  uint64_t help_tasks;    /* root tasks executed by help-on-wait */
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

/* Same as qe_get with explicit node kind/version metadata. */
uint64_t qe_get_meta(Qe *q, QeKey key, uint32_t kind, uint64_t version,
                     QeQueryFn fn, void *ud);

/* Evaluate `n` root requests, possibly in parallel on the engine's worker
 * pool. Independent roots run concurrently; shared dependencies are computed
 * exactly once. Results are written to out_hashes[i] (if out_hashes != NULL)
 * and duplicate the sequential qe_get results/statistics for the same input
 * state. cycle_hit reflects whether any root in this batch hit a cycle.
 *
 * Returns the number of roots that did not produce a value (failed, cyclic or
 * cancelled); a failed root's entry in out_hashes is 0. */
uint64_t qe_eval_roots(Qe *q, const QeRequest *roots, size_t n,
                       uint64_t *out_hashes);

/* Same as qe_eval_roots with optional per-root scheduling priorities:
 * `priorities[i]` is the priority of root i (NULL means all 0). Lower numeric
 * values are more urgent; equal priorities break ties by request index. The
 * scheduler claims tasks in deterministic (priority, index) order while
 * still allowing work stealing; priorities never change query results or
 * core statistics. */
uint64_t qe_eval_roots_prio(Qe *q, const QeRequest *roots,
                            const uint32_t *priorities, size_t n,
                            uint64_t *out_hashes);

/* Preview evaluation: snapshots current inputs and published results and
 * evaluates `roots` on a private copy, writing the same out_hashes as
 * qe_eval_roots would. The engine's cache, statistics, cancellation state
 * and node ownership are not modified; query bodies still run on the
 * temporary engine and must not retain the Qe* passed to them.
 * Returns the number of roots that did not produce a value. */
uint64_t qe_preview_roots(Qe *q, const QeRequest *roots, size_t n,
                          uint64_t *out_hashes);

/* Inside a query body: depend on `key` (evaluating it on demand) and return
 * its current output hash. Equivalent to qe_get; named separately for
 * clarity at call sites. */
uint64_t qe_dep(Qe *q, QeKey key, QeQueryFn fn, void *ud);
/* Same as qe_dep with explicit node kind/version metadata. */
uint64_t qe_dep_meta(Qe *q, QeKey key, uint32_t kind, uint64_t version,
                     QeQueryFn fn, void *ud);

/* Mark a published node invalid so its next evaluation recomputes it (old
 * hash is still used for early-cutoff accounting if the result is unchanged).
 * Used when an optional payload beside the query graph is missing/corrupt. */
void qe_invalidate(Qe *q, QeKey key);

/* Inside a query body: mark the current node failed so its result is never
 * published; returns 0 from the root. Cancellation/failure propagation still
 * works normally. */
void qe_fail_current(Qe *q);

/* Inside a query body: read input tag `tag` and record a dependency on its
 * current version. Returns the tag's current version (0 if never set). */
uint64_t qe_input(Qe *q, uint32_t tag);

/* Bump an input tag's version (source changed). Nodes that recorded the
 * tag become stale on next evaluation. */
void qe_set_input(Qe *q, uint32_t tag, uint64_t version);

/* True if the last qe_get/qe_eval_roots hit a cycle. */
int qe_cycle_hit(const Qe *q);

/* Cooperative cancellation of the active evaluation (all roots) or of one
 * key in the active evaluation. Safe from another thread or from inside a
 * query body. Unstarted roots are skipped; in-flight bodies can poll
 * qe_cancel_requested() to return early; cancelled results are never
 * published. The next top-level evaluation starts uncancelled. */
void qe_cancel(Qe *q);
void qe_cancel_key(Qe *q, QeKey key);

/* Inside a query body: true if the current evaluation or node was cancelled. */
int qe_cancel_requested(Qe *q);

/* True if cancellation was requested/observed during the last top-level
 * evaluation (reset at the start of each top-level qe_get/qe_eval_roots). */
int qe_cancel_hit(const Qe *q);

/* ---- persistent query node metadata graph --------------------------- */

/* Durable node records store (key, kind, version, hash, deps, inputs) in the
 * content-addressed Store under the attached namespace. A checksummed index
 * file in the store directory maps node keys to store record keys. Load
 * validates every record (namespace, schema, sorting, key/kind match, Store
 * SHA-256 digest) and drops corrupt/stale entries before accepting any result;
 * save merges validated existing entries with the current DONE nodes and
 * replaces the index atomically. The graph is validation metadata only: a
 * caller that needs an output payload must validate/reload it separately and
 * invalidate the node when the payload is absent or disagrees. */
typedef struct QePersistStats {
  uint64_t nodes_loaded;    /* valid node records applied to the engine */
  uint64_t records_valid;   /* valid node records read during load */
  uint64_t nodes_saved;     /* node records successfully stored by save */
  uint64_t records_stale;   /* index entries whose store record was missing */
  uint64_t corrupt_records; /* malformed/mismatched record payloads */
  uint64_t corrupt_index;   /* corrupt/unsupported index files detected */
  uint64_t entries_written; /* entries in the last written index */
  uint64_t write_errors;    /* I/O or store failures during save */
} QePersistStats;

/* Attach `store` for persistence under `namespace_id` (non-empty). The Qe
 * engine borrows the Store pointer; detach/free Qe before closing the Store.
 * Returns 0 on success, negative on invalid arguments/OOM. */
int qe_persist_attach(Qe *q, struct Store *store, const char *namespace_id);
void qe_persist_detach(Qe *q);

/* Load validated node metadata. Corrupt index/record data is counted and
 * ignored (never trusted), returning 0; negative only on fatal I/O/OOM. */
int qe_persist_load(Qe *q, QePersistStats *stats);

/* Persist current DONE nodes and merge with validated existing entries.
 * Returns 0 on success (possibly with write_errors > 0 when a record/index
 * write failed) or negative when not attached/OOM. */
int qe_persist_save(Qe *q, QePersistStats *stats);

#endif /* LANG_QE_H */
