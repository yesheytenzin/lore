# 10 — Structured Concurrency, Atomics, and Tasks

Normative keywords follow RFC 2119. This file defines concurrency syntax and
semantics above the runtime layer (`runtime.md` §12) and the ownership rules
in `07-memory.md` §07.7. All concurrency constructs are library/runtime
primitives with compiler-checked `Send`/`Share` and structured lifetime
rules; safe code cannot spawn unstructured detached tasks or data races.


## §10.0 Implemented core subset (checklist #76–#81)

This revision implements a coherent core slice of the syntax above. The
normative surface, checked by `lang check` and executed by the VM and all
native backends (direct x86-64, fast x86-64, direct AArch64, and LLVM) over
the shared ABI v6 runtime:

- **Types**: `chan[T]`, `mutex[T]`, `atomic[T]`, `rwlock[T]`, and `Task[T]`
  are built-in generic opaque-handle types; `Timer` is the built-in opaque
  timer-handle type. Channel and spawn payload/result
  types must be non-`void` and satisfy `Send`: scalars, strings, arrays, and
  user structs/enums whose fields are `Send` are accepted; raw views,
  function types, raw pointers, trait objects, and `void` are rejected with
  `E0200`. On native backends scalar/string/aggregate values cross the ABI
  channel slot as an 8-byte pointer to a heap snapshot (so sender mutation
  after send is not observed); the VM deep-copies values on send/recv.
  `Send`/`Share` are checked recursively for wrappers (`chan`, `mutex`,
  `atomic`, `rwlock`, `Task`, `Timer`, `Box`) and generic nominal types with
  their type arguments substituted; generic parameters satisfy a marker only
  when their declared bounds (including trait supertraits) provide it, and
  monomorphized instantiations re-check concrete type arguments. Built-in
  `Send`/`Share` marker impls (`impl Send for T`, `impl[T: Send] Send for
  Wrap[T]`, bounded blanket `impl[U: Send] Send for U`) are accepted only
  when the impl target structurally satisfies the marker under the impl's
  bounds; unbounded/unsound marker impls and marker impls declaring methods
  are rejected with `E0200`, and trait impls with `Send`/`Share` supertraits
  validate the target the same way. `atomic[T]`/`rwlock[T]` require both
  `Send` and `Share` payloads; `Task[T]` is `Send` when `T` is `Send` but is
  never `Share`.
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
  arguments packed into a runtime box); the result is `Task[R]`. Delayed
  spawn `spawn f(args...) after delay_ns` evaluates the integer `delay_ns`
  first, then the arguments left-to-right, and submits the same task to the
  runtime delayed deadline list (`lang_rt_task_spawn_delayed`); the task
  handle is immediately valid for `join`/`cancel`, and scope exit waits for
  delayed tasks it owns. A negative delay traps `R0006`; an overflowing
  deadline addition saturates to the runtime's far-future deadline (never
  fires in ordinary runs); task handle allocation failure in the shared
  runtime guard wrapper traps `R0006`. Task results of any non-void `Send` type (including `str`, arrays,
  structs, and enums) are returned via `join_value(t, out)` /
  `join_timeout_value(t, ns, out)`; `join(t)`, `join_timeout(t, ns)`,
  `cancel(t)`, `task_cancelled()`, and `task_yield()` return `bool`.
- **Timers**: expression `timer f(args...)` creates a one-shot timer handle
  (`Timer`) whose callback is the declared non-extern `void` function `f`
  invoked with up to six non-void `Send` arguments copied into a heap box
  (same box/argument representation as spawn, without a result channel). The
  handle operations are `timer_arm(t, delay_ns)`, `timer_cancel(t)`,
  `timer_destroy(t)`, `timer_join(t)`, and `timer_join_timeout(t, timeout_ns)`,
  each returning `bool` (`true` when the runtime returned 0).
  `timer_arm` arms or re-arms a relative nanosecond deadline; a negative
  delay traps `R0006` and overflow saturates as for delayed spawn.
  `timer_cancel` disarms an armed timer or is idempotent on an idle timer,
  and fails (`false`) while its callback is running or for a
  destroyed/invalid handle. `timer_destroy` succeeds only for an idle timer
  (armed/running timers return `false`), unlinks the handle so later
  operations return `false`, and releases the callback argument box.
  `timer_join` waits until the timer is idle (an armed timer fires and its
  callback completes; an unarmed idle timer returns immediately).
  `timer_join_timeout` waits at most `timeout_ns` and returns `false` on
  timeout leaving the timer's state unchanged; a negative timeout traps
  `R0006`. Timer callbacks run on detached runtime helper threads; because
  arguments must be `Send` values with no borrowed views, callbacks cannot
  reference scope-local storage. Timer creation failure in the shared
  runtime guard wrapper traps `R0006`.
- **Structured scope-owned timers**: a timer expression lexically inside
  `scope { ... }` is owned by that innermost scope. Re-executing the same
  timer site first closes its previous timer handle (joining armed/running
  callback completion, then destroying it) before replacing it; scope exit
  (normal fallthrough, `return`, `break`, `continue`) joins owned timers
  after joining owned tasks, then destroys them and reclaims their argument
  boxes. Explicit `timer_cancel`/`timer_destroy` remain valid inside the
  scope; scope cleanup treats an already destroyed handle as satisfied and
  never double-frees the box. A timer created outside any `scope` remains an
  explicit detached handle governed by `timer_cancel`/`timer_destroy` (and
  `timer_join`/`timer_join_timeout` when the caller wants to wait).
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
- **Linear live guards**: `MutexGuard[T]` and `RwLockGuard[T]` are built-in
  local-only linear handle types acquired by `mutex_guard_lock(m)`,
  `rwlock_read_guard(rw)`, and `rwlock_write_guard(rw)` (scalar integer/bool
  payloads, matching the embedded lock payload surface). Guard locals must be
  initialized directly by a guard acquisition call, cannot be copied, moved,
  reassigned, passed/returned, or stored in aggregates/Box/arrays (`E0200`
  for illegal type positions/initializers, `E0307` `linear_escape` in the
  ownership checker), and must be consumed exactly once either by
  `mutex_guard_unlock(g)`/`rwlock_guard_unlock(g)` or by automatic scope
  drop-unlock; use after unlock/double unlock is `E0304`. `mutex_guard_get`/
  `mutex_guard_set` and `rwlock_guard_get`/`rwlock_guard_set` access the
  payload under the held guard; writing through a read guard and guard
  acquisition/access/unlock failures trap `R0006`. Drop-unlock runs on every
  block exit path (fallthrough, return, break/continue, `?`) across the VM
  and all native/LLVM backends using the shared runtime, after any active
  defer blocks and in LIFO scope order; explicit unlock clears the drop
  obligation so a conditional unlock drops only on the path that did not
  unlock. Native/LLVM backends implement acquisition through the shared
  adapter wrappers over blocking/cancellation-aware runtime lock/unlock
  operations (mapping every failure to `R0006`); read-guard mode is carried
  in a wrapper-only bit-62 handle tag outside the runtime's bits 0..50 handle
  encoding, stripped before runtime payload access/unlock so read unlock and
  write-through-read rejection remain deterministic and raw runtime handles
  are unchanged.
- **Cancellation/timing**: `task_cancel`/`cancel`, `task_cancelled`,
  `task_yield`, `sleep_ns(ns)`, `monotonic_ns()`, and timed channel/lock/join
  operations lower to the ABI v5 timing/cancellation surface.

Known gaps retained for follow-up work (documented rather than silent):
channel-end linear types; spawn closures/captures (`spawn f(...)` and `timer f(...)` take a direct call with up to six arguments); async `race`/`parallel` combinators and `timeout(d, fut)` task cancellation combinator; timer handles created outside an explicit `scope` remain explicit detached handles (not automatically joined, and their argument boxes are reclaimed only on `timer_destroy`/`timer_close`, not at process exit); spawn/task argument boxes remain explicitly managed; explicit `unchecked impl` marker opt-in (plain marker impls are validated structurally and cannot bypass `Send`/`Share`); and inline-runtime native builds (concurrency uses the shared runtime on direct x86-64, LLVM, fast x86-64, and AArch64; per-target adapter shims supply the channel/box/atomic/timer and linear mutex/rwlock guard wrappers). `mutex[T]`/`rwlock[T]` embedded scalar integer/bool payload access is implemented via typed create/get/set and linear live `MutexGuard[T]`/`RwLockGuard[T]` locals with drop-unlock and explicit unlock (local-only surface; cross-function guard transfer/Send guards remain future design work). The VM runs the same core subset with a deterministic virtual monotonic clock: timers and delayed tasks fire at scheduling points (`sleep_ns`, `task_yield`, channel waits, `join`, `join_timeout`, and `scope` exit) strictly in deadline order with timer ties broken by creation sequence; a timeout join whose task is not due within the timeout returns `false` and leaves the task joinable. Thin `stdlib/sync.lore` and `stdlib/tasks.lore` wrappers exist; the combinators above remain planned.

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

- Implemented timer surface (`§10.0`): `timer f(args...)` creates a one-shot
  `Timer` handle; `timer_arm(t, ns)`, `timer_cancel(t)`, `timer_destroy(t)`,
  `timer_join(t)`, and `timer_join_timeout(t, ns)` expose the ABI v5/v6 timer
  handle. Timer handles are opaque `Send` values (no borrowed captures);
  callbacks run on detached runtime helper threads, and `timer_join` waits
  for callback completion while `timer_join_timeout` bounds that wait and
  leaves an armed timer armed on expiry. A timer expression inside
  `scope { ... }` is scope-owned: repeated execution of the site closes the
  previous handle, and scope exit waits for armed/running callback completion
  and destroys the handle with its argument box reclaimed, preserving
  explicit cancel/destroy semantics. Timers created outside a `scope` remain
  explicit detached handles. The structured task-timeout combinator
  `timeout(d, fut)` cancelling/joining a task on expiry remains design intent
  for follow-up work; `sleep_ns` remains the structured blocking sleep
  primitive.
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

- `mutex[T]` provides a linear guard `MutexGuard[T]` acquired by
  `mutex_guard_lock(m)`; `lock` returns the guard (or traps `R0006` on
  runtime failure such as a destroyed handle/self-deadlock/cancellation).
  The guard holds the exclusive lock; access through the guard's
  `mutex_guard_get`/`mutex_guard_set` builtins is the safe way to read/mutate
  the embedded payload while held. `mutex_get`/`mutex_set` remain the
  acquire-copy-release convenience surface.
- `MutexGuard[T]` is NOT `Share` and is NOT `Send` in the implemented local
  surface; it is a local-only linear value (`§07.4`) whose type cannot appear
  in function/trait signatures, fields, payloads, globals, aliases, arrays,
  Box, or other wrappers (`E0200`). It must be bound by a direct guard
  acquisition in a local declaration, cannot be copied/moved/reassigned or
  otherwise escape (`E0307`), and is consumed exactly once by
  `mutex_guard_unlock(g)` or by automatic scope drop-unlock. Using or
  unlocking it again is `E0304`. Dropping the guard unlocks; explicit
  unlock/drop failures trap `R0006`.
- `rwlock[T]` provides `rwlock_read_guard(rw)`/`rwlock_write_guard(rw)`
  guards with the same ownership rules: multiple readers or one writer;
  guards are local-only linear `RwLockGuard[T]` values. `rwlock_guard_get`
  reads under either guard, `rwlock_guard_set` writes only under a write guard
  (writing through a read guard traps `R0006`); `rwlock_guard_unlock` and drop
  unlock the matching read/write mode. Lock ordering is the user's
  responsibility; the runtime may detect simple self-deadlock (returning an
  error that guard acquisition maps to `R0006`).
- Waiting on a lock is a cancellation point for tasks with cancellation
  support; a cancelled guard acquisition traps `R0006` without returning a
  live guard. A `mutex_guard_lock`/`rwlock_*_guard` runtime failure is never
  silently converted into a live guard or an un-locked access.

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
  compile errors with the offending value's span (`E0200` for non-`Send`/
  non-`Share` payloads, bounds, and invalid marker impls; `E0201` for marker
  trait arity). Generic types and `impl` blocks are checked after generic
  substitution, including bounded blanket marker impls and bounds inherited
  from trait supertraits.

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
