# Query Engine — Multithreaded Incremental Scheduler

Implementation: `src/query/qe.h`, `src/query/qe.c`; tests:
`tests/unit/test_query.c`. This is the Phase 1 query core and its parallel
scheduler; the full plan is in `../plan/04-compiler.md` (sections 2.1-2.4).

## Semantics

1. **Queries are pure functions of hashed inputs.**
   - `qe_input(q, tag)` reads the current version of an external input
     (a file/source hash, flag, compiler identity) and records a dependency
     on that version.
   - `qe_dep(q, key, fn, ud)` evaluates a dependency node on demand and
     records a dependency on its **output hash** (not just its key).
2. **Memoization / red-green validation.** `qe_get` checks a node's
   validity by comparing recorded input versions and dependency output
   hashes recursively; valid nodes are returned without running the body
   (`hits`). Invalid nodes are recomputed.
3. **Early cutoff.** If a recomputed node produces the same output hash as
   before (`early_cutoffs`), dependents validate as clean and are not
   recomputed.
4. **Cycle detection.** Re-entering a node that is actively running on the
   same worker is a cycle. A worker about to block on a node owned by
   another worker first checks the wait-for chain for a cycle. Cycles
   increment `cycle_errors`, set `cycle_hit`, fail the participating root
   and **never publish** failed nodes (`NODE_FAILED`, dependency lists
   cleared). Evaluation always terminates, including cross-thread cycles.
5. **Deterministic hashing.** `qe_mix` (splitmix64 finalizer) and
   `qe_combine` give stable 64-bit ids independent of ASLR/run.
6. **Deterministic parallel results.** For a fixed input state, evaluating
   the same root set with `qe_eval_roots` on one worker or many produces
   identical output hashes and identical `recomputed`/`hits`/
   `early_cutoffs`/`max_depth` statistics. Shared nodes are computed once;
   other workers that wanted them wait, then validate/count them as hits,
   matching the sequential order.

## API surface (`qe.h`)

```c
QeKey qe_mix(uint64_t x);
QeKey qe_combine(uint64_t a, uint64_t b);

Qe *qe_new(void);                       /* one worker (calling thread) */
Qe *qe_new_threads(uint32_t nthreads);  /* persistent pool of n threads */
void qe_free(Qe *q);
uint32_t qe_threads(const Qe *q);

void qe_stats_reset(Qe *q);
QeStats qe_stats(const Qe *q);

typedef struct { QeKey key; QeQueryFn fn; void *ud; } QeRequest;

uint64_t qe_get(Qe *q, QeKey key, QeQueryFn fn, void *ud);
uint64_t qe_eval_roots(Qe *q, const QeRequest *roots, size_t n,
                       uint64_t *out_hashes);
uint64_t qe_dep(Qe *q, QeKey key, QeQueryFn fn, void *ud);
uint64_t qe_input(Qe *q, uint32_t tag);
void qe_set_input(Qe *q, uint32_t tag, uint64_t version);
int qe_cycle_hit(const Qe *q);
```

`qe_eval_roots` returns the number of failed roots (`0` means all succeeded);
a failed root's output slot is `0`. `qe_new()` keeps the original
single-threaded behavior (no threads are spawned); `qe_new_threads(n)` creates
`n - 1` background workers and the calling thread participates as the `n`-th
worker while inside `qe_eval_roots`. Batches are serialized by a per-engine
session mutex; separate `qe_get` calls from other threads can still cooperate
on the shared node table.

## Scheduler design

### Node states and ownership

Each node has a state protected by the engine mutex `q->mu`:

| State | Meaning |
| --- | --- |
| `NODE_UNCOMPUTED` | Key interned, body never run successfully. |
| `NODE_RUNNING` | Owned by one `QeCtx` (worker context), either validating a cached result or executing the body. |
| `NODE_DONE` | Published result: `hash`, dependency list, input versions. |
| `NODE_FAILED` | Last attempt failed (cycle/dependency failure); deps/inputs cleared and no value published. Next request recomputes it. |

Nodes are referenced by index; `q->nodes` may be reallocated by another
worker interning a new key, so no `Node *` is held across a lock release.
All table growth, interning, lookup, dependency/input recording, and state
transitions happen under `q->mu`.

### Running a node (`eval_node`)

1. Lock `q->mu` and inspect the node state.
2. `NODE_RUNNING` owned by the same context: cycle failure. Owned by another
   context: check `would_deadlock_locked` along the owner's
   `waiting_node -> owner` chain; if it reaches the current context, record a
   cycle failure instead of blocking. Otherwise set `waiting_node`, wait on
   `q->cond` (releasing the mutex), and retry on wakeup.
3. `NODE_DONE`: mark the node `NODE_RUNNING` (claimed by this context), release
   the mutex, and validate recorded input versions and dependencies. A
   dependency is evaluated recursively via `eval_node`, so dirty subgraphs
   recompute bottom-up and unchanged hashes implement early cutoff. On
   success restore `NODE_DONE`, increment `hits`, broadcast `q->cond`. On
   failure keep ownership and fall through to recompute with the old hash
   remembered.
4. `NODE_UNCOMPUTED`, or `NODE_FAILED` seen without having waited on it:
   mark `NODE_RUNNING`, clear dependency/input lists, and execute the body.
   A waiter that wakes to see `NODE_FAILED` propagates failure to its own
   root instead of retrying the failed node.
5. Body execution: push the node onto the worker's context stack (the top is
   the current parent for `qe_dep`/`qe_input` recording and depth), increment
   `recomputed`, update `max_depth`, release `q->mu`, and call `fn`. Query
   bodies run with no database lock held. On completion re-lock, publish
   `NODE_DONE` (or `NODE_FAILED` if the context recorded a failure), count
   early cutoff if the hash is unchanged from a previously computed value,
   and broadcast `q->cond`.

### Waiting and cycle handling

Waiters sleep on a single condition variable `q->cond` (broadcast on every
publish/failure transition); there is no busy spinning and no work stealing
inside a single root's body. The wait-for graph is a chain per worker context
(`waiting_node` points at a `NODE_RUNNING` node whose `owner` is another
context); following it under `q->mu` is O(number of waiting workers). When a
cycle is found, the checking worker fails immediately, its node finishes as
`NODE_FAILED`, and wakeups propagate failure to everyone waiting on the
cycle. Cycle failures never publish a value.

### Pool lifecycle

`qe_new_threads(n)` initializes mutexes/condition variables and creates
`n - 1` persistent workers. `qe_eval_roots` publishes a batch descriptor
(`roots`, `out_hashes`, atomic-under-mutex `job_next` / `job_remaining`),
broadcasts `job_cv`, and the caller helps claim and execute roots; workers
broadcast `done_cv` when the last root completes. `qe_free` signals shutdown,
joins workers, frees per-node dependency/input arrays, and destroys
synchronization objects. The caller must not free an engine while another
thread is evaluating on it.

### Statistics and atomicity

Public stats are read without the engine lock, so each counter is a C11
`_Atomic uint64_t`; updates use relaxed atomics (`max_depth` only updated
under the mutex). `qe_stats_reset` takes the mutex and clears all counters.
`qe_cycle_hit` reads an atomic flag reset at the start of each `qe_get` /
`qe_eval_roots` batch and set on any detected cycle (including cross-thread
ones).

### Input changes / cancellation semantics

`qe_set_input` takes the engine mutex, so it is memory-safe with concurrent
evaluation (no realloc/use-after-free races in the input table). Semantics:

- An input change between evaluations invalidates affected nodes on the next
  evaluation, as before.
- Changing an input **while** an evaluation is in flight gives that in-flight
  evaluation no snapshot isolation: some nodes may read the old version and
  others the new version. Results of that race are unspecified but always
  memory-safe; the next evaluation revalidates against the latest versions.
- There is no generation-based cooperative cancellation yet. A future
  scheduler can abort stale work when an input generation changes; the node
  state machine and per-root failure flag already support unpublishing
  cancelled nodes.

## Complexity and expected use

- Cold evaluation of a reachable subgraph with `V` nodes and `E` dependency
  edges is O(V + E) query body work plus O(V + E) validation bookkeeping.
- Warm validation is O(E) (recursive dependency validation), with no body
  execution; shared DONE nodes serialize validation across threads so the
  counted hits match sequential evaluation.
- Recomputation happens only for nodes whose transitive inputs/deps changed;
  early cutoff stops propagation at unchanged hashes.
- Parallelism comes from independent roots (parse of different files, check of
  different items, generic instantiations, tests) executing on the pool.
  Dependent work inside one root evaluates recursively on the owning worker.

## Remaining limitations and next steps

1. **Coarse synchronization / no helping**: one engine mutex and one
   broadcast condition variable guard the node table; waiters do not help run
   the awaited node and shared-node validation is serialized. Sharded
   interners, per-node futex/condvar waiters, and work-stealing deques are
   future work.
2. **Root-level parallelism only**: a single root's independent children are
   evaluated recursively by one thread (each body calls `qe_dep` sequentially)
   unless they are also separate roots or another worker is already computing
   them. A future version can schedule ready dependencies onto the pool.
3. **Cycle error count granularity**: a concurrent cycle may be detected once
   (and propagated to waiters) or independently by multiple roots, so
   `cycle_errors` for cyclic graphs can differ between thread counts; the
   invariant is `>= 1` per cyclic evaluation and no deadlock/unpublished
   value. Acyclic deterministic graphs match exactly.
4. **No persistent store yet**: content-addressed coding of node results
   `(key, kind, version, hash, deps, inputs, payload)`, open-addressing index,
   append log, compaction, crash-safe atomic rename, bounded decoders, and
   corruption tests remain Phase 1 work item 2.
5. **Key derivation and change classification**: `FileId`, `DefId`/`ItemMap`,
   generic instance keys, body/signature/type/import/flags change classes and
   interface hashes are future work (plan section 2.1).
6. **Daemon/LSP cancellation and priority**: revision generations,
   interactive priority, and store reuse remain future work (plan section 2.4).
