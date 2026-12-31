# 10 — Structured Concurrency, Atomics, and Tasks

Normative keywords follow RFC 2119. This file defines concurrency syntax and
semantics above the runtime layer (`runtime.md` §12) and the ownership rules
in `07-memory.md` §07.7. All concurrency constructs are library/runtime
primitives with compiler-checked `Send`/`Share` and structured lifetime
rules; safe code cannot spawn unstructured detached tasks or data races.


## §10.0 Implemented core subset (checklist #76–#81)

This revision implements a coherent core slice of the syntax above. The
normative surface, checked by `lang check` and executed by the VM, direct
x86-64 native builds with `--runtime=shared`, and the shared ABI v5 runtime:

- **Types**: `chan[T]`, `mutex[T]`, `atomic[T]`, `rwlock[T]`, and `Task[T]`
  are built-in generic opaque-handle types. Channel and spawn payload/result
  types must be non-`void` and satisfy `Send`: scalars, strings, arrays, and
  user structs/enums whose fields are `Send` are accepted; raw views,
  function types, and `void` are rejected with `E0200`. On native backends
  scalar/string/aggregate values cross the ABI channel slot as an 8-byte
  pointer to a heap snapshot (so sender mutation after send is not observed);
  the VM deep-copies values on send/recv. Send bounds are enforced
  recursively for wrappers (`chan`, `mutex`, `atomic`, `rwlock`, `Task`).
- **Channels**: `chan_new[T](capacity)`, `chan_send(ch, v)`,
  `chan_try_send(ch, v)`, `chan_send_timeout(ch, v, ns)`,
  `chan_recv(ch)`, `chan_try_recv(ch, out_var)`,
  `chan_recv_timeout(ch, ns, out_var)`, `chan_close(ch)`,
  `chan_destroy(ch)`. The `out_var` forms write the received value into a
  local variable and return `bool` (true on success). Channels are bounded in
  the native runtime; the VM emulates the same capacity/try semantics
  deterministically without threads.
- **Spawn and tasks**: expression `spawn f(args...)` where `f` is a declared
  non-extern function and each argument is a non-void `Send` value (up to six
  arguments packed into a runtime box); the result is `Task[R]`. Task results
  of any non-void `Send` type (including `str`, arrays, structs, and enums) are
  returned via `join_value(t, out)` / `join_timeout_value(t, ns, out)`;
  `join(t)`, `join_timeout(t, ns)`, `cancel(t)`, `task_cancelled()`, and
  `task_yield()` return `bool`.
- **Structured scope**: `scope { ... }` joins all tasks spawned directly
  inside the block on normal fallthrough, `return`, `break`, and `continue`.
  A spawn site whose block is re-entered joins its previous pending handle
  before replacing it, keeping bounded deterministic ownership. Explicit
  `join(t)` is idempotent for scope cleanup (double runtime join is ignored).
- **Locks and atomics**: `mutex_new[T]()`, `mutex_lock`, `mutex_trylock`,
  `mutex_unlock`, `mutex_lock_timeout`, `mutex_destroy`;
  `rwlock_new[T]()`, `rwlock_read_lock`, `rwlock_write_lock`,
  `rwlock_read_trylock`, `rwlock_write_trylock`, `rwlock_read_unlock`,
  `rwlock_write_unlock`, `rwlock_read_lock_timeout`,
  `rwlock_write_lock_timeout`, `rwlock_destroy`;
  `atomic_new[T](init)`, `atomic_load`, `atomic_store`, `atomic_swap`,
  `atomic_fetch_add/sub/and/or/xor`, `atomic_cas` with explicit numeric
  ordering `0=Relaxed, 1=Acquire, 2=Release, 3=AcqRel, 4=SeqCst` (validated by
  the runtime; out-of-range orderings are rejected). `atomic[T]` supports
  integers and `bool`.
- **Cancellation/timing**: `task_cancel`/`cancel`, `task_cancelled`,
  `task_yield`, `sleep_ns(ns)`, `monotonic_ns()`, and timed channel/lock/join
  operations lower to the ABI v5 timing/cancellation surface.

Known gaps retained for follow-up work (documented rather than silent):
channel-end linear types; spawn closures/captures (`spawn f(...)` takes a
direct call with up to six arguments); `mutex[T]`/`rwlock[T]` embedded payload
guards; async `race`/`parallel` combinators; runtime timer-handle callbacks
(`lang_rt_timer_*`) and delayed spawn syntax; `sync`/`tasks` stdlib modules;
full typer-level `Send`/`Share` trait-impl validation beyond the recursive
built-in check; and native lowering for `fast`, AArch64, and inline-runtime
builds (concurrency uses the shared runtime on direct x86-64 and LLVM; the
direct adapter shim supplies the channel/atomic wrappers). The VM runs the
same core subset with deterministic cooperative task draining.

## §10.1 Structured concurrency model

- Every task runs within a structured scope. A scope MUST join or cancel all
  tasks it owns before the scope exits; no task may outlive its scope, and no
  scope returns while children are still running or unwinding.
- `scope { ... }` creates a structured concurrency region. Tasks spawned
  inside it (`async`, `spawn`, `parallel`, `race`) belong to the innermost
  scope; exiting the scope (normally, by error/`?`, `return`, or `break`)
  MUST cancel and join all unjoined children deterministically.
- The runtime uses a work-stealing M:N task scheduler (see `§10.12`); tasks
  are cooperatively scheduled and cancellation is cooperative at explicit
  await/check points. A task must observe cancellation as a `Result`/error
  value (no asynchronous exceptions).
- Data races are prevented statically by `Send`/`Share` checks plus
  ownership; shared mutable state only exists through `chan`, `mutex`,
  `atomic`, or proof-gated `unchecked` primitives (`§10.7–§10.9`).
- Blocking operations in a task (I/O, sleep, channel wait) suspend the task
  without blocking the worker OS thread where the runtime supports async
  suspension; runtime libraries MAY use OS threads for blocking FFI work.

## §10.2 Scopes and task handles

- `scope (|s| { ... })` or block form `scope { ... }` (syntax frozen with the
  feature) owns a scope handle `s` for spawning tasks; `s.spawn(...)`
  returns a linear `Task[T]` handle that MUST be consumed exactly once by
  `join`/`cancel`/scope exit (`§07.4`).
- A scope's result is the value of its block if all joined tasks succeed; if
  any task returns an error, the scope propagates/collects errors according
  to its combinator contract (`§10.3–§10.5`), cancelling unjoined siblings
  deterministically.
- Cancellation on scope exit is bounded by task checkpoints; tasks MUST NOT
  perform blocking FFI calls without a documented cancellation strategy, and
  cleanup (`defer`/`errdefer`) runs on the task's cancel path before joining.
- Scope handles and tasks are `Send` where their payload/return types are
  `Send`; they are not `Share`. Escaping a `Task` handle out of its scope is
  rejected by the linear/lifetime rules (a task cannot outlive its scope).

## §10.3 `async` / spawning tasks

- `async fn` defines a function returning a task/future-like handle when
  called in async context; plain synchronous functions are called directly.
  Spawning is explicit via a scope/combinator (`s.spawn(f(args))` or
  `async { block }`).
- Task arguments MUST be `Send` (ownership moved into the task) or `Share`
  (immutable shared borrow) per `§07.7`. The checker rejects capturing
  non-`Send` values or mutable borrows that would alias across tasks.
- A task's return value is transferred back on join (must be `Send` to cross
  back). If the task is cancelled or panics/traps, the join returns an error
  result or propagates the trap according to the scope policy; traps in
  tasks abort the process per `§08.3` (no silent swallowed traps).
- Task creation does not implicitly allocate unboundedly: `scope` provides
  bounded spawn capacity where configured; exceeding a configured task limit
  yields an error result (reserved trap/error boundary; register with
  feature), never uncontrolled growth.

## §10.4 `race`

- `race { f1, f2, ... }` (or `race` combinator over tasks) starts all
  branches and returns the result of the first to complete; the remaining
  branches are cancelled and joined before `race` returns.
- Losing branches' side effects before cancellation are observable only as
  already-performed effects; cancellation is cooperative so branches must be
  cancellation-safe (documented per API; `defer` cleanup runs).
- `race` over a fixed set of homogeneous futures yields a sum/enum result
  identifying the winner or just the winning value when types match; branch
  types and `Send` bounds are checked statically.
- An empty `race` is a compile-time error; a `race` where one branch traps
  propagates the trap after cancelling/joining siblings (abort semantics).

## §10.5 `parallel`

- `parallel` / `par_for` combinators run independent work items across the
  scheduler pool and join all results in deterministic input order. Results
  are collected into an array/result vector; the first error (in input
  order) is reported, and completion order MUST NOT affect observable
  results.
- Work items MUST be independent: closure/capture checks require `Send`
  sharing or ownership moves, and mutable aliasing is rejected (`§07.7`).
  `parallel` exists for CPU-bound data parallelism; use `scope`/`async` for
  orchestration.
- Panics/traps in a worker abort deterministically per trap policy; there is
  no partial-result elision that changes stdout without a trap code.

## §10.6 Timers and cancellation

- Timers (`sleep`, `timeout`, deadline combinators) are structured primitives
  in the `tasks`/`time` stdlib; a timer is a task-scoped resource cancelled
  on scope exit. `timeout(d, fut)` cancels the future on expiry and returns a
  typed timeout error (or `Option`/`Result`, fixed by API).
- Cancellation is represented as a `Cancelled` error/cause; code may observe
  a cancellation token/check point and MUST NOT ignore cancellation
  indefinitely in long loops (documented cooperative rule; runtime checks
  yield points).
- Timer determinism: wall-clock/clock services are explicit `needs { Clock }`
  capabilities (`§06.13`); tests can `provide` a deterministic clock.
  Sleeping/timer behavior is not part of compile-time determinism, but local
  logic under a provided clock is testable and reproducible.
- Cancellation during cleanup (`defer`) is masked until cleanup completes;
  nested cleanup is bounded by stack/drop rules.

## §10.7 Channels

- `chan[T]` is a typed channel handle with linear send/receive ends or a
  shared handle per stdlib API; the channel type requires `T: Send`.
  Operations: `send(v)`, `recv()`, `try_send`, `try_recv`, `close`, and
  iteration/receive loops; exact API is in `stdlib.md` §18.10.
- Bounded channels are the default; `chan[T](capacity)` with a fixed bound
  applies backpressure via suspension. Unbounded channels are opt-in and
  documented; allocating per message is explicit (rings/buffers are visible
  in the runtime, no hidden global queue).
- `close` is idempotent-safe by API contract; receiving from a closed empty
  channel yields a typed end/`None`; sending to closed returns an error
  result. Dropping the last end closes the channel and unblocks receivers
  deterministically.
- Channel operations are cancellation points; a cancelled `recv` returns a
  cancellation error and does not consume a message. FIFO ordering per
  channel is guaranteed; cross-channel ordering is unspecified except through
  happens-before from channel/synchronization operations.
- Channel ends are linear where the API exposes `Sender<T>`/`Receiver<T>` so
  closing and draining are structured (`§07.4`).

## §10.8 Mutex, RwLock, and guards

- `mutex[T]` provides a linear guard `MutexGuard[T]` acquired by `lock()`;
  `lock` returns a guard (or a typed error if recovered from poisoning where
  configured; initial model has no poisoning). The guard embeds the exclusive
  borrow of the protected value; access through the guard is the only safe way
  to mutate `T`.
- `MutexGuard[T]` is NOT `Share`, is `Send` only if `T: Send` and the lock
  strategy permits unlocking on another thread (documented per type), and is
  linear so it cannot be forgotten (`§07.4`). Dropping the guard unlocks.
- `rwlock[T]` provides `read()`/`write()` guards with the same ownership
  rules: multiple readers or one writer; guards are linear. Lock ordering is
  the user's responsibility; the runtime may detect simple self-deadlock in
  debug builds (reserved debug trap).
- Waiting on a lock is a cancellation point for tasks with cancellation
  support; a cancelled acquisition returns without holding a guard.

## §10.9 Atomics and memory orderings

- `atomic[T]` supports lock-free operations for integer/pointer/bool width
  types the target supports, plus explicit fallback lock-backed types where
  documented. Operations: load, store, compare_exchange (strong/weak),
  fetch_add/sub/and/or/xor, swap, with explicit `Ordering`.
- Supported orderings: `Relaxed`, `Acquire`, `Release`, `AcqRel`, `SeqCst`
  (C11/Rust naming); `Acquire`/`Release`/`AcqRel` are invalid on pure loads or
  pure stores respectively and are rejected statically (§03.4/§07.7 type/
  operation checks). There is no default ordering.
- Atomic operations are `Send + Share` for `Share` payloads and synchronize
  via the standard happens-before rules. Atomics do not make composite
  operations atomic unless a CAS loop is used; safe code cannot build a data
  race out of misordered ordinary accesses (ownership checks still apply).
- `SeqCst` is available for simple correctness reasoning; performance-
  sensitive code uses weaker orderings only with documented reasoning. All
  orderings are tested on x86-64 and ARM64 (weak-memory target) under TSan
  and litmus-style tests (`§10.13`).

## §10.10 Scoped threads

- `std::thread`/`tasks` scoped threads (`scope` + OS thread per task) allow
  borrowing scope-local data without `'static` because the scope joins all
  threads before returning (`§10.1`); borrowed data must be `Share` or
  moved `Send`.
- Unscoped `thread::spawn` (detached) is planned/deferred; if added it
  requires `'static`-equivalent owned/moved `Send` payloads and explicit
  join handles. The initial runtime supports structured task spawning inside
  `scope` as the canonical form.
- Thread-local storage is not part of the safe surface initially; FFI/runtime
  may use it internally. Affinity/thread-count controls are runtime options
  for benchmarks (`plan/02-targets.md`), not language semantics.

## §10.11 `Send`/`Share` interaction summary

| Construct | Required bounds |
|---|---|
| `s.spawn(f(args))` | args moved `Send` or borrowed `Share`; capture rules `§07.7` |
| task return transfer | `T: Send` |
| `chan[T]` send/receive | `T: Send` |
| `mutex[T]` | `T: Send` for `Mutex[T]: Send/Share` per stdlib rules |
| `rwlock[T]` | `T: Send + Sync/Share` as documented |
| `atomic[T]` | supported `T` and `Share` wrapper semantics |
| `parallel` item closure | captures `Send` (move) or `Share`, no mutable alias |
| `race` branches | same as spawn; futures are `Send` when moved across workers |

- `Share` corresponds to safe immutable concurrent sharing (the `Sync`-like
  concept); stdlib exposes the marker trait names and docs. Violations are
  compile errors with the offending value's span and a reason (non-`Send`
  field/origin trace) — codes reserved until registered with tests.

## §10.12 Work-stealing runtime

- The current ABI v5 runtime provides a bounded M:N worker-pool scheduler:
  N configurable worker OS threads (default 4, max 64), a futex-woken FIFO
  run queue, delayed tasks, timer handles, pooled guarded per-task stacks
  and TCBs, and explicit graceful shutdown. Work-stealing per-worker
  Chase-Lev deques and stackful suspension of tasks on channels/timers/
  mutexes (without blocking workers) remain follow-up work; with the
  current blocking worker-pool model, size the pool for concurrently
  blocking tasks (`plan/03-language.md` §2.4, `plan/04-compiler.md` §2.3).
- Bounded resources have deterministic failure behavior: bounded channel
  full blocks/suspends; task-pool limits return typed errors; allocation
  failure is a checked error/trap per `§08.3`; no unbounded queue growth.
- The scheduler is not observable except through timing; semantic ordering
  is guaranteed only by ownership, channels, and synchronization primitives
  (happens-before). Runtime panic-free: all internal invariants checked in
  debug and fuzzed; corrupt task state is `E0000`-class internal error.
- `librt` concurrency primitives are shared across VM/native backends with
  the same semantics (VM may emulate scheduling deterministically for tests);
  deterministic single-threaded test mode exists for reproducible scheduling
  tests (`--tasks=1`/seed).

## §10.13 TSan and concurrency safety gates

- Every concurrency primitive MUST have TSan-clean tests and targeted
  conformance/differential tests across reference interpreter, VM, and
  native backends (at least single-threaded semantics plus stress with
  deterministic seeds where applicable). The freestanding asm `librt`
  cannot itself be TSan-instrumented, so `tests/runtime/test_tsan.py` runs a
  documented pthread/TSan protocol-model harness plus C-visible ABI layout
  assertions (best-effort, skips when the TSan runtime is unavailable) in
  the gate alongside repeated freestanding runtime stress modes.
- Tests cover: Send/Share rejection, scope join/cancel ordering, channel
  close/drain and FIFO, mutex/RwLock guard lifetime, atomic ordering litmus
  tests on x86-64 and ARM64, timeout/cancellation cleanup, and trap/abort
  behavior under contention (`plan/06-safety.md` §8).
- No safe program may produce a data race under TSan; any race report is a
  compiler/runtime bug treated as a safety gate failure. Unsafe primitives
  require documented invariants and audit entries (`§07.10`).
- Concurrency feature syntax is frozen with the feature row in
  `features.toml` and grammar additions; until then, examples in this file
  are normative design intent and the conformance suite must be added in the
  same change as the syntax.
