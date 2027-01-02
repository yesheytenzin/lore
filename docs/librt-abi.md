# librt — Shared ABI-versioned runtime (ABI v6)

`src/runtime/librt.h` defines the shared ABI v6 runtime surface and
`src/runtime/librt_llvm.ll` mirrors it as an LLVM IR declaration module.
There are three freestanding, raw-syscall assembly implementations of that
surface: `src/runtime/librt_x64.S` (x86-64, used by the direct x86-64 and
LLVM backends), `src/runtime/librt_arm64.S` (AArch64 Linux), and
`src/runtime/librt_riscv64.S` (RISC-V 64 Linux, LP64/rv64ima). All are
GNU-as-compatible assembly with no libc, no CRT, no C compiler or C codegen
path, and both export the same 223 symbols with no undefined symbols.

ABI v6 is a backward-compatible extension of v5: all 143 v5 symbols keep
their signatures and behavior, and two reclamation entry points are added:
`lang_rt_str_free` (validated explicit free of heap-owned string buffers
such as `lang_rt_str_concat` results), `lang_rt_heap_stats` (fixed
80-byte allocator/reclamation snapshot), and `lang_rt_heap_alloc_bytes`
(lock-free cumulative allocated-capacity byte counter used by deterministic
allocation-byte benchmark probes). The allocator also keeps per-thread
small-block magazines on both x86-64 and AArch64. The ABI surface is further extended
additively with 42 `os_*` runtime entry points backing `stdlib/os.lore`
(described in the Exported symbols section), plus six
mutex/rwlock embedded-payload entry points and four locked-guard payload
entry points (`mutex_guard_get/set`, `rwlock_guard_get/set`), bringing the
current v6 surface to 223 symbols. The allocator now keeps a chunk
range registry, records coalescing/alloc/free/double-free statistics, makes
double `lang_rt_free` a safe counted no-op, and string/task cancellation is
signal-assisted (SIGUSR1 + targeted futex wake handshake) with no periodic
polling fallback. ABI v6 adds reclamation inspection/ownership APIs, the
`os_*` entry points, and the locked-payload mutex/rwlock entry points; all
are additive, no v5 signature or layout changed, and existing programs linked
against v5 semantics continue to work.

ABI v5 adds a bounded M:N task scheduler and concurrency support surface:
tasks no longer map one dedicated OS thread each. The runtime lazily starts
a bounded pool of `N` worker OS threads (default 4, max 64, configurable
with `lang_rt_task_scheduler_init`) and multiplexes `M` task submissions
over them through per-worker FIFO local run queues with work stealing and
delayed tasks. Running
tasks switch onto guarded task stacks acquired from a bounded reuse pool
(512 KiB usable + 4 KiB `PROT_NONE` guard) and switch back on return; task
TCBs are pooled/reused too. v5 also adds explicit graceful
`lang_rt_task_scheduler_shutdown`, `lang_rt_task_scheduler_workers`, a
fixed-layout `LangRtTaskStats` snapshot
(`lang_rt_task_scheduler_stats`), one-shot timer handles
(`lang_rt_timer_create`/`create_owned`/`arm`/`cancel`/`destroy`/`join`/`join_timeout`/`close`)
dispatched by the dedicated timer thread and callback helper threads, and `lang_rt_task_spawn_delayed`. All ABI v4 symbols, signatures, and
join/cancel semantics are preserved; v5 is a breaking bump because
`task_spawn` no longer has 1:1 OS-thread implementation behavior (tasks can
share workers, and the scheduler has an explicit lifecycle).

ABI v4 extends the v3 concurrency surface with monotonic timing
(`lang_rt_monotonic_ns`, `lang_rt_sleep_ns`), timed blocking primitives
(`mutex_lock_timeout`, `chan_send_timeout`, `chan_recv_timeout`,
`rwlock_*_lock_timeout`, `cond_wait_timeout`, `thread_join_timeout`,
`task_join_timeout`) that return `-ETIMEDOUT`, thread cancellation
(`lang_rt_thread_cancel`/`lang_rt_thread_cancelled`), cancellation-aware
futex waits that wake blocked threads/tasks and return `-ECANCELED`, and
4096-slot base handle tables per subsystem (compatibly extended in v5 to
65536 slots). ABI v3 added 8/16/32-bit atomics,
fetch_and/or/xor, atomic ordering validation, nonblocking and typed channel
operations, RwLock/condvar/once primitives, and enlarged the handle table
from 256 to 1024 slots. ABI v2 superseded the v1 foundation slice by
turning the reserved concurrency symbols into real implementations
(atomics, futex wait/wake, clone-backed OS threads, futex mutexes, bounded
channels, and cooperative tasks) and making the allocator/frame stack
thread-aware.

## ARM64 implementation status

`src/runtime/librt_arm64.S` implements the complete ABI v6 surface for
AArch64 Linux with full symbol parity (223/223 exported symbols, verified by
`tests/runtime/test_librt_arm64.py` against `librt.h`):

| Group | Symbols | Status |
|---|---|---|
| ABI identity/control, raw write/print/eprint, traps/fatal/assert, checked bounds/integer ops, strings (incl. `str_free`), frames/backtrace | 42 | Implemented |
| Heap allocator/realloc/free/stats/allocated-bytes and memcpy/memset | 7 | Implemented |
| Monotonic timing and sleep (`monotonic_ns`, `sleep_ns`) | 2 | Implemented |
| OS/process (`os_args_count`, `os_arg`, `os_env`, `os_env_exists`, `os_exit`, `os_cwd`, `os_chdir`, `os_file_exists`, `os_file_read`, `os_file_write`, `os_file_remove`, `os_file_append`, `os_file_size`, `os_file_copy`, `os_mkdir`, `os_rmdir`, `os_rename`, `os_dir_exists`, `os_spawn`, `os_wait`, `os_wall_time_secs`, `os_wall_time_ns`) | 22 | Implemented |
| 8/16/32/64-bit atomics (load/store/CAS/swap/fetch_add/sub/and/or/xor, ordering validation) | 36 | Implemented |
| Raw futex wait/wake | 2 | Implemented |
| Threads (clone-backed spawn/join/join_timeout/cancel/cancelled/yield) | 6 | Implemented |
| Mutex (create/typed-payload create/get/set/lock/lock_timeout/trylock/unlock/destroy) | 9 | Implemented |
| Channels (bounded/typed, blocking/try/timeout send/recv, close/destroy, elem_size) | 11 | Implemented |
| RwLock (typed-payload create/get/set, read/write lock, trylock, timeout, unlock, destroy) | 13 | Implemented |
| Condvar (create/wait/wait_timeout/signal/broadcast/destroy) | 6 | Implemented |
| Once (create/call/destroy) | 3 | Implemented |
| Tasks + bounded M:N scheduler (spawn/delayed/join/join_timeout/cancel/yield/cancelled, init/workers/stats/shutdown) | 11 | Implemented |
| Timer handles (create/arm/cancel/destroy) | 4 | Implemented |
| IPv4 numeric sockets (`os_net_socket/bind/listen/accept/connect/send/recv/sendto/recvfrom/close/local_port`) | 11 | Implemented |
| IPv6/dual-stack numeric sockets (`os_net_socket6/bind6/connect6/sendto6/recvfrom6`; shared listen/accept/send/recv/close/local_port) | 5 | Implemented |
| AF_UNIX sockets (`os_net_unix_socket/bind/connect`; shared listen/accept/send/recv/close, explicit path cleanup) | 3 | Implemented |

The AArch64 runtime uses raw Linux AArch64 syscalls (`svc #0`) with the
AArch64 syscall numbering, `tpidr_el0` as the thread pointer (TCB base,
with `clone(CLONE_SETTLS)` per thread/worker), LL/SC (`ldaxr`/`stlxr`)
atomics and spinlocks, and raw AArch64 `clone` argument order
(`flags, stack, parent_tidptr, tls, child_tidptr`). Handles, generations,
reference-counted deferred free, object layouts, error values, scheduler
protocols, timer/delayed-task ordering, and cooperative cancellation match
the x86-64 implementation and `librt.h`. `librt_x64.S` is unchanged and
remains the implementation linked by the existing build/LLVM pipelines; the
ARM64 runtime is validated standalone under `qemu-aarch64-static` (or
`qemu-aarch64`) and is also linked into direct ARM64 executables by
`lang build --backend=arm64 --runtime=shared` (with the same
`tests/runtime/test_shared_runtime.py` parity checks when an AArch64
assembler/linker and QEMU are available).

## RISC-V 64 implementation status

`src/runtime/librt_riscv64.S` implements the complete ABI v6 surface for
RISC-V 64 Linux with exact 220-symbol parity against `librt.h`, verified by
`tests/runtime/test_librt_riscv64.py` (assembled with
`clang --target=riscv64-linux-gnu -c`, checked with `nm`/`readelf`, linked
into freestanding C selftests by the built-in RISC-V linker, and executed
under `qemu-riscv64-static` including trap modes). It follows the LP64
calling convention: integer/pointer arguments in `a0..a7`, scalar `f64`
arguments in `fa0..fa7`, returned `LangStr` in `a0` (data)/`a1` (len), and two
`LangStr` arguments in `a0/a1` and `a2/a3`. All OS access uses raw Linux
RISC-V syscalls (`ecall`), atomics use the RV64A baseline instructions, and
the thread control block is addressed through `tp`. The runtime is wired into
`lang build --backend=riscv64 --runtime=shared`/`--link-runtime` in
`src/build/build.c` with a fixed-name RISC-V adapter object providing the
descriptor-to-`LangStr` `__lang_rt_str_concat` shim; the runtime source is
assembled with `-march=rv64ima -mabi=lp64` and linked by the built-in RISC-V
ELF linker (no external RISC-V cross linker is required).
`tests/runtime/test_shared_runtime.py` validates inline/shared byte
determinism, symbol resolution, ABI probe execution, `--min-size`, and trap
parity under QEMU.

## Versioning and ABI identity

- `LANG_RT_ABI_VERSION` is `6` (`MAJOR` 6, `MINOR` 0) in `librt.h` and
  `.equ LANG_RT_ABI_VERSION, 6` in `librt_x64.S`, `librt_arm64.S`, and
  `librt_riscv64.S`; all must stay in sync.
  ABI v5 constants include `LANG_RT_TASK_DEFAULT_WORKERS = 4`,
  `LANG_RT_TASK_MAX_WORKERS = 64`, `LANG_RT_TASK_STACK_BYTES = 524288`,
  `LANG_RT_TASK_STACK_GUARD_BYTES = 4096`, and
  `LANG_RT_TASK_STATS_BYTES = 96`; the `LangRtTaskStats` layout is a
  fixed-offset ABI checked by the runtime and TSan harness tests.  ABI v6
  adds `LANG_RT_HEAP_STATS_BYTES = 80` and the fixed-offset
  `LangRtHeapStats` layout (`+0 chunk_bytes`, `+8 live_bytes`,
  `+16 peak_live_bytes`, `+24 alloc_count`, `+32 free_count`,
  `+40 realloc_count`, `+48 coalesce_count`, `+56 double_free_count`,
  `+64 chunk_count`, `+72 reserved=0`), plus
  `LANG_RT_LOCK_PAYLOAD_MAX = 256` for the mutex/rwlock payload size bound.
- `uint64_t lang_rt_abi_version(void)` returns the ABI version (in `rax` on
  x86-64, `x0` on AArch64). Linked programs should compare it at startup;
  the self-tests assert the header macro, assembly constants, and runtime
  return value agree.
- The runtime header/hash and ABI version are intended to be part of build
  cache keys and object metadata (`spec/runtime.md` §12.4/§12.7).
- Breaking changes to a symbol signature, struct layout, or observable
  behavior require bumping `LANG_RT_ABI_VERSION`. v6 is a compatible
  extension of v5 (additive entry points only, no changed signature/layout).
  v5 is a breaking bump
  relative to v4 because the task implementation moved from one dedicated
  OS thread per task to a bounded M:N worker pool (observable through
  concurrency/worker count, stack mapping/PID/TID behavior, and the new
  explicit scheduler lifecycle/stats/timer APIs). v4 was a breaking bump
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
  only; no symbol returns it in v2..v6.

## Calling convention

`librt_x64.S` follows the System V AMD64 ABI: integer arguments in
`rdi, rsi, rdx, rcx, r8, r9`; integer result in `rax`; callee-saved
`rbx, rbp, r12-r15` are preserved by every runtime function.

`librt_arm64.S` follows the AAPCS64 ABI: integer/pointer arguments in
`x0..x7` (stack arguments in the usual overflowing-argument area if any;
the public ABI needs at most eight integer arguments), integer result in
`x0`; callee-saved `x19..x28`, frame pointer `x29`, and link register `x30`
are preserved; `sp` is 16-byte aligned at every call boundary. A returned
`LangStr` uses `x0` (data) and `x1` (len); two `LangStr` arguments use
`x0/x1` and `x2/x3`; `bool` arguments are 0/1 in the low byte of the
register. The C declarations in `librt.h` are therefore directly callable
from AAPCS64 code compiled for AArch64. `librt_arm64.S` uses labels and
macros accepted by both GNU `as` (AArch64) and clang's integrated AArch64
assembler.

In both implementations all lengths/sizes are unsigned 64-bit. Concurrency
handles are opaque non-negative 64-bit tokens: low 12 bits hold `slot[11:0]`,
bits 12..42 hold a per-slot generation counter masked to 31 bits, and bits
43..46 hold `slot[15:12]` for extended slots 4096..65535 (base slots 0..4095
therefore keep the exact v4/v5 `(generation << 12) | slot` encoding).
Callers must treat handles as opaque. Negative `int64_t` results are negated
Linux errno values (e.g. `-22` = `-EINVAL`, `-110` = `-ETIMEDOUT`, `-125` =
`-ECANCELED`).

## Handle tables, generations, and object lifetime

Each concurrency subsystem (threads, tasks, mutexes, channels, RwLocks,
condvars, once, timers) has its own descriptor-protected handle table
starting at 65536 entries (`LANG_RT_HANDLE_SLOTS`;
`LANG_RT_HANDLE_BASE_SLOTS` is 4096) and growing dynamically by doubling up
to `LANG_RT_HANDLE_MAX_SLOTS` (1048576) when full. Each entry is
`{object pointer, generation}`. All handle-backed objects start with a
64-bit atomic reference count at offset 0; a live table entry owns one
reference.

- Lookup (`lock`/`trylock`/`unlock`/`send`/`recv`/`wait`/`signal`/`destroy`/
  `join`/`cancel`/`once_call`/...) takes that subsystem's per-table
  descriptor spinlock, validates the pointer and generation, atomically
  increments the object reference count, and releases the table lock
  **before** performing the operation. Invalid or stale handles return
  `-EINVAL` without touching freed memory.
- Object creation finds an empty slot under the table lock (using a
  per-table next-slot hint to avoid O(n) rescans for sequential creation),
  inserts the pointer, and returns the encoded handle. Slots 0..4095 return
  `(generation << 12) | slot` exactly as in v4; slots 4096..65535 add the
  slot high nibble in bits 43..46; slots 65536..1048575 add slot[19:16] in
  bits 47..50. When a table is full, creation allocates a doubled entry
  array (zero-filled via `mmap`), copies the old entries under the table
  lock, unmaps the old array, and retries; allocation failure or the
  1,048,576-slot ceiling returns the same `-EAGAIN`/failure result as before.
  Each slot's generation starts at 0 (fresh base-slot allocations therefore
  return plain indices) and advances when the slot is unlinked, so a stale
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

`LangRtTaskStats` (ABI v5, 96 bytes, all `uint64_t`):

| Offset | Field | Meaning |
|---|---|---|
| `+0` | `workers_configured` | configured worker count (default 4) |
| `+8` | `worker_threads` | live scheduler worker OS threads |
| `+16` | `queue_depth` | runnable tasks waiting in local/stealable queues |
| `+24` | `active_tasks` | tasks currently executing on workers |
| `+32` | `delayed_tasks` | delayed tasks waiting for deadline |
| `+40` | `tasks_submitted` | tasks accepted since last scheduler start |
| `+48` | `tasks_completed` | task entries that returned this run |
| `+56` | `task_stacks_cached` | guarded task stacks in the reuse pool |
| `+64` | `task_stacks_created` | task stacks mapped this run |
| `+72` | `task_tcbs_cached` | task TCBs in the reuse pool |
| `+80` | `timers_armed` | timer handles currently armed |
| `+88` | `reserved` | always zero |

`LangRtHeapStats` (ABI v6, 80 bytes, all `uint64_t`):

| Offset | Field | Meaning |
|---|---|---|
| `+0` | `chunk_bytes` | total bytes mapped in heap chunks |
| `+8` | `live_bytes` | sum of capacities of live allocated blocks |
| `+16` | `peak_live_bytes` | high-water mark of `live_bytes` |
| `+24` | `alloc_count` | successful block allocations (incl. realloc growth) |
| `+32` | `free_count` | successful block frees |
| `+40` | `realloc_count` | realloc calls with non-NULL ptr and size > 0 |
| `+48` | `coalesce_count` | adjacent free-block coalescing merges |
| `+56` | `double_free_count` | double frees detected and skipped safely |
| `+64` | `chunk_count` | heap chunks mmap'd since process start |
| `+72` | `reserved` | always zero |

## Exported symbols (223)

### Identity / process control
`lang_rt_abi_version`, `lang_rt_exit` (raw `exit_group(2)` syscall,
noreturn; terminates all threads in the process).

### OS/process and filesystem (stdlib `std::os`)
`lang_rt_os_args_count`, `lang_rt_os_arg`, `lang_rt_os_env`,
`lang_rt_os_env_exists`, `lang_rt_os_env_raw`, `lang_rt_os_exit`,
`lang_rt_os_cwd`, `lang_rt_os_chdir`, `lang_rt_os_file_exists`,
`lang_rt_os_file_read`, `lang_rt_os_file_write`, `lang_rt_os_file_remove`,
`lang_rt_os_file_append`, `lang_rt_os_file_size`, `lang_rt_os_file_copy`,
`lang_rt_os_mkdir`, `lang_rt_os_rmdir`, `lang_rt_os_rename`,
`lang_rt_os_dir_exists`, `lang_rt_os_list_dir`, `lang_rt_os_spawn`,
`lang_rt_os_spawn_ex`, `lang_rt_os_wait`, `lang_rt_os_wall_time_secs`,
`lang_rt_os_wall_time_ns`, `lang_rt_os_fd_open`, `lang_rt_os_fd_read`,
`lang_rt_os_fd_write`, `lang_rt_os_fd_seek_set`, `lang_rt_os_fd_seek_cur`,
`lang_rt_os_fd_seek_end`, `lang_rt_os_fd_close`, `lang_rt_os_fd_stat`,
`lang_rt_os_stat`, `lang_rt_os_lstat`, `lang_rt_os_fd_truncate`,
`lang_rt_os_truncate`, `lang_rt_os_chmod`, `lang_rt_os_fchmod`,
`lang_rt_os_symlink`, `lang_rt_os_readlink`, `lang_rt_os_pipe`. Native
x86-64 and AArch64 implementations use freestanding Linux syscalls
(`/proc/self` for argv/environ on native, bounded 64 KiB reads; paths
truncated at NUL); the VM maps the same builtins to host POSIX calls.
`os_spawn(path, args)` forks/clones and execs `path` directly with argv
built from NUL-terminated `args` (no shell), reporting exec errors
synchronously through a close-on-exec pipe; `os_spawn_ex(path, spec)` takes a
strict packed process specification with `-1`/fd stdio redirection, optional
cwd, and optional raw environment blob (validated, bounded, no implicit
shell), and both use close-on-exec descriptors. `os_wait(pid)` waits with
wait4/waitpid and decodes exit code, 128+signal, or negative errno.
`os_file_copy` streams in bounded 64 KiB chunks through read/write loops and
returns bytes copied or negative errno. Raw descriptor entry points always
open with `O_CLOEXEC`; `os_fd_read`, `os_readlink`, `os_stat`/`os_lstat`,
`os_fd_stat`, and `os_list_dir` return packed status-prefixed byte strings
(validated by the safe `std::os` wrappers) and fail with negative errno
values; `os_pipe` returns `(read_fd << 32) | write_fd` or negative errno;
`os_list_dir` returns NUL-separated names excluding `.`/`..` and caps total
name bytes at 256 KiB; `os_spawn_ex` validates its 28-byte header plus
cwd/env/args lengths exactly and returns `-EINVAL` on malformed input.
These extend `std::os` and are additive to the existing v5/v6
concurrency/reclamation/payload surface.

### IPv4/IPv6 numeric sockets (stdlib `std::net`)
IPv4 family: `lang_rt_os_net_socket`, `lang_rt_os_net_bind`,
`lang_rt_os_net_listen`, `lang_rt_os_net_accept`, `lang_rt_os_net_connect`,
`lang_rt_os_net_send`, `lang_rt_os_net_recv`, `lang_rt_os_net_sendto`,
`lang_rt_os_net_recvfrom`, `lang_rt_os_net_close`,
`lang_rt_os_net_local_port`. IPv6/dual-stack family:
`lang_rt_os_net_socket6`, `lang_rt_os_net_bind6`,
`lang_rt_os_net_connect6`, `lang_rt_os_net_sendto6`,
`lang_rt_os_net_recvfrom6`. Both freestanding runtimes create AF_INET or
AF_INET6 TCP/UDP sockets with `SOCK_CLOEXEC`, `SOCK_NONBLOCK`, and
`SO_REUSEADDR`; `socket6` additionally clears `IPV6_V6ONLY` (dual-stack) and
closes the descriptor if either option setup fails. The VM maps the same
builtins to host POSIX sockets with matching flags. Every operation validates
bounded timeouts (`0..65535` ms) and payloads (`LANG_RT_NET_IO_MAX =
1048576`), polls with a monotonic deadline, and returns `0`/byte count or a
negative Linux errno (including `-ETIMEDOUT`, `-EINVAL`, `-E2BIG`,
`-EAFNOSUPPORT`). IPv6 specs/results use raw network-order 16-byte address
values plus little-endian `i32` fields: bind6 `[port][addr]` (exact 20 bytes),
connect6 `[timeout][port][addr]` (exact 24 bytes), sendto6
`[timeout][port][addr][data]` (>=24 bytes), recvfrom6 `[timeout][max]` (exact
8 bytes) returning `[status][port][addr][data]` (24-byte header plus payload).
`recv` returns payload bytes directly on success, an empty string on EOF, and
a zeroed `max_bytes + 4` byte string with a little-endian `i32` errno prefix
on error (so the stdlib wrapper distinguishes errors without byte-wise
slicing); `recvfrom6` returns a zeroed 24-byte status header on error.
`local_port` and the shared listen/accept/send/recv/close entry points are
family-agnostic and use sockaddr_in6 storage for getsockname. DNS resolution
and IPv6 zone/scope IDs are never performed by the runtime; bounded
deterministic DNS lives in safe `std::net` code over these sockets and the
bounded `os_file_read`/`os_file_exists` primitives. Descriptor close ownership
stays explicit via `lang_rt_os_net_close`; bind/listen/connect/send/recv
failures leave the caller's descriptor open, and traps abort without implicit
cleanup (the OS reclaims descriptors on exit).

### AF_UNIX sockets (stdlib `std::net`)
`lang_rt_os_net_unix_socket`, `lang_rt_os_net_unix_bind`, and
`lang_rt_os_net_unix_connect`. Both freestanding runtimes create AF_UNIX
stream/datagram sockets with `SOCK_CLOEXEC` and `SOCK_NONBLOCK` (kind 1 =
stream, 2 = datagram; other kinds fail `-EINVAL`). Bind paths are raw path
bytes and connect specs are little-endian `i32 timeout_ms` (0..65535) followed
by raw path bytes; paths must be 1..`LANG_RT_NET_UNIX_PATH_MAX` (107) bytes
with no embedded NUL (empty/embedded NUL `-EINVAL`, overlong
`-ENAMETOOLONG`) and are copied into zeroed `sockaddr_un` structures with
explicit `2 + path_len + 1` lengths (no abstract namespace). The VM maps the
same builtins to host POSIX sockets with matching validation and nonblocking
connect polling via a monotonic deadline. `socket_unix`/`bind_unix`/
`connect_unix` never unlink existing paths or create parent directories;
callers close explicitly via `lang_rt_os_net_close` and clean up paths with
`std::net::unix_unlink` (existing `os_file_remove`). Existing family-agnostic
listen/accept/send/send_all/recv entry points operate on AF_UNIX stream and
connected datagram descriptors.

### Time (CLOCK_MONOTONIC) and timers
`lang_rt_monotonic_ns`, `lang_rt_sleep_ns`, `lang_rt_timer_create`,
`lang_rt_timer_create_owned`, `lang_rt_timer_arm`, `lang_rt_timer_cancel`,
`lang_rt_timer_destroy`, `lang_rt_timer_join`, `lang_rt_timer_join_timeout`,
`lang_rt_timer_close`.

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
  wait and thread/task join is cancellation-aware and publishes its futex
  address in the cancellation TCB. `thread_cancel`/`task_cancel` sets the
  flag, sends `SIGUSR1` to the target OS thread with `tgkill` (the running
  worker's tid for a task) so any blocking syscall returns `-EINTR`, and
  performs a targeted `futex_wake` handshake until the published wait
  address clears. There is no periodic `futex_wait` timeout/polling slice in
  ABI v6: infinite waits block with an infinite timeout and still wake
  immediately on cancellation. When the flag is observed while blocked, the
  wait returns `-ECANCELED`.
  Cancellation remains cooperative (no forced termination): signals are used
  only to interrupt a blocked syscall, and a non-blocking operation that
  completes without waiting can still succeed after a cancellation request.
  The signal handler is a bare return with no memory accesses, locks,
  allocation or errno writes, so it is async-signal-safe and reentrant; the
  x86-64 action uses an `SA_RESTORER` `rt_sigreturn` trampoline and no
  `SA_RESTART`, and AArch64 uses an `rt_sigreturn` stub. The handler is
  installed lazily on the first cancellation (normal context, serialized by
  an internal spinlock), saving the previous `SIGUSR1` disposition, and
  restored in `lang_rt_exit` before `exit_group`; while cancellation is in
  use the runtime reserves `SIGUSR1`. Programs that install their own
  `SIGUSR1` handler after the first cancellation, or block `SIGUSR1`, are
  outside the supported contract.

### Heap (thread-safe, ABI v6 reclamation stats)
`lang_rt_alloc`, `lang_rt_free`, `lang_rt_realloc`, `lang_rt_heap_stats`,
`lang_rt_heap_alloc_bytes`, plus `lang_rt_memcpy`, `lang_rt_memset`.

- Allocator is a deterministic mmap-backed bump pointer (64 KiB chunks,
  page-rounded dedicated chunks for large requests) plus segregated
  free lists, protected by an internal spinlock in ABI v2+. Blocks still
  have the same 16-byte header shape (capacity at `ptr-16`, metadata at
  `ptr-8`, returned pointers 16-byte aligned) and now carry boundary tags:
  `ptr-8` stores the previous physical block's total size in bits 4..63 and
  a free flag in bit 0. Each chunk reserves a 16-byte zero-capacity sentinel
  at its bump frontier/end so the next physical header and its `prev_total`
  are always valid.
- Freed blocks with capacity `<= 4096` bytes are kept on exact 16-byte
  size-class lists (256 classes: `capacity/16 - 1`); larger blocks go on
  a single overflow list. Lists are doubly linked through the first 16 bytes
  of a free payload for O(1) unlink during coalescing. `alloc` pops the
  exact/smallest non-empty class at or above the requested capacity
  (bounded scan up to 256 buckets), or first-fit searches the overflow list
  for large requests / class miss. When a reused block has at least 32 bytes
  of excess capacity, the block is split: the taken block is trimmed to the
  requested capacity and the remainder (after its own 16-byte header) is
  returned to the appropriate class/overflow list.
- `free` coalesces a block with both adjacent physical neighbours when they
  are free (using the boundary tags and unlink from their size class), then
  inserts the merged block into the resulting class/overflow list. This
  allows repeated alloc/free churn to reuse adjacent space for larger
  requests instead of growing the heap. On both x86-64 and AArch64 each OS
  thread also keeps a small per-thread exact-size magazine for blocks up to
  512 bytes (32 size classes, capped at 16 cached blocks per class) in its
  TCB, so hot small alloc/free pairs avoid arena locking; cache
  hits/misses update shared `LangRtHeapStats` counters atomically and cached
  blocks use a distinct cached flag so double-free stays safe and `str_free`
  rejects them; spawned threads, scheduler workers, the timer thread and
  detached timer-callback helpers flush magazines on exit. On x86-64 the
  allocator further shards chunks, bump frontiers, and segregated/overflow
  free lists across 16 cache-line-aligned arenas (each block header encodes
  its 4-bit owning arena id in the low bits of `payload-16`, since block
  capacities are multiples of 16); main uses arena 0 for deterministic
  single-thread layout while spawned threads/workers lazily claim
  round-robin arenas in `TCB_ARENA_ID`. The x86-64/AArch64 allocation fast
  paths read the TLS-ready flag and thread pointer directly instead of
  calling the lazy TLS bootstrap on every hit, and x86-64 pushes only `rbx`
  on the magazine fast path (pushing `r12`/`r13` only for the arena slow
  path). Large allocations, cross-thread
  frees, `realloc` growth/copy, `str_free` header walks, and thread-exit
  magazine flushes therefore acquire only the owning arena's lock (never
  holding two arena locks simultaneously), while a dedicated
  `lang_rt_chunk_reg_lock` guards chunk registration and `lang_rt_heap_stats`
  reads the atomic counters lock-free. On AArch64 large/overflow blocks,
  `realloc` and `str_free` reclamation still take the global heap lock. The
  deterministic receipt benchmark (`tests/runtime/bench_librt.c`) includes
  an adjacent-block coalescing assertion in addition to the existing
  canary/realloc churn.
- `alloc(0)` returns a unique non-NULL 16-byte block; allocation failure
  returns `NULL`.
- `free(NULL)` is a no-op. Freed blocks go on the appropriate free list
  and may be reused by later allocations. In ABI v6 immediate double-free
  detection uses the free flag (including a block that was coalesced into a
  previous free neighbour): the second free is skipped and counted in
  `LangRtHeapStats.double_free_count`. Fully arbitrary stale/interior
  pointers still remain outside the `lang_rt_free` contract; use
  `lang_rt_str_free` for validated pointer ownership checks.
- ABI v6 records up to 4096 chunk ranges `[base, base+len)` under the heap
  lock (the chunk and stats counters remain accurate beyond that registry
  cap). `lang_rt_heap_stats(out, size)` fills the 80-byte snapshot under the
  lock and returns 0, or `-EINVAL` for NULL/`size < LANG_RT_HEAP_STATS_BYTES`.
  `live_bytes` returns to its baseline once callers release their blocks,
  which is used by the GC/reclamation stress tests to detect leaks.
  `lang_rt_heap_alloc_bytes()` returns a lock-free `uint64_t` snapshot of the
  cumulative capacity bytes of successful allocations (including realloc
  growth); it is not reset and is used only for deterministic benchmark
  accounting, not for live-heap or leak decisions.
- Reclamation strategy: the runtime is explicit-ownership (manual free/
  realloc plus coalescing free lists), not tracing GC; there is no implicit
  root scanning. Generated strings returned by `lang_rt_str_concat` are
  caller-owned and can be released with `lang_rt_free` or the validated
  `lang_rt_str_free` hook. Codegen temporaries are not yet automatically
  freed; language-level reclamation integration remains a follow-up.
- `realloc(NULL, n)` = `alloc(n)`; `realloc(p, 0)` frees `p` and returns
  `NULL`; growing allocates, copies `min(old_capacity, new_size)` bytes,
  frees the old block; shrinking keeps the same pointer/capacity. On failure
  it returns `NULL` and leaves the original allocation valid.
- `lang_rt_memcpy(dst, src, len)` returns `dst` and copies forward exactly
  `len` bytes; lengths up to 32 use exact-range overlapping 8/4/2/1-byte
  loads/stores on x86-64 and 16/8/4/2/1-byte accesses on AArch64 (never
  touching outside `[dst,dst+len)` or `[src,src+len)`), while larger copies
  use forward `rep movsb` on x86-64 or a 32-byte streaming loop on AArch64.
  `lang_rt_memset(dst, byte, len)` returns `dst` and fills exactly `len`
  bytes with the same small/large split and no out-of-range writes.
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
  `"lang: runtime error [R####]: msg\n"` to stderr, then active frame lines
  innermost-first (`  at [module::]func (file:line:column)\n`), then exits
  **101** via `exit_group(2)`. `code` must be a registered `R####` string.
- `lang_rt_fatal(msg)` writes `"lang: runtime error: msg\n"` and exits **1**
  (used for non-trap fatal conditions such as OOM in string concat).
- Registered trap mappings:
  - `lang_rt_bounds(index, len)` and `lang_rt_trap_bounds`: `R0001`
    `index out of bounds` (exit 101).
  - signed add/sub/mul/neg overflow and `MIN / -1`, `MIN % -1`, plus
    `lang_rt_trap_overflow`: `R0002` `integer overflow` (exit 101).
  - div/mod by zero and `lang_rt_trap_divzero`: `R0003` `divide by zero`
    (exit 101).
  - Language-lowering guard wrappers in the shared adapter object
    (`__lang_task_spawn_delayed`, `__lang_timer_create`,
    `__lang_timer_arm`, `__lang_timer_join_timeout`,
    `__lang_timer_scope_close`) call
    `lang_rt_trap` with `R0006` `concurrency_error` for negative delays or
    join timeouts, task/timer handle allocation failure, and unexpected
    scope-close failures (a stale/already-destroyed handle is idempotent);
    deadline-addition overflow saturates to the runtime far-future deadline.
  - Linear lock guard wrappers in the shared adapter object
    (`__lang_mutex_guard_lock/get/set/unlock/drop`,
    `__lang_rwlock_read_guard`, `__lang_rwlock_write_guard`,
    `__lang_rwlock_guard_get/set/unlock/drop`) acquire through
    `lang_rt_mutex_lock` or `lang_rt_rwlock_{read,write}_lock`, copy payloads
    with the fixed 8-byte scalar size through `lang_rt_*_guard_get/set`, and
    release through the matching `lang_rt_*_unlock`; any negative runtime
    status traps `R0006` instead of returning false or a live guard. A read
    guard handle carries bit 62 as a wrapper-only mode tag (runtime handles
    use bits 0..50, so raw handles are unchanged); payload access and unlock
    strip the tag, `rwlock_guard_set` traps `R0006` on a read tag before any
    copy, and unlock/drop selects the matching read/write runtime unlock.
    Both x86-64 and AArch64 adapters are emitted by `src/build/build.c` and
    linked into direct, fast, ARM64 and LLVM outputs.
- `lang_rt_assert(false)` calls `lang_rt_fatal("assertion failed")`.

### Strings
`lang_rt_str_len`, `lang_rt_str_concat`, `lang_rt_str_free`.

- `lang_rt_str_len(s)` returns `s.len` (no scanning). `lang_rt_str_eq` and
  `lang_rt_str_cmp` compare 32-byte unrolled chunks while at least 32 bytes
  remain, then 8-byte chunks and a byte tail, preserving byte-wise unsigned
  first-difference ordering/length tie-break and null-safe lengths; both
  shared runtimes and the direct/fast AArch64 embedded helpers use chunk
  loops, and the direct x86-64 embedded equality/ordering helpers do the same
  (only emitted when a module uses string equality/ordering).
- `lang_rt_str_concat(a, b)` allocates `a.len + b.len` bytes, copies both
  views (no implicit NUL), and returns the new `LangStr` (caller frees the
  data via `lang_rt_free`). x86-64 copies use forward `rep movsb`; AArch64
  copies through `lang_rt_memcpy` (small exact copies, then a 32-byte
  streaming loop; AArch64 permits unaligned normal-memory accesses). Length
  overflow calls `lang_rt_fatal("string too large")`; allocation failure
  calls `lang_rt_fatal("out of memory")`.
- `lang_rt_str_free(s)` is the ABI v6 explicit reclamation hook for
  heap-owned strings. Under the heap lock it walks the recorded chunk block
  headers to verify `s.data` is the exact payload of a live allocation; it
  then frees the block and returns 0. Static/rodata strings, interior
  pointers, and double frees return `-EINVAL` without modifying the heap.

### Frame / backtrace hook (thread-local)
`lang_rt_frame_push`, `lang_rt_frame_pop`, `lang_rt_frame_reset`,
`lang_rt_backtrace_print`.

- Each OS thread (and the main thread) has its own fixed shadow frame stack
  of `LANG_RT_MAX_FRAMES` (256) `const LangRtFrame *` entries stored in its
  thread control block; pushes beyond the cap are dropped; `push(NULL)` is a
  no-op; `pop` on empty is a no-op.
- The runtime lazily points `%gs` (x86-64, via
  `arch_prctl(ARCH_SET_GS, ...)`, preserving glibc's `%fs` TLS in hosted
  LLVM executables) or `tpidr_el0` (AArch64, via `msr tpidr_el0, ...`) at a
  static main-thread TCB; child threads/workers get their TLS pointer set by
  `clone(CLONE_SETTLS)` (on AArch64 the raw clone arguments are
  `flags, stack, parent_tidptr, tls, child_tidptr` with `tls` in `x3` and
  `child_tidptr` in `x4`).
- `lang_rt_backtrace_print(fd)` writes the calling thread's active shadow
  frames innermost-first. When no shadow frames are active it unwinds raw
  machine frames and symbolizes them when the executable carries the
  compiler-emitted `__lang_bt_meta` table (`LBT1`): entries hold each
  function's address range, link symbol, source file and declaration
  line/column plus DWARF CFI streams for the prologue/epilogue. The direct
  x86-64, direct AArch64, fast x86-64 (including callee-saved spill-slot
  rules) and fast AArch64 objects emit the full CFI table (flags=0); LLVM
  emits a symbol-only table (flag bit 2) and uses the frame-pointer chain
  for unwinding with `-fno-omit-frame-pointer`. Raw frames are printed as
  `  at <func> (<file>:<line>:<col>)\n`; addresses with no metadata entry
  still fall back to `  at 0x<16 lowercase hex digits>\n`. The walk skips
  the runtime's own frame, stops at a null/unaligned/looping frame link or
  after 64 frames, rejects steps larger than 1 MiB, and screens
  non-canonical/null return addresses so a corrupt chain terminates instead
  of faulting or spinning. `lang_rt_trap` calls `lang_rt_backtrace_print`
  on fd 2 only when shadow frames are active, so a trap with no frames
  produces exactly the single error line.
- Raw unwinding is freestanding assembly emitted from
  `src/runtime/backtrace_impl.c` for x86-64 and AArch64: it interprets the
  standard DWARF CFI opcodes (`DW_CFA_advance_loc*`, `offset*`,
  `def_cfa*`, `remember_state`/`restore_state`, `val_offset`,
  `GNU_args_size`, etc.) against the CIE/FDE streams embedded in the
  metadata, with safe stack-bounds-checked reads for both descriptor and CFI
  data. AArch64 object-link executables call `__lang_rt_init` from the
  built-in linker's startup stub before `main`, so BSS-held string and frame
  descriptors are initialized on that path as well.
- Automatic shadow-frame integration: the direct x86-64, direct AArch64,
  fast x86-64 and LLVM emitters now emit a static `LangRtFrame` descriptor
  (source function name, logical source file, declaration line/column) per
  non-extern function and call `lang_rt_frame_push`/`lang_rt_frame_pop`
  (or equivalent inline shadow-stack helpers in standalone inline-runtime
  executables) from every function prologue and every return/epilogue path.
  The push happens after incoming parameters are homed and the pop happens
  before the return value is materialised, so argument/return ABI and
  optimization semantics are unchanged. Trap backtraces therefore show real
  source functions without manual `lang_rt_frame_push` hooks on all four
  native backends, including nested calls. Inline standalone executables
  carry a small private `__lang_frame_push`/`__lang_frame_pop`/
  `__lang_bt_print` shadow stack and print the same `  at ...` format.
- The runtime still relies on frame-pointer-preserving code for its walk
  chain (all four native backends emit frame pointers), and inlining may
  coalesce source frames. Tests cover the shadow-frame and raw/symbolized
  paths on x86-64 (`selftest_x64.S` modes `g`/`j`), AArch64/QEMU
  (`selftest_arm64.S` mode `w`), automatic nested trap backtraces on
  direct/fast/AArch64/LLVM, and raw `lang_rt_backtrace_print` symbolization
  on all four backends (`tests/backend/test_backtrace_native.py`).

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
  The `CLONE_SETTLS` argument points `%gs` at the child TCB; `child_tid`
  points at the TCB tid word. The child publishes its kernel `gettid()`,
  calls `entry(arg)`, records cancellation state, marks completion, wakes
  joiners, and exits with `SYS_exit` (thread-only exit).
- Returns an opaque thread handle `>= 0`, or negative errno (`-EINVAL` for a
  NULL entry, `-EAGAIN` when the 65536-slot handle table is full, or raw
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
  invalid/stale/already-joined handle, or `-EDEADLK` for self-join or a
  join cycle.
- **Join cycle detection** (threads and tasks, in any mix): a blocking join
  publishes a waiter-to-target edge under one internal spinlock. If
  following the edges from the target leads back to the caller, the join
  returns `-EDEADLK` instead of blocking; the target handle stays live and
  joinable, and the other members of the cycle finish normally once the
  refused caller returns. On x86-64 both untimed (`timeout_ns < 0`) and
  positive-timeout (`timeout_ns > 0`) joins, mutex, RwLock, once, condvar,
  and channel waits publish wait-graph edges while blocked (distinguished by
  `WFG_FLAG_TIMED`, with doubly-linked multi-waiter lists on condvars and
  channels) and diagnose real cycles with `-EDEADLK` while preserving
  `-ETIMEDOUT`, cancellation, and `timeout_ns == 0` non-blocking poll
  semantics. On AArch64 only untimed waits publish edges.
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
  is cooperative (no forced termination): blocked waits are woken by a
  targeted futex wake plus `SIGUSR1` EINTR (no polling slice) and return
  `-ECANCELED`, and the thread observes
  its own flag via `thread_cancelled()` (1 if set, 0 otherwise; the main
  thread starts and remains uncancelled). If the cancelled thread's entry
  returns, thread join still returns 0 (task join reports `-ECANCELED`).
- Because handles carry a slot generation, a stale thread handle does not
  join a new thread spawned into the reused slot.
- `yield()` is raw `sched_yield(2)`; returns 0.

### Mutexes
`lang_rt_mutex_create`, `lang_rt_mutex_create_typed`, `lang_rt_mutex_get`,
`lang_rt_mutex_set`, `lang_rt_mutex_lock`, `lang_rt_mutex_lock_timeout`,
`lang_rt_mutex_trylock`, `lang_rt_mutex_unlock`, `lang_rt_mutex_destroy`,
`lang_rt_mutex_guard_get`, `lang_rt_mutex_guard_set`.

- Handle-based, futex-backed mutex with a reference-counted object header.
  `create_typed(payload_size, init)` embeds a payload of
  `1..LANG_RT_LOCK_PAYLOAD_MAX` (256) bytes after the lock header, zero-filled
  then copied from `init` when non-NULL; invalid sizes return `-EINVAL`.
  `get(mutex, out, size)` and `set(mutex, value, size)` acquire the mutex
  internally, require `size` to equal the creation size and the pointed
  buffer to be non-NULL, copy the payload, and release the mutex; handle,
  pointer, size-mismatch and untyped/legacy-mutex errors return `-EINVAL`,
  while lock errors (such as `-EDEADLK` when called while already holding the
  mutex) are returned unchanged. `create()` remains the untyped/legacy
  constructor (no embedded payload; its `get`/`set` return `-EINVAL`).
  `mutex_guard_get(mutex, out, size)`/`mutex_guard_set(mutex, value, size)`
  provide the same validation and payload copy **without** acquiring or
  releasing the lock: they are called by language-level linear
  `MutexGuard[T]` access while the caller holds the lock via
  `lang_rt_mutex_lock`; invalid handles/sizes/buffers return `-EINVAL`
  (untyped/legacy mutexes have no payload and also return `-EINVAL`).
  On x86-64 the mutex uses an internal spinlock (`MUTEX_LOCK`) protecting
  lock state (`0` unlocked, `1` locked, `0x80000000` destroyed), owner
  tid/TCB, poison flag (`MUTEX_POISON`), and a FIFO turnstile queue of
  stack-allocated waiter nodes (`MW_STATE` per-waiter futex word). Contended
  waiters enqueue at the tail and receive direct FIFO ownership handoff on
  `unlock` (with `futex_wake` synchronized under `MUTEX_LOCK` so stack nodes
  remain valid); if a waiter times out, cancels, or hits `-EDEADLK` after a
  concurrent handoff, it passes the baton to the next FIFO waiter so
  ownership is never leaked. On AArch64 the mutex uses a futex lock word
  with a waiter bit (`0` unlocked, `1` locked, `3` locked+waiters,
  `0x80000000` destroyed). On both architectures the owning OS thread's
  kernel `gettid` is cached in `TCB_OS_TID` (written only by that thread), so
  uncontended `lock`/`trylock` skip the syscall after the first call while
  storing the same advisory owner tid.
- `lock_timeout(mutex, timeout_ns)` follows the common timeout convention:
  returns 0 on acquisition, `-ETIMEDOUT` if the deadline expires before
  acquisition (mutex not acquired), `-ECANCELED` if the current thread/task
  is cancelled while blocked, `-EDEADLK` on self-recursion or a wait-graph
  cycle, `-EOWNERDEAD` (`-130`) on x86-64 if the previous owner exited while
  holding the lock, or `-EINVAL` for an invalid/stale/destroyed handle.
  `timeout_ns == 0` performs a non-blocking poll (`-ETIMEDOUT` if locked).
  `lock` is equivalent to an infinite timeout and is likewise
  cancellation-aware.
- `create` returns an opaque handle `>= 0` or `-ENOMEM`/`-EAGAIN`; `lock`
  returns 0, `-EDEADLK`, `-ECANCELED`, `-EOWNERDEAD` (x86-64), or `-EINVAL`;
  `trylock` returns 0, `-EBUSY` (even for the owning thread), `-EOWNERDEAD`
  (x86-64, when poisoned), or `-EINVAL`; `destroy` returns 0, `-EBUSY` if
  still locked or waiters are queued, or `-EINVAL`.
- On x86-64, `unlock` is owner-checked: unlocking an unlocked or destroyed
  mutex returns `-EINVAL`, and unlocking a mutex owned by another thread
  returns `-EPERM` (`-1`). If a thread/task exits while still holding a
  mutex, `.Lwfg_thread_exit` poisons the mutex (`MUTEX_POISON = 1`) and
  wakes all queued FIFO waiters with `-EOWNERDEAD`; calling `mutex_unlock`
  on a poisoned mutex recovers it (`MUTEX_POISON = 0`, releasing/handing off
  ownership and returning 0), matching RwLock recovery. On AArch64 unlocking
  a mutex not owned by the caller remains unchecked and exiting threads
  clear `MUTEX_OWNER_TCB` without poisoning.
- Wait-for graph cycle detection: on x86-64 both untimed (`timeout_ns < 0`)
  and positive-timeout (`timeout_ns > 0`) mutex, RwLock, `once_call`,
  condvar (auxiliary edge through the associated mutex owner), channel
  send/recv, and thread/task join waits publish edges in the shared wait-for
  graph (up to `WFG_MAX_HOPS = 4096`) and return `-EDEADLK` on cycles.
  Condvars and channels maintain doubly-linked multi-waiter lists
  (`TCB_WAIT_NEXT`/`TCB_WAIT_PREV`) so a single waiter timing out does not
  erase other parked waiters' edges. Timed channel waits carry
  `WFG_FLAG_TIMED` so they do not trigger speculative channel deadlocks when
  no real cycle exists (preserving `-ETIMEDOUT`), while untimed channel
  waits retain speculative cycle detection for lock waiters. Cancelled TCBs
  (caller or chain node) break walks to prevent cancel+join false positives.
  `cond_wait` returning `-EDEADLK` without blocking does not re-acquire the
  mutex (re-acquiring would close the same cycle). On AArch64 only untimed
  waits publish edges and condvar/channel objects track one waiter TCB.

### RwLocks
`lang_rt_rwlock_create`, `lang_rt_rwlock_create_typed`, `lang_rt_rwlock_get`,
`lang_rt_rwlock_set`, `lang_rt_rwlock_read_lock`,
`lang_rt_rwlock_read_lock_timeout`, `lang_rt_rwlock_read_trylock`,
`lang_rt_rwlock_read_unlock`, `lang_rt_rwlock_write_lock`,
`lang_rt_rwlock_write_lock_timeout`, `lang_rt_rwlock_write_trylock`,
`lang_rt_rwlock_write_unlock`, `lang_rt_rwlock_destroy`,
`lang_rt_rwlock_guard_get`, `lang_rt_rwlock_guard_set`.

- Handle-based read/write lock object with a reference count, an internal
  `create_typed`/`get`/`set` embedded payload API matching the mutex payload
  contract except `get` acquires the read lock internally and `set` acquires
  the write lock internally; creation and access errors are the same.
  `rwlock_guard_get(rwlock, out, size)`/`rwlock_guard_set(rwlock, value, size)`
  validate/copy the payload without acquiring or releasing the lock, matching
  the mutex guard entry points, for language-level linear
  `RwLockGuard[T]` access while the caller holds the read/write lock.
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
  calls are infinite-timeout and cancellation-aware. On both x86-64 and
  AArch64 the lock records the writer TCB and one tracked reader TCB; untimed
  waits join the wait-for graph, and a waiter can observe `-EOWNERDEAD` if a
  writer exited while still holding the lock (the writer recovery path
  unlocks and clears the poison). Reader admission uses a turnstile
  (`RW_TURN`): readers already waiting when a writer unlocks are admitted
  first, then writers, so neither side starves indefinitely.
  `read_trylock`/`write_trylock` return 0 on success, `-EBUSY` if the lock
  is unavailable (writer active, or a pending writer for read trylock), or
  `-EINVAL`.
- Unlocks validate ownership state and return 0 or `-EINVAL` (unlocking a
  lock not held by this side, or a destroyed/stale handle). On both
  architectures an exiting thread poisons RwLocks it still holds for writing
  so a subsequent waiter observes `-EOWNERDEAD` instead of hanging, and
  writer unlock is owner-checked for tracked-lock accounting.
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
  On both x86-64 and AArch64 untimed condvar waits join the wait-for graph
  through the associated mutex object; finite `cond_wait_timeout` waits
  publish no graph edge. `-EDEADLK` returns without re-acquiring the mutex.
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
  changes (cancellation-woken) and retry;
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

- `create(capacity)` takes a message count bound `0..2^31-1` and creates
  an **untyped** channel: send/recv may carry arbitrary sizes and recv
  requires `size` to equal the queued message's size. `capacity == 0`
  creates an unbuffered rendezvous channel: an internal single-slot ring
  carries one in-flight message and matching `send` blocks until the
  receiver claims the value (sender/receiver handoff), while `try_send`
  succeeds only when a receiver is already parked or consumes the value;
  otherwise it retracts and returns `-EAGAIN`. A timed-out/cancelled/closed
  rendezvous send atomically retracts its unclaimed slot (CAS on the
  consume position) and returns `-ETIMEDOUT`/`-ECANCELED`/`-EPIPE`, so no
  message is left behind. The reference-counted channel struct and a ring
  of `max(capacity, 1)` `{ptr,len}` slots are allocated from the
  thread-safe heap.
- `create_typed(capacity, elem_size)` creates a channel with a fixed element
  size `1..2^31-1` (invalid capacity/element size returns `-EINVAL`;
  capacity 0 is the same rendezvous channel as `create(0)`). Every
  `send`/`recv`/`try_send`/`try_recv` on a typed channel requires
  `size == elem_size`; a mismatch returns `-EINVAL` before queueing,
  blocking, or checking closed state, leaving buffered messages untouched.
  `elem_size(chan)` returns 0 for untyped channels, the fixed element size
  for typed channels, or `-EINVAL` for invalid handles. Element checks are
  byte-size based; language-level type identity integration is not part of
  this ABI.
- `send`/`recv` copy exactly `size` bytes (allowing zero-size messages on
  untyped channels). Payloads of up to 8 bytes are stored inline in the ring
  slot (`CHAN_SLOT_INLINE`), avoiding per-message allocation; larger
  payloads use a heap-owned message buffer that the receiver frees after
  copying. Blocking `send` waits with futex while the ring is full; blocking
  `recv` waits while empty/open. `try_send`/`try_recv` never block: they
  return `-EAGAIN` when the channel is full / empty-and-open.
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
- The bounded ring is lock-free MPMC (Vyukov bounded queue) on both
  architectures: each 32-byte slot is `{ptr, len, seq, inline[8]}`, with
  `CHAN_RING_CAP = max(capacity, 1)` kept exact so slot sequence numbers
  enforce the logical capacity under concurrent producers; the logical
  occupancy pre-check compares against `CHAN_CAP`. Power-of-two capacities
  index slots with `pos & (cap - 1)`; other capacities use the exact divide
  fallback. `CHAN_HEAD`/`CHAN_TAIL` are monotonic claim counters advanced by
  64-bit CAS, and slot sequence numbers coordinate producers/consumers. A
  producer prepares larger payload buffers outside any ring lock, reserves a
  ring position with a CAS, writes the slot (copying `<=8`-byte payloads
  inline), then publishes it with a release store of `seq = pos + 1`; a
  consumer validates `len` (returning `-EINVAL` without consuming on
  mismatch), claims the position with a CAS, copies inline payloads before
  releasing the slot with `seq = pos + capacity`, then copies/frees larger
  heap payloads. The per-channel spinlock has been removed from send/recv;
  handle-table lookup still uses the per-subsystem table micro-lock.
- Close linearizes against in-flight senders with a 32-bit `CHAN_ACTIVE`
  claim counter: `close` atomically marks the channel closed, waits for
  in-flight send claim windows to drain, bumps the futex epoch, and wakes all
  waiters. This guarantees no producer can publish after `close` returns
  while keeping the data path lock-free. Cross-thread wakeups use a 32-bit
  epoch word bumped atomically (`lock incl`/LL-SC) on every enqueue/dequeue/
  close, with `futex_wait(epoch)` / `futex_wake(epoch, INT_MAX)`; a
  `CHAN_WAITERS` atomic counter gates the wake syscall so uncontended paths
  with no parked waiters skip it.
- `close` is idempotent, wakes all waiters, and allows buffered messages to
  drain: subsequent `send`/`try_send` returns `-EPIPE`, and
  `recv`/`try_recv` on closed+empty returns `-ENODATA` (try variants return
  the same closed-channel errors, not `-EAGAIN`).
- `destroy` requires a closed channel (`-EBUSY` if still open); it waits for
  any in-flight send claims, drains/frees undrained messages lock-free,
  unlinks the handle (validating generation and object identity), and drops
  the table/operation references. Every operation holds a temporary object
  reference across its work, including blocking futex waits, so concurrent
  operations on a handle being destroyed are memory-safe: storage is freed
  only when the last reference drops (deferred free). A wait that wakes
  after close observes closed+empty and returns `-ENODATA` (or `-EINVAL` if
  it looked up after unlink); a blocked sender returns `-EPIPE` (or
  `-EINVAL` if stale). Duplicate concurrent destroys are safe: one
  drains/unlinks and returns 0, the others return `-EINVAL`.
- Return codes: 0 on success, negative errno (`-EAGAIN`, `-EPIPE`,
  `-ENODATA`, `-EINVAL`, `-EFAULT`, `-ENOMEM`, `-ETIMEDOUT`, `-ECANCELED`).

### Tasks (ABI v5 bounded M:N worker pool)
`lang_rt_task_spawn`, `lang_rt_task_spawn_delayed`, `lang_rt_task_join`,
`lang_rt_task_join_timeout`, `lang_rt_task_cancel`, `lang_rt_task_yield`,
`lang_rt_task_cancelled`, `lang_rt_task_scheduler_init`,
`lang_rt_task_scheduler_shutdown`, `lang_rt_task_scheduler_workers`,
`lang_rt_task_scheduler_stats`.

- ABI v5 replaces the v4 1:1 task-per-OS-thread model with a bounded M:N
  scheduler: a lazy-started pool of `N` worker OS threads (default 4,
  1..64) executes `M` submitted tasks. Immediate submissions are appended
  round-robin to per-worker FIFO local queues protected by the scheduler
  spinlock; each worker pops its own local FIFO first, then steals from peer
  queues round-robin (oldest-first), and parks on a futex wake word when
  fully idle. A dedicated timer thread services armed timer callbacks and
  promotes due delayed tasks to the run queues (workers no longer poll
  timer/delayed deadlines). A single-worker pool keeps
  strict submission FIFO; multi-worker completion order is naturally
  concurrent, while round-robin + work stealing prevents a busy/blocked
  worker's queued tasks from stranding behind it. Workers publish a sleeper
  count before parking on the scheduler wake futex; task submission and
  timer arm only issue `futex_wake` when that count is non-zero, so spawning
  work onto an already-busy pool skips the wake syscall. `N` can be configured
  before first use with `task_scheduler_init(worker_count)` (0 selects the
  default; out-of-range values return `-EINVAL`; calling while running or
  shutting down returns `-EBUSY`); without init the first
  `task_spawn`/`task_spawn_delayed`/`timer_arm` starts the default pool.
- `task_spawn(entry, arg)` allocates/reuses a 160-byte task TCB (128-byte
  common TCB fields plus an atomic `TCB_JOIN_WAITERS` count used to gate
  completion wakeups, the wait address, and the join-cycle edge; the generation-tagged handle table now extends to
  65536 slots compatibly with the v4 4096-slot base encoding), inserts the
  handle, ensures the worker pool is running, and enqueues the TCB on its
  round-robin target worker's local FIFO before waking a worker. It returns an opaque handle `>= 0`,
  or `-EINVAL` for a NULL entry, `-ENOMEM`, `-EAGAIN` (table full), or
  `-EBUSY` during shutdown drain. The execution reference and handle-table
  reference are separate, so a task that runs/completes before spawn returns
  is safe and deferred free still waits for join.
- `task_spawn_delayed(entry, arg, delay_ns)` is the same but the task enters
  a deadline-sorted delayed list and becomes runnable after `delay_ns`
  monotonic nanoseconds (`delay_ns < 0` returns `-EINVAL`). Handles are
  immediately valid for join/cancel; shutdown drain counts delayed tasks as
  pending. Delayed-task expiry is serviced by the dedicated timer thread,
  which promotes due tasks into the worker run queues independent of worker
  progress. If all live workers are parked in cancellable runtime waits
  with runnable work queued, the scheduler grows one helper worker (up to
  the 64-worker cap) so promoted/submitted work can proceed while those
  waits remain blocked.
- Each executing task switches the worker `%rsp` onto a guarded task stack
  acquired from a bounded stack pool (`THREAD_STACK_TOTAL = 4 KiB
  PROT_NONE guard + 512 KiB usable`, reuse cached up to 64 stacks; excess
  stacks are unmapped) and restores the worker stack after the entry returns.
  Task entry call frames/backtraces therefore use the worker's TLS TCB frame
  stack, which is reset to zero before each task. Task TCBs are also pooled
  (cache up to 256). Workers have their own guarded 512 KiB stacks.
- `task_cancel(handle)` looks up the task (acquiring a temporary reference)
  and sets the task's cooperative cancellation flag (`xchg`), then returns
  after releasing the reference. Returns 0, or `-EINVAL` for a bad/stale
  handle. It does not forcibly terminate the task; a task observes
  cancellation by polling `task_cancelled()`, and any task blocked in a
  mutex/RwLock/condvar/channel/once wait or join is woken immediately by a
  targeted `futex_wake` on its published wait address plus `SIGUSR1` EINTR
  on the runner worker (and returns `-ECANCELED`), with no polling fallback
  slice. While a worker runs a
  task, cancellation polls and blocking waits observe that task's flag;
  `thread_cancelled()` has the same task-aware behavior inside a task and
  the worker/main TLS cancel flag otherwise.
- `task_cancelled()` returns 1 if the current task/thread has a cancellation
  request, else 0 (main thread returns 0).
- `task_join(handle)` waits for task completion through the `TCB_STATE`
  futex, registering in `TCB_JOIN_WAITERS` around the wait; the worker only
  issues the completion `futex_wake` when a joiner is registered (busy tasks
  with no joiner skip the syscall). Join unlinks the handle, drops the
  table/join references, and returns 0, or
  `-ECANCELED` (`-125`) if cancellation was requested and observed when the
  entry function returned, or `-EINVAL` for an invalid/stale/already-joined
  handle, or `-EDEADLK` for a task joining itself or for an untimed join
  that would close a join cycle (see "Join cycle detection" below). There is
  no TID wait for
  pooled tasks (their worker stack is already restored and task stack
  released before completion is published); `TCB_RUN_REF` keeps the TCB
  alive until the worker finishes its completion path.
  `task_join_timeout(handle, timeout_ns)` additionally returns `-ETIMEDOUT`
  when the target has not finished within the monotonic timeout, leaving the
  target handle live/joinable. A joining task/thread that is itself
  cancelled while blocked returns `-ECANCELED` and leaves the target live.
- Cancel racing join is memory-safe: both lookups take references; join
  only unlinks after execution completion and the TCB is recycled/freed on
  the last release. `task_cancel` returns 0 if it acquired a reference before
  unlink (even if the task already exited and join later returns
  0/`-ECANCELED`), or `-EINVAL` if join unlinked first. Duplicate concurrent
  joins have one winner and losers return `-EINVAL`.
- `task_yield()` is `sched_yield(2)`; returns 0.
- `task_scheduler_workers()` returns the configured worker count (default 4
  if never configured). `task_scheduler_stats(out, size)` fills the
  96-byte `LangRtTaskStats` snapshot under the scheduler/pool locks; NULL or
  `size < 96` returns `-EINVAL`. Stats remain readable after shutdown (showing
  zero live workers/cached stacks/cached TCBs); task submit/complete counts
  and `task_stacks_created` reset on the next scheduler start, while
  `timers_armed` tracks live armed timer handles across restarts.
- `task_scheduler_shutdown(timeout_ns)` first marks the scheduler stopping
  (new spawns/timer arms return `-EBUSY`), waits for queued + delayed +
  active tasks to reach zero (timeout convention as above; `<0` waits
  forever), sets the shutdown flag, wakes all workers with the futex, joins
  each worker TCB until kernel TID clear, unmaps worker stacks+TCBs, drains
  the task-stack and task-TCB pools, and resets queue/active state. Returns
  0, `-ETIMEDOUT` (stopping flag cleared; pool keeps running and tasks
  remain joinable/cancellable), `-EDEADLK` when called from a scheduler
  worker/task, `-EBUSY` if another shutdown is in progress, or 0
  idempotently when not started. Finished unjoined task handles, live tasks
  in handle tables, and armed timer handles are not destroyed by shutdown;
  armed timers remain armed and fire after the next start.
- Because tasks are whole-run entry functions without stackful suspension,
  tasks block OS workers while blocked in runtime waits. The scheduler
  mitigates the bounded-pool caveat by growing helper workers (up to the
  64-worker hard cap) when every live worker is parked in a cancellable
  wait and runnable work is pending; work stealing also removes
  head-of-line starvation. Tasks blocked in raw user-space waits (e.g.
  `sleep_ns`, raw `futex_wait`, spinning) are not detected as blocked, so a
  pathological workload can still exhaust the cap or deadlock on nested
  waits; there are no user-space task stacks for suspension/migration.

### Timers (ABI v5/v6, dedicated timer-thread dispatched)
`lang_rt_timer_create`, `lang_rt_timer_create_owned`, `lang_rt_timer_arm`,
`lang_rt_timer_cancel`, `lang_rt_timer_destroy`, `lang_rt_timer_join`,
`lang_rt_timer_join_timeout`, `lang_rt_timer_close`.

- `timer_create(callback, arg)` allocates a 56-byte reference-counted timer
  object and inserts it into the timer handle table (65536 slots with
  generations). A NULL callback returns `-EINVAL`; allocation/table failure
  returns `-ENOMEM`/`-EAGAIN`. `timer_create_owned(callback, arg,
  destroy_arg)` is the same and records `destroy_arg(arg)`, invoked exactly
  once after the handle is unlinked and before the timer object is freed;
  language timer expressions use it to reclaim their heap argument box on
  explicit destroy or structured scope close.
- `timer_arm(handle, delay_ns)` arms (or re-arms) a relative one-shot
  monotonic deadline `now + delay_ns` (`delay_ns < 0` -> `-EINVAL`), lazily
  starting the task worker pool if needed. Re-arming an already armed timer
  replaces its deadline. Returns 0, `-EINVAL` for a bad/stale/destroyed
  handle, `-EBUSY` while the callback is running or the scheduler is
  shutting down.
- The scheduler lazily starts a dedicated timer thread alongside the worker
  pool. The timer thread waits on a timer wake word with the relative
  timeout to the nearest timer/delayed-task deadline (or indefinitely when
  none), promotes due delayed tasks into the worker run queues, claims a
  due timer (state armed -> running, extra reference, `timers_armed`
  decremented), and hands `callback(arg)` to a **detached helper thread**
  (raw `clone(2)` with a guarded 512 KiB stack, its own TCB as TLS, no
  handle) instead of running user code itself. Timers therefore fire even
  when every worker is busy or blocked, and arming/re-arming wakes the
  timer thread immediately; a callback that blocks (mutex, sleep, I/O,
  channel) only holds up itself and no longer delays later timers or
  delayed-task promotion. If a helper thread cannot be created (`EAGAIN`),
  the callback falls back to running inline on the timer thread (the ABI v6
  behaviour) so no timer fire is lost. The callback may call
  scheduler/task/timer APIs (except destroying/arming/cancelling itself
  while running). Callbacks are not cancellation points; the helper thread
  unmaps its stack and TCB and exits with `SYS_EXIT` as soon as the
  callback returns.
- `timer_cancel(handle)` disarms a pending armed timer, or is idempotent on
  an idle timer; returns `-EBUSY` while the callback is running (running
  callbacks cannot be forcibly stopped), `-EINVAL` for bad/stale handles.
- `timer_destroy(handle)` destroys an idle timer, unlinks its handle
  (validation + generation), invokes any recorded owned-arg destructor, and
  releases its references; returns `-EBUSY` while armed or running,
  `-EINVAL` for bad/stale/duplicate handles.
- `timer_join(handle)` waits until the timer becomes idle after an
  armed/running callback completes (an unarmed idle timer returns
  immediately). `timer_join_timeout(handle, timeout_ns)` bounds the wait by a
  relative monotonic timeout (`timeout_ns < 0` waits indefinitely, 0 checks
  immediately) and returns `-ETIMEDOUT` on expiry without changing the
  timer's armed/running state; both return 0, `-EINVAL` for stale/destroyed
  handles, or `-ECANCELED` when the calling task is cancelled.
- `timer_close(handle)` is the structured scope cleanup primitive: it waits
  for an armed/running timer to become idle (callback completion), sets its
  state to destroyed, unlinks the handle, invokes any owned-arg destructor,
  and releases references. Explicit `timer_cancel`/`timer_destroy` remain
  valid first; a later close observes `-EINVAL` without side effects.

## Building and linking

x86-64:

```sh
as --64 --fatal-warnings -o librt.o src/runtime/librt_x64.S
ld --build-id=none -z noexecstack -o prog prog.o librt.o
```

AArch64 Linux (freestanding; use a binutils cross assembler/linker or
clang + a cross linker such as `ld.lld` or Zig's bundled lld):

```sh
# Option 1: cross binutils (if installed)
aarch64-linux-gnu-as -o librt_arm64.o src/runtime/librt_arm64.S
aarch64-linux-gnu-ld --build-id=none -z noexecstack -o prog prog.o librt_arm64.o

# Option 2: clang integrated assembler + Zig's lld linker (tested)
clang --target=aarch64-linux-gnu -c src/runtime/librt_arm64.S -o librt_arm64.o
zig cc -target aarch64-linux-musl -nostdlib -static \
  -Wl,-e,_start -Wl,--build-id=none prog.o librt_arm64.o -o prog
qemu-aarch64-static ./prog

# RISC-V 64: clang integrated assembler, then the built-in linker
clang --target=riscv64-linux-gnu -march=rv64ima -mabi=lp64 \
  -c src/runtime/librt_riscv64.S -o librt_riscv64.o
lang link --target=riscv64-linux-gnu prog.o librt_riscv64.o -o prog
qemu-riscv64-static ./prog
```

All assembly files include `.note.GNU-stack` (no executable stack).
`librt_x64.S` accepts normal SysV callers, `librt_arm64.S` accepts AAPCS64
callers, and `librt_riscv64.S` accepts LP64 RISC-V callers; generated
machine code or LLVM IR (for the matching target) can call any symbol
directly. `lang build --runtime=shared` links the target runtime object with
the compiler's built-in ELF linker (including the AArch64 and RISC-V static
ET_EXEC linkers), so external cross linkers are only needed for manual links
such as the snippets above. `src/runtime/librt_llvm.ll` can be
verified with `llvm-as -o /dev/null src/runtime/librt_llvm.ll`.

## Self-test

x86-64:

```sh
python3 tests/runtime/test_librt.py
```

AArch64 Linux (runs under `qemu-aarch64-static` / `qemu-aarch64`; skips
cleanly when no AArch64 assembler/linker or emulator is installed):

```sh
python3 tests/runtime/test_librt_arm64.py
```

RISC-V 64 Linux (assembles with clang, links with the built-in RISC-V linker,
executes under `qemu-riscv64-static`/`qemu-riscv64`):

```sh
python3 tests/runtime/test_librt_riscv64.py
```

Deterministic x86-64 benchmark/stress receipt (fixed iteration counts,
deterministic checksum, JSON with source digests + suite results; timings
are informational and never gate):

```sh
python3 tests/runtime/test_librt_receipt.py --json receipt.json
```

The Python harness invokes only GNU `as`/`ld`/`nm` (no C compiler):

1. assembles `librt_x64.S`, `tests/runtime/selftest_x64.S`,
   `tests/runtime/stress_x64.S`, `tests/runtime/v4_x64.S`, and
   `tests/runtime/v5_x64.S` with `--fatal-warnings`, and links each test
   object statically with `librt.o` via `ld`;
2. checks the linked binaries are `ET_EXEC` x86-64 with no `PT_INTERP` /
   `PT_DYNAMIC`;
3. checks `librt.o` exports exactly the 223 functions declared in `librt.h`
   and has zero undefined symbols;
4. checks header/assembly/runtime ABI version agreement (v6), deterministic
   ABI v5 constants/declarations (`LANG_RT_TASK_*`, `LangRtTaskStats`
   offsets/constants, new function prototypes), and validates
   `librt_llvm.ll` declarations against the header (and with `llvm-as` when
   available);
5. runs 28 modes of the freestanding `selftest` binary, checking exact
   stdout/stderr/exit codes for printing edge values, heap alloc/realloc/
   free/large chunks (including deterministic allocator stress: 64 live
   blocks across small size classes, free/refill split cycles, canary
   verification, and 512 alloc/free churn rounds), string length/concat, checked arithmetic success and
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
   - `Y`: embedded mutex/rwlock payload creation (`create_typed` size bounds,
     init copy, NULL zero-fill), `get`/`set`, size mismatch/null/legacy
     `-EINVAL` rejection, destroy/stale-handle errors;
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
7. runs three ABI v4 compatibility modes of the freestanding `v4_x64.S`
   binary:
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
   - `h`: 5000 simultaneous mutex handles (exercising the extended slots
     4096..4999 beyond the base 4096-slot encoding), lock/unlock spot checks
     at indices 0/4096/4999, and stale-handle rejection after destruction.
8. runs five ABI v5 modes of the freestanding `v5_x64.S` binary, plus four
   ABI v6 reclamation/scheduler modes of the freestanding `gc_x64.S` binary
   (`A` allocator/coalescing/realloc/double-free/string-free/multi-chunk GC
   stress, `T` 4-thread allocator + str_free stress, `C` sleep-growth and
   repeated cancellation-latency stress, `S` sharded 16-arena cross-thread
   large/small alloc/realloc/free + `madvise` trim stress), and six x86-64
   wait-for-graph / mutex robustness modes of `wfg_x64.S` (`c` condvar+mutex
   cycle, `h`/`r` blocked channel send/recv + mutex cycle, `t` timed channel
   wait non-speculative timeout, `m` timed mutex/condvar/join cycles and
   multi-waiter channel list preservation, `p` mutex owner-death poisoning
   `-EOWNERDEAD`, owner-checked unlock `-EPERM`, recursion `-EDEADLK`, and
   strict FIFO handoff), 53 total modes:
   - `m`: deterministic ABI v5 stats layout/offsets, init argument
     validation (`-1`/`65` -> `-EINVAL`, double init -> `-EBUSY`), two
     concurrent gate tasks proving both configured workers run, 100 tasks ×
     10 atomic increments on 2 workers, distinct worker TIDs limited to
     <= 2, task stack pool created <= 2 / cached == 2 (reuse), TCB pool
     reuse, stats submitted/completed == 102, and shutdown cleanup to zero
     worker threads/cached stacks/TCBs;
   - `o`: single-worker FIFO task ordering, double/invalid join and cancel
     errors, `task_join_timeout` (`-ETIMEDOUT`, handle remains joinable),
     blocked-task cancel (`-ECANCELED`), task self-join (`-EDEADLK`),
     a three-task join ring (exactly one `-EDEADLK`), shadow frames intact
     across a blocking wait,
     delayed task deadline lower bound, and deadline-sorted delayed task
     ordering;
   - `t`: timer create/arm/rearm/cancel/destroy semantics, elapsed bounds,
     cancel suppresses callback, destroy-while-armed `-EBUSY`,
     duplicate/invalid handles `-EINVAL`, re-arm replaces a 100 ms deadline
     with 5 ms;
   - `s`: lazy default 4-worker pool, shutdown timeout with a blocked task
     (`-ETIMEDOUT`, pool still alive/joinable), shutdown from a task
     (`-EDEADLK`), graceful infinite shutdown waiting for a delayed task,
     stack/TCB pool drain, stats cleanup, and restart with configured worker
     count persisted;
   - `w`: deterministic work stealing (a gate task pins worker 0 while
     round-robin-assigned tiny tasks half-resident in worker 0's local FIFO
     complete on worker 1 before the gate is released), scheduler
     counter/stats assertions (submitted/completed/queue/active/stack-pool
     bounds), plus five shutdown/restart stress cycles of 40 tasks each
     verifying counters, bounded stack reuse, and clean pool drain; the
     Python harness repeats this mode three times.

9. runs `tests/runtime/test_librt_receipt.py`, which assembles
   `librt_x64.S`, compiles `tests/runtime/bench_librt.c` against it, executes
   the fixed-iteration allocator/channel benchmark twice, asserts
   byte-identical stdout/checksum, and emits an optional JSON receipt with
   source digests, the 223-symbol export list, deterministic bench output,
   non-gating elapsed timings, and the x64/ARM64-QEMU/TSan suite summaries.

The concurrency/stress/timed modes compile and run as freestanding static ELF
binaries on this Linux x86-64 host.

### ARM64 self-test

`tests/runtime/test_librt_arm64.py` (wired into `scripts/gate.sh` after the
x86-64 runtime tests, and skipped cleanly when the cross assembler/linker or
QEMU user-mode emulator is missing) validates `src/runtime/librt_arm64.S`:

1. detects `aarch64-linux-gnu-as` or `clang --target=aarch64-linux-gnu -c`
   and `aarch64-linux-gnu-ld`, `ld.lld`, Zig `cc`, or `clang -fuse-ld=lld`
   as available; reports the tools used;
2. checks the `librt.h` ABI version and the `.equ LANG_RT_ABI_VERSION` in
   `librt_arm64.S` agree (v6), and that the header declares exactly the
   expected 223-symbol ABI surface;
3. assembles `librt_arm64.S` and `tests/runtime/selftest_arm64.S` and uses
   `nm` plus `readelf` (llvm-nm/llvm-readelf or GNU cross tools) to verify
   the object is `EM_AARCH64` `ET_REL`, exports exactly the 223 expected
   `lang_rt_*` functions with no undefined symbols, and that the linked
   static executable is `EM_AARCH64` `ET_EXEC` with no `PT_INTERP` /
   `PT_DYNAMIC`;
4. assembles `tests/runtime/stress_arm64.S` and runs three ABI v6 stress
   modes under QEMU (`a` allocator/coalescing/realloc/string-free stats,
   `t` 4-thread allocator + str_free stress, `c` sleep-growth and repeated
   cancellation-latency stress), assembles/links/runs the four AArch64
   wait-for-graph modes of `tests/runtime/wfg_arm64.S` (condvar+mutex cycle,
   blocked channel send/recv + mutex cycle, timed-wait non-participation),
   in addition to the freestanding assembly selftest under QEMU in nineteen
   modes:
   - `b`: ABI version, output/print/write/eprint formatting, bounds and
     checked 32/64-bit signed/unsigned arithmetic, memcpy/memset, heap
     alloc/realloc/free, `alloc(0)` uniqueness, deterministic allocator
     size-class/split/canary/churn stress, string length/concat,
     frame push/backtrace/pop/reset, all 36 atomics width/RMW/ordering
     validation checks, raw futex mismatch/timeout/wake, monotonic time and
     sleep bounds, yield/cancellation polls;
   - `t`/`o`/`z`: R0001 bounds, R0002 overflow, and R0003 divide-by-zero
     traps (exit 101, exact stderr, including an active frame line);
   - `f`: `lang_rt_assert` fatal (exit 1); `r`: custom `lang_rt_trap`;
   - `y`: embedded mutex/rwlock payload creation, initialization, get/set,
     size/pointer/legacy error rejection, and destroy/stale-handle checks;
   - `c`: four clone-backed threads incrementing a mutex-protected counter
     (4000 total), mutex lock timeout, thread join timeout (`-ETIMEDOUT`,
     handle remains joinable), thread cancellation waking a blocked channel
     recv, typed/untyped channel FIFO/close/destroy/timeout/try semantics,
     RwLock readers/writer/trylock/timeout/destroy plus concurrent writer
     and reader wakeup on unlock, condvar signal wait with mutex handoff and
     timed wait re-acquire, sequential and four-thread concurrent once,
     burst/delayed/join-timeout/cancelled tasks, task self-checks
     (`task_yield`, `task_cancelled`, `scheduler_shutdown` from a task ->
     `-EDEADLK`), timer create/arm/rearm/cancel/destroy and callback
     ordering/suppression, scheduler stats layout, graceful shutdown and
     restart with persisted worker count, deterministic work stealing across
     two workers (gate task + round-robin tiny tasks + stats/stack-pool
     assertions), and extended 4200-live-handle table capacity (slots >=4096,
     lock/unlock and stale-handle checks);
   - `q`: bounded worker pool growth with blocked tasks, dedicated timer
     thread fan-out, cancellation, and graceful shutdown/reinit;
   - `w`: raw frame-pointer backtrace walk fallback;
   - `h`: runtime hardening — large-free `madvise(MADV_DONTNEED)` trimming
     (reallocated interior pages read zero), RwLock writer-exit
     `-EOWNERDEAD` poisoning and recovery for both `write_lock` and
     `read_lock`, reader turnstile admission ahead of a pending writer,
     RwLock/mutex wait-graph cycle detection, recursive `once_call`
     self-deadlock (`-EDEADLK`), and cancelled join-chain breaking so a
     cancel+join race does not falsely report `-EDEADLK`;
   - `m`: allocator magazines — exact-size magazine cap and global overflow
     coalescing, deterministic `heap_stats` counts, cached-block rejection
     by `str_free`, both fast-path and global-path double-free accounting,
     LIFO magazine allocation, and thread-exit magazine flush verified by
     global coalescing/free stats.

### TSan/pthread concurrency validation (mandatory on supported hosts)

`src/runtime/librt_x64.S` is freestanding raw-syscall assembly and is not
TSan-instrumented (and its `%gs` TLS bootstrap cannot be combined with glibc
pthreads in one process). `tests/runtime/test_tsan.py` therefore builds
`tests/runtime/tsan_protocol_harness.c` with `-fsanitize=thread -pthread`
and executes it under ThreadSanitizer on Linux, together with the C
query-engine runtime (`src/query/*.c`, pthread worker pool) built with
`tests/unit/test_query.c` under TSan. The protocol harness runs a
pthread/condvar model of the same ABI v6 scheduler protocol plus
`_Static_assert` checks of the C-visible header invariants (ABI version,
constants, `LangStr`/`LangRtFrame`/`LangRtTaskStats` sizes and offsets). It
stresses bounded M:N task execution, per-worker FIFO queues and
deterministic work stealing, gate concurrency, join/timeout/cancel/
self-join/shutdown rules, extended 65536-slot handle encoding, duplicate
concurrent joins (one winner), cancel-vs-join races, timer
arm/re-arm/cancel/destroy, delayed tasks, stack-pool reuse bounds, and clean
shutdown across repeated iterations.

The suite is fail-loud, with no skip branch: it discovers `CC`/`cc`/`clang`/
`gcc` candidates and requires one whose `-fsanitize=thread` probe compiles
and runs. It also compiles and runs a negative-control program that
deliberately races two writers on one address and requires TSan to report
that race, proving the sanitizer is actually instrumenting the process.
Missing compiler, unavailable TSan runtime, failed or silent instrumentation,
timeout, harness crash, or any TSan report fails the test with captured
diagnostics. `scripts/gate.sh`, `make python-tests`, the CI gate, and the
nightly sanitizer matrix (clang and gcc) all run this suite; CI installs the
available `libtsan*` runtime package when the distro packages it separately.

## Known limitations (ABI v6)

- The executable ABI contract model in `proofs/lean/RuntimeAbi.lean` /
  `RuntimeAbiSafety.lean` proves the modeled trap mappings, checked-arithmetic/
  bounds behavior, string/array copy bounds, allocator alignment/capacity/size
  classes, v6 handle token bounds/table lookup, and x86-64/AArch64 register/
  syscall conventions (`tests/lean/test_runtime_abi.sh`). It is a model, not a
  refinement proof of the assembly implementations, kernel syscalls, actual
  allocator free-list/coalescing bookkeeping, or concurrency/scheduler runtime.
- Supported targets are x86-64 Linux (`librt_x64.S`), AArch64 Linux
  (`librt_arm64.S`, validated standalone under QEMU and wired into the
  direct ARM64/LLVM shared-runtime build pipelines), and RISC-V 64 Linux
  (`librt_riscv64.S`, validated under QEMU and wired into the direct RISC-V
  shared-runtime build pipeline). Freestanding only (no libc-linked dynamic
  profile or CRT/entry glue).
- Tasks use a bounded worker pool (1..64 workers) with per-worker FIFO
  local queues and round-robin work stealing; on both x86-64 and AArch64
  each local queue has its own cache-line spinlock (lock order `sched_lock ->
  lq_lock`) while queue enqueue/dequeue and stealing still use spinlocks
  rather than lock-free deques (spawn/timer wake syscalls and task-completion
  join wakeups are gated on sleeper/joiner counters), and there is no
  stackful task suspension or migration of an
  already-blocked task; tasks block OS workers while waiting. The pool
  grows helper workers up to the 64-worker cap when all live workers are
  parked in cancellable runtime waits with queued work, but tasks blocked
  in raw syscalls/spins are not detected, so nested waits or >64 blocked
  tasks can still stack up. Threads (`lang_rt_thread_spawn`) remain 1:1
  clone-backed OS threads with no detached/daemon mode or thread-local
  destructors. Timers and delayed-task deadlines are serviced by a
  dedicated timer thread (not worker polling); each due timer callback is
  dispatched to a detached helper thread (guarded 512 KiB stack, inline
  fallback on `clone` failure), so a blocking callback no longer stalls
  later timers, though it still costs one short-lived OS thread per fire.
  Handle tables start at 65536 slots per subsystem and grow dynamically on
  demand up to 1048576 slots (the 4096-slot base encoding stays
  v4-compatible; growth is via the table descriptor, not a fixed array).
- Task and worker stacks have a 4 KiB `PROT_NONE` guard plus 512 KiB usable;
  task stacks are pooled up to 64 (and TCBs up to 256) before excess is
  unmapped/freed. There is no alternate signal stack or graceful
  stack-overflow recovery/diagnostic (overflow faults as SIGSEGV).
- Handles use a 31-bit per-slot generation counter, so ABA aliasing cannot
  occur until generation wrap after 2^31 creations in one slot. Concurrent
  duplicate join/destroy is memory-safe (one winner, losers `-EINVAL`), and
  deferred free may delay final unmap/struct free past the winning call
  while another thread/task still holds a run/operation reference.
  Shutdown drains worker stacks/TCBs and reuse pools but does not destroy
  finished unjoined task handles or armed timers; armed timers fire after
  the next scheduler start.
- Cancellation is cooperative and flag-based (no forced thread termination
  or cancellation masks): blocked mutex/RwLock/condvar/channel/once waits
  and joins publish their futex address and are woken immediately by a
  targeted `futex_wake` plus a `SIGUSR1` delivered with `tgkill` (handler is
  an async-signal-safe bare return; see the cancellation convention above),
  with no periodic polling slice. Operations that complete without blocking
  can still succeed after a cancellation request. `sleep_ns`, raw futex
  waits, `once` init bodies, timer callbacks, and user code are not
  cancellation points. There are no scope cancellation trees or
  continuation tasks; timer callbacks cannot be cancelled while running.
- Atomics cover 8/16/32/64-bit integer widths and fetch_and/or/xor, but
  there is no weak CAS and no lock-backed fallback for non-lock-free types;
  ordering enforcement is runtime validation of the operation/ordering
  pair plus target hardware mapping (x86-64 TSO locked operations; AArch64
  acquire/release `ldaxr`/`stlxr`/`ldar`/`stlr` with `dmb ish` fences for
  SeqCst loads/stores and RMW exclusives), without formal memory-model
  litmus tests or TSan instrumentation of the assembly runtimes. The
  pthread/TSan harness validates ABI header invariants and a protocol model;
  it cannot instrument `librt_x64.S` or `librt_arm64.S` itself. Objects must
  be naturally aligned for guaranteed atomicity.
- On x86-64 mutexes provide owner-death poisoning (`-EOWNERDEAD` recovery
  via `mutex_unlock`), self-recursion detection (`-EDEADLK`), owner-checked
  unlock (`-EPERM`), fair FIFO turnstile handoff, and timed+untimed
  wait-for-graph cycle detection (`WFG_FLAG_TIMED`, multi-waiter lists on
  condvars/channels, cancelled-TCB chain breaking) across mutexes, RwLocks,
  `once_call`, condvars, channels, and thread/task joins. On AArch64 mutexes
  still track advisory owner tid/TCB without poisoning/FIFO handoff, timed
  waits publish no wait-graph edge, and condvar/channel objects track one
  parked waiter TCB. RwLocks on both architectures track writer/reader TCBs,
  poison on writer exit (`-EOWNERDEAD`), and use a reader turnstile.
  Condvar waits can wake spuriously (callers must loop on their predicate);
  timed waits are built on relative monotonic deadlines rather than kernel
  hrtimers. `once_call` is not reentrant and concurrent destroy racing
  blocked callers can cause those callers to return `-EINVAL`.
- Channels allocate one heap message per send. Capacity >= 1 uses the
  bounded lock-free MPMC ring; capacity 0 is an unbuffered rendezvous
  handoff layered on the same single-slot ring (send stays active until
  consume or retracts atomically on timeout/cancel/close). On both x86-64
  and AArch64 the ring is lock-free MPMC (Vyukov bounded queue): message preparation/copy is
  outside the claim window, per-channel spinlocks are gone from the
  send/recv data path, and the multi-threaded 4-producer/4-consumer
  contention stress in `tests/runtime/bench_librt.c` checks exact FIFO
  multiset sum/count; handle-table lookup still uses the per-subsystem
  table micro-lock. Typed channels enforce only an exact byte-size element
  check; there is no runtime type-tag identity check (language-level element
  typing integration remains). Untyped channels still validate recv size
  against the queued message size.
- Allocator uses bump + segregated-size-class/overflow free lists with
  boundary-tag adjacent-block coalescing and per-thread small-block
  magazines (<=512 bytes) on both x86-64 and AArch64; x86-64 further shards
  chunks and free-list locking across 16 cache-line-aligned arenas (with
  4-bit arena tagging in block headers for lock-sharded large allocations,
  `realloc`, cross-thread frees, `str_free`, and thread-exit magazine
  flushes), while AArch64 still uses a global heap lock for large blocks,
  `realloc`, and `str_free`. On both x86-64 and AArch64 freeing a
  sufficiently large block returns its interior pages to the kernel with
  `madvise(MADV_DONTNEED)` while keeping the chunk reusable. It is not
  TSan-instrumented (freestanding asm build). ABI v6 adds safe double-free
  handling, a chunk registry, `lang_rt_heap_stats`, and validated
  `lang_rt_str_free` reclamation. The deterministic allocator stress covers
  classes, splitting, coalescing, realloc, canaries, multithreaded churn,
  sharded cross-thread large/small frees, `madvise` trimming, and
  string-free reclamation on x64 and ARM64/QEMU (`gc_x64.S`,
  `stress_arm64.S`).
- Frame stacks are thread-local via `%gs` (x86-64) or `tpidr_el0` (AArch64),
  max 256 frames each (worker TCB frame stacks are reset per task). Compiled
  code emits `LangRtFrame` descriptors and automatic push/pop scopes on all
  native backends; `lang_rt_backtrace_print` unwinds raw frames with
  embedded DWARF CFI (or frame pointers for LLVM's symbol-only table) and
  resolves source symbols via `__lang_bt_meta`, with raw-address fallback
  for frames outside metadata. There is still no per-thread trap exit
  isolation (traps abort the process via `exit_group`).
- The ARM64 runtime is covered by the assembly selftest (including the `h`
  hardening mode for wait-graph/poison/turnstile/large-free trimming and the
  `m` allocator-magazine mode) plus `stress_arm64.S`
  allocator/GC/multithread/cancellation stress and `wfg_arm64.S`
  condvar/channel wait-graph modes under QEMU, and is selectable by the direct ARM64 backend via
  `lang build --backend=arm64 --runtime=shared` (and by the LLVM AArch64
  pipeline); there is still no ARM64 litmus/formal memory model validation
  and the full x86-64 race/guard harness is not duplicated on ARM64. The direct x86-64, fast and
  ARM64 backends keep their self-contained inline helpers by default and opt
  into the shared runtime with `--runtime=shared`/`--link-runtime`, which
  exposes the full 223-symbol ABI v6 surface (concurrency, allocator, trap,
  print, string and checked-arithmetic entry points) via
  `librt_x64.S`/`librt_arm64.S`/`librt_riscv64.S` plus a fixed-name adapter
  object whose descriptor-to-`LangStr` shims cover `__lang_rt_str_concat`,
  `__lang_rt_str_eq` and `__lang_rt_str_cmp` (print/alloc/assert/bounds/trap/
  checked arithmetic/`str_len`/`lang_rt_str_eq|cmp` call sites use `lang_rt_*`
  directly). All targets are linked by the built-in ELF linker (AArch64 and
  RISC-V through the built-in static executable path, so no external
  `ld`/`ld.lld` is required). `tests/runtime/test_shared_runtime.py` covers
  object symbol references, trap/assert parity, assembler fallback, a
  no-external-ld AArch64 build and execution for both x86-64 backends plus
  AArch64 and RISC-V under QEMU; RISC-V uses `librt_riscv64.S` and the
  LP64/rv64ima adapter.

## Remaining runtime work (follow-up checklist items)

- Lock-free/relaxed per-worker deques for work stealing (both architectures
  now use per-queue spinlocks for enqueue/dequeue/stealing), stackful task
  suspension so tasks can suspend on channels/timers/mutexes without blocking
  workers, and structured scopes (signal-based cancellation wakeups with a
  targeted futex handshake now eliminate the former 50 us polling fallback
  slice; lock-free Vyukov channel rings are implemented on both
  architectures). Worker growth covers cancellable waits and `sleep_ns`
  when runnable work is pending (bounded by `TASK_MAX_WORKERS`); on x86-64
  both untimed and positive-timeout mutex/rwlock/once/condvar/channel/join
  cycles are detected (`-EDEADLK`, with doubly-linked multi-waiter lists on
  condvars/channels), while AArch64 still tracks untimed waits and a single
  waiter TCB on condvars/channels. Timer
  callbacks are dispatched to a detached helper thread per fire (inline
  fallback on `clone` failure), so a blocking callback no longer serializes
  later timers; dispatching callbacks onto pooled scheduler workers (so a
  fire does not create a short-lived OS thread) remains future work.
- Weak CAS, non-lock-free fallbacks, ARM64 stress/race parity and
  memory-model litmus tests, and either TSan-instrumented C implementations
  of the concurrency primitives or a validated sanitizer integration path
  for the assembly runtimes.
- Automatic compiler emission of `lang_rt_frame_push`/`pop` scopes is in
  place on all four native backends; raw unwinding now interprets embedded
  DWARF CFI streams and resolves function/source symbols via `__lang_bt_meta`
  (LLVM uses a symbol-only table with frame-pointer unwinding). Remaining
  limits are frame-pointer dependence, no inlined-frame reconstruction, and
  no symbolization for external/system frames without metadata.
- RwLock strict FIFO fairness (both runtimes have reader turnstiles and
  `-EOWNERDEAD` poisoning), AArch64 parity for mutex robustness/poisoning/
  FIFO handoff, timed wait-graph cycles, and sharded allocator arenas (all
  implemented on x86-64), and sparse/dynamic handle tables if workloads need
  more than 1048576 live handles per subsystem.
- Language-level channel element typing integration (unbuffered rendezvous
  capacity-0 channels are implemented on both architectures).
- Startup/entry glue (`_start` stack/args/env, global init/fini ordering,
  cleanup/flush, `main` call) and dynamic-profile (libc-linked) librt variant.
- Allocator refinement: AArch64 sharded-arena parity (x86-64 now shards
  across 16 arenas beyond per-thread small-block magazines), idle chunk
  trimming beyond the large-free `madvise` on both architectures, debug
  poison/sentinel tracking, tracing/arena
  reclamation strategies with documented roots, and automatic compiler
  emission of `lang_rt_str_free`/`lang_rt_free` for temporary strings and
  boxes (the v6 API/hook and stress tests are in place, but codegen does
  not yet auto-release temporaries).
- Broader string/buffer helpers (indexing/slices/formatted output) and
  stdlib formatting primitives.
- Codegen integration: emit `LangRtFrame` descriptors, push/pop calls and
  runtime header hash in cache keys/object metadata; verify direct-vs-LLVM
  parity; retire the inline AST-descriptor ABI shims (`__lang_rt_str_concat`,
  `__lang_rt_str_eq/cmp`) in favour of direct by-value `LangStr` calls
  (shared string equality/ordering and `str_len` are now in the ABI and used
  by all backends).
