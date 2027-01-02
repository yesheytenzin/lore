/* librt.h — Lang shared runtime ABI (ABI version 6, x86-64/AArch64/RISC-V Linux).
 *
 * This header is the single source of truth for the versioned runtime ABI
 * shared by the direct x86-64/ARM64/RISC-V backends and the LLVM backend.
 * Freestanding implementations: src/runtime/librt_x64.S (x86-64, System V
 * AMD64), src/runtime/librt_arm64.S (AArch64 Linux, AAPCS64), and
 * src/runtime/librt_riscv64.S (RISC-V 64 Linux, LP64/rv64ima).
 * All use only raw Linux syscalls and have no libc/CRT or C++ runtime
 * dependency, and all export the same 220 lang_rt_* symbols.  ABI v6 is
 * a backward-compatible extension of v5: it adds explicit heap/string
 * reclamation support (lang_rt_str_free) and allocator statistics
 * (lang_rt_heap_stats) without changing any v1-v5 signature or layout.
 * src/runtime/librt_llvm.ll mirrors these declarations for LLVM IR callers.
 *
 * Conventions:
 *   - x86-64: System V AMD64 ABI (integer args in rdi, rsi, rdx, rcx, r8,
 *     r9; integer result in rax; callee-saved rbx, rbp, r12-r15).
 *   - AArch64: AAPCS64 ABI (integer/pointer args in x0..x7; integer result
 *     in x0; callee-saved x19..x28, fp x29, lr x30; sp 16-byte aligned at
 *     call boundaries).  A returned LangStr uses x0 (data), x1 (len); two
 *     LangStr arguments use x0/x1 and x2/x3.
 *   - LangStr is a by-value two-eightbyte struct:
 *       x86-64: data (offset 0) -> rdi for the first argument,
 *               len  (offset 8) -> rsi,
 *               returned in rax (data), rdx (len);
 *               two LangStr arguments occupy rdi/rsi and rdx/rcx.
 *       AArch64: data -> x0, len -> x1, returned in x0/x1;
 *                two LangStr arguments occupy x0/x1 and x2/x3.
 *       RISC-V 64: data -> a0, len -> a1, returned in a0/a1;
 *                two LangStr arguments occupy a0/a1 and a2/a3; scalar f64
 *                arguments use fa0..fa7.
 *   - bool arguments are 0/1 in the low byte of the argument register;
 *     upper bits are ignored.
 *   - All lengths/sizes are unsigned 64-bit.
 *   - Runtime output uses unbuffered raw write(2) syscalls on fds 1/2.
 *   - A trap writes one line "lang: runtime error [R####]: msg\n" to stderr
 *     (plus active frame lines, if any), then exits with status 101.
 *   - lang_rt_fatal writes "lang: runtime error: msg\n" and exits 1.
 *   - ABI v5 introduced the bounded M:N task worker pool, timers, and
 *     scheduler stats (still present in v6); ABI v6 adds the heap/string
 *     reclamation surface (lang_rt_str_free, lang_rt_heap_stats) and
 *     worker-growth/cancellation-latency hardening.
 *     v5 makes tasks run on a bounded M:N worker pool (N worker OS
 *     threads, configurable via task_scheduler_init, default 4, max 64)
 *     with per-worker FIFO local run queues and work stealing, delayed
 *     tasks, per-task pooled guarded stacks, pooled task TCBs, explicit
 *     graceful scheduler shutdown, timer handles, and scheduler
 *     statistics.  Task handles, join/cancel semantics, and all v4
 *     symbols are preserved; the task_spawn implementation change is why
 *     v5 is a breaking bump.
 *     v4 implements the concurrency and timing surface: 8/16/32/64-bit
 *     atomics with explicit ordering validation, raw futex wait/wake,
 *     clone(2)-backed OS threads, futex mutexes, RwLocks, condvars, once,
 *     bounded and typed channels with nonblocking try ops, and structured
 *     tasks with cooperative cancellation.  v4 adds CLOCK_MONOTONIC timing
 *     (`lang_rt_monotonic_ns`, `lang_rt_sleep_ns`), timed wait/accept
 *     variants returning -ETIMEDOUT, thread cancellation
 *     (`lang_rt_thread_cancel`/`lang_rt_thread_cancelled`), cancellation-aware
 *     mutex/RwLock/condvar/channel/once/join waits returning -ECANCELED,
 *     and enlarged handle tables (4096 slots in v4/v5 base encoding, with
 *     a compatible v5 extension to 65536 slots).  The allocator and
 *     frame/backtrace stack are thread-safe / thread-local.  Handles are
 *     non-negative opaque 64-bit tokens: low 12 bits hold slot[11:0],
 *     bits 12..42 a 31-bit per-slot generation counter, and bits 43..46
 *     hold slot[15:12] for the extended slots 4096..65535 (base slots
 *     0..4095 encode exactly as in v4).  Stale handles never alias reused
 *     slots dynamically grown up to 1048576; negative results are Linux
 *     errno values (e.g. -22 = -EINVAL,
 *     -110 = -ETIMEDOUT, -125 = -ECANCELED).
 *   - Handle-table lookups take an internal table lock and acquire a
 *     temporary reference on the object; destroy/join unlink the slot and
 *     drop the table reference, and memory is freed only when the last
 *     reference is released.  Concurrent lookup/destroy/join/cancel and
 *     channel operations are therefore memory-safe; double join/destroy
 *     returns -EINVAL (or -EBUSY for delete/destroy of a live/in-use
 *     mutex, rwlock, condvar, or open channel).
 *
 * Do not change an existing signature or struct layout without bumping
 * LANG_RT_ABI_VERSION.
 */
#ifndef LANG_RUNTIME_LIBRT_H
#define LANG_RUNTIME_LIBRT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LANG_RT_ABI_VERSION 6u
#define LANG_RT_ABI_VERSION_MAJOR 6u
#define LANG_RT_ABI_VERSION_MINOR 0u

/* Initial handle-table capacity per concurrency subsystem; tables grow
 * dynamically on demand up to LANG_RT_HANDLE_MAX_SLOTS.  The base 4096 slots
 * keep the v4 12-bit slot encoding; slots 4096..65535 use tag bits 43..46
 * above the 31-bit generation, and slots 65536..1048575 use bits 47..50
 * (handles remain opaque non-negative 64-bit tokens and old handles decode
 * unchanged). */
#define LANG_RT_HANDLE_SLOTS 65536u
#define LANG_RT_HANDLE_MAX_SLOTS 1048576u
#define LANG_RT_HANDLE_BASE_SLOTS 4096u

/* ABI v5 bounded task scheduler defaults/limits and stats layout size. */
#define LANG_RT_TASK_DEFAULT_WORKERS 4u
#define LANG_RT_TASK_MAX_WORKERS 64u
#define LANG_RT_TASK_STACK_BYTES 524288u
#define LANG_RT_TASK_STACK_GUARD_BYTES 4096u
#define LANG_RT_TASK_STATS_BYTES 96u

/* ABI v6 heap reclamation statistics snapshot size (bytes). */
#define LANG_RT_HEAP_STATS_BYTES 80u

/* Maximum embedded payload size accepted by mutex/rwlock payload entry
 * points (bytes); payload access sizes must match the object's creation
 * size exactly.  Sizes of 0 or above this limit return -EINVAL. */
#define LANG_RT_LOCK_PAYLOAD_MAX 256u

#define LANG_RT_TRAP_EXIT_CODE 101
#define LANG_RT_FATAL_EXIT_CODE 1

#define LANG_RT_MAX_FRAMES 256u /* fixed shadow frame stack depth */

#define LANG_RT_ENOSYS 38 /* Linux ENOSYS (legacy v1 stub result) */
#define LANG_RT_STUB_RESULT (-(int64_t)LANG_RT_ENOSYS)

/* Negative int64 status codes returned by concurrency entry points
 * (Linux errno values; 0 means success unless documented otherwise). */
#define LANG_RT_EINTR 4
#define LANG_RT_EAGAIN 11
#define LANG_RT_ENOMEM 12
#define LANG_RT_EFAULT 14
#define LANG_RT_EBUSY 16
#define LANG_RT_EINVAL 22
#define LANG_RT_EPIPE 32
#define LANG_RT_EDEADLK 35
#define LANG_RT_ENODATA 61
#define LANG_RT_ETIMEDOUT 110
#define LANG_RT_ECANCELED 125

/* Lang atomic orderings (0..4) accepted by the atomic entry points.
 * Ordering values outside 0..4 are rejected with -EINVAL.  Pure loads
 * accept Relaxed/Acquire/SeqCst; pure stores accept Relaxed/Release/SeqCst;
 * read-modify-write ops (cas/swap/fetch_*) accept all five orderings. */
#define LANG_RT_ORDERING_RELAXED 0u
#define LANG_RT_ORDERING_ACQUIRE 1u
#define LANG_RT_ORDERING_RELEASE 2u
#define LANG_RT_ORDERING_ACQREL 3u
#define LANG_RT_ORDERING_SEQCST 4u

#if defined(__GNUC__) || defined(__clang__)
#define LANG_RT_NORETURN __attribute__((noreturn))
#else
#define LANG_RT_NORETURN
#endif

/* String view: pointer + byte length, no implicit NUL terminator. */
typedef struct LangStr {
  const uint8_t *data; /* offset 0 */
  uint64_t len;        /* offset 8 */
} LangStr;

/* Pure-Lang OS/process builtin ABI (pointer-to-descriptor string convention).
 * Input string arguments are LangStr descriptors passed by pointer; string
 * results are pointers to a 16-byte descriptor allocated by the runtime.
 * Callers must not free descriptors. Status-returning APIs return 0 / a
 * non-negative count on success or a negative Linux errno. */
void *lang_rt_os_arg(int64_t index);
int64_t lang_rt_os_args_count(void);
void *lang_rt_os_env(const LangStr *name);
int64_t lang_rt_os_env_exists(const LangStr *name);
void lang_rt_os_exit(int32_t code) LANG_RT_NORETURN;
void *lang_rt_os_cwd(void);
int64_t lang_rt_os_chdir(const LangStr *path);
int64_t lang_rt_os_file_exists(const LangStr *path);
void *lang_rt_os_file_read(const LangStr *path);
int64_t lang_rt_os_file_write(const LangStr *path, const LangStr *data);
int64_t lang_rt_os_file_remove(const LangStr *path);
int64_t lang_rt_os_file_append(const LangStr *path, const LangStr *data);
int64_t lang_rt_os_file_size(const LangStr *path);
int64_t lang_rt_os_file_copy(const LangStr *src, const LangStr *dst);
int64_t lang_rt_os_mkdir(const LangStr *path);
int64_t lang_rt_os_rmdir(const LangStr *path);
int64_t lang_rt_os_rename(const LangStr *old_path, const LangStr *new_path);
int64_t lang_rt_os_dir_exists(const LangStr *path);
int64_t lang_rt_os_spawn(const LangStr *path, const LangStr *args);
int64_t lang_rt_os_wait(int32_t pid);
int64_t lang_rt_os_wall_time_secs(void);
int64_t lang_rt_os_wall_time_ns(void);
int64_t lang_rt_os_fd_open(const LangStr *path, int32_t flags);
void *lang_rt_os_fd_read(int32_t fd, int32_t count);
int64_t lang_rt_os_fd_write(int32_t fd, const LangStr *data);
int64_t lang_rt_os_fd_seek_set(int32_t fd, int64_t offset);
int64_t lang_rt_os_fd_seek_cur(int32_t fd, int64_t offset);
int64_t lang_rt_os_fd_seek_end(int32_t fd, int64_t offset);
int64_t lang_rt_os_fd_close(int32_t fd);
void *lang_rt_os_fd_stat(int32_t fd);
void *lang_rt_os_stat(const LangStr *path);
void *lang_rt_os_lstat(const LangStr *path);
int64_t lang_rt_os_fd_truncate(int32_t fd, int64_t size);
int64_t lang_rt_os_truncate(const LangStr *path, int64_t size);
int64_t lang_rt_os_chmod(const LangStr *path, int32_t mode);
int64_t lang_rt_os_fchmod(int32_t fd, int32_t mode);
int64_t lang_rt_os_symlink(const LangStr *target, const LangStr *link_path);
void *lang_rt_os_readlink(const LangStr *path);
int64_t lang_rt_os_pipe(void);
void *lang_rt_os_list_dir(const LangStr *path);
void *lang_rt_os_env_raw(void);
int64_t lang_rt_os_spawn_ex(const LangStr *path, const LangStr *spec);

/* IPv4 numeric socket surface (AF_INET only; IPv6/DNS names are rejected by
 * the stdlib parser, never resolved here).  Sockets are nonblocking and
 * close-on-exec with SO_REUSEADDR enabled; every operation takes a bounded
 * timeout (milliseconds, 0..65535) and returns 0/count or -errno.
 * Bind spec: (ipv4_host_order << 16) | port (upper 16 bits must be zero).
 * Connect spec: (timeout_ms << 48) | (ipv4_host_order << 16) | port.
 * send spec: i32 LE timeout_ms + payload (payload <= LANG_RT_NET_IO_MAX).
 * recv spec: i32 LE timeout_ms + i32 LE max_bytes (1..LANG_RT_NET_IO_MAX).
 * sendto spec: i32 LE timeout_ms + i32 LE port + u32 LE ipv4 + payload.
 * recvfrom spec: i32 LE timeout_ms + i32 LE max_bytes.
 * recv returns payload bytes directly on success (length 1..max_bytes), an
 * empty string on EOF, and a zeroed string of length max_bytes + 4 with an
 * [i32 status] prefix on error; recvfrom returns
 * [i32 status][i32 source_port][u32 source_ipv4][data]. */
#define LANG_RT_NET_IO_MAX 1048576u
#define LANG_RT_NET_TIMEOUT_MAX 65535u
int64_t lang_rt_os_net_socket(int32_t kind);
int64_t lang_rt_os_net_bind(int32_t fd, int64_t spec);
int64_t lang_rt_os_net_listen(int32_t fd, int32_t backlog);
int64_t lang_rt_os_net_accept(int32_t fd, int32_t timeout_ms);
int64_t lang_rt_os_net_connect(int32_t fd, int64_t spec);
int64_t lang_rt_os_net_send(int32_t fd, const LangStr *spec);
void *lang_rt_os_net_recv(int32_t fd, const LangStr *spec);
int64_t lang_rt_os_net_sendto(int32_t fd, const LangStr *spec);
void *lang_rt_os_net_recvfrom(int32_t fd, const LangStr *spec);
int64_t lang_rt_os_net_close(int32_t fd);
int64_t lang_rt_os_net_local_port(int32_t fd);
/* IPv6/dual-stack numeric sockets (AF_INET6 with IPV6_V6ONLY=0).
 * IPv6 address bytes in specs/results are raw network-order 16-byte values;
 * all integer fields are little-endian i32.
 *   bind6 spec:     [port][16 addr] (20 bytes)
 *   connect6 spec:  [timeout_ms][port][16 addr] (24 bytes)
 *   sendto6 spec:   [timeout_ms][port][16 addr][payload] (>=24 bytes)
 *   recvfrom6 spec: [timeout_ms][max_bytes] (8 bytes)
 *   recvfrom6 result: [status][port][16 addr][payload] (>=24 bytes) */
int64_t lang_rt_os_net_socket6(int32_t kind);
int64_t lang_rt_os_net_bind6(int32_t fd, const LangStr *spec);
int64_t lang_rt_os_net_connect6(int32_t fd, const LangStr *spec);
int64_t lang_rt_os_net_sendto6(int32_t fd, const LangStr *spec);
void *lang_rt_os_net_recvfrom6(int32_t fd, const LangStr *spec);
/* AF_UNIX sockets (nonblocking, close-on-exec). Path specs are raw path
 * bytes without a trailing NUL: 1..LANG_RT_NET_UNIX_PATH_MAX bytes with no
 * embedded NUL; empty/embedded-NUL yields -EINVAL and overlong yields
 * -ENAMETOOLONG. Bind/connect never unlink or create parent directories;
 * caller owns explicit close and path cleanup (unlink). Shared listen,
 * accept, send, recv, and close operate on the resulting descriptor. */
#define LANG_RT_NET_UNIX_PATH_MAX 107u
int64_t lang_rt_os_net_unix_socket(int32_t kind);
int64_t lang_rt_os_net_unix_bind(int32_t fd, const LangStr *path);
/* unix_connect spec: i32 LE timeout_ms (0..LANG_RT_NET_TIMEOUT_MAX) + path. */
int64_t lang_rt_os_net_unix_connect(int32_t fd, const LangStr *spec);

/* Static trap/frame descriptor emitted by codegen in read-only data.
 * Field offsets are part of ABI v1 (32 bytes, naturally aligned):
 *   func   +0   function name (NUL-terminated, required)
 *   file   +8   source file path (NUL-terminated, required)
 *   module +16  module name (NUL-terminated, may be NULL)
 *   line   +24  source line (u32)
 *   column +28  source column (u32)
 */
typedef struct LangRtFrame {
  const char *func;
  const char *file;
  const char *module;
  uint32_t line;
  uint32_t column;
} LangRtFrame;

/* Task scheduler statistics snapshot (ABI v5, 96 bytes, all u64 fields;
 * offsets are part of the ABI and checked by the runtime/TSan tests).
 *   workers_configured  +0   configured worker count (default 4 if unset)
 *   worker_threads      +8   live scheduler worker OS threads
 *   queue_depth         +16  runnable tasks waiting in local/stealable queues
 *   active_tasks        +24  tasks currently executing on workers
 *   delayed_tasks       +32  delayed tasks waiting for their deadline
 *   tasks_submitted     +40  tasks accepted since the last scheduler start
 *   tasks_completed     +48  task entry functions that have returned
 *   task_stacks_cached  +56  guarded task stacks currently in the pool
 *   task_stacks_created +64  task stacks mmap'd since the last start
 *   task_tcbs_cached    +72  task TCBs currently in the reuse pool
 *   timers_armed        +80  timer handles currently armed (pending)
 *   reserved            +88  must be zero
 */
typedef struct LangRtTaskStats {
  uint64_t workers_configured;
  uint64_t worker_threads;
  uint64_t queue_depth;
  uint64_t active_tasks;
  uint64_t delayed_tasks;
  uint64_t tasks_submitted;
  uint64_t tasks_completed;
  uint64_t task_stacks_cached;
  uint64_t task_stacks_created;
  uint64_t task_tcbs_cached;
  uint64_t timers_armed;
  uint64_t reserved;
} LangRtTaskStats;

/* Heap reclamation statistics snapshot (ABI v6, 80 bytes, all u64 fields).
 * Fields are updated under the allocator lock.
 *   chunk_bytes          +0   total bytes mapped in heap chunks
 *   live_bytes           +8   sum of capacities of live (allocated) blocks
 *   peak_live_bytes      +16  high-water mark of live_bytes
 *   alloc_count          +24  successful lang_rt_alloc/realloc allocations
 *   free_count           +32  successful block frees
 *   realloc_count        +40  realloc calls with non-NULL ptr and size > 0
 *   coalesce_count       +48  adjacent free-block coalesces performed
 *   double_free_count    +56  frees skipped because the block was already free
 *   chunk_count          +64  heap chunks mmap'd since process start
 *   reserved             +72  must be zero
 */
typedef struct LangRtHeapStats {
  uint64_t chunk_bytes;
  uint64_t live_bytes;
  uint64_t peak_live_bytes;
  uint64_t alloc_count;
  uint64_t free_count;
  uint64_t realloc_count;
  uint64_t coalesce_count;
  uint64_t double_free_count;
  uint64_t chunk_count;
  uint64_t reserved;
} LangRtHeapStats;

/* ---------------------------------------------------------------------- */
/* ABI identity and process control                                       */
/* ---------------------------------------------------------------------- */

/* Returns LANG_RT_ABI_VERSION; linked programs compare this at startup. */
uint64_t lang_rt_abi_version(void);

/* exit(2) wrapper (never returns). */
void lang_rt_exit(int code) LANG_RT_NORETURN;

/* ---------------------------------------------------------------------- */
/* Time (CLOCK_MONOTONIC, nanoseconds; raw clock_gettime/nanosleep)       */
/* ---------------------------------------------------------------------- */

/* Monotonic clock value in nanoseconds (>= 0), or a negative errno. */
int64_t lang_rt_monotonic_ns(void);

/* Sleep for at least ns nanoseconds using absolute monotonic deadlines
 * (EINTR-resilient).  Returns 0 or a negative errno. */
int64_t lang_rt_sleep_ns(uint64_t ns);

/* Timeout convention for all *_timeout entry points below:
 *   timeout_ns < 0  : wait indefinitely (still cancellation-aware)
 *   timeout_ns == 0 : attempt once; return -ETIMEDOUT if unavailable
 *   timeout_ns > 0  : relative CLOCK_MONOTONIC timeout, -ETIMEDOUT on expiry
 * Cancellation convention for blocking waits: if the current thread/task
 * cancellation flag is observed while waiting, the wait returns -ECANCELED.
 * Cancellation wakes blocked waits immediately via a targeted futex wake and
 * SIGUSR1 (tgkill; async-signal-safe bare handler), with no polling slice.
 * The runtime saves the previous SIGUSR1 action on first use and restores it
 * in lang_rt_exit; SIGUSR1 is reserved while cancellation is active. */

/* ---------------------------------------------------------------------- */
/* Heap allocator (mmap bump + segregated size-class free lists, 16B)     */
/* ---------------------------------------------------------------------- */

/* Allocate at least size bytes, 16-byte aligned. Returns NULL on failure.
 * size == 0 yields a unique non-NULL 16-byte allocation. */
void *lang_rt_alloc(uint64_t size);

/* Return a block to the free list. ptr == NULL is a no-op. */
void lang_rt_free(void *ptr);

/* Resize an allocation, preserving min(old_size, size) bytes.
 * ptr == NULL behaves as lang_rt_alloc(size).
 * size == 0 frees ptr and returns NULL.
 * On failure returns NULL and leaves the original allocation untouched. */
void *lang_rt_realloc(void *ptr, uint64_t size);

/* Freestanding memory helpers used by generated code and librt itself. */
void *lang_rt_memcpy(void *dst, const void *src, uint64_t n);
void *lang_rt_memset(void *dst, int byte, uint64_t n);

/* Fill a LangRtHeapStats snapshot (ABI v6).  Requires out != NULL and
 * size >= LANG_RT_HEAP_STATS_BYTES; returns 0 or -EINVAL. */
int64_t lang_rt_heap_stats(LangRtHeapStats *out, uint64_t size);

/* Cumulative capacity bytes of successful allocations (including realloc
 * growth), as a lock-free 64-bit snapshot.  Used for deterministic
 * allocation-byte benchmark accounting. */
uint64_t lang_rt_heap_alloc_bytes(void);

/* ---------------------------------------------------------------------- */
/* Output (raw fd writes, no buffering)                                   */
/* ---------------------------------------------------------------------- */

/* Write all len bytes to fd, retrying partial writes and EINTR.
 * Returns bytes written (>= 0), or a negative errno if nothing was written. */
int64_t lang_rt_write(int fd, const void *buf, uint64_t len);

void lang_rt_print_str(LangStr s);
void lang_rt_print_i32(int32_t v);
void lang_rt_print_i64(int64_t v);
void lang_rt_print_u32(uint32_t v);
void lang_rt_print_u64(uint64_t v);
void lang_rt_print_bool(bool v);
void lang_rt_print_nl(void);

void lang_rt_eprint_str(LangStr s);
void lang_rt_eprint_nl(void);

/* ---------------------------------------------------------------------- */
/* Traps and checked arithmetic helpers                                   */
/* ---------------------------------------------------------------------- */

/* Print "lang: runtime error [code]: msg\n" (then active frames, innermost
 * first) to stderr and exit(101). code must be a registered R#### string. */
void lang_rt_trap(const char *code, const char *msg) LANG_RT_NORETURN;

/* Print "lang: runtime error: msg\n" to stderr and exit(1). Used for
 * non-trap fatal conditions (e.g. OOM inside string concat). */
void lang_rt_fatal(const char *msg) LANG_RT_NORETURN;

/* If v is false, lang_rt_fatal("assertion failed"). */
void lang_rt_assert(bool v);

/* Direct registered trap stubs: R0001 bounds, R0002 overflow, R0003 div0. */
void lang_rt_trap_bounds(void) LANG_RT_NORETURN;
void lang_rt_trap_overflow(void) LANG_RT_NORETURN;
void lang_rt_trap_divzero(void) LANG_RT_NORETURN;

/* Bounds check: if index >= len, trap R0001. */
void lang_rt_bounds(uint64_t index, uint64_t len);

/* Checked signed arithmetic: trap R0002 on overflow/underflow. */
int32_t lang_rt_add_i32(int32_t a, int32_t b);
int32_t lang_rt_sub_i32(int32_t a, int32_t b);
int32_t lang_rt_mul_i32(int32_t a, int32_t b);
int32_t lang_rt_neg_i32(int32_t a);
int64_t lang_rt_add_i64(int64_t a, int64_t b);
int64_t lang_rt_sub_i64(int64_t a, int64_t b);
int64_t lang_rt_mul_i64(int64_t a, int64_t b);
int64_t lang_rt_neg_i64(int64_t a);

/* Checked division/remainder: trap R0003 on zero divisor, R0002 on
 * signed MIN / -1 (and MIN % -1). */
int32_t lang_rt_div_i32(int32_t a, int32_t b);
int32_t lang_rt_mod_i32(int32_t a, int32_t b);
int64_t lang_rt_div_i64(int64_t a, int64_t b);
int64_t lang_rt_mod_i64(int64_t a, int64_t b);
uint32_t lang_rt_div_u32(uint32_t a, uint32_t b);
uint32_t lang_rt_mod_u32(uint32_t a, uint32_t b);
uint64_t lang_rt_div_u64(uint64_t a, uint64_t b);
uint64_t lang_rt_mod_u64(uint64_t a, uint64_t b);

/* ---------------------------------------------------------------------- */
/* Strings                                                                */
/* ---------------------------------------------------------------------- */

uint64_t lang_rt_str_len(LangStr s);

/* Allocate and return a + b. On length overflow or OOM calls lang_rt_fatal
 * (exit 1). The returned data pointer is caller-owned (lang_rt_free or
 * lang_rt_str_free). */
LangStr lang_rt_str_concat(LangStr a, LangStr b);

/* Byte-wise equality (1 equal, 0 not) and lexicographic unsigned-byte
 * ordering (-1/0/1, length tie-break), matching the inline backend helpers. */
int64_t lang_rt_str_eq(LangStr a, LangStr b);
int64_t lang_rt_str_cmp(LangStr a, LangStr b);

/* Explicitly reclaim a heap-owned string buffer (ABI v6).  Validates that
 * s.data is the exact start of a live heap allocation (e.g. returned by
 * lang_rt_str_concat) before freeing it; static/rodata strings, interior
 * pointers, and double frees return -EINVAL without modifying the heap.
 * Returns 0 on success. */
int64_t lang_rt_str_free(LangStr s);

/* ---------------------------------------------------------------------- */
/* Frame / backtrace hook (fixed shadow stack, thread-local)              */
/* ---------------------------------------------------------------------- */

/* Push/pop a static LangRtFrame descriptor. push(NULL) is a no-op; pushes
 * beyond LANG_RT_MAX_FRAMES are dropped. reset clears the stack. */
void lang_rt_frame_push(const LangRtFrame *frame);
void lang_rt_frame_pop(void);
void lang_rt_frame_reset(void);

/* Write active shadow frames innermost-first to fd as:
 *   "  at [module::]func (file:line:column)\n"
 * When no shadow frames are active, falls back to a bounded frame-pointer
 * chain walk (x86-64 rbp / AArch64 x29, max 64 frames) printing raw return
 * addresses as "  at 0x<16 lowercase hex digits>\n".  Used by lang_rt_trap
 * on fd 2 only when shadow frames are active; also callable directly for
 * diagnostics. */
void lang_rt_backtrace_print(int fd);

/* ---------------------------------------------------------------------- */
/* Atomics (8/16/32/64-bit, x86-64; explicit ordering validation)         */
/* ---------------------------------------------------------------------- */

/* load returns the loaded value. store returns 0. cas/swap/fetch_* return
 * the previously observed value (cas: compare result to expected; success
 * is when the returned value equals the expected value truncated to the
 * operation width).  Narrow (i8/i16/i32) results are zero-extended from the
 * operand width; store/CAS/RMW operands are truncated to the width.
 * Invalid orderings return -EINVAL without accessing memory. */
int64_t lang_rt_atomic_load_i8(const void *ptr, uint32_t ordering);
int64_t lang_rt_atomic_load_i16(const void *ptr, uint32_t ordering);
int64_t lang_rt_atomic_load_i32(const void *ptr, uint32_t ordering);
int64_t lang_rt_atomic_load_i64(const void *ptr, uint32_t ordering);
int64_t lang_rt_atomic_store_i8(void *ptr, int64_t value, uint32_t ordering);
int64_t lang_rt_atomic_store_i16(void *ptr, int64_t value, uint32_t ordering);
int64_t lang_rt_atomic_store_i32(void *ptr, int64_t value, uint32_t ordering);
int64_t lang_rt_atomic_store_i64(void *ptr, int64_t value, uint32_t ordering);
int64_t lang_rt_atomic_cas_i8(void *ptr, int64_t expected, int64_t desired,
                              uint32_t ordering);
int64_t lang_rt_atomic_cas_i16(void *ptr, int64_t expected, int64_t desired,
                               uint32_t ordering);
int64_t lang_rt_atomic_cas_i32(void *ptr, int64_t expected, int64_t desired,
                               uint32_t ordering);
int64_t lang_rt_atomic_cas_i64(void *ptr, int64_t expected, int64_t desired,
                               uint32_t ordering);
int64_t lang_rt_atomic_fetch_add_i8(void *ptr, int64_t delta,
                                    uint32_t ordering);
int64_t lang_rt_atomic_fetch_add_i16(void *ptr, int64_t delta,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_add_i32(void *ptr, int64_t delta,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_add_i64(void *ptr, int64_t delta,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_sub_i8(void *ptr, int64_t delta,
                                    uint32_t ordering);
int64_t lang_rt_atomic_fetch_sub_i16(void *ptr, int64_t delta,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_sub_i32(void *ptr, int64_t delta,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_sub_i64(void *ptr, int64_t delta,
                                     uint32_t ordering);
int64_t lang_rt_atomic_swap_i8(void *ptr, int64_t value, uint32_t ordering);
int64_t lang_rt_atomic_swap_i16(void *ptr, int64_t value, uint32_t ordering);
int64_t lang_rt_atomic_swap_i32(void *ptr, int64_t value, uint32_t ordering);
int64_t lang_rt_atomic_swap_i64(void *ptr, int64_t value, uint32_t ordering);
int64_t lang_rt_atomic_fetch_and_i8(void *ptr, int64_t value,
                                    uint32_t ordering);
int64_t lang_rt_atomic_fetch_and_i16(void *ptr, int64_t value,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_and_i32(void *ptr, int64_t value,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_and_i64(void *ptr, int64_t value,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_or_i8(void *ptr, int64_t value,
                                   uint32_t ordering);
int64_t lang_rt_atomic_fetch_or_i16(void *ptr, int64_t value,
                                    uint32_t ordering);
int64_t lang_rt_atomic_fetch_or_i32(void *ptr, int64_t value,
                                    uint32_t ordering);
int64_t lang_rt_atomic_fetch_or_i64(void *ptr, int64_t value,
                                    uint32_t ordering);
int64_t lang_rt_atomic_fetch_xor_i8(void *ptr, int64_t value,
                                    uint32_t ordering);
int64_t lang_rt_atomic_fetch_xor_i16(void *ptr, int64_t value,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_xor_i32(void *ptr, int64_t value,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_xor_i64(void *ptr, int64_t value,
                                     uint32_t ordering);

/* ---------------------------------------------------------------------- */
/* Raw futex(2) wrappers (32-bit futex word at addr)                      */
/* ---------------------------------------------------------------------- */

/* wait: returns 0 on wake, -EAGAIN if *addr != expected, -ETIMEDOUT or
 * -EINTR. timeout_ns < 0 waits indefinitely; otherwise relative timeout. */
int64_t lang_rt_futex_wait(void *addr, int32_t expected, int64_t timeout_ns);

/* wake: returns number of waiters woken or negative errno. */
int64_t lang_rt_futex_wake(void *addr, int32_t count);

/* ---------------------------------------------------------------------- */
/* OS threads (raw Linux clone(2) + futex join)                           */
/* ---------------------------------------------------------------------- */

/* Returns a thread handle (>=0) or negative errno. entry(arg) runs on a
 * new OS thread with its own guarded stack (4 KiB PROT_NONE guard page
 * below 512 KiB usable), TLS and frame stack. */
int64_t lang_rt_thread_spawn(void (*entry)(void *), void *arg);
/* Waits for thread exit, unlinks the handle and releases its references;
 * the full guard page + stack + TCB mappings are unmapped when the last
 * concurrent reference drops (normally before this call returns).  Safe
 * against concurrent duplicate joins: exactly one join succeeds and later
 * /losing joins return -EINVAL.  Returns 0, -ECANCELED if the joining
 * thread is cancelled while blocked, or -EINVAL/-EDEADLK on
 * invalid/stale/self join. */
int64_t lang_rt_thread_join(int64_t handle);
/* Timed join: waits up to timeout_ns; returns 0, -ETIMEDOUT (handle stays
 * joinable), -ECANCELED if the joining thread is cancelled while blocked,
 * -EINVAL/-EDEADLK as above. */
int64_t lang_rt_thread_join_timeout(int64_t handle, int64_t timeout_ns);
/* Requests cooperative cancellation of the thread; sets its cancellation
 * flag (observed by blocking waits and thread_cancelled()) and returns 0,
 * or -EINVAL for an invalid/stale handle.  Blocking waits already in
 * progress are woken immediately via a targeted futex wake handshake and
 * SIGUSR1 EINTR, and return -ECANCELED (no polling timeout). */
int64_t lang_rt_thread_cancel(int64_t handle);
/* Polls the current thread's cancellation flag: 1 if requested else 0. */
int64_t lang_rt_thread_cancelled(void);
/* sched_yield(2); returns 0. */
int64_t lang_rt_thread_yield(void);

/* ---------------------------------------------------------------------- */
/* Mutexes (futex-backed handle-based locks)                              */
/* ---------------------------------------------------------------------- */

/* create returns a mutex handle >=0 or negative errno.
 * lock/trylock/unlock/destroy return 0 or negative errno
 * (trylock returns -EBUSY if already locked; destroy requires unlocked).
 * Destroy atomically claims the mutex as destroyed before unlinking it:
 * concurrent destroy loses with -EINVAL, concurrent lock/trylock/unlock
 * either complete before destruction or return -EINVAL. */
int64_t lang_rt_mutex_create(void);
/* Typed payload creation: allocates an embedded payload of payload_size
 * bytes (1..LANG_RT_LOCK_PAYLOAD_MAX; -EINVAL otherwise) copied from init,
 * or zero-filled when init is NULL.  get/set acquire the mutex internally,
 * require the same size as creation, and return 0 or a negative errno
 * (-EINVAL bad handle/pointer/size, or the lock error). */
int64_t lang_rt_mutex_create_typed(uint64_t payload_size, const void *init);
int64_t lang_rt_mutex_get(int64_t mutex, void *out, uint64_t size);
int64_t lang_rt_mutex_set(int64_t mutex, const void *value, uint64_t size);
int64_t lang_rt_mutex_lock(int64_t mutex);
/* Timed lock: returns 0 on acquisition, -ETIMEDOUT on expiry (mutex not
 * acquired), -ECANCELED if cancelled while blocked, -EINVAL on bad handle. */
int64_t lang_rt_mutex_lock_timeout(int64_t mutex, int64_t timeout_ns);
int64_t lang_rt_mutex_trylock(int64_t mutex);
int64_t lang_rt_mutex_unlock(int64_t mutex);
int64_t lang_rt_mutex_destroy(int64_t mutex);
/* Guard payload access: copy the embedded payload while the caller already
 * holds the lock through a live linear MutexGuard/RwLockGuard. Validate the
 * handle, payload size and buffer pointer; do not acquire or release the
 * lock. Return 0 or -EINVAL. */
int64_t lang_rt_mutex_guard_get(int64_t mutex, void *out, uint64_t size);
int64_t lang_rt_mutex_guard_set(int64_t mutex, const void *value,
                                uint64_t size);

/* ---------------------------------------------------------------------- */
/* Bounded channels (FIFO, heap-owned messages, futex wait/wake)          */
/* ---------------------------------------------------------------------- */

/* capacity is the maximum number of queued messages (0..2^31-1).
 * capacity 0 creates an unbuffered rendezvous channel: blocking send waits
 * until a receiver consumes the value (sender/receiver handoff), try_send
 * succeeds only if a receiver is ready, and timed/cancelled/closed sends
 * retract atomically so no message remains queued.
 * create() is untyped: send/recv carry arbitrary size and recv size must
 * equal the queued message size (otherwise -EINVAL and the message stays
 * queued).  create_typed(capacity, elem_size) creates a channel with a
 * fixed element size (1..2^31-1): every send/try_send/recv/try_recv must
 * pass exactly elem_size (otherwise -EINVAL before queueing/blocking).
 * elem_size() returns 0 for untyped channels, the fixed size for typed
 * channels, or -EINVAL for invalid handles.
 * Blocking send waits when full and blocking recv waits when empty;
 * try_send/try_recv never block and return -EAGAIN when full/empty-open
 * (closed semantics match blocking ops). */
int64_t lang_rt_chan_create(uint64_t capacity);
int64_t lang_rt_chan_create_typed(uint64_t capacity, uint64_t elem_size);
int64_t lang_rt_chan_elem_size(int64_t chan);
int64_t lang_rt_chan_send(int64_t chan, const void *value, uint64_t size);
int64_t lang_rt_chan_recv(int64_t chan, void *out, uint64_t size);
/* Timed send/recv: block at most timeout_ns; return 0, -ETIMEDOUT when
 * full/empty-and-open (nothing enqueued/dequeued), -ECANCELED if cancelled
 * while blocked, or the usual closed/size/pointer errors. */
int64_t lang_rt_chan_send_timeout(int64_t chan, const void *value,
                                  uint64_t size, int64_t timeout_ns);
int64_t lang_rt_chan_recv_timeout(int64_t chan, void *out, uint64_t size,
                                  int64_t timeout_ns);
int64_t lang_rt_chan_try_send(int64_t chan, const void *value, uint64_t size);
int64_t lang_rt_chan_try_recv(int64_t chan, void *out, uint64_t size);
/* close wakes all waiters; idempotent. send on closed = -EPIPE;
 * recv on closed+empty = -ENODATA; buffered messages remain drainable. */
int64_t lang_rt_chan_close(int64_t chan);
/* destroy requires a closed channel, drains undrained messages and
 * unlinks the handle.  Concurrent send/recv/close/destroy calls already
 * holding a reference remain safe; storage is freed after the last
 * operation releases its reference.  Losing duplicate destroys return
 * -EINVAL. */
int64_t lang_rt_chan_destroy(int64_t chan);

/* ---------------------------------------------------------------------- */
/* RwLocks (futex/spinlock-based handle rwlocks, reader/writer exclusion) */
/* ---------------------------------------------------------------------- */

/* create returns a rwlock handle >=0 or negative errno.
 * read_lock/write_lock block until the lock is acquired; read_trylock/
 * write_trylock return 0 on success or -EBUSY if unavailable.  Multiple
 * readers may hold the read side concurrently; a writer requires exclusive
 * access.  A pending writer blocks new readers to reduce starvation (best
 * effort, not a strict fairness guarantee).  Unlock returns 0 or -EINVAL.
 * destroy requires no active readers/writer/waiters: returns 0, -EBUSY if
 * in use, or -EINVAL for invalid/stale/destroyed handles. */
int64_t lang_rt_rwlock_create(void);
/* Typed payload creation/access mirroring the mutex payload surface; get
 * acquires the read lock, set acquires the write lock, both internally. */
int64_t lang_rt_rwlock_create_typed(uint64_t payload_size, const void *init);
int64_t lang_rt_rwlock_get(int64_t rwlock, void *out, uint64_t size);
int64_t lang_rt_rwlock_set(int64_t rwlock, const void *value, uint64_t size);
int64_t lang_rt_rwlock_read_lock(int64_t rwlock);
int64_t lang_rt_rwlock_read_lock_timeout(int64_t rwlock, int64_t timeout_ns);
int64_t lang_rt_rwlock_read_trylock(int64_t rwlock);
int64_t lang_rt_rwlock_read_unlock(int64_t rwlock);
int64_t lang_rt_rwlock_write_lock(int64_t rwlock);
int64_t lang_rt_rwlock_write_lock_timeout(int64_t rwlock, int64_t timeout_ns);
int64_t lang_rt_rwlock_write_trylock(int64_t rwlock);
int64_t lang_rt_rwlock_write_unlock(int64_t rwlock);
int64_t lang_rt_rwlock_destroy(int64_t rwlock);
int64_t lang_rt_rwlock_guard_get(int64_t rwlock, void *out, uint64_t size);
int64_t lang_rt_rwlock_guard_set(int64_t rwlock, const void *value,
                                 uint64_t size);

/* ---------------------------------------------------------------------- */
/* Condvars (futex epoch waits; used with a mutex handle)                 */
/* ---------------------------------------------------------------------- */

/* cond_wait(cond, mutex) atomically snapshots the condvar sequence,
 * releases mutex (must be held by caller), waits for signal/broadcast, and
 * re-acquires mutex before returning.  May spuriously wake: callers must
 * re-check their predicate in a loop.  signal wakes one waiter, broadcast
 * wakes all.  destroy requires no waiters (returns -EBUSY otherwise). */
int64_t lang_rt_cond_create(void);
int64_t lang_rt_cond_wait(int64_t cond, int64_t mutex);
/* Timed wait: on timeout/cancel re-acquires the mutex before returning
 * -ETIMEDOUT/-ECANCELED (mutex held on return). */
int64_t lang_rt_cond_wait_timeout(int64_t cond, int64_t mutex,
                                  int64_t timeout_ns);
int64_t lang_rt_cond_signal(int64_t cond);
int64_t lang_rt_cond_broadcast(int64_t cond);
int64_t lang_rt_cond_destroy(int64_t cond);

/* ---------------------------------------------------------------------- */
/* Once (one-time initialization, blocking concurrent callers)            */
/* ---------------------------------------------------------------------- */

/* once_call runs init(arg) exactly once across all callers of the handle;
 * concurrent callers block until init returns (or the once is destroyed).
 * init == NULL returns -EINVAL without running.  destroy returns -EBUSY
 * while init is running, otherwise unlinks the handle; calls racing a
 * successful destroy return -EINVAL. */
int64_t lang_rt_once_create(void);
int64_t lang_rt_once_call(int64_t once, void (*init)(void *), void *arg);
int64_t lang_rt_once_destroy(int64_t once);

/* ---------------------------------------------------------------------- */
/* Tasks (ABI v5: bounded M:N worker pool + cooperative cancellation)     */
/* ---------------------------------------------------------------------- */

/* ABI v5 scheduler model: tasks are submitted to an N-worker OS-thread
 * pool (N = 4 by default, 1..64 via task_scheduler_init) and multiplexed
 * over those workers (M tasks on N workers).  Immediate submissions are
 * appended round-robin to per-worker FIFO local queues; a worker pops its
 * own FIFO first and then steals from peers' queues before scanning
 * delayed/timer work, and workers park on a futex when idle.  Each
 * executing task runs on a guarded stack acquired from a bounded reuse
 * pool (512 KiB usable + 4 KiB PROT_NONE guard) and restores the worker
 * stack on return; task TCBs are also pooled/reused.  Tasks are whole-run
 * entry functions (no stackful suspension), so blocking inside more tasks
 * than there are workers can still deadlock, just as with a bounded
 * blocking thread pool; size the pool for the number of concurrently
 * blocked tasks.  Delayed tasks and timer callbacks are driven by the
 * same worker pool. */

/* Returns a task handle (>=0) or negative errno. */
int64_t lang_rt_task_spawn(void (*entry)(void *), void *arg);
/* Delayed spawn: like task_spawn but the task becomes runnable after
 * delay_ns (>=0) monotonic nanoseconds.  Returns a task handle usable
 * immediately with join/cancel; delay_ns < 0 returns -EINVAL. */
int64_t lang_rt_task_spawn_delayed(void (*entry)(void *), void *arg,
                                   int64_t delay_ns);
/* join returns 0, or -ECANCELED if cancellation was requested and observed
 * when the task's entry returned, or -EINVAL on invalid/stale handle.
 * Double join is safe (one winner, others -EINVAL); cancel racing join is
 * reference-safe (cancel returns 0 before unlink, -EINVAL after).  A blocked
 * join whose joining thread/task is cancelled returns -ECANCELED and leaves
 * the target handle live/joinable. */
int64_t lang_rt_task_join(int64_t handle);
/* Timed join: returns 0, -ECANCELED (task cancelled), -ETIMEDOUT (task not
 * finished; handle stays joinable), or -EINVAL. */
int64_t lang_rt_task_join_timeout(int64_t handle, int64_t timeout_ns);
/* Requests cooperative cancellation of the task; wakes blocked waits
 * (targeted futex wake plus bounded poll safety slice) with -ECANCELED.
 * Returns 0, or -EINVAL for an
 * invalid/stale handle. */
int64_t lang_rt_task_cancel(int64_t handle);
/* sched_yield(2); returns 0. */
int64_t lang_rt_task_yield(void);
/* Polls the current task's cancellation flag: 1 if requested else 0. */
int64_t lang_rt_task_cancelled(void);

/* ---- Task scheduler control/lifecycle (ABI v5) ----------------------- */

/* Initialize the worker pool with exactly worker_count OS worker threads
 * (0 selects LANG_RT_TASK_DEFAULT_WORKERS; valid range 1..64).  Returns 0,
 * -EINVAL for an out-of-range count, -EBUSY if the scheduler is already
 * running or shutting down, or -ENOMEM on worker creation failure.
 * Calling task_spawn/timer_arm without init lazily starts the default
 * pool. */
int64_t lang_rt_task_scheduler_init(int64_t worker_count);

/* Gracefully shut down the worker pool: stop accepting new tasks/timer
 * arms (-EBUSY during drain), wait until queued, delayed, and running
 * tasks finish (bounded by timeout_ns; <0 waits forever, 0 succeeds only
 * if already idle), then stop and join all worker threads, unmap their
 * stacks/TCBs, and drain the task-stack/task-TCB reuse pools.  Returns 0,
 * -ETIMEDOUT (pool left running and joinable/cancellable if tasks did not
 * finish in time), -EDEADLK if called from a scheduler worker/task,
 * -EBUSY if another shutdown is in progress.  Finished unjoined task
 * handles and armed timer handles remain live; armed timers fire after
 * the next start.  Idempotent (returns 0) when not started. */
int64_t lang_rt_task_scheduler_shutdown(int64_t timeout_ns);

/* Returns the configured worker count (default when never configured). */
int64_t lang_rt_task_scheduler_workers(void);

/* Fill a LangRtTaskStats snapshot.  Requires size >=
 * LANG_RT_TASK_STATS_BYTES; returns 0 or -EINVAL on NULL/short buffer.
 * Safe to call while running or stopped. */
int64_t lang_rt_task_scheduler_stats(LangRtTaskStats *out, uint64_t size);

/* ---- Timer handles (ABI v5, dispatched by the worker pool) ----------- */

/* create returns a timer handle >=0 or negative errno (-EINVAL for a NULL
 * callback, -ENOMEM/-EAGAIN on allocation/table failure).  The callback
 * runs once per arm on a detached helper thread (never while holding an
 * internal scheduler lock); timer callbacks are not cancellation points,
 * and may submit tasks or arm other timers.  create_owned additionally
 * records destroy_arg(arg), invoked exactly once when the handle is
 * destroyed (explicitly or by timer_close); it enables automatic
 * reclamation of language timer argument boxes. */
int64_t lang_rt_timer_create(void (*callback)(void *), void *arg);
int64_t lang_rt_timer_create_owned(void (*callback)(void *), void *arg,
                                   void (*destroy_arg)(void *));

/* Arm/re-arm a relative monotonic one-shot timer for delay_ns >= 0
 * nanoseconds; re-arming an armed timer replaces its deadline.  Returns 0,
 * -EINVAL for bad/stale/destroyed handles or negative delay, -EBUSY while
 * the callback is running, or -EBUSY if the scheduler is shutting down. */
int64_t lang_rt_timer_arm(int64_t timer, int64_t delay_ns);

/* Disarm a pending timer (idempotent for an idle timer).  Returns 0,
 * -EINVAL for bad/stale handles, or -EBUSY if the callback is currently
 * running (running callbacks cannot be forcibly stopped). */
int64_t lang_rt_timer_cancel(int64_t timer);

/* Destroy an idle timer and unlink its handle.  Returns 0, -EBUSY while
 * armed or running, or -EINVAL for bad/stale/duplicate handles.  Any
 * recorded destroy_arg is invoked once after unlinking. */
int64_t lang_rt_timer_destroy(int64_t timer);

/* Wait until a timer is idle (armed timers wait for their callback to run
 * and finish).  join_timeout bounds the wait by timeout_ns (<0 waits
 * indefinitely, 0 checks immediately) and returns -ETIMEDOUT on expiry,
 * leaving the timer in its current state.  Returns 0, -EINVAL for
 * bad/stale/destroyed handles, or -ECANCELED when cancelled. */
int64_t lang_rt_timer_join(int64_t timer);
int64_t lang_rt_timer_join_timeout(int64_t timer, int64_t timeout_ns);

/* Structured scope cleanup: wait for an armed/running timer to become idle
 * (callback completion), then destroy it, unlink its handle, and invoke
 * its owned-arg destructor.  Returns 0, -EINVAL for stale/destroyed
 * handles, or another negative errno.  Explicit cancel/destroy remain
 * valid before close; a later close reports -EINVAL without side effects. */
int64_t lang_rt_timer_close(int64_t timer);

#ifdef __cplusplus
}
#endif

#endif /* LANG_RUNTIME_LIBRT_H */
