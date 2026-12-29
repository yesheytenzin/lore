/* librt.h — Lang shared runtime ABI (ABI version 1, x86-64 Linux).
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
 *   - Runtime state is process-global and single-threaded in ABI v1; the
 *     concurrency entry points below are documented -ENOSYS stubs.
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

#define LANG_RT_ABI_VERSION 1u
#define LANG_RT_ABI_VERSION_MAJOR 1u
#define LANG_RT_ABI_VERSION_MINOR 0u

#define LANG_RT_TRAP_EXIT_CODE 101
#define LANG_RT_FATAL_EXIT_CODE 1

#define LANG_RT_MAX_FRAMES 256u /* fixed shadow frame stack depth */

#define LANG_RT_ENOSYS 38 /* Linux ENOSYS */
#define LANG_RT_STUB_RESULT (-(int64_t)LANG_RT_ENOSYS)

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
/* Reserved concurrency ABI placeholders (ABI v1: unimplemented stubs)    */
/* ---------------------------------------------------------------------- */

/* These entry points reserve stable symbol names for checklist items
 * 76-78 (atomics, threads, channels, tasks).  In ABI v1 every stub ignores
 * its arguments and returns LANG_RT_STUB_RESULT (-ENOSYS); codegen MUST NOT
 * emit calls to them until a later ABI revision implements them.  Negative
 * results are errno-style status codes/handles.  Ordering constants map to
 * the five Lang orderings (0=Relaxed, 1=Acquire, 2=Release, 3=AcqRel,
 * 4=SeqCst). */
int64_t lang_rt_atomic_load_i64(const void *ptr, uint32_t ordering);
int64_t lang_rt_atomic_store_i64(void *ptr, int64_t value,
                                 uint32_t ordering);
int64_t lang_rt_atomic_cas_i64(void *ptr, int64_t expected, int64_t desired,
                               uint32_t ordering);
int64_t lang_rt_atomic_fetch_add_i64(void *ptr, int64_t delta,
                                     uint32_t ordering);

/* Returns a thread handle (>=0) or negative errno. */
int64_t lang_rt_thread_spawn(void (*entry)(void *), void *arg);
int64_t lang_rt_thread_join(int64_t handle);
int64_t lang_rt_thread_yield(void);

/* Returns a channel handle (>=0) or negative errno; send/recv/close return
 * 0 on success or negative errno. */
int64_t lang_rt_chan_create(uint64_t capacity);
int64_t lang_rt_chan_send(int64_t chan, const void *value, uint64_t size);
int64_t lang_rt_chan_recv(int64_t chan, void *out, uint64_t size);
int64_t lang_rt_chan_close(int64_t chan);

/* Returns a task handle (>=0) or negative errno; join/cancel return 0 on
 * success or negative errno. */
int64_t lang_rt_task_spawn(void (*entry)(void *), void *arg);
int64_t lang_rt_task_join(int64_t handle);
int64_t lang_rt_task_cancel(int64_t handle);
int64_t lang_rt_task_yield(void);

#ifdef __cplusplus
}
#endif

#endif /* LANG_RUNTIME_LIBRT_H */
