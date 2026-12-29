# librt — Shared ABI-versioned runtime (ABI v4)

`src/runtime/librt.h` + `src/runtime/librt_x64.S` define the shared runtime
ABI for the direct x86-64 and LLVM backends. `src/runtime/librt_llvm.ll`
mirrors the header as an LLVM IR declaration module. The runtime is
freestanding: GNU `as` assembly, raw Linux x86-64 syscalls, no libc, no CRT,
no C compiler or C codegen path. `librt.o` has no undefined symbols.

ABI v4 extends the v3 concurrency surface with monotonic timing
(`lang_rt_monotonic_ns`, `lang_rt_sleep_ns`), timed blocking primitives
(`mutex_lock_timeout`, `chan_send_timeout`, `chan_recv_timeout`,
`rwlock_*_lock_timeout`, `cond_wait_timeout`, `thread_join_timeout`,
`task_join_timeout`) that return `-ETIMEDOUT`, thread cancellation
(`lang_rt_thread_cancel`/`lang_rt_thread_cancelled`), cancellation-aware
futex waits that wake blocked threads/tasks and return `-ECANCELED`, and
4096-slot handle tables per subsystem. ABI v3 added 8/16/32-bit atomics,
fetch_and/or/xor, atomic ordering validation, nonblocking and typed channel
operations, RwLock/condvar/once primitives, and enlarged the handle table
from 256 to 1024 slots. ABI v2 superseded the v1 foundation slice by
turning the reserved concurrency symbols into real implementations
(atomics, futex wait/wake, clone-backed OS threads, futex mutexes, bounded
channels, and cooperative tasks) and making the allocator/frame stack
thread-aware.

## Versioning and ABI identity

- `LANG_RT_ABI_VERSION` is `4` (`MAJOR` 4, `MINOR` 0) in `librt.h` and
  `.equ LANG_RT_ABI_VERSION, 4` in `librt_x64.S`; both must stay in sync.
- `uint64_t lang_rt_abi_version(void)` returns the ABI version in `rax`.
  Linked programs should compare it at startup; the self-test asserts the
  header macro, assembly constant, and runtime return value agree.
- The runtime header/hash and ABI version are intended to be part of build
  cache keys and object metadata (`spec/runtime.md` §12.4/§12.7).
- Breaking changes to a symbol signature, struct layout, or observable
  behavior require bumping `LANG_RT_ABI_VERSION`. v4 is a breaking bump
  relative to v3 because handle tokens now reserve 12 bits for the slot
  index (4096 slots instead of 1024; generation moves from bit 10 to bit
  12), and blocking waits become cancellation points returning `-ECANCELED`
  when the calling thread/task has its cancellation flag set. v4 also adds
  the timed and cancellation entry points listed in this document. v3 was
  a breaking bump relative to v2 because handle tokens moved from 8 to 10
  slot bits (1024 slots instead of 256) and atomic entry points reject
  invalid memory orderings with `-EINVAL` instead of silently treating them
  as SeqCst. v2 was a breaking bump relative to v1 because the former
  `-ENOSYS` concurrency stubs performed real work and the frame stack became
  per-thread. `LANG_RT_STUB_RESULT` remains defined for source compatibility
  only; no symbol returns it in v2/v3/v4.

## Calling convention

System V AMD64 ABI: integer arguments in `rdi, rsi, rdx, rcx, r8, r9`;
integer result in `rax`; callee-saved `rbx, rbp, r12-r15` are preserved by
every runtime function. All lengths/sizes are unsigned 64-bit. Concurrency
handles are opaque non-negative 64-bit tokens encoding `(generation << 12) |
slot` (low 12 bits are the 0..4095 slot index, upper bits are a per-slot
generation counter masked to 31 bits); callers must treat them as opaque.
Negative `int64_t` results are negated Linux errno values (e.g. `-22` =
`-EINVAL`, `-110` = `-ETIMEDOUT`, `-125` = `-ECANCELED`).

## Handle tables, generations, and object lifetime

Each concurrency subsystem (threads, tasks, mutexes, channels, RwLocks,
condvars, once) has a fixed 4096-entry handle table (`LANG_RT_HANDLE_SLOTS`).
Each entry is `{object pointer, generation}`. All handle-backed objects
start with a 64-bit atomic reference count at offset 0; a live table entry
owns one reference.

- Lookup (`lock`/`trylock`/`unlock`/`send`/`recv`/`wait`/`signal`/`destroy`/
  `join`/`cancel`/`once_call`/...) takes the internal handle-table spinlock,
  validates the pointer and generation, atomically increments the object
  reference count, and releases the table lock **before** performing the
  operation. Invalid or stale handles return `-EINVAL` without touching
  freed memory.
- Object creation finds an empty slot under the table lock, inserts the
  pointer, and returns `(slot_generation << 12) | slot`. Each slot's
  generation starts at 0 (so fresh initial allocations return plain slot
  indices 0..4095) and is advanced when the slot is unlinked, so a stale
  handle cannot alias a later object created in the same slot (until the
  31-bit generation wraps after 2^31 reuses).
- Destroy/join unlinks the slot (clearing the pointer and advancing the
  slot generation) under the table lock, and drops the table reference.
  Every in-flight operation holds a temporary reference across its work
  (including blocking waits); the last reference release invokes the
  type-specific free callback. This deferred-free design makes concurrent
  lookup/destroy/join/cancel/signal/channel operations memory-safe.

`LangStr` is a by-value two-eightbyte struct:

```c
typedef struct LangStr { const uint8_t *data; uint64_t len; } LangStr;
```

- first `LangStr` argument: `data` in `rdi`, `len` in `rsi`;
- second `LangStr` argument: `data` in `rdx`, `len` in `rcx`;
- returned `LangStr`: `data` in `rax`, `len` in `rdx`.

`bool` arguments are passed in the low byte of the register (`%dil`,
zero-extended `i1` from LLVM); only bit 0 is inspected.

`LangRtFrame` descriptors (32 bytes, emitted by codegen in read-only data):

| offset | field | type |
|---|---|---|
| `+0` | `func` | `const char *` (NUL-terminated, required) |
| `+8` | `file` | `const char *` (NUL-terminated, required) |
| `+16` | `module` | `const char *` (NUL-terminated, optional/NULL) |
| `+24` | `line` | `uint32_t` |
| `+28` | `column` | `uint32_t` |

## Exported symbols (134)

### Identity / process control
`lang_rt_abi_version`, `lang_rt_exit` (raw `exit_group(2)` syscall,
noreturn; terminates all threads in the process).

### Time (CLOCK_MONOTONIC)
`lang_rt_monotonic_ns`, `lang_rt_sleep_ns`.

- `lang_rt_monotonic_ns()` returns `CLOCK_MONOTONIC` nanoseconds from raw
  `clock_gettime(228)` in `rax` (`>= 0`), or a negative errno.
- `lang_rt_sleep_ns(ns)` computes an absolute monotonic deadline and loops
  on raw `clock_nanosleep(230)` with `CLOCK_MONOTONIC` + `TIMER_ABSTIME`
  until the deadline is reached, retrying on `-EINTR`; clock changes and
  signals cannot shorten the sleep. Returns 0 or a negative errno.
- Timeout convention for every `*_timeout` entry point: `timeout_ns < 0`
  waits indefinitely (still cancellation-aware), `timeout_ns == 0` makes a
  single attempt and returns `-ETIMEDOUT` if unavailable, and
  `timeout_ns > 0` uses a relative monotonic deadline converted with
  `clock_gettime`. On expiry the operation returns `-ETIMEDOUT` without
  consuming/acquiring the resource.
- Cancellation convention: every blocking mutex/RwLock/condvar/channel/once
  wait and thread/task join polls the current thread/task cancellation flag
  at least every `WAIT_POLL_NS` (10 ms) by bounding each `futex_wait` slice.
  When the flag is observed while blocked, the wait returns `-ECANCELED`.
  Cancellation is cooperative: no signals are sent and a non-blocking
  operation that completes without waiting can still succeed after a
  cancellation request.

### Heap (thread-safe)
`lang_rt_alloc`, `lang_rt_free`, `lang_rt_realloc`, plus
`lang_rt_memcpy`, `lang_rt_memset`.

- Allocator is a deterministic mmap-backed bump pointer (64 KiB chunks,
  page-rounded dedicated chunks for large requests) plus a first-fit
  free list, protected by an internal spinlock in ABI v2+. Blocks have a
  16-byte header (capacity at `ptr-16`); returned pointers are 16-byte
  aligned.
- `alloc(0)` returns a unique non-NULL 16-byte block; allocation failure
  returns `NULL`.
- `free(NULL)` is a no-op. Freed blocks go on the free list and may be
  reused by later allocations. Invalid/double frees are outside the ABI
  contract.
- `realloc(NULL, n)` = `alloc(n)`; `realloc(p, 0)` frees `p` and returns
  `NULL`; growing allocates, copies `min(old_capacity, new_size)` bytes,
  frees the old block; shrinking keeps the same pointer/capacity. On failure
  it returns `NULL` and leaves the original allocation valid.
- The lock is non-reentrant; runtime internals call unlocked cores while
  already holding it. User callbacks are never invoked under the heap lock.

### Output
`lang_rt_write`, `lang_rt_print_str`, `lang_rt_print_i32`,
`lang_rt_print_i64`, `lang_rt_print_u32`, `lang_rt_print_u64`,
`lang_rt_print_bool`, `lang_rt_print_nl`, `lang_rt_eprint_str`,
`lang_rt_eprint_nl`.

- All output is unbuffered raw `write(2)` on fd 1/2.
- `lang_rt_write(fd, buf, len)` loops over partial writes and `EINTR`,
  returning total bytes written (`>= 0`) or negative errno if nothing was
  written.
- Integer formatting is decimal; `print_i32/i64` handle `INT*_MIN`
  correctly; `print_bool` emits `true`/`false`.

### Traps and checked arithmetic
`lang_rt_trap`, `lang_rt_fatal`, `lang_rt_assert`,
`lang_rt_trap_bounds`, `lang_rt_trap_overflow`, `lang_rt_trap_divzero`,
`lang_rt_bounds`, and the checked helpers `lang_rt_{add,sub,mul,neg}_{i32,i64}`,
`lang_rt_{div,mod}_{i32,i64,u32,u64}`.

- `lang_rt_trap(code, msg)` writes exactly
  `lang: runtime error [R####]: msg\n` to stderr, then active frame lines
  innermost-first (`  at [module::]func (file:line:column)\n`), then exits
  **101** via `exit_group(2)`. `code` must be a registered `R####` string.
- `lang_rt_fatal(msg)` writes `lang: runtime error: msg\n` and exits **1**
  (used for non-trap fatal conditions such as OOM in string concat).
- Registered trap mappings:
  - `lang_rt_bounds(index, len)` and `lang_rt_trap_bounds`: `R0001`
    `index out of bounds` (exit 101).
  - signed add/sub/mul/neg overflow and `MIN / -1`, `MIN % -1`, plus
    `lang_rt_trap_overflow`: `R0002` `integer overflow` (exit 101).
  - div/mod by zero and `lang_rt_trap_divzero`: `R0003` `divide by zero`
    (exit 101).
- `lang_rt_assert(false)` calls `lang_rt_fatal("assertion failed")`.

### Strings
`lang_rt_str_len`, `lang_rt_str_concat`.

- `lang_rt_str_len(s)` returns `s.len` (no scanning).
- `lang_rt_str_concat(a, b)` allocates `a.len + b.len` bytes, copies both
  views (no implicit NUL), and returns the new `LangStr` (caller frees the
  data via `lang_rt_free`). Length overflow calls
  `lang_rt_fatal("string too large")`; allocation failure calls
  `lang_rt_fatal("out of memory")`.

### Frame / backtrace hook (thread-local)
`lang_rt_frame_push`, `lang_rt_frame_pop`, `lang_rt_frame_reset`,
`lang_rt_backtrace_print`.

- Each OS thread (and the main thread) has its own fixed shadow frame stack
  of `LANG_RT_MAX_FRAMES` (256) `const LangRtFrame *` entries stored in its
  thread control block; pushes beyond the cap are dropped; `push(NULL)` is a
  no-op; `pop` on empty is a no-op.
- The runtime lazily points `%fs` at a static main-thread TCB via
  `arch_prctl(ARCH_SET_FS, ...)`; child threads get `%fs` set by
  `clone(CLONE_SETTLS)`.
- `lang_rt_backtrace_print(fd)` writes the calling thread's active frames
  innermost-first. `lang_rt_trap` calls it on fd 2 only when frames are
  active, so a trap with no frames produces exactly the single error line.

### Atomics (8/16/32/64-bit)
For each width `W` in `i8, i16, i32, i64`:

- `lang_rt_atomic_load_W(const void *ptr, uint32_t ordering)`
- `lang_rt_atomic_store_W(void *ptr, int64_t value, uint32_t ordering)`
- `lang_rt_atomic_cas_W(void *ptr, int64_t expected, int64_t desired, uint32_t ordering)`
- `lang_rt_atomic_fetch_add_W(void *ptr, int64_t delta, uint32_t ordering)`
- `lang_rt_atomic_fetch_sub_W(void *ptr, int64_t delta, uint32_t ordering)`
- `lang_rt_atomic_swap_W(void *ptr, int64_t value, uint32_t ordering)`
- `lang_rt_atomic_fetch_and_W(void *ptr, int64_t value, uint32_t ordering)`
- `lang_rt_atomic_fetch_or_W(void *ptr, int64_t value, uint32_t ordering)`
- `lang_rt_atomic_fetch_xor_W(void *ptr, int64_t value, uint32_t ordering)`

Semantics:

- Orderings are the Lang ordering integers 0=Relaxed, 1=Acquire,
  2=Release, 3=AcqRel, 4=SeqCst (`LANG_RT_ORDERING_*` in `librt.h`).
- **Ordering validation (v3):** values outside 0..4 return `-EINVAL`
  without accessing memory. Pure loads accept only Relaxed/Acquire/SeqCst
  (0/1/4); pure stores accept only Relaxed/Release/SeqCst (0/2/4); all
  read-modify-write operations (CAS, swap, fetch_*) accept all five
  orderings.
- `load` returns the loaded value; `store` returns 0; `cas`, `swap`,
  `fetch_add`, `fetch_sub`, `fetch_and`, `fetch_or`, and `fetch_xor` return
  the **previously observed** value (for `cas`, compare the returned value
  with `expected` truncated to the operation width).
- Narrow (`i8`/`i16`/`i32`) loads and RMW results are zero-extended from the
  operand width to `int64_t` (raw bit pattern); store/CAS/RMW operands are
  truncated to the operand width. Objects must be naturally aligned for
  guaranteed hardware atomicity.
- x86-64 implementation: plain loads/stores for non-SeqCst (TSO), `xchg`
  for SeqCst stores and all swaps, `lock cmpxchg` for CAS, `lock xadd` for
  fetch-add/sub, and a `lock cmpxchg` retry loop for fetch_and/or/xor.
- Weak CAS and non-lock-free fallbacks are follow-up work
  (`spec/concurrency.md` §10.9).

### Raw futex primitives
`lang_rt_futex_wait(void *addr, int32_t expected, int64_t timeout_ns)`,
`lang_rt_futex_wake(void *addr, int32_t count)`.

- Thin wrappers over Linux `futex(2)` on a 32-bit word at `addr`.
- `wait`: `timeout_ns < 0` waits indefinitely (NULL timeout); otherwise a
  relative timeout is converted to `timespec{sec,nsec}`. Returns 0 on wake,
  `-EAGAIN` if `*addr != expected`, `-ETIMEDOUT`, `-EINTR`, or another
  negative errno.
- `wake`: `FUTEX_WAKE` with `count`; returns the number of waiters woken or
  negative errno.

### OS threads
`lang_rt_thread_spawn`, `lang_rt_thread_join`, `lang_rt_thread_join_timeout`,
`lang_rt_thread_cancel`, `lang_rt_thread_cancelled`, `lang_rt_thread_yield`.

- `spawn(entry, arg)` allocates a 4 KiB TCB page via raw `mmap` and a
  guarded stack mapping of `THREAD_STACK_TOTAL = 4 KiB guard + 512 KiB
  usable` via raw `mmap`, then calls `mprotect(2)` with `PROT_NONE` on the
  lowest page. The usable stack base/size (`TCB_STACK_BASE` =
  mapping+4096, `TCB_STACK_SIZE` = 512 KiB) sits above the guard; the full
  mapping base/size are also recorded in the TCB. Child `%rsp` starts at the
  top of the usable region (16-byte aligned, with the TCB pointer pushed).
  Spawn then invokes raw `clone(2)` with
  `CLONE_VM|CLONE_FS|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD|CLONE_SYSVSEM|CLONE_SETTLS|CLONE_CHILD_CLEARTID`.
  The `CLONE_SETTLS` argument points `%fs` at the child TCB; `child_tid`
  points at the TCB tid word. The child publishes its kernel `gettid()`,
  calls `entry(arg)`, records cancellation state, marks completion, wakes
  joiners, and exits with `SYS_exit` (thread-only exit).
- Returns an opaque thread handle `>= 0`, or negative errno (`-EINVAL` for a
  NULL entry, `-EAGAIN` when the 4096-slot handle table is full, or raw
  mmap/mprotect/clone errors such as `-ENOMEM`). Failure paths unmap any
  partially allocated stack/TCB mappings.
- `join(handle)` acquires a temporary object reference, sleeps on the TCB
  completion state with futex, then waits on the kernel
  `CLONE_CHILD_CLEARTID` tid word to reach zero so the thread has fully
  exited before its stack/TCB can be unmapped. It unlinks the handle slot
  (validating handle generation + object identity), drops the table and
  join references, and returns. The last reference release unmaps the full
  guard+stack mapping and the TCB page; with no concurrent reference this
  completes before join returns. Returns 0, `-EINVAL` for an
  invalid/stale/already-joined handle, or `-EDEADLK` for self-join.
  `join_timeout(handle, timeout_ns)` behaves the same but returns
  `-ETIMEDOUT` if the target has not finished within the monotonic timeout;
  the handle remains live and joinable and an in-flight join reference is
  dropped. If the joining thread is cancelled while blocked in either join,
  the wait returns `-ECANCELED` without unlinking the target handle.
- Concurrent duplicate joins on one handle are safe: all wait for exit, one
  unlinks the slot and returns 0, the losers observe the missing/already
  unlinked slot and return `-EINVAL`; the shared TCB/stack is freed only
  after every join/cancel reference is released.
- `thread_cancel(handle)` atomically sets the target thread's cancellation
  flag (`xchg`) and returns 0, or `-EINVAL` for an invalid/stale handle. It
  is cooperative (no signal/forced termination): blocked waits wake within
  the 10 ms poll interval and return `-ECANCELED`, and the thread observes
  its own flag via `thread_cancelled()` (1 if set, 0 otherwise; the main
  thread starts and remains uncancelled). If the cancelled thread's entry
  returns, thread join still returns 0 (task join reports `-ECANCELED`).
- Because handles carry a slot generation, a stale thread handle does not
  join a new thread spawned into the reused slot.
- `yield()` is raw `sched_yield(2)`; returns 0.

### Mutexes
`lang_rt_mutex_create`, `lang_rt_mutex_lock`, `lang_rt_mutex_lock_timeout`,
`lang_rt_mutex_trylock`, `lang_rt_mutex_unlock`, `lang_rt_mutex_destroy`.

- Handle-based, futex-backed lock word with a reference-counted object
  header. Lock word values: 0 unlocked, 1 locked, 3 locked with waiters
  (bit 1 = waiter present), `0x80000000` destroyed sentinel.
- `lock` uses a fast `lock cmpxchg(0 -> 1)`; on contention it atomically
  marks the waiter bit with a `cmpxchg` loop and waits on
  `futex_wait(word, expected)` in deadline-bounded slices. If the word
  becomes 0 after a wake it reacquires via `cmpxchg(0 -> 3)` so the waiter
  bit is preserved until the next unlock wakes the next waiter (no lost
  wakeups). `unlock` uses `cmpxchg(old -> 0)` and wakes one waiter only if
  the waiter bit was set.
- `lock_timeout(mutex, timeout_ns)` follows the common timeout convention:
  returns 0 on acquisition, `-ETIMEDOUT` if the deadline expires before
  acquisition (mutex not acquired), `-ECANCELED` if the current thread/task
  is cancelled while blocked, or `-EINVAL` for an invalid/stale/destroyed
  handle. `lock` is equivalent to an infinite timeout and is likewise
  cancellation-aware. A waiter that times out or is cancelled may leave the
  waiter bit set; the next unlock's wake is harmless and the word returns
  to 0.
- `create` returns an opaque handle `>= 0` or `-ENOMEM`/`-EAGAIN`; `lock`
  and `unlock` return 0 or `-EINVAL`; `trylock` returns 0, `-EBUSY`, or
  `-EINVAL`; `destroy` returns 0, `-EBUSY` if still locked, or `-EINVAL`.
- `destroy` first atomically claims the mutex by `cmpxchg(0 -> destroyed)`;
  a lost race sees a non-zero word (`-EBUSY`) or the destroyed sentinel from
  a concurrent destroy (`-EINVAL`). The winner unlinks the handle and
  releases its references; storage is freed when the last concurrent
  operation reference drops. A `lock`/`trylock` that raced a successful
  destroy observes the sentinel or stale handle and returns `-EINVAL`; an
  already-locked mutex is never destroyed out from under a waiter.
- Unlocking an unlocked mutex is undefined behavior. No poisoning/owner
  tracking yet.

### RwLocks
`lang_rt_rwlock_create`, `lang_rt_rwlock_read_lock`,
`lang_rt_rwlock_read_lock_timeout`, `lang_rt_rwlock_read_trylock`,
`lang_rt_rwlock_read_unlock`, `lang_rt_rwlock_write_lock`,
`lang_rt_rwlock_write_lock_timeout`, `lang_rt_rwlock_write_trylock`,
`lang_rt_rwlock_write_unlock`, `lang_rt_rwlock_destroy`.

- Handle-based read/write lock object with a reference count, an internal
  spinlock, counters for active readers, active writer, and waiting writers,
  a destroyed sentinel, and a 32-bit futex epoch word.
- State rules: multiple readers may hold the lock concurrently; a writer
  requires `readers == 0 && writer == 0`. The object records the number of
  writers blocked in `write_lock`; while that count is non-zero, new
  readers wait (best-effort writer preference to reduce starvation).
  Contention waits use `futex_wait(epoch, observed)` and unlock/state
  transitions bump the epoch and `futex_wake` all waiters, avoiding lost
  wakeups.
- `read_lock`/`write_lock` block until acquired and return 0 (or `-EINVAL`
  on invalid/stale/destroyed handles). `read_lock_timeout`/
  `write_lock_timeout` return `-ETIMEDOUT` on expiry without acquiring, or
  `-ECANCELED` if the current thread/task is cancelled while blocked; a
  cancelled/timed-out writer decrements `RW_WAITERS` and bumps/wakes the
  epoch so readers blocked behind it are not stranded. The non-timed lock
  calls are infinite-timeout and cancellation-aware.
  `read_trylock`/`write_trylock` return 0 on success, `-EBUSY` if the lock
  is unavailable (writer active, or a pending writer for read trylock), or
  `-EINVAL`.
- Unlocks validate ownership state and return 0 or `-EINVAL` (unlocking a
  lock not held by this side, or a destroyed/stale handle).
- `destroy` returns 0 only when there are no active readers, no active
  writer, and no waiting writers; otherwise `-EBUSY`. A successful destroy
  claims a destroyed state under the lock, wakes any waiters, unlinks the
  handle, and drops its references; in-flight operations see the destroyed
  state or stale handle and return `-EINVAL`. Duplicate destroys lose with
  `-EINVAL`. No owner tracking, recursion detection, or strict FIFO
  fairness.

### Condvars
`lang_rt_cond_create`, `lang_rt_cond_wait`, `lang_rt_cond_wait_timeout`,
`lang_rt_cond_signal`, `lang_rt_cond_broadcast`, `lang_rt_cond_destroy`.

- Handle-based condition variable used with a mutex handle. The condvar
  object stores a spinlock, state, waiter count, and a sequence/futex epoch
  word.
- `cond_wait(cond, mutex)` validates the condvar handle, records the current
  condvar sequence under the condvar spinlock, increments the waiter count,
  releases the mutex (which the caller must hold), and waits on the
  sequence word with `futex_wait`. A signal/broadcast increments the
  sequence and wakes waiters; once the woken waiter observes a sequence
  change it decrements the waiter count and re-acquires the mutex before
  returning. If unlocking the mutex fails (e.g. invalid mutex handle), the
  waiter count is undone and the negative error is returned. Wait can wake
  spuriously and through multiple signal races, so callers must re-check
  their predicate in a loop (standard condvar contract).
- `cond_wait_timeout(cond, mutex, timeout_ns)` uses the common timeout
  convention. On `-ETIMEDOUT` or `-ECANCELED` the waiter count is
  decremented and the mutex is re-acquired via the internal
  non-cancellable lock path before returning (so the caller still holds the
  mutex on return, unless that re-acquire fails with `-EINVAL`). The
  non-timed `cond_wait` is the infinite-timeout, cancellation-aware form.
- `cond_signal` increments the sequence and wakes one waiter;
  `cond_broadcast` increments the sequence and wakes all waiters. Both
  return 0 or `-EINVAL` for invalid/stale/destroyed handles.
- `cond_destroy` returns `-EBUSY` while any waiter is registered, otherwise
  marks the object destroyed, bumps the sequence, wakes waiters, unlinks
  the handle, and drops references. Duplicate destroys return `-EINVAL`.

### Once
`lang_rt_once_create`, `lang_rt_once_call`, `lang_rt_once_destroy`.

- Handle-based one-time initializer. Object state word: 0 pending,
  1 running, 2 done, `0x80000000` destroyed; the state word is also the
  futex address.
- `once_call(once, init, arg)`: validates `init != NULL` (`-EINVAL`
  otherwise), then atomically claims pending state with `lock cmpxchg
  (0 -> 1)`. The winning caller invokes `init(arg)` **without holding any
  lock**, then release-stores done (2) with `xchg` and wakes all waiters.
  Callers that observe running (1) sleep with `futex_wait` until the state
  changes (or in 10 ms poll slices to observe cancellation) and retry;
  callers that observe done (2) return 0 immediately. A waiting caller
  whose thread/task is cancelled returns `-ECANCELED` while `init` continues
  to completion exactly once. Destroyed or invalid handles return
  `-EINVAL`.
- `init` runs at most once across all callers; once_call is not reentrant
  (calling once_call on the same handle from inside `init` blocks forever).
  If `init` calls `once_destroy` on its own handle, destroy returns `-EBUSY`.
- `once_destroy` succeeds when the state is pending (0) or done (2),
  marking it destroyed, waking waiters, unlinking the handle, and dropping
  references. It returns `-EBUSY` while `init` is running (1) and `-EINVAL`
  for destroyed/stale handles. Callers racing a successful destroy return
  `-EINVAL`.

### Bounded channels
`lang_rt_chan_create`, `lang_rt_chan_create_typed`, `lang_rt_chan_elem_size`,
`lang_rt_chan_send`, `lang_rt_chan_recv`, `lang_rt_chan_send_timeout`,
`lang_rt_chan_recv_timeout`, `lang_rt_chan_try_send`,
`lang_rt_chan_try_recv`, `lang_rt_chan_close`, `lang_rt_chan_destroy`.

- `create(capacity)` takes a message count bound `1..2^31-1` (capacity 0 is
  rejected with `-EINVAL`; unbuffered rendezvous is not implemented) and
  creates an **untyped** channel: send/recv may carry arbitrary sizes and
  recv requires `size` to equal the queued message's size. The
  reference-counted channel struct and a ring of `capacity` `{ptr,len}`
  slots are allocated from the thread-safe heap.
- `create_typed(capacity, elem_size)` creates a channel with a fixed element
  size `1..2^31-1` (invalid capacity/element size returns `-EINVAL`). Every
  `send`/`recv`/`try_send`/`try_recv` on a typed channel requires
  `size == elem_size`; a mismatch returns `-EINVAL` before queueing,
  blocking, or checking closed state, leaving buffered messages untouched.
  `elem_size(chan)` returns 0 for untyped channels, the fixed element size
  for typed channels, or `-EINVAL` for invalid handles. Element checks are
  byte-size based; language-level type identity integration is not part of
  this ABI.
- `send`/`recv` copy exactly `size` bytes into/out of heap-owned messages
  (allowing zero-size messages on untyped channels). Blocking `send` waits
  with futex while the ring is full; blocking `recv` waits while
  empty/open. `try_send`/`try_recv` never block: they return `-EAGAIN` when
  the channel is full / empty-and-open.
- `send_timeout`/`recv_timeout` take a fourth `timeout_ns` argument
  following the common convention: `-ETIMEDOUT` when the deadline expires
  while full/empty-and-open, `-ECANCELED` when the waiting thread/task is
  cancelled, and the usual closed/size/pointer errors (closed+empty recv
  returns `-ENODATA`, closed send returns `-EPIPE`, even with timeout 0).
  A timed-out or cancelled send never enqueues and a timed-out/cancelled
  recv never dequeues; `send`/`recv` are the infinite-timeout forms and are
  cancellation-aware. `try_*` variants never check cancellation.
- For untyped channels, recv size mismatch against the queued message
  returns `-EINVAL` and leaves the message queued. Null value/out with
  nonzero size returns `-EFAULT` (after typed size validation).
- Cross-thread wakeups use a 32-bit epoch word bumped under the channel
  spinlock on every enqueue/dequeue/close, with `futex_wait(epoch)` /
  `futex_wake(epoch, INT_MAX)`; this avoids lost-wakeup races between the
  predicate check and the futex wait.
- `close` is idempotent, wakes all waiters, and allows buffered messages to
  drain: subsequent `send`/`try_send` returns `-EPIPE`, and
  `recv`/`try_recv` on closed+empty returns `-ENODATA` (try variants return
  the same closed-channel errors, not `-EAGAIN`).
- `destroy` requires a closed channel (`-EBUSY` if still open); it
  drains/frees any undrained messages under the channel lock, unlinks the
  handle (validating generation and object identity), and drops the
  table/operation references. Every operation holds a temporary object
  reference across its work, including blocking futex waits, so concurrent
  operations on a handle being destroyed are memory-safe: storage is freed
  only when the last reference drops (deferred free). A wait that wakes
  after close observes closed+empty and returns `-ENODATA` (or `-EINVAL` if
  it looked up after unlink); a blocked sender returns `-EPIPE` (or
  `-EINVAL` if stale). Duplicate concurrent destroys are safe: one
  drains/unlinks and returns 0, the others return `-EINVAL`.
- Return codes: 0 on success, negative errno (`-EAGAIN`, `-EPIPE`,
  `-ENODATA`, `-EINVAL`, `-EFAULT`, `-ENOMEM`, `-ETIMEDOUT`, `-ECANCELED`).

### Tasks
`lang_rt_task_spawn`, `lang_rt_task_join`, `lang_rt_task_join_timeout`,
`lang_rt_task_cancel`, `lang_rt_task_yield`, `lang_rt_task_cancelled`.

- ABI v2+ tasks are implemented as one OS thread per task using the same
  clone/futex machinery and a separate 4096-slot handle table (with guarded
  stacks and generation-tagged handles).
- `task_spawn(entry, arg)` returns an opaque handle `>= 0` or negative
  errno.
- `task_cancel(handle)` looks up the task (acquiring a temporary reference)
  and sets the task's cooperative cancellation flag (`xchg`), then returns
  after releasing the reference. Returns 0, or `-EINVAL` for a bad/stale
  handle. It does not forcibly terminate the thread; a task observes
  cancellation by polling `task_cancelled()`, and any task blocked in a
  mutex/RwLock/condvar/channel/once wait or join wakes within the 10 ms
  cancellation poll interval and returns `-ECANCELED`.
- `task_cancelled()` returns 1 if the current task/thread has a cancellation
  request, else 0 (main thread returns 0). `thread_cancelled()` has the same
  per-thread behavior; both poll the TCB_CANCEL word in the current TLS TCB.
- `task_join(handle)` waits for exit, unlinks the handle, drops references,
  and returns 0, or `-ECANCELED` (`-125`) if cancellation was requested and
  observed when the entry function returned, or `-EINVAL` for an
  invalid/stale/already-joined handle. A joining task/thread that is itself
  cancelled while blocked in the join returns `-ECANCELED` and leaves the
  target handle live/joinable.
  `task_join_timeout(handle, timeout_ns)` additionally returns `-ETIMEDOUT`
  when the target has not finished within the monotonic timeout, leaving the
  target handle live/joinable.
- Cancel racing join is memory-safe: both lookups take references; join
  only unlinks after exit and the TCB/stack are unmapped on the last release.
  `task_cancel` returns 0 if it acquired a reference before unlink (even if
  the task already exited and join later returns 0/`-ECANCELED`), or
  `-EINVAL` if join unlinked first. Duplicate concurrent joins have one
  winner and losers return `-EINVAL`.
- `task_yield()` is `sched_yield(2)`; returns 0.

## Building and linking

```sh
as --64 --fatal-warnings -o librt.o src/runtime/librt_x64.S
ld --build-id=none -z noexecstack -o prog prog.o librt.o
```

The assembly includes `.note.GNU-stack` (no executable stack) and accepts
normal SysV callers; generated machine code or LLVM IR can call any symbol
directly. `src/runtime/librt_llvm.ll` can be verified with
`llvm-as -o /dev/null src/runtime/librt_llvm.ll`.

## Self-test

```sh
python3 tests/runtime/test_librt.py
```

The Python harness invokes only GNU `as`/`ld`/`nm` (no C compiler):

1. assembles `librt_x64.S`, `tests/runtime/selftest_x64.S`,
   `tests/runtime/stress_x64.S`, and `tests/runtime/v4_x64.S` with
   `--fatal-warnings`, and links each test object statically with `librt.o`
   via `ld`;
2. checks the linked binaries are `ET_EXEC` x86-64 with no `PT_INTERP` /
   `PT_DYNAMIC`;
3. checks `librt.o` exports exactly the 134 functions declared in `librt.h`
   and has zero undefined symbols;
4. checks header/assembly/runtime ABI version agreement (v4) and validates
   `librt_llvm.ll` declarations against the header (and with `llvm-as` when
   available);
5. runs 28 modes of the freestanding `selftest` binary, checking exact
   stdout/stderr/exit codes for printing edge values, heap alloc/realloc/
   free/large chunks, string length/concat, checked arithmetic success and
   trap paths (`R0001`/`R0002`/`R0003`, exit 101), direct trap formatting,
   fatal/assert exit 1, frame push/pop/backtrace output, custom exit code,
   ABI version, and the concurrency surface:
   - `u`: 64-bit atomics (load/store/CAS/fetch-add/fetch-sub/swap across
     orderings) and futex wait mismatch/timeout/wake behavior;
   - `A`: extended atomics — 8/16/32-bit load/store/CAS/fetch-add/sub/swap
     and fetch_and/or/xor at all widths, truncation/zero-extension, wrap,
     and invalid-ordering rejection (`-EINVAL`, no memory access);
   - `T`: 8 concurrent OS threads atomically incrementing a shared counter
     (8000 total) plus yield and invalid-handle join;
   - `M`: futex mutex trylock/busy/contention with 4 threads incrementing a
     non-atomic counter under the lock (4000 total);
   - `C`: bounded channel FIFO, size-mismatch, close/drain/error semantics,
     and a blocking producer thread with capacity-2 channel delivering 200
     ordered values to the main thread;
   - `N`: nonblocking `chan_try_send`/`chan_try_recv` (`-EAGAIN` when
     full/empty, closed errors), `chan_create_typed`/`chan_elem_size`,
     fixed element-size validation, and pointer/error edge cases;
   - `W`: RwLock multiple readers, writer exclusion, trylock `-EBUSY`,
     unlock validation, destroy `-EBUSY`/stale `-EINVAL`, handle-table
     capacity (>256 live locks), and 2-writer/3-reader contention (2000
     increments plus reader invariants);
   - `V`: condvar signal/broadcast with 1 and 2 waiters (mutex handoff,
     destroy `-EBUSY` while waiting, invalid handles), once sequential and
     destroy-while-running (`-EBUSY`), and 8 rounds of 4 threads racing
     `once_call` (exactly one init);
   - `K`: task spawn/join, yield, cooperative cancellation (`-ECANCELED`),
     and invalid-handle checks;
6. runs the stress binary in two additional modes:
   - `R`: race/stress coverage — four threads concurrently joining the same
     thread handle (exactly one succeeds, three get `-EINVAL`), stale-handle
     generation protection against slot reuse, 100 iterations of task
     cancel vs join races, 20 iterations of duplicate mutex destroy races,
     mutex destroy vs lock/unlock racing, 30 iterations of channel destroy
     racing a blocked receiver plus duplicate destroy, and 20 iterations of
     channel destroy racing a blocked sender. Return codes are checked
     against the documented concurrency error sets; success prints
     `race-ok`;
   - `G`: stack guard behavior — spawns a worker, dumps `/proc/self/maps`
     before and after join, and the Python harness verifies a 4 KiB
     `---p` guard region immediately below a >=512 KiB `rw-p` stack region
     while the thread is alive and confirms the full mapping is gone after
     join.
7. runs three ABI v4 modes of the freestanding `v4_x64.S` binary (33 total
   modes):
   - `t`: `monotonic_ns`, `sleep_ns` duration, `chan_recv_timeout`/
     `chan_send_timeout` on empty/full channels (`-ETIMEDOUT`, elapsed
     monotonic bounds, zero timeout, closed errors), `mutex_lock_timeout`,
     `cond_wait_timeout` (mutex re-acquired), `rwlock_*_lock_timeout`, and
     `thread_join_timeout`/`task_join_timeout` (timed-out handles remain
     joinable);
   - `c`: cancellation waking blocked waits — a blocked `mutex_lock`,
     `chan_recv`/`chan_send` (thread and task cancellation), `cond_wait`
     (mutex still held on `-ECANCELED`), `rwlock` read/write locks,
     `thread_join`/`task_join` (target handle stays joinable), and
     `once_call` wait (init still runs exactly once) all return
     `-ECANCELED` and report `thread_cancelled() == 1`;
   - `h`: 1500 simultaneous mutex handles (proving the 4096-slot handle
     table exceeds the old 1024 capacity), lock/unlock spot checks, and
     stale-handle rejection after destruction.

The concurrency/stress/timed modes compile and run as freestanding static ELF
binaries on this Linux x86-64 host.

## Known limitations (ABI v4)

- x86-64 Linux only; no ARM64 implementation/parity yet. Freestanding only
  (no libc-linked dynamic profile or CRT/entry glue).
- Tasks/threads are 1:1 OS threads with no work-stealing M:N scheduler, no
  detached/daemon threads, no thread-local destructors, and a fixed
  4096-slot handle table per subsystem (no dynamic growth). Thread stacks
  have a 4 KiB `PROT_NONE` guard page plus 512 KiB usable stack; there is no
  alternate signal stack or graceful stack-overflow recovery/diagnostic
  (overflow faults as a normal SIGSEGV).
- Handles use a 31-bit per-slot generation counter, so ABA aliasing cannot
  occur until generation wrap after 2^31 creations in one slot. Concurrent
  duplicate join/destroy is memory-safe (one winner, losers `-EINVAL`), and
  deferred free may delay final unmap/struct free past the winning call
  while another thread still holds an operation reference.
- Cancellation is cooperative and flag-based (no signals, forced thread
  termination, or cancellation masks): blocked mutex/RwLock/condvar/channel/
  once waits and joins observe a request by polling in 10 ms `futex_wait`
  slices, so wakeup latency is bounded by that poll interval (not an
  immediate cross-futex wake) and operations that complete without blocking
  can still succeed after a cancellation request. `sleep_ns`, raw futex
  waits, `once` init bodies, and user code are not cancellation points.
  There are no timer objects, scope cancellation trees, or continuation
  tasks.
- Atomics cover 8/16/32/64-bit integer widths and fetch_and/or/xor, but
  there is no weak CAS and no lock-backed fallback for non-lock-free types;
  ordering enforcement is runtime validation of the operation/ordering
  pair plus x86-64 TSO hardware mapping, without formal memory-model litmus
  tests or TSan instrumentation. Objects must be naturally aligned for
  guaranteed atomicity.
- Mutexes/RwLocks/condvars have no poisoning, owner tracking, recursion
  detection, or self-deadlock diagnostics. RwLock writer preference is
  best-effort (not strict fairness). Condvar waits can wake spuriously
  (callers must loop on their predicate); timed waits exist but are built
  on relative monotonic deadlines and bounded futex slices rather than
  kernel hrtimers. `once_call` is not reentrant and concurrent destroy
  racing blocked callers can cause those callers to return `-EINVAL`.
  A mutex waiter that times out/cancels can leave the waiter bit set until
  the next unlock (a harmless extra wakeup).
- Channels allocate one heap message per send, require capacity >= 1, and
  have no unbuffered rendezvous. Typed channels enforce only an exact
  byte-size element check; there is no runtime type-tag identity check
  (language-level element typing integration remains). Untyped channels
  still validate recv size against the queued message size.
- Allocator remains a bump/first-fit design with a global spinlock (no
  per-thread arenas; free list is never coalesced) and is not TSan-instrumented
  (freestanding asm build).
- Frame stacks are thread-local via `%fs` (max 256 frames each) but there
  is no unwinding/DWARF integration and no per-thread trap exit isolation
  (traps abort the process via `exit_group`).

## Remaining runtime work (follow-up checklist items)

- M:N work-stealing task scheduler, per-task stacks/suspension points,
  structured scopes, timer objects/deadline scheduling, and signal-based
  immediate cancellation wakeups (instead of poll slices).
- Weak CAS, non-lock-free fallbacks, ARM64 implementation and memory-model
  litmus tests, TSan/CI concurrency suite.
- RwLock strict fairness/deadlock diagnostics, poisoning and owner tracking;
  dynamic handle-table growth if workloads need more than 4096 live handles
  per subsystem.
- Unbuffered rendezvous channels and language-level channel element typing
  integration.
- Startup/entry glue (`_start` stack/args/env, global init/fini ordering,
  cleanup/flush, `main` call) and dynamic-profile (libc-linked) librt variant.
- Allocator refinement: arenas/regions, coalescing, debug poison/sentinel/
  double-free tracking, leak tracking.
- Broader string/buffer helpers (eq/cmp/index/slices/formatted output) and
  stdlib formatting primitives.
- Codegen integration: emit `LangRtFrame` descriptors, push/pop calls, trap
  call sites and runtime header hash in cache keys/object metadata; verify
  direct-vs-LLVM parity; add `librt` build/self-test to the gate once the
  backend calls it.
