# Query Engine — Work-Stealing Incremental Scheduler

Implementation: `src/query/qe.h`, `src/query/qe.c`; tests:
`tests/unit/test_query.c` (also compiled and run under ThreadSanitizer by
`tests/runtime/test_tsan.py`). This is the Phase 1 query core and its
work-stealing parallel scheduler; the full plan is in `../plan/04-compiler.md`
(sections 2.1-2.4).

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
   the same root set with `qe_eval_roots` / `qe_eval_roots_prio` on one
   worker or many produces identical output hashes and identical
   `recomputed`/`hits`/`early_cutoffs`/`max_depth` statistics. Shared nodes
   are computed once; other workers that wanted them wait, then
   validate/count them as hits, matching the sequential order. Priority
   values only choose task claim order and never change results or those
   core statistics.
7. **Cooperative cancellation.** `qe_cancel(q)` cancels the active
   evaluation as a whole; `qe_cancel_key(q, key)` cancels one key in the
   active evaluation. Unstarted roots/tasks are skipped, in-flight bodies
   may poll `qe_cancel_requested(q)` and return early, and a cancelled node
   is never published (`NODE_FAILED` with `failed_cancelled`). Roots that do
   not produce a value are counted in `cancelled` and in the failure return
   of `qe_eval_roots*`; their output hash slot is `0`. Results already
   published before cancellation remain valid cache entries. The next
   top-level evaluation starts uncancelled (cancellation is scoped to one
   evaluation epoch).
8. **Preview.** `qe_preview_roots` snapshots current inputs and published
   `NODE_DONE` results under the engine lock, evaluates the requested roots
   on a private single-worker engine seeded with that snapshot, and returns
   the same hashes/failures as a real evaluation. It does not mutate the
   source engine's node cache, statistics, cancellation state, or ownership.
   Query bodies run on the private engine and must not retain the `Qe *`
   pointer they receive.
9. **Deterministic priority.** `qe_eval_roots_prio` takes one priority per
   root (lower value = more urgent; `NULL` means all `0`). Tasks are ordered
   by `(priority, root index)`; each worker queue is sorted in that order and
   the scheduler always claims the globally smallest remaining rank. Thus
   claim order is deterministic even with several workers, while an idle or
   blocked worker steals the next queued task from another worker's queue.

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
uint64_t qe_get_meta(Qe *q, QeKey key, uint32_t kind, uint64_t version,
                     QeQueryFn fn, void *ud);
uint64_t qe_eval_roots(Qe *q, const QeRequest *roots, size_t n,
                       uint64_t *out_hashes);
uint64_t qe_eval_roots_prio(Qe *q, const QeRequest *roots,
                            const uint32_t *priorities, size_t n,
                            uint64_t *out_hashes);
uint64_t qe_preview_roots(Qe *q, const QeRequest *roots, size_t n,
                          uint64_t *out_hashes);
uint64_t qe_dep(Qe *q, QeKey key, QeQueryFn fn, void *ud);
uint64_t qe_dep_meta(Qe *q, QeKey key, uint32_t kind, uint64_t version,
                     QeQueryFn fn, void *ud);
void qe_invalidate(Qe *q, QeKey key);
void qe_fail_current(Qe *q);

int qe_persist_attach(Qe *q, Store *store, const char *namespace_id);
void qe_persist_detach(Qe *q);
int qe_persist_load(Qe *q, QePersistStats *stats);
int qe_persist_save(Qe *q, QePersistStats *stats);
uint64_t qe_input(Qe *q, uint32_t tag);
void qe_set_input(Qe *q, uint32_t tag, uint64_t version);
int qe_cycle_hit(const Qe *q);
void qe_cancel(Qe *q);
void qe_cancel_key(Qe *q, QeKey key);
int qe_cancel_requested(Qe *q);
int qe_cancel_hit(const Qe *q);
```

`QeRequest` carries optional `kind` and `version` node metadata; `qe_get`/
`qe_dep` use `(0, 0)` while `qe_get_meta`/`qe_dep_meta` carry explicit query
identity. Loaded node metadata is reused only when the requested kind and
version match; a mismatch invalidates the node. `qe_invalidate` forces the
next evaluation to recompute a published node while keeping its old hash for
early-cutoff accounting (used when an external payload is missing or corrupt),
and `qe_fail_current` lets a query body refuse publication (for example when a
cancelled LSP parse returns no summary), leaving no stale value cached.

`QeStats` contains the core deterministic counters `hits`, `recomputed`,
`early_cutoffs`, `cycle_errors`, `max_depth`, plus scheduling/receipt
counters `cancelled` (roots cancelled), `steals` (root tasks claimed from
another worker's queue), `help_waits` (blocked waits that attempted
help-on-wait), and `help_tasks` (root tasks executed by help-on-wait). The
receipt counters are timing-dependent under parallel execution.

`qe_eval_roots*` returns the number of roots that did not produce a value
(failed, cyclic, or cancelled); a failed root's output slot is `0`.
`qe_new()` keeps the original single-threaded behavior (no threads are
spawned); `qe_new_threads(n)` creates `n - 1` background workers and the
calling thread participates as the `n`-th worker (queue id `0`) while inside
`qe_eval_roots*`. Batches are serialized by a per-engine session mutex;
separate `qe_get` calls from other threads can still cooperate on the shared
node table.

## Scheduler design

### Node states and ownership

Each node has a state protected by the engine mutex `q->mu`:

| State | Meaning |
| --- | --- |
| `NODE_UNCOMPUTED` | Key interned, body never run successfully. |
| `NODE_RUNNING` | Owned by one `QeCtx` (worker context), either validating a cached result or executing the body. |
| `NODE_DONE` | Published result: `hash`, dependency list, input versions. |
| `NODE_FAILED` | Last attempt failed (cycle/dependency failure/cancellation); deps/inputs cleared and no value published. `failed_cancelled` distinguishes cancellation propagation. Next request recomputes it. |

Nodes also carry an atomic `cancel_epoch` compared to the current
evaluation's epoch. Nodes are referenced by index; `q->nodes` may be
reallocated by another worker interning a new key, so no `Node *` is held
across a lock release. All table growth, interning, lookup,
dependency/input recording, and state transitions happen under `q->mu`.

### Work-stealing pool

`qe_eval_roots*` with `N > 1` and `nthreads > 1` builds a deterministic
ordered task list (sorted by `(priority, root index)`), assigns ranks
round-robin to `nthreads` per-worker queues, and publishes the batch with a
monotonic `job_gen`. Each queue is a sorted array with a mutex and an atomic
`front` rank. Workers claim by locking the queue that currently has the
globally smallest front rank and verifying that rank is still the minimum,
so the claimed root sequence is the deterministic rank order even while
tasks are stolen across worker queues. A claim from a queue other than the
claiming worker's id increments `steals`. Queues and batch descriptors are
freed only after all tasks complete and every worker that entered the batch
has released its claim reference (`claim_refs`), so late idle workers can
never touch a recycled batch.

### Help-on-wait

When `eval_node` finds its target `NODE_RUNNING` on another context, it first
checks the wait-for chain for a cross-thread cycle, then marks
`waiting_node`, releases `q->mu`, and calls `try_help_task` if it is itself
executing a pooled batch task. Help-on-wait claims the next globally most
urgent pending root task and executes it synchronously with a nested
`QeCtx` (inheriting the batch epoch and `job_epoch`, bounded to depth 8)
before rechecking the awaited node. This keeps a pool with a blocked root
from idling when independent roots are pending; it does not execute the
awaited node body twice. If no stealable task exists, the waiter sleeps on
`q->cond` until a publish/failure transition (or cancellation wakeup).
`help_waits` counts help attempts; `help_tasks` counts stolen tasks actually
run by a blocked waiter.

### Cancellation and epochs

Each top-level evaluation gets a monotonically increasing `eval_epoch` and
records the current global `a_cancel_epoch` as its baseline. `qe_cancel`
increments `a_cancel_epoch` (under the engine lock) and broadcasts `q->cond`
so sleepers wake and observe cancellation; `qe_cancel_key` stores the target
key's `cancel_epoch = eval_epoch` on the node, or appends `(key, epoch)` to a
pending-cancel list applied when a not-yet-interned key is first interned.
Every context checks the global epoch and its node's epoch before running,
before publishing a validation hit, and before publishing a body result;
cancelled nodes become `NODE_FAILED` with `failed_cancelled` so waiters
propagate cancellation. `qe_cancel_requested` (usable inside bodies) checks
the context token plus the current node's `cancel_epoch`. `qe_cancel_hit`
reports whether the last top-level evaluation requested or observed
cancellation.

### Preview

`qe_preview_roots` copies input versions and every `NODE_DONE` node
(key/function/user-data, hash, dependency list, input list) under `q->mu`
into a temporary one-worker engine, then runs `qe_eval_roots` there. Warm
subgraphs validate as hits on the copy, dirty subgraphs recompute on the
copy, and the source engine's cache and counters stay untouched. Preview
costs O(V + E) copying for the engine snapshot and is intentionally not a
parallel substitute for real evaluation.

### Pool lifecycle

`qe_new_threads(n)` initializes mutexes/condition variables and creates
`n - 1` persistent workers. Workers wait for a new `job_gen`, join the batch
under `q->mu` by incrementing `claim_refs`, claim/execute tasks, and park
until the next batch or shutdown. The caller helps claim and execute roots,
waits on `done_cv` for `job_remaining == 0`, then waits for all workers to
release claim references before clearing queues. `qe_free` signals shutdown,
joins workers, frees per-node dependency/input arrays, cancellation state,
batch queues, and synchronization objects. The caller must not free an
engine while another thread is evaluating on it.

### Statistics and atomicity

Public stats are read without the engine lock, so each counter is a C11
`_Atomic uint64_t`; updates use relaxed atomics (`max_depth` is updated with
an atomic load/store). `qe_stats_reset` takes the mutex and clears all
counters. `qe_cycle_hit` and `qe_cancel_hit` read atomic flags reset at the
start of each top-level `qe_get` / `qe_eval_roots*` batch.

### Input changes

`qe_set_input` takes the engine mutex, so it is memory-safe with concurrent
evaluation (no realloc/use-after-free races in the input table). An input
change between evaluations invalidates affected nodes on the next
evaluation. Changing an input **while** an evaluation is in flight gives
that evaluation no snapshot isolation: some nodes may read the old version
and others the new version. Results of that race are unspecified but always
memory-safe; the next evaluation revalidates against the latest versions.
Use `qe_cancel` plus a fresh evaluation for the LSP-style "stale work"
pattern, or `qe_preview_roots` to evaluate against a fixed snapshot without
publishing.

## Complexity and expected use

- Cold evaluation of a reachable subgraph with `V` nodes and `E` dependency
  edges is O(V + E) query body work plus O(V + E) validation bookkeeping.
- Warm validation is O(E) (recursive dependency validation), with no body
  execution; shared DONE nodes serialize validation across threads so the
  counted hits match sequential evaluation.
- Task claiming scans the `W` per-worker queue front headers (O(W)) and locks
  the winning queue; for compiler module counts this is negligible compared
  to parse/check bodies. Workers block on a condition variable rather than
  spinning, and steal/help only when there is pending root work.
- Recomputation happens only for nodes whose transitive inputs/deps changed;
  early cutoff stops propagation at unchanged hashes.
- Parallelism comes from independent roots (parse of different files, check
  of different modules/items, generic instantiations, tests) executing on the
  pool; blocked workers also help with pending roots, while a single root's
  independent dependencies are still evaluated by its owning worker
  recursively.

## Persistent query node metadata graph

`qe_persist_attach(q, store, namespace)` binds an engine to a content-
addressed `Store` (`docs/store.md`) for a namespace. Each `NODE_DONE` node is
persisted as a `Store` record (store kind `16`) containing:

- format magic/version and the 64-bit namespace id (SHA-256 of
  `"LoreQE-NS-v1\n" + namespace`);
- `(key, kind, version, hash)`;
- the sorted dependency list `(dep_key, dep_hash)` with strictly increasing
  keys;
- the sorted input list `(tag, version)` with strictly increasing tags.

A checksummed index file `qe-graph-<namespace-sha256>.idx` in the store
directory maps each node key to its store record key and kind. The index has
a magic/version/namespace header, strictly key-sorted fixed-size entries, and
a trailing SHA-256 over the whole file. Its lock file
`qe-graph-<namespace>.lock` serializes read-modify-write updates across
processes; the index is replaced via a temp file + fsync + atomic rename and
the directory is fsynced. Record payloads and index entries are encoded with
explicit little-endian helpers (no raw structs or host endianness).

**Load/validation.** `qe_persist_load` rejects a corrupt, truncated,
unsupported-version, wrong-namespace, or unsorted index (counted in
`QePersistStats.corrupt_index`, the index is removed for recovery, and no
entries are trusted). For each entry it fetches the record from the store
(full payload SHA-256 verified by `Store`), strictly decodes the bounds-checked
record, verifies namespace/key/kind match and canonical sorting, and only then
installs it as `NODE_DONE` metadata. Missing/corrupt/mismatched entries are
counted (`records_stale`/`corrupt_records`) and dropped. A loaded node has no
query function attached until a request supplies it; if its validation fails
before that, it stays unpublished/invalidated and the dependent body supplies
the function through `qe_dep*`. Validation still re-checks input versions and
recursively validates dependency hashes, so no stale result is returned.

**Save.** `qe_persist_save` snapshots `DONE` non-invalidated nodes under the
engine lock (sorting deps/inputs canonically), takes the graph lock, writes
records with `store_put` in key order, re-validates and retains existing index
entries whose nodes were not in the snapshot, drops stale/corrupt entries, and
atomically writes the key-sorted index. Identical graphs in independent stores
produce byte-identical index files and deterministic record layout. Storage
is only validation metadata: a caller must separately reload/verify any
output payload and call `qe_invalidate` when the payload is absent or
disagrees with the node hash.

Tests in `tests/unit/test_query.c` cover restart reuse with zero recomputation,
dependency/input invalidation and early cutoff from loaded hashes, kind/version
metadata invalidation, corrupt-index recovery, stale-record removal and graph
rewrite, byte-identical deterministic saves, and parallel evaluation followed
by save/load validation.

## Compiler integration (`lang check`, `lang build`)

`src/driver/driver.c` uses `Qe` for the incremental check path. Each
discovered module has a persistent query identity (keyed by canonical path,
collision-resolved deterministically), a 32-byte interface hash, and a
per-module side outcome (diagnostics + interface hash). The query input
version is `SHA-256("LDR-QIN-v1" || content_hash || dep_hash)`, where
`dep_hash` hashes the ordered imports and each imported module's public
interface hash. This keeps the query graph acyclic even for invalid cyclic
imports (which still emit `E0340`) and carries the same dependency slice as
the persistent store's per-file record.

Evaluation (`run_eval_modules`):

1. Discovery reads sources, resolves imports, and materializes cached records
   from the persistent store/memcache as before. Modules known at the start
   of each discovery wave that miss the cache are lexed/parsed in parallel on
   a persistent `LangParPool` (`src/frontend/par.h`; workers = `--jobs N`,
   per-worker deques with local back-pop and cross-worker front-steal,
   `lang_par_pool_steals` receipt), then imports are resolved sequentially in
   module order so module indices, diagnostics, and outputs are identical to
   `--jobs 1`. The single-file linked check path passes the same worker count
   to `lang_program_load_source_jobs`, which pre-parses imported modules in
   parallel waves and consumes them in the original DFS order.
2. All modules are submitted as `qe_eval_roots` on the engine's
   work-stealing worker pool (`lang_check_path_jobs` / `lang check --jobs N`;
   default 1 worker). Query bodies call `module_evaluate` concurrently; each
   body touches only its own module's source/AST/diagnostics and records its
   input via `qe_input`.
3. Unchanged query nodes validate as hits with no body execution. A changed
   leaf whose output interface hash is unchanged increments
   `early_cutoffs` and dependents' input versions remain unchanged, so they
   hit without re-checking. Signature edits change the dependent's input
   version, recompute it, and cut off again when its own public interface is
   unchanged.
4. The scheduling thread applies stored outcomes to the current run's modules,
   updates `files_checked`/`files_cached`, and performs all persistent-store
   writes (`cache_store_result`) and index appends in deterministic discovery
   order. Diagnostics are sorted by file/line/column/code/message, so
   `--jobs 1` and `--jobs N` produce byte-identical JSON/human output.
5. Node metadata `(key, kind=1, version=1, hash, deps, inputs)` is persisted
   in the run store under namespace `driver-modules-v1` and loaded on the next
   check. On a fresh process unchanged modules validate from the persisted
   graph as hits (`query_hits`) and reuse their separately verified
   `CachedRec` payload through the driver index/store; a missing/corrupt
   payload or graph entry calls `qe_invalidate` so the body re-materializes
   the outcome instead of trusting graph metadata alone. Bodies therefore run
   once for newly added/changed modules and take the persistent-store cache
   path (`files_cached`) without re-parsing or re-checking unchanged modules
   when the stored `dep_hash` matches.
6. Parse-result arenas (`src/frontend/ast.c`) grow geometrically (4 KiB
   doubling up to 64 KiB blocks) and recycle freed blocks through a bounded
   shared per-size-class pool, avoiding per-AST 4 KiB-block churn when many
   modules are parsed/freed in parallel. `LangArenaStats` /
   `lang_arena_stats()` expose allocation/reuse/free/pooled/live/peak/
   oversized receipts; `test_arena_lifecycle` covers growth, reuse, and the
   oversized path.
7. Lexer hot-path acceleration (`src/frontend/lexer.c`, `lexer.h`) is
   byte-exact and deterministic. On x86-64 builds the ASCII fast paths use
   SSE2 16-byte vectors as the baseline and an `__attribute__((target("avx2")))`
   runtime-probed 32-byte path when the host reports AVX2; non-x86 or
   non-SSE2 builds compile the portable scalar path. Selection is exposed via
   `lang_lex_set_isa` (`AUTO`/`SCALAR`/`SSE2`/`AVX2`, unsupported requests
   fail closed) and `LANG_LEX_ISA=auto|scalar|sse2|avx2`; an invalid name or
   unsupported request returns an explicit `E0000` instead of silently
   falling back. SIMD covers horizontal space/tab runs, identifier
   continuation bytes, decimal/hex/octal/binary digit runs, and ASCII
   line-comment spans, with scalar tails and bounds checks so no vector load
   reads past the buffer. UTF-8/NUL validation, CRLF/newline column tracking,
   strings/character/escape literals, block comments, interpolation holes,
   and all malformed-input diagnostics remain scalar, so their errors and
   spans are unchanged. The ordered `kKeywords` table (still parsed by
   `spec-check.py`) uses a length-aware binary search instead of a linear
   scan. `LangLexStats` / `lang_lex_stats()` / `lang_lex_stats_reset()` expose
   deterministic atomic counters for buffers/input bytes/tokens, accelerated
   scan bytes split into SIMD versus scalar, per-class scan bytes
   (identifier/number/whitespace/comment), and SSE2/AVX2 block counts.
   `tests/unit/test_frontend.c::test_lexer_simd_parity` compares token struct
   bytes and full diagnostic structs against the scalar reference for edge
   cases, malformed UTF-8/NUL/escape/comment inputs, the lexer fuzz corpus,
   and 240 deterministic seeded fuzz buffers, with scalar/SSE2/AVX2 stats and
   fail-loud `LANG_LEX_ISA` checks. Module-level parallel lexing/parsing still
   runs on the work-stealing `LangParPool` in driver discovery waves and
   loader pre-parse (same deterministic DFS merge and receipts above);
   per-buffer lexing remains single-threaded and unchunked.
   `make -s lexer-bench` (receipt `benchmarks/lexer/results/quick-seed1.json`)
   lexes the 26-file 928,912-byte corpus (24 `stdlib/*.lore`, valid fixture,
   generated synthetic hot file) with identical token hash
   `0x324792e0ef7428b9` under every ISA: scalar 28.71M tok/s (156.86 MB/s),
   SSE2 30.47M tok/s (166.47 MB/s, 1.061x), AVX2 30.38M tok/s (165.98 MB/s),
   auto/AVX2 29.31M tok/s; one 8-pass run scanned 6,021,856 bytes, with
   6,020,640 SIMD / 1,216 scalar-tail bytes on SSE2 (140,448 blocks) and
   6,017,992 SIMD / 3,864 scalar-tail bytes on AVX2 (48,960 blocks) versus
   all-scalar 6,021,856 bytes. Targeted `lang check --no-cache --json` compile
   timing on the 219,856-byte synthetic file (5 runs, shared/noisy host) was
   12.330 ms median scalar vs 12.336 ms auto, i.e. no measurable end-to-end
   compile-time gain at this scale. Limits: no intra-buffer chunked parallel
   lexing, no AVX-512/NEON/SVE paths, no SIMD for strings/comments beyond
   ASCII line-comment spans or UTF-8 validation, and the microbenchmark is
   not a cross-language compile-speed claim.

7. Precompiled stdlib interface/header cache (`src/frontend/precompiled.c`,
   `src/frontend/ast_codec.c`, `docs/build.md`): module parsing in both the
   linked loader (`lang_program_load_*`) and driver `module_parse` attempts a
   verified hit on the deterministic stdlib artifact
   (`build/cache/stdlib-headers.lph` or `LANG_STDLIB_CACHE`) before lex/parse.
   Hits require exact magic/version/compiler SHA-256, payload and entry
   digests, source content SHA-256, AST codec bounds, and a re-computed public
   interface hash; the canonical metadata records exports/types/effects/derive
   markers/import edges. Miss/stale/corrupt/mismatched artifacts fall back to
   source parsing silently, so the `Qe` graph inputs (`LDR-QIN-v1` content +
   dep interface hashes), exact counts, and diagnostics are unchanged;
   `--no-cache` disables both the store/query cache and this header cache for
   `lang check`, and `LANG_STDLIB_CACHE_REPORT` emits deterministic sorted
   hit/miss/stale/corrupt/disabled receipts. Limits: only stdlib lex/parse is
   skipped (merge/check/lowering and runtime C/assembly headers are not
   precompiled), and the artifact is built explicitly by `lang stdlib-cache
   build` / `make stdlib-cache`; `tests/build/test_stdlib_cache.py` covers
   deterministic artifacts, metadata, hit/miss/stale/corrupt/compiler-mismatch
   fallback parity, parallel `--jobs 1/4` determinism, executable byte parity,
   and `--no-cache` equivalence.

Per-call query and parse receipts are exposed through `LangDriverStats`:
`query_hits`, `query_recomputed`, `query_early_cutoffs`, `query_threads`,
`query_cancelled`, `query_steals`, `query_help_waits`, `query_help_tasks`,
`parse_threads`, `parse_waves`, `parse_parallel_modules`, and `parse_modules`.
`tests/unit/test_driver.c::test_query_engine_integration` asserts the exact
counts for cold, warm, body-edit, signature-edit, independent edit, parallel
equivalence across 1/2/3/4/8 workers, repeated cold runs, parallel error
ordering byte equality, cyclic-import cases, and the parallel parse receipts;
`test_loader_parallel_parse` covers the single-file linked loader equivalence
for success, missing imports, and cycles. `tests/unit/test_query.c` covers
work-stealing receipts, deterministic help-on-wait, cancellation (self,
external, key, dependency-key), preview non-mutation, sequential priority
order, and repeated priority-parallel determinism. The CLI tests in
`tests/cli/test_build_cli.py` cover repeated `--jobs` check/build/ir-json
runs, error equivalence, and invalid/trailing `--jobs` flags.

Measurements on the development host (12 logical CPUs, shared/noisy; not a
claim against the 100M/64-core targets): a deterministic 48-file, 21,167-line
Lore package (each module has 440 one-line `pub fn`s and imports the previous
module; `lang check --no-cache --json --jobs N`, 5 fresh processes per worker
count) gave median wall times of 166.24 ms (`--jobs 1`), 143.02 ms
(`--jobs 2`, noisy shared host), 81.26 ms (`--jobs 4`), and 68.23 ms
(`--jobs 8`) — about 2.44x for 8 workers with byte-identical JSON across all
runs. Per-module cold
counts remain deterministic (`files_checked == files_total`); the scheduling
receipts (`steals`, `help_*`) are timing-dependent and are verified by the
unit tests rather than by exact driver counts. Earlier build measurements
(24-module wide tree via `lang build --jobs N`, direct backend `-O0`) were
89.32 ms at `--jobs 1` and 79.96 ms at `--jobs 4` with byte-identical
executables; the new work-stealing parse pool keeps the same deterministic
DFS merge and output bytes.

## Shared source-file query graph (`src/query/source_graph.{h,c}`)

All tooling that reads `.lore` sources shares one persisted source graph
(namespace `source-v1`, store record kind 17). Each canonical source path is a
`Qe` node whose input version is a deterministic stat fingerprint
(dev/ino/mode/size/mtime/ctime nanoseconds + canonical path); the query body
reads the file once, stores its bytes in the content-addressed `Store`
(kind 17, key = first 8 bytes of SHA-256 = the node output hash), and keeps an
in-memory payload copy. A valid node whose store payload is still present
serves the file without a disk read (across processes/commands); missing,
evicted, corrupt, or hash-mismatched payloads increment recovery counters,
invalidate the node, re-read the file, and repair the store. Store budget
(`LANG_CACHE_MAX_BYTES`/`LANG_CACHE_MAX_GB`) evicts source payloads like any
other store payload, and corrupt graph indexes/records are dropped/rebuilt.

The loader exposes a thread-local source read hook so build/emit/test/check
and LSP loader reads go through this graph; CLI `lint`/`fix` activate it for
the whole command (imports reused across all lint/fix passes instead of being
re-read from disk each pass), the check driver borrows its run store for
module source reads, and LSP sessions share a source graph bound on both
foreground and background diagnostic threads with their summary store. Build
and emit root source reads use the same active graph; `--no-cache` disables
it with the rest of the cache. The graph is an optimization only: identical
source bytes are returned on every hit/miss/recovery path.

## LSP reuse (`src/lsp`)

The stdio LSP server shares one per-session `Qe` engine for workspace-index
summary queries (kind `1`, version `1`), keyed by a deterministic hash of the
canonical path and dependent on a SHA-256 input version of path + source
content hash + query version. Nodes persist in a `Store` under the configured
cache directory (namespace `lsp-summary-v1`) alongside the checksummed summary
payload files; repeated requests validate as query hits, and process restart
reuses the validated disk summary only when its output hash matches the
persisted node hash. Missing/corrupt/mismatched payloads invalidate the node
and the query body rebuilds the summary. The same store holds the shared
`source-v1` graph above (bound by both foreground and background diagnostic
sessions); store and summary-disk budgets are enforced from
`LANG_CACHE_MAX_BYTES`/`LANG_CACHE_MAX_GB` (LRU summary-file eviction keeps
results identical after eviction), and document edits carry per-session
revision generations so stale background results are dropped. The LSP also
keeps:

- Session-owned module parse cache keyed by canonical path/URI + SHA-256
  content hash (LRU-bounded, ref-counted ASTs), and workspace-index summaries
  keyed by canonical path + content hash (symbols/signatures/spans/kinds and
  import segments, LRU-bounded).
- Optional disk summary cache (`LANG_LSP_CACHE=DIR`, or workspace
  `<root>/.lang/lsp-cache`; `off` disables) with per-path checksummed files
  written atomically; content-hash mismatch is a normal stale miss, corrupt
  payloads log to stderr, are removed, recomputed, and rewritten. Query graph
  index/record corruption and stale index entries are likewise logged, dropped,
  recomputed, and rewritten by the next save.
- Deterministic invalidation: every request re-reads/hashes disk imports;
  `didOpen`/`didChange`/`didClose` drop entries for that path; open overlays
  override disk and closing reverts to disk. Same content yields the same
  deterministic protocol output cold or warm, and no unsolicited messages are
  emitted.
- Cancellation checkpoints inside workspace indexing, semantic tokens,
  references, completion/signature loops, formatter token/item loops, the
  lexer (periodic UTF-8 validation + token loop), parser (module/block item
  loops), and lint traversal (`lang_lint_findings_overlay_cancellable`);
  background diagnostic snapshots inherit the job cancellation flag and
  source graph. Full type-checking (`sema`) remains a single boundary call.

Limits: the summary index uses a per-session persisted `Qe` graph for
summary queries; per-definition dependency nodes and sema-level cancellation
checkpoints remain open, and foreground/background requests share the source
graph/store but not a single work-stealing summary `Qe` engine.

## Remaining limitations and next steps

1. **Coarse synchronization for the node table**: one engine mutex still
   guards node table growth/interning/state/input versions (work queues have
   per-queue locks). Waiters officially help only with pending root tasks,
   not by splitting an awaited root's unstarted dependency subgraph into
   pool tasks, and shared-node validation is still serialized. Sharded
   interners/input tables, per-node futex/condvar waiters, and dependency
   task scheduling remain future work.
2. **Priority and help costs**: global-minimum task claim scans `W` queue
   headers per claim; help is bounded to depth 8 and steals whole root tasks
   only. `qe_preview_roots` copies the published node graph O(V + E) and runs
   serially; it is a correctness/preview API, not a parallel build mode.
3. **Cycle error and cancellation receipt granularity**: a concurrent cycle
   may be detected once (and propagated to waiters) or independently by
   multiple roots, so `cycle_errors` for cyclic graphs can differ between
   thread counts; the invariant is `>= 1` per cyclic evaluation and no
   deadlock/unpublished value. Acyclic non-cancelled graphs match exactly.
   Cancellation of a shared node can fail several dependent roots; only roots
   are counted in `cancelled`. Cancellation applies to the active/latest
   top-level evaluation epoch; concurrent top-level `qe_get` calls from
   several threads share the latest-epoch cancellation target.
4. **Persistent query graph**: the content-addressed `Store`
   (`docs/store.md`) persists per-module check result payloads plus the driver
   side index (`driver.idx`, flock/fsync/tail-repair hardened and revalidated
   through store payload hashes), query-node metadata
   `(key, kind, version, hash, deps, inputs)` under checksummed graph indexes,
   and source-file bytes/hashes under `source-v1`. Check, build, emit, test,
   lint, fix, and LSP share the source-file graph and store (including budget
   eviction and corrupt/stale recovery); check and LSP reuse persisted node
   metadata across restarts. The persisted graphs remain module/source/
   summary-keyed (no per-definition `DefId` graph), and save/load serializes
   validation metadata while callers validate payloads separately and
   invalidate on mismatch (source payloads are content-addressed and
   verified).
5. **Key derivation and change classification**: driver modules key by
   canonical path with content+import-interface input versions; per-item
   `DefId`/`ItemMap` identity, generic instance keys, and per-definition
   body/signature/type edit granularity remain future work (plan §2.1). The
   build pipeline still uses a direct whole-program path rather than `Qe`; its
   frontend module parsing shares the work-stealing `LangParPool` via
   `lang_program_load_source_jobs` / `lang build --jobs N` (wave-parallel
   parse, DFS-ordered merge). The native build cache (`docs/build.md`) reuses
   whole-program executable/import-graph artifacts and parallel per-source
   objects for multi-input builds with incremental relink; import-graph
   lowering/codegen and LLVM pipeline stages remain whole-program.
6. **Daemon/LSP cancellation and priority**: the stdio LSP server has async
   in-flight cancellation (including cancellable lexer/parser/lint),
   foreground-over-background diagnostics priority, per-document revision
   generations, and persisted summary + shared source query graphs with
   path+content-hash caches across requests (`docs/lsp.md`); summary query
   bodies still run on a single-threaded per-session engine (not wired to
   `Qe` work-stealing priority/cancellation callbacks for individual index
   queries), and a multi-workspace daemon protocol beyond the stdio server
   remains future work (plan §2.4).
7. **Parallel boundary and scaling receipts**: `--jobs` parallelizes module
   discovery lex/parse, module check bodies, loader pre-parse, and
   multi-input native per-source object emit/link preparation with a
   deterministic object cache and incremental one-module relink; per-item
   scheduling, parallel sema per item, whole-program import-graph lowering/
   codegen/emit, LLVM pipeline parallel emit/cache, and a full 1→64-core
   scaling curve with peak-RSS and root/import/whitespace-edit scenario
   receipts remain open (task #65). The arena recycle pool is bounded to four
   blocks per size class and its receipts are unit-tested, not surfaced
   through the CLI.
