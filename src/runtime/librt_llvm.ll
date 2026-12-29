; librt_llvm.ll — LLVM IR declaration module for the Lang runtime ABI v2
; (x86-64 Linux, System V AMD64).  Declarations only: link generated IR with
; the freestanding object built from src/runtime/librt_x64.S.  Keep in sync
; with src/runtime/librt.h (tests/runtime/test_librt.py checks the symbol
; set and validates this file with llvm-as when available).
;
; Calling convention follows the C ABI in librt.h:
;   LangStr { ptr, i64 } is passed/returned by value (rdi/rsi, rdx/rcx;
;   return rax/rdx).  bool maps to zero-extended i1 in the low byte.
;   Trap/fatal calls are noreturn.  ABI v2 provides real atomics, futex
;   wait/wake, clone-backed OS threads (guarded stacks), futex mutexes,
;   bounded channels, and tasks.  Concurrency handles are opaque non-negative
;   i64 tokens (slot index + generation); negative results are negated Linux
;   errno values.  Handle lookups/destroys are internally locked and
;   reference-counted for concurrent safety.

target triple = "x86_64-unknown-linux-gnu"

%LangStr = type { ptr, i64 }
%LangRtFrame = type { ptr, ptr, ptr, i32, i32 }

; ABI identity / process control
declare i64 @lang_rt_abi_version()
declare void @lang_rt_exit(i32) noreturn

; Heap (mmap-backed bump + first-fit free list, 16-byte aligned)
declare ptr @lang_rt_alloc(i64)
declare void @lang_rt_free(ptr)
declare ptr @lang_rt_realloc(ptr, i64)
declare ptr @lang_rt_memcpy(ptr, ptr, i64)
declare ptr @lang_rt_memset(ptr, i32, i64)

; Raw output / printing
declare i64 @lang_rt_write(i32, ptr, i64)
declare void @lang_rt_print_str(%LangStr)
declare void @lang_rt_print_i32(i32)
declare void @lang_rt_print_i64(i64)
declare void @lang_rt_print_u32(i32)
declare void @lang_rt_print_u64(i64)
declare void @lang_rt_print_bool(i1 zeroext)
declare void @lang_rt_print_nl()
declare void @lang_rt_eprint_str(%LangStr)
declare void @lang_rt_eprint_nl()

; Traps / fatal / checked arithmetic
declare void @lang_rt_trap(ptr, ptr) noreturn
declare void @lang_rt_fatal(ptr) noreturn
declare void @lang_rt_assert(i1 zeroext)
declare void @lang_rt_trap_bounds() noreturn
declare void @lang_rt_trap_overflow() noreturn
declare void @lang_rt_trap_divzero() noreturn
declare void @lang_rt_bounds(i64, i64)
declare i32 @lang_rt_add_i32(i32, i32)
declare i32 @lang_rt_sub_i32(i32, i32)
declare i32 @lang_rt_mul_i32(i32, i32)
declare i32 @lang_rt_neg_i32(i32)
declare i64 @lang_rt_add_i64(i64, i64)
declare i64 @lang_rt_sub_i64(i64, i64)
declare i64 @lang_rt_mul_i64(i64, i64)
declare i64 @lang_rt_neg_i64(i64)
declare i32 @lang_rt_div_i32(i32, i32)
declare i32 @lang_rt_mod_i32(i32, i32)
declare i64 @lang_rt_div_i64(i64, i64)
declare i64 @lang_rt_mod_i64(i64, i64)
declare i32 @lang_rt_div_u32(i32, i32)
declare i32 @lang_rt_mod_u32(i32, i32)
declare i64 @lang_rt_div_u64(i64, i64)
declare i64 @lang_rt_mod_u64(i64, i64)

; Strings
declare i64 @lang_rt_str_len(%LangStr)
declare %LangStr @lang_rt_str_concat(%LangStr, %LangStr)

; Frame / backtrace hook
declare void @lang_rt_frame_push(ptr)
declare void @lang_rt_frame_pop()
declare void @lang_rt_frame_reset()
declare void @lang_rt_backtrace_print(i32)

; Atomics (64-bit; ordering 0=Relaxed 1=Acquire 2=Release 3=AcqRel 4=SeqCst)
declare i64 @lang_rt_atomic_load_i64(ptr, i32)
declare i64 @lang_rt_atomic_store_i64(ptr, i64, i32)
declare i64 @lang_rt_atomic_cas_i64(ptr, i64, i64, i32)
declare i64 @lang_rt_atomic_fetch_add_i64(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_sub_i64(ptr, i64, i32)
declare i64 @lang_rt_atomic_swap_i64(ptr, i64, i32)

; Raw futex wait/wake on a 32-bit word at addr
declare i64 @lang_rt_futex_wait(ptr, i32, i64)
declare i64 @lang_rt_futex_wake(ptr, i32)

; OS threads
declare i64 @lang_rt_thread_spawn(ptr, ptr)
declare i64 @lang_rt_thread_join(i64)
declare i64 @lang_rt_thread_yield()

; Mutexes
declare i64 @lang_rt_mutex_create()
declare i64 @lang_rt_mutex_lock(i64)
declare i64 @lang_rt_mutex_trylock(i64)
declare i64 @lang_rt_mutex_unlock(i64)
declare i64 @lang_rt_mutex_destroy(i64)

; Bounded channels
declare i64 @lang_rt_chan_create(i64)
declare i64 @lang_rt_chan_send(i64, ptr, i64)
declare i64 @lang_rt_chan_recv(i64, ptr, i64)
declare i64 @lang_rt_chan_close(i64)
declare i64 @lang_rt_chan_destroy(i64)

; Tasks
declare i64 @lang_rt_task_spawn(ptr, ptr)
declare i64 @lang_rt_task_join(i64)
declare i64 @lang_rt_task_cancel(i64)
declare i64 @lang_rt_task_yield()
declare i64 @lang_rt_task_cancelled()
