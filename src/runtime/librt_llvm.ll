; librt_llvm.ll — LLVM IR declaration module for the Lang runtime ABI v6
; (x86-64 Linux, System V AMD64).  Declarations only: link generated IR with
; the freestanding object built from src/runtime/librt_x64.S.  Keep in sync
; with src/runtime/librt.h (tests/runtime/test_librt.py checks the symbol
; set and validates this file with llvm-as when available).
;
; Calling convention follows the C ABI in librt.h:
;   LangStr { ptr, i64 } is passed/returned by value (rdi/rsi, rdx/rcx;
;   return rax/rdx).  bool maps to zero-extended i1 in the low byte.
;   Trap/fatal calls are noreturn.  ABI v5 runs tasks on a bounded M:N
;   worker pool with pooled per-task guarded stacks, delayed tasks, timer
;   handles, scheduler init/shutdown/stats, and preserves all v4 symbols.
;   ABI v4 provides 8/16/32/64-bit atomics
;   with ordering validation, futex wait/wake, clone-backed OS threads
;   (guarded stacks), futex mutexes, RwLocks, condvars, once, bounded and
;   typed channels with nonblocking try ops, and tasks, plus CLOCK_MONOTONIC
;   sleep/clock, timed *_timeout waits (returning -ETIMEDOUT), thread
;   cancellation, and cancellation-aware futex waits (returning -ECANCELED).
;   Concurrency handles are opaque non-negative i64 tokens (12-bit base slot
;   index + 31-bit generation + 4 high slot tag bits extending capacity to
;   65536 slots compatibly); negative results are negated Linux errno
;   values.  Handle lookups/destroys are internally locked and
;   reference-counted for concurrent safety.  ABI v5 tasks use per-worker
;   local FIFO queues with work stealing over the bounded worker pool.

target triple = "x86_64-unknown-linux-gnu"

%LangStr = type { ptr, i64 }
%LangRtFrame = type { ptr, ptr, ptr, i32, i32 }

; ABI identity / process control
declare i64 @lang_rt_abi_version()
declare void @lang_rt_exit(i32) noreturn

; Time (CLOCK_MONOTONIC nanoseconds; timed waits use relative ns timeouts,
; < 0 infinite, 0 immediate, > 0 relative; expiry returns -ETIMEDOUT)
declare i64 @lang_rt_monotonic_ns()
declare i64 @lang_rt_sleep_ns(i64)

; Heap (mmap-backed bump + first-fit free list, 16-byte aligned)
declare ptr @lang_rt_alloc(i64)
declare void @lang_rt_free(ptr)
declare ptr @lang_rt_realloc(ptr, i64)
declare i64 @lang_rt_heap_stats(ptr, i64)
declare i64 @lang_rt_heap_alloc_bytes()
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
; OS/process capabilities (pointer-to-descriptor strings)
declare i64 @lang_rt_os_args_count()
declare ptr @lang_rt_os_arg(i64)
declare ptr @lang_rt_os_env(ptr)
declare i64 @lang_rt_os_env_exists(ptr)
declare void @lang_rt_os_exit(i32) noreturn
declare ptr @lang_rt_os_cwd()
declare i64 @lang_rt_os_chdir(ptr)
declare i64 @lang_rt_os_file_exists(ptr)
declare ptr @lang_rt_os_file_read(ptr)
declare i64 @lang_rt_os_file_write(ptr, ptr)
declare i64 @lang_rt_os_file_remove(ptr)
declare i64 @lang_rt_os_file_append(ptr, ptr)
declare i64 @lang_rt_os_file_size(ptr)
declare i64 @lang_rt_os_file_copy(ptr, ptr)
declare i64 @lang_rt_os_mkdir(ptr)
declare i64 @lang_rt_os_rmdir(ptr)
declare i64 @lang_rt_os_rename(ptr, ptr)
declare i64 @lang_rt_os_dir_exists(ptr)
declare i64 @lang_rt_os_spawn(ptr, ptr)
declare i64 @lang_rt_os_wait(i32)
declare i64 @lang_rt_os_wall_time_secs()
declare i64 @lang_rt_os_wall_time_ns()
declare i64 @lang_rt_os_fd_open(ptr, i32)
declare ptr @lang_rt_os_fd_read(i32, i32)
declare i64 @lang_rt_os_fd_write(i32, ptr)
declare i64 @lang_rt_os_fd_seek_set(i32, i64)
declare i64 @lang_rt_os_fd_seek_cur(i32, i64)
declare i64 @lang_rt_os_fd_seek_end(i32, i64)
declare i64 @lang_rt_os_fd_close(i32)
declare ptr @lang_rt_os_fd_stat(i32)
declare ptr @lang_rt_os_stat(ptr)
declare ptr @lang_rt_os_lstat(ptr)
declare i64 @lang_rt_os_fd_truncate(i32, i64)
declare i64 @lang_rt_os_truncate(ptr, i64)
declare i64 @lang_rt_os_chmod(ptr, i32)
declare i64 @lang_rt_os_fchmod(i32, i32)
declare i64 @lang_rt_os_symlink(ptr, ptr)
declare ptr @lang_rt_os_readlink(ptr)
declare i64 @lang_rt_os_pipe()
declare ptr @lang_rt_os_list_dir(ptr)
declare ptr @lang_rt_os_env_raw()
declare i64 @lang_rt_os_spawn_ex(ptr, ptr)
declare i64 @lang_rt_os_net_socket(i32)
declare i64 @lang_rt_os_net_bind(i32, i64)
declare i64 @lang_rt_os_net_listen(i32, i32)
declare i64 @lang_rt_os_net_accept(i32, i32)
declare i64 @lang_rt_os_net_connect(i32, i64)
declare i64 @lang_rt_os_net_send(i32, ptr)
declare ptr @lang_rt_os_net_recv(i32, ptr)
declare i64 @lang_rt_os_net_sendto(i32, ptr)
declare ptr @lang_rt_os_net_recvfrom(i32, ptr)
declare i64 @lang_rt_os_net_close(i32)
declare i64 @lang_rt_os_net_local_port(i32)
declare i64 @lang_rt_os_net_socket6(i32)
declare i64 @lang_rt_os_net_bind6(i32, ptr)
declare i64 @lang_rt_os_net_connect6(i32, ptr)
declare i64 @lang_rt_os_net_sendto6(i32, ptr)
declare ptr @lang_rt_os_net_recvfrom6(i32, ptr)
declare i64 @lang_rt_os_net_unix_socket(i32)
declare i64 @lang_rt_os_net_unix_bind(i32, ptr)
declare i64 @lang_rt_os_net_unix_connect(i32, ptr)
declare i64 @lang_rt_str_eq(%LangStr, %LangStr)
declare i64 @lang_rt_str_cmp(%LangStr, %LangStr)
declare i64 @lang_rt_str_free(%LangStr)

; Frame / backtrace hook
declare void @lang_rt_frame_push(ptr)
declare void @lang_rt_frame_pop()
declare void @lang_rt_frame_reset()
declare void @lang_rt_backtrace_print(i32)

; Atomics (8/16/32/64-bit; ordering 0=Relaxed 1=Acquire 2=Release
; 3=AcqRel 4=SeqCst; loads 0/1/4, stores 0/2/4, RMW 0..4; others
; return -EINVAL)
declare i64 @lang_rt_atomic_load_i8(ptr, i32)
declare i64 @lang_rt_atomic_load_i16(ptr, i32)
declare i64 @lang_rt_atomic_load_i32(ptr, i32)
declare i64 @lang_rt_atomic_load_i64(ptr, i32)
declare i64 @lang_rt_atomic_store_i8(ptr, i64, i32)
declare i64 @lang_rt_atomic_store_i16(ptr, i64, i32)
declare i64 @lang_rt_atomic_store_i32(ptr, i64, i32)
declare i64 @lang_rt_atomic_store_i64(ptr, i64, i32)
declare i64 @lang_rt_atomic_cas_i8(ptr, i64, i64, i32)
declare i64 @lang_rt_atomic_cas_i16(ptr, i64, i64, i32)
declare i64 @lang_rt_atomic_cas_i32(ptr, i64, i64, i32)
declare i64 @lang_rt_atomic_cas_i64(ptr, i64, i64, i32)
declare i64 @lang_rt_atomic_fetch_add_i8(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_add_i16(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_add_i32(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_add_i64(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_sub_i8(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_sub_i16(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_sub_i32(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_sub_i64(ptr, i64, i32)
declare i64 @lang_rt_atomic_swap_i8(ptr, i64, i32)
declare i64 @lang_rt_atomic_swap_i16(ptr, i64, i32)
declare i64 @lang_rt_atomic_swap_i32(ptr, i64, i32)
declare i64 @lang_rt_atomic_swap_i64(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_and_i8(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_and_i16(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_and_i32(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_and_i64(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_or_i8(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_or_i16(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_or_i32(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_or_i64(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_xor_i8(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_xor_i16(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_xor_i32(ptr, i64, i32)
declare i64 @lang_rt_atomic_fetch_xor_i64(ptr, i64, i32)

; Raw futex wait/wake on a 32-bit word at addr
declare i64 @lang_rt_futex_wait(ptr, i32, i64)
declare i64 @lang_rt_futex_wake(ptr, i32)

; OS threads
declare i64 @lang_rt_thread_spawn(ptr, ptr)
declare i64 @lang_rt_thread_join(i64)
declare i64 @lang_rt_thread_join_timeout(i64, i64)
declare i64 @lang_rt_thread_cancel(i64)
declare i64 @lang_rt_thread_cancelled()
declare i64 @lang_rt_thread_yield()

; Mutexes
declare i64 @lang_rt_mutex_create()
declare i64 @lang_rt_mutex_create_typed(i64, ptr)
declare i64 @lang_rt_mutex_get(i64, ptr, i64)
declare i64 @lang_rt_mutex_set(i64, ptr, i64)
declare i64 @lang_rt_mutex_lock(i64)
declare i64 @lang_rt_mutex_lock_timeout(i64, i64)
declare i64 @lang_rt_mutex_trylock(i64)
declare i64 @lang_rt_mutex_unlock(i64)
declare i64 @lang_rt_mutex_destroy(i64)
declare i64 @lang_rt_mutex_guard_get(i64, ptr, i64)
declare i64 @lang_rt_mutex_guard_set(i64, ptr, i64)

; Bounded channels (typed + nonblocking try ops)
declare i64 @lang_rt_chan_create(i64)
declare i64 @lang_rt_chan_create_typed(i64, i64)
declare i64 @lang_rt_chan_elem_size(i64)
declare i64 @lang_rt_chan_send(i64, ptr, i64)
declare i64 @lang_rt_chan_recv(i64, ptr, i64)
declare i64 @lang_rt_chan_send_timeout(i64, ptr, i64, i64)
declare i64 @lang_rt_chan_recv_timeout(i64, ptr, i64, i64)
declare i64 @lang_rt_chan_try_send(i64, ptr, i64)
declare i64 @lang_rt_chan_try_recv(i64, ptr, i64)
declare i64 @lang_rt_chan_close(i64)
declare i64 @lang_rt_chan_destroy(i64)

; RwLocks
declare i64 @lang_rt_rwlock_create()
declare i64 @lang_rt_rwlock_create_typed(i64, ptr)
declare i64 @lang_rt_rwlock_get(i64, ptr, i64)
declare i64 @lang_rt_rwlock_set(i64, ptr, i64)
declare i64 @lang_rt_rwlock_read_lock(i64)
declare i64 @lang_rt_rwlock_read_lock_timeout(i64, i64)
declare i64 @lang_rt_rwlock_read_trylock(i64)
declare i64 @lang_rt_rwlock_read_unlock(i64)
declare i64 @lang_rt_rwlock_write_lock(i64)
declare i64 @lang_rt_rwlock_write_lock_timeout(i64, i64)
declare i64 @lang_rt_rwlock_write_trylock(i64)
declare i64 @lang_rt_rwlock_write_unlock(i64)
declare i64 @lang_rt_rwlock_destroy(i64)
declare i64 @lang_rt_rwlock_guard_get(i64, ptr, i64)
declare i64 @lang_rt_rwlock_guard_set(i64, ptr, i64)

; Condvars
declare i64 @lang_rt_cond_create()
declare i64 @lang_rt_cond_wait(i64, i64)
declare i64 @lang_rt_cond_wait_timeout(i64, i64, i64)
declare i64 @lang_rt_cond_signal(i64)
declare i64 @lang_rt_cond_broadcast(i64)
declare i64 @lang_rt_cond_destroy(i64)

; Once
declare i64 @lang_rt_once_create()
declare i64 @lang_rt_once_call(i64, ptr, ptr)
declare i64 @lang_rt_once_destroy(i64)

; Tasks (ABI v5: bounded M:N worker pool; delayed spawn + scheduler control)
declare i64 @lang_rt_task_spawn(ptr, ptr)
declare i64 @lang_rt_task_spawn_delayed(ptr, ptr, i64)
declare i64 @lang_rt_task_join(i64)
declare i64 @lang_rt_task_join_timeout(i64, i64)
declare i64 @lang_rt_task_cancel(i64)
declare i64 @lang_rt_task_yield()
declare i64 @lang_rt_task_cancelled()
declare i64 @lang_rt_task_scheduler_init(i64)
declare i64 @lang_rt_task_scheduler_shutdown(i64)
declare i64 @lang_rt_task_scheduler_workers()
declare i64 @lang_rt_task_scheduler_stats(ptr, i64)

; Timers (ABI v5, dispatched by the task worker pool)
declare i64 @lang_rt_timer_create(ptr, ptr)
declare i64 @lang_rt_timer_create_owned(ptr, ptr, ptr)
declare i64 @lang_rt_timer_arm(i64, i64)
declare i64 @lang_rt_timer_cancel(i64)
declare i64 @lang_rt_timer_destroy(i64)
declare i64 @lang_rt_timer_join(i64)
declare i64 @lang_rt_timer_join_timeout(i64, i64)
declare i64 @lang_rt_timer_close(i64)
