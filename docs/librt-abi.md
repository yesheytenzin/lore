# librt — Shared ABI-versioned runtime (ABI v2)

`src/runtime/librt.h` + `src/runtime/librt_x64.S` define the shared runtime
ABI for the direct x86-64 and LLVM backends. `src/runtime/librt_llvm.ll`
mirrors the header as an LLVM IR declaration module. The runtime is
freestanding: GNU `as` assembly, raw Linux x86-64 syscalls, no libc, no CRT,
no C compiler or C codegen path. `librt.o` has no undefined symbols.

ABI v2 supersedes the v1 foundation slice: the reserved concurrency symbol
names are now real implementations (atomics, futex wait/wake, clone-backed
OS threads, futex mutexes, bounded channels, and cooperative tasks) and the
allocator/frame stack are thread-aware.

## Versioning and ABI identity

- `LANG_RT_ABI_VERSION` is `2` (`MAJOR` 2, `MINOR` 0) in `librt.h` and
  `.equ LANG_RT_ABI_VERSION, 2` in `librt_x64.S`; both must stay in sync.
- `uint64_t lang_rt_abi_version(void)` returns the ABI version in `rax`.
  Linked programs should compare it at startup; the self-test asserts the
  header macro, assembly constant, and runtime return value agree.
- The runtime header/hash and ABI version are intended to be part of build
  cache keys and object metadata (`spec/runtime.md` §12.4/§12.7).
- Breaking changes to a symbol signature, struct layout, or observable
  behavior require bumping `LANG_RT_ABI_VERSION`. v2 is a breaking bump
  relative to v1 because the former `-ENOSYS` concurrency stubs now perform
  real work and the frame stack is per-thread. `LANG_RT_STUB_RESULT` remains
  defined for source compatibility only; no symbol returns it in v2.

## Calling convention

System V AMD64 ABI: integer arguments in `rdi, rsi, rdx, rcx, r8, r9`;
integer result in `rax`; callee-saved `rbx, rbp, r12-r15` are preserved by
every runtime function. All lengths/sizes are unsigned 64-bit. Concurrency
handles are opaque non-negative 64-bit tokens encoding `(generation << 8) |
slot` (low 8 bits are the 0..255 slot index, upper bits are a per-slot
generation counter masked to 31 bits); callers must treat them as opaque.
Negative `int64_t` results are negated Linux errno values (e.g. `-22` =
`-EINVAL`).

## Handle tables, generations, and object lifetime

Each concurrency subsystem (threads, tasks, mutexes, channels) has a fixed
256-entry handle table. Each entry is `{object pointer, generation}`. All
handle-backed objects start with a 64-bit atomic reference count at offset
0; a live table entry owns one reference.

- Lookup (`lock`/`trylock`/`unlock`/`send`/`recv`/`close`/`destroy`/`join`/
  `cancel`) takes the internal handle-table spinlock, validates the pointer
  and generation, atomically increments the object reference count, and
  releases the table lock **before** performing the operation. Invalid or
  stale handles return `-EINVAL` without touching freed memory.
- Object creation finds an empty slot under the table lock, inserts the
  pointer, and returns `(slot_generation << 8) | slot`. Each slot's
  generation starts at 0 (so initial allocations return plain slot indices
  0..255 for compatibility) and is advanced when the slot is unlinked, so a
  stale handle cannot alias a later object created in the same slot (until
  the 31-bit generation wraps after 2^31 reuses).
- Destroy/join unlinks the slot (clearing the pointer and advancing the
  slot generation) under the table lock, and drops the table reference.
  Every in-flight operation holds a temporary reference across its work
  (including blocking channel waits); the last reference release invokes
  the type-specific free callback. This deferred-free design makes
  concurrent lookup/destroy/join/cancel/channel operations memory-safe.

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

## Exported symbols (72)

### Identity / process control
`lang_rt_abi_version`, `lang_rt_exit` (raw `exit_group(2)` syscall,
noreturn; terminates all threads in the process).

### Heap (thread-safe)
`lang_rt_alloc`, `lang_rt_free`, `lang_rt_realloc`, plus
`lang_rt_memcpy`, `lang_rt_memset`.

- Allocator is a deterministic mmap-backed bump pointer (64 KiB chunks,
  page-rounded dedicated chunks for large requests) plus a first-fit
  free list, protected by an internal spinlock in ABI v2. Blocks have a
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

### Atomics (64-bit)
`lang_rt_atomic_load_i64`, `lang_rt_atomic_store_i64`,
`lang_rt_atomic_cas_i64`, `lang_rt_atomic_fetch_add_i64`,
`lang_rt_atomic_fetch_sub_i64`, `lang_rt_atomic_swap_i64`.

- Orderings are the Lang ordering integers 0=Relaxed, 1=Acquire,
  2=Release, 3=AcqRel, 4=SeqCst (`LANG_RT_ORDERING_*` in `librt.h`).
- `load` returns the loaded value; `store` returns 0; `cas`, `swap`,
  `fetch_add`, and `fetch_sub` return the **previously observed** value
  (for `cas`, compare the result with `expected`; for the RMW operations
  this is fetch-then-modify semantics).
- x86-64 implementation: plain loads/stores for non-SeqCst (TSO), `xchg`
  for SeqCst stores and swap, `lock cmpxchg` for CAS, `lock xadd` for
  fetch-add/sub. All orderings map to at-least-those barriers; ordering
  values outside 0..4 are treated as SeqCst-equivalent hardware behavior
  rather than rejected.
- 8/16/32-bit atomics, weak CAS, and non-lock-free fallbacks are follow-up
  work (`spec/concurrency.md` §10.9).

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
`lang_rt_thread_spawn`, `lang_rt_thread_join`, `lang_rt_thread_yield`.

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
  NULL entry, `-EAGAIN` when the 256-slot handle table is full, or raw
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
- Concurrent duplicate joins on one handle are safe: all wait for exit, one
  unlinks the slot and returns 0, the losers observe the missing/already
  unlinked slot and return `-EINVAL`; the shared TCB/stack is freed only
  after every join/cancel reference is released.
- Because handles carry a slot generation, a stale thread handle does not
  join a new thread spawned into the reused slot.
- `yield()` is raw `sched_yield(2)`; returns 0.

### Mutexes
`lang_rt_mutex_create`, `lang_rt_mutex_lock`, `lang_rt_mutex_trylock`,
`lang_rt_mutex_unlock`, `lang_rt_mutex_destroy`.

- Handle-based, futex-backed lock word with a reference-counted object
  header. Lock word values: 0 unlocked, 1 locked, 3 locked with waiters
  (bit 1 = waiter present), `0x80000000` destroyed sentinel.
- `lock` uses a fast `lock cmpxchg(0 -> 1)`; on contention it atomically
  marks the waiter bit with a `cmpxchg` loop and waits on
  `futex_wait(word, expected)`. If the word becomes 0 after a wake it
  reacquires via `cmpxchg(0 -> 3)` so the waiter bit is preserved until the
  next unlock wakes the next waiter (no lost wakeups). `unlock` uses
  `cmpxchg(old -> 0)` and wakes one waiter only if the waiter bit was set.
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

### Bounded channels
`lang_rt_chan_create`, `lang_rt_chan_send`, `lang_rt_chan_recv`,
`lang_rt_chan_close`, `lang_rt_chan_destroy`.

- `create(capacity)` takes a message count bound `1..2^31-1` (capacity 0 is
  rejected with `-EINVAL`; unbuffered rendezvous is not implemented). The
  reference-counted channel struct and a ring of `capacity` `{ptr,len}`
  slots are allocated from the thread-safe heap. Returns an opaque handle or
  `-EINVAL`/`-ENOMEM`/`-EAGAIN`.
- `send(chan, value, size)` copies exactly `size` bytes into a heap-owned
  message (allowing zero-size messages), enqueues it FIFO, and blocks with
  futex wait while the ring is full. `recv(chan, out, size)` dequeues in
  FIFO order, blocks while empty/open, and requires `size` to equal the
  queued message size; a mismatch returns `-EINVAL` and leaves the message
  queued. Null value/out with nonzero size returns `-EFAULT`.
- Cross-thread wakeups use a 32-bit epoch word bumped under the channel
  spinlock on every enqueue/dequeue/close, with `futex_wait(epoch)` /
  `futex_wake(epoch, INT_MAX)`; this avoids lost-wakeup races between the
  predicate check and the futex wait.
- `close` is idempotent, wakes all waiters, and allows buffered messages to
  drain: subsequent `send` returns `-EPIPE`, and `recv` on closed+empty
  returns `-ENODATA`.
- `destroy` requires a closed channel; it drains/frees any undrained
  messages under the channel lock, unlinks the handle (validating generation
  and object identity), and drops the table/operation references. Every
  `send`/`recv`/`close`/`destroy` holds a temporary object reference across
  its work, including blocking futex waits, so concurrent operations on a
  handle being destroyed are memory-safe: the ring/struct and message
  storage are freed only when the last reference drops (deferred free).
  A wait that wakes after close observes closed+empty and returns
  `-ENODATA` (or `-EINVAL` if it looked up after unlink); a blocked sender
  returns `-EPIPE` (or `-EINVAL` if stale). Duplicate concurrent destroys
  are safe: one drains/unlinks and returns 0, the others return `-EINVAL`.
- Return codes: 0 on success, negative errno (`-EPIPE`/`-ENODATA`/
  `-EINVAL`/`-EFAULT`/`-ENOMEM`). There are no `try_send`/`try_recv`
  entry points yet.

### Tasks
`lang_rt_task_spawn`, `lang_rt_task_join`, `lang_rt_task_cancel`,
`lang_rt_task_yield`, `lang_rt_task_cancelled`.

- ABI v2 tasks are implemented as one OS thread per task using the same
  clone/futex machinery and a separate 256-slot handle table (with guarded
  stacks and generation-tagged handles).
- `task_spawn(entry, arg)` returns an opaque handle `>= 0` or negative
  errno.
- `task_cancel(handle)` looks up the task (acquiring a temporary reference)
  and sets the task's cooperative cancellation flag (`xchg`), then returns
  after releasing the reference. Returns 0, or `-EINVAL` for a bad/stale
  handle. It does not forcibly terminate the thread; a task observes
  cancellation by polling `task_cancelled()` and should return promptly.
- `task_cancelled()` returns 1 if the current task/thread has a cancellation
  request, else 0 (main thread returns 0).
- `task_join(handle)` waits for exit, unlinks the handle, drops references,
  and returns 0, or `-ECANCELED` (`-125`) if cancellation was requested and
  observed when the entry function returned, or `-EINVAL` for an
  invalid/stale/already-joined handle.
- Cancel racing join is memory-safe: both lookups take references; join
  only unlinks after exit and the TCB/stack are unmapped on the last release.
  `task_cancel` returns 0 if it acquired a reference before unlink (even if
  the task already exited and join later returns 0/`-ECANCELED`), or
  `-EINVAL` if join unlinked first. Duplicate concurrent joins have one
  winner and losers return `-EINVAL`.
- `task_yield()` is `sched_yield(2)`; returns 0.
- Task cancellation while blocked in a channel/mutex is not a wakeup/cancel
  point yet; cancellation is cooperative and checked by the task itself.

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

1. assembles `librt_x64.S`, `tests/runtime/selftest_x64.S`, and
   `tests/runtime/stress_x64.S` with `--fatal-warnings`, and links each test
   object statically with `librt.o` via `ld`;
2. checks the linked binaries are `ET_EXEC` x86-64 with no `PT_INTERP` /
   `PT_DYNAMIC`;
3. checks `librt.o` exports exactly the 72 functions declared in `librt.h`
   and has zero undefined symbols;
4. checks header/assembly/runtime ABI version agreement (v2) and validates
   `librt_llvm.ll` declarations against the header (and with `llvm-as` when
   available);
5. runs 24 modes of the freestanding `selftest` binary, checking exact
   stdout/stderr/exit codes for printing edge values, heap alloc/realloc/
   free/large chunks, string length/concat, checked arithmetic success and
   trap paths (`R0001`/`R0002`/`R0003`, exit 101), direct trap formatting,
   fatal/assert exit 1, frame push/pop/backtrace output, custom exit code,
   ABI version, and the ABI v2 concurrency surface:
   - `u`: atomics (load/store/CAS/fetch-add/fetch-sub/swap across orderings)
     and futex wait mismatch/timeout/wake behavior;
   - `T`: 8 concurrent OS threads atomically incrementing a shared counter
     (8000 total) plus yield and invalid-handle join;
   - `M`: futex mutex trylock/busy/contention with 4 threads incrementing a
     non-atomic counter under the lock (4000 total);
   - `C`: bounded channel FIFO, size-mismatch, close/drain/error semantics,
     and a blocking producer thread with capacity-2 channel delivering 200
     ordered values to the main thread;
   - `K`: task spawn/join, yield, cooperative cancellation (`-ECANCELED`),
     and invalid-handle checks;
6. runs the stress binary in two additional modes (26 total modes):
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

The concurrency/stress modes compile and run as freestanding static ELF
binaries on this Linux x86-64 host.

## Known limitations (ABI v2)

- x86-64 Linux only; no ARM64 implementation/parity yet. Freestanding only
  (no libc-linked dynamic profile or CRT/entry glue).
- Tasks/threads are 1:1 OS threads with no work-stealing M:N scheduler, no
  detached/daemon threads, no thread-local destructors, and a fixed
  256-slot handle table per subsystem. Thread stacks have a 4 KiB
  `PROT_NONE` guard page plus 512 KiB usable stack; there is no alternate
  signal stack or graceful stack-overflow recovery/diagnostic (overflow
  faults as a normal SIGSEGV).
- Handles use a 31-bit per-slot generation counter, so ABA aliasing cannot
  occur until generation wrap after 2^31 creations in one slot. Concurrent
  duplicate join/destroy is memory-safe (one winner, losers `-EINVAL`), and
  deferred free may delay final unmap/struct free past the winning call
  while another thread still holds an operation reference.
- Task cancellation is cooperative and does not wake tasks blocked in
  channel/mutex waits; there are no timers or scope cancellation trees.
- Channels allocate one heap message per send, require capacity >= 1,
  enforce exact element size on recv, and have no try/nonblocking ops.
- Atomics are 64-bit only; no 8/16/32-bit ops, weak CAS, or fallback locks.
  Mutexes have no RwLock/condvar companions, no poisoning, and no owner
  tracking/self-deadlock detection.
- Allocator remains a bump/first-fit design with a global spinlock (no
  per-thread arenas; free list is never coalesced) and is not TSan-instrumented
  (freestanding asm build).
- Frame stacks are thread-local via `%fs` (max 256 frames each) but there
  is no unwinding/DWARF integration and no per-thread trap exit isolation
  (traps abort the process via `exit_group`).

## Remaining runtime work (follow-up checklist items)

- M:N work-stealing task scheduler, per-task stacks/suspension points,
  channel/mutex/timer cancellation points, structured scopes, timers.
- Full atomics surface (widths, weak CAS, fetch_and/or/xor), ARM64
  implementation and memory-model litmus tests, TSan/CI concurrency suite.
- RwLock/condvar/once primitives, debug deadlock detection and poisoning.
- Nonblocking channel ops, unbuffered rendezvous channels, and channel
  element typing integration.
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
