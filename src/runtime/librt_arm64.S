# librt_arm64.S — Lang freestanding runtime ABI v6 for AArch64 Linux.
#
# GNU as / clang integrated assembler (AArch64), no libc, no CRT, no C
# compiler path.  All OS access is via raw Linux AArch64 syscalls.  ABI
# contract and struct layouts are defined in src/runtime/librt.h and
# docs/librt-abi.md; librt_x64.S is the x86-64 reference implementation.
#
# Assemble:  clang --target=aarch64-linux-gnu -c src/runtime/librt_arm64.S \
#                -o librt_arm64.o
# Link:      ld.lld/zig cc -target aarch64-linux-musl -nostdlib -static ...

.equ LANG_RT_ABI_VERSION, 6
.equ LANG_RT_ENOSYS, 38
.equ LANG_RT_MAX_FRAMES, 256
.equ LANG_RT_TRAP_EXIT_CODE, 101
.equ LANG_RT_FATAL_EXIT_CODE, 1

/* Linux AArch64 syscall numbers. */
.equ SYS_WRITE, 64
.equ SYS_MMAP, 222
.equ SYS_MPROTECT, 226
.equ SYS_MUNMAP, 215
.equ SYS_SCHED_YIELD, 124
.equ SYS_CLONE, 220
.equ SYS_EXIT, 93
.equ SYS_EXIT_GROUP, 94
.equ SYS_CLOCK_GETTIME, 113
.equ SYS_CLOCK_NANOSLEEP, 115
.equ SYS_GETTID, 178
.equ SYS_FUTEX, 98
.equ SYS_RT_SIGACTION, 134
.equ SYS_TGKILL, 131
.equ SYS_GETPID, 172
.equ SYS_MADVISE, 233
.equ SIGUSR1, 10
.equ SA_RESTORER, 0x04000000
.equ SIGSET_BYTES, 8

.equ PROT_NONE, 0
.equ PROT_READ_WRITE, 3
.equ MAP_PRIVATE_ANON, 0x22
.equ HEAP_CHUNK_BYTES, 65536
.equ PAGE_BYTES, 4096
/* Segregated exact-size free lists for blocks <= 4096 bytes (256 classes
 * of 16 bytes); larger blocks use the first-fit overflow free list. */
.equ HEAP_MAX_SMALL, 4096
.equ HEAP_SMALL_CLASSES, 256
.equ HEAP_FLAG_FREE, 1
.equ HEAP_FLAG_CACHED, 2   /* block parked in a per-thread magazine */
.equ HEAP_FLAG_MASK, 15
.equ HEAP_PREV_MASK, -16
/* Per-thread exact-size magazines (blocks <= HEAP_CACHE_MAX, 16-byte
 * classes) keep hot alloc/free off the global heap spinlock.  Blocks stay
 * in their chunk (with HEAP_FLAG_CACHED) so str_free validation and chunk
 * coalescing on thread exit remain correct. */
.equ HEAP_CACHE_MAX, 512
.equ HEAP_CACHE_CLASSES, 32
.equ HEAP_CACHE_MAX_PER, 16
.equ HEAP_CHUNK_RECORDS, 4096
.equ HEAP_STATS_BYTES, 80
/* Freed blocks of at least HEAP_TRIM_MIN bytes return their interior pages
 * (HEAP_TRIM_ALIGN granules, never a block header) to the kernel. */
.equ HEAP_TRIM_MIN, 131072
.equ HEAP_TRIM_ALIGN, 65536
.equ MADV_DONTNEED, 4

/* Linux errno values returned as negative int64 status codes. */
.equ ERR_EINTR, 4
.equ ERR_EAGAIN, 11
.equ ERR_ENOMEM, 12
.equ ERR_EFAULT, 14
.equ ERR_EBUSY, 16
.equ ERR_EINVAL, 22
.equ ERR_EPIPE, 32
.equ ERR_EDEADLK, 35
.equ ERR_ENODATA, 61
.equ ERR_ETIMEDOUT, 110
.equ ERR_ECANCELED, 125
.equ ERR_EOWNERDEAD, 130

/* futex operations */
.equ FUTEX_WAIT, 0
.equ FUTEX_WAKE, 1

/* Monotonic clock + cancellable wait constants.  Cancellation no longer
 * polls on a timer: a targeted SIGUSR1 plus the TCB futex address handshake
 * wakes blocked waits immediately (see .Lcancel_common). */
.equ CLOCK_MONOTONIC, 1
.equ TIMER_ABSTIME, 1

/* Raw Linux clone(2) flags for a shared-VM OS thread with a private TLS. */
.equ CLONE_VM, 0x00000100
.equ CLONE_FS, 0x00000200
.equ CLONE_FILES, 0x00000400
.equ CLONE_SIGHAND, 0x00000800
.equ CLONE_THREAD, 0x00010000
.equ CLONE_SYSVSEM, 0x00040000
.equ CLONE_SETTLS, 0x00080000
.equ CLONE_CHILD_CLEARTID, 0x00200000
.equ CLONE_FLAGS, (CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM | CLONE_SETTLS | CLONE_CHILD_CLEARTID)
/* Detached helper threads (timer callback dispatch) have no handle and
 * unmap their own TCB before exit, so they must not request a kernel
 * clear-on-exit write to child_tid. */
.equ CLONE_FLAGS_DETACHED, (CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM | CLONE_SETTLS)

/* All handle-backed objects begin with a 64-bit atomic reference count. */
.equ OBJ_REF, 0

/* Thread/task control block layout (4 KiB mmap page for threads/workers,
 * pooled heap object for tasks).  tpidr_el0 points at the TCB. */
.equ TCB_REF, 0
.equ TCB_SELF, 8
.equ TCB_ENTRY, 16
.equ TCB_ARG, 24
.equ TCB_STACK_BASE, 32
.equ TCB_STACK_SIZE, 40
.equ TCB_STACK_MAP, 48
.equ TCB_STACK_MAP_SIZE, 56
.equ TCB_STATE, 64
.equ TCB_CANCEL, 68
.equ TCB_TID, 72
.equ TCB_EXIT_CANCEL, 76
.equ TCB_IS_TASK, 80
.equ TCB_IS_WORKER, 84
.equ TCB_FRAME_COUNT, 88
.equ TCB_TASK_CUR, 96
.equ TCB_NEXT, 104
.equ TCB_DEADLINE, 112
.equ TCB_DELAY_NEXT, 120
.equ TCB_JOIN_WAITERS, 128
.equ TCB_BLOCKED, 132       /* u32: worker TCB currently blocked in a wait */
.equ TCB_WAIT_ADDR, 136     /* u64: futex address currently parked on */
.equ TCB_JOIN_TARGET, 144   /* u64: TCB joined without a timeout (graph lock) */
.equ TCB_WAIT_OBJ, 152      /* u64: object waited on without timeout (graph lock) */
.equ TCB_WAIT_KIND, 160     /* u32: WFG_* kind of TCB_WAIT_OBJ (graph lock) */
.equ TCB_HELD, 164          /* u32: locks recorded as owned; owner-only access */
.equ TCB_WAIT_AUX, 168      /* u64: per-edge auxiliary holder pointer
                             * (condvar associated mutex object, graph lock) */
.equ TCB_TASK_STRUCT_BYTES, 176
.equ TCB_FRAMES, 192        /* must not overlap the wait fields above */
.equ TCB_ALLOC_HEAD, 2240   /* per-OS-thread allocator magazine heads:
                             * HEAP_CACHE_CLASSES * 8 bytes (payload ptr) */
.equ TCB_ALLOC_NEXT, 2496   /* per-OS-thread magazine counts:
                             * HEAP_CACHE_CLASSES bytes */
.equ TCB_OS_TID, 2532       /* u32: cached gettid(2) of this OS thread */
.equ TCB_PAGE_BYTES, 4096
.equ THREAD_STACK_BYTES, 524288
.equ THREAD_STACK_TOTAL, (THREAD_STACK_BYTES + PAGE_BYTES)

/* ABI v5 bounded M:N task scheduler constants. */
.equ TASK_DEFAULT_WORKERS, 4
.equ TASK_MAX_WORKERS, 64
.equ TASK_STACK_POOL_MAX, 64
.equ TASK_TCB_POOL_MAX, 256
.equ TASK_STATS_BYTES, 96
.equ TASK_LQ_QWORDS, (3 * TASK_MAX_WORKERS)

/* Timer object layout (allocated with lang_rt_alloc). */
.equ TIMER_REF, 0
.equ TIMER_STATE, 8
.equ TIMER_NEXT, 16
.equ TIMER_DEADLINE, 24
.equ TIMER_CB, 32
.equ TIMER_ARG, 40
.equ TIMER_DTOR, 48         /* optional owned-arg destructor */
.equ TIMER_STRUCT_BYTES, 56
.equ TIMER_IDLE, 0
.equ TIMER_ARMED, 1
.equ TIMER_RUNNING, 2
.equ TIMER_DESTROYED, 3

/* Handle tables: 65536 entries x {ptr, generation}.  Low 12 slot bits
 * keep the ABI v4/v5 encoding; upper 4 slot bits live in bits 43..46
 * above the 31-bit generation so base slots 0..4095 encode identically. */
.equ INIT_HANDLES, 65536
.equ MAX_HANDLES, 1048576
.equ HANDLE_ENTRY_BYTES, 16
.equ HANDLE_DESC_BYTES, 32
.equ HANDLE_DESC_ENTRIES, 0
.equ HANDLE_DESC_CAP, 8
.equ HANDLE_DESC_LOCK, 16
.equ HANDLE_DESC_HINT, 24
.equ HANDLE_SLOT_BITS, 12
.equ HANDLE_BASE_SLOTS, (1 << HANDLE_SLOT_BITS)
.equ HANDLE_SLOT_MASK, (HANDLE_BASE_SLOTS - 1)
.equ HANDLE_EXT_SHIFT, 43
.equ HANDLE_EXT2_SHIFT, 47
.equ HANDLE_EXT_MASK, 15

/* Bounded channel layout (allocated with lang_rt_alloc).  Lock-free Vyukov
 * bounded MPMC ring of 32-byte {ptr,len,seq} slots; HEAD/TAIL monotonic
 * claim counters; CHAN_ACTIVE synchronizes close with in-flight senders. */
.equ CHAN_REF, 0
.equ CHAN_STATE, 12
.equ CHAN_EPOCH, 16
.equ CHAN_ACTIVE, 20
.equ CHAN_COUNT, 24
.equ CHAN_HEAD, 32
.equ CHAN_TAIL, 40
.equ CHAN_CAP, 48
.equ CHAN_SLOTS, 56
.equ CHAN_ELEM_SIZE, 64
.equ CHAN_WAITERS, 72
.equ CHAN_RING_CAP, 80       /* internal ring capacity max(cap,1) */
.equ CHAN_RECV_WAITERS, 88   /* parked receivers (rendezvous try_send) */
.equ CHAN_SEND_WAIT_TCB, 96 /* u64 parked sender TCB (graph lock) */
.equ CHAN_RECV_WAIT_TCB, 104 /* u64 parked receiver TCB (graph lock) */
.equ CHAN_STRUCT_BYTES, 112
.equ CHAN_SLOT_BYTES, 32
.equ CHAN_SLOT_PTR, 0
.equ CHAN_SLOT_LEN, 8
.equ CHAN_SLOT_SEQ, 16
.equ CHAN_SLOT_INLINE, 24  /* <=8-byte payloads stored inline (ptr = 0) */

/* Mutex layout (allocated with lang_rt_alloc). */
.equ MUTEX_REF, 0
.equ MUTEX_WORD, 8
.equ MUTEX_OWNER, 16        /* u32: tid of the owning thread (0 = none) */
.equ MUTEX_OWNER_TCB, 24    /* u64: owning thread TCB (0 = none); wait graph */
.equ MUTEX_PAYLOAD_SIZE, 32 /* u32: embedded payload byte size (0 = none) */
.equ MUTEX_PAYLOAD_OFF, 64  /* embedded payload bytes begin here */
.equ MUTEX_STRUCT_BYTES, 64
.equ MUTEX_WAITER, 2
.equ MUTEX_DESTROYED, 0x80000000
.equ LOCK_PAYLOAD_MAX, 256  /* max embedded lock payload bytes */

/* RwLock layout (allocated with lang_rt_alloc; spinlock + futex epoch). */
.equ RW_REF, 0
.equ RW_LOCK, 8
.equ RW_STATE, 12
.equ RW_READERS, 16
.equ RW_WRITER, 20
.equ RW_WAITERS, 24
.equ RW_EPOCH, 28
.equ RW_OWNER, 32           /* u64 TCB of the active writer (0 = none) */
.equ RW_READER, 40          /* u64 TCB of one tracked active reader (0 = none) */
.equ RW_POISON, 48          /* u32: writer exited while holding the lock */
.equ RW_RWAIT, 52           /* u32 waiting readers */
.equ RW_TURN, 56            /* u32 waiting readers admitted before writers */
.equ RW_PAYLOAD_SIZE, 60    /* u32: embedded payload byte size (0 = none) */
.equ RW_PAYLOAD_OFF, 64     /* embedded payload bytes begin here */
.equ RW_STRUCT_BYTES, 64
.equ RW_DESTROYED, 1

/* Wait-for graph edge kinds (TCB_WAIT_KIND). */
.equ WFG_MUTEX, 1
.equ WFG_RW_READ, 2
.equ WFG_RW_WRITE, 3
.equ WFG_ONCE, 4
.equ WFG_COND, 5
.equ WFG_CHAN_SEND, 6
.equ WFG_CHAN_RECV, 7
.equ WFG_MAX_HOPS, 4096

/* Condvar layout (allocated with lang_rt_alloc). */
.equ COND_REF, 0
.equ COND_LOCK, 8
.equ COND_STATE, 12
.equ COND_SEQ, 16
.equ COND_WAITERS, 20
.equ COND_WAITER_TCB, 24    /* u64 one parked waiter TCB (graph lock) */
.equ COND_STRUCT_BYTES, 32
.equ COND_DESTROYED, 1

/* Once layout (allocated with lang_rt_alloc). */
.equ ONCE_REF, 0
.equ ONCE_STATE, 8
.equ ONCE_RUNNER, 16        /* u64 TCB running init (0 = none) */
.equ ONCE_STRUCT_BYTES, 32
.equ ONCE_DESTROYED, 0x80000000

/* --------------------------------------------------------------------- */
/* Macros                                                                */
/* --------------------------------------------------------------------- */

.macro DEFUN name
    .globl \name
    .type \name, %function
\name:
.endm

.macro ENDF name
    .size \name, .-\name
.endm

.macro LOAD_ADDR reg, sym
    adrp \reg, \sym
    add \reg, \reg, :lo12:\sym
.endm

.macro MOV_MAX_W reg
    movz \reg, #0xffff
    movk \reg, #0x7fff, lsl #16
.endm

/* --------------------------------------------------------------------- */
/* Read-only data                                                        */
/* --------------------------------------------------------------------- */

.section .rodata

.Lnewline:
    .byte 10
.Lminus:
    .byte 45

.Ltrue_str:
    .ascii "true"
.Lfalse_str:
    .ascii "false"

.Lerr_prefix:
    .asciz "lang: runtime error ["
.Lerr_mid:
    .asciz "]: "
.Lfatal_prefix:
    .asciz "lang: runtime error: "

.Lcode_r0001:
    .asciz "R0001"
.Lcode_r0002:
    .asciz "R0002"
.Lcode_r0003:
    .asciz "R0003"

.Lmsg_bounds:
    .asciz "index out of bounds"
.Lmsg_overflow:
    .asciz "integer overflow"
.Lmsg_divzero:
    .asciz "divide by zero"
.Lmsg_oom:
    .asciz "out of memory"
.Lmsg_str_too_large:
    .asciz "string too large"
.Lmsg_assert:
    .asciz "assertion failed"

.Lbt_prefix:
    .asciz "  at "
.Lbt_modsep:
    .asciz "::"
.Lbt_open:
    .asciz " ("
.Lbt_colon:
    .asciz ":"
.Lbt_close:
    .asciz ")\n"
.Lbt_raw_prefix:
    .asciz "  at 0x"
.Lnull_name:
    .asciz "?"

/* --------------------------------------------------------------------- */
/* Mutable runtime state (zero-initialized .bss)                         */
/* --------------------------------------------------------------------- */

.section .bss
.balign 4
lang_rt_heap_lock:
    .zero 4
lang_rt_tls_ready:
    .zero 4
lang_rt_cancel_sig_lock:
    .zero 4
lang_rt_cancel_sig_installed:
    .zero 4
.balign 8
lang_rt_cancel_sig_old:
    .zero 32
.balign 8
lang_rt_heap_cur:
    .zero 8
lang_rt_heap_end:
    .zero 8
lang_rt_heap_prev_total:
    .zero 8
lang_rt_free_head:
    .zero 8
.balign 8
lang_rt_free_small:
    .zero (HEAP_SMALL_CLASSES * 8)
/* Heap reclamation stats + chunk range registry (all under heap_lock). */
lang_rt_heap_chunk_bytes:
    .zero 8
lang_rt_heap_live_bytes:
    .zero 8
lang_rt_heap_peak_live_bytes:
    .zero 8
lang_rt_heap_alloc_count:
    .zero 8
lang_rt_heap_alloc_bytes_counter:
    .zero 8
lang_rt_heap_free_count:
    .zero 8
lang_rt_heap_realloc_count:
    .zero 8
lang_rt_heap_coalesce_count:
    .zero 8
lang_rt_heap_double_free_count:
    .zero 8
lang_rt_heap_chunk_count:
    .zero 8
lang_rt_heap_chunks_base:
    .zero (HEAP_CHUNK_RECORDS * 8)
lang_rt_heap_chunks_len:
    .zero (HEAP_CHUNK_RECORDS * 8)
.balign 16
lang_rt_main_tcb:
    .zero 4096
.balign 8
lang_rt_thread_handles:
    .zero HANDLE_DESC_BYTES
lang_rt_task_handles:
    .zero HANDLE_DESC_BYTES
lang_rt_chan_handles:
    .zero HANDLE_DESC_BYTES
lang_rt_mutex_handles:
    .zero HANDLE_DESC_BYTES
lang_rt_rwlock_handles:
    .zero HANDLE_DESC_BYTES
lang_rt_cond_handles:
    .zero HANDLE_DESC_BYTES
lang_rt_once_handles:
    .zero HANDLE_DESC_BYTES
lang_rt_timer_handles:
    .zero HANDLE_DESC_BYTES
.balign 4
lang_rt_join_graph_lock:
    .zero 4
lang_rt_sched_lock:
    .zero 4
lang_rt_sched_wake:
    .zero 4
lang_rt_sched_sleepers:
    .zero 4
lang_rt_sched_timer_wake:
    .zero 4
lang_rt_sched_blocked_workers:
    .zero 4
lang_rt_sched_idle:
    .zero 4
lang_rt_sched_stack_lock:
    .zero 4
lang_rt_sched_tcb_lock:
    .zero 4
lang_rt_sched_started:
    .zero 4
lang_rt_sched_stopping:
    .zero 4
lang_rt_sched_shutdown:
    .zero 4
.balign 8
lang_rt_sched_configured:
    .zero 8
lang_rt_sched_live_workers:
    .zero 8
lang_rt_sched_queue_head:
    .zero 8
lang_rt_sched_queue_tail:
    .zero 8
lang_rt_sched_queue_depth:
    .zero 8
lang_rt_sched_delay_head:
    .zero 8
lang_rt_sched_delay_tail:
    .zero 8
lang_rt_sched_delay_depth:
    .zero 8
lang_rt_sched_active:
    .zero 8
lang_rt_sched_tasks_submitted:
    .zero 8
lang_rt_sched_tasks_completed:
    .zero 8
lang_rt_sched_timer_head:
    .zero 8
lang_rt_sched_timer_armed:
    .zero 8
lang_rt_sched_stack_head:
    .zero 8
lang_rt_sched_stack_cached:
    .zero 8
lang_rt_sched_stack_created:
    .zero 8
lang_rt_sched_tcb_head:
    .zero 8
lang_rt_sched_tcb_cached:
    .zero 8
.balign 8
lang_rt_sched_worker_tcbs:
    .zero 512
.balign 8
lang_rt_sched_timer_tcb:
    .zero 8
lang_rt_sched_rr_next:
    .zero 8
/* Per-worker FIFO local run queues (work stealing) + global depth sum. */
lang_rt_sched_lq_head:
    .zero 512
lang_rt_sched_lq_tail:
    .zero 512
lang_rt_sched_lq_depth:
    .zero 512
/* One spinlock per local queue, each on its own cache line.  Lock order:
 * sched_lock -> lq_lock.  Workers pop and steal with only the lq_lock. */
.balign 64
lang_rt_sched_lq_lock:
    .zero (TASK_MAX_WORKERS * 64)

/* --------------------------------------------------------------------- */
/* Code                                                                  */
/* --------------------------------------------------------------------- */

.section .text

/* ===================================================================== */
/* ABI identity and process control                                      */
/* ===================================================================== */

DEFUN lang_rt_abi_version
    mov x0, #LANG_RT_ABI_VERSION
    ret
ENDF lang_rt_abi_version

DEFUN lang_rt_exit
    mov x19, x0
    bl .Lrestore_cancel_signal
    mov x0, x19
    mov x8, #SYS_EXIT_GROUP
    svc #0
    b .
ENDF lang_rt_exit

/* ===================================================================== */
/* Raw output                                                            */
/* ===================================================================== */

/* int64_t lang_rt_write(int fd, const void *buf, uint64_t len) */
DEFUN lang_rt_write
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0             /* fd */
    mov x20, x1             /* buf cursor */
    mov x21, x2             /* remaining */
    mov x22, #0             /* total written */
.Lwrite_loop:
    cbz x21, .Lwrite_done
    mov x0, x19
    mov x1, x20
    mov x2, x21
    mov x8, #SYS_WRITE
    svc #0
    tbnz x0, #63, .Lwrite_error
    cbz x0, .Lwrite_done
    add x22, x22, x0
    add x20, x20, x0
    sub x21, x21, x0
    b .Lwrite_loop
.Lwrite_error:
    cmn x0, #ERR_EINTR
    b.eq .Lwrite_loop
    cbz x22, .Lwrite_ret
.Lwrite_done:
    mov x0, x22
.Lwrite_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_write

/* Internal: write NUL-terminated string at x1 to fd x0. */
.Lwrite_cstr:
    cbz x1, .Lwrite_cstr_ret
    mov x2, x1
.Lwrite_cstr_len:
    ldrb w3, [x2]
    cbz w3, .Lwrite_cstr_have
    add x2, x2, #1
    b .Lwrite_cstr_len
.Lwrite_cstr_have:
    sub x2, x2, x1
    b lang_rt_write
.Lwrite_cstr_ret:
    ret

/* void lang_rt_print_str(LangStr s) — x0=data, x1=len */
DEFUN lang_rt_print_str
    mov x2, x1
    mov x1, x0
    mov x0, #1
    b lang_rt_write
ENDF lang_rt_print_str

/* void lang_rt_eprint_str(LangStr s) */
DEFUN lang_rt_eprint_str
    mov x2, x1
    mov x1, x0
    mov x0, #2
    b lang_rt_write
ENDF lang_rt_eprint_str

DEFUN lang_rt_print_nl
    LOAD_ADDR x1, .Lnewline
    mov x2, #1
    mov x0, #1
    b lang_rt_write
ENDF lang_rt_print_nl

DEFUN lang_rt_eprint_nl
    LOAD_ADDR x1, .Lnewline
    mov x2, #1
    mov x0, #2
    b lang_rt_write
ENDF lang_rt_eprint_nl

/* Internal: write unsigned value x1 in decimal to fd x0. */
.Lwrite_u64_fd:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    sub sp, sp, #32
    mov x19, x0             /* fd */
    add x20, sp, #32        /* buffer end */
    mov x21, x20            /* cursor */
    mov x22, x1             /* value */
    mov x23, #10
.Lu64_digit:
    udiv x24, x22, x23
    msub x25, x24, x23, x22
    add w25, w25, #48
    sub x21, x21, #1
    strb w25, [x21]
    mov x22, x24
    cbnz x22, .Lu64_digit
    mov x0, x19
    mov x1, x21
    sub x2, x20, x21
    bl lang_rt_write
    add sp, sp, #32
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Internal: write 16-digit lowercase hex value x1 to fd x0. */
.Lwrite_hex64_fd:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    sub sp, sp, #16
    mov x19, x0             /* fd */
    add x20, sp, #16        /* buffer end */
    mov x21, x20            /* cursor */
    mov x22, x1             /* value */
    mov x23, #16            /* remaining digits */
.Lhex64_loop:
    and x24, x22, #15
    cmp x24, #10
    b.lo .Lhex64_digit
    add x24, x24, #87       /* 'a' - 10 */
    b .Lhex64_store
.Lhex64_digit:
    add x24, x24, #48       /* '0' */
.Lhex64_store:
    sub x21, x21, #1
    strb w24, [x21]
    lsr x22, x22, #4
    subs x23, x23, #1
    b.ne .Lhex64_loop
    mov x0, x19
    mov x1, x21
    sub x2, x20, x21
    bl lang_rt_write
    add sp, sp, #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Internal: write signed value x1 in decimal to fd x0. */
.Lwrite_i64_fd:
    tbz x1, #63, .Lwrite_u64_fd
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    LOAD_ADDR x1, .Lminus
    mov x2, #1
    bl lang_rt_write
    mov x0, x19
    neg x1, x20
    bl .Lwrite_u64_fd
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

DEFUN lang_rt_print_u64
    mov x1, x0
    mov x0, #1
    b .Lwrite_u64_fd
ENDF lang_rt_print_u64

DEFUN lang_rt_print_i64
    mov x1, x0
    mov x0, #1
    b .Lwrite_i64_fd
ENDF lang_rt_print_i64

DEFUN lang_rt_print_u32
    mov w1, w0
    mov x0, #1
    b .Lwrite_u64_fd
ENDF lang_rt_print_u32

DEFUN lang_rt_print_i32
    sxtw x1, w0
    mov x0, #1
    b .Lwrite_i64_fd
ENDF lang_rt_print_i32

DEFUN lang_rt_print_bool
    and w1, w0, #0xff
    cbz w1, .Lbool_false
    LOAD_ADDR x1, .Ltrue_str
    mov x2, #4
    mov x0, #1
    b lang_rt_write
.Lbool_false:
    LOAD_ADDR x1, .Lfalse_str
    mov x2, #5
    mov x0, #1
    b lang_rt_write
ENDF lang_rt_print_bool

/* ===================================================================== */
/* Traps, fatal errors, assertions                                       */
/* ===================================================================== */

/* void lang_rt_trap(const char *code, const char *msg) */
DEFUN lang_rt_trap
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x0, #2
    LOAD_ADDR x1, .Lerr_prefix
    bl .Lwrite_cstr
    mov x0, #2
    mov x1, x19
    bl .Lwrite_cstr
    mov x0, #2
    LOAD_ADDR x1, .Lerr_mid
    bl .Lwrite_cstr
    mov x0, #2
    mov x1, x20
    bl .Lwrite_cstr
    mov x0, #2
    LOAD_ADDR x1, .Lnewline
    mov x2, #1
    bl lang_rt_write
    bl .Lensure_tls
    mrs x1, tpidr_el0
    ldr x2, [x1, #TCB_FRAME_COUNT]
    cbz x2, .Ltrap_exit
    mov x0, #2
    bl lang_rt_backtrace_print
.Ltrap_exit:
    mov x0, #LANG_RT_TRAP_EXIT_CODE
    bl lang_rt_exit
    b .
ENDF lang_rt_trap

/* void lang_rt_fatal(const char *msg) */
DEFUN lang_rt_fatal
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    mov x0, #2
    LOAD_ADDR x1, .Lfatal_prefix
    bl .Lwrite_cstr
    mov x0, #2
    mov x1, x19
    bl .Lwrite_cstr
    mov x0, #2
    LOAD_ADDR x1, .Lnewline
    mov x2, #1
    bl lang_rt_write
    bl .Lensure_tls
    mrs x1, tpidr_el0
    ldr x2, [x1, #TCB_FRAME_COUNT]
    cbz x2, .Lfatal_exit
    mov x0, #2
    bl lang_rt_backtrace_print
.Lfatal_exit:
    mov x0, #LANG_RT_FATAL_EXIT_CODE
    bl lang_rt_exit
    b .
ENDF lang_rt_fatal

/* void lang_rt_assert(bool v) */
DEFUN lang_rt_assert
    and w1, w0, #0xff
    cbz w1, .Lassert_fail
    ret
.Lassert_fail:
    LOAD_ADDR x0, .Lmsg_assert
    b lang_rt_fatal
ENDF lang_rt_assert

DEFUN lang_rt_trap_bounds
    LOAD_ADDR x0, .Lcode_r0001
    LOAD_ADDR x1, .Lmsg_bounds
    b lang_rt_trap
ENDF lang_rt_trap_bounds

DEFUN lang_rt_trap_overflow
    LOAD_ADDR x0, .Lcode_r0002
    LOAD_ADDR x1, .Lmsg_overflow
    b lang_rt_trap
ENDF lang_rt_trap_overflow

DEFUN lang_rt_trap_divzero
    LOAD_ADDR x0, .Lcode_r0003
    LOAD_ADDR x1, .Lmsg_divzero
    b lang_rt_trap
ENDF lang_rt_trap_divzero

/* ===================================================================== */
/* Bounds and checked arithmetic helpers                                 */
/* ===================================================================== */

DEFUN lang_rt_bounds
    cmp x0, x1
    b.lo .Lbounds_ok
    b lang_rt_trap_bounds
.Lbounds_ok:
    ret
ENDF lang_rt_bounds

DEFUN lang_rt_add_i32
    adds w2, w0, w1
    b.vs lang_rt_trap_overflow
    sxtw x0, w2
    ret
ENDF lang_rt_add_i32

DEFUN lang_rt_sub_i32
    subs w2, w0, w1
    b.vs lang_rt_trap_overflow
    sxtw x0, w2
    ret
ENDF lang_rt_sub_i32

DEFUN lang_rt_mul_i32
    smull x2, w0, w1
    sxtw x0, w2
    cmp x2, x0
    b.ne lang_rt_trap_overflow
    ret
ENDF lang_rt_mul_i32

DEFUN lang_rt_neg_i32
    subs w2, wzr, w0
    b.vs lang_rt_trap_overflow
    sxtw x0, w2
    ret
ENDF lang_rt_neg_i32

DEFUN lang_rt_add_i64
    adds x2, x0, x1
    b.vs lang_rt_trap_overflow
    mov x0, x2
    ret
ENDF lang_rt_add_i64

DEFUN lang_rt_sub_i64
    subs x2, x0, x1
    b.vs lang_rt_trap_overflow
    mov x0, x2
    ret
ENDF lang_rt_sub_i64

DEFUN lang_rt_mul_i64
    mul x2, x0, x1
    smulh x3, x0, x1
    asr x4, x2, #63
    cmp x3, x4
    b.ne lang_rt_trap_overflow
    mov x0, x2
    ret
ENDF lang_rt_mul_i64

DEFUN lang_rt_neg_i64
    subs x2, xzr, x0
    b.vs lang_rt_trap_overflow
    mov x0, x2
    ret
ENDF lang_rt_neg_i64

DEFUN lang_rt_div_i32
    cbz w1, lang_rt_trap_divzero
    mov w2, #0x80000000
    cmp w0, w2
    b.ne .Ldiv_i32_do
    cmn w1, #1
    b.eq lang_rt_trap_overflow
.Ldiv_i32_do:
    sdiv w2, w0, w1
    sxtw x0, w2
    ret
ENDF lang_rt_div_i32

DEFUN lang_rt_mod_i32
    cbz w1, lang_rt_trap_divzero
    mov w2, #0x80000000
    cmp w0, w2
    b.ne .Lmod_i32_do
    cmn w1, #1
    b.eq lang_rt_trap_overflow
.Lmod_i32_do:
    sdiv w2, w0, w1
    msub w3, w2, w1, w0
    sxtw x0, w3
    ret
ENDF lang_rt_mod_i32

DEFUN lang_rt_div_i64
    cbz x1, lang_rt_trap_divzero
    ldr x2, =0x8000000000000000
    cmp x0, x2
    b.ne .Ldiv_i64_do
    cmn x1, #1
    b.eq lang_rt_trap_overflow
.Ldiv_i64_do:
    sdiv x2, x0, x1
    mov x0, x2
    ret
ENDF lang_rt_div_i64

DEFUN lang_rt_mod_i64
    cbz x1, lang_rt_trap_divzero
    ldr x2, =0x8000000000000000
    cmp x0, x2
    b.ne .Lmod_i64_do
    cmn x1, #1
    b.eq lang_rt_trap_overflow
.Lmod_i64_do:
    sdiv x2, x0, x1
    msub x3, x2, x1, x0
    mov x0, x3
    ret
ENDF lang_rt_mod_i64

DEFUN lang_rt_div_u32
    cbz w1, lang_rt_trap_divzero
    udiv w2, w0, w1
    mov w0, w2
    ret
ENDF lang_rt_div_u32

DEFUN lang_rt_mod_u32
    cbz w1, lang_rt_trap_divzero
    udiv w2, w0, w1
    msub w3, w2, w1, w0
    mov w0, w3
    ret
ENDF lang_rt_mod_u32

DEFUN lang_rt_div_u64
    cbz x1, lang_rt_trap_divzero
    udiv x2, x0, x1
    mov x0, x2
    ret
ENDF lang_rt_div_u64

DEFUN lang_rt_mod_u64
    cbz x1, lang_rt_trap_divzero
    udiv x2, x0, x1
    msub x3, x2, x1, x0
    mov x0, x3
    ret
ENDF lang_rt_mod_u64

/* ===================================================================== */
/* Memory helpers                                                        */
/* ===================================================================== */

/* Small copies use exact-range overlapping 16/8/4/2/1-byte accesses (never
 * reading or writing outside [0,len)); larger copies stream 32 bytes per
 * iteration.  x0 (the original destination) is preserved as the return. */
DEFUN lang_rt_memcpy
    mov x3, x0
    cbz x2, .Lmemcpy_done
    cmp x2, #32
    b.lo .Lmemcpy_under32
.Lmemcpy_loop32:
    ldp x4, x5, [x1]
    ldp x6, x7, [x1, #16]
    stp x4, x5, [x3]
    stp x6, x7, [x3, #16]
    add x1, x1, #32
    add x3, x3, #32
    sub x2, x2, #32
    cmp x2, #32
    b.hs .Lmemcpy_loop32
    cbz x2, .Lmemcpy_done
.Lmemcpy_under32:
    cmp x2, #16
    b.lo .Lmemcpy_under16
    ldp x4, x5, [x1]
    add x8, x1, x2
    ldp x6, x7, [x8, #-16]
    stp x4, x5, [x3]
    add x8, x3, x2
    stp x6, x7, [x8, #-16]
    b .Lmemcpy_done
.Lmemcpy_under16:
    cmp x2, #8
    b.lo .Lmemcpy_under8
    ldr x4, [x1]
    add x8, x1, x2
    ldr x5, [x8, #-8]
    str x4, [x3]
    add x8, x3, x2
    str x5, [x8, #-8]
    b .Lmemcpy_done
.Lmemcpy_under8:
    cmp x2, #4
    b.lo .Lmemcpy_under4
    ldr w4, [x1]
    add x8, x1, x2
    ldr w5, [x8, #-4]
    str w4, [x3]
    add x8, x3, x2
    str w5, [x8, #-4]
    b .Lmemcpy_done
.Lmemcpy_under4:
    ldrb w4, [x1]
    add x8, x1, x2
    ldrb w5, [x8, #-1]
    strb w4, [x3]
    add x8, x3, x2
    strb w5, [x8, #-1]
    cmp x2, #3
    b.ne .Lmemcpy_done
    ldrb w4, [x1, #1]
    strb w4, [x3, #1]
.Lmemcpy_done:
    ret
ENDF lang_rt_memcpy

DEFUN lang_rt_memset
    mov x3, x0
    cbz x2, .Lmemset_done
    and w1, w1, #0xff
    movz w4, #0x0101
    movk w4, #0x0101, lsl #16
    mov x5, x4
    orr x4, x4, x5, lsl #32
    mul x4, x4, x1
    cmp x2, #32
    b.lo .Lmemset_under32
.Lmemset_loop32:
    str x4, [x3]
    str x4, [x3, #8]
    str x4, [x3, #16]
    str x4, [x3, #24]
    add x3, x3, #32
    sub x2, x2, #32
    cmp x2, #32
    b.hs .Lmemset_loop32
    cbz x2, .Lmemset_done
.Lmemset_under32:
    cmp x2, #16
    b.lo .Lmemset_under16
    str x4, [x3]
    str x4, [x3, #8]
    add x8, x3, x2
    str x4, [x8, #-16]
    str x4, [x8, #-8]
    b .Lmemset_done
.Lmemset_under16:
    cmp x2, #8
    b.lo .Lmemset_under8
    str x4, [x3]
    add x8, x3, x2
    str x4, [x8, #-8]
    b .Lmemset_done
.Lmemset_under8:
    cmp x2, #4
    b.lo .Lmemset_under4
    str w4, [x3]
    add x8, x3, x2
    str w4, [x8, #-4]
    b .Lmemset_done
.Lmemset_under4:
    strb w4, [x3]
    add x8, x3, x2
    strb w4, [x8, #-1]
    cmp x2, #3
    b.ne .Lmemset_done
    strb w4, [x3, #1]
.Lmemset_done:
    ret
ENDF lang_rt_memset

/* ===================================================================== */
/* Heap: mmap-backed deterministic bump + first-fit free list            */
/* Block header (16 bytes): payload-16 capacity, payload-8 reserved      */
/* ===================================================================== */

/* Internal spinlock helpers.  x0 = pointer to u32 word. */
.Lspin_lock:
    mov w1, #1
.Lspin_lock_try:
    ldaxr w2, [x0]
    cbnz w2, .Lspin_lock_busy
    stxr w3, w1, [x0]
    cbnz w3, .Lspin_lock_try
    ret
.Lspin_lock_busy:
    clrex
.Lspin_lock_poll:
    ldr w2, [x0]
    cbnz w2, .Lspin_lock_pause
    b .Lspin_lock_try
.Lspin_lock_pause:
    yield
    b .Lspin_lock_poll

.Lspin_unlock:
    stlr wzr, [x0]
    ret

/* Raw anonymous mmap: x0 = length; x0 = address or negative errno. */
.Lmmap_zero:
    mov x1, x0
    mov x0, #0
    mov w2, #PROT_READ_WRITE
    mov w3, #MAP_PRIVATE_ANON
    mov x4, #-1
    mov x5, #0
    mov x8, #SYS_MMAP
    svc #0
    ret

/* Raw munmap: x0 = address, x1 = length. */
.Lmunmap:
    mov x8, #SYS_MUNMAP
    svc #0
    ret

/* Raw futex wake helpers. */
.Lfutex_wake_all:
    MOV_MAX_W x2
    mov w1, #FUTEX_WAKE
    mov x4, #0
    mov x5, #0
    mov x8, #SYS_FUTEX
    svc #0
    ret

.Lfutex_wake_one:
    mov w2, #1
    mov w1, #FUTEX_WAKE
    mov x4, #0
    mov x5, #0
    mov x8, #SYS_FUTEX
    svc #0
    ret

/* Atomic 32-bit increment/decrement at x0; clobber w1, w2 only. */
.Latomic_inc32:
    ldaxr w1, [x0]
    add w1, w1, #1
    stlxr w2, w1, [x0]
    cbnz w2, .Latomic_inc32
    ret
.Latomic_dec32:
    ldaxr w1, [x0]
    sub w1, w1, #1
    stlxr w2, w1, [x0]
    cbnz w2, .Latomic_dec32
    ret
/* Atomic 64-bit decrement at x0; clobber x1, w2 only. */
.Latomic_dec64:
    ldaxr x1, [x0]
    sub x1, x1, #1
    stlxr w2, x1, [x0]
    cbnz w2, .Latomic_dec64
    ret

/* Atomic 64-bit add: x0=addr, x1=delta -> x0=new value.
 * Clobbers x2-x4 only. */
.Latomic64_add:
    mov x2, x0
.Laa64_loop:
    ldaxr x3, [x2]
    add x3, x3, x1
    stlxr w4, x3, [x2]
    cbnz w4, .Laa64_loop
    mov x0, x3
    ret

/* Atomic 64-bit subtract: x0=addr, x1=delta -> x0=new value. */
.Latomic64_sub:
    neg x1, x1
    b .Latomic64_add

/* Atomic 64-bit increment: x0=addr -> x0=new value. */
.Latomic64_inc:
    mov x1, #1
    b .Latomic64_add

/* Update heap peak from candidate live value x0.  Clobbers x0-x10. */
.Lpeak_update:
    mov x10, x30
    mov x7, x0
    LOAD_ADDR x8, lang_rt_heap_peak_live_bytes
.Lpu_loop:
    ldar x9, [x8]
    cmp x7, x9
    b.ls .Lpu_done
    mov x0, x8
    mov x1, x9
    mov x2, x7
    bl .Lcas64
    b .Lpu_loop
.Lpu_done:
    mov x30, x10
    ret

/* --------------------------------------------------------------------- */
/* Handle-table and object reference-count helpers                       */
/* --------------------------------------------------------------------- */

.Lfree_mutex_obj:
.Lfree_rwlock_obj:
.Lfree_cond_obj:
.Lfree_once_obj:
.Lfree_timer_obj:
    b lang_rt_free

.Lfree_chan_obj:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    ldr x0, [x19, #CHAN_SLOTS]
    cbz x0, .Lfco_struct
    bl lang_rt_free
.Lfco_struct:
    mov x0, x19
    bl lang_rt_free
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.Lfree_tcb_obj:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    ldr w1, [x19, #TCB_IS_TASK]
    cbz w1, .Lfree_tcb_thread
    mov x0, x19
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    b .Ltask_tcb_pool_release
.Lfree_tcb_thread:
    ldr x0, [x19, #TCB_STACK_MAP]
    cbz x0, .Lfto_tcb
    ldr x1, [x19, #TCB_STACK_MAP_SIZE]
    bl .Lmunmap
.Lfto_tcb:
    mov x0, x19
    mov x1, #TCB_PAGE_BYTES
    bl .Lmunmap
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Drop one reference: x0 = object, x1 = free callback. */
.Lobj_release:
    cbz x0, .Lobj_release_ret
    mov x2, x0
    mov x3, x1
.Lobj_release_loop:
    ldaxr x4, [x2]
    sub x4, x4, #1
    stlxr w5, x4, [x2]
    cbnz w5, .Lobj_release_loop
    cbz x4, .Lobj_release_free
.Lobj_release_ret:
    ret
.Lobj_release_free:
    mov x0, x2
    br x3

/* Atomic increment helper: x0 = pointer to u64. */
.Lref_inc:
    ldaxr x1, [x0]
    add x1, x1, #1
    stlxr w2, x1, [x0]
    cbnz w2, .Lref_inc
    ret

/* Insert object (x1) into table descriptor (x0), caller initialized
 * refcount = 1.  Dynamically allocates/grows the table under its own lock.
 * Returns handle >= 0 or -1 on allocation/table-full failure. */
.Lhandle_insert:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    mov x19, x0             /* descriptor */
    mov x20, x1             /* object */
    add x0, x19, #HANDLE_DESC_LOCK
    bl .Lspin_lock
    ldr x21, [x19, #HANDLE_DESC_ENTRIES]
    cbnz x21, .Lhi_have_table
    mov x22, #INIT_HANDLES
    lsl x0, x22, #4
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lhi_full
    str x0, [x19, #HANDLE_DESC_ENTRIES]
    str x22, [x19, #HANDLE_DESC_CAP]
    str xzr, [x19, #HANDLE_DESC_HINT]
    mov x21, x0
.Lhi_have_table:
    ldr x22, [x19, #HANDLE_DESC_CAP]
    ldr x23, [x19, #HANDLE_DESC_HINT]
    mov x24, #0
.Lhi_loop:
    cmp x24, x22
    b.hs .Lhi_grow
    add x0, x21, x23, lsl #4
    ldr x1, [x0]
    cbz x1, .Lhi_found
    add x23, x23, #1
    cmp x23, x22
    b.lo .Lhi_next
    mov x23, #0
.Lhi_next:
    add x24, x24, #1
    b .Lhi_loop
.Lhi_found:
    add x1, x23, #1
    mov x2, #0
    cmp x1, x22
    csel x1, x1, x2, lo
    str x1, [x19, #HANDLE_DESC_HINT]
    ldr x2, [x0, #8]        /* generation */
    str x20, [x0]
    lsl x1, x2, #HANDLE_SLOT_BITS
    and x2, x23, #HANDLE_SLOT_MASK
    orr x1, x1, x2
    ubfx x2, x23, #12, #4
    lsl x2, x2, #HANDLE_EXT_SHIFT
    orr x1, x1, x2
    lsr x2, x23, #16
    and x2, x2, #HANDLE_EXT_MASK
    lsl x2, x2, #HANDLE_EXT2_SHIFT
    orr x1, x1, x2
    mov x25, x1
    add x0, x19, #HANDLE_DESC_LOCK
    bl .Lspin_unlock
    mov x0, x25
    b .Lhi_done
.Lhi_grow:
    cmp x22, #MAX_HANDLES
    b.hs .Lhi_full
    lsl x25, x22, #1        /* new capacity */
    lsl x0, x25, #4
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lhi_full
    mov x26, x0             /* new entries */
    /* copy old table (cap * 16 bytes) */
    mov x3, x26
    mov x4, x21
    lsl x5, x22, #4
    add x5, x4, x5
.Lhi_copy:
    ldr x6, [x4], #8
    ldr x7, [x4], #8
    str x6, [x3], #8
    str x7, [x3], #8
    cmp x4, x5
    b.lo .Lhi_copy
    mov x0, x21
    lsl x1, x22, #4
    bl .Lmunmap
    str x26, [x19, #HANDLE_DESC_ENTRIES]
    str x25, [x19, #HANDLE_DESC_CAP]
    str xzr, [x19, #HANDLE_DESC_HINT]
    mov x21, x26
    mov x22, x25
    mov x23, #0
    mov x24, #0
    b .Lhi_loop
.Lhi_full:
    add x0, x19, #HANDLE_DESC_LOCK
    bl .Lspin_unlock
    mov x0, #-1
.Lhi_done:
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Lookup handle (x0) in descriptor (x1), acquire a temporary reference.
 * Returns object pointer in x0 or 0 if invalid/stale. */
.Lhandle_acquire:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0             /* handle */
    mov x20, x1             /* descriptor */
    tbnz x19, #63, .Lha_invalid
    lsr x24, x19, #51       /* reject tag bits above slot/gen fields */
    cbnz x24, .Lha_invalid
    add x0, x20, #HANDLE_DESC_LOCK
    bl .Lspin_lock
    ldr x21, [x20, #HANDLE_DESC_ENTRIES]
    cbz x21, .Lha_unlock_invalid
    ubfx x23, x19, #0, #HANDLE_SLOT_BITS
    ubfx x24, x19, #HANDLE_EXT_SHIFT, #4
    orr x23, x23, x24, lsl #HANDLE_SLOT_BITS
    ubfx x24, x19, #HANDLE_EXT2_SHIFT, #4
    orr x23, x23, x24, lsl #16
    ldr x24, [x20, #HANDLE_DESC_CAP]
    cmp x23, x24
    b.hs .Lha_unlock_invalid
    add x0, x21, x23, lsl #4
    ldr x22, [x0]           /* object */
    cbz x22, .Lha_unlock_invalid
    lsr x23, x19, #HANDLE_SLOT_BITS
    ubfx x23, x23, #0, #31  /* requested generation */
    ldr x24, [x0, #8]
    ubfx x24, x24, #0, #31
    cmp x23, x24
    b.ne .Lha_unlock_invalid
    mov x0, x22
    bl .Lref_inc
    add x0, x20, #HANDLE_DESC_LOCK
    bl .Lspin_unlock
    mov x0, x22
    b .Lha_done
.Lha_unlock_invalid:
    add x0, x20, #HANDLE_DESC_LOCK
    bl .Lspin_unlock
.Lha_invalid:
    mov x0, #0
.Lha_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Unlink object (x2) from handle (x0) in descriptor (x1).
 * Returns 0 if removed, else -EINVAL. */
.Lhandle_unlink:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
    tbnz x19, #63, .Lhu_invalid
    lsr x24, x19, #51
    cbnz x24, .Lhu_invalid
    add x0, x20, #HANDLE_DESC_LOCK
    bl .Lspin_lock
    ldr x22, [x20, #HANDLE_DESC_ENTRIES]
    cbz x22, .Lhu_unlock_invalid
    ubfx x23, x19, #0, #HANDLE_SLOT_BITS
    ubfx x24, x19, #HANDLE_EXT_SHIFT, #4
    orr x23, x23, x24, lsl #HANDLE_SLOT_BITS
    ubfx x24, x19, #HANDLE_EXT2_SHIFT, #4
    orr x23, x23, x24, lsl #16
    ldr x24, [x20, #HANDLE_DESC_CAP]
    cmp x23, x24
    b.hs .Lhu_unlock_invalid
    add x24, x22, x23, lsl #4
    ldr x3, [x24]
    cmp x3, x21
    b.ne .Lhu_unlock_invalid
    lsr x23, x19, #HANDLE_SLOT_BITS
    ubfx x23, x23, #0, #31
    ldr x3, [x24, #8]
    ubfx x3, x3, #0, #31
    cmp x23, x3
    b.ne .Lhu_unlock_invalid
    str xzr, [x24]
    ldr x3, [x24, #8]
    add x3, x3, #1
    ubfx x3, x3, #0, #31
    str x3, [x24, #8]
    add x0, x20, #HANDLE_DESC_LOCK
    bl .Lspin_unlock
    mov x0, #0
    b .Lhu_done
.Lhu_unlock_invalid:
    add x0, x20, #HANDLE_DESC_LOCK
    bl .Lspin_unlock
.Lhu_invalid:
    mov x0, #-ERR_EINVAL
.Lhu_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* ===================================================================== */
/* Heap public API                                                       */
/* ===================================================================== */

/* Return the current OS thread's full TCB pointer (never a task TCB), or 0
 * if TLS setup failed. */
.Lalloc_cache_tcb:
    LOAD_ADDR x1, lang_rt_tls_ready
    ldr w1, [x1]
    cbnz w1, .Lact_ready
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Lensure_tls
    ldp x29, x30, [sp], #16
.Lact_ready:
    mrs x0, tpidr_el0
    ret

/* void *lang_rt_alloc(uint64_t size) */
DEFUN lang_rt_alloc
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    /* Thread-local magazine fast path for small exact-size classes. */
    LOAD_ADDR x1, lang_rt_tls_ready
    ldr w1, [x1]
    cbnz w1, .Lalloc_tls_have
    bl .Lalloc_cache_tcb
    b .Lalloc_tls_done
.Lalloc_tls_have:
    mrs x0, tpidr_el0
.Lalloc_tls_done:
    cbz x0, .Lalloc_global
    mov x1, x19
    cbnz x1, .Lalloc_fast_round
    mov x1, #16
.Lalloc_fast_round:
    adds x2, x1, #15
    b.cs .Lalloc_global
    mov x3, #-16
    and x2, x2, x3
    cbz x2, .Lalloc_global
    cmp x2, #HEAP_CACHE_MAX
    b.hi .Lalloc_global
    mov x20, x2             /* capacity */
    lsr x3, x2, #4
    sub x3, x3, #1          /* class index */
    add x4, x0, #TCB_ALLOC_HEAD
    ldr x5, [x4, x3, lsl #3]
    cbz x5, .Lalloc_global
    ldr x6, [x5]
    str x6, [x4, x3, lsl #3]
    add x4, x0, #TCB_ALLOC_NEXT
    ldrb w6, [x4, x3]
    sub w6, w6, #1
    strb w6, [x4, x3]
    /* Clear HEAP_FLAG_CACHED while preserving concurrent low flag updates. */
    sub x4, x5, #8
    mov x6, #-3
.Lalloc_fast_clear:
    ldaxr x7, [x4]
    and x8, x7, x6
    stlxr w9, x8, [x4]
    cbnz w9, .Lalloc_fast_clear
    mov x19, x5             /* payload */
    LOAD_ADDR x0, lang_rt_heap_live_bytes
    mov x1, x20
    bl .Latomic64_add       /* x0 = new live bytes */
    bl .Lpeak_update
    LOAD_ADDR x0, lang_rt_heap_alloc_bytes_counter
    mov x1, x20
    bl .Latomic64_add
    LOAD_ADDR x0, lang_rt_heap_alloc_count
    bl .Latomic64_inc
    mov x0, x19
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lalloc_global:
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_lock
    mov x0, x19
    bl .Lalloc_core
    mov x19, x0
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_unlock
    mov x0, x19
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_alloc

/* Update a block header's prev_total (x0 = header, x1 = total) while
 * preserving its low flag bits.  Uses LL/SC because the following block may
 * be parked in another thread's allocator magazine, whose fast path
 * concurrently updates the cached/free flags in the same header word.
 * Clobbers x2-x6 only. */
.Lhdr_prev_set:
    mov x2, #-16
    and x3, x1, x2
    add x0, x0, #8
.Lhps_loop:
    ldaxr x4, [x0]
    and x5, x4, #15
    orr x5, x5, x3
    stlxr w6, x5, [x0]
    cbnz w6, .Lhps_loop
    ret

/* Internal unlocked allocator core; caller holds lang_rt_heap_lock.
 * Boundary-tagged blocks (capacity at -16; prev_total|HEAP_FLAG_FREE at -8;
 * free links at payload+0/+8) with a 16-byte sentinel header at heap_end,
 * mirroring the x86-64 coalescing allocator.
 */
.Lalloc_core:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    mov x19, x0
    cbnz x19, .Lalloc_nonzero
    mov x19, #16
.Lalloc_nonzero:
    adds x1, x19, #15
    b.cs .Lalloc_fail
    mov x2, #-16
    and x1, x1, x2
    cbz x1, .Lalloc_fail
    mov x19, x1             /* capacity */
    adds x2, x1, #16
    b.cs .Lalloc_fail
    mov x20, x2             /* total block bytes */
    cmp x19, #HEAP_MAX_SMALL
    b.hi .Lalloc_large_search
    lsr x21, x19, #4
    sub x21, x21, #1
    LOAD_ADDR x22, lang_rt_free_small
.Lalloc_small_scan:
    cmp x21, #HEAP_SMALL_CLASSES
    b.hs .Lalloc_large_search
    ldr x23, [x22, x21, lsl #3]
    cbnz x23, .Lalloc_small_take
    add x21, x21, #1
    b .Lalloc_small_scan
.Lalloc_small_take:
    ldr x24, [x23]
    str x24, [x22, x21, lsl #3]
    cbz x24, .Lsmall_take_linked
    str xzr, [x24, #8]
.Lsmall_take_linked:
    ldur x25, [x23, #-16]
    sub x26, x25, x19       /* excess capacity */
    cmp x26, #32
    b.lo .Lalloc_return_block
    sub x26, x26, #16       /* remainder capacity */
    stur x19, [x23, #-16]
    ldur x0, [x23, #-8]
    and x0, x0, #-2
    stur x0, [x23, #-8]
    mov x27, x23
    add x0, x23, x19        /* remainder header */
    add x28, x0, #16        /* remainder payload */
    str x26, [x0]
    add x1, x19, #16
    str x1, [x0, #8]
    add x0, x28, x26        /* following header */
    add x1, x26, #16
    bl .Lhdr_prev_set
    mov x0, x28
    bl .Lfree_insert_core
    mov x0, x27
    b .Lalloc_ret
.Lalloc_large_search:
    LOAD_ADDR x21, lang_rt_free_head
    ldr x22, [x21]
.Lalloc_search:
    cbz x22, .Lalloc_bump
    ldur x23, [x22, #-16]
    cmp x23, x19
    b.hs .Lalloc_take
    mov x21, x22            /* link slot now &prev->next */
    ldr x22, [x22]
    b .Lalloc_search
.Lalloc_take:
    ldr x24, [x22]
    str x24, [x21]
    cbz x24, .Ltake_unlinked
    LOAD_ADDR x25, lang_rt_free_head
    cmp x21, x25
    b.eq .Ltake_zero_prev
    str x21, [x24, #8]
    b .Ltake_unlinked
.Ltake_zero_prev:
    str xzr, [x24, #8]
.Ltake_unlinked:
    mov x23, x22
    ldur x25, [x23, #-16]
    sub x26, x25, x19
    cmp x26, #32
    b.lo .Lalloc_return_block
    sub x26, x26, #16
    stur x19, [x23, #-16]
    ldur x0, [x23, #-8]
    and x0, x0, #-2
    stur x0, [x23, #-8]
    mov x27, x23
    add x0, x23, x19
    add x28, x0, #16
    str x26, [x0]
    add x1, x19, #16
    str x1, [x0, #8]
    add x0, x28, x26
    add x1, x26, #16
    bl .Lhdr_prev_set
    mov x0, x28
    bl .Lfree_insert_core
    mov x0, x27
    b .Lalloc_ret
.Lalloc_return_block:
    ldur x0, [x23, #-8]
    and x0, x0, #-2
    stur x0, [x23, #-8]
    mov x0, x23
    b .Lalloc_ret
.Lalloc_bump:
    LOAD_ADDR x21, lang_rt_heap_cur
    ldr x22, [x21]
    LOAD_ADDR x23, lang_rt_heap_end
    ldr x23, [x23]
    adds x24, x22, x20
    b.cs .Lalloc_newchunk
    cmp x24, x23
    b.hi .Lalloc_newchunk
    str x24, [x21]
    ldr x26, [x22, #8]      /* boundary sentinel prev_total */
    str x19, [x22]
    str x26, [x22, #8]
    str xzr, [x24]          /* new zero-cap boundary sentinel */
    str x20, [x24, #8]
    add x0, x22, #16
    b .Lalloc_ret
.Lalloc_newchunk:
    adds x25, x20, #16
    b.cs .Lalloc_fail
    adds x25, x25, #(PAGE_BYTES - 1)
    b.cs .Lalloc_fail
    mov x26, #-PAGE_BYTES
    and x25, x25, x26
    mov x26, #HEAP_CHUNK_BYTES
    cmp x25, x26
    csel x25, x25, x26, hi
    mov x0, #0
    mov x1, x25
    mov w2, #PROT_READ_WRITE
    mov w3, #MAP_PRIVATE_ANON
    mov x4, #-1
    mov x5, #0
    mov x8, #SYS_MMAP
    svc #0
    mov x26, #-4095
    cmp x0, x26
    b.hs .Lalloc_fail
    mov x22, x0
    add x24, x22, x20
    LOAD_ADDR x21, lang_rt_heap_cur
    str x24, [x21]
    add x24, x22, x25
    sub x24, x24, #16       /* sentinel header */
    LOAD_ADDR x21, lang_rt_heap_end
    str x24, [x21]
    str x19, [x22]
    str xzr, [x22, #8]
    str xzr, [x24]
    str x20, [x24, #8]
    add x1, x22, x20
    str xzr, [x1]           /* boundary sentinel at new bump frontier */
    str x20, [x1, #8]
    LOAD_ADDR x21, lang_rt_heap_chunk_bytes
    ldr x1, [x21]
    add x1, x1, x25
    str x1, [x21]
    LOAD_ADDR x21, lang_rt_heap_chunk_count
    ldr x1, [x21]
    mov x2, #HEAP_CHUNK_RECORDS
    cmp x1, x2
    b.hs .Lalloc_chunk_unrecorded
    LOAD_ADDR x3, lang_rt_heap_chunks_base
    str x22, [x3, x1, lsl #3]
    LOAD_ADDR x3, lang_rt_heap_chunks_len
    str x25, [x3, x1, lsl #3]
.Lalloc_chunk_unrecorded:
    add x1, x1, #1
    str x1, [x21]
    add x0, x22, #16
    b .Lalloc_ret
.Lalloc_fail:
    mov x0, #0
.Lalloc_ret:
    cbz x0, .Lalloc_ret_done
    mov x27, x0
    ldur x1, [x0, #-16]
    LOAD_ADDR x0, lang_rt_heap_live_bytes
    bl .Latomic64_add
    bl .Lpeak_update
    LOAD_ADDR x0, lang_rt_heap_alloc_bytes_counter
    ldur x1, [x27, #-16]
    bl .Latomic64_add
    LOAD_ADDR x0, lang_rt_heap_alloc_count
    bl .Latomic64_inc
    mov x0, x27
.Lalloc_ret_done:
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* void lang_rt_free(void *ptr) */
DEFUN lang_rt_free
    cbz x0, .Lfree_pub_ret
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    ldur x1, [x19, #-16]
    cmp x1, #HEAP_CACHE_MAX
    b.hi .Lfree_global
    LOAD_ADDR x1, lang_rt_tls_ready
    ldr w1, [x1]
    cbnz w1, .Lfree_tls_have
    bl .Lalloc_cache_tcb
    b .Lfree_tls_done
.Lfree_tls_have:
    mrs x0, tpidr_el0
.Lfree_tls_done:
    cbz x0, .Lfree_global
    mov x20, x0             /* TCB */
    ldur x1, [x19, #-16]
    lsr x2, x1, #4
    sub x2, x2, #1          /* class index */
    add x3, x20, #TCB_ALLOC_NEXT
    ldrb w4, [x3, x2]
    cmp w4, #HEAP_CACHE_MAX_PER
    b.hs .Lfree_global
    sub x3, x19, #8
.Lfree_claim_cached:
    ldaxr x4, [x3]
    and x5, x4, #(HEAP_FLAG_FREE|HEAP_FLAG_CACHED)
    cbnz x5, .Lfree_double_cached
    add x5, x4, #HEAP_FLAG_CACHED
    stlxr w6, x5, [x3]
    cbnz w6, .Lfree_claim_cached
    add x3, x20, #TCB_ALLOC_HEAD
    ldr x4, [x3, x2, lsl #3]
    str x4, [x19]
    str xzr, [x19, #8]
    str x19, [x3, x2, lsl #3]
    add x3, x20, #TCB_ALLOC_NEXT
    ldrb w4, [x3, x2]
    add w4, w4, #1
    strb w4, [x3, x2]
    ldur x1, [x19, #-16]
    LOAD_ADDR x0, lang_rt_heap_live_bytes
    bl .Latomic64_sub
    LOAD_ADDR x0, lang_rt_heap_free_count
    bl .Latomic64_inc
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lfree_double_cached:
    clrex
    LOAD_ADDR x0, lang_rt_heap_double_free_count
    bl .Latomic64_inc
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lfree_global:
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_lock
    mov x0, x19
    bl .Lfree_core
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_unlock
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
.Lfree_pub_ret:
    ret
ENDF lang_rt_free

/* Flush one magazine-cached block (already accounted free) into the global
 * coalescing free lists.  Caller holds lang_rt_heap_lock; x0 = payload. */
.Lfree_flush_core:
    cbz x0, .Lfree_ret
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    mov x19, x0
    ldur x20, [x19, #-16]
    ldur x21, [x19, #-8]
    mov x2, #-4
    and x21, x21, x2       /* clear FREE|CACHED flags */
    b .Lfc_no_trim

/* Flush all per-thread magazines of the current OS thread TCB into the
 * global heap.  Runs on thread exit before the TCB is freed. */
.Lalloc_cache_flush_cur:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    bl .Lensure_tls
    mrs x19, tpidr_el0
    cbz x19, .Lacf_done
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_lock
    mov x20, #0
.Lacf_class:
    add x21, x19, #TCB_ALLOC_HEAD
    ldr x22, [x21, x20, lsl #3]
    str xzr, [x21, x20, lsl #3]
    add x21, x19, #TCB_ALLOC_NEXT
    strb wzr, [x21, x20]
.Lacf_block:
    cbz x22, .Lacf_next
    ldr x23, [x22]
    mov x0, x22
    bl .Lfree_flush_core
    mov x22, x23
    b .Lacf_block
.Lacf_next:
    add x20, x20, #1
    cmp x20, #HEAP_CACHE_CLASSES
    b.lo .Lacf_class
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_unlock
.Lacf_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_heap_stats(LangRtHeapStats *out, uint64_t size) */
DEFUN lang_rt_heap_stats
    cbz x0, .Lhs_einval
    cmp x1, #HEAP_STATS_BYTES
    b.lo .Lhs_einval
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_lock
    LOAD_ADDR x0, lang_rt_heap_chunk_bytes
    ldr x1, [x0]
    str x1, [x19, #0]
    LOAD_ADDR x0, lang_rt_heap_live_bytes
    ldr x1, [x0]
    str x1, [x19, #8]
    LOAD_ADDR x0, lang_rt_heap_peak_live_bytes
    ldr x1, [x0]
    str x1, [x19, #16]
    LOAD_ADDR x0, lang_rt_heap_alloc_count
    ldr x1, [x0]
    str x1, [x19, #24]
    LOAD_ADDR x0, lang_rt_heap_free_count
    ldr x1, [x0]
    str x1, [x19, #32]
    LOAD_ADDR x0, lang_rt_heap_realloc_count
    ldr x1, [x0]
    str x1, [x19, #40]
    LOAD_ADDR x0, lang_rt_heap_coalesce_count
    ldr x1, [x0]
    str x1, [x19, #48]
    LOAD_ADDR x0, lang_rt_heap_double_free_count
    ldr x1, [x0]
    str x1, [x19, #56]
    LOAD_ADDR x0, lang_rt_heap_chunk_count
    ldr x1, [x0]
    str x1, [x19, #64]
    str xzr, [x19, #72]
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_unlock
    mov x0, #0
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lhs_einval:
    mov x0, #-ERR_EINVAL
    ret
ENDF lang_rt_heap_stats

/* uint64_t lang_rt_heap_alloc_bytes(void) — cumulative capacity bytes of
 * successful allocations (including realloc growth). */
DEFUN lang_rt_heap_alloc_bytes
    LOAD_ADDR x1, lang_rt_heap_alloc_bytes_counter
    ldr x0, [x1]
    ret
ENDF lang_rt_heap_alloc_bytes

/* int64_t lang_rt_str_free(LangStr s) — explicit heap-owned string free. */
DEFUN lang_rt_str_free
    cbz x0, .Lsf_invalid
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0             /* target data pointer */
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_lock
    LOAD_ADDR x0, lang_rt_heap_chunk_count
    ldr x20, [x0]
    mov x1, #HEAP_CHUNK_RECORDS
    cmp x20, x1
    b.ls .Lsf_count_ok
    mov x20, #HEAP_CHUNK_RECORDS
.Lsf_count_ok:
    mov x21, #0             /* chunk index */
.Lsf_chunk_loop:
    cmp x21, x20
    b.hs .Lsf_not_found_unlock
    LOAD_ADDR x0, lang_rt_heap_chunks_base
    ldr x22, [x0, x21, lsl #3]   /* chunk base */
    LOAD_ADDR x0, lang_rt_heap_chunks_len
    ldr x23, [x0, x21, lsl #3]   /* chunk len */
    cmp x19, x22
    b.lo .Lsf_chunk_next
    add x24, x22, x23            /* chunk end */
    cmp x19, x24
    b.hs .Lsf_chunk_next
    mov x22, x22                 /* cur header */
.Lsf_walk:
    add x1, x22, #16
    cmp x1, x24
    b.hi .Lsf_not_found_unlock
    ldr x2, [x22]                /* capacity */
    cbz x2, .Lsf_not_found_unlock
    add x3, x22, #16             /* payload */
    cmp x19, x3
    b.eq .Lsf_found
    b.lo .Lsf_not_found_unlock
    add x22, x22, x2
    add x22, x22, #16
    b .Lsf_walk
.Lsf_found:
    ldur x1, [x22, #8]
    tst x1, #(HEAP_FLAG_FREE|HEAP_FLAG_CACHED)
    b.ne .Lsf_not_found_unlock
    mov x0, x3
    bl .Lfree_core
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_unlock
    mov x0, #0
    b .Lsf_ret
.Lsf_chunk_next:
    add x21, x21, #1
    b .Lsf_chunk_loop
.Lsf_not_found_unlock:
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_unlock
    mov x0, #-ERR_EINVAL
.Lsf_ret:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lsf_invalid:
    mov x0, #-ERR_EINVAL
    ret
ENDF lang_rt_str_free

/* .Lfree_unlink_core: remove free payload x0 from its list.  Clobbers x1-x3. */
.Lfree_unlink_core:
    ldur x1, [x0, #-16]
    LOAD_ADDR x2, lang_rt_free_head
    cmp x1, #HEAP_MAX_SMALL
    b.hi .Lfu_have_head
    lsr x1, x1, #4
    sub x1, x1, #1
    LOAD_ADDR x2, lang_rt_free_small
    add x2, x2, x1, lsl #3
.Lfu_have_head:
    ldr x1, [x0, #8]        /* prev */
    ldr x3, [x0]            /* next */
    cbz x1, .Lfu_head
    str x3, [x1]
    b .Lfu_next
.Lfu_head:
    str x3, [x2]
.Lfu_next:
    cbz x3, .Lfu_done
    str x1, [x3, #8]
.Lfu_done:
    str xzr, [x0]
    str xzr, [x0, #8]
    ret

/* .Lfree_insert_core: insert payload x0 into free lists.  Clobbers x1-x3. */
.Lfree_insert_core:
    ldur x1, [x0, #-8]
    orr x1, x1, #HEAP_FLAG_FREE
    stur x1, [x0, #-8]
    ldur x1, [x0, #-16]
    cmp x1, #HEAP_MAX_SMALL
    b.hi .Lfree_insert_large
    lsr x1, x1, #4
    sub x1, x1, #1
    LOAD_ADDR x2, lang_rt_free_small
    add x2, x2, x1, lsl #3
    b .Lfi_link
.Lfree_insert_large:
    LOAD_ADDR x2, lang_rt_free_head
.Lfi_link:
    ldr x3, [x2]
    str x3, [x0]
    str xzr, [x0, #8]
    cbz x3, .Lfi_store
    str x0, [x3, #8]
.Lfi_store:
    str x0, [x2]
    ret
.Lfree_ret:
    ret

/* .Lfree_core: coalesce payload x0 with free neighbours then insert. */
.Lfree_core:
    cbz x0, .Lfree_ret
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    mov x19, x0             /* current payload */
    ldur x20, [x19, #-16]   /* capacity */
    ldur x21, [x19, #-8]    /* flags | prev_total */
    tst x21, #(HEAP_FLAG_FREE|HEAP_FLAG_CACHED)
    b.eq .Lfc_live
    LOAD_ADDR x0, lang_rt_heap_double_free_count
    bl .Latomic64_inc
    b .Lfc_pop
.Lfc_live:
    LOAD_ADDR x0, lang_rt_heap_live_bytes
    mov x1, x20
    bl .Latomic64_sub
    LOAD_ADDR x0, lang_rt_heap_free_count
    bl .Latomic64_inc
    ldur x1, [x19, #-8]
    orr x1, x1, #HEAP_FLAG_FREE
    stur x1, [x19, #-8]
    /* Trim: drop whole interior granules of a large block.  The header and
     * free-list links (payload + 0..15) stay resident, so boundary tags and
     * double-free detection keep working. */
    cmp x20, #HEAP_TRIM_MIN
    b.lo .Lfc_no_trim
    mov x2, #HEAP_TRIM_ALIGN
    add x0, x19, x2
    add x0, x0, #15
    lsr x0, x0, #16
    lsl x0, x0, #16
    add x1, x19, x20
    lsr x1, x1, #16
    lsl x1, x1, #16
    sub x1, x1, x0
    b.ls .Lfc_no_trim
    mov x2, #MADV_DONTNEED
    mov x8, #SYS_MADVISE
    svc #0                  /* advisory: a failure only keeps the pages */
.Lfc_no_trim:
    and x22, x21, #HEAP_PREV_MASK
    cbz x22, .Lfc_check_next
    sub x23, x19, x22       /* prev payload */
    ldur x24, [x23, #-8]
    tst x24, #HEAP_FLAG_FREE
    b.eq .Lfc_check_next
    mov x0, x23
    bl .Lfree_unlink_core
    LOAD_ADDR x0, lang_rt_heap_coalesce_count
    bl .Latomic64_inc
    mov x19, x23
    ldur x24, [x19, #-16]
    add x20, x24, x20
    add x20, x20, #16
    ldur x21, [x19, #-8]
.Lfc_check_next:
    add x23, x19, x20       /* next header */
    ldr x24, [x23]
    cbz x24, .Lfc_finish
    ldur x25, [x23, #8]
    tst x25, #HEAP_FLAG_FREE
    b.eq .Lfc_finish
    add x0, x23, #16
    bl .Lfree_unlink_core
    LOAD_ADDR x0, lang_rt_heap_coalesce_count
    bl .Latomic64_inc
    add x20, x20, x24
    add x20, x20, #16
    b .Lfc_check_next
.Lfc_finish:
    and x21, x21, #HEAP_PREV_MASK
    str x20, [x19, #-16]
    str x21, [x19, #-8]
    add x0, x19, x20        /* following header */
    add x1, x20, #16
    bl .Lhdr_prev_set
    mov x0, x19
    bl .Lfree_insert_core
.Lfc_pop:
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* void *lang_rt_realloc(void *ptr, uint64_t size) */
DEFUN lang_rt_realloc
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_lock
    mov x0, x19
    mov x1, x20
    bl .Lrealloc_core
    mov x19, x0
    LOAD_ADDR x0, lang_rt_heap_lock
    bl .Lspin_unlock
    mov x0, x19
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_realloc

.Lrealloc_core:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0             /* old payload */
    mov x20, x1             /* requested size */
    cbz x19, .Lrealloc_alloc
    cbz x20, .Lrealloc_free
    LOAD_ADDR x0, lang_rt_heap_realloc_count
    bl .Latomic64_inc
    ldur x21, [x19, #-16]   /* old capacity */
    cmp x21, x20
    b.hs .Lrealloc_same
    mov x0, x20
    bl .Lalloc_core
    cbz x0, .Lrealloc_fail
    mov x22, x0             /* new payload */
    cmp x21, x20
    csel x2, x21, x20, ls
    mov x0, x22
    mov x1, x19
    bl lang_rt_memcpy
    mov x0, x19
    bl .Lfree_core
    mov x0, x22
    b .Lrealloc_ret
.Lrealloc_same:
    mov x0, x19
    b .Lrealloc_ret
.Lrealloc_fail:
    mov x0, #0
    b .Lrealloc_ret
.Lrealloc_alloc:
    mov x0, x20
    bl .Lalloc_core
    b .Lrealloc_ret
.Lrealloc_free:
    mov x0, x19
    bl .Lfree_core
    mov x0, #0
.Lrealloc_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* ===================================================================== */
/* Strings                                                               */
/* ===================================================================== */

/* uint64_t lang_rt_str_len(LangStr s) — x0=data, x1=len */
DEFUN lang_rt_str_len
    mov x0, x1
    ret
ENDF lang_rt_str_len

/* int64_t lang_rt_str_eq(LangStr a, LangStr b)
 * x0/x1 = a.data/a.len, x2/x3 = b.data/b.len; result 1/0. */
DEFUN lang_rt_str_eq
    cmp x1, x3
    b.ne .Lrt_str_eq_false
    cbz x1, .Lrt_str_eq_true
    mov x4, #0
    mov x9, x1
.Lrt_str_eq_q32:
    cmp x9, #32
    b.lo .Lrt_str_eq_q
    add x7, x0, x4
    add x8, x2, x4
    ldp x10, x11, [x7]
    ldp x12, x13, [x7, #16]
    ldp x14, x15, [x8]
    ldp x16, x17, [x8, #16]
    cmp x10, x14
    b.ne .Lrt_str_eq_false
    cmp x11, x15
    b.ne .Lrt_str_eq_false
    cmp x12, x16
    b.ne .Lrt_str_eq_false
    cmp x13, x17
    b.ne .Lrt_str_eq_false
    add x4, x4, #32
    sub x9, x9, #32
    b .Lrt_str_eq_q32
.Lrt_str_eq_q:
    cmp x9, #8
    b.lo .Lrt_str_eq_loop
    ldr x10, [x0, x4]
    ldr x11, [x2, x4]
    cmp x10, x11
    b.ne .Lrt_str_eq_false
    add x4, x4, #8
    sub x9, x9, #8
    b .Lrt_str_eq_q
.Lrt_str_eq_loop:
    cbz x9, .Lrt_str_eq_true
    ldrb w5, [x0, x4]
    ldrb w6, [x2, x4]
    cmp w5, w6
    b.ne .Lrt_str_eq_false
    add x4, x4, #1
    sub x9, x9, #1
    b .Lrt_str_eq_loop
.Lrt_str_eq_true:
    mov x0, #1
    ret
.Lrt_str_eq_false:
    mov x0, #0
    ret
ENDF lang_rt_str_eq

/* int64_t lang_rt_str_cmp(LangStr a, LangStr b)
 * Lexicographic unsigned-byte comparison, then length; returns -1/0/1. */
DEFUN lang_rt_str_cmp
    cmp x1, x3
    csel x4, x1, x3, ls
    mov x5, #0
    mov x6, x4
.Lrt_str_cmp_q32:
    cmp x6, #32
    b.lo .Lrt_str_cmp_q
    add x7, x0, x5
    add x8, x2, x5
    ldp x9, x10, [x7]
    ldp x11, x12, [x7, #16]
    ldp x13, x14, [x8]
    ldp x15, x16, [x8, #16]
    cmp x9, x13
    b.ne .Lrt_str_cmp_loop
    cmp x10, x14
    b.ne .Lrt_str_cmp_loop
    cmp x11, x15
    b.ne .Lrt_str_cmp_loop
    cmp x12, x16
    b.ne .Lrt_str_cmp_loop
    add x5, x5, #32
    sub x6, x6, #32
    b .Lrt_str_cmp_q32
.Lrt_str_cmp_q:
    cmp x6, #8
    b.lo .Lrt_str_cmp_loop
    ldr x9, [x0, x5]
    ldr x10, [x2, x5]
    cmp x9, x10
    b.ne .Lrt_str_cmp_loop
    add x5, x5, #8
    sub x6, x6, #8
    b .Lrt_str_cmp_q
.Lrt_str_cmp_loop:
    cbz x6, .Lrt_str_cmp_tail
    ldrb w9, [x0, x5]
    ldrb w10, [x2, x5]
    cmp w9, w10
    b.lo .Lrt_str_cmp_less
    b.hi .Lrt_str_cmp_greater
    add x5, x5, #1
    sub x6, x6, #1
    b .Lrt_str_cmp_loop
.Lrt_str_cmp_tail:
    cmp x1, x3
    b.lo .Lrt_str_cmp_less
    b.hi .Lrt_str_cmp_greater
    mov x0, #0
    ret
.Lrt_str_cmp_less:
    mov x0, #-1
    ret
.Lrt_str_cmp_greater:
    mov x0, #1
    ret
ENDF lang_rt_str_cmp

/* LangStr lang_rt_str_concat(LangStr a, LangStr b)
 * x0/x1 = a.data/a.len, x2/x3 = b.data/b.len; returns x0/x1. */
DEFUN lang_rt_str_concat
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0             /* a.data */
    mov x20, x1             /* a.len */
    mov x21, x2             /* b.data */
    mov x22, x3             /* b.len */
    adds x23, x20, x22
    b.cs .Lconcat_too_large
    mov x0, x23
    bl lang_rt_alloc
    cbz x0, .Lconcat_oom
    mov x24, x0             /* result data */
    mov x0, x24
    mov x1, x19
    mov x2, x20
    bl lang_rt_memcpy
    add x0, x24, x20
    mov x1, x21
    mov x2, x22
    bl lang_rt_memcpy
    mov x0, x24
    mov x1, x23
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lconcat_too_large:
    LOAD_ADDR x0, .Lmsg_str_too_large
    bl lang_rt_fatal
    b .
.Lconcat_oom:
    LOAD_ADDR x0, .Lmsg_oom
    bl lang_rt_fatal
    b .
ENDF lang_rt_str_concat


/* ===================================================================== */
/* Pure-Lang OS/process capability helpers                                */
/* ===================================================================== */

.equ SYS_OS_READ, 63
.equ SYS_OS_CLOSE, 57
.equ SYS_OS_LSEEK, 62
.equ SYS_OS_GETCWD, 17
.equ SYS_OS_CHDIR, 49
.equ SYS_OS_FACCESSAT, 48
.equ SYS_OS_UNLINK, 35
.equ SYS_OS_OPENAT, 56
.equ SYS_OS_WRITE, 64
.equ SYS_OS_MKDIRAT, 34
.equ SYS_OS_RENAMEAT, 38
.equ SYS_OS_PIPE2, 59
.equ SYS_OS_DUP3, 24
.equ SYS_OS_SYMLINKAT, 36
.equ SYS_OS_TRUNCATE, 45
.equ SYS_OS_FTRUNCATE, 46
.equ SYS_OS_FCHMOD, 52
.equ SYS_OS_FCHMODAT, 53
.equ SYS_OS_GETDENTS64, 61
.equ SYS_OS_READLINKAT, 78
.equ SYS_OS_NEWFSTATAT, 79
.equ SYS_OS_FSTAT, 80
.equ SYS_OS_EXECVE, 221
.equ SYS_OS_WAIT4, 260
.equ SYS_NET_SOCKET, 198
.equ SYS_NET_BIND, 200
.equ SYS_NET_LISTEN, 201
.equ SYS_NET_ACCEPT4, 242
.equ SYS_NET_CONNECT, 203
.equ SYS_NET_GETSOCKNAME, 204
.equ SYS_NET_SENDTO, 206
.equ SYS_NET_RECVFROM, 207
.equ SYS_NET_SETSOCKOPT, 208
.equ SYS_NET_GETSOCKOPT, 209
.equ SYS_NET_POLL, 73
.equ NET_AF_UNIX, 1
.equ NET_AF_INET, 2
.equ NET_AF_INET6, 10
.equ NET_IPPROTO_IPV6, 41
.equ NET_IPV6_V6ONLY, 26
.equ NET_EAFNOSUPPORT, 97
.equ NET_ENAMETOOLONG, 36
.equ NET_UNIX_PATH_MAX, 107
.equ NET_SOCK_STREAM, 1
.equ NET_SOCK_DGRAM, 2
.equ NET_SOL_SOCKET, 1
.equ NET_SO_REUSEADDR, 2
.equ NET_SO_ERROR, 4
.equ NET_MSG_NOSIGNAL, 16384
.equ NET_POLLIN, 1
.equ NET_POLLOUT, 4
.equ NET_EINTR, 4
.equ NET_EAGAIN, 11
.equ NET_EBADF, 9
.equ NET_EINVAL, 22
.equ NET_ETIMEDOUT, 110
.equ NET_EINPROGRESS, 115
.equ NET_E2BIG, 7
.equ OS_AT_FDCWD, -100
.equ OS_AT_SYMLINK_NOFOLLOW, 256
.equ OS_O_RDONLY, 0
.equ OS_O_WRONLY, 1
.equ OS_O_RDWR, 2
.equ OS_O_CREAT, 64
.equ OS_O_EXCL, 128
.equ OS_O_TRUNC, 512
.equ OS_O_APPEND, 1024
.equ OS_O_DIRECTORY, 16384
.equ OS_O_WRONLY_CREAT_TRUNC, 577
.equ OS_O_WRONLY_CREAT_APPEND, 1089
.equ OS_O_DIRECTORY_CLOEXEC, 540672
.equ OS_O_CLOEXEC, 524288
.equ OS_AT_REMOVEDIR, 512
.equ OS_FILE_MODE_0644, 420
.equ OS_FILE_MODE_0755, 493
.equ OS_PROT_BUF_BYTES, 4194304
.equ OS_FD_READ_MAX, 16777216
.equ OS_DIR_LIST_MAX, 262148

.section .rodata
.Lproc_cmdline:
    .asciz "/proc/self/cmdline"
.Lproc_environ:
    .asciz "/proc/self/environ"

.section .text

/* Internal: make a 16-byte descriptor for raw bytes. x0=data, x1=len. */
.Los_make_desc:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x0, #16
    bl lang_rt_alloc
    cbz x0, .Los_make_desc_oom
    str x19, [x0]
    str x20, [x0, #8]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Los_make_desc_oom:
    LOAD_ADDR x0, .Lmsg_oom
    bl lang_rt_fatal
    b .

/* Internal: copy descriptor at x0 to NUL-terminated heap string; x0=result. */
.Los_cstr_alloc:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    ldr x19, [x0]
    ldr x20, [x0, #8]
    add x0, x20, #1
    bl lang_rt_alloc
    cbz x0, .Los_cstr_oom
    mov x21, x0
    mov x1, x0
    mov x2, x19
    mov x3, x20
.Los_cstr_copy:
    cbz x3, .Los_cstr_done
    ldrb w4, [x2], #1
    strb w4, [x1], #1
    sub x3, x3, #1
    b .Los_cstr_copy
.Los_cstr_done:
    strb wzr, [x1]
    mov x0, x21
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Los_cstr_oom:
    LOAD_ADDR x0, .Lmsg_oom
    bl lang_rt_fatal
    b .

/* Internal: read whole file (capped) at NUL-terminated path x0.
 * Returns x0=buffer (0 on error), x1=byte count. */
.Los_read_proc:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x0, #OS_AT_FDCWD
    mov x1, x19
    mov x2, #0
    mov x3, #0
    mov x8, #SYS_OS_OPENAT
    svc #0
    tbnz x0, #63, .Los_rp_error
    mov x20, x0
    mov x0, #OS_PROT_BUF_BYTES
    bl lang_rt_alloc
    cbz x0, .Los_rp_close_error
    mov x21, x0
    mov x22, #0
.Los_rp_loop:
    mov x0, x20
    add x1, x21, x22
    mov x2, #OS_PROT_BUF_BYTES
    sub x2, x2, x22
    mov x8, #SYS_OS_READ
    svc #0
    tbnz x0, #63, .Los_rp_read_error
    cbz x0, .Los_rp_done
    add x22, x22, x0
    mov x1, #OS_PROT_BUF_BYTES
    cmp x22, x1
    b.lo .Los_rp_loop
.Los_rp_done:
    mov x0, x20
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x21
    mov x1, x22
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Los_rp_read_error:
    cmn x0, #4
    b.eq .Los_rp_loop
.Los_rp_close_error:
    mov x0, x20
    mov x8, #SYS_OS_CLOSE
    svc #0
.Los_rp_error:
    mov x0, #0
    mov x1, #0
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Internal: lookup NAME=VALUE in /proc/self/environ.
 * x0=name descriptor; returns x0=value ptr, x1=value len, x2=found. */
.Los_env_lookup:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    ldr x19, [x0]
    ldr x20, [x0, #8]
    LOAD_ADDR x0, .Lproc_environ
    bl .Los_read_proc
    cbz x0, .Los_env_none
    mov x21, x0
    mov x22, x1
    mov x23, #0
.Los_env_entry:
    cmp x23, x22
    b.hs .Los_env_none
    mov x24, x23
.Los_env_end:
    cmp x24, x22
    b.hs .Los_env_have_end
    ldrb w0, [x21, x24]
    cbz w0, .Los_env_have_end
    add x24, x24, #1
    b .Los_env_end
.Los_env_have_end:
    sub x0, x24, x23
    add x1, x20, #1
    cmp x0, x1
    b.lo .Los_env_next
    mov x9, #0
.Los_env_cmp:
    cmp x9, x20
    b.hs .Los_env_cmp_done
    add x10, x21, x23
    ldrb w11, [x10, x9]
    ldrb w12, [x19, x9]
    cmp w11, w12
    b.ne .Los_env_next
    add x9, x9, #1
    b .Los_env_cmp
.Los_env_cmp_done:
    add x10, x21, x23
    ldrb w11, [x10, x20]
    cmp w11, #61
    b.ne .Los_env_next
    add x0, x10, x20
    add x0, x0, #1
    sub x1, x24, x23
    sub x1, x1, x20
    sub x1, x1, #1
    mov x2, #1
    b .Los_env_done
.Los_env_next:
    add x23, x24, #1
    b .Los_env_entry
.Los_env_none:
    mov x0, #0
    mov x1, #0
    mov x2, #0
.Los_env_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

DEFUN lang_rt_os_args_count
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    LOAD_ADDR x0, .Lproc_cmdline
    bl .Los_read_proc
    cbz x0, .Los_argc_zero
    mov x2, #0
    mov x3, #0
.Los_argc_loop:
    cmp x2, x1
    b.hs .Los_argc_done
    ldrb w4, [x0, x2]
    cbnz w4, .Los_argc_next
    add x3, x3, #1
.Los_argc_next:
    add x2, x2, #1
    b .Los_argc_loop
.Los_argc_done:
    mov x0, x3
    ldp x29, x30, [sp], #16
    ret
.Los_argc_zero:
    mov x0, #0
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_args_count

DEFUN lang_rt_os_arg
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    tbnz x19, #63, .Los_arg_empty
    LOAD_ADDR x0, .Lproc_cmdline
    bl .Los_read_proc
    cbz x0, .Los_arg_empty
    mov x20, x0
    mov x21, x1
    mov x2, #0
    mov x3, #0
.Los_arg_find_start:
    cmp x3, x19
    b.eq .Los_arg_found
    cmp x2, x21
    b.hs .Los_arg_empty
    ldrb w4, [x20, x2]
    cbnz w4, .Los_arg_skip
    add x3, x3, #1
.Los_arg_skip:
    add x2, x2, #1
    b .Los_arg_find_start
.Los_arg_found:
    add x22, x20, x2
    mov x5, x2
.Los_arg_len:
    cmp x5, x21
    b.hs .Los_arg_have_len
    ldrb w4, [x20, x5]
    cbz w4, .Los_arg_have_len
    add x5, x5, #1
    b .Los_arg_len
.Los_arg_have_len:
    mov x0, x22
    sub x1, x5, x2
    bl .Los_make_desc
    b .Los_arg_done
.Los_arg_empty:
    mov x0, #0
    mov x1, #0
    bl .Los_make_desc
.Los_arg_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_arg

DEFUN lang_rt_os_env
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Los_env_lookup
    cbz x2, .Los_osenv_empty
    bl .Los_make_desc
    ldp x29, x30, [sp], #16
    ret
.Los_osenv_empty:
    mov x0, #0
    mov x1, #0
    bl .Los_make_desc
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_env

DEFUN lang_rt_os_env_exists
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Los_env_lookup
    mov x0, x2
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_env_exists

DEFUN lang_rt_os_exit
    b lang_rt_exit
ENDF lang_rt_os_exit

DEFUN lang_rt_os_cwd
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x0, #4096
    bl lang_rt_alloc
    cbz x0, .Los_cwd_empty
    mov x19, x0
    mov x0, x19
    mov x1, #4096
    mov x8, #SYS_OS_GETCWD
    svc #0
    cmp x0, #0
    b.le .Los_cwd_empty
    mov x1, x0
    sub x1, x1, #1
    mov x0, x19
    bl .Los_make_desc
    b .Los_cwd_done
.Los_cwd_empty:
    mov x0, #0
    mov x1, #0
    bl .Los_make_desc
.Los_cwd_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_cwd

DEFUN lang_rt_os_chdir
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Los_cstr_alloc
    mov x8, #SYS_OS_CHDIR
    svc #0
    cmp x0, #0
    b.le .Los_chdir_ret
    mov x0, #0
.Los_chdir_ret:
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_chdir

DEFUN lang_rt_os_file_exists
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Los_cstr_alloc
    mov x1, x0
    mov x0, #OS_AT_FDCWD
    mov x2, #0
    mov x3, #0
    mov x8, #SYS_OS_FACCESSAT
    svc #0
    cmp x0, #0
    cset x0, eq
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_file_exists

DEFUN lang_rt_os_file_read
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Los_cstr_alloc
    bl .Los_read_proc
    cbz x0, .Los_fr_empty
    bl .Los_make_desc
    ldp x29, x30, [sp], #16
    ret
.Los_fr_empty:
    mov x0, #0
    mov x1, #0
    bl .Los_make_desc
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_file_read

DEFUN lang_rt_os_file_remove
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Los_cstr_alloc
    mov x1, x0
    mov x0, #OS_AT_FDCWD
    mov x2, #0
    mov x8, #SYS_OS_UNLINK
    svc #0
    cmp x0, #0
    b.le .Los_frm_ret
    mov x0, #0
.Los_frm_ret:
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_file_remove

DEFUN lang_rt_os_file_append
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x20, x1
    bl .Los_cstr_alloc
    mov x19, x0
    mov x0, #OS_AT_FDCWD
    mov x1, x19
    mov x2, #OS_O_WRONLY_CREAT_APPEND
    mov x3, #OS_FILE_MODE_0644
    mov x8, #SYS_OS_OPENAT
    svc #0
    tbnz x0, #63, .Los_fa_ret
    mov x21, x0
    ldr x22, [x20]
    ldr x23, [x20, #8]
    mov x24, #0
.Los_fa_loop:
    cmp x24, x23
    b.hs .Los_fa_done
    mov x0, x21
    add x1, x22, x24
    sub x2, x23, x24
    mov x8, #SYS_OS_WRITE
    svc #0
    tbnz x0, #63, .Los_fa_werr
    cbz x0, .Los_fa_done
    add x24, x24, x0
    b .Los_fa_loop
.Los_fa_werr:
    cmn x0, #4
    b.eq .Los_fa_loop
    mov x19, x0
    mov x0, x21
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x19
    b .Los_fa_ret
.Los_fa_done:
    mov x0, x21
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x24
.Los_fa_ret:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_file_append

DEFUN lang_rt_os_file_size
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    bl .Los_cstr_alloc
    mov x19, x0
    mov x0, #OS_AT_FDCWD
    mov x1, x19
    mov x2, #0
    mov x3, #0
    mov x8, #SYS_OS_OPENAT
    svc #0
    tbnz x0, #63, .Los_fs_ret
    mov x20, x0
    mov x0, x20
    mov x1, #0
    mov x2, #2
    mov x8, #SYS_OS_LSEEK
    svc #0
    mov x19, x0
    mov x0, x20
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x19
.Los_fs_ret:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_file_size

DEFUN lang_rt_os_file_copy
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    mov x20, x1
    bl .Los_cstr_alloc
    mov x19, x0
    mov x0, x20
    bl .Los_cstr_alloc
    mov x20, x0
    mov x0, #OS_AT_FDCWD
    mov x1, x19
    mov x2, #0
    mov x3, #0
    mov x8, #SYS_OS_OPENAT
    svc #0
    tbnz x0, #63, .Los_fc_ret
    mov x21, x0
    mov x0, #OS_AT_FDCWD
    mov x1, x20
    mov x2, #OS_O_WRONLY_CREAT_TRUNC
    mov x3, #OS_FILE_MODE_0644
    mov x8, #SYS_OS_OPENAT
    svc #0
    tbnz x0, #63, .Los_fc_err_src
    mov x22, x0
    mov x0, #OS_PROT_BUF_BYTES
    bl lang_rt_alloc
    cbz x0, .Los_fc_oom
    mov x23, x0
    mov x24, #0
.Los_fc_read:
    mov x0, x21
    mov x1, x23
    mov x2, #OS_PROT_BUF_BYTES
    mov x8, #SYS_OS_READ
    svc #0
    tbnz x0, #63, .Los_fc_rerr
    cbz x0, .Los_fc_done
    mov x25, x0
    mov x26, #0
.Los_fc_write:
    cmp x26, x25
    b.hs .Los_fc_wrote
    mov x0, x22
    add x1, x23, x26
    sub x2, x25, x26
    mov x8, #SYS_OS_WRITE
    svc #0
    tbnz x0, #63, .Los_fc_werr
    cbz x0, .Los_fc_short
    add x26, x26, x0
    b .Los_fc_write
.Los_fc_werr:
    cmn x0, #4
    b.eq .Los_fc_write
    mov x27, x0
    b .Los_fc_close_both
.Los_fc_short:
    mov x27, #-5
    b .Los_fc_close_both
.Los_fc_wrote:
    add x24, x24, x25
    b .Los_fc_read
.Los_fc_rerr:
    cmn x0, #4
    b.eq .Los_fc_read
    mov x27, x0
    b .Los_fc_close_both
.Los_fc_oom:
    mov x27, #-12
    b .Los_fc_close_both
.Los_fc_done:
    mov x0, x21
    mov x8, #SYS_OS_CLOSE
    svc #0
    tbnz x0, #63, .Los_fc_close_dst
    mov x0, x22
    mov x8, #SYS_OS_CLOSE
    svc #0
    tbnz x0, #63, .Los_fc_ret
    mov x0, x24
    b .Los_fc_ret
.Los_fc_err_src:
    mov x27, x0
    mov x0, x21
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x27
    b .Los_fc_ret
.Los_fc_close_dst:
    mov x27, x0
    mov x0, x22
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x27
    b .Los_fc_ret
.Los_fc_close_both:
    mov x0, x21
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x22
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x27
.Los_fc_ret:
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_file_copy

DEFUN lang_rt_os_mkdir
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Los_cstr_alloc
    mov x1, x0
    mov x0, #OS_AT_FDCWD
    mov x2, #OS_FILE_MODE_0755
    mov x8, #SYS_OS_MKDIRAT
    svc #0
    cmp x0, #0
    b.le .Los_mk_ret
    mov x0, #0
.Los_mk_ret:
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_mkdir

DEFUN lang_rt_os_rmdir
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Los_cstr_alloc
    mov x1, x0
    mov x0, #OS_AT_FDCWD
    mov x2, #OS_AT_REMOVEDIR
    mov x8, #SYS_OS_UNLINK
    svc #0
    cmp x0, #0
    b.le .Los_rmd_ret
    mov x0, #0
.Los_rmd_ret:
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_rmdir

DEFUN lang_rt_os_rename
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x20, x1
    bl .Los_cstr_alloc
    mov x19, x0
    mov x0, x20
    bl .Los_cstr_alloc
    mov x3, x0
    mov x1, x19
    mov x0, #OS_AT_FDCWD
    mov x2, #OS_AT_FDCWD
    mov x8, #SYS_OS_RENAMEAT
    svc #0
    cmp x0, #0
    b.le .Los_rn_ret
    mov x0, #0
.Los_rn_ret:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_rename

DEFUN lang_rt_os_dir_exists
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    bl .Los_cstr_alloc
    mov x1, x0
    mov x0, #OS_AT_FDCWD
    mov x2, #0x4000
    movk x2, #0x8, lsl #16
    mov x3, #0
    mov x8, #SYS_OS_OPENAT
    svc #0
    tbnz x0, #63, .Los_de_no
    mov x19, x0
    mov x0, x19
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, #1
    b .Los_de_ret
.Los_de_no:
    mov x0, #0
.Los_de_ret:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_dir_exists

DEFUN lang_rt_os_file_write
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x20, x1
    bl .Los_cstr_alloc
    mov x19, x0
    mov x0, #OS_AT_FDCWD
    mov x1, x19
    mov x2, #OS_O_WRONLY_CREAT_TRUNC
    mov x3, #OS_FILE_MODE_0644
    mov x8, #SYS_OS_OPENAT
    svc #0
    tbnz x0, #63, .Los_fw_ret
    mov x21, x0
    ldr x22, [x20]
    ldr x23, [x20, #8]
    mov x24, #0
.Los_fw_loop:
    cmp x24, x23
    b.hs .Los_fw_done
    mov x0, x21
    add x1, x22, x24
    sub x2, x23, x24
    mov x8, #SYS_OS_WRITE
    svc #0
    tbnz x0, #63, .Los_fw_werr
    cbz x0, .Los_fw_done
    add x24, x24, x0
    b .Los_fw_loop
.Los_fw_werr:
    cmn x0, #4
    b.eq .Los_fw_loop
    mov x19, x0
    mov x0, x21
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x19
    b .Los_fw_ret
.Los_fw_done:
    mov x0, x21
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x24
.Los_fw_ret:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_file_write

DEFUN lang_rt_os_wall_time_secs
    sub sp, sp, #16
    mov x0, #0
    mov x1, sp
    mov x8, #SYS_CLOCK_GETTIME
    svc #0
    tbnz x0, #63, .Los_wt_secs_ret
    ldr x0, [sp]
.Los_wt_secs_ret:
    add sp, sp, #16
    ret
ENDF lang_rt_os_wall_time_secs

DEFUN lang_rt_os_wall_time_ns
    sub sp, sp, #16
    mov x0, #0
    mov x1, sp
    mov x8, #SYS_CLOCK_GETTIME
    svc #0
    tbnz x0, #63, .Los_wt_ns_ret
    ldr x0, [sp]
    ldr x1, =1000000000
    mul x0, x0, x1
    ldr x2, [sp, #8]
    add x0, x0, x2
.Los_wt_ns_ret:
    add sp, sp, #16
    ret
ENDF lang_rt_os_wall_time_ns

/* Internal: encode struct stat as packed 40-byte result.
 * x0 = statbuf, x1 = status; returns descriptor pointer in x0. */
.Los_stat_emit:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x0, #40
    bl lang_rt_alloc
    cbz x0, .Los_stat_oom
    mov x21, x0
    cbnz x20, .Los_stat_err
    str wzr, [x21]
    ldr w22, [x19, #16]
    mov w10, #0xf000
    and w23, w22, w10
    mov w24, #0
    mov w10, #0x8000
    cmp w23, w10
    b.ne .Los_stat_k2
    mov w24, #1
    b .Los_stat_kdone
.Los_stat_k2:
    mov w10, #0x4000
    cmp w23, w10
    b.ne .Los_stat_k3
    mov w24, #2
    b .Los_stat_kdone
.Los_stat_k3:
    mov w10, #0xa000
    cmp w23, w10
    b.ne .Los_stat_k4
    mov w24, #3
    b .Los_stat_kdone
.Los_stat_k4:
    mov w10, #0x1000
    cmp w23, w10
    b.ne .Los_stat_k5
    mov w24, #4
    b .Los_stat_kdone
.Los_stat_k5:
    mov w10, #0xc000
    cmp w23, w10
    b.ne .Los_stat_k6
    mov w24, #5
    b .Los_stat_kdone
.Los_stat_k6:
    mov w10, #0x2000
    cmp w23, w10
    b.ne .Los_stat_k7
    mov w24, #6
    b .Los_stat_kdone
.Los_stat_k7:
    mov w10, #0x6000
    cmp w23, w10
    b.ne .Los_stat_kdone
    mov w24, #7
.Los_stat_kdone:
    str w24, [x21, #4]
    mov w10, #0xfff
    and w10, w22, w10
    str w10, [x21, #8]
    ldr w10, [x19, #24]
    str w10, [x21, #12]
    ldr w10, [x19, #28]
    str w10, [x21, #16]
    ldr w10, [x19, #20]
    str w10, [x21, #20]
    ldr x10, [x19, #48]
    str x10, [x21, #24]
    ldr x10, [x19, #88]
    str x10, [x21, #32]
    b .Los_stat_desc
.Los_stat_err:
    str w20, [x21]
    str wzr, [x21, #4]
    str wzr, [x21, #8]
    str wzr, [x21, #12]
    str wzr, [x21, #16]
    str wzr, [x21, #20]
    str xzr, [x21, #24]
    str xzr, [x21, #32]
.Los_stat_desc:
    mov x0, x21
    mov x1, #40
    bl .Los_make_desc
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Los_stat_oom:
    LOAD_ADDR x0, .Lmsg_oom
    bl lang_rt_fatal
    b .

DEFUN lang_rt_os_fd_open
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov w19, w1
    mov w2, #0xffffffc0
    and w2, w19, w2
    cbnz w2, .Laf_fdo_bad
    and w2, w19, #3
    cmp w2, #1
    b.ne .Laf_fdo_w
    mov w20, #0
    b .Laf_fdo_acc
.Laf_fdo_w:
    cmp w2, #2
    b.ne .Laf_fdo_rw
    mov w20, #1
    b .Laf_fdo_acc
.Laf_fdo_rw:
    cmp w2, #3
    b.ne .Laf_fdo_bad
    mov w20, #2
.Laf_fdo_acc:
    mov w2, #0x80000
    orr w20, w20, w2
    tst w19, #4
    beq .Laf_fdo_nc
    orr w20, w20, #64
.Laf_fdo_nc:
    tst w19, #8
    beq .Laf_fdo_nt
    mov w2, #512
    orr w20, w20, w2
.Laf_fdo_nt:
    tst w19, #16
    beq .Laf_fdo_na
    mov w2, #1024
    orr w20, w20, w2
.Laf_fdo_na:
    tst w19, #32
    beq .Laf_fdo_ne
    mov w2, #128
    orr w20, w20, w2
.Laf_fdo_ne:
    bl .Los_cstr_alloc
    mov x1, x0
    mov x0, #OS_AT_FDCWD
    mov w2, w20
    mov x3, #OS_FILE_MODE_0644
    mov x8, #SYS_OS_OPENAT
    svc #0
    b .Laf_fdo_ret
.Laf_fdo_bad:
    mov x0, #-22
.Laf_fdo_ret:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_fd_open

DEFUN lang_rt_os_fd_read
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    sxtw x19, w0
    sxtw x20, w1
    cmp x20, #0
    b.lt .Laf_fdr_bad
    mov x9, #1
    lsl x9, x9, #24
    cmp x20, x9
    b.gt .Laf_fdr_bad
    add x0, x20, #4
    bl lang_rt_alloc
    cbz x0, .Laf_fdr_oom
    mov x21, x0
.Laf_fdr_retry:
    mov x0, x19
    add x1, x21, #4
    mov x2, x20
    mov x8, #SYS_OS_READ
    svc #0
    cmn x0, #4
    b.eq .Laf_fdr_retry
    tbnz x0, #63, .Laf_fdr_err
    str w0, [x21]
    add x1, x0, #4
    mov x0, x21
    bl .Los_make_desc
    b .Laf_fdr_ret
.Laf_fdr_err:
    str w0, [x21]
    mov x0, x21
    mov x1, #4
    bl .Los_make_desc
    b .Laf_fdr_ret
.Laf_fdr_bad:
    mov x0, #4
    bl lang_rt_alloc
    cbz x0, .Laf_fdr_oom
    mov w1, #-22
    str w1, [x0]
    mov x1, #4
    bl .Los_make_desc
    b .Laf_fdr_ret
.Laf_fdr_oom:
    LOAD_ADDR x0, .Lmsg_oom
    bl lang_rt_fatal
    b .
.Laf_fdr_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_fd_read

DEFUN lang_rt_os_fd_write
    sxtw x0, w0
    ldr x9, [x1]
    ldr x2, [x1, #8]
    mov x1, x9
.Laf_fdw_retry:
    mov x8, #SYS_OS_WRITE
    svc #0
    cmn x0, #4
    b.eq .Laf_fdw_retry
    ret
ENDF lang_rt_os_fd_write

DEFUN lang_rt_os_fd_seek_set
    sxtw x9, w0
    mov x10, x1
    mov x11, #0
    b .Laf_fds_common
ENDF lang_rt_os_fd_seek_set

DEFUN lang_rt_os_fd_seek_cur
    sxtw x9, w0
    mov x10, x1
    mov x11, #1
    b .Laf_fds_common
ENDF lang_rt_os_fd_seek_cur

DEFUN lang_rt_os_fd_seek_end
    sxtw x9, w0
    mov x10, x1
    mov x11, #2
.Laf_fds_common:
    mov x0, x9
    mov x1, x10
    mov x2, x11
.Laf_fds_retry:
    mov x8, #SYS_OS_LSEEK
    svc #0
    cmn x0, #4
    b.eq .Laf_fds_retry
    ret
ENDF lang_rt_os_fd_seek_end

DEFUN lang_rt_os_fd_close
    sxtw x0, w0
    mov x8, #SYS_OS_CLOSE
    svc #0
    cmp x0, #0
    b.lt .Laf_fdc_ret
    mov x0, #0
.Laf_fdc_ret:
    ret
ENDF lang_rt_os_fd_close

DEFUN lang_rt_os_fd_stat
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #144
    sxtw x0, w0
    mov x1, sp
    mov x8, #SYS_OS_FSTAT
    svc #0
    mov x1, x0
    mov x0, sp
    bl .Los_stat_emit
    add sp, sp, #144
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_fd_stat

DEFUN lang_rt_os_stat
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #144
    bl .Los_cstr_alloc
    mov x1, x0
    mov x0, #OS_AT_FDCWD
    mov x2, sp
    mov x3, #0
    mov x8, #SYS_OS_NEWFSTATAT
    svc #0
    mov x1, x0
    mov x0, sp
    bl .Los_stat_emit
    add sp, sp, #144
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_stat

DEFUN lang_rt_os_lstat
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #144
    bl .Los_cstr_alloc
    mov x1, x0
    mov x0, #OS_AT_FDCWD
    mov x2, sp
    mov x3, #OS_AT_SYMLINK_NOFOLLOW
    mov x8, #SYS_OS_NEWFSTATAT
    svc #0
    mov x1, x0
    mov x0, sp
    bl .Los_stat_emit
    add sp, sp, #144
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_lstat

DEFUN lang_rt_os_fd_truncate
    sxtw x0, w0
.Laf_fdt_retry:
    mov x8, #SYS_OS_FTRUNCATE
    svc #0
    cmn x0, #4
    b.eq .Laf_fdt_retry
    cmp x0, #0
    b.lt .Laf_fdt_ret
    mov x0, #0
.Laf_fdt_ret:
    ret
ENDF lang_rt_os_fd_truncate

DEFUN lang_rt_os_truncate
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x1
    bl .Los_cstr_alloc
    mov x1, x19
.Laf_tr_retry:
    mov x8, #SYS_OS_TRUNCATE
    svc #0
    cmn x0, #4
    b.eq .Laf_tr_retry
    cmp x0, #0
    b.lt .Laf_tr_ret
    mov x0, #0
.Laf_tr_ret:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_truncate

DEFUN lang_rt_os_chmod
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov w19, w1
    bl .Los_cstr_alloc
    mov x1, x0
    mov x0, #OS_AT_FDCWD
    mov w2, w19
    mov x3, #0
    mov x8, #SYS_OS_FCHMODAT
    svc #0
    cmp x0, #0
    b.lt .Laf_ch_ret
    mov x0, #0
.Laf_ch_ret:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_chmod

DEFUN lang_rt_os_fchmod
    sxtw x0, w0
    mov w1, w1
    mov x8, #SYS_OS_FCHMOD
    svc #0
    cmp x0, #0
    b.lt .Laf_fch_ret
    mov x0, #0
.Laf_fch_ret:
    ret
ENDF lang_rt_os_fchmod

DEFUN lang_rt_os_symlink
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x1
    bl .Los_cstr_alloc
    mov x20, x0
    mov x0, x19
    bl .Los_cstr_alloc
    mov x2, x0
    mov x0, x20
    mov x1, #OS_AT_FDCWD
    mov x8, #SYS_OS_SYMLINKAT
    svc #0
    cmp x0, #0
    b.lt .Laf_sym_ret
    mov x0, #0
.Laf_sym_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_symlink

DEFUN lang_rt_os_readlink
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    bl .Los_cstr_alloc
    mov x19, x0
    mov x0, #4100
    bl lang_rt_alloc
    cbz x0, .Laf_rl_oom
    mov x20, x0
.Laf_rl_retry:
    mov x0, #OS_AT_FDCWD
    mov x1, x19
    add x2, x20, #4
    mov x3, #4096
    mov x8, #SYS_OS_READLINKAT
    svc #0
    cmn x0, #4
    b.eq .Laf_rl_retry
    tbnz x0, #63, .Laf_rl_err
    str w0, [x20]
    add x1, x0, #4
    mov x0, x20
    bl .Los_make_desc
    b .Laf_rl_ret
.Laf_rl_err:
    str w0, [x20]
    mov x0, x20
    mov x1, #4
    bl .Los_make_desc
    b .Laf_rl_ret
.Laf_rl_oom:
    LOAD_ADDR x0, .Lmsg_oom
    bl lang_rt_fatal
    b .
.Laf_rl_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_readlink

DEFUN lang_rt_os_pipe
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #16
    mov x0, sp
    mov x1, #OS_O_CLOEXEC
    mov x8, #SYS_OS_PIPE2
    svc #0
    tbnz x0, #63, .Laf_pi_ret
    ldr w1, [sp]
    ldr w2, [sp, #4]
    lsl x1, x1, #32
    orr x0, x1, x2
.Laf_pi_ret:
    add sp, sp, #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_pipe

DEFUN lang_rt_os_list_dir
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    bl .Los_cstr_alloc
    mov x1, x0
    mov x0, #OS_AT_FDCWD
    mov w2, #0x4000
    movk w2, #0x8, lsl #16
    mov x3, #0
    mov x8, #SYS_OS_OPENAT
    svc #0
    tbnz x0, #63, .Laf_ld_open_err
    mov x19, x0
    mov x0, #32768
    bl lang_rt_alloc
    cbz x0, .Laf_ld_oom
    mov x20, x0
    mov w0, #4
    movk w0, #4, lsl #16
    bl lang_rt_alloc
    cbz x0, .Laf_ld_oom
    mov x21, x0
    mov x22, #4
.Laf_ld_get:
    mov x0, x19
    mov x1, x20
    mov x2, #32768
    mov x8, #SYS_OS_GETDENTS64
    svc #0
    cmn x0, #4
    b.eq .Laf_ld_get
    tbnz x0, #63, .Laf_ld_read_err
    cbz x0, .Laf_ld_done
    mov x23, x0
    mov x24, x20
.Laf_ld_rec:
    cbz x23, .Laf_ld_get
    cmp x23, #19
    b.lo .Laf_ld_eio
    ldrh w25, [x24, #16]
    cmp x25, #19
    b.lo .Laf_ld_eio
    cmp x25, x23
    b.hi .Laf_ld_eio
    add x26, x24, #19
    ldrb w8, [x26]
    cmp w8, #46
    b.ne .Laf_ld_copy
    ldrb w8, [x26, #1]
    cbz w8, .Laf_ld_next
    cmp w8, #46
    b.ne .Laf_ld_copy
    ldrb w8, [x26, #2]
    cbz w8, .Laf_ld_next
.Laf_ld_copy:
    sub x27, x25, #19
    mov x9, #0
.Laf_ld_scan:
    cmp x9, x27
    b.hs .Laf_ld_eio
    ldrb w8, [x26, x9]
    cbz w8, .Laf_ld_found
    add x9, x9, #1
    b .Laf_ld_scan
.Laf_ld_found:
    mov x27, x9
    add x8, x22, x27
    add x8, x8, #1
    mov x10, #4
    lsl x10, x10, #16
    add x10, x10, #4
    cmp x8, x10
    b.gt .Laf_ld_e2big
    mov x10, #0
.Laf_ld_cp:
    cmp x10, x27
    b.hs .Laf_ld_cpdone
    ldrb w8, [x26, x10]
    strb w8, [x21, x22]
    add x22, x22, #1
    add x10, x10, #1
    b .Laf_ld_cp
.Laf_ld_cpdone:
    strb wzr, [x21, x22]
    add x22, x22, #1
.Laf_ld_next:
    add x24, x24, x25
    sub x23, x23, x25
    b .Laf_ld_rec
.Laf_ld_done:
    mov x0, x19
    mov x8, #SYS_OS_CLOSE
    svc #0
    tbnz x0, #63, .Laf_ld_close_err
    str wzr, [x21]
    mov x0, x21
    mov x1, x22
    bl .Los_make_desc
    b .Laf_ld_ret
.Laf_ld_close_err:
    str w0, [x21]
    mov x0, x21
    mov x1, #4
    bl .Los_make_desc
    b .Laf_ld_ret
.Laf_ld_read_err:
    mov x28, x0
    b .Laf_ld_fail_close
.Laf_ld_eio:
    mov x28, #-5
    b .Laf_ld_fail_close
.Laf_ld_e2big:
    mov x28, #-7
.Laf_ld_fail_close:
    mov x0, x19
    mov x8, #SYS_OS_CLOSE
    svc #0
    str w28, [x21]
    mov x0, x21
    mov x1, #4
    bl .Los_make_desc
    b .Laf_ld_ret
.Laf_ld_open_err:
    mov x19, x0
    mov x0, #4
    bl lang_rt_alloc
    cbz x0, .Laf_ld_oom
    str w19, [x0]
    mov x1, #4
    bl .Los_make_desc
    b .Laf_ld_ret
.Laf_ld_oom:
    LOAD_ADDR x0, .Lmsg_oom
    bl lang_rt_fatal
    b .
.Laf_ld_ret:
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_list_dir

DEFUN lang_rt_os_env_raw
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    LOAD_ADDR x0, .Lproc_environ
    bl .Los_read_proc
    cbz x0, .Laf_er_empty
    bl .Los_make_desc
    b .Laf_er_ret
.Laf_er_empty:
    mov x0, #0
    mov x1, #0
    bl .Los_make_desc
.Laf_er_ret:
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_env_raw

DEFUN lang_rt_os_spawn
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    ldr x21, [x20, #8]
    mov x9, #1
    lsl x9, x9, #32
    cmp x21, x9
    b.hs .Laf_sp_bad
    add x0, x21, #28
    bl lang_rt_alloc
    cbz x0, .Laf_sp_oom
    mov x22, x0
    mov w1, #-1
    str w1, [x22]
    str w1, [x22, #4]
    str w1, [x22, #8]
    str wzr, [x22, #12]
    str w21, [x22, #16]
    str wzr, [x22, #20]
    str wzr, [x22, #24]
    cbz x21, .Laf_sp_copy_done
    add x0, x22, #28
    ldr x1, [x20]
    mov x2, x21
    bl lang_rt_memcpy
.Laf_sp_copy_done:
    mov x0, #16
    bl lang_rt_alloc
    cbz x0, .Laf_sp_oom
    str x22, [x0]
    add x1, x21, #28
    str x1, [x0, #8]
    mov x1, x0
    mov x0, x19
    bl lang_rt_os_spawn_ex
    b .Laf_sp_ret
.Laf_sp_bad:
    mov x0, #-22
    b .Laf_sp_ret
.Laf_sp_oom:
    mov x0, #-12
.Laf_sp_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_spawn

DEFUN lang_rt_os_spawn_ex
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    sub sp, sp, #272
    mov x19, x0
    mov x20, x1
    str xzr, [sp, #48]
    str xzr, [sp, #56]
    str xzr, [sp, #64]
    str xzr, [sp, #72]
    str xzr, [sp, #80]
    ldr x22, [x20, #8]
    cmp x22, #28
    b.lo .Laf_se_einval
    ldr x21, [x20]
    str x21, [sp, #8]
    str x22, [sp, #16]
    ldr w0, [x21]
    sxtw x0, w0
    str x0, [sp, #24]
    ldr w0, [x21, #4]
    sxtw x0, w0
    str x0, [sp, #32]
    ldr w0, [x21, #8]
    sxtw x0, w0
    str x0, [sp, #40]
    ldr w0, [x21, #12]
    str x0, [sp, #88]
    ldr w0, [x21, #16]
    str x0, [sp, #104]
    ldr w0, [x21, #20]
    str x0, [sp, #96]
    ldr w0, [x21, #24]
    cmp x0, #1
    b.hi .Laf_se_einval
    str x0, [sp, #112]
    mov x9, #-1
    ldr x0, [sp, #24]
    cmp x0, x9
    b.lt .Laf_se_einval
    ldr x0, [sp, #32]
    cmp x0, x9
    b.lt .Laf_se_einval
    ldr x0, [sp, #40]
    cmp x0, x9
    b.lt .Laf_se_einval
    ldr x0, [sp, #88]
    ldr x1, [sp, #96]
    add x0, x0, x1
    ldr x1, [sp, #104]
    add x0, x0, x1
    add x0, x0, #28
    cmp x0, x22
    b.ne .Laf_se_einval
    mov x0, x19
    bl .Los_cstr_alloc
    str x0, [sp, #0]
    mov x0, #28
    str x0, [sp, #144]
    ldr x0, [sp, #88]
    cbz x0, .Laf_se_no_cwd
    ldr x1, [sp, #8]
    ldr x2, [sp, #144]
    add x1, x1, x2
    mov x2, x0
    mov x3, #0
.Laf_se_cwd_v:
    cmp x3, x2
    b.hs .Laf_se_cwd_vok
    ldrb w4, [x1, x3]
    cbz w4, .Laf_se_einval
    add x3, x3, #1
    b .Laf_se_cwd_v
.Laf_se_cwd_vok:
    add x0, x2, #1
    bl lang_rt_alloc
    cbz x0, .Laf_se_oom
    str x0, [sp, #48]
    ldr x1, [sp, #8]
    ldr x2, [sp, #144]
    add x1, x1, x2
    ldr x2, [sp, #88]
    bl lang_rt_memcpy
    ldr x0, [sp, #48]
    ldr x1, [sp, #88]
    strb wzr, [x0, x1]
    ldr x0, [sp, #144]
    add x0, x0, x1
    str x0, [sp, #144]
.Laf_se_no_cwd:
    ldr x0, [sp, #112]
    cmp x0, #1
    b.ne .Laf_se_env_inherit
    ldr x0, [sp, #96]
    add x0, x0, #1
    bl lang_rt_alloc
    cbz x0, .Laf_se_oom
    str x0, [sp, #56]
    ldr x2, [sp, #96]
    cbz x2, .Laf_se_env_present_nocp
    ldr x1, [sp, #8]
    ldr x9, [sp, #144]
    add x1, x1, x9
    bl lang_rt_memcpy
.Laf_se_env_present_nocp:
    ldr x0, [sp, #56]
    ldr x1, [sp, #96]
    strb wzr, [x0, x1]
    str x1, [sp, #160]
    b .Laf_se_env_build
.Laf_se_env_inherit:
    LOAD_ADDR x0, .Lproc_environ
    bl .Los_read_proc
    cbz x0, .Laf_se_env_empty
    mov x9, #262144
    cmp x1, x9
    b.lo .Laf_se_env_fit
    sub x1, x9, #1
.Laf_se_env_fit:
    str x0, [sp, #56]
    str x1, [sp, #160]
    strb wzr, [x0, x1]
    b .Laf_se_env_build
.Laf_se_env_empty:
    mov x0, #1
    bl lang_rt_alloc
    cbz x0, .Laf_se_oom
    strb wzr, [x0]
    str x0, [sp, #56]
    str xzr, [sp, #160]
.Laf_se_env_build:
    ldr x19, [sp, #56]
    ldr x20, [sp, #160]
    mov x21, #0
    mov x22, #0
.Laf_se_eb_loop:
    cmp x21, x20
    b.hs .Laf_se_eb_counted
    ldrb w0, [x19, x21]
    cbnz w0, .Laf_se_eb_entry
    add x21, x21, #1
    b .Laf_se_eb_loop
.Laf_se_eb_entry:
    mov x23, x21
    mov x24, #0
.Laf_se_eb_scan:
    cmp x21, x20
    b.hs .Laf_se_eb_end
    ldrb w0, [x19, x21]
    cbz w0, .Laf_se_eb_end
    cmp w0, #61
    b.ne .Laf_se_eb_nextc
    cmp x21, x23
    b.ne .Laf_se_eb_has_eq
    ldr x0, [sp, #112]
    cmp x0, #1
    b.eq .Laf_se_einval
    b .Laf_se_eb_nextc
.Laf_se_eb_has_eq:
    mov x24, #1
.Laf_se_eb_nextc:
    add x21, x21, #1
    b .Laf_se_eb_scan
.Laf_se_eb_end:
    cbnz x24, .Laf_se_eb_ok
    ldr x0, [sp, #112]
    cmp x0, #1
    b.eq .Laf_se_einval
.Laf_se_eb_ok:
    add x22, x22, #1
    cmp x21, x20
    b.hs .Laf_se_eb_loop
    add x21, x21, #1
    b .Laf_se_eb_loop
.Laf_se_eb_counted:
    str x22, [sp, #152]
    add x0, x22, #1
    lsl x0, x0, #3
    bl lang_rt_alloc
    cbz x0, .Laf_se_oom
    str x0, [sp, #64]
    ldr x19, [sp, #56]
    ldr x20, [sp, #160]
    mov x21, #0
    mov x22, #0
    ldr x23, [sp, #64]
.Laf_se_ef_loop:
    cmp x21, x20
    b.hs .Laf_se_ef_done
    ldrb w0, [x19, x21]
    cbnz w0, .Laf_se_ef_entry
    add x21, x21, #1
    b .Laf_se_ef_loop
.Laf_se_ef_entry:
    add x0, x19, x21
    str x0, [x23, x22, lsl #3]
    add x22, x22, #1
.Laf_se_ef_scan:
    cmp x21, x20
    b.hs .Laf_se_ef_done
    ldrb w0, [x19, x21]
    cbz w0, .Laf_se_ef_nul
    add x21, x21, #1
    b .Laf_se_ef_scan
.Laf_se_ef_nul:
    add x21, x21, #1
    b .Laf_se_ef_loop
.Laf_se_ef_done:
    str xzr, [x23, x22, lsl #3]
    ldr x0, [sp, #96]
    ldr x1, [sp, #144]
    add x1, x1, x0
    str x1, [sp, #144]
    ldr x0, [sp, #104]
    add x0, x0, #1
    bl lang_rt_alloc
    cbz x0, .Laf_se_oom
    str x0, [sp, #80]
    ldr x2, [sp, #104]
    cbz x2, .Laf_se_args_nocp
    ldr x1, [sp, #8]
    ldr x9, [sp, #144]
    add x1, x1, x9
    bl lang_rt_memcpy
.Laf_se_args_nocp:
    ldr x0, [sp, #80]
    ldr x1, [sp, #104]
    strb wzr, [x0, x1]
    ldr x19, [sp, #80]
    ldr x20, [sp, #104]
    mov x21, #0
    mov x22, #1
.Laf_se_ac_loop:
    cmp x21, x20
    b.hs .Laf_se_ac_done
    add x22, x22, #1
.Laf_se_ac_scan:
    cmp x21, x20
    b.hs .Laf_se_ac_done
    ldrb w0, [x19, x21]
    cbz w0, .Laf_se_ac_nul
    add x21, x21, #1
    b .Laf_se_ac_scan
.Laf_se_ac_nul:
    add x21, x21, #1
    b .Laf_se_ac_loop
.Laf_se_ac_done:
    add x0, x22, #1
    lsl x0, x0, #3
    bl lang_rt_alloc
    cbz x0, .Laf_se_oom
    str x0, [sp, #72]
    ldr x1, [sp, #0]
    str x1, [x0]
    ldr x19, [sp, #80]
    ldr x20, [sp, #104]
    mov x21, #0
    mov x22, #1
    ldr x23, [sp, #72]
.Laf_se_af_loop:
    cmp x21, x20
    b.hs .Laf_se_af_done
    add x0, x19, x21
    str x0, [x23, x22, lsl #3]
    add x22, x22, #1
.Laf_se_af_scan:
    cmp x21, x20
    b.hs .Laf_se_af_done
    ldrb w0, [x19, x21]
    cbz w0, .Laf_se_af_nul
    add x21, x21, #1
    b .Laf_se_af_scan
.Laf_se_af_nul:
    add x21, x21, #1
    b .Laf_se_af_loop
.Laf_se_af_done:
    ldr x23, [sp, #72]
    str xzr, [x23, x22, lsl #3]
    add x0, sp, #120
    mov x1, #OS_O_CLOEXEC
    mov x8, #SYS_OS_PIPE2
    svc #0
    tbnz x0, #63, .Laf_se_ret
    ldr w1, [sp, #120]
    ldr w2, [sp, #124]
    ldr x0, [sp, #24]
    cmp x0, #0
    b.lt .Laf_se_chk2
    cmp w0, w1
    b.eq .Laf_se_collide
    cmp w0, w2
    b.eq .Laf_se_collide
.Laf_se_chk2:
    ldr x0, [sp, #32]
    cmp x0, #0
    b.lt .Laf_se_chk3
    cmp w0, w1
    b.eq .Laf_se_collide
    cmp w0, w2
    b.eq .Laf_se_collide
.Laf_se_chk3:
    ldr x0, [sp, #40]
    cmp x0, #0
    b.lt .Laf_se_chk_done
    cmp w0, w1
    b.eq .Laf_se_collide
    cmp w0, w2
    b.eq .Laf_se_collide
    b .Laf_se_chk_done
.Laf_se_collide:
    ldr w0, [sp, #120]
    mov x8, #SYS_OS_CLOSE
    svc #0
    ldr w0, [sp, #124]
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, #-9
    b .Laf_se_ret
.Laf_se_chk_done:
    mov x0, #17
    mov x1, #0
    mov x2, #0
    mov x3, #0
    mov x4, #0
    mov x8, #SYS_CLONE
    svc #0
    tbnz x0, #63, .Laf_se_clone_err
    cbz x0, .Laf_se_child
    str x0, [sp, #128]
    ldr w0, [sp, #124]
    mov x8, #SYS_OS_CLOSE
    svc #0
.Laf_se_read_retry:
    ldr w0, [sp, #120]
    add x1, sp, #136
    mov x2, #4
    mov x8, #SYS_OS_READ
    svc #0
    cmn x0, #4
    b.eq .Laf_se_read_retry
    mov x23, x0
    ldr w0, [sp, #120]
    mov x8, #SYS_OS_CLOSE
    svc #0
    cmp x23, #4
    b.eq .Laf_se_child_failed
    cmp x23, #0
    b.lt .Laf_se_read_failed
    ldr x0, [sp, #128]
    b .Laf_se_ret
.Laf_se_child_failed:
    ldrsw x23, [sp, #136]
    ldr x0, [sp, #128]
    add x1, sp, #136
    mov x2, #0
    mov x3, #0
    mov x8, #SYS_OS_WAIT4
    svc #0
    neg w0, w23
    sxtw x0, w0
    b .Laf_se_ret
.Laf_se_read_failed:
    ldr x0, [sp, #128]
    add x1, sp, #136
    mov x2, #0
    mov x3, #0
    mov x8, #SYS_OS_WAIT4
    svc #0
    mov x0, x23
    b .Laf_se_ret
.Laf_se_clone_err:
    mov x23, x0
    ldr w0, [sp, #120]
    mov x8, #SYS_OS_CLOSE
    svc #0
    ldr w0, [sp, #124]
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x23
    b .Laf_se_ret
.Laf_se_child:
    ldr w0, [sp, #120]
    mov x8, #SYS_OS_CLOSE
    svc #0
    ldr x0, [sp, #48]
    cbz x0, .Laf_se_child_redir
    mov x8, #SYS_OS_CHDIR
    svc #0
    tbnz x0, #63, .Laf_se_child_fail
.Laf_se_child_redir:
    ldr x0, [sp, #24]
    cmp x0, #0
    b.lt .Laf_se_child_stdout
    mov x1, #0
    cmp x0, x1
    b.eq .Laf_se_child_stdout
    mov x2, #0
    mov x8, #SYS_OS_DUP3
    svc #0
    tbnz x0, #63, .Laf_se_child_fail
.Laf_se_child_stdout:
    ldr x0, [sp, #32]
    cmp x0, #0
    b.lt .Laf_se_child_stderr
    mov x1, #1
    cmp x0, x1
    b.eq .Laf_se_child_stderr
    mov x2, #0
    mov x8, #SYS_OS_DUP3
    svc #0
    tbnz x0, #63, .Laf_se_child_fail
.Laf_se_child_stderr:
    ldr x0, [sp, #40]
    cmp x0, #0
    b.lt .Laf_se_child_exec
    mov x1, #2
    cmp x0, x1
    b.eq .Laf_se_child_exec
    mov x2, #0
    mov x8, #SYS_OS_DUP3
    svc #0
    tbnz x0, #63, .Laf_se_child_fail
.Laf_se_child_exec:
    ldr x0, [sp, #0]
    ldr x1, [sp, #72]
    ldr x2, [sp, #64]
    mov x8, #SYS_OS_EXECVE
    svc #0
.Laf_se_child_fail:
    neg w0, w0
    str w0, [sp, #136]
    ldr w0, [sp, #124]
    add x1, sp, #136
    mov x2, #4
    mov x8, #SYS_OS_WRITE
    svc #0
    ldr w0, [sp, #124]
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, #127
    mov x8, #SYS_EXIT_GROUP
    svc #0
    b .
.Laf_se_einval:
    mov x0, #-22
    b .Laf_se_ret
.Laf_se_oom:
    mov x0, #-12
.Laf_se_ret:
    add sp, sp, #272
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_spawn_ex

/* ---------------------------------------------------------------------- */
/* IPv4 numeric socket surface (AF_INET only, nonblocking, close-on-exec, */
/* SO_REUSEADDR; bounded timeouts).                                       */
/* ---------------------------------------------------------------------- */

.Lnet_desc_oom:
    LOAD_ADDR x0, .Lmsg_oom
    bl lang_rt_fatal
    b .

/* Internal: build a 4-byte status descriptor. w0 = status -> x0 = desc. */
.Lnet_err_desc:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov w19, w0
    mov x0, #4
    bl lang_rt_alloc
    cbz x0, .Lnet_desc_oom
    str w19, [x0]
    mov x1, #4
    bl .Los_make_desc
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Internal: monotonic deadline for timeout_ms in w0 -> x0 deadline ns. */
.Lnet_deadline:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    sub sp, sp, #16
    mov w19, w0
    mov x0, #1
    mov x1, sp
    mov x8, #SYS_CLOCK_GETTIME
    svc #0
    tbnz x0, #63, .Lnd_ret
    ldr x1, [sp]
    ldr x2, [sp, #8]
    ldr x3, =1000000000
    mul x1, x1, x3
    add x1, x1, x2
    sxtw x4, w19
    ldr x5, =1000000
    mul x4, x4, x5
    add x0, x1, x4
.Lnd_ret:
    add sp, sp, #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Internal: wait for events on fd until deadline.
 * w0 = fd, w1 = events, x2 = deadline_ns.
 * Returns x0 = 0 ready, -ETIMEDOUT on expiry, or negative errno. */
.Lnet_wait_fd:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    sub sp, sp, #48
    sxtw x19, w0
    mov w20, w1
    mov x21, x2
    cmp x19, #0
    b.lt .Lnf_bad
.Lnf_loop:
    mov x0, #1
    add x1, sp, #16
    mov x8, #SYS_CLOCK_GETTIME
    svc #0
    tbnz x0, #63, .Lnf_ret
    ldr x1, [sp, #16]
    ldr x2, [sp, #24]
    ldr x3, =1000000000
    mul x1, x1, x3
    add x22, x1, x2
    subs x3, x21, x22
    b.mi .Lnf_timeout
    ldr x4, =1000000000
    udiv x5, x3, x4
    mul x6, x5, x4
    sub x7, x3, x6
    str x5, [sp, #32]
    str x7, [sp, #40]
    str w19, [sp]
    strh w20, [sp, #4]
    strh wzr, [sp, #6]
    mov x0, sp
    mov x1, #1
    add x2, sp, #32
    mov x3, #0
    mov x4, #8
    mov x8, #SYS_NET_POLL
    svc #0
    cbz x0, .Lnf_timeout
    cmp x0, #0
    b.gt .Lnf_ready
    cmn x0, #NET_EINTR
    b.eq .Lnf_loop
    b .Lnf_ret
.Lnf_ready:
    mov x0, #0
    b .Lnf_ret
.Lnf_timeout:
    mov x0, #-NET_ETIMEDOUT
    b .Lnf_ret
.Lnf_bad:
    mov x0, #-NET_EBADF
.Lnf_ret:
    add sp, sp, #48
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

DEFUN lang_rt_os_net_socket
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    sub sp, sp, #16
    mov w19, w0
    cmp w19, #1
    b.eq .Lns_tcp
    cmp w19, #2
    b.ne .Lns_bad
    mov w20, #2
    b .Lns_mk
.Lns_tcp:
    mov w20, #1
.Lns_mk:
    mov w21, #0x800
    movk w21, #0x8, lsl #16
    orr w20, w20, w21
    mov x0, #NET_AF_INET
    mov w1, w20
    mov x2, #0
    mov x8, #SYS_NET_SOCKET
    svc #0
    tbnz x0, #63, .Lns_ret
    mov x19, x0
    mov w9, #1
    str w9, [sp]
    mov x0, x19
    mov x1, #NET_SOL_SOCKET
    mov x2, #NET_SO_REUSEADDR
    mov x3, sp
    mov x4, #4
    mov x8, #SYS_NET_SETSOCKOPT
    svc #0
    tbnz x0, #63, .Lns_setfail
    mov x0, x19
    b .Lns_ret
.Lns_setfail:
    mov x20, x0
    mov x0, x19
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x20
    b .Lns_ret
.Lns_bad:
    mov x0, #-NET_EINVAL
.Lns_ret:
    add sp, sp, #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_socket

DEFUN lang_rt_os_net_bind
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    sub sp, sp, #16
    mov w19, w0
    mov x9, x1
    lsr x10, x9, #48
    cbnz x10, .Lnb_bad
    str xzr, [sp]
    str xzr, [sp, #8]
    mov w10, #NET_AF_INET
    strh w10, [sp]
    and x10, x9, #0xffff
    rev16 w10, w10
    strh w10, [sp, #2]
    lsr x9, x9, #16
    and x9, x9, #0xffffffff
    rev w9, w9
    str w9, [sp, #4]
    sxtw x0, w19
    mov x1, sp
    mov x2, #16
    mov x8, #SYS_NET_BIND
    svc #0
    b .Lnb_ret
.Lnb_bad:
    mov x0, #-NET_EINVAL
.Lnb_ret:
    add sp, sp, #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_bind

DEFUN lang_rt_os_net_listen
    cmp w1, #0
    b.lt .Lnl_bad
    cmp w1, #128
    b.gt .Lnl_bad
    sxtw x0, w0
    sxtw x1, w1
    mov x8, #SYS_NET_LISTEN
    svc #0
    ret
.Lnl_bad:
    mov x0, #-NET_EINVAL
    ret
ENDF lang_rt_os_net_listen

DEFUN lang_rt_os_net_accept
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    sxtw x19, w0
    mov w21, w1
    cmp w21, #0
    b.lt .Lnac_bad
    mov w9, #0xffff
    cmp w21, w9
    b.gt .Lnac_bad
    mov w0, w21
    bl .Lnet_deadline
    tbnz x0, #63, .Lnac_ret
    mov x20, x0
.Lnac_loop:
    mov x0, x19
    mov w1, #NET_POLLIN
    mov x2, x20
    bl .Lnet_wait_fd
    tbnz x0, #63, .Lnac_ret
    mov x0, x19
    mov x1, #0
    mov x2, #0
    mov w3, #0x800
    movk w3, #0x8, lsl #16
    mov x8, #SYS_NET_ACCEPT4
    svc #0
    cmn x0, #NET_EAGAIN
    b.eq .Lnac_loop
    cmn x0, #NET_EINTR
    b.eq .Lnac_loop
    b .Lnac_ret
.Lnac_bad:
    mov x0, #-NET_EINVAL
.Lnac_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_accept

DEFUN lang_rt_os_net_connect
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    sub sp, sp, #32
    sxtw x19, w0
    mov x20, x1
    lsr x0, x20, #48
    and x0, x0, #0xffff
    bl .Lnet_deadline
    tbnz x0, #63, .Lnc_ret
    mov x21, x0
    str xzr, [sp]
    str xzr, [sp, #8]
    mov w9, #NET_AF_INET
    strh w9, [sp]
    and x9, x20, #0xffff
    rev16 w9, w9
    strh w9, [sp, #2]
    mov x9, x20
    lsr x9, x9, #16
    and x9, x9, #0xffffffff
    rev w9, w9
    str w9, [sp, #4]
    mov x0, x19
    mov x1, sp
    mov x2, #16
    mov x8, #SYS_NET_CONNECT
    svc #0
    cbz x0, .Lnc_ok
    cmn x0, #NET_EINPROGRESS
    b.ne .Lnc_ret
.Lnc_wait:
    mov x0, x19
    mov w1, #NET_POLLOUT
    mov x2, x21
    bl .Lnet_wait_fd
    tbnz x0, #63, .Lnc_ret
    mov w9, #0
    str w9, [sp, #16]
    mov w9, #4
    str w9, [sp, #20]
    mov x0, x19
    mov x1, #NET_SOL_SOCKET
    mov x2, #NET_SO_ERROR
    add x3, sp, #16
    add x4, sp, #20
    mov x8, #SYS_NET_GETSOCKOPT
    svc #0
    tbnz x0, #63, .Lnc_ret
    ldr w9, [sp, #16]
    cbz w9, .Lnc_ok
    neg w9, w9
    sxtw x0, w9
    b .Lnc_ret
.Lnc_ok:
    mov x0, #0
.Lnc_ret:
    add sp, sp, #32
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_connect

DEFUN lang_rt_os_net_send
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    sxtw x19, w0
    cbz x1, .Lnsd_bad
    ldr x20, [x1]
    ldr x21, [x1, #8]
    cmp x21, #4
    b.lo .Lnsd_bad
    ldr w0, [x20]
    cmp w0, #0
    b.lt .Lnsd_bad
    mov w9, #0xffff
    cmp w0, w9
    b.gt .Lnsd_bad
    sub x21, x21, #4
    mov w9, #0x100000
    cmp x21, x9
    b.gt .Lnsd_big
    bl .Lnet_deadline
    tbnz x0, #63, .Lnsd_ret
    mov x22, x0
.Lnsd_loop:
    mov x0, x19
    mov w1, #NET_POLLOUT
    mov x2, x22
    bl .Lnet_wait_fd
    tbnz x0, #63, .Lnsd_ret
    mov x0, x19
    add x1, x20, #4
    mov x2, x21
    mov w3, #NET_MSG_NOSIGNAL
    mov x4, #0
    mov x5, #0
    mov x8, #SYS_NET_SENDTO
    svc #0
    cmn x0, #NET_EAGAIN
    b.eq .Lnsd_loop
    cmn x0, #NET_EINTR
    b.eq .Lnsd_loop
    b .Lnsd_ret
.Lnsd_bad:
    mov x0, #-NET_EINVAL
    b .Lnsd_ret
.Lnsd_big:
    mov x0, #-NET_E2BIG
.Lnsd_ret:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_send

/* LangRtStrDesc *lang_rt_os_net_recv(int32_t fd, const LangRtStrDesc *spec)
 * Success returns payload bytes directly (length n, 0 on EOF); errors return
 * a zeroed string of length max_bytes + 4 with the i32 errno at offset 0. */
DEFUN lang_rt_os_net_recv
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    sxtw x19, w0
    cbz x1, .Lrvc_bad
    ldr x20, [x1]
    ldr x21, [x1, #8]
    cmp x21, #8
    b.ne .Lrvc_bad
    ldr w0, [x20]
    cmp w0, #0
    b.lt .Lrvc_bad
    mov w9, #0xffff
    cmp w0, w9
    b.gt .Lrvc_bad
    ldr w10, [x20, #4]
    cmp w10, #1
    b.lt .Lrvc_bad
    mov w9, #0x100000
    cmp w10, w9
    b.gt .Lrvc_big
    sxtw x21, w10
    bl .Lnet_deadline
    tbnz x0, #63, .Lrvc_err
    mov x22, x0
    mov x0, x21
    bl lang_rt_alloc
    cbz x0, .Lnet_desc_oom
    mov x23, x0
.Lrvc_loop:
    mov x0, x19
    mov w1, #NET_POLLIN
    mov x2, x22
    bl .Lnet_wait_fd
    tbnz x0, #63, .Lrvc_err
    mov x0, x19
    mov x1, x23
    mov x2, x21
    mov x3, #0
    mov x4, #0
    mov x5, #0
    mov x8, #SYS_NET_RECVFROM
    svc #0
    cmn x0, #NET_EAGAIN
    b.eq .Lrvc_loop
    cmn x0, #NET_EINTR
    b.eq .Lrvc_loop
    tbnz x0, #63, .Lrvc_err
    mov x1, x0
    mov x0, x23
    bl .Los_make_desc
    b .Lrvc_ret
.Lrvc_err:
    mov x24, x0
    add x0, x21, #4
    bl lang_rt_alloc
    cbz x0, .Lnet_desc_oom
    mov x23, x0
    mov x9, x23
    add x10, x21, #4
    mov w11, #0
.Lrvc_zerr:
    cbz x10, .Lrvc_zdone
    strb w11, [x9], #1
    sub x10, x10, #1
    b .Lrvc_zerr
.Lrvc_zdone:
    str w24, [x23]
    mov x0, x23
    add x1, x21, #4
    bl .Los_make_desc
    b .Lrvc_ret
.Lrvc_bad:
    mov x21, #0x100000
    mov x0, #-NET_EINVAL
    b .Lrvc_err
.Lrvc_big:
    mov x21, #0x100000
    mov x0, #-NET_E2BIG
    b .Lrvc_err
.Lrvc_ret:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_recv

DEFUN lang_rt_os_net_sendto
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    sub sp, sp, #16
    sxtw x19, w0
    cbz x1, .Lnto_bad
    ldr x20, [x1]
    ldr x21, [x1, #8]
    cmp x21, #12
    b.lo .Lnto_bad
    ldr w0, [x20]
    cmp w0, #0
    b.lt .Lnto_bad
    mov w9, #0xffff
    cmp w0, w9
    b.gt .Lnto_bad
    ldr w10, [x20, #4]
    cmp w10, #0
    b.lt .Lnto_bad
    mov w9, #0xffff
    cmp w10, w9
    b.gt .Lnto_bad
    sub x21, x21, #12
    mov w9, #0x100000
    cmp x21, x9
    b.gt .Lnto_big
    str xzr, [sp]
    str xzr, [sp, #8]
    mov w9, #NET_AF_INET
    strh w9, [sp]
    rev16 w9, w10
    strh w9, [sp, #2]
    ldr w9, [x20, #8]
    rev w9, w9
    str w9, [sp, #4]
    bl .Lnet_deadline
    tbnz x0, #63, .Lnto_ret
    mov x22, x0
.Lnto_loop:
    mov x0, x19
    mov w1, #NET_POLLOUT
    mov x2, x22
    bl .Lnet_wait_fd
    tbnz x0, #63, .Lnto_ret
    mov x0, x19
    add x1, x20, #12
    mov x2, x21
    mov w3, #NET_MSG_NOSIGNAL
    mov x4, sp
    mov x5, #16
    mov x8, #SYS_NET_SENDTO
    svc #0
    cmn x0, #NET_EAGAIN
    b.eq .Lnto_loop
    cmn x0, #NET_EINTR
    b.eq .Lnto_loop
    b .Lnto_ret
.Lnto_bad:
    mov x0, #-NET_EINVAL
    b .Lnto_ret
.Lnto_big:
    mov x0, #-NET_E2BIG
.Lnto_ret:
    add sp, sp, #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_sendto

DEFUN lang_rt_os_net_recvfrom
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    sub sp, sp, #32
    sxtw x19, w0
    cbz x1, .Lrqf_bad
    ldr x20, [x1]
    ldr x21, [x1, #8]
    cmp x21, #8
    b.ne .Lrqf_bad
    ldr w0, [x20]
    cmp w0, #0
    b.lt .Lrqf_bad
    mov w9, #0xffff
    cmp w0, w9
    b.gt .Lrqf_bad
    ldr w10, [x20, #4]
    cmp w10, #1
    b.lt .Lrqf_bad
    mov w9, #0x100000
    cmp w10, w9
    b.gt .Lrqf_big
    sxtw x21, w10
    bl .Lnet_deadline
    tbnz x0, #63, .Lrqf_early
    mov x22, x0
    add x0, x21, #12
    bl lang_rt_alloc
    cbz x0, .Lnet_desc_oom
    mov x23, x0
.Lrqf_loop:
    mov x0, x19
    mov w1, #NET_POLLIN
    mov x2, x22
    bl .Lnet_wait_fd
    tbnz x0, #63, .Lrqf_wait_err
    mov w9, #16
    str w9, [sp, #16]
    mov x0, x19
    add x1, x23, #12
    mov x2, x21
    mov x3, #0
    mov x4, sp
    add x5, sp, #16
    mov x8, #SYS_NET_RECVFROM
    svc #0
    cmn x0, #NET_EAGAIN
    b.eq .Lrqf_loop
    cmn x0, #NET_EINTR
    b.eq .Lrqf_loop
    tbnz x0, #63, .Lrqf_sys_err
    str w0, [x23]
    ldrh w9, [sp, #2]
    rev16 w9, w9
    str w9, [x23, #4]
    ldr w9, [sp, #4]
    rev w9, w9
    str w9, [x23, #8]
    add x1, x0, #12
    mov x0, x23
    bl .Los_make_desc
    b .Lrqf_ret
.Lrqf_wait_err:
    str w0, [x23]
    str wzr, [x23, #4]
    str wzr, [x23, #8]
    mov x0, x23
    mov x1, #12
    bl .Los_make_desc
    b .Lrqf_ret
.Lrqf_sys_err:
    str w0, [x23]
    str wzr, [x23, #4]
    str wzr, [x23, #8]
    mov x0, x23
    mov x1, #12
    bl .Los_make_desc
    b .Lrqf_ret
.Lrqf_early:
    bl .Lrqf_hdr_err
    b .Lrqf_ret
.Lrqf_bad:
    mov x0, #-NET_EINVAL
    bl .Lrqf_hdr_err
    b .Lrqf_ret
.Lrqf_big:
    mov x0, #-NET_E2BIG
    bl .Lrqf_hdr_err
.Lrqf_ret:
    add sp, sp, #32
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
/* Internal helper inside recvfrom: w0 = status -> descriptor (12 bytes). */
.Lrqf_hdr_err:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov w19, w0
    mov x0, #12
    bl lang_rt_alloc
    cbz x0, .Lnet_desc_oom
    str w19, [x0]
    str wzr, [x0, #4]
    str wzr, [x0, #8]
    mov x1, #12
    bl .Los_make_desc
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_recvfrom

DEFUN lang_rt_os_net_close
    sxtw x0, w0
    mov x8, #SYS_OS_CLOSE
    svc #0
    ret
ENDF lang_rt_os_net_close

DEFUN lang_rt_os_net_local_port
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #48
    str xzr, [sp]
    str xzr, [sp, #8]
    str xzr, [sp, #16]
    str wzr, [sp, #24]
    mov w9, #28
    str w9, [sp, #32]
    sxtw x0, w0
    mov x1, sp
    add x2, sp, #32
    mov x8, #SYS_NET_GETSOCKNAME
    svc #0
    tbnz x0, #63, .Lnlp_ret
    ldrh w0, [sp, #2]
    rev16 w0, w0
.Lnlp_ret:
    add sp, sp, #48
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_local_port

DEFUN lang_rt_os_net_socket6
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    sub sp, sp, #16
    mov w19, w0
    cmp w19, #1
    b.eq .Lns6_tcp
    cmp w19, #2
    b.ne .Lns6_bad
    mov w20, #2
    b .Lns6_mk
.Lns6_tcp:
    mov w20, #1
.Lns6_mk:
    mov w21, #0x800
    movk w21, #0x8, lsl #16
    orr w20, w20, w21
    mov x0, #NET_AF_INET6
    mov w1, w20
    mov x2, #0
    mov x8, #SYS_NET_SOCKET
    svc #0
    tbnz x0, #63, .Lns6_ret
    mov x19, x0
    mov w9, #1
    str w9, [sp]
    mov x0, x19
    mov x1, #NET_SOL_SOCKET
    mov x2, #NET_SO_REUSEADDR
    mov x3, sp
    mov x4, #4
    mov x8, #SYS_NET_SETSOCKOPT
    svc #0
    tbnz x0, #63, .Lns6_setfail
    str wzr, [sp, #4]
    mov x0, x19
    mov x1, #NET_IPPROTO_IPV6
    mov x2, #NET_IPV6_V6ONLY
    add x3, sp, #4
    mov x4, #4
    mov x8, #SYS_NET_SETSOCKOPT
    svc #0
    tbnz x0, #63, .Lns6_setfail
    mov x0, x19
    b .Lns6_ret
.Lns6_setfail:
    mov x20, x0
    mov x0, x19
    mov x8, #SYS_OS_CLOSE
    svc #0
    mov x0, x20
    b .Lns6_ret
.Lns6_bad:
    mov x0, #-NET_EINVAL
.Lns6_ret:
    add sp, sp, #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_socket6

DEFUN lang_rt_os_net_bind6
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    sub sp, sp, #32
    mov w19, w0
    cbz x1, .Lnb6_bad
    ldr x20, [x1]
    ldr x9, [x1, #8]
    cmp x9, #20
    b.ne .Lnb6_bad
    ldr w10, [x20]
    cmp w10, #0
    b.lt .Lnb6_bad
    mov w11, #0xffff
    cmp w10, w11
    b.gt .Lnb6_bad
    str xzr, [sp]
    str xzr, [sp, #8]
    str xzr, [sp, #16]
    str wzr, [sp, #24]
    mov w11, #NET_AF_INET6
    strh w11, [sp]
    rev16 w10, w10
    strh w10, [sp, #2]
    ldr x11, [x20, #4]
    str x11, [sp, #8]
    ldr x11, [x20, #12]
    str x11, [sp, #16]
    sxtw x0, w19
    mov x1, sp
    mov x2, #28
    mov x8, #SYS_NET_BIND
    svc #0
    b .Lnb6_ret
.Lnb6_bad:
    mov x0, #-NET_EINVAL
.Lnb6_ret:
    add sp, sp, #32
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_bind6

DEFUN lang_rt_os_net_connect6
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    sub sp, sp, #48
    sxtw x19, w0
    cbz x1, .Lnc6_bad
    ldr x20, [x1]
    ldr x9, [x1, #8]
    cmp x9, #24
    b.ne .Lnc6_bad
    ldr w9, [x20]
    cmp w9, #0
    b.lt .Lnc6_bad
    mov w10, #0xffff
    cmp w9, w10
    b.gt .Lnc6_bad
    ldr w11, [x20, #4]
    cmp w11, #0
    b.lt .Lnc6_bad
    cmp w11, w10
    b.gt .Lnc6_bad
    mov w0, w9
    bl .Lnet_deadline
    tbnz x0, #63, .Lnc6_ret
    mov x21, x0
    str xzr, [sp]
    str xzr, [sp, #8]
    str xzr, [sp, #16]
    str wzr, [sp, #24]
    mov w9, #NET_AF_INET6
    strh w9, [sp]
    ldr w9, [x20, #4]
    rev16 w9, w9
    strh w9, [sp, #2]
    ldr x9, [x20, #8]
    str x9, [sp, #8]
    ldr x9, [x20, #16]
    str x9, [sp, #16]
    mov x0, x19
    mov x1, sp
    mov x2, #28
    mov x8, #SYS_NET_CONNECT
    svc #0
    cbz x0, .Lnc6_ok
    cmn x0, #NET_EINPROGRESS
    b.ne .Lnc6_ret
.Lnc6_wait:
    mov x0, x19
    mov w1, #NET_POLLOUT
    mov x2, x21
    bl .Lnet_wait_fd
    tbnz x0, #63, .Lnc6_ret
    str wzr, [sp, #32]
    mov w9, #4
    str w9, [sp, #36]
    mov x0, x19
    mov x1, #NET_SOL_SOCKET
    mov x2, #NET_SO_ERROR
    add x3, sp, #32
    add x4, sp, #36
    mov x8, #SYS_NET_GETSOCKOPT
    svc #0
    tbnz x0, #63, .Lnc6_ret
    ldr w9, [sp, #32]
    cbz w9, .Lnc6_ok
    neg w9, w9
    sxtw x0, w9
    b .Lnc6_ret
.Lnc6_ok:
    mov x0, #0
    b .Lnc6_ret
.Lnc6_bad:
    mov x0, #-NET_EINVAL
.Lnc6_ret:
    add sp, sp, #48
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_connect6

DEFUN lang_rt_os_net_sendto6
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    sub sp, sp, #32
    sxtw x19, w0
    cbz x1, .Lnto6_bad
    ldr x20, [x1]
    ldr x21, [x1, #8]
    cmp x21, #24
    b.lo .Lnto6_bad
    ldr w9, [x20]
    cmp w9, #0
    b.lt .Lnto6_bad
    mov w10, #0xffff
    cmp w9, w10
    b.gt .Lnto6_bad
    ldr w11, [x20, #4]
    cmp w11, #0
    b.lt .Lnto6_bad
    cmp w11, w10
    b.gt .Lnto6_bad
    sub x21, x21, #24
    mov w9, #0x100000
    cmp x21, x9
    b.gt .Lnto6_big
    str xzr, [sp]
    str xzr, [sp, #8]
    str xzr, [sp, #16]
    str wzr, [sp, #24]
    mov w12, #NET_AF_INET6
    strh w12, [sp]
    rev16 w11, w11
    strh w11, [sp, #2]
    ldr x12, [x20, #8]
    str x12, [sp, #8]
    ldr x12, [x20, #16]
    str x12, [sp, #16]
    ldr w0, [x20]
    bl .Lnet_deadline
    tbnz x0, #63, .Lnto6_ret
    mov x22, x0
.Lnto6_loop:
    mov x0, x19
    mov w1, #NET_POLLOUT
    mov x2, x22
    bl .Lnet_wait_fd
    tbnz x0, #63, .Lnto6_ret
    mov x0, x19
    add x1, x20, #24
    mov x2, x21
    mov w3, #NET_MSG_NOSIGNAL
    mov x4, sp
    mov x5, #28
    mov x8, #SYS_NET_SENDTO
    svc #0
    cmn x0, #NET_EAGAIN
    b.eq .Lnto6_loop
    cmn x0, #NET_EINTR
    b.eq .Lnto6_loop
    b .Lnto6_ret
.Lnto6_bad:
    mov x0, #-NET_EINVAL
    b .Lnto6_ret
.Lnto6_big:
    mov x0, #-NET_E2BIG
.Lnto6_ret:
    add sp, sp, #32
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_sendto6

DEFUN lang_rt_os_net_recvfrom6
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    sub sp, sp, #48
    sxtw x19, w0
    cbz x1, .Lrf6_bad
    ldr x20, [x1]
    ldr x9, [x1, #8]
    cmp x9, #8
    b.ne .Lrf6_bad
    ldr w9, [x20]
    cmp w9, #0
    b.lt .Lrf6_bad
    mov w10, #0xffff
    cmp w9, w10
    b.gt .Lrf6_bad
    ldr w11, [x20, #4]
    cmp w11, #1
    b.lt .Lrf6_bad
    mov w10, #0x100000
    cmp w11, w10
    b.gt .Lrf6_big
    sxtw x21, w11
    mov w0, w9
    bl .Lnet_deadline
    tbnz x0, #63, .Lrf6_early
    mov x22, x0
    add x0, x21, #24
    bl lang_rt_alloc
    cbz x0, .Lnet_desc_oom
    mov x23, x0
.Lrf6_loop:
    mov x0, x19
    mov w1, #NET_POLLIN
    mov x2, x22
    bl .Lnet_wait_fd
    tbnz x0, #63, .Lrf6_errbuf
    mov w9, #28
    str w9, [sp, #32]
    mov x0, x19
    add x1, x23, #24
    mov x2, x21
    mov x3, #0
    mov x4, sp
    add x5, sp, #32
    mov x8, #SYS_NET_RECVFROM
    svc #0
    cmn x0, #NET_EAGAIN
    b.eq .Lrf6_loop
    cmn x0, #NET_EINTR
    b.eq .Lrf6_loop
    tbnz x0, #63, .Lrf6_errbuf
    ldrh w9, [sp]
    mov w10, #NET_AF_INET6
    cmp w9, w10
    b.ne .Lrf6_famerr
    str w0, [x23]
    ldrh w9, [sp, #2]
    rev16 w9, w9
    str w9, [x23, #4]
    ldr x9, [sp, #8]
    str x9, [x23, #8]
    ldr x9, [sp, #16]
    str x9, [x23, #16]
    mov x1, x0
    add x1, x1, #24
    mov x0, x23
    bl .Los_make_desc
    b .Lrf6_ret
.Lrf6_famerr:
    mov x0, #-NET_EAFNOSUPPORT
.Lrf6_errbuf:
    str w0, [x23]
    str wzr, [x23, #4]
    str xzr, [x23, #8]
    str xzr, [x23, #16]
    mov x1, #24
    mov x0, x23
    bl .Los_make_desc
    b .Lrf6_ret
.Lrf6_early:
    bl .Lrqf6_hdr_err
    b .Lrf6_ret
.Lrf6_bad:
    mov x0, #-NET_EINVAL
    bl .Lrqf6_hdr_err
    b .Lrf6_ret
.Lrf6_big:
    mov x0, #-NET_E2BIG
    bl .Lrqf6_hdr_err
.Lrf6_ret:
    add sp, sp, #48
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
/* Internal helper: w0 = status -> 24-byte zeroed header descriptor. */
.Lrqf6_hdr_err:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov w19, w0
    mov x0, #24
    bl lang_rt_alloc
    cbz x0, .Lnet_desc_oom
    str w19, [x0]
    str wzr, [x0, #4]
    str xzr, [x0, #8]
    str xzr, [x0, #16]
    mov x1, #24
    bl .Los_make_desc
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_recvfrom6

DEFUN lang_rt_os_net_unix_socket
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov w19, w0
    cmp w19, #1
    b.eq .Lnus_tcp
    cmp w19, #2
    b.ne .Lnus_bad
    mov w20, #NET_SOCK_DGRAM
    b .Lnus_mk
.Lnus_tcp:
    mov w20, #NET_SOCK_STREAM
.Lnus_mk:
    mov w9, #0x800
    movk w9, #0x8, lsl #16
    orr w20, w20, w9
    mov x0, #NET_AF_UNIX
    mov w1, w20
    mov x2, #0
    mov x8, #SYS_NET_SOCKET
    svc #0
    b .Lnus_ret
.Lnus_bad:
    mov x0, #-NET_EINVAL
.Lnus_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_unix_socket

DEFUN lang_rt_os_net_unix_bind
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    sub sp, sp, #128
    mov w19, w0
    cbz x1, .Lnub_bad
    ldr x20, [x1]
    ldr x21, [x1, #8]
    cbz x21, .Lnub_bad
    cmp x21, #NET_UNIX_PATH_MAX
    b.hi .Lnub_long
    mov x9, #0
.Lnub_scan:
    cmp x9, x21
    b.hs .Lnub_scan_ok
    ldrb w10, [x20, x9]
    cbz w10, .Lnub_bad
    add x9, x9, #1
    b .Lnub_scan
.Lnub_scan_ok:
    mov x9, sp
    mov x10, #8
.Lnub_zero:
    stp xzr, xzr, [x9], #16
    subs x10, x10, #1
    b.ne .Lnub_zero
    mov w9, #NET_AF_UNIX
    strh w9, [sp]
    mov x9, #0
.Lnub_copy:
    cmp x9, x21
    b.hs .Lnub_copied
    ldrb w10, [x20, x9]
    add x11, sp, #2
    strb w10, [x11, x9]
    add x9, x9, #1
    b .Lnub_copy
.Lnub_copied:
    sxtw x0, w19
    mov x1, sp
    add x2, x21, #3
    mov x8, #SYS_NET_BIND
    svc #0
    b .Lnub_ret
.Lnub_long:
    mov x0, #-NET_ENAMETOOLONG
    b .Lnub_ret
.Lnub_bad:
    mov x0, #-NET_EINVAL
.Lnub_ret:
    add sp, sp, #128
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_unix_bind

DEFUN lang_rt_os_net_unix_connect
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    sub sp, sp, #128
    sxtw x19, w0
    cbz x1, .Lnuc_bad
    ldr x9, [x1]
    ldr x10, [x1, #8]
    cmp x10, #4
    b.lo .Lnuc_bad
    ldr w11, [x9]
    cmp w11, #0
    b.lt .Lnuc_bad
    mov w12, #0xffff
    cmp w11, w12
    b.gt .Lnuc_bad
    add x20, x9, #4
    sub x21, x10, #4
    cbz x21, .Lnuc_bad
    cmp x21, #NET_UNIX_PATH_MAX
    b.hi .Lnuc_long
    mov x12, #0
.Lnuc_scan:
    cmp x12, x21
    b.hs .Lnuc_scan_ok
    ldrb w13, [x20, x12]
    cbz w13, .Lnuc_bad
    add x12, x12, #1
    b .Lnuc_scan
.Lnuc_scan_ok:
    mov w0, w11
    bl .Lnet_deadline
    tbnz x0, #63, .Lnuc_ret
    mov x22, x0
    mov x9, sp
    mov x10, #8
.Lnuc_zero:
    stp xzr, xzr, [x9], #16
    subs x10, x10, #1
    b.ne .Lnuc_zero
    mov w9, #NET_AF_UNIX
    strh w9, [sp]
    mov x9, #0
.Lnuc_copy:
    cmp x9, x21
    b.hs .Lnuc_copied
    ldrb w10, [x20, x9]
    add x11, sp, #2
    strb w10, [x11, x9]
    add x9, x9, #1
    b .Lnuc_copy
.Lnuc_copied:
    mov x0, x19
    mov x1, sp
    add x2, x21, #3
    mov x8, #SYS_NET_CONNECT
    svc #0
    cbz x0, .Lnuc_ok
    cmn x0, #NET_EINPROGRESS
    b.ne .Lnuc_ret
.Lnuc_wait:
    mov x0, x19
    mov w1, #NET_POLLOUT
    mov x2, x22
    bl .Lnet_wait_fd
    tbnz x0, #63, .Lnuc_ret
    str wzr, [sp, #112]
    mov w9, #4
    str w9, [sp, #116]
    mov x0, x19
    mov x1, #NET_SOL_SOCKET
    mov x2, #NET_SO_ERROR
    add x3, sp, #112
    add x4, sp, #116
    mov x8, #SYS_NET_GETSOCKOPT
    svc #0
    tbnz x0, #63, .Lnuc_ret
    ldr w9, [sp, #112]
    cbz w9, .Lnuc_ok
    neg w9, w9
    sxtw x0, w9
    b .Lnuc_ret
.Lnuc_ok:
    mov x0, #0
    b .Lnuc_ret
.Lnuc_long:
    mov x0, #-NET_ENAMETOOLONG
    b .Lnuc_ret
.Lnuc_bad:
    mov x0, #-NET_EINVAL
.Lnuc_ret:
    add sp, sp, #128
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_net_unix_connect

DEFUN lang_rt_os_wait
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    sub sp, sp, #16
    mov w19, w0
    cmp w19, #0
    b.le .Los_wt_inval
.Los_wt_retry:
    sxtw x0, w19
    mov x1, sp
    mov x2, #0
    mov x3, #0
    mov x8, #SYS_OS_WAIT4
    svc #0
    tbnz x0, #63, .Los_wt_err
    ldr w0, [sp]
    mov w1, w0
    and w1, w1, #127
    cbnz w1, .Los_wt_signal
    lsr w0, w0, #8
    and w0, w0, #255
    b .Los_wt_out
.Los_wt_signal:
    cmp w1, #127
    b.eq .Los_wt_other
    add w1, w1, #128
    mov w0, w1
    b .Los_wt_out
.Los_wt_other:
    mov w0, #255
    b .Los_wt_out
.Los_wt_err:
    cmn x0, #4
    b.eq .Los_wt_retry
    b .Los_wt_out
.Los_wt_inval:
    mov x0, #-22
.Los_wt_out:
    add sp, sp, #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_os_wait

/* ===================================================================== */
/* Frame / backtrace hook                                                */
/* ===================================================================== */

/* void lang_rt_frame_push(const LangRtFrame *frame) */
DEFUN lang_rt_frame_push
    cbz x0, .Lframe_push_ret
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    bl .Lensure_tls
    mrs x1, tpidr_el0
    ldr x2, [x1, #TCB_FRAME_COUNT]
    cmp x2, #LANG_RT_MAX_FRAMES
    b.hs .Lframe_push_done
    add x3, x1, #TCB_FRAMES
    add x3, x3, x2, lsl #3
    str x19, [x3]
    add x2, x2, #1
    str x2, [x1, #TCB_FRAME_COUNT]
.Lframe_push_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
.Lframe_push_ret:
    ret
ENDF lang_rt_frame_push

/* void lang_rt_frame_pop(void) */
DEFUN lang_rt_frame_pop
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Lensure_tls
    mrs x1, tpidr_el0
    ldr x2, [x1, #TCB_FRAME_COUNT]
    cbz x2, .Lframe_pop_done
    sub x2, x2, #1
    str x2, [x1, #TCB_FRAME_COUNT]
.Lframe_pop_done:
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_frame_pop

/* void lang_rt_frame_reset(void) */
DEFUN lang_rt_frame_reset
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Lensure_tls
    mrs x1, tpidr_el0
    str xzr, [x1, #TCB_FRAME_COUNT]
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_frame_reset

.weak __lang_bt_meta

/* void lang_rt_backtrace_print(int fd)
 *
 * Prints the thread-local shadow frame stack innermost-first when frames
 * are active.  With no active shadow frames it walks the AArch64 x29/x30
 * frame-pointer chain (bounded to 64 frames, validating alignment,
 * monotonic growth and a 1 MiB step bound) and prints raw return addresses
 * as "  at 0x<16 hex digits>\n". */
DEFUN lang_rt_backtrace_print
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0             /* fd */
    bl .Lensure_tls
    mrs x20, tpidr_el0
    ldr x21, [x20, #TCB_FRAME_COUNT]
    cbz x21, .Lbt_raw
    add x20, x20, #TCB_FRAMES
    mov x23, x21
.Lbt_loop:
    sub x23, x23, #1
    add x24, x20, x23, lsl #3
    ldr x22, [x24]          /* frame */
    mov x0, x19
    LOAD_ADDR x1, .Lbt_prefix
    bl .Lwrite_cstr
    ldr x1, [x22, #16]      /* module */
    cbz x1, .Lbt_no_module
    ldrb w2, [x1]
    cbz w2, .Lbt_no_module
    mov x0, x19
    bl .Lwrite_cstr
    mov x0, x19
    LOAD_ADDR x1, .Lbt_modsep
    bl .Lwrite_cstr
.Lbt_no_module:
    ldr x1, [x22]
    cbnz x1, .Lbt_have_func
    LOAD_ADDR x1, .Lnull_name
.Lbt_have_func:
    mov x0, x19
    bl .Lwrite_cstr
    mov x0, x19
    LOAD_ADDR x1, .Lbt_open
    bl .Lwrite_cstr
    ldr x1, [x22, #8]       /* file */
    cbnz x1, .Lbt_have_file
    LOAD_ADDR x1, .Lnull_name
.Lbt_have_file:
    mov x0, x19
    bl .Lwrite_cstr
    mov x0, x19
    LOAD_ADDR x1, .Lbt_colon
    bl .Lwrite_cstr
    mov x0, x19
    ldr w1, [x22, #24]
    bl .Lwrite_u64_fd
    mov x0, x19
    LOAD_ADDR x1, .Lbt_colon
    bl .Lwrite_cstr
    mov x0, x19
    ldr w1, [x22, #28]
    bl .Lwrite_u64_fd
    mov x0, x19
    LOAD_ADDR x1, .Lbt_close
    bl .Lwrite_cstr
    cbnz x23, .Lbt_loop
    b .Lbt_done
.Lbt_raw:
    /* Raw-frame fallback: PC/SP/FP of our caller plus optional weak metadata
     * (`__lang_bt_meta`) for source symbolization and DWARF CFI unwinding. */
    ldr x1, [x29, #8]
    add x2, x29, #16
    ldr x3, [x29]
    adrp x4, :got:__lang_bt_meta
    ldr x4, [x4, :got_lo12:__lang_bt_meta]
    mov x0, x19
    bl __lang_bt_raw_impl
    b .Lbt_done
.Lbt_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_backtrace_print

/* ===================================================================== */
/* Thread-local storage bootstrap (tpidr_el0 points at the TCB)          */
/* ===================================================================== */

/* Lazily point tpidr_el0 at the static main-thread TCB.  Preserves x0/x1. */
.Lensure_tls:
    LOAD_ADDR x2, lang_rt_tls_ready
    ldr w3, [x2]
    cbnz w3, .Lensure_tls_done
    LOAD_ADDR x2, lang_rt_main_tcb
    str x2, [x2, #TCB_SELF]
    str xzr, [x2, #TCB_FRAME_COUNT]
    msr tpidr_el0, x2
    mov w3, #1
    LOAD_ADDR x2, lang_rt_tls_ready
    str w3, [x2]
.Lensure_tls_done:
    ret

/* ===================================================================== */
/* Time: monotonic clock, sleep, and cancellable/timed wait helpers       */
/* ===================================================================== */

/* .Lmonotonic_ns: CLOCK_MONOTONIC nanoseconds in x0 (>= 0) or -errno. */
.Lmonotonic_ns:
    sub sp, sp, #16
    mov x0, #CLOCK_MONOTONIC
    mov x1, sp
    mov x8, #SYS_CLOCK_GETTIME
    svc #0
    tbnz x0, #63, .Lmono_done
    ldr x1, [sp]
    ldr x2, [sp, #8]
    ldr x3, =1000000000
    mul x1, x1, x3
    add x0, x1, x2
.Lmono_done:
    add sp, sp, #16
    ret

/* int64_t lang_rt_monotonic_ns(void) */
DEFUN lang_rt_monotonic_ns
    b .Lmonotonic_ns
ENDF lang_rt_monotonic_ns

/* int64_t lang_rt_sleep_ns(uint64_t ns) */
DEFUN lang_rt_sleep_ns
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    sub sp, sp, #16
    mov x19, x0
    mov x20, #0              /* blocked-worker token */
    cbz x19, .Lsleep_zero
    ldr x1, =0x7fffffffffffffff
    cmp x19, x1
    b.hi .Lsleep_clamp
    bl .Lmonotonic_ns
    tbnz x0, #63, .Lsleep_ret
    adds x1, x0, x19
    b.vc .Lsleep_have_deadline
.Lsleep_clamp:
    ldr x1, =0x7fffffffffffffff
.Lsleep_have_deadline:
    mov x19, x1
    bl .Lblocked_worker_enter
    mov x20, x0
.Lsleep_loop:
    ldr x1, =1000000000
    udiv x2, x19, x1
    msub x3, x2, x1, x19
    str x2, [sp]
    str x3, [sp, #8]
    mov x0, #CLOCK_MONOTONIC
    mov x1, #TIMER_ABSTIME
    mov x2, sp
    mov x3, #0
    mov x8, #SYS_CLOCK_NANOSLEEP
    svc #0
    cbz x0, .Lsleep_zero
    cmn x0, #ERR_EINTR
    b.eq .Lsleep_loop
    b .Lsleep_ret
.Lsleep_zero:
    mov x0, #0
.Lsleep_ret:
    mov x19, x0
    mov x0, x20
    bl .Lblocked_worker_leave
    mov x0, x19
    add sp, sp, #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_sleep_ns

/* .Ltimeout_deadline: x0 = timeout_ns (<0 infinite, 0 immediate, >0
 * relative).  Returns absolute CLOCK_MONOTONIC deadline or negative errno. */
.Ltimeout_deadline:
    tbnz x0, #63, .Ltd_infinite
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    bl .Lmonotonic_ns
    tbnz x0, #63, .Ltd_ret
    adds x0, x0, x19
    b.vc .Ltd_ret
    ldr x0, =0x7fffffffffffffff
.Ltd_ret:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Ltd_infinite:
    ldr x0, =0x7fffffffffffffff
    ret

/* .Lcancel_tcb: x0 = TCB that owns cancellation for the current
 * thread/task (active task TCB on a worker, else OS-thread TCB), or 0. */
.Lcancel_tcb:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Lensure_tls
    mrs x1, tpidr_el0
    cbz x1, .Lct_none
    ldr x2, [x1, #TCB_TASK_CUR]
    cbz x2, .Lct_self
    mov x0, x2
    b .Lct_done
.Lct_self:
    mov x0, x1
    b .Lct_done
.Lct_none:
    mov x0, #0
.Lct_done:
    ldp x29, x30, [sp], #16
    ret

/* .Los_tid: w0 = kernel tid of the current OS thread, cached in its TCB
 * after the first call.  Only the owning OS thread writes TCB_OS_TID, so
 * no atomics are needed.  Clobbers x0, x9; preserves x1-x8, x10-x18. */
.Los_tid:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Lensure_tls
    mrs x9, tpidr_el0
    cbz x9, .Lhot_sys
    ldr w0, [x9, #TCB_OS_TID]
    cbnz w0, .Lhot_done
.Lhot_sys:
    mov x8, #SYS_GETTID
    svc #0
    cbz x9, .Lhot_done
    str w0, [x9, #TCB_OS_TID]
.Lhot_done:
    ldp x29, x30, [sp], #16
    ret

/* .Lcancelled_now: x0 = current thread/task cancellation flag (0/1). */
.Lcancelled_now:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Lcancel_tcb
    cbz x0, .Lcn_zero
    ldr w0, [x0, #TCB_CANCEL]
    ldp x29, x30, [sp], #16
    ret
.Lcn_zero:
    mov w0, #0
    ldp x29, x30, [sp], #16
    ret

/* Mark current scheduler worker as blocked and opportunistically grow the
 * worker pool when all live workers are blocked with pending work.
 * Returns x0 = worker TCB to unmark, or 0. */
.Lblocked_worker_enter:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    bl .Lensure_tls
    mrs x1, tpidr_el0
    cbz x1, .Lbwe_none
    ldr w2, [x1, #TCB_IS_WORKER]
    cbz w2, .Lbwe_none
    ldr x2, [x1, #TCB_TASK_CUR]
    cbz x2, .Lbwe_none
    mov x19, x1
    add x0, x19, #TCB_BLOCKED
    mov w1, #1
    bl .Lxchg32
    cbnz w0, .Lbwe_none
    LOAD_ADDR x0, lang_rt_sched_blocked_workers
    bl .Latomic_inc32
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    bl .Lmaybe_grow_workers_locked
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, x19
    b .Lbwe_done
.Lbwe_none:
    mov x0, #0
.Lbwe_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* x0 = worker TCB previously marked blocked (or 0). */
.Lblocked_worker_leave:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    cbz x0, .Lbwl_done
    mov x19, x0
    add x0, x19, #TCB_BLOCKED
    stlr wzr, [x0]
    LOAD_ADDR x0, lang_rt_sched_blocked_workers
    bl .Latomic_dec32
.Lbwl_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Cancellation signal machinery.
 *
 * The cancel path sends SIGUSR1 to the target OS thread with tgkill so a
 * futex_wait / any other blocking syscall returns -EINTR immediately; the
 * runtime then re-checks the cancellation flag.  The handler is a bare
 * `ret` (zero memory accesses, no locks, no allocation, errno untouched),
 * so it is fully async-signal-safe and reentrant.  The kernel returns via
 * the sa_restorer trampoline which invokes rt_sigreturn.
 *
 * The handler is installed lazily on the first cancel (normal context,
 * not signal context), saving the previous SIGUSR1 action, and restored
 * in lang_rt_exit before exit_group.  SIGUSR1 is reserved for the runtime
 * while cancellation is in use. */
.Lcancel_sig_handler:
    ret
.Lcancel_sig_restorer:
    mov x8, #139              /* __NR_rt_sigreturn */
    svc #0

/* Lazily install the SIGUSR1 handler.  Returns x0 = 0 or negative errno. */
.Lensure_cancel_signal:
    LOAD_ADDR x1, lang_rt_cancel_sig_installed
    ldr w2, [x1]
    cmp w2, #1
    b.eq .Lecs_ok
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x0, lang_rt_cancel_sig_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_cancel_sig_installed
    ldr w2, [x1]
    cmp w2, #1
    b.eq .Lecs_unlock_ok
    sub sp, sp, #32
    LOAD_ADDR x9, .Lcancel_sig_handler
    str x9, [sp, #0]
    ldr x9, =SA_RESTORER
    str x9, [sp, #8]
    LOAD_ADDR x9, .Lcancel_sig_restorer
    str x9, [sp, #16]
    str xzr, [sp, #24]
    mov x0, #SIGUSR1
    mov x1, sp
    LOAD_ADDR x2, lang_rt_cancel_sig_old
    mov x3, #SIGSET_BYTES
    mov x8, #SYS_RT_SIGACTION
    svc #0
    add sp, sp, #32
    tbnz x0, #63, .Lecs_unlock
    LOAD_ADDR x1, lang_rt_cancel_sig_installed
    mov w2, #1
    str w2, [x1]
    mov x0, #0
    b .Lecs_unlock
.Lecs_unlock_ok:
    mov x0, #0
.Lecs_unlock:
    mov x19, x0
    LOAD_ADDR x0, lang_rt_cancel_sig_lock
    bl .Lspin_unlock
    mov x0, x19
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lecs_ok:
    mov x0, #0
    ret

/* Restore the pre-runtime SIGUSR1 action (called only from lang_rt_exit). */
.Lrestore_cancel_signal:
    LOAD_ADDR x1, lang_rt_cancel_sig_installed
    ldr w2, [x1]
    cmp w2, #1
    b.ne .Lrcs_ret
    mov x0, #SIGUSR1
    LOAD_ADDR x1, lang_rt_cancel_sig_old
    mov x2, #0
    mov x3, #SIGSET_BYTES
    mov x8, #SYS_RT_SIGACTION
    svc #0
    LOAD_ADDR x1, lang_rt_cancel_sig_installed
    str wzr, [x1]
.Lrcs_ret:
    ret

/* .Lwait_deadline: one futex wait cycle.
 * x0 = futex address, w1 = expected u32, x2 = absolute monotonic deadline
 * (0x7fff... infinite), w3 = cancellable.  Returns 0 to retry predicate,
 * -ECANCELED, -ETIMEDOUT, or another negative errno.  Cancellable waits
 * publish their futex address in the cancellation TCB; lang_rt_*_cancel
 * signals the owner and performs a targeted futex wake, so infinite waits
 * need no polling timeout. */
.Lwait_deadline:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0
    mov w20, w1
    mov x21, x2
    mov w22, w3
    mov x23, #0
    mov x24, #0
    cbz w22, .Lwd_no_cancel
    bl .Lcancel_tcb
    cbz x0, .Lwd_no_cancel
    mov x23, x0
    add x0, x23, #TCB_WAIT_ADDR
    stlr x19, [x0]
    add x0, x23, #TCB_CANCEL
    ldar w1, [x0]
    cbnz w1, .Lwd_cancel_clear
    b .Lwd_no_cancel
.Lwd_cancel_clear:
    str xzr, [x23, #TCB_WAIT_ADDR]
    mov x0, #-ERR_ECANCELED
    b .Lwd_done
.Lwd_no_cancel:
    ldr x0, =0x7fffffffffffffff
    cmp x21, x0
    b.eq .Lwd_infinite
    bl .Lmonotonic_ns
    tbnz x0, #63, .Lwd_done
    cmp x0, x21
    b.hs .Lwd_timedout
    mov x2, x21
    sub x2, x2, x0
    b .Lwd_wait
.Lwd_infinite:
    mov x2, #-1
.Lwd_wait:
    cbz w22, .Lwd_do_wait
    bl .Lblocked_worker_enter
    mov x24, x0
.Lwd_do_wait:
    mov x0, x19
    mov w1, w20
    bl lang_rt_futex_wait
    mov x20, x0
    cbz x23, .Lwd_clear_done
    str xzr, [x23, #TCB_WAIT_ADDR]
.Lwd_clear_done:
    mov x0, x24
    bl .Lblocked_worker_leave
    mov x0, x20
    cmp x0, #0
    b.ge .Lwd_retry
    cmn x0, #ERR_EAGAIN
    b.eq .Lwd_retry
    cmn x0, #ERR_EINTR
    b.eq .Lwd_retry
    cmn x0, #ERR_ETIMEDOUT
    b.eq .Lwd_retry
    b .Lwd_done
.Lwd_retry:
    mov x0, #0
    b .Lwd_done
.Lwd_timedout:
    mov x0, #-ERR_ETIMEDOUT
.Lwd_done:
    cbz x23, .Lwd_done_ret
    str xzr, [x23, #TCB_WAIT_ADDR]
.Lwd_done_ret:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* ===================================================================== */
/* Atomics (8/16/32/64-bit; explicit ordering validation)                */
/* AArch64 mapping: ld/st with acquire/release, ldaxr/stlxr RMW loops,   */
/* dmb ish fences for SeqCst loads/stores.                               */
/* ===================================================================== */

.macro DEF_ATOMIC_LOAD name, width
    .globl \name
    .type \name, %function
\name:
    cmp w1, #4
    b.hi 8f
    cmp w1, #2
    b.eq 8f
    cmp w1, #3
    b.eq 8f
    cbz w1, 1f
    .if \width == 8
    ldarb w0, [x0]
    .elseif \width == 16
    ldarh w0, [x0]
    .elseif \width == 32
    ldar w0, [x0]
    .else
    ldar x0, [x0]
    .endif
    cmp w1, #4
    b.ne 9f
    dmb ish
    b 9f
1:
    .if \width == 8
    ldrb w0, [x0]
    .elseif \width == 16
    ldrh w0, [x0]
    .elseif \width == 32
    ldr w0, [x0]
    .else
    ldr x0, [x0]
    .endif
9:
    ret
8:
    mov x0, #-ERR_EINVAL
    ret
    .size \name, .-\name
.endm

.macro DEF_ATOMIC_STORE name, width
    .globl \name
    .type \name, %function
\name:
    cmp w2, #4
    b.hi 8f
    cmp w2, #1
    b.eq 8f
    cmp w2, #3
    b.eq 8f
    cbz w2, 1f
    cmp w2, #4
    b.ne 2f
    dmb ish
2:
    .if \width == 8
    stlrb w1, [x0]
    .elseif \width == 16
    stlrh w1, [x0]
    .elseif \width == 32
    stlr w1, [x0]
    .else
    stlr x1, [x0]
    .endif
    cmp w2, #4
    b.ne 9f
    dmb ish
    b 9f
1:
    .if \width == 8
    strb w1, [x0]
    .elseif \width == 16
    strh w1, [x0]
    .elseif \width == 32
    str w1, [x0]
    .else
    str x1, [x0]
    .endif
9:
    mov x0, #0
    ret
8:
    mov x0, #-ERR_EINVAL
    ret
    .size \name, .-\name
.endm

.macro DEF_ATOMIC_CAS name, width
    .globl \name
    .type \name, %function
\name:
    cmp w3, #4
    b.hi 8f
    mov x4, x0
    .if \width == 8
    uxtb w5, w1
    uxtb w6, w2
1:
    ldaxrb w7, [x4]
    cmp w7, w5
    b.ne 2f
    stlxrb w8, w6, [x4]
    cbnz w8, 1b
2:
    mov w0, w7
    ret
    .elseif \width == 16
    uxth w5, w1
    uxth w6, w2
1:
    ldaxrh w7, [x4]
    cmp w7, w5
    b.ne 2f
    stlxrh w8, w6, [x4]
    cbnz w8, 1b
2:
    mov w0, w7
    ret
    .elseif \width == 32
    mov w5, w1
    mov w6, w2
1:
    ldaxr w7, [x4]
    cmp w7, w5
    b.ne 2f
    stlxr w8, w6, [x4]
    cbnz w8, 1b
2:
    mov w0, w7
    ret
    .else
    mov x5, x1
    mov x6, x2
1:
    ldaxr x7, [x4]
    cmp x7, x5
    b.ne 2f
    stlxr w8, x6, [x4]
    cbnz w8, 1b
2:
    mov x0, x7
    ret
    .endif
8:
    mov x0, #-ERR_EINVAL
    ret
    .size \name, .-\name
.endm

/* kind: 0 add, 1 sub, 2 swap, 3 and, 4 or, 5 xor */
.macro DEF_ATOMIC_RMW name, width, kind
    .globl \name
    .type \name, %function
\name:
    cmp w2, #4
    b.hi 8f
    mov x4, x0
    .if \width == 8
    uxtb w5, w1
    .elseif \width == 16
    uxth w5, w1
    .elseif \width == 32
    mov w5, w1
    .else
    mov x5, x1
    .endif
    .if \width == 8
1:
    ldaxrb w6, [x4]
    .elseif \width == 16
1:
    ldaxrh w6, [x4]
    .elseif \width == 32
1:
    ldaxr w6, [x4]
    .else
1:
    ldaxr x6, [x4]
    .endif
    .if \kind == 0
      .if \width == 64
    add x7, x6, x5
      .else
    add w7, w6, w5
      .endif
    .elseif \kind == 1
      .if \width == 64
    sub x7, x6, x5
      .else
    sub w7, w6, w5
      .endif
    .elseif \kind == 2
      .if \width == 64
    mov x7, x5
      .else
    mov w7, w5
      .endif
    .elseif \kind == 3
      .if \width == 64
    and x7, x6, x5
      .else
    and w7, w6, w5
      .endif
    .elseif \kind == 4
      .if \width == 64
    orr x7, x6, x5
      .else
    orr w7, w6, w5
      .endif
    .else
      .if \width == 64
    eor x7, x6, x5
      .else
    eor w7, w6, w5
      .endif
    .endif
    .if \width == 8
    stlxrb w8, w7, [x4]
    .elseif \width == 16
    stlxrh w8, w7, [x4]
    .elseif \width == 32
    stlxr w8, w7, [x4]
    .else
    stlxr w8, x7, [x4]
    .endif
    cbnz w8, 1b
    .if \width == 64
    mov x0, x6
    .else
    mov w0, w6
    .endif
    ret
8:
    mov x0, #-ERR_EINVAL
    ret
    .size \name, .-\name
.endm

DEF_ATOMIC_LOAD lang_rt_atomic_load_i8, 8
DEF_ATOMIC_LOAD lang_rt_atomic_load_i16, 16
DEF_ATOMIC_LOAD lang_rt_atomic_load_i32, 32
DEF_ATOMIC_LOAD lang_rt_atomic_load_i64, 64
DEF_ATOMIC_STORE lang_rt_atomic_store_i8, 8
DEF_ATOMIC_STORE lang_rt_atomic_store_i16, 16
DEF_ATOMIC_STORE lang_rt_atomic_store_i32, 32
DEF_ATOMIC_STORE lang_rt_atomic_store_i64, 64
DEF_ATOMIC_CAS lang_rt_atomic_cas_i8, 8
DEF_ATOMIC_CAS lang_rt_atomic_cas_i16, 16
DEF_ATOMIC_CAS lang_rt_atomic_cas_i32, 32
DEF_ATOMIC_CAS lang_rt_atomic_cas_i64, 64
DEF_ATOMIC_RMW lang_rt_atomic_fetch_add_i8, 8, 0
DEF_ATOMIC_RMW lang_rt_atomic_fetch_add_i16, 16, 0
DEF_ATOMIC_RMW lang_rt_atomic_fetch_add_i32, 32, 0
DEF_ATOMIC_RMW lang_rt_atomic_fetch_add_i64, 64, 0
DEF_ATOMIC_RMW lang_rt_atomic_fetch_sub_i8, 8, 1
DEF_ATOMIC_RMW lang_rt_atomic_fetch_sub_i16, 16, 1
DEF_ATOMIC_RMW lang_rt_atomic_fetch_sub_i32, 32, 1
DEF_ATOMIC_RMW lang_rt_atomic_fetch_sub_i64, 64, 1
DEF_ATOMIC_RMW lang_rt_atomic_swap_i8, 8, 2
DEF_ATOMIC_RMW lang_rt_atomic_swap_i16, 16, 2
DEF_ATOMIC_RMW lang_rt_atomic_swap_i32, 32, 2
DEF_ATOMIC_RMW lang_rt_atomic_swap_i64, 64, 2
DEF_ATOMIC_RMW lang_rt_atomic_fetch_and_i8, 8, 3
DEF_ATOMIC_RMW lang_rt_atomic_fetch_and_i16, 16, 3
DEF_ATOMIC_RMW lang_rt_atomic_fetch_and_i32, 32, 3
DEF_ATOMIC_RMW lang_rt_atomic_fetch_and_i64, 64, 3
DEF_ATOMIC_RMW lang_rt_atomic_fetch_or_i8, 8, 4
DEF_ATOMIC_RMW lang_rt_atomic_fetch_or_i16, 16, 4
DEF_ATOMIC_RMW lang_rt_atomic_fetch_or_i32, 32, 4
DEF_ATOMIC_RMW lang_rt_atomic_fetch_or_i64, 64, 4
DEF_ATOMIC_RMW lang_rt_atomic_fetch_xor_i8, 8, 5
DEF_ATOMIC_RMW lang_rt_atomic_fetch_xor_i16, 16, 5
DEF_ATOMIC_RMW lang_rt_atomic_fetch_xor_i32, 32, 5
DEF_ATOMIC_RMW lang_rt_atomic_fetch_xor_i64, 64, 5

/* ===================================================================== */
/* Raw futex wrappers                                                    */
/* ===================================================================== */

/* int64_t lang_rt_futex_wait(void *addr, int32_t expected, int64_t timeout_ns) */
DEFUN lang_rt_futex_wait
    sub sp, sp, #16
    mov x4, x0
    mov w5, w1
    mov x3, #0
    tbnz x2, #63, .Lfw_ready
    ldr x6, =1000000000
    udiv x7, x2, x6
    msub x9, x7, x6, x2
    str x7, [sp]
    str x9, [sp, #8]
    mov x3, sp
.Lfw_ready:
    mov x0, x4
    mov w1, #FUTEX_WAIT
    mov w2, w5
    mov x4, #0
    mov x5, #0
    mov x8, #SYS_FUTEX
    svc #0
    add sp, sp, #16
    ret
ENDF lang_rt_futex_wait

/* int64_t lang_rt_futex_wake(void *addr, int32_t count) */
DEFUN lang_rt_futex_wake
    mov w2, w1
    mov w1, #FUTEX_WAKE
    mov x4, #0
    mov x5, #0
    mov x8, #SYS_FUTEX
    svc #0
    ret
ENDF lang_rt_futex_wake

/* Internal 32-bit CAS helper: x0=ptr, w1=expected, w2=desired -> w0=old */
.Lcas32:
    mov x3, x0
    mov w4, w1
.Lcas32_loop:
    ldaxr w5, [x3]
    cmp w5, w4
    b.ne .Lcas32_done
    stlxr w6, w2, [x3]
    cbnz w6, .Lcas32_loop
.Lcas32_done:
    mov w0, w5
    ret

/* Internal 64-bit CAS helper: x0=ptr, x1=expected, x2=desired -> x0=old */
.Lcas64:
    mov x3, x0
    mov x4, x1
.Lcas64_loop:
    ldaxr x5, [x3]
    cmp x5, x4
    b.ne .Lcas64_done
    stlxr w6, x2, [x3]
    cbnz w6, .Lcas64_loop
.Lcas64_done:
    mov x0, x5
    ret

/* Internal 32-bit atomic exchange: x0=ptr, w1=val -> w0=old */
.Lxchg32:
    mov x3, x0
.Lxchg32_loop:
    ldaxr w4, [x3]
    mov w5, w4
    stlxr w6, w1, [x3]
    cbnz w6, .Lxchg32_loop
    mov w0, w4
    ret

/* ===================================================================== */
/* Mutex handles: futex-backed lock word with waiter bit                 */
/* ===================================================================== */

/* int64_t lang_rt_mutex_create(void) — legacy untyped mutex */
DEFUN lang_rt_mutex_create
    mov x0, #0
    mov x1, #0
    b .Lmutex_create_common
ENDF lang_rt_mutex_create

/* int64_t lang_rt_mutex_create_typed(uint64_t payload_size,
 *                                    const void *init) */
DEFUN lang_rt_mutex_create_typed
    cbz x0, .Lmct_bad
    mov x2, #LOCK_PAYLOAD_MAX
    cmp x0, x2
    b.hi .Lmct_bad
    b .Lmutex_create_common
.Lmct_bad:
    mov x0, #-ERR_EINVAL
    ret
ENDF lang_rt_mutex_create_typed

.Lmutex_create_common:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0             /* payload_size */
    mov x20, x1             /* init pointer */
    add x0, x19, #MUTEX_STRUCT_BYTES
    bl lang_rt_alloc
    cbz x0, .Lmc_nomem
    mov x21, x0
    mov x1, #1
    str x1, [x21, #OBJ_REF]
    str wzr, [x21, #MUTEX_WORD]
    str wzr, [x21, #MUTEX_OWNER]
    str xzr, [x21, #MUTEX_OWNER_TCB]
    str w19, [x21, #MUTEX_PAYLOAD_SIZE]
    cbz x19, .Lmc_payload_done
    add x2, x21, #MUTEX_PAYLOAD_OFF
    mov x3, #0
.Lmc_zero_loop:
    strb wzr, [x2, x3]
    add x3, x3, #1
    cmp x3, x19
    b.lo .Lmc_zero_loop
    cbz x20, .Lmc_payload_done
    mov x3, #0
.Lmc_copy_loop:
    ldrb w4, [x20, x3]
    strb w4, [x2, x3]
    add x3, x3, #1
    cmp x3, x19
    b.lo .Lmc_copy_loop
.Lmc_payload_done:
    LOAD_ADDR x0, lang_rt_mutex_handles
    mov x1, x21
    bl .Lhandle_insert
    cmn x0, #1
    b.eq .Lmc_full
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lmc_full:
    mov x0, x21
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x0, #-ERR_EAGAIN
    b .Lmc_ret
.Lmc_nomem:
    mov x0, #-ERR_ENOMEM
.Lmc_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_mutex_lock(int64_t mutex) */
DEFUN lang_rt_mutex_lock
    mov x1, #-1
    mov w2, #1
    b .Lmutex_lock_core
ENDF lang_rt_mutex_lock

/* int64_t lang_rt_mutex_lock_timeout(int64_t mutex, int64_t timeout_ns) */
DEFUN lang_rt_mutex_lock_timeout
    mov w2, #1
    b .Lmutex_lock_core
ENDF lang_rt_mutex_lock_timeout

/* Common mutex lock: x0=handle, x1=timeout_ns, w2=cancellable. */
.Lmutex_lock_core:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    mov w21, w2
    mov x22, x1
    LOAD_ADDR x1, lang_rt_mutex_handles
    bl .Lhandle_acquire
    cbz x0, .Lml_invalid
    mov x19, x0
    mov w26, #0
    tbz x22, #63, .Lml_finite
    mov w26, #1             /* infinite wait requested */
.Lml_finite:
    mov x0, x22
    bl .Ltimeout_deadline
    tbnz x0, #63, .Lml_badtime
    mov x20, x0             /* deadline */
    mov x22, #0             /* result */
    /* Self-deadlock diagnostics: remember this thread's tid (advisory
     * owner word) so re-locking a mutex the current thread owns reports
     * -EDEADLK instead of blocking forever.  Only deadline-free waits
     * (timeout_ns < 0) do so; timed waits keep their -ETIMEDOUT contract.
     * Only the owner ever stores its own tid, so a stale value can suppress
     * the diagnostic but never cause a false one. */
    bl .Los_tid
    mov w25, w0
    ldr w23, [x19, #MUTEX_WORD]
    tbnz w23, #31, .Lml_destroyed
    tst w23, #1
    b.eq .Lml_try_acquire
    ldr w24, [x19, #MUTEX_OWNER]
    cmp w24, w25
    b.ne .Lml_try_acquire
    cbnz w26, .Lml_selfdead
.Lml_try_acquire:
    add x0, x19, #MUTEX_WORD
    mov w1, #0
    mov w2, #1
    bl .Lcas32
    cbz w0, .Lml_owned
.Lml_contend:
    tbnz w0, #31, .Lml_destroyed
    cbz w0, .Lml_try_wait_acquire
    ldr w24, [x19, #MUTEX_OWNER]
    cmp w24, w25
    b.ne .Lml_not_owner
    cbnz w26, .Lml_selfdead
.Lml_not_owner:
    mov w23, w0             /* expected */
    orr w24, w23, #MUTEX_WAITER
    add x0, x19, #MUTEX_WORD
    mov w1, w23
    mov w2, w24
    bl .Lcas32
    cmp w0, w23
    b.ne .Lml_contend
    /* Cross-thread wait cycle detection for untimed waits: register this
     * thread's wait edge and walk the shared wait-for graph.  A cycle
     * reports -EDEADLK instead of blocking forever. */
    cbz w26, .Lml_do_wait
    mov x0, x19
    mov w1, #WFG_MUTEX
    mov x2, #0
    bl .Lwfg_add
    cbnz w0, .Lml_selfdead
.Lml_do_wait:
    add x0, x19, #MUTEX_WORD
    mov w1, w24
    mov x2, x20
    mov w3, w21
    bl .Lwait_deadline
    cbnz x0, .Lml_wait_err
    ldr w0, [x19, #MUTEX_WORD]
    b .Lml_contend
.Lml_try_wait_acquire:
    add x0, x19, #MUTEX_WORD
    mov w1, #0
    mov w2, #3
    bl .Lcas32
    cbz w0, .Lml_owned
    b .Lml_contend
.Lml_owned:
    str w25, [x19, #MUTEX_OWNER]
    bl .Lcancel_tcb
    str x0, [x19, #MUTEX_OWNER_TCB]
    ldr w1, [x0, #TCB_HELD]
    add w1, w1, #1
    str w1, [x0, #TCB_HELD]
    mov x22, #0
    b .Lml_release
.Lml_selfdead:
    mov x22, #-ERR_EDEADLK
    b .Lml_release
.Lml_wait_err:
    mov x22, x0
    b .Lml_release
.Lml_destroyed:
    mov x22, #-ERR_EINVAL
.Lml_release:
    bl .Lwfg_clear          /* before the mutex reference is dropped */
    mov x0, x19
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x0, x22
    b .Lml_done
.Lml_badtime:
    mov x22, x0
    mov x0, x19
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x0, x22
    b .Lml_done
.Lml_invalid:
    mov x0, #-ERR_EINVAL
.Lml_done:
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* ---- Wait-for graph --------------------------------------------------
 *
 * Nodes are thread/task TCBs (.Lcancel_tcb identity).  A TCB blocked without
 * a timeout has at most one outgoing edge: TCB_JOIN_TARGET (join) or
 * TCB_WAIT_OBJ/TCB_WAIT_KIND/TCB_WAIT_AUX (mutex, rwlock, once, condvar,
 * channel).  Both are written only under lang_rt_join_graph_lock, and a
 * waiter removes its edge under that lock before it returns, so no TCB seen
 * blocked during a walk can release a lock until the walk ends.  Untimed
 * condvar waits follow the associated mutex owner; untimed blocking channel
 * send/recv follow the opposite-side parked waiter when one is registered.
 * A lock-type wait closing a chain through a channel waiter is reported as
 * a speculative cycle (-EDEADLK): the channel operation cannot complete
 * until its peer runs, which is blocked behind the lock waiter.  Finite
 * timeouts publish no edge.
 *
 * Lifetime: a waiter's operation reference keeps its object alive while the
 * edge is published.  Owner TCBs are kept alive by .Lwfg_thread_exit, which
 * removes every owner record of an exiting TCB and then passes through the
 * graph lock before the TCB can be freed or reused. */

/* Resolve the holder a blocked waiter depends on.  x0 = wait object,
 * w1 = WFG_* kind, x2 = per-edge auxiliary pointer (TCB_WAIT_AUX; for a
 * condvar this is the associated mutex object).  Returns x0 = TCB or 0.
 * Clobbers x0/x2/x3.  A blocked reader follows only an active writer: a
 * merely pending writer may still time out. */
.Lwfg_holder_aux:
    cmp w1, #WFG_MUTEX
    b.eq .Lwh_mutex
    cmp w1, #WFG_ONCE
    b.eq .Lwh_once
    cmp w1, #WFG_COND
    b.eq .Lwh_cond
    cmp w1, #WFG_CHAN_SEND
    b.eq .Lwh_chans
    cmp w1, #WFG_CHAN_RECV
    b.eq .Lwh_chanr
    ldr x3, [x0, #RW_OWNER]
    cbnz x3, .Lwh_ret_x3
    cmp w1, #WFG_RW_WRITE
    b.ne .Lwh_none
    ldr x0, [x0, #RW_READER]
    ret
.Lwh_ret_x3:
    mov x0, x3
    ret
.Lwh_mutex:
    ldr x0, [x0, #MUTEX_OWNER_TCB]
    ret
.Lwh_once:
    ldr x0, [x0, #ONCE_RUNNER]
    ret
.Lwh_cond:
    cbz x2, .Lwh_none
    ldr x0, [x2, #MUTEX_OWNER_TCB]
    ret
.Lwh_chans:
    ldr x0, [x0, #CHAN_RECV_WAIT_TCB]
    ret
.Lwh_chanr:
    ldr x0, [x0, #CHAN_SEND_WAIT_TCB]
    ret
.Lwh_none:
    mov x0, #0
    ret

/* Graph lock held.  x0 = first TCB (or 0), x1 = waiting TCB, w2 =
 * speculative-channel flag (set for lock-wait edge additions).  Returns
 * w0 = 1 if the chain from x0 reaches x1, else 0.  A cancelled TCB is
 * about to leave its wait, so it breaks the chain.  When a lock waiter's
 * holder chain reaches a thread parked on an untimed channel wait (which
 * has no owner that must wake it), close the cycle: the waiter is blocked
 * behind a thread that cannot proceed until a channel operation completes. */
.Lwfg_walk:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov w21, #WFG_MAX_HOPS
    mov w22, w2
.Lww_loop:
    cbz x19, .Lww_none
    /* A cancelled waiter is about to leave its wait; break the chain before
     * treating it as a blocking cycle, including when it is the start node. */
    ldr w0, [x19, #TCB_CANCEL]
    cbnz w0, .Lww_none
    cmp x19, x20
    b.eq .Lww_cycle
    subs w21, w21, #1
    b.eq .Lww_none
    ldr x0, [x19, #TCB_JOIN_TARGET]
    cbnz x0, .Lww_follow
    ldr w1, [x19, #TCB_WAIT_KIND]
    ldr x0, [x19, #TCB_WAIT_OBJ]
    cbz x0, .Lww_none
    ldr x2, [x19, #TCB_WAIT_AUX]
    cmp w1, #WFG_CHAN_SEND
    b.eq .Lww_chan_node
    cmp w1, #WFG_CHAN_RECV
    b.eq .Lww_chan_node
    b .Lww_resolve
.Lww_chan_node:
    cbnz w22, .Lww_cycle
.Lww_resolve:
    bl .Lwfg_holder_aux
.Lww_follow:
    mov x19, x0
    b .Lww_loop
.Lww_none:
    mov w0, #0
    b .Lww_done
.Lww_cycle:
    mov w0, #1
.Lww_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* x0 = object the caller is about to wait on without a timeout, w1 = kind,
 * x2 = auxiliary holder pointer (associated mutex object for condvar).
 * Returns w0 = 1 if the wait would close a cycle, else 0 with the edge
 * published.  Callers must run .Lwfg_clear before dropping their object
 * reference. */
.Lwfg_add:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0
    mov w20, w1
    mov x23, x2
    bl .Lcancel_tcb
    mov x21, x0             /* waiting TCB */
    LOAD_ADDR x0, lang_rt_join_graph_lock
    bl .Lspin_lock
    mov x0, x19
    mov w1, w20
    mov x2, x23
    bl .Lwfg_holder_aux
    mov x1, x21
    mov w2, #0
    cmp w20, #WFG_MUTEX
    b.eq .Lwa_spec
    cmp w20, #WFG_ONCE
    b.eq .Lwa_spec
    cmp w20, #WFG_RW_READ
    b.eq .Lwa_spec
    cmp w20, #WFG_RW_WRITE
    b.ne .Lwa_walk
.Lwa_spec:
    mov w2, #1
.Lwa_walk:
    bl .Lwfg_walk
    mov w22, w0
    cbnz w22, .Lwa_unlock
    str w20, [x21, #TCB_WAIT_KIND]
    str x19, [x21, #TCB_WAIT_OBJ]
    str x23, [x21, #TCB_WAIT_AUX]
    cmp w20, #WFG_COND
    b.ne .Lwa_chk_cs
    str x21, [x19, #COND_WAITER_TCB]
    b .Lwa_unlock
.Lwa_chk_cs:
    cmp w20, #WFG_CHAN_SEND
    b.ne .Lwa_chk_cr
    str x21, [x19, #CHAN_SEND_WAIT_TCB]
    b .Lwa_unlock
.Lwa_chk_cr:
    cmp w20, #WFG_CHAN_RECV
    b.ne .Lwa_unlock
    str x21, [x19, #CHAN_RECV_WAIT_TCB]
.Lwa_unlock:
    LOAD_ADDR x0, lang_rt_join_graph_lock
    bl .Lspin_unlock
    mov w0, w22
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Remove the current TCB's object edge, if any, and clear any published
 * waiter pointer for condvar/channel objects. */
.Lwfg_clear:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Lcancel_tcb
    cbz x0, .Lwc_graph_ret
    ldr x1, [x0, #TCB_WAIT_OBJ]  /* only written by its owner */
    cbz x1, .Lwc_graph_ret
    mov x4, x0
    LOAD_ADDR x0, lang_rt_join_graph_lock
    bl .Lspin_lock
    ldr w5, [x4, #TCB_WAIT_KIND]
    ldr x6, [x4, #TCB_WAIT_OBJ]
    cmp w5, #WFG_COND
    b.ne .Lwc_chk_cs
    ldr x7, [x6, #COND_WAITER_TCB]
    cmp x7, x4
    b.ne .Lwc_zero
    str xzr, [x6, #COND_WAITER_TCB]
    b .Lwc_zero
.Lwc_chk_cs:
    cmp w5, #WFG_CHAN_SEND
    b.ne .Lwc_chk_cr
    ldr x7, [x6, #CHAN_SEND_WAIT_TCB]
    cmp x7, x4
    b.ne .Lwc_zero
    str xzr, [x6, #CHAN_SEND_WAIT_TCB]
    b .Lwc_zero
.Lwc_chk_cr:
    cmp w5, #WFG_CHAN_RECV
    b.ne .Lwc_zero
    ldr x7, [x6, #CHAN_RECV_WAIT_TCB]
    cmp x7, x4
    b.ne .Lwc_zero
    str xzr, [x6, #CHAN_RECV_WAIT_TCB]
.Lwc_zero:
    str xzr, [x4, #TCB_WAIT_OBJ]
    str xzr, [x4, #TCB_WAIT_AUX]
    str wzr, [x4, #TCB_WAIT_KIND]
    LOAD_ADDR x0, lang_rt_join_graph_lock
    bl .Lspin_unlock
.Lwc_graph_ret:
    ldp x29, x30, [sp], #16
    ret

/* x0 = TCB whose entry function has returned.  Forgets every lock it still
 * owns and poisons rwlocks it still holds for writing.  Runs on the exiting
 * thread before the TCB is published as finished.  The table scan happens
 * only when the TCB still owns something. */
.Lwfg_thread_exit:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0
    ldr w1, [x19, #TCB_HELD]
    cbz w1, .Lwx_barrier
    str wzr, [x19, #TCB_HELD]
    LOAD_ADDR x20, lang_rt_mutex_handles
    add x0, x20, #HANDLE_DESC_LOCK
    bl .Lspin_lock
    ldr x21, [x20, #HANDLE_DESC_ENTRIES]
    ldr x22, [x20, #HANDLE_DESC_CAP]
    cbz x21, .Lwx_mutex_done
.Lwx_mutex_loop:
    ldr x0, [x21]
    cbz x0, .Lwx_mutex_next
    add x0, x0, #MUTEX_OWNER_TCB
    mov x1, x19
    mov x2, #0
    bl .Lcas64
.Lwx_mutex_next:
    add x21, x21, #HANDLE_ENTRY_BYTES
    subs x22, x22, #1
    b.ne .Lwx_mutex_loop
.Lwx_mutex_done:
    add x0, x20, #HANDLE_DESC_LOCK
    bl .Lspin_unlock
    LOAD_ADDR x20, lang_rt_rwlock_handles
    add x0, x20, #HANDLE_DESC_LOCK
    bl .Lspin_lock
    ldr x21, [x20, #HANDLE_DESC_ENTRIES]
    ldr x22, [x20, #HANDLE_DESC_CAP]
    cbz x21, .Lwx_rw_done
.Lwx_rw_loop:
    ldr x23, [x21]
    cbz x23, .Lwx_rw_next
    ldr x0, [x23, #RW_OWNER]
    cmp x0, x19
    b.eq .Lwx_rw_fix
    ldr x0, [x23, #RW_READER]
    cmp x0, x19
    b.ne .Lwx_rw_next
.Lwx_rw_fix:
    add x0, x23, #RW_LOCK
    bl .Lspin_lock
    ldr x0, [x23, #RW_READER]
    cmp x0, x19
    b.ne .Lwx_rw_writer
    str xzr, [x23, #RW_READER]
.Lwx_rw_writer:
    ldr x0, [x23, #RW_OWNER]
    cmp x0, x19
    b.ne .Lwx_rw_unlock
    str xzr, [x23, #RW_OWNER]
    mov w0, #1
    str w0, [x23, #RW_POISON]
    ldr w0, [x23, #RW_EPOCH]
    add w0, w0, #1
    str w0, [x23, #RW_EPOCH]
.Lwx_rw_unlock:
    add x0, x23, #RW_LOCK
    bl .Lspin_unlock
    add x0, x23, #RW_EPOCH
    mov w1, #0x7fffffff
    bl lang_rt_futex_wake
.Lwx_rw_next:
    add x21, x21, #HANDLE_ENTRY_BYTES
    subs x22, x22, #1
    b.ne .Lwx_rw_loop
.Lwx_rw_done:
    add x0, x20, #HANDLE_DESC_LOCK
    bl .Lspin_unlock
.Lwx_barrier:
    /* Wait out any walk that read this TCB from an owner record. */
    LOAD_ADDR x0, lang_rt_join_graph_lock
    bl .Lspin_lock
    LOAD_ADDR x0, lang_rt_join_graph_lock
    bl .Lspin_unlock
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_mutex_trylock(int64_t mutex) */
DEFUN lang_rt_mutex_trylock
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_mutex_handles
    bl .Lhandle_acquire
    cbz x0, .Lmt_invalid
    mov x19, x0
    add x0, x19, #MUTEX_WORD
    mov w1, #0
    mov w2, #1
    bl .Lcas32
    cbz w0, .Lmt_ok
    tbnz w0, #31, .Lmt_destroyed
    /* A non-recursive mutex reports -EBUSY even for its owner;
     * lock()/lock_timeout() report -EDEADLK instead. */
    mov x20, #-ERR_EBUSY
    b .Lmt_release
.Lmt_ok:
    bl .Los_tid
    str w0, [x19, #MUTEX_OWNER]
    bl .Lcancel_tcb
    str x0, [x19, #MUTEX_OWNER_TCB]
    ldr w1, [x0, #TCB_HELD]
    add w1, w1, #1
    str w1, [x0, #TCB_HELD]
    mov x20, #0
    b .Lmt_release
.Lmt_destroyed:
    mov x20, #-ERR_EINVAL
.Lmt_release:
    mov x0, x19
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x0, x20
    b .Lmt_done
.Lmt_invalid:
    mov x0, #-ERR_EINVAL
.Lmt_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_mutex_trylock

/* int64_t lang_rt_mutex_unlock(int64_t mutex) */
DEFUN lang_rt_mutex_unlock
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_mutex_handles
    bl .Lhandle_acquire
    cbz x0, .Lmu_invalid
    mov x19, x0
    bl .Lcancel_tcb
    ldr x1, [x19, #MUTEX_OWNER_TCB]
    cmp x1, x0
    b.ne .Lmu_retry        /* unlocked by another thread: count unknown */
    ldr w1, [x0, #TCB_HELD]
    sub w1, w1, #1
    str w1, [x0, #TCB_HELD]
.Lmu_retry:
    ldr w20, [x19, #MUTEX_WORD]
    tbnz w20, #31, .Lmu_destroyed
    /* Clear ownership before publishing the unlocked word. */
    str wzr, [x19, #MUTEX_OWNER]
    str xzr, [x19, #MUTEX_OWNER_TCB]
    add x0, x19, #MUTEX_WORD
    mov w1, w20
    mov w2, #0
    bl .Lcas32
    cmp w0, w20
    b.ne .Lmu_retry
    tst w20, #MUTEX_WAITER
    b.eq .Lmu_ok
    add x0, x19, #MUTEX_WORD
    bl .Lfutex_wake_one
.Lmu_ok:
    mov x20, #0
    b .Lmu_release
.Lmu_destroyed:
    mov x20, #-ERR_EINVAL
.Lmu_release:
    mov x0, x19
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x0, x20
    b .Lmu_done
.Lmu_invalid:
    mov x0, #-ERR_EINVAL
.Lmu_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_mutex_unlock

/* int64_t lang_rt_mutex_destroy(int64_t mutex) */
DEFUN lang_rt_mutex_destroy
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0             /* handle */
    LOAD_ADDR x1, lang_rt_mutex_handles
    bl .Lhandle_acquire
    cbz x0, .Lmd_invalid
    mov x20, x0             /* object */
    add x0, x20, #MUTEX_WORD
    mov w1, #0
    mov w2, #MUTEX_DESTROYED
    bl .Lcas32
    cbz w0, .Lmd_claimed
    mov w1, #MUTEX_DESTROYED
    cmp w0, w1
    b.eq .Lmd_already
    mov x21, #-ERR_EBUSY
    b .Lmd_release_op
.Lmd_already:
    mov x21, #-ERR_EINVAL
    b .Lmd_release_op
.Lmd_claimed:
    mov x0, x19
    LOAD_ADDR x1, lang_rt_mutex_handles
    mov x2, x20
    bl .Lhandle_unlink
    cbnz x0, .Lmd_unlink_failed
    mov x0, x20
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x0, x20
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x21, #0
    b .Lmd_done
.Lmd_unlink_failed:
    mov x21, #-ERR_EINVAL
.Lmd_release_op:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    b .Lmd_done
.Lmd_invalid:
    mov x21, #-ERR_EINVAL
.Lmd_done:
    mov x0, x21
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_mutex_destroy

/* int64_t lang_rt_mutex_get(int64_t mutex, void *out, uint64_t size) */
DEFUN lang_rt_mutex_get
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0             /* handle */
    mov x20, x1             /* out */
    mov x21, x2             /* size */
    cbz x21, .Lmg_bad
    mov x3, #LOCK_PAYLOAD_MAX
    cmp x21, x3
    b.hi .Lmg_bad
    cbz x20, .Lmg_bad
    mov x0, x19
    bl lang_rt_mutex_lock
    cbnz x0, .Lmg_done
    mov x0, x19
    LOAD_ADDR x1, lang_rt_mutex_handles
    bl .Lhandle_acquire
    cbz x0, .Lmg_unlock_bad
    mov x22, x0
    ldr w1, [x22, #MUTEX_PAYLOAD_SIZE]
    cmp x1, x21
    b.ne .Lmg_release_bad
    add x2, x22, #MUTEX_PAYLOAD_OFF
    mov x3, #0
.Lmg_copy:
    ldrb w4, [x2, x3]
    strb w4, [x20, x3]
    add x3, x3, #1
    cmp x3, x21
    b.lo .Lmg_copy
    mov x0, x22
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x0, x19
    bl lang_rt_mutex_unlock
    b .Lmg_done
.Lmg_release_bad:
    mov x0, x22
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
.Lmg_unlock_bad:
    mov x0, x19
    bl lang_rt_mutex_unlock
.Lmg_bad:
    mov x0, #-ERR_EINVAL
.Lmg_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_mutex_get

/* int64_t lang_rt_mutex_set(int64_t mutex, const void *value, uint64_t size) */
DEFUN lang_rt_mutex_set
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0             /* handle */
    mov x20, x1             /* value */
    mov x21, x2             /* size */
    cbz x21, .Lms_bad
    mov x3, #LOCK_PAYLOAD_MAX
    cmp x21, x3
    b.hi .Lms_bad
    cbz x20, .Lms_bad
    mov x0, x19
    bl lang_rt_mutex_lock
    cbnz x0, .Lms_done
    mov x0, x19
    LOAD_ADDR x1, lang_rt_mutex_handles
    bl .Lhandle_acquire
    cbz x0, .Lms_unlock_bad
    mov x22, x0
    ldr w1, [x22, #MUTEX_PAYLOAD_SIZE]
    cmp x1, x21
    b.ne .Lms_release_bad
    add x2, x22, #MUTEX_PAYLOAD_OFF
    mov x3, #0
.Lms_copy:
    ldrb w4, [x20, x3]
    strb w4, [x2, x3]
    add x3, x3, #1
    cmp x3, x21
    b.lo .Lms_copy
    mov x0, x22
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x0, x19
    bl lang_rt_mutex_unlock
    b .Lms_done
.Lms_release_bad:
    mov x0, x22
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
.Lms_unlock_bad:
    mov x0, x19
    bl lang_rt_mutex_unlock
.Lms_bad:
    mov x0, #-ERR_EINVAL
.Lms_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_mutex_set

/* int64_t lang_rt_mutex_guard_get(int64_t handle, void *ptr, uint64_t size) */
DEFUN lang_rt_mutex_guard_get
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
    cbz x21, .Larm_mgg_bad
    mov x3, #LOCK_PAYLOAD_MAX
    cmp x21, x3
    b.hi .Larm_mgg_bad
    cbz x20, .Larm_mgg_bad
    mov x0, x19
    LOAD_ADDR x1, lang_rt_mutex_handles
    bl .Lhandle_acquire
    cbz x0, .Larm_mgg_bad
    mov x22, x0
    ldr w1, [x22, #MUTEX_PAYLOAD_SIZE]
    cbz w1, .Larm_mgg_rel_bad
    cmp x1, x21
    b.ne .Larm_mgg_rel_bad
    add x2, x22, #MUTEX_PAYLOAD_OFF
    mov x3, #0
.Larm_mgg_copy:
    ldrb w4, [x2, x3]
    strb w4, [x20, x3]
    add x3, x3, #1
    cmp x3, x21
    b.lo .Larm_mgg_copy
    mov x0, x22
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x0, #0
    b .Larm_mgg_done
.Larm_mgg_rel_bad:
    mov x0, x22
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
.Larm_mgg_bad:
    mov x0, #-ERR_EINVAL
.Larm_mgg_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_mutex_guard_get


/* int64_t lang_rt_mutex_guard_set(int64_t handle, void *ptr, uint64_t size) */
DEFUN lang_rt_mutex_guard_set
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
    cbz x21, .Larm_mgs_bad
    mov x3, #LOCK_PAYLOAD_MAX
    cmp x21, x3
    b.hi .Larm_mgs_bad
    cbz x20, .Larm_mgs_bad
    mov x0, x19
    LOAD_ADDR x1, lang_rt_mutex_handles
    bl .Lhandle_acquire
    cbz x0, .Larm_mgs_bad
    mov x22, x0
    ldr w1, [x22, #MUTEX_PAYLOAD_SIZE]
    cbz w1, .Larm_mgs_rel_bad
    cmp x1, x21
    b.ne .Larm_mgs_rel_bad
    add x0, x22, #MUTEX_PAYLOAD_OFF
    mov x1, x20
    mov x2, x21
    bl lang_rt_memcpy
    mov x0, x22
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
    mov x0, #0
    b .Larm_mgs_done
.Larm_mgs_rel_bad:
    mov x0, x22
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
.Larm_mgs_bad:
    mov x0, #-ERR_EINVAL
.Larm_mgs_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_mutex_guard_set

/* ===================================================================== */
/* Bounded channels: ring of heap-owned messages + futex epoch waits     */
/* ===================================================================== */

/* int64_t lang_rt_chan_create(uint64_t capacity) */
DEFUN lang_rt_chan_create
    mov x1, #0
    b .Lchan_create_common
ENDF lang_rt_chan_create

/* int64_t lang_rt_chan_create_typed(uint64_t capacity, uint64_t elem_size) */
DEFUN lang_rt_chan_create_typed
    cbz x1, .Lchan_typed_zero
    b .Lchan_create_common
.Lchan_typed_zero:
    mov x0, #-ERR_EINVAL
    ret
ENDF lang_rt_chan_create_typed

/* Common create: x0=capacity, x1=elem_size (0 = untyped). */
.Lchan_create_common:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    ldr x2, =0x7fffffff
    cmp x19, x2
    b.hi .Lcc_inval
    cmp x20, x2
    b.hi .Lcc_inval
    mov x0, #CHAN_STRUCT_BYTES
    bl lang_rt_alloc
    cbz x0, .Lcc_nomem
    mov x21, x0
    mov x1, #1
    str x1, [x21, #OBJ_REF]
    str wzr, [x21, #CHAN_STATE]
    str wzr, [x21, #CHAN_EPOCH]
    str wzr, [x21, #CHAN_ACTIVE]
    str xzr, [x21, #CHAN_COUNT]
    str xzr, [x21, #CHAN_HEAD]
    str xzr, [x21, #CHAN_TAIL]
    str x19, [x21, #CHAN_CAP]
    str xzr, [x21, #CHAN_SLOTS]
    str x20, [x21, #CHAN_ELEM_SIZE]
    str wzr, [x21, #CHAN_WAITERS]
    str wzr, [x21, #CHAN_RECV_WAITERS]
    str xzr, [x21, #CHAN_SEND_WAIT_TCB]
    str xzr, [x21, #CHAN_RECV_WAIT_TCB]
    mov x22, x19
    cbnz x22, .Lcc_ring_cap_ok
    mov x22, #1
.Lcc_ring_cap_ok:
    str x22, [x21, #CHAN_RING_CAP]
    mov x0, x22
    lsl x0, x0, #5
    bl lang_rt_alloc
    cbz x0, .Lcc_slots_nomem
    str x0, [x21, #CHAN_SLOTS]
    mov x1, #0
.Lcc_init_slots:
    cmp x1, x22
    b.hs .Lcc_slots_ready
    mov x2, x1
    lsl x2, x2, #5
    add x2, x0, x2
    str x1, [x2, #CHAN_SLOT_SEQ]
    add x1, x1, #1
    b .Lcc_init_slots
.Lcc_slots_ready:
    LOAD_ADDR x0, lang_rt_chan_handles
    mov x1, x21
    bl .Lhandle_insert
    cmn x0, #1
    b.eq .Lcc_full
    b .Lcc_done
.Lcc_full:
    mov x0, x21
    LOAD_ADDR x1, .Lfree_chan_obj
    bl .Lobj_release
    mov x0, #-ERR_EAGAIN
    b .Lcc_done
.Lcc_slots_nomem:
    mov x0, x21
    LOAD_ADDR x1, .Lfree_chan_obj
    bl .Lobj_release
    mov x0, #-ERR_ENOMEM
    b .Lcc_done
.Lcc_nomem:
    mov x0, #-ERR_ENOMEM
    b .Lcc_done
.Lcc_inval:
    mov x0, #-ERR_EINVAL
.Lcc_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_chan_elem_size(int64_t chan) */
DEFUN lang_rt_chan_elem_size
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_chan_handles
    bl .Lhandle_acquire
    cbz x0, .Lce_invalid
    mov x19, x0
    ldr x20, [x19, #CHAN_ELEM_SIZE]
    mov x0, x19
    LOAD_ADDR x1, .Lfree_chan_obj
    bl .Lobj_release
    mov x0, x20
    b .Lce_done
.Lce_invalid:
    mov x0, #-ERR_EINVAL
.Lce_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_chan_elem_size

/* int64_t lang_rt_chan_send(int64_t chan, const void *value, uint64_t size) */
DEFUN lang_rt_chan_send
    mov x4, #-1
    mov w3, #0
    b .Lchan_send_impl
ENDF lang_rt_chan_send

/* int64_t lang_rt_chan_send_timeout(... size, timeout_ns) */
DEFUN lang_rt_chan_send_timeout
    mov x4, x3
    mov w3, #0
    b .Lchan_send_impl
ENDF lang_rt_chan_send_timeout

/* int64_t lang_rt_chan_try_send(int64_t chan, const void *value, uint64_t size) */
DEFUN lang_rt_chan_try_send
    mov x4, #-1
    mov w3, #1
    b .Lchan_send_impl
ENDF lang_rt_chan_try_send

/* Atomic epoch bump + futex wake-all if waiters are present.
 * x0 = chan; preserves callee-saved registers. */
.Lchan_bump_wake:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    add x0, x19, #CHAN_EPOCH
    bl .Latomic_inc32
    ldr w0, [x19, #CHAN_WAITERS]
    cbz w0, .Lcbw_done
    add x0, x19, #CHAN_EPOCH
    bl .Lfutex_wake_all
.Lcbw_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Common send: x0=chan, x1=value, x2=size, w3=nonblock, x4=timeout_ns. */
.Lchan_send_impl:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    mov x20, x1
    mov x21, x2
    mov w22, w3
    mov x23, x4
    LOAD_ADDR x1, lang_rt_chan_handles
    bl .Lhandle_acquire
    cbz x0, .Lcs_inval
    mov x19, x0
    ldr x27, [x19, #CHAN_ELEM_SIZE]
    cbz x27, .Lcs_ptrcheck
    cmp x27, x21
    b.ne .Lcs_badsize
.Lcs_ptrcheck:
    cbz x21, .Lcs_deadline
    cbz x20, .Lcs_fault
.Lcs_deadline:
    mov x0, x23
    bl .Ltimeout_deadline
    tbnz x0, #63, .Lcs_badtime
    mov x23, x0
    mov x24, #0
    mov x25, #0
.Lcs_loop:
    ldr w0, [x19, #CHAN_STATE]
    cbnz w0, .Lcs_closed
    cbz x21, .Lcs_attempt
    cmp x21, #8
    b.ls .Lcs_check_room
    cbnz x25, .Lcs_attempt
.Lcs_check_room:
    ldr x26, [x19, #CHAN_HEAD]
    ldr x27, [x19, #CHAN_TAIL]
    sub x26, x26, x27
    ldr x27, [x19, #CHAN_CAP]
    cbz x27, .Lcs_has_room
    cmp x26, x27
    b.hs .Lcs_full
.Lcs_has_room:
    cmp x21, #8
    b.ls .Lcs_attempt
    mov x0, x21
    bl lang_rt_alloc
    cbz x0, .Lcs_nomem
    mov x25, x0
    mov x0, x25
    mov x1, x20
    mov x2, x21
    bl lang_rt_memcpy
.Lcs_attempt:
    add x0, x19, #CHAN_ACTIVE
    bl .Latomic_inc32
    dmb ish
    ldr w0, [x19, #CHAN_STATE]
    cbnz w0, .Lcs_attempt_closed
.Lcs_prod_retry:
    add x4, x19, #CHAN_HEAD
    ldar x26, [x4]                /* production position */
    ldr x1, [x19, #CHAN_RING_CAP]
    sub x4, x1, #1
    tst x1, x4
    b.ne .Lcs_slot_div
    and x2, x26, x4               /* power-of-two capacity: mask */
    b .Lcs_slot_scaled
.Lcs_slot_div:
    udiv x2, x26, x1
    msub x2, x2, x1, x26
.Lcs_slot_scaled:
    ldr x3, [x19, #CHAN_SLOTS]
    add x27, x3, x2, lsl #5       /* slot */
    add x4, x27, #CHAN_SLOT_SEQ
    ldar x3, [x4]
    subs x4, x3, x26
    cbz x4, .Lcs_claim
    b.mi .Lcs_claim_full
    b .Lcs_prod_retry
.Lcs_claim:
    mov x1, x26
    add x2, x26, #1
    add x0, x19, #CHAN_HEAD
    bl .Lcas64
    cmp x0, x26
    b.ne .Lcs_prod_retry
    str x25, [x27, #CHAN_SLOT_PTR]
    str x21, [x27, #CHAN_SLOT_LEN]
    cbnz x25, .Lcs_publish
    cbz x21, .Lcs_publish
    add x0, x27, #CHAN_SLOT_INLINE
    mov x1, x20
    mov x2, x21
    bl lang_rt_memcpy
.Lcs_publish:
    add x0, x26, #1
    add x3, x27, #CHAN_SLOT_SEQ
    stlr x0, [x3]                  /* release slot */
    ldr x0, [x19, #CHAN_CAP]
    cbnz x0, .Lcs_buffered_done
    /* Unbuffered rendezvous: stay active until recv consumes (TAIL
     * advances) or retract on timeout/cancel/close. */
    mov x0, x19
    bl .Lchan_bump_wake
    cbnz w22, .Lcs_rv_try
.Lcs_rv_loop:
    add x0, x19, #CHAN_TAIL
    ldar x0, [x0]
    cmp x0, x26
    b.hi .Lcs_rv_done
    ldr w0, [x19, #CHAN_STATE]
    cbnz w0, .Lcs_rv_retract_epipe
    ldr x1, =0x7fffffffffffffff
    cmp x23, x1
    b.ne .Lcs_rv_noedge
    mov x0, x19
    mov w1, #WFG_CHAN_SEND
    mov x2, #0
    bl .Lwfg_add
    cbnz w0, .Lcs_rv_deadlk
.Lcs_rv_noedge:
    ldr w27, [x19, #CHAN_EPOCH]
    add x0, x19, #CHAN_WAITERS
    bl .Latomic_inc32
    add x0, x19, #CHAN_EPOCH
    mov w1, w27
    mov x2, x23
    mov w3, #1
    bl .Lwait_deadline
    mov x27, x0
    bl .Lwfg_clear
    add x0, x19, #CHAN_WAITERS
    bl .Latomic_dec32
    cbz x27, .Lcs_rv_loop
    mov x28, x27
    b .Lcs_rv_retract
.Lcs_rv_deadlk:
    mov x28, #-ERR_EDEADLK
    b .Lcs_rv_retract
.Lcs_rv_try:
    ldr w0, [x19, #CHAN_RECV_WAITERS]
    cbnz w0, .Lcs_rv_done
    mov x28, #-ERR_EAGAIN
    b .Lcs_rv_retract
.Lcs_rv_retract_epipe:
    mov x28, #-ERR_EPIPE
.Lcs_rv_retract:
    add x0, x19, #CHAN_TAIL
    mov x1, x26
    add x2, x26, #1
    bl .Lcas64
    cmp x0, x26
    b.eq .Lcs_rv_retracted
.Lcs_rv_done:
    mov x25, #0
    add x0, x19, #CHAN_ACTIVE
    bl .Latomic_dec32
    mov x24, #0
    b .Lcs_release
.Lcs_rv_retracted:
    add x0, x19, #CHAN_ACTIVE
    bl .Latomic_dec32
    cbz x25, .Lcs_rv_ret_err
    mov x0, x25
    bl lang_rt_free
    mov x25, #0
.Lcs_rv_ret_err:
    mov x24, x28
    b .Lcs_release
.Lcs_buffered_done:
    mov x25, #0
    add x0, x19, #CHAN_ACTIVE
    bl .Latomic_dec32
    mov x0, x19
    bl .Lchan_bump_wake
    mov x24, #0
    b .Lcs_release
.Lcs_claim_full:
    add x0, x19, #CHAN_ACTIVE
    bl .Latomic_dec32
.Lcs_full:
    cbz w22, .Lcs_full_block
    mov x24, #-ERR_EAGAIN
    b .Lcs_free_fail
.Lcs_full_block:
    ldr w0, [x19, #CHAN_STATE]
    cbnz w0, .Lcs_closed
    ldr x1, =0x7fffffffffffffff
    cmp x23, x1
    b.ne .Lcs_full_noedge
    mov x0, x19
    mov w1, #WFG_CHAN_SEND
    mov x2, #0
    bl .Lwfg_add
    cbnz w0, .Lcs_full_deadlk
.Lcs_full_noedge:
    ldr w26, [x19, #CHAN_EPOCH]
    add x0, x19, #CHAN_WAITERS
    bl .Latomic_inc32
    add x0, x19, #CHAN_EPOCH
    mov w1, w26
    mov x2, x23
    mov w3, #1
    bl .Lwait_deadline
    mov x26, x0
    bl .Lwfg_clear
    add x0, x19, #CHAN_WAITERS
    bl .Latomic_dec32
    cbnz x26, .Lcs_wait_fail
    b .Lcs_loop
.Lcs_full_deadlk:
    mov x24, #-ERR_EDEADLK
    b .Lcs_free_fail
.Lcs_wait_fail:
    mov x24, x26
    b .Lcs_free_fail
.Lcs_attempt_closed:
    add x0, x19, #CHAN_ACTIVE
    bl .Latomic_dec32
.Lcs_closed:
    mov x24, #-ERR_EPIPE
.Lcs_free_fail:
    cbz x25, .Lcs_release
    mov x0, x25
    bl lang_rt_free
    mov x25, #0
    b .Lcs_release
.Lcs_nomem:
    mov x24, #-ERR_ENOMEM
    b .Lcs_release
.Lcs_badsize:
    mov x24, #-ERR_EINVAL
    b .Lcs_release
.Lcs_badtime:
    mov x24, x0
    b .Lcs_release
.Lcs_fault:
    mov x24, #-ERR_EFAULT
.Lcs_release:
    bl .Lwfg_clear
    mov x0, x19
    LOAD_ADDR x1, .Lfree_chan_obj
    bl .Lobj_release
    mov x0, x24
    b .Lcs_done
.Lcs_inval:
    mov x0, #-ERR_EINVAL
.Lcs_done:
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_chan_recv(int64_t chan, void *out, uint64_t size) */
DEFUN lang_rt_chan_recv
    mov x4, #-1
    mov w3, #0
    b .Lchan_recv_impl
ENDF lang_rt_chan_recv

/* int64_t lang_rt_chan_recv_timeout(... size, timeout_ns) */
DEFUN lang_rt_chan_recv_timeout
    mov x4, x3
    mov w3, #0
    b .Lchan_recv_impl
ENDF lang_rt_chan_recv_timeout

/* int64_t lang_rt_chan_try_recv(int64_t chan, void *out, uint64_t size) */
DEFUN lang_rt_chan_try_recv
    mov x4, #-1
    mov w3, #1
    b .Lchan_recv_impl
ENDF lang_rt_chan_try_recv

/* Common recv: x0=chan, x1=out, x2=size, w3=nonblock, x4=timeout_ns. */
.Lchan_recv_impl:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    mov x20, x1
    mov x21, x2
    mov w22, w3
    mov x23, x4
    LOAD_ADDR x1, lang_rt_chan_handles
    bl .Lhandle_acquire
    cbz x0, .Lcr_inval
    mov x19, x0
    ldr x27, [x19, #CHAN_ELEM_SIZE]
    cbz x27, .Lcr_ptrcheck
    cmp x27, x21
    b.ne .Lcr_badsize
.Lcr_ptrcheck:
    cbz x21, .Lcr_deadline
    cbz x20, .Lcr_fault
.Lcr_deadline:
    mov x0, x23
    bl .Ltimeout_deadline
    tbnz x0, #63, .Lcr_badtime
    mov x23, x0
    mov x24, #0
.Lcr_loop:
    add x4, x19, #CHAN_TAIL
    ldar x26, [x4]                /* consumption position */
    ldr x1, [x19, #CHAN_RING_CAP]
    sub x4, x1, #1
    tst x1, x4
    b.ne .Lcr_slot_div
    and x2, x26, x4
    b .Lcr_slot_scaled
.Lcr_slot_div:
    udiv x2, x26, x1
    msub x2, x2, x1, x26
.Lcr_slot_scaled:
    ldr x3, [x19, #CHAN_SLOTS]
    add x27, x3, x2, lsl #5
    add x4, x27, #CHAN_SLOT_SEQ
    ldar x3, [x4]
    add x4, x26, #1
    subs x5, x3, x4
    cbz x5, .Lcr_consume
    b.mi .Lcr_empty
    b .Lcr_loop
.Lcr_consume:
    ldr x28, [x27, #CHAN_SLOT_LEN]
    cmp x28, x21
    b.ne .Lcr_mismatch
    mov x1, x26
    add x2, x26, #1
    add x0, x19, #CHAN_TAIL
    bl .Lcas64
    cmp x0, x26
    b.ne .Lcr_loop
    ldr x25, [x27, #CHAN_SLOT_PTR]
    cbz x21, .Lcr_release_slot
    cbnz x25, .Lcr_release_slot
    mov x0, x20
    add x1, x27, #CHAN_SLOT_INLINE
    mov x2, x21
    bl lang_rt_memcpy
.Lcr_release_slot:
    ldr x0, [x19, #CHAN_RING_CAP]
    add x0, x26, x0
    add x3, x27, #CHAN_SLOT_SEQ
    stlr x0, [x3]
    mov x0, x19
    bl .Lchan_bump_wake
    cbz x21, .Lcr_after_copy
    cbz x25, .Lcr_ok
    mov x0, x20
    mov x1, x25
    mov x2, x21
    bl lang_rt_memcpy
.Lcr_after_copy:
    cbz x25, .Lcr_ok
    mov x0, x25
    bl lang_rt_free
.Lcr_ok:
    mov x24, #0
    b .Lcr_release
.Lcr_empty:
    ldr w0, [x19, #CHAN_STATE]
    cbnz w0, .Lcr_closed_empty
    cbnz w22, .Lcr_empty_nonblock
    ldr x1, =0x7fffffffffffffff
    cmp x23, x1
    b.ne .Lcr_empty_noedge
    mov x0, x19
    mov w1, #WFG_CHAN_RECV
    mov x2, #0
    bl .Lwfg_add
    cbnz w0, .Lcr_empty_deadlk
.Lcr_empty_noedge:
    ldr w26, [x19, #CHAN_EPOCH]
    add x0, x19, #CHAN_WAITERS
    bl .Latomic_inc32
    add x0, x19, #CHAN_RECV_WAITERS
    bl .Latomic_inc32
    add x0, x19, #CHAN_EPOCH
    mov w1, w26
    mov x2, x23
    mov w3, #1
    bl .Lwait_deadline
    mov x26, x0
    bl .Lwfg_clear
    add x0, x19, #CHAN_WAITERS
    bl .Latomic_dec32
    add x0, x19, #CHAN_RECV_WAITERS
    bl .Latomic_dec32
    cbz x26, .Lcr_loop
    mov x24, x26
    b .Lcr_release
.Lcr_empty_deadlk:
    mov x24, #-ERR_EDEADLK
    b .Lcr_release
.Lcr_empty_nonblock:
    mov x24, #-ERR_EAGAIN
    b .Lcr_release
.Lcr_closed_empty:
    mov x24, #-ERR_ENODATA
    b .Lcr_release
.Lcr_mismatch:
    mov x24, #-ERR_EINVAL
    b .Lcr_release
.Lcr_badsize:
    mov x24, #-ERR_EINVAL
    b .Lcr_release
.Lcr_badtime:
    mov x24, x0
    b .Lcr_release
.Lcr_fault:
    mov x24, #-ERR_EFAULT
.Lcr_release:
    bl .Lwfg_clear
    mov x0, x19
    LOAD_ADDR x1, .Lfree_chan_obj
    bl .Lobj_release
    mov x0, x24
    b .Lcr_done
.Lcr_inval:
    mov x0, #-ERR_EINVAL
.Lcr_done:
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_chan_close(int64_t chan) */
DEFUN lang_rt_chan_close
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_chan_handles
    bl .Lhandle_acquire
    cbz x0, .Lch_invalid
    mov x19, x0
    add x0, x19, #CHAN_STATE
    mov w1, #1
    bl .Lxchg32
    dmb ish
    mov x0, x19
    bl .Lchan_bump_wake
.Lch_wait_active:
    ldr w0, [x19, #CHAN_ACTIVE]
    cbz w0, .Lch_active_drained
    yield
    b .Lch_wait_active
.Lch_active_drained:
    mov x0, x19
    LOAD_ADDR x1, .Lfree_chan_obj
    bl .Lobj_release
    mov x20, #0
    b .Lch_done
.Lch_invalid:
    mov x20, #-ERR_EINVAL
.Lch_done:
    mov x0, x20
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_chan_close

/* int64_t lang_rt_chan_destroy(int64_t chan) */
DEFUN lang_rt_chan_destroy
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0             /* handle */
    LOAD_ADDR x1, lang_rt_chan_handles
    bl .Lhandle_acquire
    cbz x0, .Lcd_inval
    mov x20, x0             /* object */
    ldr w1, [x20, #CHAN_STATE]
    cmp w1, #1
    b.ne .Lcd_busy
.Lcd_wait_active:
    ldr w1, [x20, #CHAN_ACTIVE]
    cbz w1, .Lcd_drain_loop
    yield
    b .Lcd_wait_active
.Lcd_drain_loop:
    add x4, x20, #CHAN_TAIL
    ldar x22, [x4]
    ldr x1, [x20, #CHAN_RING_CAP]
    sub x4, x1, #1
    tst x1, x4
    b.ne .Lcd_slot_div
    and x2, x22, x4
    b .Lcd_slot_scaled
.Lcd_slot_div:
    udiv x2, x22, x1
    msub x2, x2, x1, x22
.Lcd_slot_scaled:
    ldr x3, [x20, #CHAN_SLOTS]
    add x23, x3, x2, lsl #5
    add x4, x23, #CHAN_SLOT_SEQ
    ldar x3, [x4]
    add x4, x22, #1
    sub x3, x3, x4
    tbnz x3, #63, .Lcd_drained
    cbnz x3, .Lcd_drain_loop
    mov x1, x22
    add x2, x22, #1
    add x0, x20, #CHAN_TAIL
    bl .Lcas64
    cmp x0, x22
    b.ne .Lcd_drain_loop
    ldr x24, [x23, #CHAN_SLOT_PTR]
    ldr x0, [x20, #CHAN_RING_CAP]
    add x0, x22, x0
    add x3, x23, #CHAN_SLOT_SEQ
    stlr x0, [x3]
    cbz x24, .Lcd_drain_loop
    mov x0, x24
    bl lang_rt_free
    b .Lcd_drain_loop
.Lcd_drained:
    mov x0, x19
    LOAD_ADDR x1, lang_rt_chan_handles
    mov x2, x20
    bl .Lhandle_unlink
    cbnz x0, .Lcd_unlink_failed
    mov x0, x20
    LOAD_ADDR x1, .Lfree_chan_obj
    bl .Lobj_release
    mov x0, x20
    LOAD_ADDR x1, .Lfree_chan_obj
    bl .Lobj_release
    mov x21, #0
    b .Lcd_done
.Lcd_busy:
    mov x21, #-ERR_EBUSY
    b .Lcd_release_op
.Lcd_unlink_failed:
    mov x21, #-ERR_EINVAL
.Lcd_release_op:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_chan_obj
    bl .Lobj_release
    b .Lcd_done
.Lcd_inval:
    mov x21, #-ERR_EINVAL
.Lcd_done:
    mov x0, x21
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_chan_destroy

/* ===================================================================== */
/* RwLock handles: reader/writer exclusion via spinlock + futex epoch     */
/* ===================================================================== */

/* int64_t lang_rt_rwlock_create(void) — legacy untyped rwlock */
DEFUN lang_rt_rwlock_create
    mov x0, #0
    mov x1, #0
    b .Lrwlock_create_common
ENDF lang_rt_rwlock_create

/* int64_t lang_rt_rwlock_create_typed(uint64_t payload_size,
 *                                     const void *init) */
DEFUN lang_rt_rwlock_create_typed
    cbz x0, .Lrwct_bad
    mov x2, #LOCK_PAYLOAD_MAX
    cmp x0, x2
    b.hi .Lrwct_bad
    b .Lrwlock_create_common
.Lrwct_bad:
    mov x0, #-ERR_EINVAL
    ret
ENDF lang_rt_rwlock_create_typed

.Lrwlock_create_common:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0             /* payload_size */
    mov x20, x1             /* init pointer */
    add x0, x19, #RW_STRUCT_BYTES
    bl lang_rt_alloc
    cbz x0, .Lrwc_nomem
    mov x21, x0
    mov x1, #1
    str x1, [x21, #OBJ_REF]
    str xzr, [x21, #8]
    str xzr, [x21, #16]
    str xzr, [x21, #24]
    str xzr, [x21, #32]     /* RW_OWNER */
    str xzr, [x21, #40]     /* RW_READER */
    str xzr, [x21, #48]     /* RW_POISON + RW_RWAIT */
    str xzr, [x21, #56]     /* RW_TURN */
    str w19, [x21, #RW_PAYLOAD_SIZE]
    cbz x19, .Lrwc_payload_done
    add x2, x21, #RW_PAYLOAD_OFF
    mov x3, #0
.Lrwc_zero_loop:
    strb wzr, [x2, x3]
    add x3, x3, #1
    cmp x3, x19
    b.lo .Lrwc_zero_loop
    cbz x20, .Lrwc_payload_done
    mov x3, #0
.Lrwc_copy_loop:
    ldrb w4, [x20, x3]
    strb w4, [x2, x3]
    add x3, x3, #1
    cmp x3, x19
    b.lo .Lrwc_copy_loop
.Lrwc_payload_done:
    LOAD_ADDR x0, lang_rt_rwlock_handles
    mov x1, x21
    bl .Lhandle_insert
    cmn x0, #1
    b.eq .Lrwc_full
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lrwc_full:
    mov x0, x21
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, #-ERR_EAGAIN
    b .Lrwc_ret
.Lrwc_nomem:
    mov x0, #-ERR_ENOMEM
.Lrwc_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_rwlock_read_lock(int64_t rwlock) */
DEFUN lang_rt_rwlock_read_lock
    mov x1, #-1
    b .Lrw_read_lock_core
ENDF lang_rt_rwlock_read_lock

/* int64_t lang_rt_rwlock_read_lock_timeout(int64_t rwlock, int64_t timeout_ns) */
DEFUN lang_rt_rwlock_read_lock_timeout
    b .Lrw_read_lock_core
ENDF lang_rt_rwlock_read_lock_timeout

/* The helpers below take x19 = rwlock with RW_LOCK held.  RW_READER tracks
 * one real reader (the first to arrive while none is tracked); further
 * readers are counted but not tracked. */

/* Count the current thread/task as an active reader. */
.Lrw_reader_admit:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    ldr w0, [x19, #RW_READERS]
    add w0, w0, #1
    str w0, [x19, #RW_READERS]
    ldr x0, [x19, #RW_READER]
    cbnz x0, .Lrra_ret
    bl .Lcancel_tcb
    str x0, [x19, #RW_READER]
    ldr w1, [x0, #TCB_HELD]
    add w1, w1, #1
    str w1, [x0, #TCB_HELD]
.Lrra_ret:
    ldp x29, x30, [sp], #16
    ret

/* Forget the tracked reader when it unlocks, or when no reader is left. */
.Lrw_reader_untrack:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Lcancel_tcb
    ldr x1, [x19, #RW_READER]
    cmp x1, x0
    b.ne .Lrru_last
    str xzr, [x19, #RW_READER]
    ldr w1, [x0, #TCB_HELD]
    sub w1, w1, #1
    str w1, [x0, #TCB_HELD]
    b .Lrru_ret
.Lrru_last:
    ldr w1, [x19, #RW_READERS]
    cbnz w1, .Lrru_ret
    str xzr, [x19, #RW_READER]
.Lrru_ret:
    ldp x29, x30, [sp], #16
    ret

/* Record the current thread/task as the active writer. */
.Lrw_writer_admit:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov w0, #1
    str w0, [x19, #RW_WRITER]
    bl .Lcancel_tcb
    str x0, [x19, #RW_OWNER]
    ldr w1, [x0, #TCB_HELD]
    add w1, w1, #1
    str w1, [x0, #TCB_HELD]
    ldp x29, x30, [sp], #16
    ret

/* Common read lock: x0=handle, x1=timeout_ns. */
.Lrw_read_lock_core:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x22, x1
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Lrl_invalid
    mov x19, x0
    lsr x23, x22, #63       /* 1 = no timeout */
    mov x0, x22
    bl .Ltimeout_deadline
    tbnz x0, #63, .Lrl_badtime
    mov x20, x0             /* deadline */
    mov x21, #0             /* result */
    mov x24, #0             /* counted in RW_RWAIT? */
.Lrl_loop:
    add x0, x19, #RW_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #RW_STATE]
    cmp w0, #RW_DESTROYED
    b.eq .Lrl_destroyed
    ldr w0, [x19, #RW_WRITER]
    cbnz w0, .Lrl_writer
    ldr w0, [x19, #RW_WAITERS]
    cbz w0, .Lrl_take
    /* Writers are pending.  A reader that was already waiting may use a
     * turn granted by the last write_unlock; an untimed recursive read by
     * the tracked reader is admitted because it could never be woken. */
    cbnz x24, .Lrl_turn_check
    b .Lrl_recursive
.Lrl_turn_check:
    ldr w0, [x19, #RW_TURN]
    cbnz w0, .Lrl_take
.Lrl_recursive:
    cbz x23, .Lrl_wait
    bl .Lcancel_tcb
    ldr x1, [x19, #RW_READER]
    cmp x1, x0
    b.ne .Lrl_wait
.Lrl_take:
    cbz x24, .Lrl_admit
    mov x24, #0
    ldr w0, [x19, #RW_RWAIT]
    sub w0, w0, #1
    str w0, [x19, #RW_RWAIT]
    ldr w0, [x19, #RW_TURN]
    cbz w0, .Lrl_admit
    sub w0, w0, #1
    str w0, [x19, #RW_TURN]
.Lrl_admit:
    bl .Lrw_reader_admit
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x21, #0
    b .Lrl_release
.Lrl_writer:
    ldr w0, [x19, #RW_POISON]
    cbz w0, .Lrl_wait
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x21, #-ERR_EOWNERDEAD
    b .Lrl_leave
.Lrl_wait:
    cbnz x24, .Lrl_counted
    ldr w0, [x19, #RW_RWAIT]
    add w0, w0, #1
    str w0, [x19, #RW_RWAIT]
    mov x24, #1
.Lrl_counted:
    ldr w22, [x19, #RW_EPOCH]
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    cbz x23, .Lrl_park
    mov x0, x19
    mov w1, #WFG_RW_READ
    mov x2, #0
    bl .Lwfg_add
    cbnz w0, .Lrl_deadlk
.Lrl_park:
    add x0, x19, #RW_EPOCH
    mov w1, w22
    mov x2, x20
    mov w3, #1
    bl .Lwait_deadline
    cbz x0, .Lrl_loop
    mov x21, x0
    b .Lrl_leave
.Lrl_deadlk:
    mov x21, #-ERR_EDEADLK
.Lrl_leave:
    /* Stop waiting without the lock: give back any turn that no remaining
     * waiter can use, then let writers re-check. */
    cbz x24, .Lrl_release
    add x0, x19, #RW_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #RW_RWAIT]
    sub w1, w0, #1
    str w1, [x19, #RW_RWAIT]
    ldr w2, [x19, #RW_TURN]
    cmp w2, w1
    b.ls .Lrl_turn_ok
    str w1, [x19, #RW_TURN]
.Lrl_turn_ok:
    ldr w0, [x19, #RW_EPOCH]
    add w0, w0, #1
    str w0, [x19, #RW_EPOCH]
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    add x0, x19, #RW_EPOCH
    bl .Lfutex_wake_all
    b .Lrl_release
.Lrl_destroyed:
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x21, #-ERR_EINVAL
    b .Lrl_release
.Lrl_badtime:
    mov x21, x0
.Lrl_release:
    bl .Lwfg_clear
    mov x0, x19
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, x21
    b .Lrl_done
.Lrl_invalid:
    mov x0, #-ERR_EINVAL
.Lrl_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_rwlock_read_trylock(int64_t rwlock) */
DEFUN lang_rt_rwlock_read_trylock
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Lrrt_invalid
    mov x19, x0
    add x0, x19, #RW_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #RW_STATE]
    cmp w0, #RW_DESTROYED
    b.eq .Lrrt_destroyed
    ldr w0, [x19, #RW_WRITER]
    cbnz w0, .Lrrt_busy
    ldr w0, [x19, #RW_WAITERS]
    cbnz w0, .Lrrt_busy
    bl .Lrw_reader_admit
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x20, #0
    b .Lrrt_release
.Lrrt_busy:
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x20, #-ERR_EBUSY
    b .Lrrt_release
.Lrrt_destroyed:
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x20, #-ERR_EINVAL
.Lrrt_release:
    mov x0, x19
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, x20
    b .Lrrt_done
.Lrrt_invalid:
    mov x0, #-ERR_EINVAL
.Lrrt_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_rwlock_read_trylock

/* int64_t lang_rt_rwlock_read_unlock(int64_t rwlock) */
DEFUN lang_rt_rwlock_read_unlock
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Lru_invalid
    mov x19, x0
    add x0, x19, #RW_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #RW_STATE]
    cmp w0, #RW_DESTROYED
    b.eq .Lru_inval_locked
    ldr w0, [x19, #RW_READERS]
    cbz w0, .Lru_inval_locked
    sub w0, w0, #1
    str w0, [x19, #RW_READERS]
    bl .Lrw_reader_untrack
    mov x20, #0
    ldr w0, [x19, #RW_READERS]
    cbnz w0, .Lru_unlock
    ldr w1, [x19, #RW_WAITERS]
    cbz w1, .Lru_unlock
    ldr w0, [x19, #RW_EPOCH]
    add w0, w0, #1
    str w0, [x19, #RW_EPOCH]
    mov x20, #1
.Lru_unlock:
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    cbz x20, .Lru_ok
    add x0, x19, #RW_EPOCH
    bl .Lfutex_wake_all
.Lru_ok:
    mov x20, #0
    b .Lru_release
.Lru_inval_locked:
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x20, #-ERR_EINVAL
.Lru_release:
    mov x0, x19
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, x20
    b .Lru_done
.Lru_invalid:
    mov x0, #-ERR_EINVAL
.Lru_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_rwlock_read_unlock

/* int64_t lang_rt_rwlock_write_lock(int64_t rwlock) */
DEFUN lang_rt_rwlock_write_lock
    mov x1, #-1
    b .Lrw_write_lock_core
ENDF lang_rt_rwlock_write_lock

/* int64_t lang_rt_rwlock_write_lock_timeout(int64_t rwlock, int64_t timeout_ns) */
DEFUN lang_rt_rwlock_write_lock_timeout
    b .Lrw_write_lock_core
ENDF lang_rt_rwlock_write_lock_timeout

/* Common write lock: x0=handle, x1=timeout_ns. */
.Lrw_write_lock_core:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    mov x24, x1
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Lwl_invalid
    mov x19, x0
    lsr x25, x24, #63       /* 1 = no timeout */
    mov x0, x24
    bl .Ltimeout_deadline
    tbnz x0, #63, .Lwl_badtime
    mov x20, x0             /* deadline */
    mov x21, #0             /* result */
    mov x22, #0             /* counted in RW_WAITERS? */
.Lwl_loop:
    add x0, x19, #RW_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #RW_STATE]
    cmp w0, #RW_DESTROYED
    b.eq .Lwl_destroyed
    ldr w0, [x19, #RW_WRITER]
    cbnz w0, .Lwl_writer
    ldr w0, [x19, #RW_READERS]
    cbnz w0, .Lwl_wait
    ldr w0, [x19, #RW_TURN]     /* waiting readers go first */
    cbnz w0, .Lwl_wait
    bl .Lrw_writer_admit
    cbz x22, .Lwl_acquired
    ldr w0, [x19, #RW_WAITERS]
    sub w0, w0, #1
    str w0, [x19, #RW_WAITERS]
    mov x22, #0
.Lwl_acquired:
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x21, #0
    b .Lwl_release
.Lwl_writer:
    ldr w0, [x19, #RW_POISON]
    cbz w0, .Lwl_wait
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x21, #-ERR_EOWNERDEAD
    b .Lwl_leave
.Lwl_wait:
    cbnz x22, .Lwl_counted
    ldr w0, [x19, #RW_WAITERS]
    add w0, w0, #1
    str w0, [x19, #RW_WAITERS]
    mov x22, #1
.Lwl_counted:
    ldr w23, [x19, #RW_EPOCH]
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    cbz x25, .Lwl_park
    mov x0, x19
    mov w1, #WFG_RW_WRITE
    mov x2, #0
    bl .Lwfg_add
    cbz w0, .Lwl_park
    mov x21, #-ERR_EDEADLK
    b .Lwl_leave
.Lwl_park:
    add x0, x19, #RW_EPOCH
    mov w1, w23
    mov x2, x20
    mov w3, #1
    bl .Lwait_deadline
    cbz x0, .Lwl_loop
    mov x21, x0
.Lwl_leave:
    cbz x22, .Lwl_release
    /* Leave the writer-waiting count and wake readers that were blocked
     * behind this pending writer. */
    add x0, x19, #RW_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #RW_WAITERS]
    sub w0, w0, #1
    str w0, [x19, #RW_WAITERS]
    ldr w0, [x19, #RW_EPOCH]
    add w0, w0, #1
    str w0, [x19, #RW_EPOCH]
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    add x0, x19, #RW_EPOCH
    bl .Lfutex_wake_all
    b .Lwl_release
.Lwl_destroyed:
    cbz x22, .Lwl_destroyed_uncounted
    ldr w0, [x19, #RW_WAITERS]
    sub w0, w0, #1
    str w0, [x19, #RW_WAITERS]
.Lwl_destroyed_uncounted:
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x21, #-ERR_EINVAL
    b .Lwl_release
.Lwl_badtime:
    mov x21, x0
.Lwl_release:
    bl .Lwfg_clear
    mov x0, x19
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, x21
    b .Lwl_done
.Lwl_invalid:
    mov x0, #-ERR_EINVAL
.Lwl_done:
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_rwlock_write_trylock(int64_t rwlock) */
DEFUN lang_rt_rwlock_write_trylock
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Lrwt_invalid
    mov x19, x0
    add x0, x19, #RW_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #RW_STATE]
    cmp w0, #RW_DESTROYED
    b.eq .Lrwt_destroyed
    ldr w0, [x19, #RW_WRITER]
    cbnz w0, .Lrwt_busy
    ldr w0, [x19, #RW_READERS]
    cbnz w0, .Lrwt_busy
    ldr w0, [x19, #RW_WAITERS]
    cbnz w0, .Lrwt_busy
    bl .Lrw_writer_admit
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x20, #0
    b .Lrwt_release
.Lrwt_busy:
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x20, #-ERR_EBUSY
    b .Lrwt_release
.Lrwt_destroyed:
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x20, #-ERR_EINVAL
.Lrwt_release:
    mov x0, x19
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, x20
    b .Lrwt_done
.Lrwt_invalid:
    mov x0, #-ERR_EINVAL
.Lrwt_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_rwlock_write_trylock

/* int64_t lang_rt_rwlock_write_unlock(int64_t rwlock) */
DEFUN lang_rt_rwlock_write_unlock
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Lwu_invalid
    mov x19, x0
    add x0, x19, #RW_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #RW_STATE]
    cmp w0, #RW_DESTROYED
    b.eq .Lwu_inval_locked
    ldr w0, [x19, #RW_WRITER]
    cbz w0, .Lwu_inval_locked
    bl .Lcancel_tcb
    ldr x1, [x19, #RW_OWNER]
    cmp x1, x0
    b.ne .Lwu_not_owner     /* other thread, or recovery after poison */
    ldr w1, [x0, #TCB_HELD]
    sub w1, w1, #1
    str w1, [x0, #TCB_HELD]
.Lwu_not_owner:
    str xzr, [x19, #RW_OWNER]
    str wzr, [x19, #RW_POISON]
    ldr w0, [x19, #RW_RWAIT]
    str w0, [x19, #RW_TURN]
    str wzr, [x19, #RW_WRITER]
    ldr w0, [x19, #RW_EPOCH]
    add w0, w0, #1
    str w0, [x19, #RW_EPOCH]
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    add x0, x19, #RW_EPOCH
    bl .Lfutex_wake_all
    mov x20, #0
    b .Lwu_release
.Lwu_inval_locked:
    add x0, x19, #RW_LOCK
    bl .Lspin_unlock
    mov x20, #-ERR_EINVAL
.Lwu_release:
    mov x0, x19
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, x20
    b .Lwu_done
.Lwu_invalid:
    mov x0, #-ERR_EINVAL
.Lwu_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_rwlock_write_unlock

/* int64_t lang_rt_rwlock_destroy(int64_t rwlock) */
DEFUN lang_rt_rwlock_destroy
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Lrwd_invalid
    mov x20, x0
    add x0, x20, #RW_LOCK
    bl .Lspin_lock
    ldr w0, [x20, #RW_STATE]
    cmp w0, #RW_DESTROYED
    b.eq .Lrwd_already
    ldr w0, [x20, #RW_READERS]
    cbnz w0, .Lrwd_busy
    ldr w0, [x20, #RW_WRITER]
    cbnz w0, .Lrwd_busy
    ldr w0, [x20, #RW_WAITERS]
    cbnz w0, .Lrwd_busy
    mov w0, #RW_DESTROYED
    str w0, [x20, #RW_STATE]
    ldr w0, [x20, #RW_EPOCH]
    add w0, w0, #1
    str w0, [x20, #RW_EPOCH]
    add x0, x20, #RW_LOCK
    bl .Lspin_unlock
    add x0, x20, #RW_EPOCH
    bl .Lfutex_wake_all
    mov x0, x19
    LOAD_ADDR x1, lang_rt_rwlock_handles
    mov x2, x20
    bl .Lhandle_unlink
    cbnz x0, .Lrwd_unlink_failed
    mov x0, x20
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, x20
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x21, #0
    b .Lrwd_done
.Lrwd_busy:
    add x0, x20, #RW_LOCK
    bl .Lspin_unlock
    mov x21, #-ERR_EBUSY
    b .Lrwd_release_op
.Lrwd_already:
    add x0, x20, #RW_LOCK
    bl .Lspin_unlock
    mov x21, #-ERR_EINVAL
    b .Lrwd_release_op
.Lrwd_unlink_failed:
    mov x21, #-ERR_EINVAL
.Lrwd_release_op:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    b .Lrwd_done
.Lrwd_invalid:
    mov x21, #-ERR_EINVAL
.Lrwd_done:
    mov x0, x21
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_rwlock_destroy

/* int64_t lang_rt_rwlock_get(int64_t rwlock, void *out, uint64_t size) */
DEFUN lang_rt_rwlock_get
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
    cbz x21, .Lrwg_bad
    mov x3, #LOCK_PAYLOAD_MAX
    cmp x21, x3
    b.hi .Lrwg_bad
    cbz x20, .Lrwg_bad
    mov x0, x19
    bl lang_rt_rwlock_read_lock
    cbnz x0, .Lrwg_done
    mov x0, x19
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Lrwg_unlock_bad
    mov x22, x0
    ldr w1, [x22, #RW_PAYLOAD_SIZE]
    cmp x1, x21
    b.ne .Lrwg_release_bad
    add x2, x22, #RW_PAYLOAD_OFF
    mov x3, #0
.Lrwg_copy:
    ldrb w4, [x2, x3]
    strb w4, [x20, x3]
    add x3, x3, #1
    cmp x3, x21
    b.lo .Lrwg_copy
    mov x0, x22
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, x19
    bl lang_rt_rwlock_read_unlock
    b .Lrwg_done
.Lrwg_release_bad:
    mov x0, x22
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
.Lrwg_unlock_bad:
    mov x0, x19
    bl lang_rt_rwlock_read_unlock
.Lrwg_bad:
    mov x0, #-ERR_EINVAL
.Lrwg_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_rwlock_get

/* int64_t lang_rt_rwlock_set(int64_t rwlock, const void *value,
 *                            uint64_t size) */
DEFUN lang_rt_rwlock_set
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
    cbz x21, .Lrws_bad
    mov x3, #LOCK_PAYLOAD_MAX
    cmp x21, x3
    b.hi .Lrws_bad
    cbz x20, .Lrws_bad
    mov x0, x19
    bl lang_rt_rwlock_write_lock
    cbnz x0, .Lrws_done
    mov x0, x19
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Lrws_unlock_bad
    mov x22, x0
    ldr w1, [x22, #RW_PAYLOAD_SIZE]
    cmp x1, x21
    b.ne .Lrws_release_bad
    add x2, x22, #RW_PAYLOAD_OFF
    mov x3, #0
.Lrws_copy:
    ldrb w4, [x20, x3]
    strb w4, [x2, x3]
    add x3, x3, #1
    cmp x3, x21
    b.lo .Lrws_copy
    mov x0, x22
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, x19
    bl lang_rt_rwlock_write_unlock
    b .Lrws_done
.Lrws_release_bad:
    mov x0, x22
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
.Lrws_unlock_bad:
    mov x0, x19
    bl lang_rt_rwlock_write_unlock
.Lrws_bad:
    mov x0, #-ERR_EINVAL
.Lrws_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_rwlock_set

/* int64_t lang_rt_rwlock_guard_get(int64_t handle, void *ptr, uint64_t size) */
DEFUN lang_rt_rwlock_guard_get
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
    cbz x21, .Larm_rwg_bad
    mov x3, #LOCK_PAYLOAD_MAX
    cmp x21, x3
    b.hi .Larm_rwg_bad
    cbz x20, .Larm_rwg_bad
    mov x0, x19
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Larm_rwg_bad
    mov x22, x0
    ldr w1, [x22, #RW_PAYLOAD_SIZE]
    cbz w1, .Larm_rwg_rel_bad
    cmp x1, x21
    b.ne .Larm_rwg_rel_bad
    add x2, x22, #RW_PAYLOAD_OFF
    mov x3, #0
.Larm_rwg_copy:
    ldrb w4, [x2, x3]
    strb w4, [x20, x3]
    add x3, x3, #1
    cmp x3, x21
    b.lo .Larm_rwg_copy
    mov x0, x22
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, #0
    b .Larm_rwg_done
.Larm_rwg_rel_bad:
    mov x0, x22
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
.Larm_rwg_bad:
    mov x0, #-ERR_EINVAL
.Larm_rwg_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_rwlock_guard_get


/* int64_t lang_rt_rwlock_guard_set(int64_t handle, void *ptr, uint64_t size) */
DEFUN lang_rt_rwlock_guard_set
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
    cbz x21, .Larm_rws_bad
    mov x3, #LOCK_PAYLOAD_MAX
    cmp x21, x3
    b.hi .Larm_rws_bad
    cbz x20, .Larm_rws_bad
    mov x0, x19
    LOAD_ADDR x1, lang_rt_rwlock_handles
    bl .Lhandle_acquire
    cbz x0, .Larm_rws_bad
    mov x22, x0
    ldr w1, [x22, #RW_PAYLOAD_SIZE]
    cbz w1, .Larm_rws_rel_bad
    cmp x1, x21
    b.ne .Larm_rws_rel_bad
    add x0, x22, #RW_PAYLOAD_OFF
    mov x1, x20
    mov x2, x21
    bl lang_rt_memcpy
    mov x0, x22
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
    mov x0, #0
    b .Larm_rws_done
.Larm_rws_rel_bad:
    mov x0, x22
    LOAD_ADDR x1, .Lfree_rwlock_obj
    bl .Lobj_release
.Larm_rws_bad:
    mov x0, #-ERR_EINVAL
.Larm_rws_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_rwlock_guard_set

/* ===================================================================== */
/* Condvar handles: futex sequence epoch with mutex handoff              */
/* ===================================================================== */

/* int64_t lang_rt_cond_create(void) */
DEFUN lang_rt_cond_create
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x0, #COND_STRUCT_BYTES
    bl lang_rt_alloc
    cbz x0, .Lcondc_nomem
    mov x19, x0
    mov x1, #1
    str x1, [x19, #OBJ_REF]
    str xzr, [x19, #8]
    str xzr, [x19, #16]
    str xzr, [x19, #COND_WAITER_TCB]
    LOAD_ADDR x0, lang_rt_cond_handles
    mov x1, x19
    bl .Lhandle_insert
    cmn x0, #1
    b.eq .Lcondc_full
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lcondc_full:
    mov x0, x19
    LOAD_ADDR x1, .Lfree_cond_obj
    bl .Lobj_release
    mov x0, #-ERR_EAGAIN
    b .Lcondc_ret
.Lcondc_nomem:
    mov x0, #-ERR_ENOMEM
.Lcondc_ret:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_cond_create

/* int64_t lang_rt_cond_signal(int64_t cond) */
DEFUN lang_rt_cond_signal
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_cond_handles
    bl .Lhandle_acquire
    cbz x0, .Lcsig_invalid
    mov x19, x0
    add x0, x19, #COND_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #COND_STATE]
    cmp w0, #COND_DESTROYED
    b.eq .Lcsig_destroyed
    ldr w0, [x19, #COND_SEQ]
    add w0, w0, #1
    str w0, [x19, #COND_SEQ]
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    add x0, x19, #COND_SEQ
    bl .Lfutex_wake_one
    mov x0, x19
    LOAD_ADDR x1, .Lfree_cond_obj
    bl .Lobj_release
    mov x20, #0
    b .Lcsig_done
.Lcsig_destroyed:
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    mov x0, x19
    LOAD_ADDR x1, .Lfree_cond_obj
    bl .Lobj_release
    mov x20, #-ERR_EINVAL
    b .Lcsig_done
.Lcsig_invalid:
    mov x20, #-ERR_EINVAL
.Lcsig_done:
    mov x0, x20
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_cond_signal

/* int64_t lang_rt_cond_broadcast(int64_t cond) */
DEFUN lang_rt_cond_broadcast
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_cond_handles
    bl .Lhandle_acquire
    cbz x0, .Lcb_invalid
    mov x19, x0
    add x0, x19, #COND_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #COND_STATE]
    cmp w0, #COND_DESTROYED
    b.eq .Lcb_destroyed
    ldr w0, [x19, #COND_SEQ]
    add w0, w0, #1
    str w0, [x19, #COND_SEQ]
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    add x0, x19, #COND_SEQ
    bl .Lfutex_wake_all
    mov x0, x19
    LOAD_ADDR x1, .Lfree_cond_obj
    bl .Lobj_release
    mov x20, #0
    b .Lcb_done
.Lcb_destroyed:
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    mov x0, x19
    LOAD_ADDR x1, .Lfree_cond_obj
    bl .Lobj_release
    mov x20, #-ERR_EINVAL
    b .Lcb_done
.Lcb_invalid:
    mov x20, #-ERR_EINVAL
.Lcb_done:
    mov x0, x20
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_cond_broadcast

/* int64_t lang_rt_cond_wait(int64_t cond, int64_t mutex) */
DEFUN lang_rt_cond_wait
    mov x2, #-1
    b .Lcond_wait_core
ENDF lang_rt_cond_wait

/* int64_t lang_rt_cond_wait_timeout(int64_t cond, int64_t mutex, int64_t timeout_ns) */
DEFUN lang_rt_cond_wait_timeout
    b .Lcond_wait_core
ENDF lang_rt_cond_wait_timeout

/* Common condvar wait: x0=cond, x1=mutex, x2=timeout_ns.  Untimed waits
 * publish a WFG_COND edge to the condvar with the associated mutex object as
 * auxiliary holder; finite timeouts keep their -ETIMEDOUT contract and do
 * not join the graph.  A detected wait cycle returns -EDEADLK without
 * blocking (the mutex cannot be re-acquired without completing the cycle). */
.Lcond_wait_core:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x20, x1
    mov x21, x2
    mov x24, #0             /* associated mutex object ref */
    LOAD_ADDR x1, lang_rt_cond_handles
    bl .Lhandle_acquire
    cbz x0, .Lcw_invalid
    mov x19, x0
    mov x0, x21
    bl .Ltimeout_deadline
    tbnz x0, #63, .Lcw_badtime
    mov x21, x0
    /* Keep a reference on the associated mutex object for the auxiliary
     * wait-graph holder; the handle keeps its own table reference. */
    mov x0, x20
    LOAD_ADDR x1, lang_rt_mutex_handles
    bl .Lhandle_acquire
    cbz x0, .Lcw_badmutex
    mov x24, x0
    add x0, x19, #COND_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #COND_STATE]
    cmp w0, #COND_DESTROYED
    b.eq .Lcw_destroyed_locked
    ldr w22, [x19, #COND_SEQ]
    ldr w0, [x19, #COND_WAITERS]
    add w0, w0, #1
    str w0, [x19, #COND_WAITERS]
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    mov x0, x20
    bl lang_rt_mutex_unlock
    cbnz x0, .Lcw_unlock_mutex_failed
    mov x23, #0
.Lcw_wait_loop:
    ldr x1, =0x7fffffffffffffff
    cmp x21, x1
    b.ne .Lcw_do_wait
    mov x0, x19
    mov w1, #WFG_COND
    mov x2, x24
    bl .Lwfg_add
    cbnz w0, .Lcw_deadlk
.Lcw_do_wait:
    add x0, x19, #COND_SEQ
    mov w1, w22
    mov x2, x21
    mov w3, #1
    bl .Lwait_deadline
    mov x23, x0
    bl .Lwfg_clear          /* edge ends as soon as the wait returns */
    mov x0, x23
    tbnz x0, #63, .Lcw_wait_error
    add x0, x19, #COND_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #COND_STATE]
    cmp w0, #COND_DESTROYED
    b.eq .Lcw_destroyed_waiting
    ldr w1, [x19, #COND_SEQ]
    cmp w1, w22
    b.ne .Lcw_notified
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    b .Lcw_wait_loop
.Lcw_deadlk:
    /* Cycle detected: unregister and return -EDEADLK without attempting a
     * blocking mutex re-acquire (that would close the same cycle). */
    mov x23, #-ERR_EDEADLK
    add x0, x19, #COND_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #COND_WAITERS]
    sub w0, w0, #1
    str w0, [x19, #COND_WAITERS]
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    b .Lcw_release
.Lcw_notified:
    ldr w0, [x19, #COND_WAITERS]
    sub w0, w0, #1
    str w0, [x19, #COND_WAITERS]
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    mov x0, x20
    mov x1, #-1
    mov w2, #0
    bl .Lmutex_lock_core
    mov x23, x0
    b .Lcw_release
.Lcw_wait_error:
    mov x23, x0
    add x0, x19, #COND_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #COND_WAITERS]
    sub w0, w0, #1
    str w0, [x19, #COND_WAITERS]
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    mov x0, x20
    mov x1, #-1
    mov w2, #0
    bl .Lmutex_lock_core
    cbz x0, .Lcw_release
    mov x23, x0
    b .Lcw_release
.Lcw_unlock_mutex_failed:
    mov x23, x0
    add x0, x19, #COND_LOCK
    bl .Lspin_lock
    ldr w0, [x19, #COND_WAITERS]
    sub w0, w0, #1
    str w0, [x19, #COND_WAITERS]
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    b .Lcw_release
.Lcw_destroyed_locked:
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    mov x23, #-ERR_EINVAL
    b .Lcw_release
.Lcw_destroyed_waiting:
    ldr w0, [x19, #COND_WAITERS]
    sub w0, w0, #1
    str w0, [x19, #COND_WAITERS]
    add x0, x19, #COND_LOCK
    bl .Lspin_unlock
    mov x23, #-ERR_EINVAL
    b .Lcw_release
.Lcw_badtime:
    mov x23, x0
    b .Lcw_release
.Lcw_badmutex:
    mov x23, #-ERR_EINVAL
.Lcw_release:
    bl .Lwfg_clear
    mov x0, x19
    LOAD_ADDR x1, .Lfree_cond_obj
    bl .Lobj_release
    cbz x24, .Lcw_release_done
    mov x0, x24
    LOAD_ADDR x1, .Lfree_mutex_obj
    bl .Lobj_release
.Lcw_release_done:
    mov x0, x23
    b .Lcw_done
.Lcw_invalid:
    mov x0, #-ERR_EINVAL
.Lcw_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_cond_destroy(int64_t cond) */
DEFUN lang_rt_cond_destroy
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x1, lang_rt_cond_handles
    bl .Lhandle_acquire
    cbz x0, .Lcondd_invalid
    mov x20, x0
    add x0, x20, #COND_LOCK
    bl .Lspin_lock
    ldr w0, [x20, #COND_STATE]
    cmp w0, #COND_DESTROYED
    b.eq .Lcondd_already
    ldr w0, [x20, #COND_WAITERS]
    cbnz w0, .Lcondd_busy
    mov w0, #COND_DESTROYED
    str w0, [x20, #COND_STATE]
    ldr w0, [x20, #COND_SEQ]
    add w0, w0, #1
    str w0, [x20, #COND_SEQ]
    add x0, x20, #COND_LOCK
    bl .Lspin_unlock
    add x0, x20, #COND_SEQ
    bl .Lfutex_wake_all
    mov x0, x19
    LOAD_ADDR x1, lang_rt_cond_handles
    mov x2, x20
    bl .Lhandle_unlink
    cbnz x0, .Lcondd_unlink_failed
    mov x0, x20
    LOAD_ADDR x1, .Lfree_cond_obj
    bl .Lobj_release
    mov x0, x20
    LOAD_ADDR x1, .Lfree_cond_obj
    bl .Lobj_release
    mov x21, #0
    b .Lcondd_done
.Lcondd_busy:
    add x0, x20, #COND_LOCK
    bl .Lspin_unlock
    mov x21, #-ERR_EBUSY
    b .Lcondd_release_op
.Lcondd_already:
    add x0, x20, #COND_LOCK
    bl .Lspin_unlock
    mov x21, #-ERR_EINVAL
    b .Lcondd_release_op
.Lcondd_unlink_failed:
    mov x21, #-ERR_EINVAL
.Lcondd_release_op:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_cond_obj
    bl .Lobj_release
    b .Lcondd_done
.Lcondd_invalid:
    mov x21, #-ERR_EINVAL
.Lcondd_done:
    mov x0, x21
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_cond_destroy

/* ===================================================================== */
/* Once handles: atomic state transitions + futex completion wake        */
/* ===================================================================== */

/* int64_t lang_rt_once_create(void) */
DEFUN lang_rt_once_create
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x0, #ONCE_STRUCT_BYTES
    bl lang_rt_alloc
    cbz x0, .Loncec_nomem
    mov x19, x0
    mov x1, #1
    str x1, [x19, #OBJ_REF]
    str wzr, [x19, #ONCE_STATE]
    str xzr, [x19, #ONCE_RUNNER]
    LOAD_ADDR x0, lang_rt_once_handles
    mov x1, x19
    bl .Lhandle_insert
    cmn x0, #1
    b.eq .Loncec_full
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Loncec_full:
    mov x0, x19
    LOAD_ADDR x1, .Lfree_once_obj
    bl .Lobj_release
    mov x0, #-ERR_EAGAIN
    b .Loncec_ret
.Loncec_nomem:
    mov x0, #-ERR_ENOMEM
.Loncec_ret:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_once_create

/* int64_t lang_rt_once_call(int64_t once, void (*init)(void *), void *arg) */
DEFUN lang_rt_once_call
    cbz x1, .Loc_bad_early
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x20, x1             /* init fn */
    mov x21, x2             /* arg */
    LOAD_ADDR x1, lang_rt_once_handles
    bl .Lhandle_acquire
    cbz x0, .Loc_invalid
    mov x19, x0
    mov x22, #0
.Loc_retry:
    ldr w23, [x19, #ONCE_STATE]
    mov w1, #ONCE_DESTROYED
    cmp w23, w1
    b.eq .Loc_destroyed
    cmp w23, #2
    b.eq .Loc_already
    cmp w23, #1
    b.eq .Loc_wait
    cbnz w23, .Loc_wait
    add x0, x19, #ONCE_STATE
    mov w1, #0
    mov w2, #1
    bl .Lcas32
    cbnz w0, .Loc_retry
    bl .Lcancel_tcb
    str x0, [x19, #ONCE_RUNNER]
    mov x0, x21
    blr x20
    str xzr, [x19, #ONCE_RUNNER]
    add x0, x19, #ONCE_STATE
    mov w1, #2
    bl .Lxchg32
    add x0, x19, #ONCE_STATE
    bl .Lfutex_wake_all
    mov x22, #0
    b .Loc_release
.Loc_wait:
    mov x0, x19
    mov w1, #WFG_ONCE
    mov x2, #0
    bl .Lwfg_add
    cbnz w0, .Loc_deadlk
    add x0, x19, #ONCE_STATE
    mov w1, w23
    ldr x2, =0x7fffffffffffffff
    mov w3, #1
    bl .Lwait_deadline
    tbnz x0, #63, .Loc_wait_error
    b .Loc_retry
.Loc_deadlk:
    mov x22, #-ERR_EDEADLK
    b .Loc_release
.Loc_wait_error:
    mov x22, x0
    b .Loc_release
.Loc_already:
    mov x22, #0
    b .Loc_release
.Loc_destroyed:
    mov x22, #-ERR_EINVAL
.Loc_release:
    bl .Lwfg_clear
    mov x0, x19
    LOAD_ADDR x1, .Lfree_once_obj
    bl .Lobj_release
    mov x0, x22
    b .Loc_done
.Loc_invalid:
    mov x0, #-ERR_EINVAL
.Loc_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Loc_bad_early:
    mov x0, #-ERR_EINVAL
    ret
ENDF lang_rt_once_call

/* int64_t lang_rt_once_destroy(int64_t once) */
DEFUN lang_rt_once_destroy
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x1, lang_rt_once_handles
    bl .Lhandle_acquire
    cbz x0, .Lod_invalid
    mov x20, x0
.Lod_retry:
    ldr w23, [x20, #ONCE_STATE]
    mov w1, #ONCE_DESTROYED
    cmp w23, w1
    b.eq .Lod_already
    cmp w23, #1
    b.eq .Lod_busy
    add x0, x20, #ONCE_STATE
    mov w1, w23
    mov w2, #ONCE_DESTROYED
    bl .Lcas32
    cmp w0, w23
    b.ne .Lod_retry
    add x0, x20, #ONCE_STATE
    bl .Lfutex_wake_all
    mov x0, x19
    LOAD_ADDR x1, lang_rt_once_handles
    mov x2, x20
    bl .Lhandle_unlink
    cbnz x0, .Lod_unlink_failed
    mov x0, x20
    LOAD_ADDR x1, .Lfree_once_obj
    bl .Lobj_release
    mov x0, x20
    LOAD_ADDR x1, .Lfree_once_obj
    bl .Lobj_release
    mov x21, #0
    b .Lod_done
.Lod_busy:
    mov x21, #-ERR_EBUSY
    b .Lod_release_op
.Lod_already:
    mov x21, #-ERR_EINVAL
    b .Lod_release_op
.Lod_unlink_failed:
    mov x21, #-ERR_EINVAL
.Lod_release_op:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_once_obj
    bl .Lobj_release
    b .Lod_done
.Lod_invalid:
    mov x21, #-ERR_EINVAL
.Lod_done:
    mov x0, x21
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_once_destroy

/* ===================================================================== */
/* OS threads: raw clone(2) with CLONE_THREAD + futex join               */
/* ===================================================================== */

/* Internal clone helper: x0 = child stack pointer, x1 = tcb pointer.
 * Returns 0 in the child, child tid in the parent, or negative errno.
 * Child stack must be 16-byte aligned and have the tcb stored at [sp]. */
.Lclone_thread:
    /* AArch64 raw clone: x0=flags, x1=stack, x2=parent_tidptr,
     * x3=tls, x4=child_tidptr. */
    mov x4, x1
    add x4, x4, #TCB_TID
    mov x3, x1
    mov x2, #0
    mov x1, x0
    ldr x0, =CLONE_FLAGS
    mov x8, #SYS_CLONE
    svc #0
    ret

/* int64_t lang_rt_thread_spawn(void (*entry)(void *), void *arg) */
DEFUN lang_rt_thread_spawn
    LOAD_ADDR x2, lang_rt_thread_handles
    mov w3, #0
    b .Lspawn_common
ENDF lang_rt_thread_spawn

/* Common spawn helper: x0=entry, x1=arg, x2=handle table, w3=is_task. */
.Lspawn_common:
    cbz x0, .Lspawn_einval_early
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
    mov w22, w3
    bl .Lensure_tls
    mov x0, #TCB_PAGE_BYTES
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lspawn_tcb_fail
    mov x23, x0
    mov x1, #1
    str x1, [x23, #OBJ_REF]
    str x23, [x23, #TCB_SELF]
    str x19, [x23, #TCB_ENTRY]
    str x20, [x23, #TCB_ARG]
    str w22, [x23, #TCB_IS_TASK]
    str wzr, [x23, #TCB_STATE]
    str wzr, [x23, #TCB_CANCEL]
    str wzr, [x23, #TCB_TID]
    str wzr, [x23, #TCB_EXIT_CANCEL]
    str xzr, [x23, #TCB_FRAME_COUNT]
    str xzr, [x23, #TCB_STACK_MAP]
    str xzr, [x23, #TCB_STACK_MAP_SIZE]
    ldr x0, =THREAD_STACK_TOTAL
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lspawn_stack_fail
    mov x24, x0
    mov x0, x24
    mov x1, #PAGE_BYTES
    mov w2, #PROT_NONE
    mov x8, #SYS_MPROTECT
    svc #0
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lspawn_mprotect_fail
    str x24, [x23, #TCB_STACK_MAP]
    ldr x1, =THREAD_STACK_TOTAL
    str x1, [x23, #TCB_STACK_MAP_SIZE]
    add x1, x24, #PAGE_BYTES
    str x1, [x23, #TCB_STACK_BASE]
    mov x1, #THREAD_STACK_BYTES
    str x1, [x23, #TCB_STACK_SIZE]
    add x25, x24, #THREAD_STACK_TOTAL
    mov x1, #-16
    and x25, x25, x1
    sub x25, x25, #16
    str x23, [x25]
    mov x0, x21
    mov x1, x23
    bl .Lhandle_insert
    cmn x0, #1
    b.eq .Lspawn_full
    mov x26, x0
    mov x0, x25
    mov x1, x23
    bl .Lclone_thread
    cbz x0, .Lspawn_child
    tbnz x0, #63, .Lspawn_clone_fail
    mov x0, x26
    b .Lspawn_return
.Lspawn_full:
    mov x0, x23
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    mov x0, #-ERR_EAGAIN
    b .Lspawn_return
.Lspawn_stack_fail:
    mov x27, x0
    mov x0, x23
    mov x1, #TCB_PAGE_BYTES
    bl .Lmunmap
    mov x0, x27
    b .Lspawn_return
.Lspawn_mprotect_fail:
    mov x27, x0
    mov x0, x24
    ldr x1, =THREAD_STACK_TOTAL
    bl .Lmunmap
    mov x0, x23
    mov x1, #TCB_PAGE_BYTES
    bl .Lmunmap
    mov x0, x27
    b .Lspawn_return
.Lspawn_clone_fail:
    mov x27, x0
    mov x0, x26
    mov x1, x21
    mov x2, x23
    bl .Lhandle_unlink
    cbnz x0, .Lspawn_clone_nofree
    mov x0, x23
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
.Lspawn_clone_nofree:
    mov x0, x27
    b .Lspawn_return
.Lspawn_tcb_fail:
    b .Lspawn_return
.Lspawn_return:
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lspawn_einval_early:
    mov x0, #-ERR_EINVAL
    ret

/* Thread child entry: kernel starts here on the new guarded stack with
 * x0 = 0 and tpidr_el0 = tcb.  TCB pointer is stored at [sp]. */
.Lspawn_child:
    ldr x19, [sp]
    add sp, sp, #16
    mov x29, xzr
    mov x8, #SYS_GETTID
    svc #0
    str w0, [x19, #TCB_TID]
    ldr x20, [x19, #TCB_ENTRY]
    ldr x0, [x19, #TCB_ARG]
    blr x20
    bl .Lalloc_cache_flush_cur
    mov x0, x19
    bl .Lwfg_thread_exit
    ldr w0, [x19, #TCB_CANCEL]
    str w0, [x19, #TCB_EXIT_CANCEL]
    add x0, x19, #TCB_STATE
    mov w1, #1
    bl .Lxchg32
    add x0, x19, #TCB_STATE
    bl .Lfutex_wake_all
    mov x0, #0
    mov x8, #SYS_EXIT
    svc #0
    b .

/* Join wait-for graph.  Every join without a timeout publishes one
 * waiter -> target edge in the waiter's TCB_JOIN_TARGET, guarded by
 * lang_rt_join_graph_lock.  The waiter's join reference keeps the target TCB
 * alive while the edge exists, and an edge that would close a cycle is never
 * published, so the graph stays acyclic and every walk terminates. */

/* x0 = current TCB, x1 = target TCB.  Returns x0 = 0 with the edge
 * published, or 1 if it would close a cycle.  The spinlock helpers only
 * touch x0-x3, so x9-x12 survive the calls. */
.Ljoin_edge_add:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x9, x0
    mov x10, x1
    LOAD_ADDR x0, lang_rt_join_graph_lock
    bl .Lspin_lock
    mov x0, x10
    mov x1, x9
    mov w2, #0
    bl .Lwfg_walk            /* preserves x9/x10 */
    mov w11, w0
    cbnz w11, .Ljea_unlock
    str x10, [x9, #TCB_JOIN_TARGET]
.Ljea_unlock:
    LOAD_ADDR x0, lang_rt_join_graph_lock
    bl .Lspin_unlock
    mov w0, w11
    ldp x29, x30, [sp], #16
    ret

/* Remove the current thread/task's edge, if any.  Must run before the join
 * reference on the target is dropped. */
.Ljoin_edge_clear:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl .Lcancel_tcb
    mov x9, x0
    ldr x10, [x9, #TCB_JOIN_TARGET]  /* only written by its owner */
    cbz x10, .Ljec_ret
    LOAD_ADDR x0, lang_rt_join_graph_lock
    bl .Lspin_lock
    str xzr, [x9, #TCB_JOIN_TARGET]
    LOAD_ADDR x0, lang_rt_join_graph_lock
    bl .Lspin_unlock
.Ljec_ret:
    ldp x29, x30, [sp], #16
    ret

/* Shared join helper: x0=handle, x1=table, w2=is_task, x3=timeout_ns. */
.Ljoin_common:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov w21, w2
    mov x22, x3
    bl .Lhandle_acquire
    cbz x0, .Lj_invalid
    mov x23, x0
    bl .Lensure_tls
    mrs x1, tpidr_el0
    ldr x2, [x1, #TCB_TASK_CUR]
    cbnz x2, .Lj_self_have
    mov x2, x1
.Lj_self_have:
    cmp x23, x2
    b.eq .Lj_deadlk
    mov x0, x22
    bl .Ltimeout_deadline
    tbnz x0, #63, .Lj_badtime
    mov x22, x0
    ldr x1, =0x7fffffffffffffff
    cmp x22, x1
    b.ne .Lj_wait_state     /* a timed join always ends by itself */
    bl .Lcancel_tcb
    mov x1, x23
    bl .Ljoin_edge_add
    cbnz x0, .Lj_deadlk
.Lj_wait_state:
    add x0, x23, #TCB_STATE
    ldar w0, [x0]
    cbnz w0, .Lj_wait_exit
    cbz w21, .Lj_wait_state_thread
    add x0, x23, #TCB_JOIN_WAITERS
    bl .Latomic_inc32
    add x0, x23, #TCB_STATE
    mov w1, #0
    mov x2, x22
    mov w3, #1
    bl .Lwait_deadline
    mov x24, x0
    add x0, x23, #TCB_JOIN_WAITERS
    bl .Latomic_dec32
    cbz x24, .Lj_wait_state
    mov x0, x24
    b .Lj_wait_error
.Lj_wait_state_thread:
    add x0, x23, #TCB_STATE
    mov w1, #0
    mov x2, x22
    mov w3, #1
    bl .Lwait_deadline
    tbnz x0, #63, .Lj_wait_error
    b .Lj_wait_state
.Lj_wait_exit:
    add x0, x23, #TCB_TID
    ldar w1, [x0]
    cbz w1, .Lj_exited
    add x0, x23, #TCB_TID
    mov x2, x22
    mov w3, #1
    bl .Lwait_deadline
    tbnz x0, #63, .Lj_wait_error
    b .Lj_wait_exit
.Lj_wait_error:
    mov x24, x0
    bl .Ljoin_edge_clear
    mov x0, x23
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    mov x0, x24
    b .Lj_done
.Lj_badtime:
    mov x24, x0
    mov x0, x23
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    mov x0, x24
    b .Lj_done
.Lj_exited:
    bl .Ljoin_edge_clear
    ldr w24, [x23, #TCB_EXIT_CANCEL]
    mov x0, x19
    mov x1, x20
    mov x2, x23
    bl .Lhandle_unlink
    cbnz x0, .Lj_raced
    mov x0, x23
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    mov x0, x23
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    mov x0, #0
    cbz w21, .Lj_done
    cbz w24, .Lj_done
    mov x0, #-ERR_ECANCELED
    b .Lj_done
.Lj_raced:
    mov x0, x23
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    mov x0, #-ERR_EINVAL
    b .Lj_done
.Lj_invalid:
    mov x0, #-ERR_EINVAL
    b .Lj_done
.Lj_deadlk:
    mov x0, x23
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    mov x0, #-ERR_EDEADLK
.Lj_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_thread_join(int64_t handle) */
DEFUN lang_rt_thread_join
    LOAD_ADDR x1, lang_rt_thread_handles
    mov w2, #0
    mov x3, #-1
    b .Ljoin_common
ENDF lang_rt_thread_join

/* int64_t lang_rt_thread_join_timeout(int64_t handle, int64_t timeout_ns) */
DEFUN lang_rt_thread_join_timeout
    mov x3, x1
    LOAD_ADDR x1, lang_rt_thread_handles
    mov w2, #0
    b .Ljoin_common
ENDF lang_rt_thread_join_timeout

/* int64_t lang_rt_task_join(int64_t handle) */
DEFUN lang_rt_task_join
    LOAD_ADDR x1, lang_rt_task_handles
    mov w2, #1
    mov x3, #-1
    b .Ljoin_common
ENDF lang_rt_task_join

/* int64_t lang_rt_task_join_timeout(int64_t handle, int64_t timeout_ns) */
DEFUN lang_rt_task_join_timeout
    mov x3, x1
    LOAD_ADDR x1, lang_rt_task_handles
    mov w2, #1
    b .Ljoin_common
ENDF lang_rt_task_join_timeout

DEFUN lang_rt_thread_yield
    mov x8, #SYS_SCHED_YIELD
    svc #0
    ret
ENDF lang_rt_thread_yield

DEFUN lang_rt_task_yield
    mov x8, #SYS_SCHED_YIELD
    svc #0
    ret
ENDF lang_rt_task_yield

/* Common cancel helper: x0=handle, x1=table. */
.Lcancel_common:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    bl .Lhandle_acquire
    cbz x0, .Lcancel_invalid
    mov x19, x0
    add x0, x19, #TCB_CANCEL
    mov w1, #1
    bl .Lxchg32
    /* Deliver SIGUSR1 to the target OS thread (active task runner tid for
     * tasks, own tid for threads) so any blocking syscall returns EINTR.
     * The handler is a bare ret; installation is lazy and process-wide. */
    ldr w20, [x19, #TCB_TID]
    cbz w20, .Lcancel_wake_loop
    bl .Lensure_cancel_signal
    tbnz x0, #63, .Lcancel_wake_loop
    mov x8, #SYS_GETPID
    svc #0
    mov w0, w0
    mov w1, w20
    mov w2, #SIGUSR1
    mov x8, #SYS_TGKILL
    svc #0
    /* Targeted futex wake + handshake closes the register/check vs
     * futex_wait-entry race: keep waking while the target still has a
     * wait address published.  The target clears it as soon as the wake
     * (or signal EINTR) returns to the predicate loop. */
.Lcancel_wake_loop:
    add x0, x19, #TCB_WAIT_ADDR
    ldar x0, [x0]
    cbz x0, .Lcancel_no_wake
    bl .Lfutex_wake_all
    mov x8, #SYS_SCHED_YIELD
    svc #0
    b .Lcancel_wake_loop
.Lcancel_no_wake:
    mov x0, x19
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    mov x0, #0
    b .Lcancel_done
.Lcancel_invalid:
    mov x0, #-ERR_EINVAL
.Lcancel_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

DEFUN lang_rt_thread_cancel
    LOAD_ADDR x1, lang_rt_thread_handles
    b .Lcancel_common
ENDF lang_rt_thread_cancel

DEFUN lang_rt_task_cancel
    LOAD_ADDR x1, lang_rt_task_handles
    b .Lcancel_common
ENDF lang_rt_task_cancel

DEFUN lang_rt_thread_cancelled
    b .Lcancelled_now
ENDF lang_rt_thread_cancelled

DEFUN lang_rt_task_cancelled
    b .Lcancelled_now
ENDF lang_rt_task_cancelled

/* ===================================================================== */
/* ABI v5 bounded M:N task scheduler, task pools, timers                 */
/* ===================================================================== */

/* ---- Task stack pool (guarded 512 KiB stacks, bounded cache) -------- */

/* x0 = usable stack base -> maps back to guard base = x0 - PAGE_BYTES */
.Ltask_stack_release:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x0, lang_rt_sched_stack_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_stack_cached
    ldr x2, [x1]
    cmp x2, #TASK_STACK_POOL_MAX
    b.hs .Ltsr_full
    LOAD_ADDR x1, lang_rt_sched_stack_head
    ldr x2, [x1]
    str x2, [x19]
    str x19, [x1]
    LOAD_ADDR x1, lang_rt_sched_stack_cached
    ldr x2, [x1]
    add x2, x2, #1
    str x2, [x1]
    LOAD_ADDR x0, lang_rt_sched_stack_lock
    bl .Lspin_unlock
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Ltsr_full:
    LOAD_ADDR x0, lang_rt_sched_stack_lock
    bl .Lspin_unlock
    sub x0, x19, #PAGE_BYTES
    ldr x1, =THREAD_STACK_TOTAL
    bl .Lmunmap
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Returns x0 = usable stack base or negative errno. */
.Ltask_stack_acquire:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x0, lang_rt_sched_stack_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_stack_head
    ldr x19, [x1]
    cbz x19, .Ltsa_empty
    ldr x2, [x19]
    str x2, [x1]
    LOAD_ADDR x1, lang_rt_sched_stack_cached
    ldr x2, [x1]
    sub x2, x2, #1
    str x2, [x1]
    LOAD_ADDR x0, lang_rt_sched_stack_lock
    bl .Lspin_unlock
    mov x0, x19
    b .Ltsa_done
.Ltsa_empty:
    LOAD_ADDR x0, lang_rt_sched_stack_lock
    bl .Lspin_unlock
    ldr x0, =THREAD_STACK_TOTAL
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Ltsa_done
    mov x19, x0
    mov x0, x19
    mov x1, #PAGE_BYTES
    mov w2, #PROT_NONE
    mov x8, #SYS_MPROTECT
    svc #0
    mov x1, #-4095
    cmp x0, x1
    b.hs .Ltsa_mprot_fail
    LOAD_ADDR x0, lang_rt_sched_stack_created
    bl .Lref_inc
    add x0, x19, #PAGE_BYTES
    b .Ltsa_done
.Ltsa_mprot_fail:
    mov x20, x0
    mov x0, x19
    ldr x1, =THREAD_STACK_TOTAL
    bl .Lmunmap
    mov x0, x20
.Ltsa_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Unmap every cached task stack (caller ensures no task is running). */
.Ltask_stack_pool_drain:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x0, lang_rt_sched_stack_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_stack_head
    ldr x19, [x1]
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_stack_cached
    str xzr, [x1]
    LOAD_ADDR x0, lang_rt_sched_stack_lock
    bl .Lspin_unlock
.Ltspd_loop:
    cbz x19, .Ltspd_done
    ldr x20, [x19]
    sub x0, x19, #PAGE_BYTES
    ldr x1, =THREAD_STACK_TOTAL
    bl .Lmunmap
    mov x19, x20
    b .Ltspd_loop
.Ltspd_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* ---- Task TCB pool (bounded cache of TCB_TASK_STRUCT_BYTES TCBs) ------ */

.Ltask_tcb_pool_release:
    LOAD_ADDR x1, lang_rt_sched_started
    ldr w2, [x1]
    cbz w2, .Lttpr_free_direct
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x0, lang_rt_sched_tcb_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_started
    ldr w2, [x1]
    cbz w2, .Lttpr_full
    LOAD_ADDR x1, lang_rt_sched_tcb_cached
    ldr x2, [x1]
    cmp x2, #TASK_TCB_POOL_MAX
    b.hs .Lttpr_full
    LOAD_ADDR x1, lang_rt_sched_tcb_head
    ldr x2, [x1]
    str x2, [x19, #TCB_NEXT]
    str x19, [x1]
    LOAD_ADDR x1, lang_rt_sched_tcb_cached
    ldr x2, [x1]
    add x2, x2, #1
    str x2, [x1]
    LOAD_ADDR x0, lang_rt_sched_tcb_lock
    bl .Lspin_unlock
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lttpr_full:
    LOAD_ADDR x0, lang_rt_sched_tcb_lock
    bl .Lspin_unlock
    mov x0, x19
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    b lang_rt_free
.Lttpr_free_direct:
    b lang_rt_free

.Ltask_tcb_acquire:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x0, lang_rt_sched_tcb_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_tcb_head
    ldr x19, [x1]
    cbz x19, .Ltta_alloc
    ldr x2, [x19, #TCB_NEXT]
    str x2, [x1]
    LOAD_ADDR x1, lang_rt_sched_tcb_cached
    ldr x2, [x1]
    sub x2, x2, #1
    str x2, [x1]
    LOAD_ADDR x0, lang_rt_sched_tcb_lock
    bl .Lspin_unlock
    mov x0, x19
    b .Ltta_done
.Ltta_alloc:
    LOAD_ADDR x0, lang_rt_sched_tcb_lock
    bl .Lspin_unlock
    mov x0, #TCB_TASK_STRUCT_BYTES
    bl lang_rt_alloc
.Ltta_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.Ltask_tcb_pool_drain:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x0, lang_rt_sched_tcb_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_tcb_head
    ldr x19, [x1]
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_tcb_cached
    str xzr, [x1]
    LOAD_ADDR x0, lang_rt_sched_tcb_lock
    bl .Lspin_unlock
.Lttpd_loop:
    cbz x19, .Lttpd_done
    ldr x20, [x19, #TCB_NEXT]
    mov x0, x19
    bl lang_rt_free
    mov x19, x20
    b .Lttpd_loop
.Lttpd_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* ---- Worker creation and loop --------------------------------------- */

/* Called with scheduler lock held. x0 = worker index.
 * Returns x0 = 0 on success or negative errno. */
.Lworker_create:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0
    mov x0, #TCB_PAGE_BYTES
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lwc_done
    mov x20, x0
    ldr x0, =THREAD_STACK_TOTAL
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lwc_stack_fail
    mov x21, x0
    mov x0, x21
    mov x1, #PAGE_BYTES
    mov w2, #PROT_NONE
    mov x8, #SYS_MPROTECT
    svc #0
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lwc_mprot_fail
    mov x1, #1
    str x1, [x20, #OBJ_REF]
    str x20, [x20, #TCB_SELF]
    str xzr, [x20, #TCB_ENTRY]
    str xzr, [x20, #TCB_ARG]
    str x21, [x20, #TCB_STACK_MAP]
    ldr x1, =THREAD_STACK_TOTAL
    str x1, [x20, #TCB_STACK_MAP_SIZE]
    add x1, x21, #PAGE_BYTES
    str x1, [x20, #TCB_STACK_BASE]
    mov x1, #THREAD_STACK_BYTES
    str x1, [x20, #TCB_STACK_SIZE]
    str wzr, [x20, #TCB_STATE]
    str wzr, [x20, #TCB_CANCEL]
    str wzr, [x20, #TCB_TID]
    str wzr, [x20, #TCB_EXIT_CANCEL]
    str wzr, [x20, #TCB_IS_TASK]
    mov w1, #1
    str w1, [x20, #TCB_IS_WORKER]
    str xzr, [x20, #TCB_FRAME_COUNT]
    str xzr, [x20, #TCB_TASK_CUR]
    str x19, [x20, #TCB_NEXT]  /* worker index (never run-queued) */
    str xzr, [x20, #TCB_DEADLINE]
    str xzr, [x20, #TCB_DELAY_NEXT]
    add x23, x21, #THREAD_STACK_TOTAL
    mov x1, #-16
    and x23, x23, x1
    sub x23, x23, #16
    str x20, [x23]
    bl .Lensure_tls
    mov x0, x23
    mov x1, x20
    bl .Lclone_thread
    cbz x0, .Lworker_child
    tbnz x0, #63, .Lwc_clone_fail
    LOAD_ADDR x1, lang_rt_sched_worker_tcbs
    str x20, [x1, x19, lsl #3]
    LOAD_ADDR x1, lang_rt_sched_live_workers
    ldr x2, [x1]
    add x2, x2, #1
    str x2, [x1]
    mov x0, #0
    b .Lwc_done
.Lwc_clone_fail:
    mov x22, x0
    mov x0, x21
    ldr x1, =THREAD_STACK_TOTAL
    bl .Lmunmap
    b .Lwc_free_tcb
.Lwc_mprot_fail:
    mov x22, x0
    mov x0, x21
    ldr x1, =THREAD_STACK_TOTAL
    bl .Lmunmap
    b .Lwc_free_tcb
.Lwc_stack_fail:
    mov x22, x0
.Lwc_free_tcb:
    mov x0, x20
    mov x1, #TCB_PAGE_BYTES
    bl .Lmunmap
    mov x0, x22
.Lwc_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Worker child entry: tcb pointer stored at [sp]. */
.Lworker_child:
    ldr x19, [sp]
    add sp, sp, #16
    mov x29, xzr
    mov x8, #SYS_GETTID
    svc #0
    str w0, [x19, #TCB_TID]
    mov x0, x19
    bl .Lworker_loop
    bl .Lalloc_cache_flush_cur
    add x0, x19, #TCB_STATE
    mov w1, #1
    bl .Lxchg32
    add x0, x19, #TCB_STATE
    bl .Lfutex_wake_all
    mov x0, #0
    mov x8, #SYS_EXIT
    svc #0
    b .

/* Worker body: x0 = worker tcb.  Returns when shutdown is requested. */
.Lworker_loop:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    mov x19, x0
    ldr x26, [x19, #TCB_NEXT]  /* worker index (stable in worker TCB) */
.Lwl_retry:
    /* Run-queue pop: own per-worker FIFO first, then steal from peers,
     * taking only the lock of the queue being popped. */
    mov x0, x26
    bl .Llq_pop
    mov x20, x0
    cbnz x20, .Lwl_run_task
    /* Work stealing: scan peers round-robin starting at (idx+1) % live. */
    mov x21, #1
.Lwl_steal_loop:
    LOAD_ADDR x1, lang_rt_sched_live_workers
    ldr x2, [x1]
    cmp x21, x2
    b.hs .Lwl_check_delay
    add x4, x26, x21
    cmp x4, x2
    b.lo .Lwl_steal_idx_ok
    sub x4, x4, x2
.Lwl_steal_idx_ok:
    mov x0, x4
    bl .Llq_pop
    mov x20, x0
    cbnz x20, .Lwl_run_task
    add x21, x21, #1
    b .Lwl_steal_loop
/* No runnable task seen: re-check under the scheduler lock, then sleep on the
 * scheduler wake futex.  Enqueues hold the scheduler lock, so a zero
 * queue_depth here means none can be missed.  Delayed tasks and timers are
 * promoted/fired by the dedicated timer thread. */
.Lwl_check_delay:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_shutdown
    ldr w2, [x1]
    cbnz w2, .Lwl_exit_locked
    LOAD_ADDR x1, lang_rt_sched_queue_depth
    ldr x2, [x1]
    cbz x2, .Lwl_sleep
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    yield
    b .Lwl_retry
.Lwl_sleep:
    LOAD_ADDR x1, lang_rt_sched_wake
    ldr w24, [x1]
    LOAD_ADDR x1, lang_rt_sched_sleepers
    ldr w2, [x1]
    add w2, w2, #1
    str w2, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    LOAD_ADDR x0, lang_rt_sched_wake
    mov w1, w24
    mov x2, #-1
    bl lang_rt_futex_wait
    LOAD_ADDR x1, lang_rt_sched_sleepers
    mov x0, x1
    bl .Latomic_dec32
    b .Lwl_retry

.Lwl_run_task:
    mov x0, x19
    mov x1, x20
    bl .Lworker_run_task
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    LOAD_ADDR x0, lang_rt_sched_active
    bl .Latomic_dec64      /* poppers increment it unlocked */
    LOAD_ADDR x1, lang_rt_sched_tasks_completed
    ldr x2, [x1]
    add x2, x2, #1
    str x2, [x1]
    add x0, x20, #TCB_STATE
    mov w1, #1
    bl .Lxchg32
    add x1, x20, #TCB_JOIN_WAITERS
    ldar w1, [x1]
    cbz w1, .Lwl_no_task_wake
    add x0, x20, #TCB_STATE
    bl .Lfutex_wake_all
.Lwl_no_task_wake:
    mov x25, #0
    LOAD_ADDR x1, lang_rt_sched_queue_depth
    ldr x2, [x1]
    LOAD_ADDR x1, lang_rt_sched_delay_depth
    ldr x3, [x1]
    orr x2, x2, x3
    LOAD_ADDR x1, lang_rt_sched_active
    ldr x3, [x1]
    orr x2, x2, x3
    cbnz x2, .Lwl_complete_unlock
    LOAD_ADDR x1, lang_rt_sched_idle
    ldr w2, [x1]
    add w2, w2, #1
    str w2, [x1]
    mov x25, #1
.Lwl_complete_unlock:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    cbz x25, .Lwl_release_run_ref
    LOAD_ADDR x0, lang_rt_sched_idle
    bl .Lfutex_wake_all
.Lwl_release_run_ref:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    b .Lwl_retry
.Lwl_exit_locked:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* ---- Dedicated timer thread ----------------------------------------- */
/* x0 = queue index (< TASK_MAX_WORKERS).  Pop the oldest task of that local
 * queue under its own lock; returns x0 = task or 0.  active is raised before
 * queue_depth is lowered, so a reader that loads queue_depth first always
 * sees a task in transit. */
.Llq_pop:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x1, lang_rt_sched_lq_head
    ldr x0, [x1, x19, lsl #3]  /* unlocked hint; sleepers re-check depth */
    cbz x0, .Llqp_empty
    lsl x20, x19, #6
    LOAD_ADDR x0, lang_rt_sched_lq_lock
    add x20, x0, x20
    mov x0, x20
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_lq_head
    ldr x21, [x1, x19, lsl #3]
    cbz x21, .Llqp_unlock
    ldr x0, [x21, #TCB_NEXT]
    str x0, [x1, x19, lsl #3]
    cbnz x0, .Llqp_count
    LOAD_ADDR x1, lang_rt_sched_lq_tail
    str xzr, [x1, x19, lsl #3]
.Llqp_count:
    LOAD_ADDR x1, lang_rt_sched_lq_depth
    ldr x0, [x1, x19, lsl #3]
    sub x0, x0, #1
    str x0, [x1, x19, lsl #3]
    LOAD_ADDR x0, lang_rt_sched_active
    bl .Lref_inc
    LOAD_ADDR x0, lang_rt_sched_queue_depth
    bl .Latomic_dec64
    str xzr, [x21, #TCB_NEXT]
.Llqp_unlock:
    mov x0, x20
    bl .Lspin_unlock
    mov x0, x21
    b .Llqp_done
.Llqp_empty:
    mov x0, #0
.Llqp_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* x0 = task TCB; scheduler lock held. Enqueue on a round-robin local FIFO. */
.Lqueue_task_locked:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x1, lang_rt_sched_rr_next
    ldr x2, [x1]
    add x3, x2, #1
    str x3, [x1]
    LOAD_ADDR x1, lang_rt_sched_live_workers
    ldr x3, [x1]
    cbz x3, .Lqtl_idx0
    udiv x4, x2, x3
    msub x2, x4, x3, x2
    b .Lqtl_have
.Lqtl_idx0:
    mov x2, #0
.Lqtl_have:
    mov x20, x2             /* queue index */
    lsl x21, x2, #6
    LOAD_ADDR x1, lang_rt_sched_lq_lock
    add x21, x1, x21
    mov x0, x21
    bl .Lspin_lock
    lsl x2, x20, #3
    str xzr, [x19, #TCB_NEXT]
    LOAD_ADDR x1, lang_rt_sched_lq_tail
    ldr x3, [x1, x2]
    cbz x3, .Lqtl_empty
    str x19, [x3, #TCB_NEXT]
    str x19, [x1, x2]
    b .Lqtl_queued
.Lqtl_empty:
    LOAD_ADDR x1, lang_rt_sched_lq_head
    str x19, [x1, x2]
    LOAD_ADDR x1, lang_rt_sched_lq_tail
    str x19, [x1, x2]
.Lqtl_queued:
    LOAD_ADDR x1, lang_rt_sched_lq_depth
    ldr x3, [x1, x2]
    add x3, x3, #1
    str x3, [x1, x2]
    LOAD_ADDR x0, lang_rt_sched_queue_depth
    bl .Lref_inc
    mov x0, x21
    bl .Lspin_unlock
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Create dedicated timer thread. Scheduler lock held.
 * Returns x0 = 0 or negative errno. */
.Ltimer_thread_create:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x0, #TCB_PAGE_BYTES
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lttc_fail
    mov x19, x0
    ldr x0, =THREAD_STACK_TOTAL
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lttc_stack_fail
    mov x20, x0
    mov x0, x20
    mov x1, #PAGE_BYTES
    mov w2, #PROT_NONE
    mov x8, #SYS_MPROTECT
    svc #0
    mov x1, #-4095
    cmp x0, x1
    b.hs .Lttc_mprot_fail
    mov x1, #1
    str x1, [x19, #OBJ_REF]
    str x19, [x19, #TCB_SELF]
    str xzr, [x19, #TCB_ENTRY]
    str xzr, [x19, #TCB_ARG]
    str x20, [x19, #TCB_STACK_MAP]
    ldr x1, =THREAD_STACK_TOTAL
    str x1, [x19, #TCB_STACK_MAP_SIZE]
    add x1, x20, #PAGE_BYTES
    str x1, [x19, #TCB_STACK_BASE]
    mov x1, #THREAD_STACK_BYTES
    str x1, [x19, #TCB_STACK_SIZE]
    str wzr, [x19, #TCB_STATE]
    str wzr, [x19, #TCB_CANCEL]
    str wzr, [x19, #TCB_TID]
    str wzr, [x19, #TCB_EXIT_CANCEL]
    str wzr, [x19, #TCB_IS_TASK]
    mov w1, #1
    str w1, [x19, #TCB_IS_WORKER]
    str xzr, [x19, #TCB_FRAME_COUNT]
    str xzr, [x19, #TCB_TASK_CUR]
    str xzr, [x19, #TCB_NEXT]
    str xzr, [x19, #TCB_DEADLINE]
    str xzr, [x19, #TCB_DELAY_NEXT]
    str wzr, [x19, #TCB_JOIN_WAITERS]
    str wzr, [x19, #TCB_BLOCKED]
    str xzr, [x19, #TCB_WAIT_ADDR]
    str xzr, [x19, #TCB_JOIN_TARGET]
    str xzr, [x19, #TCB_WAIT_OBJ]
    str xzr, [x19, #TCB_WAIT_AUX]
    str wzr, [x19, #TCB_WAIT_KIND]
    str wzr, [x19, #TCB_HELD]
    add x23, x20, #THREAD_STACK_TOTAL
    mov x1, #-16
    and x23, x23, x1
    sub x23, x23, #16
    str x19, [x23]
    bl .Lensure_tls
    mov x0, x23
    mov x1, x19
    bl .Lclone_thread
    cbz x0, .Ltimer_child
    tbnz x0, #63, .Lttc_clone_fail
    LOAD_ADDR x1, lang_rt_sched_timer_tcb
    str x19, [x1]
    mov x0, #0
    b .Lttc_done
.Lttc_clone_fail:
    mov x22, x0
    mov x0, x20
    ldr x1, =THREAD_STACK_TOTAL
    bl .Lmunmap
    b .Lttc_free_tcb
.Lttc_mprot_fail:
    mov x22, x0
    mov x0, x20
    ldr x1, =THREAD_STACK_TOTAL
    bl .Lmunmap
    b .Lttc_free_tcb
.Lttc_stack_fail:
    mov x22, x0
.Lttc_free_tcb:
    mov x0, x19
    mov x1, #TCB_PAGE_BYTES
    bl .Lmunmap
    mov x0, x22
    b .Lttc_done
.Lttc_fail:
    /* x0 already negative errno */
.Lttc_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Timer thread child entry: tcb pointer stored at [sp]. */
.Ltimer_child:
    ldr x19, [sp]
    add sp, sp, #16
    mov x29, xzr
    mov x8, #SYS_GETTID
    svc #0
    str w0, [x19, #TCB_TID]
    mov x0, x19
    bl .Ltimer_loop
    bl .Lalloc_cache_flush_cur
    add x0, x19, #TCB_STATE
    mov w1, #1
    bl .Lxchg32
    add x0, x19, #TCB_STATE
    bl .Lfutex_wake_all
    mov x0, #0
    mov x8, #SYS_EXIT
    svc #0
    b .

/* Timer thread body. x0 = timer thread TCB. */
.Ltimer_loop:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
.Ltl_retry:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_shutdown
    ldr w2, [x1]
    cbnz w2, .Ltl_exit_locked
    bl .Lmonotonic_ns
    tbnz x0, #63, .Ltl_time_err
    mov x19, x0
.Ltl_promote:
    LOAD_ADDR x1, lang_rt_sched_delay_head
    ldr x25, [x1]
    cbz x25, .Ltl_promote_done
    ldr x2, [x25, #TCB_DEADLINE]
    cmp x19, x2
    b.lo .Ltl_promote_done
    ldr x2, [x25, #TCB_DELAY_NEXT]
    str x2, [x1]
    cbnz x2, .Ltl_dpoped
    LOAD_ADDR x3, lang_rt_sched_delay_tail
    str xzr, [x3]
.Ltl_dpoped:
    LOAD_ADDR x1, lang_rt_sched_delay_depth
    ldr x2, [x1]
    sub x2, x2, #1
    str x2, [x1]
    str xzr, [x25, #TCB_DELAY_NEXT]
    mov x0, x25
    bl .Lqueue_task_locked
    LOAD_ADDR x1, lang_rt_sched_wake
    ldr w2, [x1]
    add w2, w2, #1
    str w2, [x1]
    b .Ltl_promote
.Ltl_promote_done:
    bl .Lmaybe_grow_workers_locked
    ldr x20, =0x7fffffffffffffff
    mov x21, #0
    LOAD_ADDR x1, lang_rt_sched_timer_head
    ldr x25, [x1]
.Ltl_tscan:
    cbz x25, .Ltl_tscan_done
    ldr x2, [x25, #TIMER_DEADLINE]
    cmp x2, x20
    b.hs .Ltl_tnext
    mov x20, x2
    cmp x19, x2
    b.lo .Ltl_tnext
    mov x21, x25
.Ltl_tnext:
    ldr x25, [x25, #TIMER_NEXT]
    b .Ltl_tscan
.Ltl_tscan_done:
    cbz x21, .Ltl_no_due
    mov x25, x21
    mov x0, x25
    bl .Ltimers_unlink_locked
    LOAD_ADDR x1, lang_rt_sched_timer_armed
    ldr x2, [x1]
    sub x2, x2, #1
    str x2, [x1]
    mov w2, #TIMER_RUNNING
    str w2, [x25, #TIMER_STATE]
    mov x0, x25
    bl .Lref_inc
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, x25
    bl .Ltimer_dispatch
    b .Ltl_retry
.Ltl_no_due:
    LOAD_ADDR x1, lang_rt_sched_delay_head
    ldr x2, [x1]
    cbz x2, .Ltl_min_done
    ldr x3, [x2, #TCB_DEADLINE]
    cmp x3, x20
    b.hs .Ltl_min_done
    mov x20, x3
.Ltl_min_done:
    ldr x3, =0x7fffffffffffffff
    cmp x20, x3
    b.eq .Ltl_wait_inf
    cmp x20, x19
    b.ls .Ltl_retry_now
    sub x22, x20, x19
    b .Ltl_do_wait
.Ltl_wait_inf:
    mov x22, #-1
.Ltl_do_wait:
    LOAD_ADDR x1, lang_rt_sched_timer_wake
    ldr w23, [x1]
    LOAD_ADDR x1, lang_rt_sched_sleepers
    ldr w24, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    cbz w24, .Ltl_no_sched_wake
    LOAD_ADDR x0, lang_rt_sched_wake
    bl .Lfutex_wake_all
.Ltl_no_sched_wake:
    LOAD_ADDR x0, lang_rt_sched_timer_wake
    mov w1, w23
    mov x2, x22
    bl lang_rt_futex_wait
    b .Ltl_retry
.Ltl_retry_now:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    b .Ltl_retry
.Ltl_time_err:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    ldr x0, =1000000
    bl lang_rt_sleep_ns
    b .Ltl_retry
.Ltl_exit_locked:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Dispatch one timer callback off the timer thread.  x0 = timer with an
 * extra operation reference and state TIMER_RUNNING.  The callback runs on
 * a detached helper thread so a callback that blocks (mutex, sleep, I/O)
 * cannot stall later timers or delayed-task promotion.  If a helper thread
 * cannot be created the callback runs inline on the timer thread, exactly
 * as in ABI v6. */
.Ltimer_dispatch:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0              /* timer */
    bl .Lensure_tls
    mov x0, #TCB_PAGE_BYTES
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Ltd_inline
    mov x20, x0              /* thread TCB */
    mov x1, #1
    str x1, [x20, #OBJ_REF]
    str x20, [x20, #TCB_SELF]
    LOAD_ADDR x1, .Ltimer_thread_entry
    str x1, [x20, #TCB_ENTRY]
    str x19, [x20, #TCB_ARG]
    str wzr, [x20, #TCB_IS_TASK]
    str wzr, [x20, #TCB_STATE]
    str wzr, [x20, #TCB_CANCEL]
    str wzr, [x20, #TCB_TID]
    str wzr, [x20, #TCB_EXIT_CANCEL]
    str xzr, [x20, #TCB_FRAME_COUNT]
    str xzr, [x20, #TCB_STACK_MAP]
    str xzr, [x20, #TCB_STACK_MAP_SIZE]
    ldr x0, =THREAD_STACK_TOTAL
    bl .Lmmap_zero
    mov x1, #-4095
    cmp x0, x1
    b.hs .Ltd_tcb_fail
    mov x21, x0              /* stack map base */
    mov x0, x21
    mov x1, #PAGE_BYTES
    mov w2, #PROT_NONE
    mov x8, #SYS_MPROTECT
    svc #0
    mov x1, #-4095
    cmp x0, x1
    b.hs .Ltd_stack_fail
    str x21, [x20, #TCB_STACK_MAP]
    ldr x1, =THREAD_STACK_TOTAL
    str x1, [x20, #TCB_STACK_MAP_SIZE]
    add x1, x21, #PAGE_BYTES
    str x1, [x20, #TCB_STACK_BASE]
    mov x1, #THREAD_STACK_BYTES
    str x1, [x20, #TCB_STACK_SIZE]
    add x22, x21, #THREAD_STACK_TOTAL
    mov x1, #-16
    and x22, x22, x1
    sub x22, x22, #16
    str x20, [x22]
    mov x1, x22              /* child stack */
    ldr x0, =CLONE_FLAGS_DETACHED
    mov x2, #0
    mov x3, x20              /* tls */
    mov x4, #0
    mov x8, #SYS_CLONE
    svc #0
    cbz x0, .Ltimer_thread_entry
    tbnz x0, #63, .Ltd_clone_fail
    b .Ltd_return
.Ltd_tcb_fail:
    mov x0, x20
    mov x1, #TCB_PAGE_BYTES
    bl .Lmunmap
    b .Ltd_inline
.Ltd_stack_fail:
    mov x0, x21
    ldr x1, =THREAD_STACK_TOTAL
    bl .Lmunmap
    mov x0, x20
    mov x1, #TCB_PAGE_BYTES
    bl .Lmunmap
    b .Ltd_inline
.Ltd_clone_fail:
    ldr x0, [x20, #TCB_STACK_MAP]
    ldr x1, =THREAD_STACK_TOTAL
    bl .Lmunmap
    mov x0, x20
    mov x1, #TCB_PAGE_BYTES
    bl .Lmunmap
.Ltd_inline:
    mov x0, x19
    bl .Lworker_run_timer
.Ltd_return:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Detached timer-callback thread: kernel enters here on the new guarded
 * stack with the TCB at [sp] and tpidr_el0 already set. */
.Ltimer_thread_entry:
    ldr x19, [sp]
    add sp, sp, #16
    mov x29, xzr
    mov x8, #SYS_GETTID
    svc #0
    str w0, [x19, #TCB_TID]
    ldr x0, [x19, #TCB_ARG]
    bl .Lworker_run_timer
    bl .Lalloc_cache_flush_cur
    /* Nothing below may touch the stack: release it, then the TCB, then
     * exit with raw syscalls only. */
    ldr x0, [x19, #TCB_STACK_MAP]
    ldr x1, =THREAD_STACK_TOTAL
    mov x8, #SYS_MUNMAP
    svc #0
    mov x0, x19
    mov x1, #TCB_PAGE_BYTES
    mov x8, #SYS_MUNMAP
    svc #0
    mov x0, #0
    mov x8, #SYS_EXIT
    svc #0
    b .

/* Run one timer callback; x0 = timer with extra operation reference. */
.Lworker_run_timer:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    ldr x20, [x19, #TIMER_CB]
    ldr x0, [x19, #TIMER_ARG]
    blr x20
    bl .Lcancel_tcb
    bl .Lwfg_thread_exit
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    str wzr, [x19, #TIMER_STATE]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    add x0, x19, #TIMER_STATE
    bl .Lfutex_wake_all
    mov x0, x19
    LOAD_ADDR x1, .Lfree_timer_obj
    bl .Lobj_release
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Execute one task TCB on a pooled task stack. x0=worker, x1=task. */
.Lworker_run_task:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    bl .Ltask_stack_acquire
    tbnz x0, #63, .Lwrt_no_stack
    mov x21, x0
    b .Lwrt_have_stack
.Lwrt_no_stack:
    mov x21, #0
.Lwrt_have_stack:
    str x20, [x19, #TCB_TASK_CUR]
    ldr w9, [x19, #TCB_TID]    /* runner tid for signal-based cancellation */
    str w9, [x20, #TCB_TID]
    str xzr, [x19, #TCB_FRAME_COUNT]
    mov x22, sp
    cbz x21, .Lwrt_same_stack
    add x23, x21, #THREAD_STACK_BYTES
    mov x24, #-16
    and x23, x23, x24
    mov sp, x23
    ldr x0, [x20, #TCB_ARG]
    ldr x1, [x20, #TCB_ENTRY]
    blr x1
    mov sp, x22
    b .Lwrt_after_entry
.Lwrt_same_stack:
    ldr x0, [x20, #TCB_ARG]
    ldr x1, [x20, #TCB_ENTRY]
    blr x1
.Lwrt_after_entry:
    str xzr, [x19, #TCB_TASK_CUR]
    add x0, x20, #TCB_TID
    mov w1, #0
    bl .Lxchg32
    str xzr, [x19, #TCB_FRAME_COUNT]
    cbz x21, .Lwrt_no_release
    mov x0, x21
    bl .Ltask_stack_release
.Lwrt_no_release:
    mov x0, x20
    bl .Lwfg_thread_exit
    ldr w0, [x20, #TCB_CANCEL]
    str w0, [x20, #TCB_EXIT_CANCEL]
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Unlink timer x0 from armed list; scheduler lock held. */
.Ltimers_unlink_locked:
    LOAD_ADDR x1, lang_rt_sched_timer_head
    ldr x2, [x1]
    cbz x2, .Ltul_done
    cmp x2, x0
    b.eq .Ltul_head
.Ltul_scan:
    ldr x3, [x2, #TIMER_NEXT]
    cbz x3, .Ltul_done
    cmp x3, x0
    b.eq .Ltul_prev
    mov x2, x3
    b .Ltul_scan
.Ltul_prev:
    ldr x4, [x0, #TIMER_NEXT]
    str x4, [x2, #TIMER_NEXT]
    str xzr, [x0, #TIMER_NEXT]
    ret
.Ltul_head:
    ldr x3, [x0, #TIMER_NEXT]
    str x3, [x1]
    str xzr, [x0, #TIMER_NEXT]
.Ltul_done:
    ret

/* Worker-pool growth for blocking tasks. Scheduler lock held. */
.Lmaybe_grow_workers_locked:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_sched_started
    ldr w2, [x1]
    cbz w2, .Lmgwl_done
    LOAD_ADDR x1, lang_rt_sched_stopping
    ldr w2, [x1]
    cbnz w2, .Lmgwl_done
    LOAD_ADDR x1, lang_rt_sched_shutdown
    ldr w2, [x1]
    cbnz w2, .Lmgwl_done
    LOAD_ADDR x1, lang_rt_sched_live_workers
    ldr x19, [x1]
    cbz x19, .Lmgwl_done
    cmp x19, #TASK_MAX_WORKERS
    b.hs .Lmgwl_done
    LOAD_ADDR x1, lang_rt_sched_blocked_workers
    ldr w2, [x1]
    cmp x2, x19
    b.lo .Lmgwl_done
    LOAD_ADDR x1, lang_rt_sched_queue_depth
    ldr x2, [x1]
    cbz x2, .Lmgwl_done
    mov x0, x19
    bl .Lworker_create
.Lmgwl_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Ensure the worker pool is running. Scheduler lock must be held.
 * Returns x0 = 0 or negative errno. */
.Lsched_ensure_locked:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    LOAD_ADDR x1, lang_rt_sched_stopping
    ldr w2, [x1]
    cbnz w2, .Lsel_busy
    LOAD_ADDR x1, lang_rt_sched_started
    ldr w2, [x1]
    cbnz w2, .Lsel_ok
    LOAD_ADDR x1, lang_rt_sched_configured
    ldr x19, [x1]
    cbnz x19, .Lsel_have_count
    mov x19, #TASK_DEFAULT_WORKERS
    str x19, [x1]
.Lsel_have_count:
    LOAD_ADDR x1, lang_rt_sched_queue_head
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_queue_tail
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_queue_depth
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_delay_head
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_delay_tail
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_delay_depth
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_active
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_tasks_submitted
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_tasks_completed
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_stack_created
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_stack_cached
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_tcb_cached
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_started
    mov w2, #1
    str w2, [x1]
    LOAD_ADDR x1, lang_rt_sched_sleepers
    str wzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_blocked_workers
    str wzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_live_workers
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_rr_next
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_timer_tcb
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_lq_head
    mov x2, #0
.Lsel_clr_lq:
    cmp x2, #TASK_LQ_QWORDS
    b.hs .Lsel_clr_lq_done
    str xzr, [x1, x2, lsl #3]
    add x2, x2, #1
    b .Lsel_clr_lq
.Lsel_clr_lq_done:
    bl .Ltimer_thread_create
    tbnz x0, #63, .Lsel_create_fail
    mov x20, #0
.Lsel_loop:
    cmp x20, x19
    b.hs .Lsel_ok
    mov x0, x20
    bl .Lworker_create
    tbnz x0, #63, .Lsel_create_fail
    add x20, x20, #1
    b .Lsel_loop
.Lsel_create_fail:
    mov x21, x0
    LOAD_ADDR x1, lang_rt_sched_live_workers
    ldr x2, [x1]
    cbnz x2, .Lsel_ok
    LOAD_ADDR x1, lang_rt_sched_started
    str wzr, [x1]
    mov x0, x21
    b .Lsel_ret
.Lsel_ok:
    mov x0, #0
    b .Lsel_ret
.Lsel_busy:
    mov x0, #-ERR_EBUSY
.Lsel_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Stop and reap one worker TCB, then unmap its stack and TCB page. */
.Lworker_stop_join:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
.Lwsj_state:
    ldr w0, [x19, #TCB_STATE]
    cbnz w0, .Lwsj_state_done
    add x0, x19, #TCB_STATE
    mov w1, #0
    ldr x2, =0x7fffffffffffffff
    mov w3, #0
    bl .Lwait_deadline
    b .Lwsj_state
.Lwsj_state_done:
    ldr w1, [x19, #TCB_TID]
    cbz w1, .Lwsj_free
    add x0, x19, #TCB_TID
    ldr x2, =0x7fffffffffffffff
    mov w3, #0
    bl .Lwait_deadline
    b .Lwsj_state_done
.Lwsj_free:
    ldr x0, [x19, #TCB_STACK_MAP]
    cbz x0, .Lwsj_tcb
    ldr x1, [x19, #TCB_STACK_MAP_SIZE]
    bl .Lmunmap
.Lwsj_tcb:
    mov x0, x19
    mov x1, #TCB_PAGE_BYTES
    bl .Lmunmap
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* ---- Task submission ------------------------------------------------ */

/* int64_t lang_rt_task_spawn(void (*entry)(void *), void *arg) */
DEFUN lang_rt_task_spawn
    mov x2, #0
    b .Ltask_spawn_common
ENDF lang_rt_task_spawn

/* int64_t lang_rt_task_spawn_delayed(void (*entry)(void *), void *arg,
 *                                    int64_t delay_ns) */
DEFUN lang_rt_task_spawn_delayed
    b .Ltask_spawn_common
ENDF lang_rt_task_spawn_delayed

/* Common task submission: x0=entry, x1=arg, x2=delay_ns (>= 0). */
.Ltask_spawn_common:
    cbz x0, .Ltsc_einval_early
    tbnz x2, #63, .Ltsc_einval_early
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
    bl .Ltask_tcb_acquire
    cbz x0, .Ltsc_nomem
    mov x22, x0
    mov x1, #1
    str x1, [x22, #OBJ_REF]
    str x19, [x22, #TCB_ENTRY]
    str x20, [x22, #TCB_ARG]
    str xzr, [x22, #TCB_STACK_BASE]
    str xzr, [x22, #TCB_STACK_SIZE]
    str xzr, [x22, #TCB_STACK_MAP]
    str xzr, [x22, #TCB_STACK_MAP_SIZE]
    str wzr, [x22, #TCB_STATE]
    str wzr, [x22, #TCB_CANCEL]
    str wzr, [x22, #TCB_TID]
    str wzr, [x22, #TCB_EXIT_CANCEL]
    mov w1, #1
    str w1, [x22, #TCB_IS_TASK]
    str wzr, [x22, #TCB_IS_WORKER]
    str xzr, [x22, #TCB_FRAME_COUNT]
    str xzr, [x22, #TCB_TASK_CUR]
    str xzr, [x22, #TCB_NEXT]
    str xzr, [x22, #TCB_DEADLINE]
    str xzr, [x22, #TCB_DELAY_NEXT]
    str wzr, [x22, #TCB_JOIN_WAITERS]
    str wzr, [x22, #TCB_BLOCKED]
    str xzr, [x22, #TCB_WAIT_ADDR]
    str xzr, [x22, #TCB_JOIN_TARGET]
    str xzr, [x22, #TCB_WAIT_OBJ]
    str xzr, [x22, #TCB_WAIT_AUX]
    str wzr, [x22, #TCB_WAIT_KIND]
    str wzr, [x22, #TCB_HELD]
    cbz x21, .Ltsc_no_deadline
    bl .Lmonotonic_ns
    tbnz x0, #63, .Ltsc_time_err
    adds x1, x0, x21
    b.vc .Ltsc_store_deadline
    ldr x1, =0x7fffffffffffffff
.Ltsc_store_deadline:
    str x1, [x22, #TCB_DEADLINE]
.Ltsc_no_deadline:
    LOAD_ADDR x0, lang_rt_task_handles
    mov x1, x22
    bl .Lhandle_insert
    cmn x0, #1
    b.eq .Ltsc_full
    mov x23, x0             /* handle */
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    bl .Lsched_ensure_locked
    tbnz x0, #63, .Ltsc_sched_fail
    mov x0, x22
    bl .Lref_inc
    cbnz x21, .Ltsc_delay_insert
    mov x0, x22
    bl .Lqueue_task_locked
    b .Ltsc_committed
.Ltsc_delay_insert:
    str xzr, [x22, #TCB_DELAY_NEXT]
    LOAD_ADDR x4, lang_rt_sched_delay_head
    ldr x5, [x4]
    mov x6, #0
.Ltsc_delay_loop:
    cbz x5, .Ltsc_delay_found
    ldr x7, [x5, #TCB_DEADLINE]
    ldr x8, [x22, #TCB_DEADLINE]
    cmp x7, x8
    b.ls .Ltsc_delay_advance
    b .Ltsc_delay_found
.Ltsc_delay_advance:
    mov x6, x5
    ldr x5, [x5, #TCB_DELAY_NEXT]
    b .Ltsc_delay_loop
.Ltsc_delay_found:
    str x5, [x22, #TCB_DELAY_NEXT]
    cbnz x6, .Ltsc_delay_after_prev
    str x22, [x4]
    b .Ltsc_delay_tail
.Ltsc_delay_after_prev:
    str x22, [x6, #TCB_DELAY_NEXT]
.Ltsc_delay_tail:
    cbnz x5, .Ltsc_delay_count
    LOAD_ADDR x1, lang_rt_sched_delay_tail
    str x22, [x1]
.Ltsc_delay_count:
    LOAD_ADDR x1, lang_rt_sched_delay_depth
    ldr x2, [x1]
    add x2, x2, #1
    str x2, [x1]
.Ltsc_committed:
    cbnz x21, .Ltsc_no_grow
    bl .Lmaybe_grow_workers_locked
.Ltsc_no_grow:
    LOAD_ADDR x1, lang_rt_sched_tasks_submitted
    ldr x2, [x1]
    add x2, x2, #1
    str x2, [x1]
    cbnz x21, .Ltsc_delayed_notify
    LOAD_ADDR x1, lang_rt_sched_wake
    ldr w2, [x1]
    add w2, w2, #1
    str w2, [x1]
    LOAD_ADDR x1, lang_rt_sched_sleepers
    ldr w24, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    cbz w24, .Ltsc_no_wake
    LOAD_ADDR x0, lang_rt_sched_wake
    mov w1, #1
    bl lang_rt_futex_wake
    b .Ltsc_no_wake
.Ltsc_delayed_notify:
    LOAD_ADDR x1, lang_rt_sched_timer_wake
    ldr w2, [x1]
    add w2, w2, #1
    str w2, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    LOAD_ADDR x0, lang_rt_sched_timer_wake
    bl .Lfutex_wake_all
.Ltsc_no_wake:
    mov x0, x23
    b .Ltsc_done
.Ltsc_sched_fail:
    mov x24, x0
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, x23
    LOAD_ADDR x1, lang_rt_task_handles
    mov x2, x22
    bl .Lhandle_unlink
    cbnz x0, .Ltsc_sf_ret
    mov x0, x22
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
.Ltsc_sf_ret:
    mov x0, x24
    b .Ltsc_done
.Ltsc_time_err:
    mov x24, x0
    mov x0, x22
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    mov x0, x24
    b .Ltsc_done
.Ltsc_full:
    mov x0, x22
    LOAD_ADDR x1, .Lfree_tcb_obj
    bl .Lobj_release
    mov x0, #-ERR_EAGAIN
    b .Ltsc_done
.Ltsc_nomem:
    mov x0, #-ERR_ENOMEM
.Ltsc_done:
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Ltsc_einval_early:
    mov x0, #-ERR_EINVAL
    ret

/* ---- Scheduler control / statistics --------------------------------- */

/* int64_t lang_rt_task_scheduler_init(int64_t worker_count) */
DEFUN lang_rt_task_scheduler_init
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    tbnz x0, #63, .Ltsi_einval
    cmp x0, #TASK_MAX_WORKERS
    b.hi .Ltsi_einval
    cbnz x0, .Ltsi_have
    mov x0, #TASK_DEFAULT_WORKERS
.Ltsi_have:
    mov x19, x0
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_started
    ldr w2, [x1]
    cbnz w2, .Ltsi_busy
    LOAD_ADDR x1, lang_rt_sched_stopping
    ldr w2, [x1]
    cbnz w2, .Ltsi_busy
    LOAD_ADDR x1, lang_rt_sched_configured
    ldr x20, [x1]
    str x19, [x1]
    bl .Lsched_ensure_locked
    tbnz x0, #63, .Ltsi_fail
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, #0
    b .Ltsi_done
.Ltsi_fail:
    mov x21, x0
    LOAD_ADDR x1, lang_rt_sched_configured
    str x20, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, x21
    b .Ltsi_done
.Ltsi_busy:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, #-ERR_EBUSY
    b .Ltsi_done
.Ltsi_einval:
    mov x0, #-ERR_EINVAL
.Ltsi_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_task_scheduler_init

/* int64_t lang_rt_task_scheduler_workers(void) */
DEFUN lang_rt_task_scheduler_workers
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_configured
    ldr x19, [x1]
    cbnz x19, .Ltsw_have
    mov x19, #TASK_DEFAULT_WORKERS
.Ltsw_have:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, x19
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_task_scheduler_workers

/* int64_t lang_rt_task_scheduler_stats(LangRtTaskStats *out, uint64_t size) */
DEFUN lang_rt_task_scheduler_stats
    cbz x0, .Ltst_einval
    cmp x1, #TASK_STATS_BYTES
    b.lo .Ltst_einval
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_configured
    ldr x2, [x1]
    cbnz x2, .Ltst_conf
    mov x2, #TASK_DEFAULT_WORKERS
.Ltst_conf:
    str x2, [x19, #0]
    LOAD_ADDR x1, lang_rt_sched_live_workers
    ldr x2, [x1]
    str x2, [x19, #8]
    LOAD_ADDR x1, lang_rt_sched_queue_depth
    ldr x2, [x1]
    str x2, [x19, #16]
    LOAD_ADDR x1, lang_rt_sched_active
    ldr x2, [x1]
    str x2, [x19, #24]
    LOAD_ADDR x1, lang_rt_sched_delay_depth
    ldr x2, [x1]
    str x2, [x19, #32]
    LOAD_ADDR x1, lang_rt_sched_tasks_submitted
    ldr x2, [x1]
    str x2, [x19, #40]
    LOAD_ADDR x1, lang_rt_sched_tasks_completed
    ldr x2, [x1]
    str x2, [x19, #48]
    LOAD_ADDR x1, lang_rt_sched_timer_armed
    ldr x2, [x1]
    str x2, [x19, #80]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    LOAD_ADDR x0, lang_rt_sched_stack_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_stack_cached
    ldr x2, [x1]
    str x2, [x19, #56]
    LOAD_ADDR x1, lang_rt_sched_stack_created
    ldr x2, [x1]
    str x2, [x19, #64]
    LOAD_ADDR x0, lang_rt_sched_stack_lock
    bl .Lspin_unlock
    LOAD_ADDR x0, lang_rt_sched_tcb_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_tcb_cached
    ldr x2, [x1]
    str x2, [x19, #72]
    LOAD_ADDR x0, lang_rt_sched_tcb_lock
    bl .Lspin_unlock
    str xzr, [x19, #88]
    mov x0, #0
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Ltst_einval:
    mov x0, #-ERR_EINVAL
    ret
ENDF lang_rt_task_scheduler_stats

/* int64_t lang_rt_task_scheduler_shutdown(int64_t timeout_ns) */
DEFUN lang_rt_task_scheduler_shutdown
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0
    bl .Lensure_tls
    mrs x1, tpidr_el0
    cbz x1, .Lsh_not_worker
    ldr w2, [x1, #TCB_IS_WORKER]
    cbnz w2, .Lsh_deadlk
.Lsh_not_worker:
    mov x0, x19
    bl .Ltimeout_deadline
    tbnz x0, #63, .Lsh_done
    mov x20, x0
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_stopping
    ldr w2, [x1]
    cbnz w2, .Lsh_busy
    LOAD_ADDR x1, lang_rt_sched_started
    ldr w2, [x1]
    cbz w2, .Lsh_not_started
    LOAD_ADDR x1, lang_rt_sched_stopping
    mov w2, #1
    str w2, [x1]
.Lsh_wait_loop:
    LOAD_ADDR x1, lang_rt_sched_queue_depth
    ldr x2, [x1]
    LOAD_ADDR x1, lang_rt_sched_delay_depth
    ldr x3, [x1]
    add x2, x2, x3
    LOAD_ADDR x1, lang_rt_sched_active
    ldr x3, [x1]
    add x2, x2, x3
    cbz x2, .Lsh_idle
    LOAD_ADDR x1, lang_rt_sched_idle
    ldr w19, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    LOAD_ADDR x0, lang_rt_sched_idle
    mov w1, w19
    mov x2, x20
    mov w3, #0
    bl .Lwait_deadline
    mov x21, x0
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    tbnz x21, #63, .Lsh_wait_err
    b .Lsh_wait_loop
.Lsh_wait_err:
    LOAD_ADDR x1, lang_rt_sched_stopping
    str wzr, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, x21
    b .Lsh_done
.Lsh_idle:
    LOAD_ADDR x1, lang_rt_sched_shutdown
    mov w2, #1
    str w2, [x1]
    LOAD_ADDR x1, lang_rt_sched_wake
    ldr w2, [x1]
    add w2, w2, #1
    str w2, [x1]
    LOAD_ADDR x1, lang_rt_sched_timer_wake
    ldr w2, [x1]
    add w2, w2, #1
    str w2, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    LOAD_ADDR x0, lang_rt_sched_wake
    bl .Lfutex_wake_all
    LOAD_ADDR x0, lang_rt_sched_timer_wake
    bl .Lfutex_wake_all
    LOAD_ADDR x1, lang_rt_sched_timer_tcb
    ldr x24, [x1]
    cbz x24, .Lsh_join_start
    mov x0, x24
    bl .Lworker_stop_join
    LOAD_ADDR x1, lang_rt_sched_timer_tcb
    str xzr, [x1]
.Lsh_join_start:
    mov x23, #0
.Lsh_join_loop:
    cmp x23, #TASK_MAX_WORKERS
    b.hs .Lsh_joined
    LOAD_ADDR x1, lang_rt_sched_worker_tcbs
    ldr x24, [x1, x23, lsl #3]
    cbz x24, .Lsh_join_next
    mov x0, x24
    bl .Lworker_stop_join
    LOAD_ADDR x1, lang_rt_sched_worker_tcbs
    str xzr, [x1, x23, lsl #3]
.Lsh_join_next:
    add x23, x23, #1
    b .Lsh_join_loop
.Lsh_joined:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_started
    str wzr, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    bl .Ltask_stack_pool_drain
    bl .Ltask_tcb_pool_drain
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    LOAD_ADDR x1, lang_rt_sched_live_workers
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_sleepers
    str wzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_blocked_workers
    str wzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_queue_head
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_queue_tail
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_queue_depth
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_delay_head
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_delay_tail
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_delay_depth
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_active
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_rr_next
    str xzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_lq_head
    mov x2, #0
.Lsh_clr_lq:
    cmp x2, #TASK_LQ_QWORDS
    b.hs .Lsh_clr_lq_done
    str xzr, [x1, x2, lsl #3]
    add x2, x2, #1
    b .Lsh_clr_lq
.Lsh_clr_lq_done:
    LOAD_ADDR x1, lang_rt_sched_shutdown
    str wzr, [x1]
    LOAD_ADDR x1, lang_rt_sched_stopping
    str wzr, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, #0
    b .Lsh_done
.Lsh_not_started:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, #0
    b .Lsh_done
.Lsh_busy:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x0, #-ERR_EBUSY
    b .Lsh_done
.Lsh_deadlk:
    mov x0, #-ERR_EDEADLK
.Lsh_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_task_scheduler_shutdown

/* ---- Timer handles -------------------------------------------------- */

/* int64_t lang_rt_timer_create(void (*callback)(void *), void *arg) */
DEFUN lang_rt_timer_create
    mov x2, #0
    b lang_rt_timer_create_owned
ENDF lang_rt_timer_create

/* int64_t lang_rt_timer_create_owned(callback, arg, destroy_arg) */
DEFUN lang_rt_timer_create_owned
    cbz x0, .Ltco_einval
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x22, x2
    mov x0, #TIMER_STRUCT_BYTES
    bl lang_rt_alloc
    cbz x0, .Ltco_nomem
    mov x21, x0
    mov x1, #1
    str x1, [x21, #OBJ_REF]
    str wzr, [x21, #TIMER_STATE]
    str xzr, [x21, #TIMER_NEXT]
    str xzr, [x21, #TIMER_DEADLINE]
    str x19, [x21, #TIMER_CB]
    str x20, [x21, #TIMER_ARG]
    str x22, [x21, #TIMER_DTOR]
    LOAD_ADDR x0, lang_rt_timer_handles
    mov x1, x21
    bl .Lhandle_insert
    cmn x0, #1
    b.eq .Ltco_full
    b .Ltco_ret
.Ltco_full:
    mov x0, x21
    LOAD_ADDR x1, .Lfree_timer_obj
    bl .Lobj_release
    mov x0, #-ERR_EAGAIN
    b .Ltco_ret
.Ltco_nomem:
    mov x0, #-ERR_ENOMEM
.Ltco_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Ltco_einval:
    mov x0, #-ERR_EINVAL
    ret
ENDF lang_rt_timer_create_owned

/* int64_t lang_rt_timer_arm(int64_t timer, int64_t delay_ns) */
DEFUN lang_rt_timer_arm
    tbnz x1, #63, .Lta_einval
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x1
    LOAD_ADDR x1, lang_rt_timer_handles
    bl .Lhandle_acquire
    cbz x0, .Lta_invalid
    mov x20, x0
    bl .Lmonotonic_ns
    tbnz x0, #63, .Lta_time_err
    adds x21, x0, x19
    b.vc .Lta_deadline
    ldr x21, =0x7fffffffffffffff
.Lta_deadline:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    bl .Lsched_ensure_locked
    tbnz x0, #63, .Lta_sched_fail
    ldr w1, [x20, #TIMER_STATE]
    mov w2, #TIMER_DESTROYED
    cmp w1, w2
    b.eq .Lta_bad_state
    cmp w1, #TIMER_RUNNING
    b.eq .Lta_busy_state
    cmp w1, #TIMER_ARMED
    b.eq .Lta_rearm
    str x21, [x20, #TIMER_DEADLINE]
    mov w2, #TIMER_ARMED
    str w2, [x20, #TIMER_STATE]
    LOAD_ADDR x1, lang_rt_sched_timer_head
    ldr x2, [x1]
    str x2, [x20, #TIMER_NEXT]
    str x20, [x1]
    LOAD_ADDR x1, lang_rt_sched_timer_armed
    ldr x2, [x1]
    add x2, x2, #1
    str x2, [x1]
    b .Lta_armed_ok
.Lta_rearm:
    mov x0, x20
    bl .Ltimers_unlink_locked
    str x21, [x20, #TIMER_DEADLINE]
    LOAD_ADDR x1, lang_rt_sched_timer_head
    ldr x2, [x1]
    str x2, [x20, #TIMER_NEXT]
    str x20, [x1]
.Lta_armed_ok:
    LOAD_ADDR x1, lang_rt_sched_timer_wake
    ldr w2, [x1]
    add w2, w2, #1
    str w2, [x1]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    LOAD_ADDR x0, lang_rt_sched_timer_wake
    bl .Lfutex_wake_all
.Lta_no_wake:
    mov x22, #0
    b .Lta_release
.Lta_bad_state:
    mov x22, #-ERR_EINVAL
    b .Lta_unlock_release
.Lta_busy_state:
    mov x22, #-ERR_EBUSY
.Lta_unlock_release:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    b .Lta_release
.Lta_sched_fail:
    mov x22, x0
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    b .Lta_release
.Lta_time_err:
    mov x22, x0
.Lta_release:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_timer_obj
    bl .Lobj_release
    mov x0, x22
    b .Lta_done
.Lta_invalid:
    mov x0, #-ERR_EINVAL
.Lta_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lta_einval:
    mov x0, #-ERR_EINVAL
    ret
ENDF lang_rt_timer_arm

/* int64_t lang_rt_timer_cancel(int64_t timer) */
DEFUN lang_rt_timer_cancel
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x1, lang_rt_timer_handles
    bl .Lhandle_acquire
    cbz x0, .Ltcn_invalid
    mov x20, x0
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    ldr w1, [x20, #TIMER_STATE]
    mov w2, #TIMER_DESTROYED
    cmp w1, w2
    b.eq .Ltcn_bad
    cmp w1, #TIMER_RUNNING
    b.eq .Ltcn_busy
    cmp w1, #TIMER_ARMED
    b.ne .Ltcn_ok
    mov x0, x20
    bl .Ltimers_unlink_locked
    str wzr, [x20, #TIMER_STATE]
    LOAD_ADDR x1, lang_rt_sched_timer_armed
    ldr x2, [x1]
    sub x2, x2, #1
    str x2, [x1]
.Ltcn_ok:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    add x0, x20, #TIMER_STATE
    bl .Lfutex_wake_all
    mov x21, #0
    b .Ltcn_release
.Ltcn_bad:
    mov x21, #-ERR_EINVAL
    b .Ltcn_unlock
.Ltcn_busy:
    mov x21, #-ERR_EBUSY
.Ltcn_unlock:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
.Ltcn_release:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_timer_obj
    bl .Lobj_release
    mov x0, x21
    b .Ltcn_done
.Ltcn_invalid:
    mov x0, #-ERR_EINVAL
.Ltcn_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_timer_cancel

/* int64_t lang_rt_timer_destroy(int64_t timer) */
DEFUN lang_rt_timer_destroy
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    LOAD_ADDR x1, lang_rt_timer_handles
    bl .Lhandle_acquire
    cbz x0, .Ltd_invalid
    mov x20, x0
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    ldr w1, [x20, #TIMER_STATE]
    mov w2, #TIMER_DESTROYED
    cmp w1, w2
    b.eq .Ltd_bad
    cmp w1, #TIMER_ARMED
    b.eq .Ltd_busy
    cmp w1, #TIMER_RUNNING
    b.eq .Ltd_busy
    mov w2, #TIMER_DESTROYED
    str w2, [x20, #TIMER_STATE]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    add x0, x20, #TIMER_STATE
    bl .Lfutex_wake_all
    mov x0, x19
    LOAD_ADDR x1, lang_rt_timer_handles
    mov x2, x20
    bl .Lhandle_unlink
    cbnz x0, .Ltd_unlink_fail
    mov x0, x20
    LOAD_ADDR x1, .Lfree_timer_obj
    bl .Lobj_release
    ldr x2, [x20, #TIMER_DTOR]
    cbz x2, .Ltd_dtor_done
    ldr x0, [x20, #TIMER_ARG]
    blr x2
.Ltd_dtor_done:
    mov x21, #0
    b .Ltd_release_op
.Ltd_bad:
    mov x21, #-ERR_EINVAL
    b .Ltd_unlock_err
.Ltd_busy:
    mov x21, #-ERR_EBUSY
.Ltd_unlock_err:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    b .Ltd_release_op
.Ltd_unlink_fail:
    mov x21, #-ERR_EINVAL
.Ltd_release_op:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_timer_obj
    bl .Lobj_release
    mov x0, x21
    b .Ltd_done
.Ltd_invalid:
    mov x0, #-ERR_EINVAL
.Ltd_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
ENDF lang_rt_timer_destroy

/* Shared timer wait/close helper.
 * x0=handle, x1=timeout_ns (<0 infinite), w2=mode (0 join, 1 close). */
.Ltimer_wait_common:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0
    mov x21, x1
    mov w22, w2
    LOAD_ADDR x1, lang_rt_timer_handles
    bl .Lhandle_acquire
    cbz x0, .Ltw_invalid
    mov x20, x0
    mov x0, x21
    bl .Ltimeout_deadline
    tbnz x0, #63, .Ltw_badtime
    mov x21, x0               /* absolute deadline */
.Ltw_loop:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_lock
    ldr w23, [x20, #TIMER_STATE]
    mov w1, #TIMER_DESTROYED
    cmp w23, w1
    b.eq .Ltw_destroyed
    cbz w23, .Ltw_idle
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    add x0, x20, #TIMER_STATE
    mov w1, w23
    mov x2, x21
    mov w3, #0
    cbnz w22, .Ltw_wait_ready
    mov w3, #1                /* public joins are cancellation points */
.Ltw_wait_ready:
    bl .Lwait_deadline
    tbnz x0, #63, .Ltw_wait_error
    b .Ltw_loop
.Ltw_wait_error:
    mov x24, x0
    b .Ltw_release_error
.Ltw_destroyed:
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x24, #-ERR_EINVAL
    b .Ltw_release_error
.Ltw_idle:
    cbnz w22, .Ltw_close
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    mov x24, #0
    b .Ltw_release_ok
.Ltw_close:
    mov w1, #TIMER_DESTROYED
    str w1, [x20, #TIMER_STATE]
    LOAD_ADDR x0, lang_rt_sched_lock
    bl .Lspin_unlock
    add x0, x20, #TIMER_STATE
    bl .Lfutex_wake_all
    mov x0, x19
    LOAD_ADDR x1, lang_rt_timer_handles
    mov x2, x20
    bl .Lhandle_unlink
    cbnz x0, .Ltw_unlink_fail
    mov x0, x20
    LOAD_ADDR x1, .Lfree_timer_obj
    bl .Lobj_release
    ldr x2, [x20, #TIMER_DTOR]
    cbz x2, .Ltw_close_done
    ldr x0, [x20, #TIMER_ARG]
    blr x2
.Ltw_close_done:
    mov x24, #0
    b .Ltw_release_ok
.Ltw_unlink_fail:
    mov x24, #-ERR_EINVAL
    b .Ltw_release_error
.Ltw_badtime:
    mov x24, x0
    b .Ltw_release_error
.Ltw_release_ok:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_timer_obj
    bl .Lobj_release
    mov x0, x24
    b .Ltw_done
.Ltw_release_error:
    mov x0, x20
    LOAD_ADDR x1, .Lfree_timer_obj
    bl .Lobj_release
    mov x0, x24
    b .Ltw_done
.Ltw_invalid:
    mov x0, #-ERR_EINVAL
.Ltw_done:
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* int64_t lang_rt_timer_join(int64_t timer) */
DEFUN lang_rt_timer_join
    mov x1, #-1
    mov w2, #0
    b .Ltimer_wait_common
ENDF lang_rt_timer_join

/* int64_t lang_rt_timer_join_timeout(int64_t timer, int64_t timeout_ns) */
DEFUN lang_rt_timer_join_timeout
    mov w2, #0
    b .Ltimer_wait_common
ENDF lang_rt_timer_join_timeout

/* int64_t lang_rt_timer_close(int64_t timer) */
DEFUN lang_rt_timer_close
    mov x1, #-1
    mov w2, #1
    b .Ltimer_wait_common
ENDF lang_rt_timer_close

/* Non-executable stack note for GNU ld / lld. */
.section .note.GNU-stack,"",@progbits









/* --- Generated raw-backtrace helper (src/runtime/backtrace_impl.c) --- */
	.text
	.local	__lang_bt_raw_impl
	.p2align	2
	.type	__lang_bt_raw_impl,@function
__lang_bt_raw_impl:                     // @__lang_bt_raw_impl
// %bb.0:
	stp	x29, x30, [sp, #-96]!           // 16-byte Folded Spill
	stp	x28, x27, [sp, #16]             // 16-byte Folded Spill
	mov	x29, sp
	stp	x26, x25, [sp, #32]             // 16-byte Folded Spill
	stp	x24, x23, [sp, #48]             // 16-byte Folded Spill
	stp	x22, x21, [sp, #64]             // 16-byte Folded Spill
	stp	x20, x19, [sp, #80]             // 16-byte Folded Spill
	sub	sp, sp, #912
	mov	x21, x3
	mov	x19, x2
	mov	x20, x0
	cbz	x4, .LbtBB0_49
// %bb.1:
	ldr	w8, [x4]
	mov	w9, #16972                      // =0x424c
	movk	w9, #12628, lsl #16
	cmp	w8, w9
	b.ne	.LbtBB0_49
// %bb.2:
	ldr	w8, [x4, #4]
	and	w9, w8, #0xffff
	cmp	w9, #1
	b.ne	.LbtBB0_49
// %bb.3:
	tbnz	w8, #17, .LbtBB0_66
// %bb.4:
	ldp	w14, w15, [x4, #16]
	movi	v0.2d, #0000000000000000
	mov	w8, #67108864                   // =0x4000000
	ldr	x10, [x4, #24]
	adds	x8, x19, x8
	str	xzr, [sp, #880]
	add	x9, x15, x14
	csinv	x24, x8, xzr, lo
	str	x19, [sp, #888]
	cmp	x9, x10
	str	x10, [sp, #40]                  // 8-byte Spill
	stp	q0, q0, [sp, #640]
	stp	q0, q0, [sp, #672]
	stp	q0, q0, [sp, #704]
	stp	q0, q0, [sp, #736]
	stp	q0, q0, [sp, #768]
	stp	q0, q0, [sp, #800]
	stp	q0, q0, [sp, #832]
	str	xzr, [sp, #864]
	str	x21, [sp, #872]
	b.hi	.LbtBB0_65
// %bb.5:
	mov	w16, wzr
	add	x17, sp, #48
	sub	x26, x24, #8
	mov	w18, #31                        // =0x1f
	mov	x0, x19
.LbtBB0_6:                                // =>This Loop Header: Depth=1
                                        //     Child Loop BB0_9 Depth 2
                                        //     Child Loop BB0_14 Depth 2
	ldr	w8, [x4, #8]
	cbz	w8, .LbtBB0_65
// %bb.7:                               //   in Loop: Header=BB0_6 Depth=1
	add	x8, x8, x8, lsl #1
	ldr	x3, [x4, #24]
	mov	x23, xzr
	lsl	x8, x8, #4
	b	.LbtBB0_9
.LbtBB0_8:                                //   in Loop: Header=BB0_9 Depth=2
	add	x23, x23, #48
	cmp	x8, x23
	b.eq	.LbtBB0_65
.LbtBB0_9:                                //   Parent Loop BB0_6 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	add	x9, x23, #80
	cmp	x9, x3
	b.hi	.LbtBB0_65
// %bb.10:                              //   in Loop: Header=BB0_9 Depth=2
	add	x9, x4, x23
	ldr	x27, [x9, #32]
	subs	x10, x1, x27
	b.lo	.LbtBB0_8
// %bb.11:                              //   in Loop: Header=BB0_9 Depth=2
	ldr	x9, [x9, #40]
	cmp	x10, x9
	b.hs	.LbtBB0_8
// %bb.12:                              //   in Loop: Header=BB0_6 Depth=1
	mov	x9, xzr
	mov	x10, xzr
	add	x25, x4, x23
	mov	x2, #-1                         // =0xffffffffffffffff
	str	w16, [sp, #28]                  // 4-byte Spill
	b	.LbtBB0_14
.LbtBB0_13:                               //   in Loop: Header=BB0_14 Depth=2
	add	x9, x9, #48
	cmp	x8, x9
	b.eq	.LbtBB0_20
.LbtBB0_14:                               //   Parent Loop BB0_6 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	add	x11, x9, #80
	cmp	x11, x3
	b.hi	.LbtBB0_20
// %bb.15:                              //   in Loop: Header=BB0_14 Depth=2
	add	x11, x4, x9
	ldp	x11, x12, [x11, #32]
	cbz	x12, .LbtBB0_18
// %bb.16:                              //   in Loop: Header=BB0_14 Depth=2
	subs	x11, x1, x11
	b.lo	.LbtBB0_13
// %bb.17:                              //   in Loop: Header=BB0_14 Depth=2
	cmp	x11, x12
	b.hs	.LbtBB0_13
	b	.LbtBB0_22
.LbtBB0_18:                               //   in Loop: Header=BB0_14 Depth=2
	sub	x12, x11, #1
	cmp	x12, x1
	b.hs	.LbtBB0_13
// %bb.19:                              //   in Loop: Header=BB0_14 Depth=2
	cmn	x2, #1
	add	x13, x9, #32
	ccmp	x11, x10, #2, ne
	cset	w12, hi
	cmp	w12, #0
	csel	x10, x11, x10, ne
	csel	x2, x13, x2, ne
	b	.LbtBB0_13
.LbtBB0_20:                               //   in Loop: Header=BB0_6 Depth=1
	cmn	x2, #1
	b.ne	.LbtBB0_23
// %bb.21:                              //   in Loop: Header=BB0_6 Depth=1
	mov	w10, wzr
	b	.LbtBB0_24
.LbtBB0_22:                               //   in Loop: Header=BB0_6 Depth=1
	add	x2, x9, #32
.LbtBB0_23:                               //   in Loop: Header=BB0_6 Depth=1
	str	x0, [sp, #16]                   // 8-byte Spill
	mov	x0, x20
	mov	x27, x4
	str	x24, [sp, #32]                  // 8-byte Spill
	mov	x24, x1
	mov	x1, x4
	mov	x28, x14
	mov	x22, x15
	bl	bt_print_entry
	mov	x4, x27
	ldp	x27, x8, [x25, #32]
	ldr	x0, [sp, #16]                   // 8-byte Reload
	mov	x1, x24
	ldr	x24, [sp, #32]                  // 8-byte Reload
	mov	w18, #31                        // =0x1f
	add	x17, sp, #48
	mov	x15, x22
	cmp	x8, #0
	mov	x14, x28
	movi	v0.2d, #0000000000000000
	cset	w10, eq
.LbtBB0_24:                               //   in Loop: Header=BB0_6 Depth=1
	add	x8, x4, x23
	ldr	x9, [sp, #40]                   // 8-byte Reload
	ldp	w28, w23, [x8, #64]
	add	x8, x23, x28
	cmp	x8, x9
	b.hi	.LbtBB0_65
// %bb.25:                              //   in Loop: Header=BB0_6 Depth=1
	mov	x25, x0
	add	x0, sp, #48
	str	x4, [sp, #32]                   // 8-byte Spill
	mov	x22, x24
	mov	x24, x1
	add	x1, x4, x14
	mov	x2, x15
	mov	x3, xzr
	mov	w4, wzr
	str	w10, [sp, #4]                   // 4-byte Spill
	str	w18, [sp, #48]
	str	xzr, [sp, #56]
	stp	q0, q0, [sp, #64]
	stp	q0, q0, [sp, #96]
	stp	q0, q0, [sp, #128]
	stp	q0, q0, [sp, #160]
	stp	q0, q0, [sp, #192]
	stp	q0, q0, [sp, #224]
	stp	q0, q0, [sp, #256]
	stp	q0, q0, [sp, #288]
	stp	q0, q0, [sp, #320]
	stp	q0, q0, [sp, #352]
	stp	q0, q0, [x17, #336]
	stp	q0, q0, [x17, #368]
	stp	q0, q0, [x17, #400]
	stp	q0, q0, [x17, #432]
	stp	q0, q0, [x17, #464]
	stp	q0, q0, [x17, #496]
	stp	q0, q0, [x17, #528]
	stp	q0, q0, [x17, #560]
	stp	x15, x14, [sp, #8]              // 16-byte Folded Spill
	bl	__lang_btimpl_cfi_run
	cbz	w0, .LbtBB0_65
// %bb.26:                              //   in Loop: Header=BB0_6 Depth=1
	mov	x8, x24
	add	x0, sp, #48
	mov	x2, x23
	sub	x3, x8, x27
	ldr	x8, [sp, #32]                   // 8-byte Reload
	mov	w4, #1                          // =0x1
	mov	x24, x22
	add	x1, x8, x28
	bl	__lang_btimpl_cfi_run
	cbz	w0, .LbtBB0_65
// %bb.27:                              //   in Loop: Header=BB0_6 Depth=1
	ldr	w9, [sp, #48]
	cmp	w9, #31
	b.hi	.LbtBB0_65
// %bb.28:                              //   in Loop: Header=BB0_6 Depth=1
	add	x10, sp, #640
	ldr	x8, [sp, #56]
	ldr	x9, [x10, x9, lsl #3]
	tbnz	x8, #63, .LbtBB0_30
// %bb.29:                              //   in Loop: Header=BB0_6 Depth=1
	cmn	x9, x8
	b.lo	.LbtBB0_31
	b	.LbtBB0_65
.LbtBB0_30:                               //   in Loop: Header=BB0_6 Depth=1
	neg	x10, x8
	cmp	x9, x10
	b.lo	.LbtBB0_65
.LbtBB0_31:                               //   in Loop: Header=BB0_6 Depth=1
	add	x8, x8, x9
	tst	x8, #0x7
	b.ne	.LbtBB0_65
// %bb.32:                              //   in Loop: Header=BB0_6 Depth=1
	subs	x9, x8, x25
	b.ls	.LbtBB0_65
// %bb.33:                              //   in Loop: Header=BB0_6 Depth=1
	cmp	x9, #256, lsl #12               // =1048576
	b.hi	.LbtBB0_65
// %bb.34:                              //   in Loop: Header=BB0_6 Depth=1
	cmp	x8, x19
	b.lo	.LbtBB0_65
// %bb.35:                              //   in Loop: Header=BB0_6 Depth=1
	cmp	x8, x24
	b.hs	.LbtBB0_65
// %bb.36:                              //   in Loop: Header=BB0_6 Depth=1
	ldrb	w9, [sp, #94]
	cmp	w9, #1
	b.ne	.LbtBB0_65
// %bb.37:                              //   in Loop: Header=BB0_6 Depth=1
	ldr	x9, [sp, #368]
	lsr	x10, x9, #29
	cbnz	x10, .LbtBB0_65
// %bb.38:                              //   in Loop: Header=BB0_6 Depth=1
	lsl	x9, x9, #3
	subs	x9, x8, x9
	b.lo	.LbtBB0_65
// %bb.39:                              //   in Loop: Header=BB0_6 Depth=1
	cmp	x9, x19
	b.lo	.LbtBB0_65
// %bb.40:                              //   in Loop: Header=BB0_6 Depth=1
	cmp	x9, x26
	b.hi	.LbtBB0_65
// %bb.41:                              //   in Loop: Header=BB0_6 Depth=1
	ldr	x1, [x9]
	cbz	x1, .LbtBB0_65
// %bb.42:                              //   in Loop: Header=BB0_6 Depth=1
	ldrb	w9, [sp, #93]
	cmp	w9, #1
	b.ne	.LbtBB0_48
// %bb.43:                              //   in Loop: Header=BB0_6 Depth=1
	ldr	x9, [sp, #360]
	lsr	x10, x9, #29
	cbnz	x10, .LbtBB0_65
// %bb.44:                              //   in Loop: Header=BB0_6 Depth=1
	lsl	x9, x9, #3
	subs	x9, x8, x9
	b.lo	.LbtBB0_65
// %bb.45:                              //   in Loop: Header=BB0_6 Depth=1
	cmp	x9, x19
	b.lo	.LbtBB0_65
// %bb.46:                              //   in Loop: Header=BB0_6 Depth=1
	cmp	x9, x26
	b.hi	.LbtBB0_65
// %bb.47:                              //   in Loop: Header=BB0_6 Depth=1
	ldr	x21, [x9]
.LbtBB0_48:                               //   in Loop: Header=BB0_6 Depth=1
	ldr	w16, [sp, #28]                  // 4-byte Reload
	movi	v0.2d, #0000000000000000
	ldr	w9, [sp, #4]                    // 4-byte Reload
	ldp	x15, x14, [sp, #8]              // 16-byte Folded Reload
	mov	x0, x8
	add	w16, w16, #1
	ldr	x4, [sp, #32]                   // 8-byte Reload
	add	x17, sp, #48
	cmp	w16, #64
	mov	w18, #31                        // =0x1f
	str	x8, [sp, #888]
	csinc	w9, w9, wzr, ne
	str	x21, [sp, #872]
	tbz	w9, #0, .LbtBB0_6
	b	.LbtBB0_65
.LbtBB0_49:
	mov	w8, #67108864                   // =0x4000000
	adds	x8, x19, x8
	csinv	x22, x8, xzr, lo
	cbz	x1, .LbtBB0_65
// %bb.50:
	mov	x0, x20
	bl	__lang_btimpl_print_raw
	cbz	x21, .LbtBB0_65
// %bb.51:
	and	x8, x21, #0x7
	cbnz	x8, .LbtBB0_65
// %bb.52:
	mov	w23, wzr
	sub	x24, x22, #8
	mov	w25, #63                        // =0x3f
.LbtBB0_53:                               // =>This Inner Loop Header: Depth=1
	cmp	x21, x24
	b.hi	.LbtBB0_65
// %bb.54:                              //   in Loop: Header=BB0_53 Depth=1
	cmp	x21, x19
	b.lo	.LbtBB0_65
// %bb.55:                              //   in Loop: Header=BB0_53 Depth=1
	cmp	x21, x22
	b.hs	.LbtBB0_65
// %bb.56:                              //   in Loop: Header=BB0_53 Depth=1
	mov	x8, x21
	ldr	x26, [x8], #8
	cmp	x8, x24
	b.hi	.LbtBB0_65
// %bb.57:                              //   in Loop: Header=BB0_53 Depth=1
	cmp	x8, x22
	b.hs	.LbtBB0_65
// %bb.58:                              //   in Loop: Header=BB0_53 Depth=1
	ldr	x1, [x8]
	cbz	x1, .LbtBB0_65
// %bb.59:                              //   in Loop: Header=BB0_53 Depth=1
	cbz	x26, .LbtBB0_62
// %bb.60:                              //   in Loop: Header=BB0_53 Depth=1
	subs	x8, x26, x21
	b.ls	.LbtBB0_65
// %bb.61:                              //   in Loop: Header=BB0_53 Depth=1
	cmp	x8, #256, lsl #12               // =1048576
	b.hi	.LbtBB0_65
.LbtBB0_62:                               //   in Loop: Header=BB0_53 Depth=1
	cbz	w25, .LbtBB0_65
// %bb.63:                              //   in Loop: Header=BB0_53 Depth=1
	mov	x0, x20
	add	w23, w23, #1
	bl	__lang_btimpl_print_raw
	cbz	x26, .LbtBB0_65
// %bb.64:                              //   in Loop: Header=BB0_53 Depth=1
	and	x8, x26, #0x7
	sub	w25, w25, #1
	mov	x21, x26
	cbz	x8, .LbtBB0_53
.LbtBB0_65:
	add	sp, sp, #912
	ldp	x20, x19, [sp, #80]             // 16-byte Folded Reload
	ldp	x22, x21, [sp, #64]             // 16-byte Folded Reload
	ldp	x24, x23, [sp, #48]             // 16-byte Folded Reload
	ldp	x26, x25, [sp, #32]             // 16-byte Folded Reload
	ldp	x28, x27, [sp, #16]             // 16-byte Folded Reload
	ldp	x29, x30, [sp], #96             // 16-byte Folded Reload
	ret
.LbtBB0_66:
	mov	x0, x20
	mov	x2, x19
	mov	x3, x21
	add	sp, sp, #912
	ldp	x20, x19, [sp, #80]             // 16-byte Folded Reload
	ldp	x22, x21, [sp, #64]             // 16-byte Folded Reload
	ldp	x24, x23, [sp, #48]             // 16-byte Folded Reload
	ldp	x26, x25, [sp, #32]             // 16-byte Folded Reload
	ldp	x28, x27, [sp, #16]             // 16-byte Folded Reload
	ldp	x29, x30, [sp], #96             // 16-byte Folded Reload
	b	__lang_btimpl_fp_walk
.Lfunc_end0:
	.size	__lang_bt_raw_impl, .Lfunc_end0-__lang_bt_raw_impl
                                        // -- End function
	.p2align	2                               // -- Begin function __lang_btimpl_fp_walk
	.type	__lang_btimpl_fp_walk,@function
__lang_btimpl_fp_walk:                             // @__lang_btimpl_fp_walk
// %bb.0:
	stp	x29, x30, [sp, #-80]!           // 16-byte Folded Spill
	mov	w8, #67108864                   // =0x4000000
	stp	x24, x23, [sp, #32]             // 16-byte Folded Spill
	mov	x29, sp
	adds	x8, x2, x8
	stp	x26, x25, [sp, #16]             // 16-byte Folded Spill
	csinv	x23, x8, xzr, lo
	stp	x22, x21, [sp, #48]             // 16-byte Folded Spill
	stp	x20, x19, [sp, #64]             // 16-byte Folded Spill
	cbz	x1, .LbtBB1_30
// %bb.1:
	mov	w26, #16972                     // =0x424c
	mov	x19, x4
	mov	x22, x3
	mov	x20, x2
	mov	x21, x0
	mov	w24, wzr
	sub	x25, x23, #8
	movk	w26, #12628, lsl #16
	b	.LbtBB1_3
.LbtBB1_2:                                //   in Loop: Header=BB1_3 Depth=1
	add	w24, w24, #1
	mov	x22, x8
	cmp	w24, #64
	b.eq	.LbtBB1_30
.LbtBB1_3:                                // =>This Loop Header: Depth=1
                                        //     Child Loop BB1_9 Depth 2
	cbz	x19, .LbtBB1_16
// %bb.4:                               //   in Loop: Header=BB1_3 Depth=1
	ldr	w8, [x19]
	cmp	w8, w26
	b.ne	.LbtBB1_16
// %bb.5:                               //   in Loop: Header=BB1_3 Depth=1
	ldrh	w8, [x19, #4]
	cmp	w8, #1
	b.ne	.LbtBB1_16
// %bb.6:                               //   in Loop: Header=BB1_3 Depth=1
	ldr	w10, [x19, #8]
	cbz	w10, .LbtBB1_16
// %bb.7:                               //   in Loop: Header=BB1_3 Depth=1
	add	x10, x10, x10, lsl #1
	ldr	x3, [x19, #24]
	mov	x8, xzr
	mov	x9, xzr
	mov	x2, #-1                         // =0xffffffffffffffff
	lsl	x10, x10, #4
	b	.LbtBB1_9
.LbtBB1_8:                                //   in Loop: Header=BB1_9 Depth=2
	add	x8, x8, #48
	cmp	x10, x8
	b.eq	.LbtBB1_15
.LbtBB1_9:                                //   Parent Loop BB1_3 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	add	x11, x8, #80
	cmp	x11, x3
	b.hi	.LbtBB1_15
// %bb.10:                              //   in Loop: Header=BB1_9 Depth=2
	add	x11, x19, x8
	ldp	x11, x12, [x11, #32]
	cbz	x12, .LbtBB1_13
// %bb.11:                              //   in Loop: Header=BB1_9 Depth=2
	subs	x11, x1, x11
	b.lo	.LbtBB1_8
// %bb.12:                              //   in Loop: Header=BB1_9 Depth=2
	cmp	x11, x12
	b.hs	.LbtBB1_8
	b	.LbtBB1_28
.LbtBB1_13:                               //   in Loop: Header=BB1_9 Depth=2
	sub	x12, x11, #1
	cmp	x12, x1
	b.hs	.LbtBB1_8
// %bb.14:                              //   in Loop: Header=BB1_9 Depth=2
	cmn	x2, #1
	add	x13, x8, #32
	ccmp	x11, x9, #2, ne
	cset	w12, hi
	cmp	w12, #0
	csel	x9, x11, x9, ne
	csel	x2, x13, x2, ne
	b	.LbtBB1_8
.LbtBB1_15:                               //   in Loop: Header=BB1_3 Depth=1
	cmn	x2, #1
	b.ne	.LbtBB1_29
.LbtBB1_16:                               //   in Loop: Header=BB1_3 Depth=1
	mov	x0, x21
	bl	__lang_btimpl_print_raw
	cbz	x22, .LbtBB1_30
.LbtBB1_17:                               //   in Loop: Header=BB1_3 Depth=1
	and	x8, x22, #0x7
	cbnz	x8, .LbtBB1_30
// %bb.18:                              //   in Loop: Header=BB1_3 Depth=1
	cmp	x22, x20
	b.lo	.LbtBB1_30
// %bb.19:                              //   in Loop: Header=BB1_3 Depth=1
	cmp	x22, x23
	b.hs	.LbtBB1_30
// %bb.20:                              //   in Loop: Header=BB1_3 Depth=1
	cmp	x22, x25
	b.hi	.LbtBB1_30
// %bb.21:                              //   in Loop: Header=BB1_3 Depth=1
	mov	x9, x22
	ldr	x8, [x9], #8
	cmp	x9, x20
	b.lo	.LbtBB1_30
// %bb.22:                              //   in Loop: Header=BB1_3 Depth=1
	cmp	x9, x23
	b.hs	.LbtBB1_30
// %bb.23:                              //   in Loop: Header=BB1_3 Depth=1
	cmp	x9, x25
	b.hi	.LbtBB1_30
// %bb.24:                              //   in Loop: Header=BB1_3 Depth=1
	ldr	x1, [x9]
	cbz	x1, .LbtBB1_30
// %bb.25:                              //   in Loop: Header=BB1_3 Depth=1
	cbz	x8, .LbtBB1_2
// %bb.26:                              //   in Loop: Header=BB1_3 Depth=1
	subs	x9, x8, x22
	b.ls	.LbtBB1_30
// %bb.27:                              //   in Loop: Header=BB1_3 Depth=1
	cmp	x9, #256, lsl #12               // =1048576
	b.ls	.LbtBB1_2
	b	.LbtBB1_30
.LbtBB1_28:                               //   in Loop: Header=BB1_3 Depth=1
	add	x2, x8, #32
.LbtBB1_29:                               //   in Loop: Header=BB1_3 Depth=1
	mov	x0, x21
	mov	x1, x19
	bl	bt_print_entry
	cbnz	x22, .LbtBB1_17
.LbtBB1_30:
	ldp	x20, x19, [sp, #64]             // 16-byte Folded Reload
	ldp	x22, x21, [sp, #48]             // 16-byte Folded Reload
	ldp	x24, x23, [sp, #32]             // 16-byte Folded Reload
	ldp	x26, x25, [sp, #16]             // 16-byte Folded Reload
	ldp	x29, x30, [sp], #80             // 16-byte Folded Reload
	ret
.Lfunc_end1:
	.size	__lang_btimpl_fp_walk, .Lfunc_end1-__lang_btimpl_fp_walk
                                        // -- End function
	.p2align	2                               // -- Begin function __lang_btimpl_print_raw
	.type	__lang_btimpl_print_raw,@function
__lang_btimpl_print_raw:                           // @__lang_btimpl_print_raw
// %bb.0:
	sub	sp, sp, #16
	mov	x10, x1
	mov	w8, #64                         // =0x40
	mov	x9, x0
	mov	w2, #7                          // =0x7
	adrp	x1, .L.str.6
	add	x1, x1, :lo12:.L.str.6
	//APP
	svc	#0
	//NO_APP
	and	x11, x10, #0xf
	adrp	x8, __lang_btimpl_hex64.hex
	add	x8, x8, :lo12:__lang_btimpl_hex64.hex
	ubfx	x12, x10, #4, #4
	ubfx	x13, x10, #8, #4
	ldrb	w11, [x8, x11]
	ubfx	x14, x10, #12, #4
	mov	x0, x9
	ldrb	w12, [x8, x12]
	mov	x1, sp
	mov	w2, #16                         // =0x10
	strb	w11, [sp, #15]
	ldrb	w11, [x8, x13]
	ubfx	x13, x10, #16, #4
	strb	w12, [sp, #14]
	ldrb	w12, [x8, x14]
	ubfx	x14, x10, #20, #4
	strb	w11, [sp, #13]
	ldrb	w11, [x8, x13]
	ubfx	x13, x10, #24, #4
	strb	w12, [sp, #12]
	ldrb	w12, [x8, x14]
	lsr	w14, w10, #28
	strb	w11, [sp, #11]
	ldrb	w11, [x8, x13]
	ubfx	x13, x10, #32, #4
	strb	w12, [sp, #10]
	ldrb	w12, [x8, x14]
	ubfx	x14, x10, #36, #4
	strb	w11, [sp, #9]
	ldrb	w11, [x8, x13]
	ubfx	x13, x10, #40, #4
	strb	w12, [sp, #8]
	ldrb	w12, [x8, x14]
	ubfx	x14, x10, #44, #4
	strb	w11, [sp, #7]
	ldrb	w11, [x8, x13]
	ubfx	x13, x10, #48, #4
	strb	w12, [sp, #6]
	ldrb	w12, [x8, x14]
	ubfx	x14, x10, #52, #4
	strb	w11, [sp, #5]
	ldrb	w11, [x8, x13]
	ubfx	x13, x10, #56, #4
	lsr	x10, x10, #60
	strb	w12, [sp, #4]
	ldrb	w12, [x8, x14]
	strb	w11, [sp, #3]
	ldrb	w11, [x8, x13]
	ldrb	w8, [x8, x10]
	strb	w12, [sp, #2]
	strb	w11, [sp, #1]
	strb	w8, [sp]
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
	adrp	x1, .L.str.7
	add	x1, x1, :lo12:.L.str.7
	mov	x0, x9
	mov	w2, #1                          // =0x1
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
	add	sp, sp, #16
	ret
.Lfunc_end2:
	.size	__lang_btimpl_print_raw, .Lfunc_end2-__lang_btimpl_print_raw
                                        // -- End function
	.p2align	2                               // -- Begin function bt_print_entry
	.type	bt_print_entry,@function
bt_print_entry:                         // @bt_print_entry
// %bb.0:
	sub	sp, sp, #16
	add	x8, x1, x2
	mov	x10, x1
	mov	x9, x0
	ldp	w14, w15, [x8, #16]
	ldp	w12, w11, [x8, #24]
	mov	w8, #64                         // =0x40
	adrp	x1, .L.str.1
	add	x1, x1, :lo12:.L.str.1
	add	x16, x10, x14
	cmp	x3, x14
	adrp	x14, .L.str
	add	x14, x14, :lo12:.L.str
	mov	w2, #5                          // =0x5
	//APP
	svc	#0
	//NO_APP
	csel	x8, x16, x14, hi
	mov	x13, xzr
	ldrb	w16, [x8]
	cmp	w16, #0
	csel	x1, x14, x8, eq
.LbtBB3_1:                                // =>This Inner Loop Header: Depth=1
	ldrb	w8, [x1, x13]
	add	x13, x13, #1
	cbnz	w8, .LbtBB3_1
// %bb.2:
	add	x8, x10, x15
	cmp	x3, x15
	csel	x10, x8, x14, hi
	subs	x2, x13, #1
	b.eq	.LbtBB3_4
// %bb.3:
	mov	x0, x9
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
.LbtBB3_4:
	mov	x0, x9
	mov	w2, #2                          // =0x2
	adrp	x1, .L.str.2
	add	x1, x1, :lo12:.L.str.2
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
	ldrb	w8, [x10]
	mov	x13, xzr
	cmp	w8, #0
	csel	x1, x14, x10, eq
.LbtBB3_5:                                // =>This Inner Loop Header: Depth=1
	ldrb	w8, [x1, x13]
	add	x13, x13, #1
	cbnz	w8, .LbtBB3_5
// %bb.6:
	subs	x2, x13, #1
	b.eq	.LbtBB3_8
// %bb.7:
	mov	x0, x9
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
.LbtBB3_8:
	mov	x0, x9
	adrp	x1, .L.str.3
	add	x1, x1, :lo12:.L.str.3
	mov	w2, #1                          // =0x1
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
	cbz	w12, .LbtBB3_13
// %bb.9:
	cmp	w12, #10
	b.lo	.LbtBB3_14
// %bb.10:
	mov	w10, #52429                     // =0xcccd
	mov	x8, xzr
	mov	w13, #246                       // =0xf6
	movk	w10, #52428, lsl #16
	add	x14, sp, #6
.LbtBB3_11:                               // =>This Inner Loop Header: Depth=1
	sub	w15, w12, #10
	umull	x12, w15, w10
	cmp	w15, #89
	lsr	x12, x12, #35
	madd	w16, w12, w13, w15
	add	w12, w12, #1
	orr	w15, w16, #0x30
	strb	w15, [x14, x8]
	add	x8, x8, #1
	b.hi	.LbtBB3_11
// %bb.12:
	add	x10, x8, #1
	b	.LbtBB3_15
.LbtBB3_13:
	mov	x0, x9
	adrp	x1, .L.str.5
	add	x1, x1, :lo12:.L.str.5
	mov	w2, #1                          // =0x1
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
	b	.LbtBB3_17
.LbtBB3_14:
	mov	x8, xzr
	mov	w10, #1                         // =0x1
.LbtBB3_15:
	add	x13, sp, #6
	orr	w12, w12, #0x30
	add	x14, x10, x13
	add	w10, w10, #1
	strb	w12, [x13, x8]
	sub	x1, x14, #1
.LbtBB3_16:                               // =>This Inner Loop Header: Depth=1
	mov	x0, x9
	mov	w2, #1                          // =0x1
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
	sub	w10, w10, #1
	sub	x1, x1, #1
	cmp	w10, #1
	b.gt	.LbtBB3_16
.LbtBB3_17:
	mov	x0, x9
	adrp	x1, .L.str.3
	add	x1, x1, :lo12:.L.str.3
	mov	w2, #1                          // =0x1
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
	cbz	w11, .LbtBB3_22
// %bb.18:
	cmp	w11, #10
	b.lo	.LbtBB3_23
// %bb.19:
	mov	w10, #52429                     // =0xcccd
	mov	x8, xzr
	mov	w12, #246                       // =0xf6
	movk	w10, #52428, lsl #16
	add	x13, sp, #6
.LbtBB3_20:                               // =>This Inner Loop Header: Depth=1
	sub	w14, w11, #10
	umull	x11, w14, w10
	cmp	w14, #89
	lsr	x11, x11, #35
	madd	w15, w11, w12, w14
	add	w11, w11, #1
	orr	w14, w15, #0x30
	strb	w14, [x13, x8]
	add	x8, x8, #1
	b.hi	.LbtBB3_20
// %bb.21:
	add	x10, x8, #1
	b	.LbtBB3_24
.LbtBB3_22:
	mov	x0, x9
	adrp	x1, .L.str.5
	add	x1, x1, :lo12:.L.str.5
	mov	w2, #1                          // =0x1
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
	b	.LbtBB3_26
.LbtBB3_23:
	mov	x8, xzr
	mov	w10, #1                         // =0x1
.LbtBB3_24:
	add	x12, sp, #6
	orr	w11, w11, #0x30
	add	x13, x10, x12
	add	w10, w10, #1
	strb	w11, [x12, x8]
	sub	x1, x13, #1
.LbtBB3_25:                               // =>This Inner Loop Header: Depth=1
	mov	x0, x9
	mov	w2, #1                          // =0x1
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
	sub	w10, w10, #1
	sub	x1, x1, #1
	cmp	w10, #1
	b.gt	.LbtBB3_25
.LbtBB3_26:
	mov	x0, x9
	adrp	x1, .L.str.4
	add	x1, x1, :lo12:.L.str.4
	mov	w2, #2                          // =0x2
	mov	w8, #64                         // =0x40
	//APP
	svc	#0
	//NO_APP
	add	sp, sp, #16
	ret
.Lfunc_end3:
	.size	bt_print_entry, .Lfunc_end3-bt_print_entry
                                        // -- End function
	.section	.rodata.cst16,"aM",@progbits,16
	.p2align	4, 0x0                          // -- Begin function __lang_btimpl_cfi_run
.LCPI4_0:
	.xword	16                              // 0x10
	.xword	24                              // 0x18
.LCPI4_1:
	.xword	0                               // 0x0
	.xword	8                               // 0x8
	.text
	.p2align	2
	.type	__lang_btimpl_cfi_run,@function
__lang_btimpl_cfi_run:                             // @__lang_btimpl_cfi_run
// %bb.0:
	mov	w9, #1                          // =0x1
	cbz	x2, .LbtBB4_168
// %bb.1:
	sub	sp, sp, #256
                                        // implicit-def: $q1
                                        // kill: killed $q1
	movi	v0.2d, #0x000000000000ff
	stp	x20, x19, [sp, #240]            // 16-byte Folded Spill
	mov	x10, xzr
                                        // implicit-def: $q1
                                        // kill: killed $q1
	mov	w7, wzr
	add	x11, x1, x2
	add	x12, x0, #16
                                        // implicit-def: $q1
                                        // kill: killed $q1
	add	x13, x0, #80
	adrp	x14, .LCPI4_0
	adrp	x15, .LCPI4_1
                                        // implicit-def: $q1
                                        // kill: killed $q1
	mov	w16, #4                         // =0x4
	mov	w17, #2                         // =0x2
	mov	w18, #56                        // =0x38
                                        // implicit-def: $q1
                                        // kill: killed $q1
	mov	x2, #-128                       // =0xffffffffffffff80
	mov	x19, x1
	stp	d15, d14, [sp, #144]            // 16-byte Folded Spill
                                        // implicit-def: $q1
                                        // kill: killed $q1
	stp	d13, d12, [sp, #160]            // 16-byte Folded Spill
                                        // implicit-def: $q27
                                        // implicit-def: $q28
                                        // implicit-def: $q18
                                        // implicit-def: $q19
                                        // implicit-def: $q20
                                        // implicit-def: $q21
                                        // implicit-def: $q22
                                        // implicit-def: $q23
                                        // implicit-def: $q24
                                        // implicit-def: $q25
                                        // implicit-def: $q26
                                        // implicit-def: $q29
                                        // implicit-def: $q30
                                        // implicit-def: $q31
                                        // implicit-def: $q12
                                        // implicit-def: $q13
                                        // implicit-def: $q14
                                        // implicit-def: $q15
                                        // implicit-def: $x5
                                        // implicit-def: $w6
                                        // implicit-def: $q2
                                        // implicit-def: $q3
                                        // implicit-def: $q4
                                        // implicit-def: $q5
                                        // implicit-def: $q1
                                        // kill: killed $q1
	stp	d11, d10, [sp, #176]            // 16-byte Folded Spill
                                        // implicit-def: $q10
                                        // implicit-def: $q11
                                        // implicit-def: $q1
                                        // kill: killed $q1
	stp	d9, d8, [sp, #192]              // 16-byte Folded Spill
                                        // implicit-def: $q8
                                        // implicit-def: $q9
                                        // implicit-def: $q1
	str	x23, [sp, #208]                 // 8-byte Spill
                                        // kill: killed $q1
	stp	x22, x21, [sp, #224]            // 16-byte Folded Spill
                                        // implicit-def: $q1
	b	.LbtBB4_4
.LbtBB4_2:                                //   in Loop: Header=BB4_4 Depth=1
	and	x8, x20, #0x3f
	strb	wzr, [x12, x8]
	str	xzr, [x13, x8, lsl #3]
.LbtBB4_3:                                //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	mov	x1, x19
	b.hs	.LbtBB4_169
.LbtBB4_4:                                // =>This Loop Header: Depth=1
                                        //     Child Loop BB4_16 Depth 2
                                        //     Child Loop BB4_42 Depth 2
                                        //     Child Loop BB4_104 Depth 2
                                        //     Child Loop BB4_144 Depth 2
                                        //     Child Loop BB4_94 Depth 2
                                        //     Child Loop BB4_132 Depth 2
                                        //     Child Loop BB4_66 Depth 2
                                        //     Child Loop BB4_111 Depth 2
                                        //     Child Loop BB4_151 Depth 2
                                        //     Child Loop BB4_99 Depth 2
                                        //     Child Loop BB4_89 Depth 2
                                        //     Child Loop BB4_59 Depth 2
                                        //     Child Loop BB4_137 Depth 2
                                        //     Child Loop BB4_118 Depth 2
                                        //     Child Loop BB4_33 Depth 2
                                        //     Child Loop BB4_73 Depth 2
                                        //     Child Loop BB4_84 Depth 2
                                        //     Child Loop BB4_156 Depth 2
                                        //     Child Loop BB4_125 Depth 2
                                        //     Child Loop BB4_50 Depth 2
	ldrb	w20, [x19], #1
	lsr	w8, w20, #6
	cmp	w8, #1
	b.gt	.LbtBB4_13
// %bb.5:                               //   in Loop: Header=BB4_4 Depth=1
	cbnz	w8, .LbtBB4_19
// %bb.6:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #10
	b.gt	.LbtBB4_25
// %bb.7:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #5
	b.gt	.LbtBB4_30
// %bb.8:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #2
	b.gt	.LbtBB4_45
// %bb.9:                               //   in Loop: Header=BB4_4 Depth=1
	cbz	w20, .LbtBB4_3
// %bb.10:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #1
	b.eq	.LbtBB4_114
// %bb.11:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #2
	b.ne	.LbtBB4_171
// %bb.12:                              //   in Loop: Header=BB4_4 Depth=1
	mov	w8, #1                          // =0x1
	b	.LbtBB4_47
.LbtBB4_13:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	w8, #2
	b.ne	.LbtBB4_2
// %bb.14:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.15:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x22, xzr
	mov	x21, xzr
	add	x19, x1, #2
.LbtBB4_16:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x19, #-1]
	and	x1, x8, #0x7f
	lsl	x1, x1, x22
	orr	x21, x1, x21
	tbz	w8, #7, .LbtBB4_24
// %bb.17:                              //   in Loop: Header=BB4_16 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.18:                              //   in Loop: Header=BB4_16 Depth=2
	cmp	x22, #56
	add	x22, x22, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_16
	b	.LbtBB4_171
.LbtBB4_19:                               //   in Loop: Header=BB4_4 Depth=1
	and	x1, x20, #0x3f
	cbz	w4, .LbtBB4_23
// %bb.20:                              //   in Loop: Header=BB4_4 Depth=1
	cbz	w1, .LbtBB4_23
// %bb.21:                              //   in Loop: Header=BB4_4 Depth=1
	subs	x20, x3, x10
	mov	w8, #1                          // =0x1
	b.lo	.LbtBB4_171
// %bb.22:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x20, x1
	b.lo	.LbtBB4_171
.LbtBB4_23:                               //   in Loop: Header=BB4_4 Depth=1
	add	x10, x10, x1
	b	.LbtBB4_3
.LbtBB4_24:                               //   in Loop: Header=BB4_4 Depth=1
	and	x8, x20, #0x3f
	strb	w9, [x12, x8]
	str	x21, [x13, x8, lsl #3]
	b	.LbtBB4_3
.LbtBB4_25:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #17
	b.gt	.LbtBB4_36
// %bb.26:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #12
	b.le	.LbtBB4_55
// %bb.27:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #13
	b.eq	.LbtBB4_87
// %bb.28:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #14
	b.eq	.LbtBB4_97
// %bb.29:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #17
	b.eq	.LbtBB4_82
	b	.LbtBB4_171
.LbtBB4_30:                               //   in Loop: Header=BB4_4 Depth=1
	sub	w21, w20, #7
	cmp	w21, #3
	b.hs	.LbtBB4_52
// %bb.31:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.32:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x22, xzr
	mov	x21, xzr
	add	x19, x1, #2
	add	x1, x1, #3
.LbtBB4_33:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x19, #-1]
	and	x23, x8, #0x7f
	lsl	x23, x23, x22
	orr	x21, x23, x21
	tbz	w8, #7, .LbtBB4_69
// %bb.34:                              //   in Loop: Header=BB4_33 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.35:                              //   in Loop: Header=BB4_33 Depth=2
	cmp	x22, #56
	add	x22, x22, #7
	add	x19, x19, #1
	add	x1, x1, #1
	b.ls	.LbtBB4_33
	b	.LbtBB4_171
.LbtBB4_36:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #19
	b.le	.LbtBB4_62
// %bb.37:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #20
	b.eq	.LbtBB4_92
// %bb.38:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #21
	b.eq	.LbtBB4_102
// %bb.39:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #46
	b.ne	.LbtBB4_171
// %bb.40:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.41:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x20, xzr
	add	x19, x1, #2
.LbtBB4_42:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldursb	w8, [x19, #-1]
	tbz	w8, #31, .LbtBB4_3
// %bb.43:                              //   in Loop: Header=BB4_42 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.44:                              //   in Loop: Header=BB4_42 Depth=2
	cmp	x20, #56
	add	x20, x20, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_42
	b	.LbtBB4_171
.LbtBB4_45:                               //   in Loop: Header=BB4_4 Depth=1
	sub	w21, w20, #3
	cmp	w21, #2
	b.hs	.LbtBB4_81
// %bb.46:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #3
	csel	x8, x17, x16, eq
.LbtBB4_47:                               //   in Loop: Header=BB4_4 Depth=1
	sub	x1, x11, x19
	cmp	x1, x8
	b.lo	.LbtBB4_170
// %bb.48:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x8, #3
	b.hi	.LbtBB4_76
// %bb.49:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x20, xzr
	mov	x1, xzr
.LbtBB4_50:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldrb	w21, [x19], #1
	subs	x8, x8, #1
	lsl	x21, x21, x20
	add	x20, x20, #8
	orr	x1, x21, x1
	b.ne	.LbtBB4_50
// %bb.51:                              //   in Loop: Header=BB4_4 Depth=1
	cbnz	w4, .LbtBB4_77
	b	.LbtBB4_80
.LbtBB4_52:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #6
	b.eq	.LbtBB4_116
// %bb.53:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #10
	b.ne	.LbtBB4_171
// %bb.54:                              //   in Loop: Header=BB4_4 Depth=1
	ldp	q1, q2, [x0, #176]
	mov	w7, #1                          // =0x1
	ldp	q25, q26, [x0, #304]
	ldr	x5, [x0, #8]
	ldp	q23, q24, [x0, #272]
	ldr	w6, [x0]
	stp	q2, q1, [sp, #16]               // 32-byte Folded Spill
	ldp	q1, q2, [x0, #144]
	ldp	q21, q22, [x0, #240]
	ldp	q19, q20, [x0, #208]
	stp	q2, q1, [sp, #48]               // 32-byte Folded Spill
	ldp	q1, q2, [x0, #112]
	ldp	q11, q12, [x0, #432]
	ldp	q9, q10, [x0, #400]
	stp	q2, q1, [sp, #80]               // 32-byte Folded Spill
	ldp	q1, q2, [x0, #80]
	ldp	q31, q8, [x0, #368]
	ldp	q29, q30, [x0, #336]
	stp	q2, q1, [sp, #112]              // 32-byte Folded Spill
	ldp	q18, q1, [x0, #16]
	ldp	q28, q27, [x0, #48]
	ldp	q4, q5, [x0, #560]
	str	q1, [sp]                        // 16-byte Spill
	ldp	q2, q3, [x0, #528]
	ldp	q15, q1, [x0, #496]
	ldp	q13, q14, [x0, #464]
	b	.LbtBB4_3
.LbtBB4_55:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #11
	b.eq	.LbtBB4_107
// %bb.56:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #12
	b.ne	.LbtBB4_171
// %bb.57:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.58:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x22, xzr
	mov	x20, xzr
	add	x21, x1, #2
	add	x19, x1, #3
.LbtBB4_59:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x21, #-1]
	and	x1, x8, #0x7f
	lsl	x1, x1, x22
	orr	x20, x1, x20
	tbz	w8, #7, .LbtBB4_135
// %bb.60:                              //   in Loop: Header=BB4_59 Depth=2
	cmp	x21, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.61:                              //   in Loop: Header=BB4_59 Depth=2
	cmp	x22, #56
	add	x22, x22, #7
	add	x21, x21, #1
	add	x19, x19, #1
	b.ls	.LbtBB4_59
	b	.LbtBB4_171
.LbtBB4_62:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #18
	b.eq	.LbtBB4_109
// %bb.63:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #19
	b.ne	.LbtBB4_171
// %bb.64:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.65:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x20, xzr
	mov	x21, xzr
	add	x19, x1, #2
.LbtBB4_66:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x19, #-1]
	and	x1, x8, #0x7f
	lsl	x1, x1, x21
	orr	x20, x1, x20
	tbz	w8, #7, .LbtBB4_140
// %bb.67:                              //   in Loop: Header=BB4_66 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.68:                              //   in Loop: Header=BB4_66 Depth=2
	cmp	x21, #56
	add	x21, x21, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_66
	b	.LbtBB4_171
.LbtBB4_69:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	x21, #63
	b.hi	.LbtBB4_170
// %bb.70:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #9
	b.ne	.LbtBB4_160
// %bb.71:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.72:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x19, xzr
.LbtBB4_73:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldursb	w8, [x1, #-1]
	tbz	w8, #31, .LbtBB4_159
// %bb.74:                              //   in Loop: Header=BB4_73 Depth=2
	cmp	x1, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.75:                              //   in Loop: Header=BB4_73 Depth=2
	cmp	x19, #56
	add	x19, x19, #7
	add	x1, x1, #1
	b.ls	.LbtBB4_73
	b	.LbtBB4_171
.LbtBB4_76:                               //   in Loop: Header=BB4_4 Depth=1
	ldr	s6, [x19]
	ldr	q16, [x14, :lo12:.LCPI4_0]
	and	x8, x8, #0x4
	ldr	q17, [x15, :lo12:.LCPI4_1]
	add	x19, x19, x8
	ushll	v6.8h, v6.8b, #0
	ushll	v6.4s, v6.4h, #0
	ushll	v7.2d, v6.2s, #0
	ushll2	v6.2d, v6.4s, #0
	and	v7.16b, v7.16b, v0.16b
	and	v6.16b, v6.16b, v0.16b
	ushl	v6.2d, v6.2d, v16.2d
	ushl	v7.2d, v7.2d, v17.2d
	orr	v6.16b, v7.16b, v6.16b
	mov	d7, v6.d[1]
	orr	v6.8b, v6.8b, v7.8b
	fmov	x1, d6
	cbz	w4, .LbtBB4_80
.LbtBB4_77:                               //   in Loop: Header=BB4_4 Depth=1
	cbz	x1, .LbtBB4_80
// %bb.78:                              //   in Loop: Header=BB4_4 Depth=1
	subs	x20, x3, x10
	mov	w8, #1                          // =0x1
	b.lo	.LbtBB4_171
// %bb.79:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x1, x20
	b.hi	.LbtBB4_171
.LbtBB4_80:                               //   in Loop: Header=BB4_4 Depth=1
	add	x10, x1, x10
	b	.LbtBB4_3
.LbtBB4_81:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #5
	b.ne	.LbtBB4_171
.LbtBB4_82:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.83:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x23, xzr
	mov	x21, xzr
	add	x22, x1, #2
	add	x19, x1, #3
.LbtBB4_84:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x22, #-1]
	and	x1, x8, #0x7f
	lsl	x1, x1, x23
	orr	x21, x1, x21
	tbz	w8, #7, .LbtBB4_121
// %bb.85:                              //   in Loop: Header=BB4_84 Depth=2
	cmp	x22, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.86:                              //   in Loop: Header=BB4_84 Depth=2
	cmp	x23, #56
	add	x23, x23, #7
	add	x22, x22, #1
	add	x19, x19, #1
	b.ls	.LbtBB4_84
	b	.LbtBB4_171
.LbtBB4_87:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.88:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x21, xzr
	mov	x20, xzr
	add	x19, x1, #2
.LbtBB4_89:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x19, #-1]
	and	x1, x8, #0x7f
	lsl	x1, x1, x21
	orr	x20, x1, x20
	tbz	w8, #7, .LbtBB4_128
// %bb.90:                              //   in Loop: Header=BB4_89 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.91:                              //   in Loop: Header=BB4_89 Depth=2
	cmp	x21, #56
	add	x21, x21, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_89
	b	.LbtBB4_171
.LbtBB4_92:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.93:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x22, xzr
	mov	x20, xzr
	add	x21, x1, #2
	add	x19, x1, #3
.LbtBB4_94:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x21, #-1]
	and	x1, x8, #0x7f
	lsl	x1, x1, x22
	orr	x20, x1, x20
	tbz	w8, #7, .LbtBB4_130
// %bb.95:                              //   in Loop: Header=BB4_94 Depth=2
	cmp	x21, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.96:                              //   in Loop: Header=BB4_94 Depth=2
	cmp	x22, #56
	add	x22, x22, #7
	add	x21, x21, #1
	add	x19, x19, #1
	b.ls	.LbtBB4_94
	b	.LbtBB4_171
.LbtBB4_97:                               //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.98:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x21, xzr
	mov	x20, xzr
	add	x19, x1, #2
.LbtBB4_99:                               //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x19, #-1]
	and	x1, x8, #0x7f
	lsl	x1, x1, x21
	orr	x20, x1, x20
	tbz	w8, #7, .LbtBB4_141
// %bb.100:                             //   in Loop: Header=BB4_99 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.101:                             //   in Loop: Header=BB4_99 Depth=2
	cmp	x21, #56
	add	x21, x21, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_99
	b	.LbtBB4_171
.LbtBB4_102:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.103:                             //   in Loop: Header=BB4_4 Depth=1
	mov	x22, xzr
	mov	x20, xzr
	add	x21, x1, #2
	add	x19, x1, #3
.LbtBB4_104:                              //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x21, #-1]
	and	x1, x8, #0x7f
	lsl	x1, x1, x22
	orr	x20, x1, x20
	tbz	w8, #7, .LbtBB4_142
// %bb.105:                             //   in Loop: Header=BB4_104 Depth=2
	cmp	x21, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.106:                             //   in Loop: Header=BB4_104 Depth=2
	cmp	x22, #56
	add	x22, x22, #7
	add	x21, x21, #1
	add	x19, x19, #1
	b.ls	.LbtBB4_104
	b	.LbtBB4_171
.LbtBB4_107:                              //   in Loop: Header=BB4_4 Depth=1
	cbz	w7, .LbtBB4_170
// %bb.108:                             //   in Loop: Header=BB4_4 Depth=1
	ldp	q6, q7, [sp, #112]              // 32-byte Folded Reload
	mov	w7, #1                          // =0x1
	str	w6, [x0]
	str	x5, [x0, #8]
	stp	q28, q27, [x0, #48]
	stp	q7, q6, [x0, #80]
	ldp	q6, q7, [sp, #80]               // 32-byte Folded Reload
	stp	q19, q20, [x0, #208]
	stp	q21, q22, [x0, #240]
	stp	q7, q6, [x0, #112]
	ldp	q6, q7, [sp, #48]               // 32-byte Folded Reload
	stp	q23, q24, [x0, #272]
	stp	q25, q26, [x0, #304]
	stp	q7, q6, [x0, #144]
	ldp	q6, q7, [sp, #16]               // 32-byte Folded Reload
	stp	q29, q30, [x0, #336]
	stp	q31, q8, [x0, #368]
	stp	q7, q6, [x0, #176]
	ldr	q6, [sp]                        // 16-byte Reload
	stp	q9, q10, [x0, #400]
	stp	q18, q6, [x0, #16]
	stp	q11, q12, [x0, #432]
	stp	q13, q14, [x0, #464]
	stp	q15, q1, [x0, #496]
	stp	q2, q3, [x0, #528]
	stp	q4, q5, [x0, #560]
	b	.LbtBB4_3
.LbtBB4_109:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.110:                             //   in Loop: Header=BB4_4 Depth=1
	mov	x22, xzr
	mov	x20, xzr
	add	x21, x1, #2
	add	x19, x1, #3
.LbtBB4_111:                              //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x21, #-1]
	and	x1, x8, #0x7f
	lsl	x1, x1, x22
	orr	x20, x1, x20
	tbz	w8, #7, .LbtBB4_149
// %bb.112:                             //   in Loop: Header=BB4_111 Depth=2
	cmp	x21, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.113:                             //   in Loop: Header=BB4_111 Depth=2
	cmp	x22, #56
	add	x22, x22, #7
	add	x21, x21, #1
	add	x19, x19, #1
	b.ls	.LbtBB4_111
	b	.LbtBB4_171
.LbtBB4_114:                              //   in Loop: Header=BB4_4 Depth=1
	sub	x8, x11, x19
	cmp	x8, #8
	b.lo	.LbtBB4_170
// %bb.115:                             //   in Loop: Header=BB4_4 Depth=1
	add	x19, x1, #9
	b	.LbtBB4_3
.LbtBB4_116:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x19, x11
	b.hs	.LbtBB4_170
// %bb.117:                             //   in Loop: Header=BB4_4 Depth=1
	mov	x21, xzr
	mov	x20, xzr
	add	x19, x1, #2
.LbtBB4_118:                              //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x19, #-1]
	and	x1, x8, #0x7f
	lsl	x1, x1, x21
	orr	x20, x1, x20
	tbz	w8, #7, .LbtBB4_147
// %bb.119:                             //   in Loop: Header=BB4_118 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.120:                             //   in Loop: Header=BB4_118 Depth=2
	cmp	x21, #56
	add	x21, x21, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_118
	b	.LbtBB4_171
.LbtBB4_121:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x21, #63
	b.hi	.LbtBB4_170
// %bb.122:                             //   in Loop: Header=BB4_4 Depth=1
	cmp	w20, #5
	b.ne	.LbtBB4_154
// %bb.123:                             //   in Loop: Header=BB4_4 Depth=1
	cmp	x22, x11
	b.hs	.LbtBB4_170
// %bb.124:                             //   in Loop: Header=BB4_4 Depth=1
	mov	x20, xzr
	mov	x1, xzr
.LbtBB4_125:                              //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x19, #-1]
	and	x22, x8, #0x7f
	lsl	x22, x22, x20
	orr	x1, x22, x1
	tbz	w8, #7, .LbtBB4_166
// %bb.126:                             //   in Loop: Header=BB4_125 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.127:                             //   in Loop: Header=BB4_125 Depth=2
	cmp	x20, #56
	add	x20, x20, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_125
	b	.LbtBB4_171
.LbtBB4_128:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x20, #63
	b.hi	.LbtBB4_170
// %bb.129:                             //   in Loop: Header=BB4_4 Depth=1
	str	w20, [x0]
	b	.LbtBB4_3
.LbtBB4_130:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x21, x11
	b.hs	.LbtBB4_170
// %bb.131:                             //   in Loop: Header=BB4_4 Depth=1
	mov	x1, xzr
.LbtBB4_132:                              //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldursb	w8, [x19, #-1]
	tbz	w8, #31, .LbtBB4_147
// %bb.133:                             //   in Loop: Header=BB4_132 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.134:                             //   in Loop: Header=BB4_132 Depth=2
	cmp	x1, #56
	add	x1, x1, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_132
	b	.LbtBB4_171
.LbtBB4_135:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x21, x11
	b.hs	.LbtBB4_170
// %bb.136:                             //   in Loop: Header=BB4_4 Depth=1
	mov	x21, xzr
	mov	x1, xzr
.LbtBB4_137:                              //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x19, #-1]
	and	x22, x8, #0x7f
	lsl	x22, x22, x21
	orr	x1, x22, x1
	tbz	w8, #7, .LbtBB4_161
// %bb.138:                             //   in Loop: Header=BB4_137 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.139:                             //   in Loop: Header=BB4_137 Depth=2
	cmp	x21, #56
	add	x21, x21, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_137
	b	.LbtBB4_171
.LbtBB4_140:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w8, #64
	lsl	x8, x2, x21
	ccmp	x21, x18, #2, hs
	csel	x8, xzr, x8, hi
	orr	x8, x20, x8
	b	.LbtBB4_165
.LbtBB4_141:                              //   in Loop: Header=BB4_4 Depth=1
	str	x20, [x0, #8]
	b	.LbtBB4_3
.LbtBB4_142:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x21, x11
	b.hs	.LbtBB4_170
// %bb.143:                             //   in Loop: Header=BB4_4 Depth=1
	mov	x1, xzr
.LbtBB4_144:                              //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldursb	w8, [x19, #-1]
	tbz	w8, #31, .LbtBB4_147
// %bb.145:                             //   in Loop: Header=BB4_144 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.146:                             //   in Loop: Header=BB4_144 Depth=2
	cmp	x1, #56
	add	x1, x1, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_144
	b	.LbtBB4_171
.LbtBB4_147:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x20, #63
	b.hi	.LbtBB4_170
// %bb.148:                             //   in Loop: Header=BB4_4 Depth=1
	strb	wzr, [x12, x20]
	str	xzr, [x13, x20, lsl #3]
	b	.LbtBB4_3
.LbtBB4_149:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x21, x11
	b.hs	.LbtBB4_170
// %bb.150:                             //   in Loop: Header=BB4_4 Depth=1
	mov	x1, xzr
	mov	x21, xzr
.LbtBB4_151:                              //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x19, #-1]
	and	x22, x8, #0x7f
	lsl	x22, x22, x21
	orr	x1, x22, x1
	tbz	w8, #7, .LbtBB4_163
// %bb.152:                             //   in Loop: Header=BB4_151 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.153:                             //   in Loop: Header=BB4_151 Depth=2
	cmp	x21, #56
	add	x21, x21, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_151
	b	.LbtBB4_171
.LbtBB4_154:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x22, x11
	b.hs	.LbtBB4_170
// %bb.155:                             //   in Loop: Header=BB4_4 Depth=1
	mov	x1, xzr
	mov	x20, xzr
.LbtBB4_156:                              //   Parent Loop BB4_4 Depth=1
                                        // =>  This Inner Loop Header: Depth=2
	ldurb	w8, [x19, #-1]
	and	x22, x8, #0x7f
	lsl	x22, x22, x20
	orr	x1, x22, x1
	tbz	w8, #7, .LbtBB4_167
// %bb.157:                             //   in Loop: Header=BB4_156 Depth=2
	cmp	x19, x11
	mov	w8, wzr
	b.hs	.LbtBB4_171
// %bb.158:                             //   in Loop: Header=BB4_156 Depth=2
	cmp	x20, #56
	add	x20, x20, #7
	add	x19, x19, #1
	b.ls	.LbtBB4_156
	b	.LbtBB4_171
.LbtBB4_159:                              //   in Loop: Header=BB4_4 Depth=1
	mov	x19, x1
.LbtBB4_160:                              //   in Loop: Header=BB4_4 Depth=1
	strb	wzr, [x12, x21]
	str	xzr, [x13, x21, lsl #3]
	b	.LbtBB4_3
.LbtBB4_161:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x20, #63
	b.hi	.LbtBB4_170
// %bb.162:                             //   in Loop: Header=BB4_4 Depth=1
	str	w20, [x0]
	str	x1, [x0, #8]
	b	.LbtBB4_3
.LbtBB4_163:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	x20, #63
	b.hi	.LbtBB4_170
// %bb.164:                             //   in Loop: Header=BB4_4 Depth=1
	cmp	w8, #64
	lsl	x8, x2, x21
	str	w20, [x0]
	ccmp	x21, x18, #2, hs
	csel	x8, xzr, x8, hi
	orr	x8, x1, x8
.LbtBB4_165:                              //   in Loop: Header=BB4_4 Depth=1
	neg	x8, x8, lsl #3
	str	x8, [x0, #8]
	b	.LbtBB4_3
.LbtBB4_166:                              //   in Loop: Header=BB4_4 Depth=1
	strb	w9, [x12, x21]
	str	x1, [x13, x21, lsl #3]
	b	.LbtBB4_3
.LbtBB4_167:                              //   in Loop: Header=BB4_4 Depth=1
	cmp	w8, #64
	lsl	x8, x2, x20
	strb	w9, [x12, x21]
	ccmp	x20, x18, #2, hs
	csel	x8, xzr, x8, hi
	orr	x8, x1, x8
	str	x8, [x13, x21, lsl #3]
	b	.LbtBB4_3
.LbtBB4_168:
	mov	w0, #1                          // =0x1
	ret
.LbtBB4_169:
	mov	w8, #1                          // =0x1
	b	.LbtBB4_171
.LbtBB4_170:
	mov	w8, wzr
.LbtBB4_171:
	ldp	x20, x19, [sp, #240]            // 16-byte Folded Reload
	ldr	x23, [sp, #208]                 // 8-byte Reload
	ldp	x22, x21, [sp, #224]            // 16-byte Folded Reload
	ldp	d9, d8, [sp, #192]              // 16-byte Folded Reload
	ldp	d11, d10, [sp, #176]            // 16-byte Folded Reload
	ldp	d13, d12, [sp, #160]            // 16-byte Folded Reload
	ldp	d15, d14, [sp, #144]            // 16-byte Folded Reload
	add	sp, sp, #256
	mov	w0, w8
	ret
.Lfunc_end4:
	.size	__lang_btimpl_cfi_run, .Lfunc_end4-__lang_btimpl_cfi_run
                                        // -- End function
	.type	.L.str,@object                  // @.str
	.section	.rodata.str1.1,"aMS",@progbits,1
.L.str:
	.asciz	"?"
	.size	.L.str, 2

	.type	.L.str.1,@object                // @.str.1
.L.str.1:
	.asciz	"  at "
	.size	.L.str.1, 6

	.type	.L.str.2,@object                // @.str.2
.L.str.2:
	.asciz	" ("
	.size	.L.str.2, 3

	.type	.L.str.3,@object                // @.str.3
.L.str.3:
	.asciz	":"
	.size	.L.str.3, 2

	.type	.L.str.4,@object                // @.str.4
.L.str.4:
	.asciz	")\n"
	.size	.L.str.4, 3

	.type	.L.str.5,@object                // @.str.5
.L.str.5:
	.asciz	"0"
	.size	.L.str.5, 2

	.type	.L.str.6,@object                // @.str.6
.L.str.6:
	.asciz	"  at 0x"
	.size	.L.str.6, 8

	.type	.L.str.7,@object                // @.str.7
.L.str.7:
	.asciz	"\n"
	.size	.L.str.7, 2

	.type	__lang_btimpl_hex64.hex,@object            // @__lang_btimpl_hex64.hex
__lang_btimpl_hex64.hex:
	.asciz	"0123456789abcdef"
	.size	__lang_btimpl_hex64.hex, 17

