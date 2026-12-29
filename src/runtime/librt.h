/* librt.h — Lang shared runtime ABI (ABI version 2, x86-64 Linux).
 *
 * This header is the single source of truth for the versioned runtime ABI
 * shared by the direct x86-64 backend and the LLVM backend.  The freestanding
 * implementation is src/runtime/librt_x64.S; it uses only raw Linux syscalls
 * and has no libc/CRT or C++ runtime dependency.  src/runtime/librt_llvm.ll
 * mirrors these declarations for LLVM IR callers.
 *
 * Conventions:
 *   - System V AMD64 calling convention (integer args in rdi, rsi, rdx, rcx,
 *     r8, r9; integer result in rax; callee-saved rbx, rbp, r12-r15).
 *   - LangStr is a by-value two-eightbyte struct:
 *       data (offset 0) -> rdi for the first argument,
 *       len  (offset 8) -> rsi,
 *       returned in rax (data), rdx (len).
 *     Two LangStr arguments occupy rdi/rsi and rdx/rcx.
 *   - bool arguments are 0/1 in the low byte (%dil); upper bits are ignored.
 *   - All lengths/sizes are unsigned 64-bit.
 *   - Runtime output uses unbuffered raw write(2) syscalls on fds 1/2.
 *   - A trap writes one line "lang: runtime error [R####]: msg\n" to stderr
 *     (plus active frame lines, if any), then exits with status 101.
 *   - lang_rt_fatal writes "lang: runtime error: msg\n" and exits 1.
 *   - ABI v2 implements the concurrency surface: 64-bit atomics, raw futex
 *     wait/wake, clone(2)-backed OS threads, futex mutexes, bounded
 *     channels, and structured tasks with cooperative cancellation.  The
 *     allocator and frame/backtrace stack are thread-safe / thread-local.
 *     Handles are non-negative opaque 64-bit tokens encoding a 256-entry
 *     slot index plus a per-slot generation counter (so stale handles do
 *     not alias reused slots); negative results are Linux errno values
 *     (e.g. -22 = -EINVAL).
 *   - Handle-table lookups take an internal table lock and acquire a
 *     temporary reference on the object; destroy/join unlink the slot and
 *     drop the table reference, and memory is freed only when the last
 *     reference is released.  Concurrent lookup/destroy/join/cancel and
 *     channel operations are therefore memory-safe; double join/destroy
 *     returns -EINVAL (or -EBUSY for destroy of a live mutex).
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

#define LANG_RT_ABI_VERSION 2u
#define LANG_RT_ABI_VERSION_MAJOR 2u
#define LANG_RT_ABI_VERSION_MINOR 0u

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
#define LANG_RT_ECANCELED 125

/* Lang atomic orderings (0..4) accepted by the atomic entry points. */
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

/* ---------------------------------------------------------------------- */
/* ABI identity and process control                                       */
/* ---------------------------------------------------------------------- */

/* Returns LANG_RT_ABI_VERSION; linked programs compare this at startup. */
uint64_t lang_rt_abi_version(void);

/* exit(2) wrapper (never returns). */
void lang_rt_exit(int code) LANG_RT_NORETURN;

/* ---------------------------------------------------------------------- */
/* Heap allocator (mmap-backed bump + first-fit free list, 16B aligned)   */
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
 * (exit 1). The returned data pointer is caller-owned (lang_rt_free). */
LangStr lang_rt_str_concat(LangStr a, LangStr b);

/* ---------------------------------------------------------------------- */
/* Frame / backtrace hook (fixed shadow stack, process-global)            */
/* ---------------------------------------------------------------------- */

/* Push/pop a static LangRtFrame descriptor. push(NULL) is a no-op; pushes
 * beyond LANG_RT_MAX_FRAMES are dropped. reset clears the stack. */
void lang_rt_frame_push(const LangRtFrame *frame);
void lang_rt_frame_pop(void);
void lang_rt_frame_reset(void);

/* Write active frames innermost-first to fd as:
 *   "  at [module::]func (file:line:column)\n"
 * Used by lang_rt_trap on fd 2; also callable directly for diagnostics. */
void lang_rt_backtrace_print(int fd);

/* ---------------------------------------------------------------------- */
/* Atomics (64-bit, x86-64; all orderings 0..4 accepted)                  */
/* ---------------------------------------------------------------------- */

/* load returns the loaded value. store returns 0. cas/swap/fetch_* return
 * the previously observed value (cas: compare result to expected). */
int64_t lang_rt_atomic_load_i64(const void *ptr, uint32_t ordering);
int64_t lang_rt_atomic_store_i64(void *ptr, int64_t value,
                                 uint32_t ordering);
int64_t lang_rt_atomic_cas_i64(void *ptr, int64_t expected, int64_t desired,
                               uint32_t ordering);
int64_t lang_rt_atomic_fetch_add_i64(void *ptr, int64_t delta,
                                     uint32_t ordering);
int64_t lang_rt_atomic_fetch_sub_i64(void *ptr, int64_t delta,
                                     uint32_t ordering);
int64_t lang_rt_atomic_swap_i64(void *ptr, int64_t value,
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
 * /losing joins return -EINVAL.  Returns 0, or -EINVAL/-EDEADLK on
 * invalid/stale/self join. */
int64_t lang_rt_thread_join(int64_t handle);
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
int64_t lang_rt_mutex_lock(int64_t mutex);
int64_t lang_rt_mutex_trylock(int64_t mutex);
int64_t lang_rt_mutex_unlock(int64_t mutex);
int64_t lang_rt_mutex_destroy(int64_t mutex);

/* ---------------------------------------------------------------------- */
/* Bounded channels (FIFO, heap-owned messages, futex wait/wake)          */
/* ---------------------------------------------------------------------- */

/* capacity is the maximum number of queued messages (1..2^31-1).
 * send/recv copy exactly size bytes; recv size must equal the queued
 * message size (otherwise -EINVAL and the message stays queued).
 * Blocking send waits when full; blocking recv waits when empty. */
int64_t lang_rt_chan_create(uint64_t capacity);
int64_t lang_rt_chan_send(int64_t chan, const void *value, uint64_t size);
int64_t lang_rt_chan_recv(int64_t chan, void *out, uint64_t size);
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
/* Tasks (OS thread per task + cooperative cancellation)                  */
/* ---------------------------------------------------------------------- */

/* Returns a task handle (>=0) or negative errno. */
int64_t lang_rt_task_spawn(void (*entry)(void *), void *arg);
/* join returns 0, or -ECANCELED if cancellation was requested and observed
 * when the task's entry returned, or -EINVAL on invalid/stale handle.
 * Double join is safe (one winner, others -EINVAL); cancel racing join is
 * reference-safe (cancel returns 0 before unlink, -EINVAL after). */
int64_t lang_rt_task_join(int64_t handle);
/* Requests cooperative cancellation of the task; returns 0, or -EINVAL for
 * an invalid/stale handle. */
int64_t lang_rt_task_cancel(int64_t handle);
/* sched_yield(2); returns 0. */
int64_t lang_rt_task_yield(void);
/* Polls the current task's cancellation flag: 1 if requested else 0. */
int64_t lang_rt_task_cancelled(void);

#ifdef __cplusplus
}
#endif

#endif /* LANG_RUNTIME_LIBRT_H */
