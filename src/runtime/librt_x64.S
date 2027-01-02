# librt_x64.S — Lang freestanding runtime ABI v6 for x86-64 Linux.
#
# GNU as (AT&T syntax), no libc, no CRT, no C compiler path.  All OS access
# is via raw Linux x86-64 syscalls.  ABI contract and struct layouts are
# defined in src/runtime/librt.h and docs/librt-abi.md.
#
# Assemble:  as --64 --fatal-warnings -o librt.o src/runtime/librt_x64.S
# Link:      ld --build-id=none -o prog prog.o librt.o

.equ LANG_RT_ABI_VERSION, 6
.equ LANG_RT_ENOSYS, 38
.equ LANG_RT_MAX_FRAMES, 256
.equ LANG_RT_TRAP_EXIT_CODE, 101
.equ LANG_RT_FATAL_EXIT_CODE, 1

.equ SYS_WRITE, 1
.equ SYS_MMAP, 9
.equ SYS_MPROTECT, 10
.equ SYS_MUNMAP, 11
.equ SYS_SCHED_YIELD, 24
.equ SYS_NANOSLEEP, 35
.equ SYS_CLONE, 56
.equ SYS_EXIT, 60
.equ SYS_ARCH_PRCTL, 158
.equ SYS_CLOCK_GETTIME, 228
.equ SYS_CLOCK_NANOSLEEP, 230
.equ SYS_GETTID, 186
.equ SYS_FUTEX, 202
.equ SYS_EXIT_GROUP, 231
.equ SYS_RT_SIGACTION, 13
.equ SYS_TGKILL, 234
.equ SYS_GETPID, 39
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
.equ HEAP_CAP_MASK, -16
/* Sharded allocator arenas (16 cache-line-aligned arenas).  Each block
 * header stores capacity (bits 4..63, multiple of 16) | arena_id (bits 0..3)
 * at payload-16 so cross-thread frees, realloc, str_free, and thread-exit
 * magazine flushes route directly to the owning arena's lock. */
.equ HEAP_ARENA_COUNT, 16
.equ HEAP_ARENA_MASK, 15
.equ HEAP_ARENA_LOCK, 0
.equ HEAP_ARENA_CUR, 8
.equ HEAP_ARENA_END, 16
.equ HEAP_ARENA_FREE_HEAD, 24
.equ HEAP_ARENA_FREE_SMALL, 32
.equ HEAP_ARENA_STRIDE, 2112 /* 32 + 256*8 = 2080, padded to 64B multiple */
/* Per-thread exact-size magazines (blocks <= HEAP_CACHE_MAX, 16-byte
 * classes) keep hot alloc/free off the global heap spinlock.  Blocks stay
 * in their chunk (with HEAP_FLAG_CACHED) so str_free validation and chunk
 * coalescing on thread exit remain correct. */
.equ HEAP_CACHE_MAX, 512
.equ HEAP_CACHE_CLASSES, 32
.equ HEAP_CACHE_MAX_PER, 16
/* Heap chunk registry + reclamation statistics (ABI v6).  Up to
 * HEAP_CHUNK_RECORDS chunk ranges are recorded for safe lang_rt_str_free
 * ownership validation; stats are always accurate. */
.equ HEAP_CHUNK_RECORDS, 4096
.equ HEAP_STATS_BYTES, 80
/* Freed blocks of at least HEAP_TRIM_MIN bytes return their interior pages
 * (HEAP_TRIM_ALIGN granules, never a block header) to the kernel. */
.equ HEAP_TRIM_MIN, 131072
.equ HEAP_TRIM_ALIGN, 65536
.equ SYS_MADVISE, 28
.equ MADV_DONTNEED, 4

/* Linux errno values returned as negative int64 status codes. */
.equ ERR_EPERM, 1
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
.equ WAIT_DEADLINE_INFINITE, 0x7fffffffffffffff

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

.equ ARCH_SET_FS, 0x1002
.equ ARCH_SET_GS, 0x1001

/* All handle-backed objects begin with a 64-bit atomic reference count. */
.equ OBJ_REF, 0

/* Thread/task control block layout (one zero-filled 4 KiB mmap page).
 * TCB_SELF is at %gs:8; %fs:0 is the object reference count. */
.equ TCB_REF, 0
.equ TCB_SELF, 8            /* self pointer, read via %gs:8 */
.equ TCB_ENTRY, 16
.equ TCB_ARG, 24
.equ TCB_STACK_BASE, 32     /* usable stack base (above guard page) */
.equ TCB_STACK_SIZE, 40     /* usable stack size */
.equ TCB_STACK_MAP, 48      /* full stack mapping base (incl. guard page) */
.equ TCB_STACK_MAP_SIZE, 56 /* full stack mapping size (incl. guard page) */
.equ TCB_STATE, 64          /* u32: 0 running, 1 entry returned */
.equ TCB_CANCEL, 68         /* u32: non-zero once cancellation requested */
.equ TCB_TID, 72            /* u32: child_tid; kernel clears on exit */
.equ TCB_EXIT_CANCEL, 76    /* u32: cancel flag observed when entry returned */
.equ TCB_IS_TASK, 80        /* u32 */
.equ TCB_IS_WORKER, 84      /* u32: 1 for scheduler worker OS threads */
.equ TCB_FRAME_COUNT, 88    /* u64 */
.equ TCB_TASK_CUR, 96       /* u64: current task TCB while a worker runs it */
.equ TCB_NEXT, 104          /* u64: task run-queue link / TCB pool link */
.equ TCB_DEADLINE, 112      /* u64: delayed-task deadline (monotonic ns) */
.equ TCB_DELAY_NEXT, 120    /* u64: delayed-task list link */
.equ TCB_JOIN_WAITERS, 128  /* u32 atomic waiter count for task join */
.equ TCB_BLOCKED, 132       /* u32: worker TCB currently blocked in a wait */
.equ TCB_WAIT_ADDR, 136     /* u64: futex address currently parked on */
.equ TCB_JOIN_TARGET, 144   /* u64: TCB joined without a timeout (graph lock) */
.equ TCB_WAIT_OBJ, 152      /* u64: object waited on without timeout (graph lock) */
.equ TCB_WAIT_KIND, 160     /* u32: WFG_* kind of TCB_WAIT_OBJ (graph lock) */
.equ TCB_HELD, 164          /* u32: locks recorded as owned; owner-only access */
.equ TCB_WAIT_AUX, 168      /* u64: per-edge auxiliary holder pointer
                             * (condvar associated mutex object, graph lock) */
.equ TCB_WAIT_NEXT, 176     /* u64: next TCB in cond/chan waiter list (graph lock) */
.equ TCB_WAIT_PREV, 184     /* u64: prev TCB in cond/chan waiter list (graph lock) */
.equ TCB_TASK_STRUCT_BYTES, 192
.equ TCB_FRAMES, 192        /* 256 * 8 pointer entries (thread/worker TCB);
                             * must not overlap the wait fields above */
.equ TCB_ALLOC_HEAD, 2240   /* per-OS-thread allocator magazine heads:
                             * HEAP_CACHE_CLASSES * 8 bytes (payload ptr) */
.equ TCB_ALLOC_NEXT, 2496   /* per-OS-thread magazine counts:
                             * HEAP_CACHE_CLASSES bytes */
.equ TCB_ARENA_ID, 2528     /* u32: 0 = unassigned, 1..16 = home arena_id + 1 */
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

/* Timer object layout (allocated with lang_rt_alloc). */
.equ TIMER_REF, 0           /* u64 atomic reference count (OBJ_REF) */
.equ TIMER_STATE, 8         /* u32: 0 idle, 1 armed, 2 running, 3 destroyed */
.equ TIMER_NEXT, 16         /* u64 armed-list link */
.equ TIMER_DEADLINE, 24     /* u64 absolute monotonic deadline */
.equ TIMER_CB, 32           /* u64 callback */
.equ TIMER_ARG, 40          /* u64 callback arg */
.equ TIMER_DTOR, 48         /* u64 optional owned-arg destructor */
.equ TIMER_STRUCT_BYTES, 56
.equ TIMER_IDLE, 0
.equ TIMER_ARMED, 1
.equ TIMER_RUNNING, 2
.equ TIMER_DESTROYED, 3

/* Handle tables: each subsystem has a 32-byte descriptor whose entry array
 * grows dynamically 65536 -> 1048576 slots.  Base 4096 slots use the ABI v4
 * (generation << 12) | slot encoding; slots 4096..65535 store slot[15:12] in
 * bits 43..46; slots 65536..1048575 store slot[19:16] in bits 47..50. */
.equ INIT_HANDLES, 65536
.equ MAX_HANDLES, 1048576
.equ HANDLE_ENTRY_BYTES, 16
.equ HANDLE_DESC_BYTES, 32
.equ HANDLE_DESC_ENTRIES, 0
.equ HANDLE_DESC_CAP, 8
.equ HANDLE_DESC_LOCK, 16
.equ HANDLE_DESC_HINT, 24
.equ HANDLE_SLOT_BITS, 12       /* base low slot bits (v4 compatible) */
.equ HANDLE_BASE_SLOTS, (1 << HANDLE_SLOT_BITS)
.equ HANDLE_SLOT_MASK, (HANDLE_BASE_SLOTS - 1)
.equ HANDLE_EXT_SHIFT, 43       /* slot[15:12] above 31-bit gen */
.equ HANDLE_EXT2_SHIFT, 47      /* slot[19:16] above ext1 */
.equ HANDLE_EXT_MASK, 15
.equ HANDLE_GEN_MASK, 0x7fffffff

/* Bounded channel layout (allocated with lang_rt_alloc).  The ring is a
 * lock-free Vyukov bounded MPMC queue: each 32-byte slot has {ptr,len,seq}.
 * HEAD/TAIL are monotonic claim counters; CHAN_ACTIVE counts in-flight
 * senders so close can wait for a linearization point; CHAN_EPOCH is the
 * futex word bumped on every publish/consume/close. */
.equ CHAN_REF, 0            /* u64 atomic reference count (OBJ_REF) */
.equ CHAN_STATE, 12         /* u32 atomic: 0 open, 1 closed */
.equ CHAN_EPOCH, 16         /* u32 futex word bumped on state/data change */
.equ CHAN_ACTIVE, 20        /* u32 in-flight sender claim count */
.equ CHAN_COUNT, 24         /* u64 reserved (always 0) */
.equ CHAN_HEAD, 32          /* u64 monotonic enqueue position */
.equ CHAN_TAIL, 40          /* u64 monotonic dequeue position */
.equ CHAN_CAP, 48           /* u64 capacity (messages) */
.equ CHAN_SLOTS, 56         /* pointer to ring of {ptr,len,seq} slots */
.equ CHAN_ELEM_SIZE, 64     /* u64 fixed element size, 0 = untyped */
.equ CHAN_WAITERS, 72       /* u32 atomic parked waiters on CHAN_EPOCH */
.equ CHAN_RING_CAP, 80      /* u64 internal ring capacity (max(cap,1)) */
.equ CHAN_RECV_WAITERS, 88  /* u32 parked receivers (rendezvous try_send) */
.equ CHAN_SEND_WAIT_TCB, 96 /* u64 parked sender TCB (graph lock) */
.equ CHAN_RECV_WAIT_TCB, 104 /* u64 parked receiver TCB (graph lock) */
.equ CHAN_STRUCT_BYTES, 112
.equ CHAN_SLOT_BYTES, 32
.equ CHAN_SLOT_PTR, 0
.equ CHAN_SLOT_LEN, 8
.equ CHAN_SLOT_SEQ, 16
.equ CHAN_SLOT_INLINE, 24  /* <=8-byte payloads stored inline (ptr = 0) */

/* Mutex layout (allocated with lang_rt_alloc).  Protected by MUTEX_LOCK
 * for fair FIFO turnstile handoff, owner-checked unlock, recursion detection,
 * and owner-death poisoning (-EOWNERDEAD). */
.equ MUTEX_REF, 0           /* u64 atomic reference count (OBJ_REF) */
.equ MUTEX_LOCK, 8          /* u32 internal spinlock */
.equ MUTEX_STATE, 12        /* u32: 0 unlocked, 1 locked, 0x80000000 destroyed */
.equ MUTEX_OWNER, 16        /* u32: tid of the owning thread (0 = none) */
.equ MUTEX_POISON, 20       /* u32: 1 if owner exited while holding lock */
.equ MUTEX_OWNER_TCB, 24    /* u64: owning thread TCB (0 = none); wait graph */
.equ MUTEX_WAIT_HEAD, 32    /* u64: head of FIFO MutexWaiter queue */
.equ MUTEX_WAIT_TAIL, 40    /* u64: tail of FIFO MutexWaiter queue */
.equ MUTEX_WAITERS, 48      /* u32: queued FIFO waiter count */
.equ MUTEX_PAYLOAD_SIZE, 52 /* u32: embedded payload byte size (0 = none) */
.equ MUTEX_PAYLOAD_OFF, 64  /* embedded payload bytes begin here */
.equ MUTEX_STRUCT_BYTES, 64
.equ MUTEX_DESTROYED, 0x80000000
.equ LOCK_PAYLOAD_MAX, 256  /* max embedded lock payload bytes */

/* Stack-allocated FIFO turnstile waiter node (32 bytes, 16-byte aligned). */
.equ MW_NEXT, 0             /* u64: next waiter node */
.equ MW_PREV, 8             /* u64: prev waiter node */
.equ MW_TCB, 16             /* u64: waiter .Lcancel_tcb */
.equ MW_TID, 24             /* u32: waiter kernel tid */
.equ MW_STATE, 28           /* u32 futex: 0 waiting, 1 handed off, 2 poisoned */
.equ MW_BYTES, 32

/* RwLock layout (allocated with lang_rt_alloc; spinlock + futex epoch). */
.equ RW_REF, 0              /* u64 atomic reference count (OBJ_REF) */
.equ RW_LOCK, 8             /* u32 spinlock protecting the fields below */
.equ RW_STATE, 12           /* u32: 0 alive, 1 destroyed */
.equ RW_READERS, 16         /* u32 active readers */
.equ RW_WRITER, 20          /* u32 active writer (0/1) */
.equ RW_WAITERS, 24         /* u32 waiting writers (publish fairness) */
.equ RW_EPOCH, 28           /* u32 futex word bumped on unlock/state change */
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
.equ WFG_KIND_MASK, 0xff
.equ WFG_FLAG_TIMED, 0x100
.equ WFG_MAX_HOPS, 4096

/* Condvar layout (allocated with lang_rt_alloc). */
.equ COND_REF, 0            /* u64 atomic reference count (OBJ_REF) */
.equ COND_LOCK, 8           /* u32 spinlock protecting the fields below */
.equ COND_STATE, 12         /* u32: 0 alive, 1 destroyed */
.equ COND_SEQ, 16           /* u32 sequence/futex word bumped on signal */
.equ COND_WAITERS, 20       /* u32 current waiter count */
.equ COND_WAITER_TCB, 24    /* u64 one parked waiter TCB (graph lock) */
.equ COND_STRUCT_BYTES, 32
.equ COND_DESTROYED, 1

/* Once layout (allocated with lang_rt_alloc). */
.equ ONCE_REF, 0            /* u64 atomic reference count (OBJ_REF) */
.equ ONCE_STATE, 8          /* u32 atomic/futex word: 0 pending, 1 running,
                             * 2 done, 0x80000000 destroyed */
.equ ONCE_RUNNER, 16        /* u64 TCB running init (0 = none) */
.equ ONCE_STRUCT_BYTES, 32
.equ ONCE_DESTROYED, 0x80000000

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
.align 4
lang_rt_chunk_reg_lock:
    .zero 4
lang_rt_heap_next_arena:
    .zero 4
lang_rt_tls_ready:
    .zero 4
lang_rt_cancel_sig_lock:
    .zero 4
lang_rt_cancel_sig_installed:
    .zero 4
.align 8
lang_rt_cancel_sig_old:
    .zero 32
.align 64
lang_rt_heap_arenas:
    .zero (HEAP_ARENA_COUNT * HEAP_ARENA_STRIDE)
.align 8
/* Heap reclamation stats (atomic) + chunk range registry (under chunk_reg_lock). */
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
lang_rt_heap_chunks_arena:
    .zero HEAP_CHUNK_RECORDS
.align 16
lang_rt_main_tcb:
    .zero 4096
.align 8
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
.align 4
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
.align 8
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
.align 8
lang_rt_sched_worker_tcbs:
    .zero 512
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
.align 64
lang_rt_sched_lq_lock:
    .zero (TASK_MAX_WORKERS * 64)

/* --------------------------------------------------------------------- */
/* Code                                                                  */
/* --------------------------------------------------------------------- */

.section .text

/* ===================================================================== */
/* ABI identity and process control                                      */
/* ===================================================================== */

.globl lang_rt_abi_version
.type lang_rt_abi_version, @function
lang_rt_abi_version:
    movl $LANG_RT_ABI_VERSION, %eax
    ret
.size lang_rt_abi_version, .-lang_rt_abi_version

.globl lang_rt_exit
.type lang_rt_exit, @function
lang_rt_exit:
    pushq %rbx
    movl %edi, %ebx
    call .Lrestore_cancel_signal
    movl %ebx, %edi
    popq %rbx
    movl $SYS_EXIT_GROUP, %eax
    syscall
    ud2
.size lang_rt_exit, .-lang_rt_exit

/* ===================================================================== */
/* Raw output                                                            */
/* ===================================================================== */

/* int64_t lang_rt_write(int fd, const void *buf, uint64_t len) */
.globl lang_rt_write
.type lang_rt_write, @function
lang_rt_write:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    movl %edi, %r12d          /* fd */
    movq %rsi, %r13           /* buf cursor */
    movq %rdx, %r14           /* remaining */
    xorq %rbx, %rbx           /* total written */
.Lwrite_loop:
    testq %r14, %r14
    jz .Lwrite_done
    movl $SYS_WRITE, %eax
    movl %r12d, %edi
    movq %r13, %rsi
    movq %r14, %rdx
    syscall
    testq %rax, %rax
    js .Lwrite_error
    jz .Lwrite_done
    addq %rax, %rbx
    addq %rax, %r13
    subq %rax, %r14
    jmp .Lwrite_loop
.Lwrite_error:
    cmpq $-4, %rax            /* -EINTR: retry */
    je .Lwrite_loop
    testq %rbx, %rbx
    jnz .Lwrite_done          /* report partial byte count */
    jmp .Lwrite_ret           /* return negative errno */
.Lwrite_done:
    movq %rbx, %rax
.Lwrite_ret:
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_write, .-lang_rt_write

/* Internal: write NUL-terminated string at rsi to fd edi. */
.Lwrite_cstr:
    testq %rsi, %rsi
    jz .Lwrite_cstr_ret
    movq %rsi, %rdx
.Lwrite_cstr_len:
    cmpb $0, (%rdx)
    je .Lwrite_cstr_have
    incq %rdx
    jmp .Lwrite_cstr_len
.Lwrite_cstr_have:
    subq %rsi, %rdx
    jmp lang_rt_write
.Lwrite_cstr_ret:
    ret

/* void lang_rt_print_str(LangStr s) */
.globl lang_rt_print_str
.type lang_rt_print_str, @function
lang_rt_print_str:
    movq %rsi, %rdx           /* len */
    movq %rdi, %rsi           /* data */
    movl $1, %edi
    jmp lang_rt_write
.size lang_rt_print_str, .-lang_rt_print_str

/* void lang_rt_eprint_str(LangStr s) */
.globl lang_rt_eprint_str
.type lang_rt_eprint_str, @function
lang_rt_eprint_str:
    movq %rsi, %rdx
    movq %rdi, %rsi
    movl $2, %edi
    jmp lang_rt_write
.size lang_rt_eprint_str, .-lang_rt_eprint_str

/* void lang_rt_print_nl(void) */
.globl lang_rt_print_nl
.type lang_rt_print_nl, @function
lang_rt_print_nl:
    leaq .Lnewline(%rip), %rsi
    movl $1, %edx
    movl $1, %edi
    jmp lang_rt_write
.size lang_rt_print_nl, .-lang_rt_print_nl

/* void lang_rt_eprint_nl(void) */
.globl lang_rt_eprint_nl
.type lang_rt_eprint_nl, @function
lang_rt_eprint_nl:
    leaq .Lnewline(%rip), %rsi
    movl $1, %edx
    movl $2, %edi
    jmp lang_rt_write
.size lang_rt_eprint_nl, .-lang_rt_eprint_nl

/* Internal: write unsigned value rsi in decimal to fd edi. */
.Lwrite_u64_fd:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $32, %rsp
    movl %edi, %r12d
    movq %rsi, %rax
    leaq 32(%rsp), %r13
    movq %r13, %rbx
    movq $10, %rcx
.Lu64_digit:
    xorl %edx, %edx
    divq %rcx
    addb $48, %dl
    decq %rbx
    movb %dl, (%rbx)
    testq %rax, %rax
    jnz .Lu64_digit
    movl %r12d, %edi
    movq %rbx, %rsi
    movq %r13, %rdx
    subq %rbx, %rdx
    call lang_rt_write
    addq $32, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Internal: write 16-digit lowercase hex value rsi to fd edi. */
.Lwrite_hex64_fd:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $16, %rsp
    movl %edi, %r12d
    movq %rsi, %rax
    leaq 16(%rsp), %rbx
    movl $16, %ecx
.Lhex64_loop:
    movl %eax, %edx
    andl $15, %edx
    cmpl $10, %edx
    jb .Lhex64_digit
    addl $87, %edx            /* 'a' - 10 */
    jmp .Lhex64_store
.Lhex64_digit:
    addl $48, %edx            /* '0' */
.Lhex64_store:
    decq %rbx
    movb %dl, (%rbx)
    shrq $4, %rax
    decl %ecx
    jnz .Lhex64_loop
    movl %r12d, %edi
    movq %rbx, %rsi
    movl $16, %edx
    call lang_rt_write
    addq $16, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Internal: write signed value rsi in decimal to fd edi. */
.Lwrite_i64_fd:
    testq %rsi, %rsi
    jns .Lwrite_u64_fd
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    movl %edi, %r12d
    movq %rsi, %rbx
    movl %r12d, %edi
    leaq .Lminus(%rip), %rsi
    movl $1, %edx
    call lang_rt_write
    negq %rbx
    movl %r12d, %edi
    movq %rbx, %rsi
    call .Lwrite_u64_fd
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret

.globl lang_rt_print_u64
.type lang_rt_print_u64, @function
lang_rt_print_u64:
    movq %rdi, %rsi
    movl $1, %edi
    jmp .Lwrite_u64_fd
.size lang_rt_print_u64, .-lang_rt_print_u64

.globl lang_rt_print_i64
.type lang_rt_print_i64, @function
lang_rt_print_i64:
    movq %rdi, %rsi
    movl $1, %edi
    jmp .Lwrite_i64_fd
.size lang_rt_print_i64, .-lang_rt_print_i64

.globl lang_rt_print_u32
.type lang_rt_print_u32, @function
lang_rt_print_u32:
    movl %edi, %esi           /* zero-extends to rsi */
    movl $1, %edi
    jmp .Lwrite_u64_fd
.size lang_rt_print_u32, .-lang_rt_print_u32

.globl lang_rt_print_i32
.type lang_rt_print_i32, @function
lang_rt_print_i32:
    movslq %edi, %rsi
    movl $1, %edi
    jmp .Lwrite_i64_fd
.size lang_rt_print_i32, .-lang_rt_print_i32

.globl lang_rt_print_bool
.type lang_rt_print_bool, @function
lang_rt_print_bool:
    testb %dil, %dil
    jz .Lbool_false
    leaq .Ltrue_str(%rip), %rsi
    movl $4, %edx
    movl $1, %edi
    jmp lang_rt_write
.Lbool_false:
    leaq .Lfalse_str(%rip), %rsi
    movl $5, %edx
    movl $1, %edi
    jmp lang_rt_write
.size lang_rt_print_bool, .-lang_rt_print_bool

/* ===================================================================== */
/* Traps, fatal errors, assertions                                       */
/* ===================================================================== */

/* void lang_rt_trap(const char *code, const char *msg) */
.globl lang_rt_trap
.type lang_rt_trap, @function
lang_rt_trap:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12           /* code */
    movq %rsi, %r13           /* msg */
    movl $2, %edi
    leaq .Lerr_prefix(%rip), %rsi
    call .Lwrite_cstr
    movl $2, %edi
    movq %r12, %rsi
    call .Lwrite_cstr
    movl $2, %edi
    leaq .Lerr_mid(%rip), %rsi
    call .Lwrite_cstr
    movl $2, %edi
    movq %r13, %rsi
    call .Lwrite_cstr
    movl $2, %edi
    leaq .Lnewline(%rip), %rsi
    movl $1, %edx
    call lang_rt_write
    call .Lensure_tls
    movq %gs:8, %rax
    cmpq $0, TCB_FRAME_COUNT(%rax)
    je .Ltrap_exit
    movl $2, %edi
    call lang_rt_backtrace_print
.Ltrap_exit:
    movl $LANG_RT_TRAP_EXIT_CODE, %edi
    call lang_rt_exit
    ud2
.size lang_rt_trap, .-lang_rt_trap

/* void lang_rt_fatal(const char *msg) */
.globl lang_rt_fatal
.type lang_rt_fatal, @function
lang_rt_fatal:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    movq %rdi, %r12
    movl $2, %edi
    leaq .Lfatal_prefix(%rip), %rsi
    call .Lwrite_cstr
    movl $2, %edi
    movq %r12, %rsi
    call .Lwrite_cstr
    movl $2, %edi
    leaq .Lnewline(%rip), %rsi
    movl $1, %edx
    call lang_rt_write
    call .Lensure_tls
    movq %gs:8, %rax
    cmpq $0, TCB_FRAME_COUNT(%rax)
    je .Lfatal_exit
    movl $2, %edi
    call lang_rt_backtrace_print
.Lfatal_exit:
    movl $LANG_RT_FATAL_EXIT_CODE, %edi
    call lang_rt_exit
    ud2
.size lang_rt_fatal, .-lang_rt_fatal

/* void lang_rt_assert(bool v) */
.globl lang_rt_assert
.type lang_rt_assert, @function
lang_rt_assert:
    testb %dil, %dil
    jz .Lassert_fail
    ret
.Lassert_fail:
    leaq .Lmsg_assert(%rip), %rdi
    jmp lang_rt_fatal
.size lang_rt_assert, .-lang_rt_assert

.globl lang_rt_trap_bounds
.type lang_rt_trap_bounds, @function
lang_rt_trap_bounds:
    leaq .Lcode_r0001(%rip), %rdi
    leaq .Lmsg_bounds(%rip), %rsi
    jmp lang_rt_trap
.size lang_rt_trap_bounds, .-lang_rt_trap_bounds

.globl lang_rt_trap_overflow
.type lang_rt_trap_overflow, @function
lang_rt_trap_overflow:
    leaq .Lcode_r0002(%rip), %rdi
    leaq .Lmsg_overflow(%rip), %rsi
    jmp lang_rt_trap
.size lang_rt_trap_overflow, .-lang_rt_trap_overflow

.globl lang_rt_trap_divzero
.type lang_rt_trap_divzero, @function
lang_rt_trap_divzero:
    leaq .Lcode_r0003(%rip), %rdi
    leaq .Lmsg_divzero(%rip), %rsi
    jmp lang_rt_trap
.size lang_rt_trap_divzero, .-lang_rt_trap_divzero

/* ===================================================================== */
/* Bounds and checked arithmetic helpers                                 */
/* ===================================================================== */

/* void lang_rt_bounds(uint64_t index, uint64_t len) */
.globl lang_rt_bounds
.type lang_rt_bounds, @function
lang_rt_bounds:
    cmpq %rsi, %rdi
    jb .Lbounds_ok
    jmp lang_rt_trap_bounds
.Lbounds_ok:
    ret
.size lang_rt_bounds, .-lang_rt_bounds

.globl lang_rt_add_i32
.type lang_rt_add_i32, @function
lang_rt_add_i32:
    movl %edi, %eax
    addl %esi, %eax
    jo lang_rt_trap_overflow
    movslq %eax, %rax
    ret
.size lang_rt_add_i32, .-lang_rt_add_i32

.globl lang_rt_sub_i32
.type lang_rt_sub_i32, @function
lang_rt_sub_i32:
    movl %edi, %eax
    subl %esi, %eax
    jo lang_rt_trap_overflow
    movslq %eax, %rax
    ret
.size lang_rt_sub_i32, .-lang_rt_sub_i32

.globl lang_rt_mul_i32
.type lang_rt_mul_i32, @function
lang_rt_mul_i32:
    movl %edi, %eax
    imull %esi, %eax
    jo lang_rt_trap_overflow
    movslq %eax, %rax
    ret
.size lang_rt_mul_i32, .-lang_rt_mul_i32

.globl lang_rt_neg_i32
.type lang_rt_neg_i32, @function
lang_rt_neg_i32:
    movl %edi, %eax
    negl %eax
    jo lang_rt_trap_overflow
    movslq %eax, %rax
    ret
.size lang_rt_neg_i32, .-lang_rt_neg_i32

.globl lang_rt_add_i64
.type lang_rt_add_i64, @function
lang_rt_add_i64:
    movq %rdi, %rax
    addq %rsi, %rax
    jo lang_rt_trap_overflow
    ret
.size lang_rt_add_i64, .-lang_rt_add_i64

.globl lang_rt_sub_i64
.type lang_rt_sub_i64, @function
lang_rt_sub_i64:
    movq %rdi, %rax
    subq %rsi, %rax
    jo lang_rt_trap_overflow
    ret
.size lang_rt_sub_i64, .-lang_rt_sub_i64

.globl lang_rt_mul_i64
.type lang_rt_mul_i64, @function
lang_rt_mul_i64:
    movq %rdi, %rax
    imulq %rsi, %rax
    jo lang_rt_trap_overflow
    ret
.size lang_rt_mul_i64, .-lang_rt_mul_i64

.globl lang_rt_neg_i64
.type lang_rt_neg_i64, @function
lang_rt_neg_i64:
    movq %rdi, %rax
    negq %rax
    jo lang_rt_trap_overflow
    ret
.size lang_rt_neg_i64, .-lang_rt_neg_i64

.globl lang_rt_div_i32
.type lang_rt_div_i32, @function
lang_rt_div_i32:
    testl %esi, %esi
    jz lang_rt_trap_divzero
    cmpl $-2147483648, %edi
    jne .Ldiv_i32_do
    cmpl $-1, %esi
    je lang_rt_trap_overflow
.Ldiv_i32_do:
    movl %edi, %eax
    cltd
    idivl %esi
    movslq %eax, %rax
    ret
.size lang_rt_div_i32, .-lang_rt_div_i32

.globl lang_rt_mod_i32
.type lang_rt_mod_i32, @function
lang_rt_mod_i32:
    testl %esi, %esi
    jz lang_rt_trap_divzero
    cmpl $-2147483648, %edi
    jne .Lmod_i32_do
    cmpl $-1, %esi
    je lang_rt_trap_overflow
.Lmod_i32_do:
    movl %edi, %eax
    cltd
    idivl %esi
    movslq %edx, %rax
    ret
.size lang_rt_mod_i32, .-lang_rt_mod_i32

.globl lang_rt_div_i64
.type lang_rt_div_i64, @function
lang_rt_div_i64:
    testq %rsi, %rsi
    jz lang_rt_trap_divzero
    movabsq $0x8000000000000000, %rcx
    cmpq %rcx, %rdi
    jne .Ldiv_i64_do
    cmpq $-1, %rsi
    je lang_rt_trap_overflow
.Ldiv_i64_do:
    movq %rdi, %rax
    cqto
    idivq %rsi
    ret
.size lang_rt_div_i64, .-lang_rt_div_i64

.globl lang_rt_mod_i64
.type lang_rt_mod_i64, @function
lang_rt_mod_i64:
    testq %rsi, %rsi
    jz lang_rt_trap_divzero
    movabsq $0x8000000000000000, %rcx
    cmpq %rcx, %rdi
    jne .Lmod_i64_do
    cmpq $-1, %rsi
    je lang_rt_trap_overflow
.Lmod_i64_do:
    movq %rdi, %rax
    cqto
    idivq %rsi
    movq %rdx, %rax
    ret
.size lang_rt_mod_i64, .-lang_rt_mod_i64

.globl lang_rt_div_u32
.type lang_rt_div_u32, @function
lang_rt_div_u32:
    testl %esi, %esi
    jz lang_rt_trap_divzero
    movl %edi, %eax
    xorl %edx, %edx
    divl %esi
    ret
.size lang_rt_div_u32, .-lang_rt_div_u32

.globl lang_rt_mod_u32
.type lang_rt_mod_u32, @function
lang_rt_mod_u32:
    testl %esi, %esi
    jz lang_rt_trap_divzero
    movl %edi, %eax
    xorl %edx, %edx
    divl %esi
    movl %edx, %eax
    ret
.size lang_rt_mod_u32, .-lang_rt_mod_u32

.globl lang_rt_div_u64
.type lang_rt_div_u64, @function
lang_rt_div_u64:
    testq %rsi, %rsi
    jz lang_rt_trap_divzero
    movq %rdi, %rax
    xorq %rdx, %rdx
    divq %rsi
    ret
.size lang_rt_div_u64, .-lang_rt_div_u64

.globl lang_rt_mod_u64
.type lang_rt_mod_u64, @function
lang_rt_mod_u64:
    testq %rsi, %rsi
    jz lang_rt_trap_divzero
    movq %rdi, %rax
    xorq %rdx, %rdx
    divq %rsi
    movq %rdx, %rax
    ret
.size lang_rt_mod_u64, .-lang_rt_mod_u64

/* ===================================================================== */
/* Memory helpers                                                        */
/* ===================================================================== */

/* Small copies use exact-range overlapping 8/4/2/1-byte moves (no reads
 * or writes outside [0,len)); larger copies stream forward with rep movsb.
 * This preserves the previous forward-copy semantics and return value. */
.globl lang_rt_memcpy
.type lang_rt_memcpy, @function
lang_rt_memcpy:
    movq %rdi, %rax
    cmpq $16, %rdx
    ja .Lmemcpy_gt16
    cmpq $8, %rdx
    jb .Lmemcpy_lt8
    movq (%rsi), %rcx
    movq -8(%rsi,%rdx), %r8
    movq %rcx, (%rdi)
    movq %r8, -8(%rdi,%rdx)
    ret
.Lmemcpy_lt8:
    cmpq $4, %rdx
    jb .Lmemcpy_lt4
    movl (%rsi), %ecx
    movl -4(%rsi,%rdx), %r8d
    movl %ecx, (%rdi)
    movl %r8d, -4(%rdi,%rdx)
    ret
.Lmemcpy_lt4:
    testq %rdx, %rdx
    jz .Lmemcpy_ret
    movzbl (%rsi), %ecx
    movzbl -1(%rsi,%rdx), %r8d
    movb %cl, (%rdi)
    movb %r8b, -1(%rdi,%rdx)
    cmpq $3, %rdx
    jne .Lmemcpy_ret
    movzbl 1(%rsi), %ecx
    movb %cl, 1(%rdi)
.Lmemcpy_ret:
    ret
.Lmemcpy_gt16:
    cmpq $32, %rdx
    ja .Lmemcpy_big
    movq (%rsi), %rcx
    movq 8(%rsi), %r8
    movq -16(%rsi,%rdx), %r9
    movq -8(%rsi,%rdx), %r10
    movq %rcx, (%rdi)
    movq %r8, 8(%rdi)
    movq %r9, -16(%rdi,%rdx)
    movq %r10, -8(%rdi,%rdx)
    ret
.Lmemcpy_big:
    movq %rdx, %rcx
    cld
    rep movsb
    ret
.size lang_rt_memcpy, .-lang_rt_memcpy

.globl lang_rt_memset
.type lang_rt_memset, @function
lang_rt_memset:
    movq %rdi, %r10           /* return value */
    testq %rdx, %rdx
    jz .Lmemset_ret
    movzbl %sil, %r8d
    movabsq $0x0101010101010101, %r9
    imulq %r9, %r8            /* replicated byte */
    cmpq $16, %rdx
    ja .Lmemset_gt16
    cmpq $8, %rdx
    jb .Lmemset_lt8
    movq %r8, (%rdi)
    movq %r8, -8(%rdi,%rdx)
    movq %r10, %rax
    ret
.Lmemset_lt8:
    cmpq $4, %rdx
    jb .Lmemset_lt4
    movl %r8d, (%rdi)
    movl %r8d, -4(%rdi,%rdx)
    movq %r10, %rax
    ret
.Lmemset_lt4:
    movb %r8b, (%rdi)
    movb %r8b, -1(%rdi,%rdx)
    cmpq $3, %rdx
    jne .Lmemset_ret
    movb %r8b, 1(%rdi)
.Lmemset_ret:
    movq %r10, %rax
    ret
.Lmemset_gt16:
    cmpq $32, %rdx
    ja .Lmemset_big
    movq %r8, (%rdi)
    movq %r8, 8(%rdi)
    movq %r8, -16(%rdi,%rdx)
    movq %r8, -8(%rdi,%rdx)
    movq %r10, %rax
    ret
.Lmemset_big:
    movl %esi, %eax           /* stosb uses al */
    movq %rdx, %rcx
    cld
    rep stosb
    movq %r10, %rax
    ret
.size lang_rt_memset, .-lang_rt_memset

/* ===================================================================== */
/* Heap: mmap-backed deterministic bump + first-fit free list            */
/*                                                                       */
/* Block layout (16-byte header, 16-byte aligned payload):               */
/*   payload - 16 : capacity in bytes (multiple of 16)                   */
/*   payload - 8  : reserved (0)                                         */
/*   freed payload: next free-list pointer (offset 0)                    */
/* ===================================================================== */

/* Internal spinlock helpers.  rdi = pointer to u32 word; clobbers rax only.
 * Test-and-test-and-set: spin with pause on a plain load and only issue the
 * atomic xchg when the word is observed free, avoiding cache-line ping-pong
 * under contention. */
.Lspin_lock:
    movl $1, %eax
    xchgl %eax, (%rdi)
    testl %eax, %eax
    jz .Lspin_lock_done
.Lspin_lock_wait:
    pause
    cmpl $0, (%rdi)
    jne .Lspin_lock_wait
    movl $1, %eax
    xchgl %eax, (%rdi)
    testl %eax, %eax
    jnz .Lspin_lock_wait
.Lspin_lock_done:
    ret

.Lspin_unlock:
    movl $0, (%rdi)
    ret

/* Raw anonymous mmap: rdi = length; rax = address or negative errno. */
.Lmmap_zero:
    movq %rdi, %rsi
    xorl %edi, %edi
    movl $PROT_READ_WRITE, %edx
    movl $MAP_PRIVATE_ANON, %r10d
    movq $-1, %r8
    xorl %r9d, %r9d
    movl $SYS_MMAP, %eax
    syscall
    ret

/* Raw munmap: rdi = address, rsi = length. */
.Lmunmap:
    movl $SYS_MUNMAP, %eax
    syscall
    ret

/* --------------------------------------------------------------------- */
/* Handle-table and object reference-count helpers                       */
/*                                                                       */
/* Every handle table entry is {object ptr (offset 0), generation (8)}.  */
/* A handle encodes (generation << 12) | slot, so stale handles never     */
/* alias a later object in the same slot.  Each handle-backed object      */
/* starts with a 64-bit atomic reference count at offset 0.  A live table */
/* entry owns one reference; every lookup acquires a temporary reference  */
/* under the handle-table lock and drops it when the operation completes. */
/* Unlink removes the table entry and drops the table reference; the      */
/* object is freed by the last reference release (deferred free), never   */
/* while another thread can still be touching it.                         */
/* --------------------------------------------------------------------- */

/* Free callbacks for handle-backed object types: rdi = object. */
.Lfree_mutex_obj:
    jmp lang_rt_free

.Lfree_rwlock_obj:
    jmp lang_rt_free

.Lfree_cond_obj:
    jmp lang_rt_free

.Lfree_once_obj:
    jmp lang_rt_free

.Lfree_chan_obj:
    pushq %rbx
    movq %rdi, %rbx
    movq CHAN_SLOTS(%rbx), %rdi
    testq %rdi, %rdi
    jz .Lfco_struct
    call lang_rt_free
.Lfco_struct:
    movq %rbx, %rdi
    call lang_rt_free
    popq %rbx
    ret

.Lfree_tcb_obj:
    pushq %rbx
    movq %rdi, %rbx
    cmpl $0, TCB_IS_TASK(%rbx)
    je .Lfto_thread
    movq %rbx, %rdi
    call .Ltask_tcb_pool_release
    popq %rbx
    ret
.Lfto_thread:
    movq TCB_STACK_MAP(%rbx), %rdi
    testq %rdi, %rdi
    jz .Lfto_tcb
    movq TCB_STACK_MAP_SIZE(%rbx), %rsi
    call .Lmunmap
.Lfto_tcb:
    movq %rbx, %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    popq %rbx
    ret

/* Drop one reference: rdi = object, rsi = free callback. */
.Lobj_release:
    testq %rdi, %rdi
    jz .Lobj_release_ret
    lock subq $1, OBJ_REF(%rdi)
    jz .Lobj_release_free
.Lobj_release_ret:
    ret
.Lobj_release_free:
    jmp *%rsi

/* Insert object (rsi) into table descriptor (rdi), caller initialized
 * refcount = 1.  Allocates/grows the table under its own lock.  Returns
 * handle >= 0 or -1 on allocation/table-full failure. */
.Lhandle_insert:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12           /* descriptor */
    movq %rsi, %r13           /* object */
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_lock
    movq HANDLE_DESC_ENTRIES(%r12), %r14
    testq %r14, %r14
    jnz .Lhi_have_table
    movl $INIT_HANDLES, %r15d
    movq %r15, %rdi
    shlq $4, %rdi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Lhi_full
    movq %rax, HANDLE_DESC_ENTRIES(%r12)
    movq %r15, HANDLE_DESC_CAP(%r12)
    movq $0, HANDLE_DESC_HINT(%r12)
    movq %rax, %r14
.Lhi_have_table:
    movq HANDLE_DESC_CAP(%r12), %r15
    movq HANDLE_DESC_HINT(%r12), %rax
    xorl %ebx, %ebx           /* scanned slots */
.Lhi_loop:
    cmpq %r15, %rbx
    jae .Lhi_grow
    movq %rax, %rdx
    shlq $4, %rdx
    addq %r14, %rdx
    cmpq $0, (%rdx)
    je .Lhi_found
    incq %rax
    cmpq %r15, %rax
    jb .Lhi_next
    xorl %eax, %eax
.Lhi_next:
    incq %rbx
    jmp .Lhi_loop
.Lhi_found:
    leaq 1(%rax), %r8
    cmpq %r15, %r8
    jb .Lhi_hint_ok
    xorl %r8d, %r8d
.Lhi_hint_ok:
    movq %r8, HANDLE_DESC_HINT(%r12)
    movq 8(%rdx), %rcx        /* generation */
    movq %r13, (%rdx)
    movq %rcx, %rbx
    shlq $HANDLE_SLOT_BITS, %rbx
    movq %rax, %rdx
    andq $HANDLE_SLOT_MASK, %rdx
    orq %rdx, %rbx
    movq %rax, %rdx
    shrq $HANDLE_SLOT_BITS, %rdx
    andq $HANDLE_EXT_MASK, %rdx
    shlq $HANDLE_EXT_SHIFT, %rdx
    orq %rdx, %rbx
    movq %rax, %rdx
    shrq $16, %rdx
    andq $HANDLE_EXT_MASK, %rdx
    shlq $HANDLE_EXT2_SHIFT, %rdx
    orq %rdx, %rbx
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_unlock
    movq %rbx, %rax
    jmp .Lhi_done
.Lhi_grow:
    cmpq $MAX_HANDLES, %r15
    jae .Lhi_full
    leaq (%r15,%r15), %rbx    /* new capacity */
    movq %rbx, %rdi
    shlq $4, %rdi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Lhi_full
    movq %rax, %rdx           /* new entries */
    /* copy old entries (cap * 16) */
    movq %rdx, %rdi
    movq %r14, %rsi
    movq %r15, %rcx
    shlq $4, %rcx
    cld
    rep movsb
    /* munmap old table */
    movq %rdx, %r8            /* preserve new ptr */
    movq %r14, %rdi
    movq %r15, %rsi
    shlq $4, %rsi
    pushq %r8
    call .Lmunmap
    popq %r8
    movq %r8, %r14
    movq %rbx, %r15
    movq %r14, HANDLE_DESC_ENTRIES(%r12)
    movq %r15, HANDLE_DESC_CAP(%r12)
    movq $0, HANDLE_DESC_HINT(%r12)
    xorl %eax, %eax
    xorl %ebx, %ebx
    jmp .Lhi_loop
.Lhi_full:
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_unlock
    movq $-1, %rax
.Lhi_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Lookup handle (rdi) in descriptor (rsi), acquire a temporary reference.
 * Returns object pointer in rax or 0 if invalid/stale. */
.Lhandle_acquire:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx           /* handle */
    movq %rsi, %r12           /* descriptor */
    testq %rbx, %rbx
    js .Lha_invalid
    movq %rbx, %rax
    shrq $51, %rax            /* reject tag bits above slot/gen fields */
    jnz .Lha_invalid
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_lock
    movq HANDLE_DESC_ENTRIES(%r12), %r13
    testq %r13, %r13
    jz .Lha_unlock_invalid
    movq %rbx, %rax
    andq $HANDLE_SLOT_MASK, %rax
    movq %rbx, %rdx
    shrq $HANDLE_EXT_SHIFT, %rdx
    andq $HANDLE_EXT_MASK, %rdx
    shlq $HANDLE_SLOT_BITS, %rdx
    orq %rdx, %rax
    movq %rbx, %rdx
    shrq $HANDLE_EXT2_SHIFT, %rdx
    andq $HANDLE_EXT_MASK, %rdx
    shlq $16, %rdx
    orq %rdx, %rax
    cmpq HANDLE_DESC_CAP(%r12), %rax
    jae .Lha_unlock_invalid
    shlq $4, %rax
    leaq (%r13,%rax), %rcx
    movq (%rcx), %r13         /* object pointer */
    testq %r13, %r13
    jz .Lha_unlock_invalid
    movq %rbx, %rax
    shrq $HANDLE_SLOT_BITS, %rax /* requested generation */
    andq $HANDLE_GEN_MASK, %rax
    movq 8(%rcx), %rdx
    andq $HANDLE_GEN_MASK, %rdx
    cmpq %rax, %rdx
    jne .Lha_unlock_invalid
    lock incq OBJ_REF(%r13)
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_unlock
    movq %r13, %rax
    jmp .Lha_done
.Lha_unlock_invalid:
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_unlock
.Lha_invalid:
    xorl %eax, %eax
.Lha_done:
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Unlink object (rdx) from handle (rdi) in descriptor (rsi).
 * Returns 0 if this call removed the live entry, else -EINVAL. */
.Lhandle_unlink:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx
    movq %rsi, %r12
    movq %rdx, %r13
    testq %rbx, %rbx
    js .Lhu_invalid
    movq %rbx, %rax
    shrq $51, %rax
    jnz .Lhu_invalid
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_lock
    movq HANDLE_DESC_ENTRIES(%r12), %r8
    testq %r8, %r8
    jz .Lhu_unlock_invalid
    movq %rbx, %rax
    andq $HANDLE_SLOT_MASK, %rax
    movq %rbx, %rdx
    shrq $HANDLE_EXT_SHIFT, %rdx
    andq $HANDLE_EXT_MASK, %rdx
    shlq $HANDLE_SLOT_BITS, %rdx
    orq %rdx, %rax
    movq %rbx, %rdx
    shrq $HANDLE_EXT2_SHIFT, %rdx
    andq $HANDLE_EXT_MASK, %rdx
    shlq $16, %rdx
    orq %rdx, %rax
    cmpq HANDLE_DESC_CAP(%r12), %rax
    jae .Lhu_unlock_invalid
    shlq $4, %rax
    leaq (%r8,%rax), %rcx
    movq (%rcx), %rdx
    cmpq %r13, %rdx
    jne .Lhu_unlock_invalid
    movq %rbx, %rax
    shrq $HANDLE_SLOT_BITS, %rax
    andq $HANDLE_GEN_MASK, %rax
    movq 8(%rcx), %rdx
    andq $HANDLE_GEN_MASK, %rdx
    cmpq %rax, %rdx
    jne .Lhu_unlock_invalid
    movq $0, (%rcx)
    movq 8(%rcx), %rdx
    incq %rdx
    andq $HANDLE_GEN_MASK, %rdx
    movq %rdx, 8(%rcx)
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_unlock
    xorl %eax, %eax
    jmp .Lhu_done
.Lhu_unlock_invalid:
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_unlock
.Lhu_invalid:
    movq $-ERR_EINVAL, %rax
.Lhu_done:
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Return the current OS thread's full TCB pointer (never a task TCB), or 0
 * if TLS setup failed.  Clobbers rax/rcx/r11; preserves rdi/rsi. */
.Lalloc_cache_tcb:
    cmpl $0, lang_rt_tls_ready(%rip)
    je .Lact_slow
    movq %gs:8, %rax
    ret
.Lact_slow:
    subq $8, %rsp
    call .Lensure_tls
    movq %gs:8, %rax
    addq $8, %rsp
    ret

/* Compute arena struct pointer for arena_id in rdi (0..HEAP_ARENA_COUNT-1).
 * Returns rax = &lang_rt_heap_arenas[rdi].  Clobbers rax, rcx. */
.Lalloc_arena_ptr:
    imulq $HEAP_ARENA_STRIDE, %rdi, %rax
    leaq lang_rt_heap_arenas(%rip), %rcx
    addq %rcx, %rax
    ret

/* Return the current OS thread's home arena index (0..HEAP_ARENA_COUNT-1).
 * Main thread always uses arena 0 for deterministic single-thread layout;
 * spawned threads/workers lazily claim round-robin arenas in TCB_ARENA_ID.
 * Clobbers rax, rcx, rdx, r11. */
.Lalloc_cur_arena_id:
    call .Lalloc_cache_tcb
    testq %rax, %rax
    jz .Laca_zero
    leaq lang_rt_main_tcb(%rip), %rcx
    cmpq %rcx, %rax
    je .Laca_zero
    movl TCB_ARENA_ID(%rax), %edx
    testl %edx, %edx
    jz .Laca_assign
    leal -1(%rdx), %eax
    ret
.Laca_assign:
    movl $1, %edx
    lock xaddl %edx, lang_rt_heap_next_arena(%rip)
    incl %edx
    andl $HEAP_ARENA_MASK, %edx
    leal 1(%rdx), %ecx
    movl %ecx, TCB_ARENA_ID(%rax)
    movl %edx, %eax
    ret
.Laca_zero:
    xorl %eax, %eax
    ret

/* void *lang_rt_alloc(uint64_t size) */
.globl lang_rt_alloc
.type lang_rt_alloc, @function
lang_rt_alloc:
    pushq %rbx
    movq %rdi, %rbx
    /* Thread-local magazine fast path for small exact-size classes. */
    cmpl $0, lang_rt_tls_ready(%rip)
    je .Lalloc_tls_slow
    movq %gs:8, %rax
    jmp .Lalloc_have_tcb
.Lalloc_tls_slow:
    call .Lalloc_cache_tcb
.Lalloc_have_tcb:
    testq %rax, %rax
    jz .Lalloc_global
    movq %rbx, %rdx
    testq %rdx, %rdx
    jnz .Lalloc_fast_round
    movl $16, %edx
.Lalloc_fast_round:
    addq $15, %rdx
    jc .Lalloc_global
    andq $-16, %rdx
    cmpq $HEAP_CACHE_MAX, %rdx
    ja .Lalloc_global
    movq %rdx, %r8            /* capacity */
    shrq $4, %rdx
    decq %rdx                 /* class index */
    movq TCB_ALLOC_HEAD(%rax,%rdx,8), %rcx
    testq %rcx, %rcx
    jz .Lalloc_global
    movq (%rcx), %r9
    movq %r9, TCB_ALLOC_HEAD(%rax,%rdx,8)
    decb TCB_ALLOC_NEXT(%rax,%rdx,1)
    lock andq $-3, -8(%rcx)
    movq %rcx, %r9            /* payload */
    lock addq %r8, lang_rt_heap_live_bytes(%rip)
    movq lang_rt_heap_live_bytes(%rip), %rcx
.Lalloc_fast_peak:
    movq lang_rt_heap_peak_live_bytes(%rip), %rax
    cmpq %rax, %rcx
    jbe .Lalloc_fast_stats
    lock cmpxchgq %rcx, lang_rt_heap_peak_live_bytes(%rip)
    jne .Lalloc_fast_peak
.Lalloc_fast_stats:
    lock addq %r8, lang_rt_heap_alloc_bytes_counter(%rip)
    lock incq lang_rt_heap_alloc_count(%rip)
    movq %r9, %rax
    popq %rbx
    ret
.Lalloc_global:
    pushq %r12
    pushq %r13
    call .Lalloc_cur_arena_id
    movl %eax, %r12d          /* arena_id */
    movq %rax, %rdi
    call .Lalloc_arena_ptr
    movq %rax, %r13           /* arena_ptr */
    leaq HEAP_ARENA_LOCK(%r13), %rdi
    call .Lspin_lock
    movq %rbx, %rdi
    movq %r13, %rsi
    movl %r12d, %edx
    call .Lalloc_core
    movq %rax, %rbx
    leaq HEAP_ARENA_LOCK(%r13), %rdi
    call .Lspin_unlock
    movq %rbx, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_alloc, .-lang_rt_alloc

/* Update a block header's prev_total (rdi = header pointer, rsi = total)
 * while preserving its low flag bits.  Uses CAS because the following block
 * may be parked in another thread's allocator magazine, whose fast path
 * concurrently updates the cached/free flags in the same header word. */
.Lhdr_prev_set:
    movq %rsi, %r10
    andq $-16, %r10
.Lhps_loop:
    movq 8(%rdi), %rax
    movq %rax, %r11
    andq $15, %r11
    movq %r10, %rsi
    orq %r11, %rsi
    lock cmpxchgq %rsi, 8(%rdi)
    jne .Lhps_loop
    ret

/* Internal unlocked allocator core; caller holds arena's HEAP_ARENA_LOCK.
 * rdi = requested size, rsi = arena_ptr, edx = arena_id (0..15).
 *
 * Block layout (boundary-tagged for coalescing):
 *   payload - 16 : capacity (bits 4..63, multiple of 16; 0 = chunk sentinel)
 *                  | arena_id (bits 0..3)
 *   payload - 8  : prev_total (previous block's 16+capacity, low 4 bits 0)
 *                  | HEAP_FLAG_FREE (bit 0) | HEAP_FLAG_CACHED (bit 1)
 *   payload      : user data; when free, [0]=next, [8]=prev free-list links
 * Every chunk ends with a 16-byte sentinel header at HEAP_ARENA_END so the
 * next physical block header is always valid and prev_total is maintainable.
 */
.Lalloc_core:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %rbp
    subq $8, %rsp
    movq %rsi, %rbp           /* arena_ptr */
    movl %edx, %edx
    movq %rdx, 0(%rsp)        /* arena_id */
    movq %rdi, %rax
    testq %rax, %rax
    jnz .Lalloc_nonzero
    movl $16, %eax
.Lalloc_nonzero:
    addq $15, %rax
    jc .Lalloc_fail
    andq $-16, %rax
    jz .Lalloc_fail
    movq %rax, %r12           /* capacity */
    addq $16, %rax
    jc .Lalloc_fail
    movq %rax, %r13           /* total block bytes */

    /* Small requests: exact size-class bucket, then scan upward for the
     * nearest non-empty class and split any excess off the block. */
    cmpq $HEAP_MAX_SMALL, %r12
    ja .Lalloc_large_search
    movq %r12, %r15
    shrq $4, %r15
    decq %r15                 /* class = capacity/16 - 1 */
    leaq HEAP_ARENA_FREE_SMALL(%rbp), %rbx
.Lalloc_small_scan:
    cmpq $HEAP_SMALL_CLASSES, %r15
    jae .Lalloc_large_search
    movq (%rbx,%r15,8), %rcx
    testq %rcx, %rcx
    jnz .Lalloc_small_take
    incq %r15
    jmp .Lalloc_small_scan
.Lalloc_small_take:
    movq (%rcx), %rax
    movq %rax, (%rbx,%r15,8)
    testq %rax, %rax
    jz .Lsmall_len_head
    movq $0, 8(%rax)
.Lsmall_len_head:
    movq -16(%rcx), %rdx
    andq $HEAP_CAP_MASK, %rdx
    movq %rdx, %rax
    subq %r12, %rax           /* excess capacity */
    cmpq $32, %rax            /* need 16B header + >=16B remainder */
    jb .Lalloc_return_block
    subq $16, %rax            /* remainder payload capacity */
    movq %r12, %rsi
    orq 0(%rsp), %rsi
    movq %rsi, -16(%rcx)      /* shrink taken block to requested capacity */
    andq $-2, -8(%rcx)        /* clear free flag on taken block */
    movq %rcx, %r14
    leaq (%rcx,%r12), %rdx    /* remainder header */
    leaq 16(%rdx), %rdi       /* remainder payload */
    movq %rax, %rsi
    orq 0(%rsp), %rsi
    movq %rsi, (%rdx)
    leaq 16(%r12), %rsi
    movq %rsi, 8(%rdx)        /* remainder prev_total = taken total */
    leaq (%rdi,%rax), %r8     /* following header */
    leaq 16(%rax), %rsi
    movq %r8, %rdi
    call .Lhdr_prev_set       /* following prev_total = remainder total */
    leaq 16(%r14,%r12), %rdi  /* remainder payload */
    movq %rbp, %rsi
    call .Lfree_insert_core
    movq %r14, %rax
    jmp .Lalloc_ret

    /* Large requests: first-fit search of the overflow free list, split
     * excess into the appropriate small/overflow list. */
.Lalloc_large_search:
    leaq HEAP_ARENA_FREE_HEAD(%rbp), %rbx
    movq (%rbx), %rcx
.Lalloc_search:
    testq %rcx, %rcx
    jz .Lalloc_bump
    movq -16(%rcx), %rax
    andq $HEAP_CAP_MASK, %rax
    cmpq %r12, %rax
    jae .Lalloc_take
    movq %rcx, %rbx           /* rbx = previous node payload */
    movq (%rcx), %rcx
    jmp .Lalloc_search
.Lalloc_take:
    movq (%rcx), %rax         /* next */
    movq %rax, (%rbx)
    testq %rax, %rax
    jz .Ltake_unlinked
    leaq HEAP_ARENA_FREE_HEAD(%rbp), %rdx
    cmpq %rdx, %rbx
    je .Ltake_zero_prev
    movq %rbx, 8(%rax)
    jmp .Ltake_unlinked
.Ltake_zero_prev:
    movq $0, 8(%rax)
.Ltake_unlinked:
    movq -16(%rcx), %rdx
    andq $HEAP_CAP_MASK, %rdx
    movq %rdx, %rax
    subq %r12, %rax
    cmpq $32, %rax
    jb .Lalloc_return_block
    subq $16, %rax
    movq %r12, %rsi
    orq 0(%rsp), %rsi
    movq %rsi, -16(%rcx)
    andq $-2, -8(%rcx)
    movq %rcx, %r14
    leaq (%rcx,%r12), %rdx
    leaq 16(%rdx), %rdi
    movq %rax, %rsi
    orq 0(%rsp), %rsi
    movq %rsi, (%rdx)
    leaq 16(%r12), %rsi
    movq %rsi, 8(%rdx)
    leaq (%rdi,%rax), %r8
    leaq 16(%rax), %rsi
    movq %r8, %rdi
    call .Lhdr_prev_set
    leaq 16(%r14,%r12), %rdi  /* remainder payload */
    movq %rbp, %rsi
    call .Lfree_insert_core
    movq %r14, %rax
    jmp .Lalloc_ret
.Lalloc_return_block:
    andq $-2, -8(%rcx)        /* mark allocated */
    movq %rcx, %rax
    jmp .Lalloc_ret

.Lalloc_bump:
    movq HEAP_ARENA_CUR(%rbp), %rax
    movq HEAP_ARENA_END(%rbp), %rdx
    movq %rax, %r14
    addq %r13, %r14
    jc .Lalloc_newchunk
    cmpq %rdx, %r14
    ja .Lalloc_newchunk
    movq %r14, HEAP_ARENA_CUR(%rbp)
    movq 8(%rax), %rcx        /* boundary sentinel prev_total */
    movq %r12, %rsi
    orq 0(%rsp), %rsi
    movq %rsi, (%rax)         /* capacity | arena_id at header */
    movq %rcx, 8(%rax)        /* prev_total, free bit clear */
    movq $0, (%r14)           /* new zero-cap boundary sentinel */
    movq %r13, 8(%r14)
    addq $16, %rax
    jmp .Lalloc_ret

.Lalloc_newchunk:
    /* mmap length = max(HEAP_CHUNK_BYTES, round_up(total + sentinel, page)). */
    movl $HEAP_CHUNK_BYTES, %ebx
    leaq 16(%r13), %rax
    addq $(PAGE_BYTES - 1), %rax
    jc .Lalloc_fail
    andq $-PAGE_BYTES, %rax
    cmpq %rbx, %rax
    jbe .Lalloc_do_mmap
    movq %rax, %rbx
.Lalloc_do_mmap:
    xorl %edi, %edi           /* addr = NULL */
    movq %rbx, %rsi           /* length */
    movl $PROT_READ_WRITE, %edx
    movl $MAP_PRIVATE_ANON, %r10d
    movq $-1, %r8             /* fd = -1 */
    xorl %r9d, %r9d           /* offset = 0 */
    movl $SYS_MMAP, %eax
    syscall
    cmpq $-4095, %rax
    jae .Lalloc_fail
    movq %rax, %r14           /* chunk base */
    leaq (%r14, %r13), %rcx
    movq %rcx, HEAP_ARENA_CUR(%rbp)
    leaq -16(%r14,%rbx), %r8  /* sentinel header near end of chunk */
    movq %r8, HEAP_ARENA_END(%rbp)
    movq %r12, %rsi
    orq 0(%rsp), %rsi
    movq %rsi, (%r14)
    movq $0, 8(%r14)          /* first block prev_total = 0 */
    movq $0, (%r8)            /* chunk-end sentinel capacity 0 */
    movq %r13, 8(%r8)         /* chunk-end sentinel prev_total */
    leaq (%r14,%r13), %r9     /* boundary sentinel at bump frontier */
    movq $0, (%r9)
    movq %r13, 8(%r9)
    lock addq %rbx, lang_rt_heap_chunk_bytes(%rip)
    leaq lang_rt_chunk_reg_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_heap_chunk_count(%rip), %rdx
    cmpq $HEAP_CHUNK_RECORDS, %rdx
    jae .Lalloc_chunk_unrecorded
    leaq lang_rt_heap_chunks_base(%rip), %rax
    movq %r14, (%rax,%rdx,8)
    leaq lang_rt_heap_chunks_len(%rip), %rax
    movq %rbx, (%rax,%rdx,8)
    leaq lang_rt_heap_chunks_arena(%rip), %rax
    movq 0(%rsp), %rcx
    movb %cl, (%rax,%rdx,1)
.Lalloc_chunk_unrecorded:
    incq lang_rt_heap_chunk_count(%rip)
    leaq lang_rt_chunk_reg_lock(%rip), %rdi
    call .Lspin_unlock
    leaq 16(%r14), %rax
    jmp .Lalloc_ret

.Lalloc_fail:
    xorl %eax, %eax
.Lalloc_ret:
    testq %rax, %rax
    jz .Lalloc_ret_done
    movq -16(%rax), %rdx
    andq $HEAP_CAP_MASK, %rdx
    lock addq %rdx, lang_rt_heap_live_bytes(%rip)
    movq lang_rt_heap_live_bytes(%rip), %rcx
    movq %rax, %r9
.Lalloc_ret_peak:
    movq lang_rt_heap_peak_live_bytes(%rip), %rax
    cmpq %rax, %rcx
    jbe .Lalloc_ret_cnt
    lock cmpxchgq %rcx, lang_rt_heap_peak_live_bytes(%rip)
    jne .Lalloc_ret_peak
.Lalloc_ret_cnt:
    movq %r9, %rax
    lock addq %rdx, lang_rt_heap_alloc_bytes_counter(%rip)
    lock incq lang_rt_heap_alloc_count(%rip)
.Lalloc_ret_done:
    addq $8, %rsp
    popq %rbp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* void lang_rt_free(void *ptr) */
.globl lang_rt_free
.type lang_rt_free, @function
lang_rt_free:
    testq %rdi, %rdi
    jz .Lfree_pub_ret
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    movq %rdi, %rbx
    movq -16(%rbx), %rax
    andq $HEAP_CAP_MASK, %rax
    cmpq $HEAP_CACHE_MAX, %rax
    ja .Lfree_global
    cmpl $0, lang_rt_tls_ready(%rip)
    je .Lfree_tls_slow
    movq %gs:8, %rax
    jmp .Lfree_have_tcb
.Lfree_tls_slow:
    call .Lalloc_cache_tcb
.Lfree_have_tcb:
    testq %rax, %rax
    jz .Lfree_global
    movq -16(%rbx), %rdx
    andq $HEAP_CAP_MASK, %rdx
    movq %rdx, %r11           /* capacity */
    shrq $4, %rdx
    decq %rdx                 /* class index */
    movzbl TCB_ALLOC_NEXT(%rax,%rdx,1), %ecx
    cmpl $HEAP_CACHE_MAX_PER, %ecx
    jae .Lfree_global
    movq %rax, %r8            /* tcb */
    movq %rdx, %r10           /* class */
.Lfree_claim_cached:
    movq -8(%rbx), %rcx
    testq $(HEAP_FLAG_FREE|HEAP_FLAG_CACHED), %rcx
    jnz .Lfree_double_cached
    leaq HEAP_FLAG_CACHED(%rcx), %r9
    movq %rcx, %rax
    lock cmpxchgq %r9, -8(%rbx)
    jne .Lfree_claim_cached
    movq TCB_ALLOC_HEAD(%r8,%r10,8), %rax
    movq %rax, (%rbx)
    movq $0, 8(%rbx)
    movq %rbx, TCB_ALLOC_HEAD(%r8,%r10,8)
    incb TCB_ALLOC_NEXT(%r8,%r10,1)
    lock subq %r11, lang_rt_heap_live_bytes(%rip)
    lock incq lang_rt_heap_free_count(%rip)
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.Lfree_double_cached:
    lock incq lang_rt_heap_double_free_count(%rip)
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.Lfree_global:
    movq -16(%rbx), %rdi
    andq $HEAP_ARENA_MASK, %rdi
    call .Lalloc_arena_ptr
    movq %rax, %r12           /* owning arena_ptr */
    leaq HEAP_ARENA_LOCK(%r12), %rdi
    call .Lspin_lock
    movq %rbx, %rdi
    movq %r12, %rsi
    call .Lfree_core
    leaq HEAP_ARENA_LOCK(%r12), %rdi
    call .Lspin_unlock
    addq $8, %rsp
    popq %r12
    popq %rbx
.Lfree_pub_ret:
    ret
.size lang_rt_free, .-lang_rt_free

/* Flush one magazine-cached block (already accounted free) into its owning
 * arena's coalescing free lists.  Caller holds arena's HEAP_ARENA_LOCK;
 * rdi = payload, rsi = arena_ptr. */
.Lfree_flush_core:
    testq %rdi, %rdi
    jz .Lffc_ret
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %rbp
    subq $8, %rsp
    movq %rdi, %rbx
    movq %rsi, %rbp
    movq -16(%rbx), %r12
    movq %r12, %rax
    andq $HEAP_ARENA_MASK, %rax
    movq %rax, 0(%rsp)
    andq $HEAP_CAP_MASK, %r12
    movq -8(%rbx), %r13
    andq $-3, %r13
    jmp .Lfc_no_trim
.Lffc_ret:
    ret

/* Flush all per-thread magazines of the current OS thread TCB (%gs:8)
 * back to their owning arenas.  Runs at thread exit before the TCB is freed. */
.Lalloc_cache_flush_cur:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    call .Lensure_tls
    movq %gs:8, %r12
    testq %r12, %r12
    jz .Lacf_done
    xorl %r13d, %r13d
.Lacf_class:
    movq TCB_ALLOC_HEAD(%r12,%r13,8), %rbx
    movq $0, TCB_ALLOC_HEAD(%r12,%r13,8)
    movb $0, TCB_ALLOC_NEXT(%r12,%r13,1)
.Lacf_block:
    testq %rbx, %rbx
    jz .Lacf_next
    movq (%rbx), %r14
    movq -16(%rbx), %rdi
    andq $HEAP_ARENA_MASK, %rdi
    call .Lalloc_arena_ptr
    movq %rax, %r15           /* owning arena_ptr */
    leaq HEAP_ARENA_LOCK(%r15), %rdi
    call .Lspin_lock
    movq %rbx, %rdi
    movq %r15, %rsi
    call .Lfree_flush_core
    leaq HEAP_ARENA_LOCK(%r15), %rdi
    call .Lspin_unlock
    movq %r14, %rbx
    jmp .Lacf_block
.Lacf_next:
    incq %r13
    cmpq $HEAP_CACHE_CLASSES, %r13
    jb .Lacf_class
.Lacf_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_heap_stats(LangRtHeapStats *out, uint64_t size)
 * ABI v6 reclamation statistics snapshot (80 bytes). */
.globl lang_rt_heap_stats
.type lang_rt_heap_stats, @function
lang_rt_heap_stats:
    testq %rdi, %rdi
    jz .Lhs_einval
    cmpq $HEAP_STATS_BYTES, %rsi
    jb .Lhs_einval
    movq lang_rt_heap_chunk_bytes(%rip), %rax
    movq %rax, 0(%rdi)
    movq lang_rt_heap_live_bytes(%rip), %rax
    movq %rax, 8(%rdi)
    movq lang_rt_heap_peak_live_bytes(%rip), %rax
    movq %rax, 16(%rdi)
    movq lang_rt_heap_alloc_count(%rip), %rax
    movq %rax, 24(%rdi)
    movq lang_rt_heap_free_count(%rip), %rax
    movq %rax, 32(%rdi)
    movq lang_rt_heap_realloc_count(%rip), %rax
    movq %rax, 40(%rdi)
    movq lang_rt_heap_coalesce_count(%rip), %rax
    movq %rax, 48(%rdi)
    movq lang_rt_heap_double_free_count(%rip), %rax
    movq %rax, 56(%rdi)
    movq lang_rt_heap_chunk_count(%rip), %rax
    movq %rax, 64(%rdi)
    movq $0, 72(%rdi)
    xorl %eax, %eax
    ret
.Lhs_einval:
    movq $-ERR_EINVAL, %rax
    ret
.size lang_rt_heap_stats, .-lang_rt_heap_stats

/* uint64_t lang_rt_heap_alloc_bytes(void)
 * Cumulative bytes of successful allocations (rounded block capacity,
 * including realloc growth).  Lock-free aligned 64-bit snapshot; used by
 * deterministic allocation-byte benchmarks. */
.globl lang_rt_heap_alloc_bytes
.type lang_rt_heap_alloc_bytes, @function
lang_rt_heap_alloc_bytes:
    movq lang_rt_heap_alloc_bytes_counter(%rip), %rax
    ret
.size lang_rt_heap_alloc_bytes, .-lang_rt_heap_alloc_bytes

/* int64_t lang_rt_str_free(LangStr s)
 * ABI v6 explicit reclamation for heap-owned string buffers (e.g. results
 * of lang_rt_str_concat).  Validates that s.data is the exact start of a
 * live heap block by locating its chunk under lang_rt_chunk_reg_lock and
 * walking the chunk headers under the owning arena's lock; static/rodata
 * strings and double frees return -EINVAL without touching the allocator. */
.globl lang_rt_str_free
.type lang_rt_str_free, @function
lang_rt_str_free:
    testq %rdi, %rdi
    jz .Lsf_invalid
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %rbx
    leaq lang_rt_chunk_reg_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_heap_chunk_count(%rip), %r12
    cmpq $HEAP_CHUNK_RECORDS, %r12
    jbe .Lsf_count_ok
    movq $HEAP_CHUNK_RECORDS, %r12
.Lsf_count_ok:
    xorl %r13d, %r13d
.Lsf_chunk_loop:
    cmpq %r12, %r13
    jae .Lsf_not_found_reg
    leaq lang_rt_heap_chunks_base(%rip), %rax
    movq (%rax,%r13,8), %r14
    leaq lang_rt_heap_chunks_len(%rip), %rax
    movq (%rax,%r13,8), %rsi
    cmpq %r14, %rbx
    jb .Lsf_chunk_next
    leaq (%r14,%rsi), %r15    /* chunk end */
    cmpq %r15, %rbx
    jae .Lsf_chunk_next
    leaq lang_rt_heap_chunks_arena(%rip), %rax
    movzbl (%rax,%r13,1), %r12d
    leaq lang_rt_chunk_reg_lock(%rip), %rdi
    call .Lspin_unlock
    /* Lock only the owning arena and walk the chunk headers. */
    movq %r12, %rdi
    call .Lalloc_arena_ptr
    movq %rax, %r13           /* arena_ptr */
    leaq HEAP_ARENA_LOCK(%r13), %rdi
    call .Lspin_lock
    movq %r14, %rcx           /* cur header */
.Lsf_walk:
    leaq 16(%rcx), %rdx
    cmpq %r15, %rdx
    ja .Lsf_not_found_arena
    movq (%rcx), %rdx         /* capacity | arena_id */
    andq $HEAP_CAP_MASK, %rdx
    testq %rdx, %rdx
    jz .Lsf_not_found_arena
    leaq 16(%rcx), %r8        /* payload */
    cmpq %rbx, %r8
    je .Lsf_found
    ja .Lsf_not_found_arena
    leaq 16(%rcx,%rdx), %rcx
    jmp .Lsf_walk
.Lsf_found:
    testb $(HEAP_FLAG_FREE|HEAP_FLAG_CACHED), 8(%rcx)
    jnz .Lsf_not_found_arena
    movq %r8, %rdi
    movq %r13, %rsi
    call .Lfree_core
    leaq HEAP_ARENA_LOCK(%r13), %rdi
    call .Lspin_unlock
    xorl %eax, %eax
    jmp .Lsf_ret
.Lsf_chunk_next:
    incq %r13
    jmp .Lsf_chunk_loop
.Lsf_not_found_reg:
    leaq lang_rt_chunk_reg_lock(%rip), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %rax
    jmp .Lsf_ret
.Lsf_not_found_arena:
    leaq HEAP_ARENA_LOCK(%r13), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %rax
.Lsf_ret:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lsf_invalid:
    movq $-ERR_EINVAL, %rax
    ret
.size lang_rt_str_free, .-lang_rt_str_free

/* .Lfree_unlink_core: remove free payload rdi from its class/overflow list
 * in arena rsi.  Caller holds arena's HEAP_ARENA_LOCK.  Clobbers rax, rcx, rdx. */
.Lfree_unlink_core:
    movq -16(%rdi), %rax
    andq $HEAP_CAP_MASK, %rax
    leaq HEAP_ARENA_FREE_HEAD(%rsi), %rcx
    cmpq $HEAP_MAX_SMALL, %rax
    ja .Lfu_have_head
    shrq $4, %rax
    decq %rax
    leaq HEAP_ARENA_FREE_SMALL(%rsi,%rax,8), %rcx
.Lfu_have_head:
    movq 8(%rdi), %rax        /* prev */
    movq (%rdi), %rdx         /* next */
    testq %rax, %rax
    jz .Lfu_head
    movq %rdx, (%rax)
    jmp .Lfu_next
.Lfu_head:
    movq %rdx, (%rcx)
.Lfu_next:
    testq %rdx, %rdx
    jz .Lfu_done
    movq %rax, 8(%rdx)
.Lfu_done:
    movq $0, (%rdi)
    movq $0, 8(%rdi)
    ret

/* .Lfree_insert_core: insert payload (rdi) into arena (rsi)'s segregated
 * free lists.  Caller holds arena's HEAP_ARENA_LOCK.  Clobbers rax, rcx, rdx. */
.Lfree_insert_core:
    orq $HEAP_FLAG_FREE, -8(%rdi)
    movq -16(%rdi), %rax
    andq $HEAP_CAP_MASK, %rax
    cmpq $HEAP_MAX_SMALL, %rax
    ja .Lfree_insert_large
    shrq $4, %rax
    decq %rax
    leaq HEAP_ARENA_FREE_SMALL(%rsi,%rax,8), %rcx
    movq (%rcx), %rdx
    movq %rdx, (%rdi)
    movq $0, 8(%rdi)
    testq %rdx, %rdx
    jz .Lfi_store
    movq %rdi, 8(%rdx)
.Lfi_store:
    movq %rdi, (%rcx)
    ret
.Lfree_insert_large:
    leaq HEAP_ARENA_FREE_HEAD(%rsi), %rcx
    movq (%rcx), %rdx
    movq %rdx, (%rdi)
    movq $0, 8(%rdi)
    testq %rdx, %rdx
    jz .Lfi_large_store
    movq %rdi, 8(%rdx)
.Lfi_large_store:
    movq %rdi, (%rcx)
    ret

/* .Lfree_core: coalesce payload rdi with adjacent free physical blocks in
 * arena rsi, then insert it into the arena's free list.  Caller holds
 * arena's HEAP_ARENA_LOCK. */
.Lfree_core:
    testq %rdi, %rdi
    jz .Lfree_ret
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %rbp
    subq $8, %rsp
    movq %rdi, %rbx           /* current payload */
    movq %rsi, %rbp           /* arena_ptr */
    movq -16(%rbx), %r12
    movq %r12, %rax
    andq $HEAP_ARENA_MASK, %rax
    movq %rax, 0(%rsp)        /* preserve arena_id */
    andq $HEAP_CAP_MASK, %r12 /* current capacity */
    movq -8(%rbx), %r13       /* flags | prev_total */
    testb $(HEAP_FLAG_FREE|HEAP_FLAG_CACHED), %r13b
    jz .Lfc_live
    lock incq lang_rt_heap_double_free_count(%rip)
    jmp .Lfc_pop
.Lfc_live:
    lock subq %r12, lang_rt_heap_live_bytes(%rip)
    lock incq lang_rt_heap_free_count(%rip)
    orq $HEAP_FLAG_FREE, -8(%rbx) /* mark even if merged into prev block */
    /* Trim: drop whole interior granules of a large block.  The header and
     * free-list links (payload + 0..15) stay resident, so boundary tags and
     * double-free detection keep working. */
    cmpq $HEAP_TRIM_MIN, %r12
    jb .Lfc_no_trim
    leaq (16 + HEAP_TRIM_ALIGN - 1)(%rbx), %rdi
    andq $-HEAP_TRIM_ALIGN, %rdi
    leaq (%rbx,%r12), %rsi
    andq $-HEAP_TRIM_ALIGN, %rsi
    subq %rdi, %rsi
    jbe .Lfc_no_trim
    movl $MADV_DONTNEED, %edx
    movl $SYS_MADVISE, %eax
    syscall                   /* advisory: a failure only keeps the pages */
.Lfc_no_trim:
    movq %r13, %rax
    andq $HEAP_PREV_MASK, %rax
    jz .Lfc_check_next
    movq %rbx, %r14
    subq %rax, %r14           /* prev payload */
    testb $HEAP_FLAG_FREE, -8(%r14)
    jz .Lfc_check_next
    movq %r14, %rdi
    movq %rbp, %rsi
    call .Lfree_unlink_core
    lock incq lang_rt_heap_coalesce_count(%rip)
    movq %r14, %rbx           /* merged header is previous block */
    movq -16(%rbx), %rax
    andq $HEAP_CAP_MASK, %rax
    leaq 16(%rax,%r12), %r12  /* newcap = prevcap + 16 + curcap */
    movq -8(%rbx), %r13       /* new flags | prev_total */
.Lfc_check_next:
    leaq (%rbx,%r12), %r14    /* next header = payload + capacity */
    movq (%r14), %rax         /* next capacity | arena_id (0 = sentinel) */
    andq $HEAP_CAP_MASK, %rax
    testq %rax, %rax
    jz .Lfc_finish
    testb $HEAP_FLAG_FREE, 8(%r14)
    jz .Lfc_finish
    movq %rax, %r15           /* save next capacity */
    leaq 16(%r14), %rdi
    movq %rbp, %rsi
    call .Lfree_unlink_core
    lock incq lang_rt_heap_coalesce_count(%rip)
    leaq 16(%r12,%r15), %r12  /* newcap = curcap + 16 + nextcap */
    jmp .Lfc_check_next
.Lfc_finish:
    andq $HEAP_PREV_MASK, %r13
    movq %r12, %rax
    orq 0(%rsp), %rax
    movq %rax, -16(%rbx)      /* merged capacity | arena_id */
    movq %r13, -8(%rbx)       /* prev_total; insert sets free flag */
    leaq (%rbx,%r12), %r14    /* following header */
    leaq 16(%r12), %rsi
    movq %r14, %rdi
    call .Lhdr_prev_set       /* following prev_total = merged total */
    movq %rbx, %rdi
    movq %rbp, %rsi
    call .Lfree_insert_core
.Lfc_pop:
    addq $8, %rsp
    popq %rbp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
.Lfree_ret:
    ret

/* void *lang_rt_realloc(void *ptr, uint64_t size)
 * Lock-free for shrink/copy; routes alloc to caller's arena and free to
 * ptr's owning arena so no two arena locks are ever held simultaneously. */
.globl lang_rt_realloc
.type lang_rt_realloc, @function
lang_rt_realloc:
    testq %rdi, %rdi
    jz .Lrealloc_alloc
    testq %rsi, %rsi
    jz .Lrealloc_free
    lock incq lang_rt_heap_realloc_count(%rip)
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx           /* old payload */
    movq %rsi, %r12           /* requested size */
    movq -16(%rbx), %rax
    andq $HEAP_CAP_MASK, %rax
    cmpq %r12, %rax
    jae .Lrealloc_same
    movq %r12, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lrealloc_fail
    movq %rax, %r13           /* new payload */
    movq -16(%rbx), %rcx
    andq $HEAP_CAP_MASK, %rcx
    cmpq %r12, %rcx
    jbe .Lrealloc_copy
    movq %r12, %rcx
.Lrealloc_copy:
    movq %r13, %rdi
    movq %rbx, %rsi
    cld
    rep movsb
    movq %rbx, %rdi
    call lang_rt_free
    movq %r13, %rax
    jmp .Lrealloc_ret
.Lrealloc_same:
    movq %rbx, %rax
    jmp .Lrealloc_ret
.Lrealloc_fail:
    xorl %eax, %eax
.Lrealloc_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lrealloc_alloc:
    movq %rsi, %rdi
    jmp lang_rt_alloc
.Lrealloc_free:
    subq $8, %rsp
    call lang_rt_free
    addq $8, %rsp
    xorl %eax, %eax
    ret
.size lang_rt_realloc, .-lang_rt_realloc

/* ===================================================================== */
/* Strings                                                               */
/* ===================================================================== */

/* uint64_t lang_rt_str_len(LangStr s) */
.globl lang_rt_str_len
.type lang_rt_str_len, @function
lang_rt_str_len:
    movq %rsi, %rax
    ret
.size lang_rt_str_len, .-lang_rt_str_len

/* int64_t lang_rt_str_eq(LangStr a, LangStr b)
 * Args: rdi=a.data, rsi=a.len, rdx=b.data, rcx=b.len; result 1/0. */
.globl lang_rt_str_eq
.type lang_rt_str_eq, @function
lang_rt_str_eq:
    cmpq %rsi, %rcx
    jne .Lstr_eq_false
    testq %rsi, %rsi
    jz .Lstr_eq_true
    xorl %r8d, %r8d
    movq %rsi, %r10
.Lstr_eq_q32:
    cmpq $32, %r10
    jb .Lstr_eq_q16
    movdqu (%rdi,%r8), %xmm0
    movdqu (%rdx,%r8), %xmm1
    movdqu 16(%rdi,%r8), %xmm2
    movdqu 16(%rdx,%r8), %xmm3
    pcmpeqb %xmm1, %xmm0
    pcmpeqb %xmm3, %xmm2
    pand %xmm2, %xmm0
    pmovmskb %xmm0, %eax
    cmpl $0xffff, %eax
    jne .Lstr_eq_false
    addq $32, %r8
    subq $32, %r10
    jmp .Lstr_eq_q32
.Lstr_eq_q16:
    cmpq $16, %r10
    jb .Lstr_eq_q
    movdqu (%rdi,%r8), %xmm0
    movdqu (%rdx,%r8), %xmm1
    pcmpeqb %xmm1, %xmm0
    pmovmskb %xmm0, %eax
    cmpl $0xffff, %eax
    jne .Lstr_eq_false
    addq $16, %r8
    subq $16, %r10
.Lstr_eq_q:
    cmpq $8, %r10
    jb .Lstr_eq_loop
    movq (%rdi,%r8), %rax
    cmpq (%rdx,%r8), %rax
    jne .Lstr_eq_false
    addq $8, %r8
    subq $8, %r10
    jmp .Lstr_eq_q
.Lstr_eq_loop:
    testq %r10, %r10
    jz .Lstr_eq_true
    movzbl (%rdi,%r8), %eax
    cmpb (%rdx,%r8), %al
    jne .Lstr_eq_false
    incq %r8
    decq %r10
    jmp .Lstr_eq_loop
.Lstr_eq_true:
    movl $1, %eax
    ret
.Lstr_eq_false:
    xorl %eax, %eax
    ret
.size lang_rt_str_eq, .-lang_rt_str_eq

/* int64_t lang_rt_str_cmp(LangStr a, LangStr b)
 * Lexicographic unsigned-byte comparison, then length; returns -1/0/1. */
.globl lang_rt_str_cmp
.type lang_rt_str_cmp, @function
lang_rt_str_cmp:
    movq %rsi, %r8
    cmpq %rcx, %r8
    jbe .Lstr_cmp_min
    movq %rcx, %r8
.Lstr_cmp_min:
    xorq %r9, %r9
    movq %r8, %r11
.Lstr_cmp_q32:
    cmpq $32, %r11
    jb .Lstr_cmp_q16
    movdqu (%rdi,%r9), %xmm0
    movdqu (%rdx,%r9), %xmm1
    movdqu 16(%rdi,%r9), %xmm2
    movdqu 16(%rdx,%r9), %xmm3
    pcmpeqb %xmm1, %xmm0
    pcmpeqb %xmm3, %xmm2
    pand %xmm2, %xmm0
    pmovmskb %xmm0, %eax
    cmpl $0xffff, %eax
    jne .Lstr_cmp_loop
    addq $32, %r9
    subq $32, %r11
    jmp .Lstr_cmp_q32
.Lstr_cmp_q16:
    cmpq $16, %r11
    jb .Lstr_cmp_q
    movdqu (%rdi,%r9), %xmm0
    movdqu (%rdx,%r9), %xmm1
    pcmpeqb %xmm1, %xmm0
    pmovmskb %xmm0, %eax
    cmpl $0xffff, %eax
    jne .Lstr_cmp_loop
    addq $16, %r9
    subq $16, %r11
.Lstr_cmp_q:
    cmpq $8, %r11
    jb .Lstr_cmp_loop
    movq (%rdi,%r9), %rax
    cmpq (%rdx,%r9), %rax
    jne .Lstr_cmp_loop
    addq $8, %r9
    subq $8, %r11
    jmp .Lstr_cmp_q
.Lstr_cmp_loop:
    testq %r11, %r11
    jz .Lstr_cmp_tail
    movzbl (%rdi,%r9), %eax
    movzbl (%rdx,%r9), %r10d
    cmpl %r10d, %eax
    jb .Lstr_cmp_less
    ja .Lstr_cmp_greater
    incq %r9
    decq %r11
    jmp .Lstr_cmp_loop
.Lstr_cmp_tail:
    cmpq %rcx, %rsi
    jb .Lstr_cmp_less
    ja .Lstr_cmp_greater
    xorl %eax, %eax
    ret
.Lstr_cmp_less:
    movq $-1, %rax
    ret
.Lstr_cmp_greater:
    movl $1, %eax
    ret
.size lang_rt_str_cmp, .-lang_rt_str_cmp

/* LangStr lang_rt_str_concat(LangStr a, LangStr b) */
.globl lang_rt_str_concat
.type lang_rt_str_concat, @function
lang_rt_str_concat:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12           /* a.data */
    movq %rsi, %r13           /* a.len */
    movq %rdx, %r14           /* b.data */
    movq %rcx, %r15           /* b.len */
    movq %r13, %rbx
    addq %r15, %rbx
    jc .Lconcat_too_large
    movq %rbx, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lconcat_oom
    movq %rax, %r8            /* result data */
    movq %r8, %rdi
    movq %r12, %rsi
    movq %r13, %rcx
    cld
    rep movsb
    movq %r14, %rsi
    movq %r15, %rcx
    rep movsb
    movq %r8, %rax
    movq %rbx, %rdx
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lconcat_too_large:
    leaq .Lmsg_str_too_large(%rip), %rdi
    call lang_rt_fatal
    ud2
.Lconcat_oom:
    leaq .Lmsg_oom(%rip), %rdi
    call lang_rt_fatal
    ud2
.size lang_rt_str_concat, .-lang_rt_str_concat


/* ===================================================================== */
/* Pure-Lang OS/process capability helpers                                */
/* ===================================================================== */

.equ SYS_READ, 0
.equ SYS_CLOSE, 3
.equ SYS_LSEEK, 8
.equ SYS_ACCESS, 21
.equ SYS_GETCWD, 79
.equ SYS_CHDIR, 80
.equ SYS_UNLINK, 87
.equ SYS_RENAME, 82
.equ SYS_MKDIR, 83
.equ SYS_RMDIR, 84
.equ SYS_FORK, 57
.equ SYS_EXECVE, 59
.equ SYS_WAIT4, 61
.equ SYS_PIPE2, 293
.equ SYS_OPENAT, 257
.equ SYS_DUP2, 33
.equ SYS_FSTAT, 5
.equ SYS_FTRUNCATE, 77
.equ SYS_TRUNCATE, 76
.equ SYS_SYMLINK, 88
.equ SYS_READLINK, 89
.equ SYS_CHMOD, 90
.equ SYS_FCHMOD, 91
.equ SYS_NEWFSTATAT, 262
.equ SYS_GETDENTS64, 217
.equ SYS_NET_SOCKET, 41
.equ SYS_NET_CONNECT, 42
.equ SYS_NET_SENDTO, 44
.equ SYS_NET_RECVFROM, 45
.equ SYS_NET_BIND, 49
.equ SYS_NET_LISTEN, 50
.equ SYS_NET_GETSOCKNAME, 51
.equ SYS_NET_SETSOCKOPT, 54
.equ SYS_NET_GETSOCKOPT, 55
.equ SYS_NET_POLL, 7
.equ SYS_NET_ACCEPT4, 288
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
.equ NET_SOCK_FLAGS, 526336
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
.equ NET_IO_MAX, 1048576
.equ NET_TIMEOUT_MAX, 65535
.equ AT_FDCWD, -100
.equ AT_SYMLINK_NOFOLLOW, 256
.equ O_RDONLY, 0
.equ O_WRONLY, 1
.equ O_RDWR, 2
.equ O_CREAT, 64
.equ O_EXCL, 128
.equ O_TRUNC, 512
.equ O_APPEND, 1024
.equ O_DIRECTORY, 65536
.equ O_WRONLY_CREAT_TRUNC, 577
.equ O_WRONLY_CREAT_APPEND, 1089
.equ O_DIRECTORY_CLOEXEC, 589824
.equ O_CLOEXEC, 524288
.equ FILE_MODE_0644, 420
.equ FILE_MODE_0755, 493
.equ PROT_BUF_BYTES, 4194304
.equ FD_READ_MAX, 16777216
.equ DIR_LIST_MAX, 262148

.section .rodata
.Lproc_cmdline:
    .asciz "/proc/self/cmdline"
.Lproc_environ:
    .asciz "/proc/self/environ"

.section .text

/* Internal: allocate a 16-byte LangStr descriptor pointing at raw bytes.
 * rdi = data pointer, rsi = len; returns descriptor pointer in rax. */
.Los_make_desc:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx
    movq %rsi, %r12
    movq $16, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_make_desc_oom
    movq %rbx, 0(%rax)
    movq %r12, 8(%rax)
    popq %r13
    popq %r12
    popq %rbx
    ret
.Los_make_desc_oom:
    leaq .Lmsg_oom(%rip), %rdi
    call lang_rt_fatal
    ud2

/* Internal: copy a LangStr descriptor to a fresh NUL-terminated allocation.
 * rdi = descriptor pointer; returns pointer in rax. */
.Los_cstr_alloc:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq 0(%rdi), %rbx
    movq 8(%rdi), %r12
    leaq 1(%r12), %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_cstr_oom
    movq %rax, %r13
    movq %rax, %rdi
    movq %rbx, %rsi
    movq %r12, %rcx
    cld
    rep movsb
    movb $0, (%rdi)
    movq %r13, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret
.Los_cstr_oom:
    leaq .Lmsg_oom(%rip), %rdi
    call lang_rt_fatal
    ud2

/* Internal: read a whole file (capped at PROT_BUF_BYTES) by NUL-terminated
 * path in rdi. Returns rax = buffer pointer (0 on error), rdx = byte count. */
.Los_read_proc:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq $AT_FDCWD, %rdi
    movq %r12, %rsi
    xorl %edx, %edx
    xorl %r10d, %r10d
    movl $SYS_OPENAT, %eax
    syscall
    testq %rax, %rax
    js .Los_rp_error
    movq %rax, %r13
    movq $PROT_BUF_BYTES, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_rp_close_error
    movq %rax, %rbx
    xorq %r14, %r14
.Los_rp_loop:
    movq %r13, %rdi
    leaq (%rbx,%r14), %rsi
    movq $PROT_BUF_BYTES, %rdx
    subq %r14, %rdx
    xorl %eax, %eax
    syscall
    testq %rax, %rax
    js .Los_rp_read_error
    jz .Los_rp_done
    addq %rax, %r14
    cmpq $PROT_BUF_BYTES, %r14
    jb .Los_rp_loop
.Los_rp_done:
    movq %r13, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movq %rbx, %rax
    movq %r14, %rdx
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Los_rp_read_error:
    cmpq $-4, %rax
    je .Los_rp_loop
.Los_rp_close_error:
    movq %r13, %rdi
    movl $SYS_CLOSE, %eax
    syscall
.Los_rp_error:
    xorl %eax, %eax
    xorl %edx, %edx
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Internal: read /proc/self/environ and locate NAME=VALUE.
 * rdi = name descriptor; returns rax=value ptr, rdx=value len, r8=found. */
.Los_env_lookup:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq 0(%rdi), %rbx
    movq 8(%rdi), %r12
    leaq .Lproc_environ(%rip), %rdi
    call .Los_read_proc
    testq %rax, %rax
    jz .Los_env_none
    movq %rax, %r13
    movq %rdx, %r14
    xorq %r15, %r15
.Los_env_entry:
    cmpq %r14, %r15
    jae .Los_env_none
    movq %r15, %rcx
.Los_env_end:
    cmpq %r14, %rcx
    jae .Los_env_have_end
    cmpb $0, (%r13,%rcx)
    je .Los_env_have_end
    incq %rcx
    jmp .Los_env_end
.Los_env_have_end:
    movq %rcx, %rax
    subq %r15, %rax
    leaq 1(%r12), %rdx
    cmpq %rdx, %rax
    jb .Los_env_next
    xorq %r8, %r8
    leaq (%r13,%r15), %r9
.Los_env_cmp:
    cmpq %r12, %r8
    jae .Los_env_cmp_done
    movzbl (%r9,%r8), %edx
    movzbl (%rbx,%r8), %esi
    cmpl %esi, %edx
    jne .Los_env_next
    incq %r8
    jmp .Los_env_cmp
.Los_env_cmp_done:
    cmpb $61, (%r9,%r12)
    jne .Los_env_next
    leaq 1(%r9,%r12), %rax
    movq %rcx, %rdx
    subq %r15, %rdx
    subq %r12, %rdx
    decq %rdx
    movl $1, %r8d
    jmp .Los_env_done
.Los_env_next:
    leaq 1(%rcx), %r15
    jmp .Los_env_entry
.Los_env_none:
    xorl %eax, %eax
    xorl %edx, %edx
    xorl %r8d, %r8d
.Los_env_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_os_args_count(void) */
.globl lang_rt_os_args_count
.type lang_rt_os_args_count, @function
lang_rt_os_args_count:
    pushq %rbx
    leaq .Lproc_cmdline(%rip), %rdi
    call .Los_read_proc
    testq %rax, %rax
    jz .Los_argc_zero
    xorq %rcx, %rcx
    xorq %r8, %r8
.Los_argc_loop:
    cmpq %rdx, %rcx
    jae .Los_argc_done
    cmpb $0, (%rax,%rcx)
    jne .Los_argc_next
    incq %r8
.Los_argc_next:
    incq %rcx
    jmp .Los_argc_loop
.Los_argc_done:
    movq %r8, %rax
    popq %rbx
    ret
.Los_argc_zero:
    xorl %eax, %eax
    popq %rbx
    ret
.size lang_rt_os_args_count, .-lang_rt_os_args_count

/* LangRtStrDesc *lang_rt_os_arg(int64_t index) */
.globl lang_rt_os_arg
.type lang_rt_os_arg, @function
lang_rt_os_arg:
    pushq %rbx
    pushq %r12
    pushq %r13
    movslq %edi, %rbx
    testq %rbx, %rbx
    js .Los_arg_empty
    leaq .Lproc_cmdline(%rip), %rdi
    call .Los_read_proc
    testq %rax, %rax
    jz .Los_arg_empty
    movq %rax, %r12
    movq %rdx, %r13
    xorq %rcx, %rcx
    xorq %r8, %r8
.Los_arg_find_start:
    cmpq %rbx, %r8
    je .Los_arg_found
    cmpq %r13, %rcx
    jae .Los_arg_empty
    cmpb $0, (%r12,%rcx)
    jne .Los_arg_skip
    incq %r8
.Los_arg_skip:
    incq %rcx
    jmp .Los_arg_find_start
.Los_arg_found:
    leaq (%r12,%rcx), %rdi
    movq %rcx, %rsi
.Los_arg_len:
    cmpq %r13, %rsi
    jae .Los_arg_have_len
    cmpb $0, (%r12,%rsi)
    je .Los_arg_have_len
    incq %rsi
    jmp .Los_arg_len
.Los_arg_have_len:
    subq %rcx, %rsi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret
.Los_arg_empty:
    xorl %edi, %edi
    xorl %esi, %esi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_arg, .-lang_rt_os_arg

/* LangRtStrDesc *lang_rt_os_env(const LangRtStrDesc *name) */
.globl lang_rt_os_env
.type lang_rt_os_env, @function
lang_rt_os_env:
    pushq %rbx
    pushq %r12
    pushq %r13
    call .Los_env_lookup
    testb %r8b, %r8b
    jz .Los_env_empty
    movq %rax, %rdi
    movq %rdx, %rsi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret
.Los_env_empty:
    xorl %edi, %edi
    xorl %esi, %esi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_env, .-lang_rt_os_env

/* int64_t lang_rt_os_env_exists(const LangRtStrDesc *name) */
.globl lang_rt_os_env_exists
.type lang_rt_os_env_exists, @function
lang_rt_os_env_exists:
    pushq %rbx
    call .Los_env_lookup
    movzbl %r8b, %eax
    popq %rbx
    ret
.size lang_rt_os_env_exists, .-lang_rt_os_env_exists

/* void lang_rt_os_exit(int32_t code) */
.globl lang_rt_os_exit
.type lang_rt_os_exit, @function
lang_rt_os_exit:
    jmp lang_rt_exit
.size lang_rt_os_exit, .-lang_rt_os_exit

/* LangRtStrDesc *lang_rt_os_cwd(void) */
.globl lang_rt_os_cwd
.type lang_rt_os_cwd, @function
lang_rt_os_cwd:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq $4096, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_cwd_empty
    movq %rax, %rbx
    movq %rbx, %rdi
    movq $4096, %rsi
    movl $SYS_GETCWD, %eax
    syscall
    testq %rax, %rax
    jle .Los_cwd_empty
    leaq -1(%rax), %rsi
    movq %rbx, %rdi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret
.Los_cwd_empty:
    xorl %edi, %edi
    xorl %esi, %esi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_cwd, .-lang_rt_os_cwd

/* int64_t lang_rt_os_chdir(const LangRtStrDesc *path) */
.globl lang_rt_os_chdir
.type lang_rt_os_chdir, @function
lang_rt_os_chdir:
    pushq %rbx
    call .Los_cstr_alloc
    movq %rax, %rdi
    movl $SYS_CHDIR, %eax
    syscall
    testq %rax, %rax
    jle .Los_chdir_ret
    xorl %eax, %eax
.Los_chdir_ret:
    popq %rbx
    ret
.size lang_rt_os_chdir, .-lang_rt_os_chdir

/* int64_t lang_rt_os_file_exists(const LangRtStrDesc *path) */
.globl lang_rt_os_file_exists
.type lang_rt_os_file_exists, @function
lang_rt_os_file_exists:
    pushq %rbx
    call .Los_cstr_alloc
    movq %rax, %rdi
    xorl %esi, %esi
    movl $SYS_ACCESS, %eax
    syscall
    testq %rax, %rax
    setz %al
    movzbl %al, %eax
    popq %rbx
    ret
.size lang_rt_os_file_exists, .-lang_rt_os_file_exists

/* LangRtStrDesc *lang_rt_os_file_read(const LangRtStrDesc *path) */
.globl lang_rt_os_file_read
.type lang_rt_os_file_read, @function
lang_rt_os_file_read:
    pushq %rbx
    pushq %r12
    pushq %r13
    call .Los_cstr_alloc
    movq %rax, %rdi
    call .Los_read_proc
    testq %rax, %rax
    jz .Los_fr_empty
    movq %rax, %rdi
    movq %rdx, %rsi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret
.Los_fr_empty:
    xorl %edi, %edi
    xorl %esi, %esi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_file_read, .-lang_rt_os_file_read

/* int64_t lang_rt_os_file_remove(const LangRtStrDesc *path) */
.globl lang_rt_os_file_remove
.type lang_rt_os_file_remove, @function
lang_rt_os_file_remove:
    pushq %rbx
    call .Los_cstr_alloc
    movq %rax, %rdi
    movl $SYS_UNLINK, %eax
    syscall
    testq %rax, %rax
    jle .Los_frm_ret
    xorl %eax, %eax
.Los_frm_ret:
    popq %rbx
    ret
.size lang_rt_os_file_remove, .-lang_rt_os_file_remove

/* int64_t lang_rt_os_file_append(const LangRtStrDesc *path,
 *                                const LangRtStrDesc *data) */
.globl lang_rt_os_file_append
.type lang_rt_os_file_append, @function
lang_rt_os_file_append:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsi, %r15
    call .Los_cstr_alloc
    movq %rax, %r12
    movq $AT_FDCWD, %rdi
    movq %r12, %rsi
    movq $O_WRONLY_CREAT_APPEND, %rdx
    movq $FILE_MODE_0644, %r10
    movl $SYS_OPENAT, %eax
    syscall
    testq %rax, %rax
    js .Los_fa_ret
    movq %rax, %r13
    movq 0(%r15), %r14
    movq 8(%r15), %r15
    xorq %rbx, %rbx
.Los_fa_loop:
    cmpq %r15, %rbx
    jae .Los_fa_done
    movq %r13, %rdi
    leaq (%r14,%rbx), %rsi
    movq %r15, %rdx
    subq %rbx, %rdx
    movl $SYS_WRITE, %eax
    syscall
    testq %rax, %rax
    js .Los_fa_werr
    jz .Los_fa_done
    addq %rax, %rbx
    jmp .Los_fa_loop
.Los_fa_werr:
    cmpq $-4, %rax
    je .Los_fa_loop
    movq %rax, %r12
    movq %r13, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movq %r12, %rax
    jmp .Los_fa_ret
.Los_fa_done:
    movq %r13, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movq %rbx, %rax
.Los_fa_ret:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_file_append, .-lang_rt_os_file_append

/* int64_t lang_rt_os_file_size(const LangRtStrDesc *path) */
.globl lang_rt_os_file_size
.type lang_rt_os_file_size, @function
lang_rt_os_file_size:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    call .Los_cstr_alloc
    movq %rax, %r12
    movq $AT_FDCWD, %rdi
    movq %r12, %rsi
    xorl %edx, %edx
    xorl %r10d, %r10d
    movl $SYS_OPENAT, %eax
    syscall
    testq %rax, %rax
    js .Los_fs_ret
    movq %rax, %rbx
    movq %rbx, %rdi
    xorl %esi, %esi
    movl $2, %edx
    movl $SYS_LSEEK, %eax
    syscall
    movq %rax, %r12
    movq %rbx, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movq %r12, %rax
.Los_fs_ret:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_file_size, .-lang_rt_os_file_size

/* int64_t lang_rt_os_file_copy(const LangRtStrDesc *src,
 *                              const LangRtStrDesc *dst) */
.globl lang_rt_os_file_copy
.type lang_rt_os_file_copy, @function
lang_rt_os_file_copy:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp
    movq %rdi, %r12
    movq %rsi, %r13
    movq %r12, %rdi
    call .Los_cstr_alloc
    movq %rax, %r12
    movq %r13, %rdi
    call .Los_cstr_alloc
    movq %rax, %r13
    movq $AT_FDCWD, %rdi
    movq %r12, %rsi
    xorl %edx, %edx
    xorl %r10d, %r10d
    movl $SYS_OPENAT, %eax
    syscall
    testq %rax, %rax
    js .Los_fc_ret
    movq %rax, %r14
    movq $AT_FDCWD, %rdi
    movq %r13, %rsi
    movq $O_WRONLY_CREAT_TRUNC, %rdx
    movq $FILE_MODE_0644, %r10
    movl $SYS_OPENAT, %eax
    syscall
    testq %rax, %rax
    js .Los_fc_err_src
    movq %rax, %r15
    movq $PROT_BUF_BYTES, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_fc_oom
    movq %rax, %rbx
    xorq %rbp, %rbp
.Los_fc_read:
    movq %r14, %rdi
    movq %rbx, %rsi
    movq $PROT_BUF_BYTES, %rdx
    xorl %eax, %eax
    syscall
    testq %rax, %rax
    js .Los_fc_rerr
    jz .Los_fc_done
    movq %rax, %r8
    xorq %r9, %r9
.Los_fc_write:
    cmpq %r8, %r9
    jae .Los_fc_wrote
    movq %r15, %rdi
    leaq (%rbx,%r9), %rsi
    movq %r8, %rdx
    subq %r9, %rdx
    movl $SYS_WRITE, %eax
    syscall
    testq %rax, %rax
    js .Los_fc_werr
    jz .Los_fc_short
    addq %rax, %r9
    jmp .Los_fc_write
.Los_fc_werr:
    cmpq $-4, %rax
    je .Los_fc_write
    movq %rax, %r12
    jmp .Los_fc_close_both
.Los_fc_short:
    movq $-5, %r12
    jmp .Los_fc_close_both
.Los_fc_wrote:
    addq %r8, %rbp
    jmp .Los_fc_read
.Los_fc_rerr:
    cmpq $-4, %rax
    je .Los_fc_read
    movq %rax, %r12
    jmp .Los_fc_close_both
.Los_fc_oom:
    movq $-12, %r12
    jmp .Los_fc_close_both
.Los_fc_done:
    movq %r14, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    testq %rax, %rax
    js .Los_fc_close_dst
    movq %r15, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    testq %rax, %rax
    js .Los_fc_ret
    movq %rbp, %rax
    jmp .Los_fc_ret
.Los_fc_err_src:
    movq %rax, %r12
    movq %r14, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movq %r12, %rax
    jmp .Los_fc_ret
.Los_fc_close_both:
    movq %r14, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movq %r15, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movq %r12, %rax
    jmp .Los_fc_ret
.Los_fc_close_dst:
    movq %rax, %r12
    movq %r15, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movq %r12, %rax
.Los_fc_ret:
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
.size lang_rt_os_file_copy, .-lang_rt_os_file_copy

/* int64_t lang_rt_os_mkdir(const LangRtStrDesc *path) */
.globl lang_rt_os_mkdir
.type lang_rt_os_mkdir, @function
lang_rt_os_mkdir:
    pushq %rbx
    call .Los_cstr_alloc
    movq %rax, %rdi
    movq $FILE_MODE_0755, %rsi
    movl $SYS_MKDIR, %eax
    syscall
    testq %rax, %rax
    jle .Los_mk_ret
    xorl %eax, %eax
.Los_mk_ret:
    popq %rbx
    ret
.size lang_rt_os_mkdir, .-lang_rt_os_mkdir

/* int64_t lang_rt_os_rmdir(const LangRtStrDesc *path) */
.globl lang_rt_os_rmdir
.type lang_rt_os_rmdir, @function
lang_rt_os_rmdir:
    pushq %rbx
    call .Los_cstr_alloc
    movq %rax, %rdi
    movl $SYS_RMDIR, %eax
    syscall
    testq %rax, %rax
    jle .Los_rmd_ret
    xorl %eax, %eax
.Los_rmd_ret:
    popq %rbx
    ret
.size lang_rt_os_rmdir, .-lang_rt_os_rmdir

/* int64_t lang_rt_os_rename(const LangRtStrDesc *old_path,
 *                           const LangRtStrDesc *new_path) */
.globl lang_rt_os_rename
.type lang_rt_os_rename, @function
lang_rt_os_rename:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    movq %rsi, %r12
    call .Los_cstr_alloc
    movq %rax, %rbx
    movq %r12, %rdi
    call .Los_cstr_alloc
    movq %rbx, %rdi
    movq %rax, %rsi
    movl $SYS_RENAME, %eax
    syscall
    testq %rax, %rax
    jle .Los_rn_ret
    xorl %eax, %eax
.Los_rn_ret:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_rename, .-lang_rt_os_rename

/* int64_t lang_rt_os_dir_exists(const LangRtStrDesc *path) */
.globl lang_rt_os_dir_exists
.type lang_rt_os_dir_exists, @function
lang_rt_os_dir_exists:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    call .Los_cstr_alloc
    movq $AT_FDCWD, %rdi
    movq %rax, %rsi
    movq $O_DIRECTORY_CLOEXEC, %rdx
    xorl %r10d, %r10d
    movl $SYS_OPENAT, %eax
    syscall
    testq %rax, %rax
    js .Los_de_no
    movq %rax, %r12
    movq %r12, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movl $1, %eax
    jmp .Los_de_ret
.Los_de_no:
    xorl %eax, %eax
.Los_de_ret:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_dir_exists, .-lang_rt_os_dir_exists

/* int64_t lang_rt_os_file_write(const LangRtStrDesc *path,
 *                               const LangRtStrDesc *data) */
.globl lang_rt_os_file_write
.type lang_rt_os_file_write, @function
lang_rt_os_file_write:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsi, %r14
    call .Los_cstr_alloc
    movq %rax, %r12
    movq $AT_FDCWD, %rdi
    movq %r12, %rsi
    movq $O_WRONLY_CREAT_TRUNC, %rdx
    movq $FILE_MODE_0644, %r10
    movl $SYS_OPENAT, %eax
    syscall
    testq %rax, %rax
    js .Los_fw_ret
    movq %rax, %r13
    movq 0(%r14), %r15
    movq 8(%r14), %r14
    xorq %rbx, %rbx
.Los_fw_loop:
    cmpq %r14, %rbx
    jae .Los_fw_done
    movq %r13, %rdi
    leaq (%r15,%rbx), %rsi
    movq %r14, %rdx
    subq %rbx, %rdx
    movl $1, %eax
    syscall
    testq %rax, %rax
    js .Los_fw_werr
    jz .Los_fw_done
    addq %rax, %rbx
    jmp .Los_fw_loop
.Los_fw_werr:
    cmpq $-4, %rax
    je .Los_fw_loop
    movq %rax, %r12
    movq %r13, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movq %r12, %rax
    jmp .Los_fw_ret
.Los_fw_done:
    movq %r13, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movq %rbx, %rax
.Los_fw_ret:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_file_write, .-lang_rt_os_file_write

/* int64_t lang_rt_os_wall_time_secs(void) */
.globl lang_rt_os_wall_time_secs
.type lang_rt_os_wall_time_secs, @function
lang_rt_os_wall_time_secs:
    subq $24, %rsp
    xorl %edi, %edi
    movq %rsp, %rsi
    movl $SYS_CLOCK_GETTIME, %eax
    syscall
    testq %rax, %rax
    js .Los_wt_secs_ret
    movq 0(%rsp), %rax
.Los_wt_secs_ret:
    addq $24, %rsp
    ret
.size lang_rt_os_wall_time_secs, .-lang_rt_os_wall_time_secs

/* int64_t lang_rt_os_wall_time_ns(void) */
.globl lang_rt_os_wall_time_ns
.type lang_rt_os_wall_time_ns, @function
lang_rt_os_wall_time_ns:
    subq $24, %rsp
    xorl %edi, %edi
    movq %rsp, %rsi
    movl $SYS_CLOCK_GETTIME, %eax
    syscall
    testq %rax, %rax
    js .Los_wt_ns_ret
    movq 0(%rsp), %rax
    imulq $1000000000, %rax, %rax
    addq 8(%rsp), %rax
.Los_wt_ns_ret:
    addq $24, %rsp
    ret
.size lang_rt_os_wall_time_ns, .-lang_rt_os_wall_time_ns

/* Internal: format a struct stat buffer into the packed 40-byte result
 * layout: i32 status, i32 kind, u32 mode, u32 uid, u32 gid, u32 nlink,
 * i64 size, i64 mtime_sec. rdi = statbuf, rsi = status. */
.Los_stat_emit:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movl $40, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_stat_oom
    movq %rax, %r14
    testq %r13, %r13
    jz .Los_stat_ok
    movl %r13d, 0(%r14)
    movq $0, 4(%r14)
    movq $0, 12(%r14)
    movq $0, 20(%r14)
    movq $0, 28(%r14)
    movl $0, 36(%r14)
    jmp .Los_stat_desc
.Los_stat_ok:
    movl $0, 0(%r14)
    movl 24(%r12), %eax
    movl %eax, %edx
    andl $61440, %edx
    movl $0, %ecx
    cmpl $32768, %edx
    jne .Los_stat_k2
    movl $1, %ecx
    jmp .Los_stat_kdone
.Los_stat_k2:
    cmpl $16384, %edx
    jne .Los_stat_k3
    movl $2, %ecx
    jmp .Los_stat_kdone
.Los_stat_k3:
    cmpl $40960, %edx
    jne .Los_stat_k4
    movl $3, %ecx
    jmp .Los_stat_kdone
.Los_stat_k4:
    cmpl $4096, %edx
    jne .Los_stat_k5
    movl $4, %ecx
    jmp .Los_stat_kdone
.Los_stat_k5:
    cmpl $49152, %edx
    jne .Los_stat_k6
    movl $5, %ecx
    jmp .Los_stat_kdone
.Los_stat_k6:
    cmpl $8192, %edx
    jne .Los_stat_k7
    movl $6, %ecx
    jmp .Los_stat_kdone
.Los_stat_k7:
    cmpl $24576, %edx
    jne .Los_stat_kdone
    movl $7, %ecx
.Los_stat_kdone:
    movl %ecx, 4(%r14)
    andl $4095, %eax
    movl %eax, 8(%r14)
    movl 28(%r12), %eax
    movl %eax, 12(%r14)
    movl 32(%r12), %eax
    movl %eax, 16(%r14)
    movl 16(%r12), %eax
    movl %eax, 20(%r14)
    movq 48(%r12), %rax
    movq %rax, 24(%r14)
    movq 88(%r12), %rax
    movq %rax, 32(%r14)
.Los_stat_desc:
    movq %r14, %rdi
    movq $40, %rsi
    call .Los_make_desc
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Los_stat_oom:
    leaq .Lmsg_oom(%rip), %rdi
    call lang_rt_fatal
    ud2

/* int64_t lang_rt_os_fd_open(const LangRtStrDesc *path, int32_t flags) */
.globl lang_rt_os_fd_open
.type lang_rt_os_fd_open, @function
lang_rt_os_fd_open:
    pushq %rbx
    pushq %r12
    pushq %r13
    movl %esi, %r12d
    movl %r12d, %eax
    andl $0xffffffc0, %eax
    jne .Los_fdo_bad
    movl %r12d, %eax
    andl $3, %eax
    cmpl $1, %eax
    jne .Los_fdo_w
    xorl %edx, %edx
    jmp .Los_fdo_acc
.Los_fdo_w:
    cmpl $2, %eax
    jne .Los_fdo_rw
    movl $O_WRONLY, %edx
    jmp .Los_fdo_acc
.Los_fdo_rw:
    cmpl $3, %eax
    jne .Los_fdo_bad
    movl $O_RDWR, %edx
.Los_fdo_acc:
    orl $O_CLOEXEC, %edx
    testl $4, %r12d
    jz .Los_fdo_nc
    orl $O_CREAT, %edx
.Los_fdo_nc:
    testl $8, %r12d
    jz .Los_fdo_nt
    orl $O_TRUNC, %edx
.Los_fdo_nt:
    testl $16, %r12d
    jz .Los_fdo_na
    orl $O_APPEND, %edx
.Los_fdo_na:
    testl $32, %r12d
    jz .Los_fdo_ne
    orl $O_EXCL, %edx
.Los_fdo_ne:
    movq %rdx, %r13
    call .Los_cstr_alloc
    movq $AT_FDCWD, %rdi
    movq %rax, %rsi
    movq %r13, %rdx
    movq $FILE_MODE_0644, %r10
    movl $SYS_OPENAT, %eax
    syscall
    jmp .Los_fdo_ret
.Los_fdo_bad:
    movq $-22, %rax
.Los_fdo_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_fd_open, .-lang_rt_os_fd_open

/* LangRtStrDesc *lang_rt_os_fd_read(int32_t fd, int32_t count) */
.globl lang_rt_os_fd_read
.type lang_rt_os_fd_read, @function
lang_rt_os_fd_read:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movslq %edi, %r12
    movslq %esi, %r13
    testq %r13, %r13
    js .Los_fdr_bad
    cmpq $FD_READ_MAX, %r13
    jg .Los_fdr_bad
    leaq 4(%r13), %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_fdr_oom
    movq %rax, %r14
.Los_fdr_retry:
    movq %r12, %rdi
    leaq 4(%r14), %rsi
    movq %r13, %rdx
    movl $SYS_READ, %eax
    syscall
    cmpq $-4, %rax
    je .Los_fdr_retry
    testq %rax, %rax
    js .Los_fdr_err
    movl %eax, 0(%r14)
    movq %rax, %r15
    addq $4, %r15
    movq %r14, %rdi
    movq %r15, %rsi
    call .Los_make_desc
    jmp .Los_fdr_ret
.Los_fdr_err:
    movl %eax, 0(%r14)
    movq %r14, %rdi
    movq $4, %rsi
    call .Los_make_desc
    jmp .Los_fdr_ret
.Los_fdr_bad:
    movl $4, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_fdr_oom
    movl $-22, 0(%rax)
    movq %rax, %rdi
    movq $4, %rsi
    call .Los_make_desc
    jmp .Los_fdr_ret
.Los_fdr_oom:
    leaq .Lmsg_oom(%rip), %rdi
    call lang_rt_fatal
    ud2
.Los_fdr_ret:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_fd_read, .-lang_rt_os_fd_read

/* int64_t lang_rt_os_fd_write(int32_t fd, const LangRtStrDesc *data) */
.globl lang_rt_os_fd_write
.type lang_rt_os_fd_write, @function
lang_rt_os_fd_write:
    movslq %edi, %rdi
    movq %rsi, %r8
    movq 0(%r8), %rsi
    movq 8(%r8), %rdx
.Los_fdw_retry:
    movl $SYS_WRITE, %eax
    syscall
    cmpq $-4, %rax
    je .Los_fdw_retry
    ret
.size lang_rt_os_fd_write, .-lang_rt_os_fd_write

/* int64_t lang_rt_os_fd_seek_set/cur/end(int32_t fd, int64_t offset) */
.globl lang_rt_os_fd_seek_set
.type lang_rt_os_fd_seek_set, @function
lang_rt_os_fd_seek_set:
    movslq %edi, %rdi
    movq %rsi, %r8
    xorl %edx, %edx
    jmp .Los_fds_common
.size lang_rt_os_fd_seek_set, .-lang_rt_os_fd_seek_set

.globl lang_rt_os_fd_seek_cur
.type lang_rt_os_fd_seek_cur, @function
lang_rt_os_fd_seek_cur:
    movslq %edi, %rdi
    movq %rsi, %r8
    movl $1, %edx
    jmp .Los_fds_common
.size lang_rt_os_fd_seek_cur, .-lang_rt_os_fd_seek_cur

.globl lang_rt_os_fd_seek_end
.type lang_rt_os_fd_seek_end, @function
lang_rt_os_fd_seek_end:
    movslq %edi, %rdi
    movq %rsi, %r8
    movl $2, %edx
.Los_fds_common:
    movq %r8, %rsi
.Los_fds_retry:
    movl $SYS_LSEEK, %eax
    syscall
    cmpq $-4, %rax
    je .Los_fds_retry
    ret
.size lang_rt_os_fd_seek_end, .-lang_rt_os_fd_seek_end

/* int64_t lang_rt_os_fd_close(int32_t fd) */
.globl lang_rt_os_fd_close
.type lang_rt_os_fd_close, @function
lang_rt_os_fd_close:
    movslq %edi, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    testq %rax, %rax
    js .Los_fdc_ret
    xorl %eax, %eax
.Los_fdc_ret:
    ret
.size lang_rt_os_fd_close, .-lang_rt_os_fd_close

/* LangRtStrDesc *lang_rt_os_fd_stat(int32_t fd) */
.globl lang_rt_os_fd_stat
.type lang_rt_os_fd_stat, @function
lang_rt_os_fd_stat:
    pushq %rbx
    pushq %r12
    subq $152, %rsp
    movslq %edi, %rdi
    movq %rsp, %rsi
    movl $SYS_FSTAT, %eax
    syscall
    movq %rax, %rsi
    movq %rsp, %rdi
    call .Los_stat_emit
    addq $152, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_fd_stat, .-lang_rt_os_fd_stat

/* LangRtStrDesc *lang_rt_os_stat/lstat(const LangRtStrDesc *path) */
.globl lang_rt_os_stat
.type lang_rt_os_stat, @function
lang_rt_os_stat:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $144, %rsp
    call .Los_cstr_alloc
    movq $AT_FDCWD, %rdi
    movq %rax, %rsi
    movq %rsp, %rdx
    xorl %r10d, %r10d
    movl $SYS_NEWFSTATAT, %eax
    syscall
    movq %rax, %rsi
    movq %rsp, %rdi
    call .Los_stat_emit
    addq $144, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_stat, .-lang_rt_os_stat

.globl lang_rt_os_lstat
.type lang_rt_os_lstat, @function
lang_rt_os_lstat:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $144, %rsp
    call .Los_cstr_alloc
    movq $AT_FDCWD, %rdi
    movq %rax, %rsi
    movq %rsp, %rdx
    movq $AT_SYMLINK_NOFOLLOW, %r10
    movl $SYS_NEWFSTATAT, %eax
    syscall
    movq %rax, %rsi
    movq %rsp, %rdi
    call .Los_stat_emit
    addq $144, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_lstat, .-lang_rt_os_lstat

/* int64_t lang_rt_os_fd_truncate(int32_t fd, int64_t size) */
.globl lang_rt_os_fd_truncate
.type lang_rt_os_fd_truncate, @function
lang_rt_os_fd_truncate:
    movslq %edi, %rdi
.Los_fdt_retry:
    movl $SYS_FTRUNCATE, %eax
    syscall
    cmpq $-4, %rax
    je .Los_fdt_retry
    testq %rax, %rax
    js .Los_fdt_ret
    xorl %eax, %eax
.Los_fdt_ret:
    ret
.size lang_rt_os_fd_truncate, .-lang_rt_os_fd_truncate

/* int64_t lang_rt_os_truncate(const LangRtStrDesc *path, int64_t size) */
.globl lang_rt_os_truncate
.type lang_rt_os_truncate, @function
lang_rt_os_truncate:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rsi, %r12
    call .Los_cstr_alloc
    movq %rax, %rdi
    movq %r12, %rsi
.Los_tr_retry:
    movl $SYS_TRUNCATE, %eax
    syscall
    cmpq $-4, %rax
    je .Los_tr_retry
    testq %rax, %rax
    js .Los_tr_ret
    xorl %eax, %eax
.Los_tr_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_truncate, .-lang_rt_os_truncate

/* int64_t lang_rt_os_chmod(const LangRtStrDesc *path, int32_t mode) */
.globl lang_rt_os_chmod
.type lang_rt_os_chmod, @function
lang_rt_os_chmod:
    pushq %rbx
    pushq %r12
    pushq %r13
    movl %esi, %r12d
    call .Los_cstr_alloc
    movq %rax, %rdi
    movl %r12d, %esi
    movl $SYS_CHMOD, %eax
    syscall
    testq %rax, %rax
    js .Los_ch_ret
    xorl %eax, %eax
.Los_ch_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_chmod, .-lang_rt_os_chmod

/* int64_t lang_rt_os_fchmod(int32_t fd, int32_t mode) */
.globl lang_rt_os_fchmod
.type lang_rt_os_fchmod, @function
lang_rt_os_fchmod:
    movslq %edi, %rdi
    movl %esi, %esi
    movl $SYS_FCHMOD, %eax
    syscall
    testq %rax, %rax
    js .Los_fch_ret
    xorl %eax, %eax
.Los_fch_ret:
    ret
.size lang_rt_os_fchmod, .-lang_rt_os_fchmod

/* int64_t lang_rt_os_symlink(const LangRtStrDesc *target,
 *                             const LangRtStrDesc *link_path) */
.globl lang_rt_os_symlink
.type lang_rt_os_symlink, @function
lang_rt_os_symlink:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rsi, %r12
    call .Los_cstr_alloc
    movq %rax, %rbx
    movq %r12, %rdi
    call .Los_cstr_alloc
    movq %rbx, %rdi
    movq %rax, %rsi
    movl $SYS_SYMLINK, %eax
    syscall
    testq %rax, %rax
    js .Los_sym_ret
    xorl %eax, %eax
.Los_sym_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_symlink, .-lang_rt_os_symlink

/* LangRtStrDesc *lang_rt_os_readlink(const LangRtStrDesc *path) */
.globl lang_rt_os_readlink
.type lang_rt_os_readlink, @function
lang_rt_os_readlink:
    pushq %rbx
    pushq %r12
    pushq %r13
    call .Los_cstr_alloc
    movq %rax, %r12
    movl $4100, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_rl_oom
    movq %rax, %rbx
.Los_rl_retry:
    movq %r12, %rdi
    leaq 4(%rbx), %rsi
    movq $4096, %rdx
    movl $SYS_READLINK, %eax
    syscall
    cmpq $-4, %rax
    je .Los_rl_retry
    testq %rax, %rax
    js .Los_rl_err
    movq %rax, %r13
    movl %eax, 0(%rbx)
    movq %rbx, %rdi
    leaq 4(%r13), %rsi
    call .Los_make_desc
    jmp .Los_rl_ret
.Los_rl_err:
    movl %eax, 0(%rbx)
    movq %rbx, %rdi
    movq $4, %rsi
    call .Los_make_desc
    jmp .Los_rl_ret
.Los_rl_oom:
    leaq .Lmsg_oom(%rip), %rdi
    call lang_rt_fatal
    ud2
.Los_rl_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_readlink, .-lang_rt_os_readlink

/* int64_t lang_rt_os_pipe(void) */
.globl lang_rt_os_pipe
.type lang_rt_os_pipe, @function
lang_rt_os_pipe:
    subq $16, %rsp
    leaq 0(%rsp), %rdi
    movq $O_CLOEXEC, %rsi
    movl $SYS_PIPE2, %eax
    syscall
    testq %rax, %rax
    js .Los_pi_ret
    movl 0(%rsp), %eax
    movl 4(%rsp), %edx
    shlq $32, %rax
    orq %rdx, %rax
.Los_pi_ret:
    addq $16, %rsp
    ret
.size lang_rt_os_pipe, .-lang_rt_os_pipe

/* LangRtStrDesc *lang_rt_os_list_dir(const LangRtStrDesc *path) */
.globl lang_rt_os_list_dir
.type lang_rt_os_list_dir, @function
lang_rt_os_list_dir:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $40, %rsp
    call .Los_cstr_alloc
    movq %rax, %rsi
    movq $AT_FDCWD, %rdi
    movq $O_DIRECTORY_CLOEXEC, %rdx
    xorl %r10d, %r10d
    movl $SYS_OPENAT, %eax
    syscall
    testq %rax, %rax
    js .Los_ld_open_err
    movq %rax, %r12
    movl $32768, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_ld_oom
    movq %rax, %r13
    movl $DIR_LIST_MAX, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_ld_oom
    movq %rax, %r14
    movq $4, %r15
.Los_ld_get:
    movq %r12, %rdi
    movq %r13, %rsi
    movq $32768, %rdx
    movl $SYS_GETDENTS64, %eax
    syscall
    cmpq $-4, %rax
    je .Los_ld_get
    testq %rax, %rax
    js .Los_ld_read_err
    jz .Los_ld_done
    movq %rax, %rbx
    movq %r13, %rbp
.Los_ld_rec:
    testq %rbx, %rbx
    jz .Los_ld_get
    cmpq $19, %rbx
    jb .Los_ld_eio
    movzwl 16(%rbp), %ecx
    cmpq $19, %rcx
    jb .Los_ld_eio
    cmpq %rbx, %rcx
    ja .Los_ld_eio
    leaq 19(%rbp), %rdx
    cmpb $46, 0(%rdx)
    jne .Los_ld_copy
    cmpb $0, 1(%rdx)
    je .Los_ld_next
    cmpb $46, 1(%rdx)
    jne .Los_ld_copy
    cmpb $0, 2(%rdx)
    je .Los_ld_next
.Los_ld_copy:
    movq %rcx, %r8
    subq $19, %r8
    xorq %r9, %r9
.Los_ld_scan:
    cmpq %r8, %r9
    jae .Los_ld_eio
    cmpb $0, (%rdx,%r9)
    je .Los_ld_found
    incq %r9
    jmp .Los_ld_scan
.Los_ld_found:
    leaq 1(%r15,%r9), %rax
    cmpq $DIR_LIST_MAX, %rax
    ja .Los_ld_e2big
    xorq %r10, %r10
.Los_ld_cp:
    cmpq %r9, %r10
    jae .Los_ld_cpdone
    movzbl (%rdx,%r10), %eax
    movb %al, (%r14,%r15)
    incq %r15
    incq %r10
    jmp .Los_ld_cp
.Los_ld_cpdone:
    movb $0, (%r14,%r15)
    incq %r15
.Los_ld_next:
    addq %rcx, %rbp
    subq %rcx, %rbx
    jmp .Los_ld_rec
.Los_ld_done:
    movq %r12, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    testq %rax, %rax
    js .Los_ld_close_err
    movl $0, 0(%r14)
    movq %r14, %rdi
    movq %r15, %rsi
    call .Los_make_desc
    jmp .Los_ld_ret
.Los_ld_close_err:
    movl %eax, 0(%r14)
    movq %r14, %rdi
    movq $4, %rsi
    call .Los_make_desc
    jmp .Los_ld_ret
.Los_ld_read_err:
    movq %rax, %rbx
    jmp .Los_ld_fail_close
.Los_ld_eio:
    movq $-5, %rbx
    jmp .Los_ld_fail_close
.Los_ld_e2big:
    movq $-7, %rbx
.Los_ld_fail_close:
    movq %r12, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    movl %ebx, 0(%r14)
    movq %r14, %rdi
    movq $4, %rsi
    call .Los_make_desc
    jmp .Los_ld_ret
.Los_ld_open_err:
    movq %rax, %r12
    movl $4, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_ld_oom
    movl %r12d, 0(%rax)
    movq %rax, %rdi
    movq $4, %rsi
    call .Los_make_desc
    jmp .Los_ld_ret
.Los_ld_oom:
    leaq .Lmsg_oom(%rip), %rdi
    call lang_rt_fatal
    ud2
.Los_ld_ret:
    addq $40, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
.size lang_rt_os_list_dir, .-lang_rt_os_list_dir

/* LangRtStrDesc *lang_rt_os_env_raw(void) */
.globl lang_rt_os_env_raw
.type lang_rt_os_env_raw, @function
lang_rt_os_env_raw:
    pushq %rbx
    pushq %r12
    pushq %r13
    leaq .Lproc_environ(%rip), %rdi
    call .Los_read_proc
    testq %rax, %rax
    jz .Los_er_empty
    movq %rax, %rdi
    movq %rdx, %rsi
    call .Los_make_desc
    jmp .Los_er_ret
.Los_er_empty:
    xorl %edi, %edi
    xorl %esi, %esi
    call .Los_make_desc
.Los_er_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_env_raw, .-lang_rt_os_env_raw

/* int64_t lang_rt_os_spawn(const LangRtStrDesc *path,
 *                           const LangRtStrDesc *args) */
.globl lang_rt_os_spawn
.type lang_rt_os_spawn, @function
lang_rt_os_spawn:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq 8(%r13), %rbx
    movq $4294967280, %rax
    cmpq %rax, %rbx
    ja .Los_sp_bad
    leaq 28(%rbx), %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_sp_oom
    movq %rax, %r14
    movl $-1, 0(%r14)
    movl $-1, 4(%r14)
    movl $-1, 8(%r14)
    movl $0, 12(%r14)
    movl %ebx, 16(%r14)
    movl $0, 20(%r14)
    movl $0, 24(%r14)
    testq %rbx, %rbx
    jz .Los_sp_copy_done
    movq %r14, %rdi
    addq $28, %rdi
    movq 0(%r13), %rsi
    movq %rbx, %rdx
    call lang_rt_memcpy
.Los_sp_copy_done:
    movl $16, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Los_sp_oom
    movq %r14, 0(%rax)
    leaq 28(%rbx), %rcx
    movq %rcx, 8(%rax)
    movq %rax, %rsi
    movq %r12, %rdi
    call lang_rt_os_spawn_ex
    jmp .Los_sp_ret
.Los_sp_bad:
    movq $-22, %rax
    jmp .Los_sp_ret
.Los_sp_oom:
    movq $-12, %rax
.Los_sp_ret:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_spawn, .-lang_rt_os_spawn

/* int64_t lang_rt_os_spawn_ex(const LangRtStrDesc *path,
 *                              const LangRtStrDesc *spec) */
.globl lang_rt_os_spawn_ex
.type lang_rt_os_spawn_ex, @function
lang_rt_os_spawn_ex:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $264, %rsp
    movq %rdi, %r12
    movq %rsi, %r13
    movq $0, 48(%rsp)
    movq $0, 56(%rsp)
    movq $0, 64(%rsp)
    movq $0, 72(%rsp)
    movq $0, 80(%rsp)
    movq 8(%r13), %r15
    cmpq $28, %r15
    jb .Lse_einval
    movq 0(%r13), %r14
    movq %r14, 8(%rsp)
    movq %r15, 16(%rsp)
    movslq 0(%r14), %rax
    movq %rax, 24(%rsp)
    movslq 4(%r14), %rax
    movq %rax, 32(%rsp)
    movslq 8(%r14), %rax
    movq %rax, 40(%rsp)
    movl 12(%r14), %eax
    movq %rax, 88(%rsp)
    movl 16(%r14), %eax
    movq %rax, 104(%rsp)
    movl 20(%r14), %eax
    movq %rax, 96(%rsp)
    movl 24(%r14), %eax
    cmpq $1, %rax
    ja .Lse_einval
    movq %rax, 112(%rsp)
    movq 24(%rsp), %rax
    cmpq $-1, %rax
    jl .Lse_einval
    movq 32(%rsp), %rax
    cmpq $-1, %rax
    jl .Lse_einval
    movq 40(%rsp), %rax
    cmpq $-1, %rax
    jl .Lse_einval
    movq 88(%rsp), %rax
    addq 96(%rsp), %rax
    addq 104(%rsp), %rax
    addq $28, %rax
    cmpq %r15, %rax
    jne .Lse_einval
    movq %r12, %rdi
    call .Los_cstr_alloc
    movq %rax, 0(%rsp)
    movq $28, %rax
    movq %rax, 144(%rsp)
    cmpq $0, 88(%rsp)
    je .Lse_no_cwd
    movq 8(%rsp), %rsi
    addq 144(%rsp), %rsi
    movq 88(%rsp), %rcx
    xorq %rdx, %rdx
.Lse_cwd_v:
    cmpq %rcx, %rdx
    jae .Lse_cwd_vok
    cmpb $0, (%rsi,%rdx)
    je .Lse_einval
    incq %rdx
    jmp .Lse_cwd_v
.Lse_cwd_vok:
    leaq 1(%rcx), %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lse_oom
    movq %rax, 48(%rsp)
    movq %rax, %rdi
    movq 8(%rsp), %rsi
    addq 144(%rsp), %rsi
    movq 88(%rsp), %rdx
    call lang_rt_memcpy
    movq 48(%rsp), %rax
    movq 88(%rsp), %rcx
    movb $0, (%rax,%rcx)
    movq 88(%rsp), %rax
    addq %rax, 144(%rsp)
.Lse_no_cwd:
    cmpq $1, 112(%rsp)
    jne .Lse_env_inherit
    movq 96(%rsp), %rdi
    incq %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lse_oom
    movq %rax, 56(%rsp)
    movq 96(%rsp), %rdx
    testq %rdx, %rdx
    jz .Lse_env_present_nocp
    movq %rax, %rdi
    movq 8(%rsp), %rsi
    addq 144(%rsp), %rsi
    call lang_rt_memcpy
.Lse_env_present_nocp:
    movq 56(%rsp), %rax
    movq 96(%rsp), %rcx
    movb $0, (%rax,%rcx)
    movq 96(%rsp), %rax
    movq %rax, 160(%rsp)
    jmp .Lse_env_build
.Lse_env_inherit:
    leaq .Lproc_environ(%rip), %rdi
    call .Los_read_proc
    testq %rax, %rax
    jnz .Lse_env_have
    movl $1, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lse_oom
    movb $0, (%rax)
    movq %rax, 56(%rsp)
    movq $0, 160(%rsp)
    jmp .Lse_env_build
.Lse_env_have:
    movq %rdx, %rcx
    cmpq $262144, %rcx
    jb .Lse_env_fit
    movq $262143, %rcx
.Lse_env_fit:
    movq %rax, 56(%rsp)
    movq %rcx, 160(%rsp)
    movb $0, (%rax,%rcx)
.Lse_env_build:
    movq 56(%rsp), %rdi
    movq 160(%rsp), %rsi
    xorq %rdx, %rdx
    xorq %rcx, %rcx
.Lse_eb_loop:
    cmpq %rsi, %rdx
    jae .Lse_eb_counted
    cmpb $0, (%rdi,%rdx)
    jne .Lse_eb_entry
    incq %rdx
    jmp .Lse_eb_loop
.Lse_eb_entry:
    movq %rdx, %r8
    xorq %r9, %r9
.Lse_eb_scan:
    cmpq %rsi, %rdx
    jae .Lse_eb_end
    cmpb $0, (%rdi,%rdx)
    je .Lse_eb_end
    cmpb $61, (%rdi,%rdx)
    jne .Lse_eb_nextc
    cmpq %r8, %rdx
    jne .Lse_eb_has_eq
    cmpq $1, 112(%rsp)
    je .Lse_einval
    jmp .Lse_eb_nextc
.Lse_eb_has_eq:
    movq $1, %r9
.Lse_eb_nextc:
    incq %rdx
    jmp .Lse_eb_scan
.Lse_eb_end:
    testq %r9, %r9
    jnz .Lse_eb_ok
    cmpq $1, 112(%rsp)
    je .Lse_einval
.Lse_eb_ok:
    incq %rcx
    cmpq %rsi, %rdx
    jae .Lse_eb_loop
    incq %rdx
    jmp .Lse_eb_loop
.Lse_eb_counted:
    movq %rcx, 152(%rsp)
    leaq 1(%rcx), %rdi
    shlq $3, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lse_oom
    movq %rax, 64(%rsp)
    movq 56(%rsp), %rdi
    movq 160(%rsp), %rsi
    xorq %rdx, %rdx
    xorq %rcx, %rcx
    movq 64(%rsp), %r8
.Lse_ef_loop:
    cmpq %rsi, %rdx
    jae .Lse_ef_done
    cmpb $0, (%rdi,%rdx)
    jne .Lse_ef_entry
    incq %rdx
    jmp .Lse_ef_loop
.Lse_ef_entry:
    leaq (%rdi,%rdx), %rax
    movq %rax, (%r8,%rcx,8)
    incq %rcx
.Lse_ef_scan:
    cmpq %rsi, %rdx
    jae .Lse_ef_done
    cmpb $0, (%rdi,%rdx)
    je .Lse_ef_nul
    incq %rdx
    jmp .Lse_ef_scan
.Lse_ef_nul:
    incq %rdx
    jmp .Lse_ef_loop
.Lse_ef_done:
    movq $0, (%r8,%rcx,8)
    movq 96(%rsp), %rax
    addq %rax, 144(%rsp)
    movq 104(%rsp), %rdi
    incq %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lse_oom
    movq %rax, 80(%rsp)
    movq 104(%rsp), %rdx
    testq %rdx, %rdx
    jz .Lse_args_nocp
    movq %rax, %rdi
    movq 8(%rsp), %rsi
    addq 144(%rsp), %rsi
    call lang_rt_memcpy
.Lse_args_nocp:
    movq 80(%rsp), %rax
    movq 104(%rsp), %rcx
    movb $0, (%rax,%rcx)
    movq 80(%rsp), %rdi
    movq 104(%rsp), %rsi
    xorq %rdx, %rdx
    movq $1, %rcx
.Lse_ac_loop:
    cmpq %rsi, %rdx
    jae .Lse_ac_done
    incq %rcx
.Lse_ac_scan:
    cmpq %rsi, %rdx
    jae .Lse_ac_done
    cmpb $0, (%rdi,%rdx)
    je .Lse_ac_nul
    incq %rdx
    jmp .Lse_ac_scan
.Lse_ac_nul:
    incq %rdx
    jmp .Lse_ac_loop
.Lse_ac_done:
    leaq 1(%rcx), %rdi
    shlq $3, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lse_oom
    movq %rax, 72(%rsp)
    movq 0(%rsp), %r8
    movq %r8, 0(%rax)
    movq 80(%rsp), %rdi
    movq 104(%rsp), %rsi
    xorq %rdx, %rdx
    movq $1, %rcx
.Lse_af_loop:
    cmpq %rsi, %rdx
    jae .Lse_af_done
    leaq (%rdi,%rdx), %r8
    movq 72(%rsp), %r9
    movq %r8, (%r9,%rcx,8)
    incq %rcx
.Lse_af_scan:
    cmpq %rsi, %rdx
    jae .Lse_af_done
    cmpb $0, (%rdi,%rdx)
    je .Lse_af_nul
    incq %rdx
    jmp .Lse_af_scan
.Lse_af_nul:
    incq %rdx
    jmp .Lse_af_loop
.Lse_af_done:
    movq 72(%rsp), %r9
    movq $0, (%r9,%rcx,8)
    leaq 120(%rsp), %rdi
    movq $O_CLOEXEC, %rsi
    movl $SYS_PIPE2, %eax
    syscall
    testq %rax, %rax
    js .Lse_ret
    movl 120(%rsp), %edx
    movl 124(%rsp), %ecx
    movq 24(%rsp), %rax
    cmpq $0, %rax
    jl .Lse_chk2
    cmpl %edx, %eax
    je .Lse_collide
    cmpl %ecx, %eax
    je .Lse_collide
.Lse_chk2:
    movq 32(%rsp), %rax
    cmpq $0, %rax
    jl .Lse_chk3
    cmpl %edx, %eax
    je .Lse_collide
    cmpl %ecx, %eax
    je .Lse_collide
.Lse_chk3:
    movq 40(%rsp), %rax
    cmpq $0, %rax
    jl .Lse_chk_done
    cmpl %edx, %eax
    je .Lse_collide
    cmpl %ecx, %eax
    je .Lse_collide
    jmp .Lse_chk_done
.Lse_collide:
    movl 120(%rsp), %edi
    movl $SYS_CLOSE, %eax
    syscall
    movl 124(%rsp), %edi
    movl $SYS_CLOSE, %eax
    syscall
    movq $-9, %rax
    jmp .Lse_ret
.Lse_chk_done:
    movl $SYS_FORK, %eax
    syscall
    testq %rax, %rax
    js .Lse_fork_err
    jz .Lse_child
    movq %rax, 128(%rsp)
    movl 124(%rsp), %edi
    movl $SYS_CLOSE, %eax
    syscall
.Lse_read_retry:
    movl 120(%rsp), %edi
    leaq 136(%rsp), %rsi
    movq $4, %rdx
    xorl %eax, %eax
    syscall
    cmpq $-4, %rax
    je .Lse_read_retry
    movq %rax, %r12
    movl 120(%rsp), %edi
    movl $SYS_CLOSE, %eax
    syscall
    cmpq $4, %r12
    je .Lse_child_failed
    testq %r12, %r12
    js .Lse_read_failed
    movq 128(%rsp), %rax
    jmp .Lse_ret
.Lse_child_failed:
    movl 136(%rsp), %r12d
    movq 128(%rsp), %rdi
    leaq 136(%rsp), %rsi
    xorl %edx, %edx
    xorl %r10d, %r10d
    movl $SYS_WAIT4, %eax
    syscall
    negl %r12d
    movslq %r12d, %rax
    jmp .Lse_ret
.Lse_read_failed:
    movq 128(%rsp), %rdi
    leaq 136(%rsp), %rsi
    xorl %edx, %edx
    xorl %r10d, %r10d
    movl $SYS_WAIT4, %eax
    syscall
    movq %r12, %rax
    jmp .Lse_ret
.Lse_fork_err:
    movq %rax, %r12
    movl 120(%rsp), %edi
    movl $SYS_CLOSE, %eax
    syscall
    movl 124(%rsp), %edi
    movl $SYS_CLOSE, %eax
    syscall
    movq %r12, %rax
    jmp .Lse_ret
.Lse_child:
    movl 120(%rsp), %edi
    movl $SYS_CLOSE, %eax
    syscall
    movq 48(%rsp), %rdi
    testq %rdi, %rdi
    jz .Lse_child_redir
    movl $SYS_CHDIR, %eax
    syscall
    testq %rax, %rax
    js .Lse_child_fail
.Lse_child_redir:
    movq 24(%rsp), %rdi
    cmpq $0, %rdi
    jl .Lse_child_stdout
    xorq %rsi, %rsi
    movl $SYS_DUP2, %eax
    syscall
    testq %rax, %rax
    js .Lse_child_fail
.Lse_child_stdout:
    movq 32(%rsp), %rdi
    cmpq $0, %rdi
    jl .Lse_child_stderr
    movq $1, %rsi
    movl $SYS_DUP2, %eax
    syscall
    testq %rax, %rax
    js .Lse_child_fail
.Lse_child_stderr:
    movq 40(%rsp), %rdi
    cmpq $0, %rdi
    jl .Lse_child_exec
    movq $2, %rsi
    movl $SYS_DUP2, %eax
    syscall
    testq %rax, %rax
    js .Lse_child_fail
.Lse_child_exec:
    movq 0(%rsp), %rdi
    movq 72(%rsp), %rsi
    movq 64(%rsp), %rdx
    movl $SYS_EXECVE, %eax
    syscall
.Lse_child_fail:
    negl %eax
    movl %eax, 136(%rsp)
    movl 124(%rsp), %edi
    leaq 136(%rsp), %rsi
    movq $4, %rdx
    movl $SYS_WRITE, %eax
    syscall
    movl 124(%rsp), %edi
    movl $SYS_CLOSE, %eax
    syscall
    movl $127, %edi
    movl $SYS_EXIT_GROUP, %eax
    syscall
    ud2
.Lse_einval:
    movq $-22, %rax
    jmp .Lse_ret
.Lse_oom:
    movq $-12, %rax
.Lse_ret:
    addq $264, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
.size lang_rt_os_spawn_ex, .-lang_rt_os_spawn_ex

/* ---------------------------------------------------------------------- */
/* IPv4 numeric socket surface (AF_INET only, nonblocking, close-on-exec, */
/* SO_REUSEADDR; bounded timeouts).                                       */
/* ---------------------------------------------------------------------- */

/* Internal: allocator failure path for network helpers. */
.Lnet_desc_oom:
    leaq .Lmsg_oom(%rip), %rdi
    call lang_rt_fatal
    ud2

/* Internal: build a 4-byte status descriptor. edi = status -> rax = desc. */
.Lnet_err_desc:
    pushq %rbx
    pushq %r12
    pushq %r13
    movl %edi, %ebx
    movl $4, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lnet_desc_oom
    movl %ebx, 0(%rax)
    movq %rax, %rdi
    movq $4, %rsi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Internal: monotonic deadline for timeout_ms in edi -> rax = deadline ns. */
.Lnet_deadline:
    subq $40, %rsp
    movl %edi, 16(%rsp)
    movl $1, %edi
    leaq 0(%rsp), %rsi
    movl $SYS_CLOCK_GETTIME, %eax
    syscall
    testq %rax, %rax
    js .Lnd_ret
    movq 0(%rsp), %rax
    imulq $1000000000, %rax, %rax
    addq 8(%rsp), %rax
    movl 16(%rsp), %ecx
    imulq $1000000, %rcx, %rcx
    addq %rcx, %rax
.Lnd_ret:
    addq $40, %rsp
    ret

/* Internal: wait for events on fd until deadline.
 * edi = fd, esi = events, rdx = deadline_ns.
 * Returns rax = 0 ready, -ETIMEDOUT on expiry, or negative errno. */
.Lnet_wait_fd:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $32, %rsp
    movslq %edi, %rbx
    testq %rbx, %rbx
    js .Lnf_bad
    movl %esi, %r12d
    movq %rdx, %r13
.Lnf_loop:
    movl $1, %edi
    leaq 16(%rsp), %rsi
    movl $SYS_CLOCK_GETTIME, %eax
    syscall
    testq %rax, %rax
    js .Lnf_ret
    movq 16(%rsp), %rax
    imulq $1000000000, %rax, %rax
    addq 24(%rsp), %rax
    movq %r13, %rcx
    subq %rax, %rcx
    js .Lnf_timeout
    addq $999999, %rcx
    movq %rcx, %rax
    xorl %edx, %edx
    movl $1000000, %r14d
    divq %r14
    movl %eax, %edx
    movl %ebx, 0(%rsp)
    movw %r12w, 4(%rsp)
    movw $0, 6(%rsp)
    leaq 0(%rsp), %rdi
    movl $1, %esi
    movl $SYS_NET_POLL, %eax
    syscall
    testq %rax, %rax
    jg .Lnf_ready
    jz .Lnf_timeout
    cmpq $-NET_EINTR, %rax
    je .Lnf_loop
    jmp .Lnf_ret
.Lnf_ready:
    xorl %eax, %eax
    jmp .Lnf_ret
.Lnf_timeout:
    movq $-NET_ETIMEDOUT, %rax
    jmp .Lnf_ret
.Lnf_bad:
    movq $-NET_EBADF, %rax
.Lnf_ret:
    addq $32, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_os_net_socket(int32_t kind) */
.globl lang_rt_os_net_socket
.type lang_rt_os_net_socket, @function
lang_rt_os_net_socket:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $16, %rsp
    movl %edi, %r12d
    cmpl $1, %r12d
    je .Lns_tcp
    cmpl $2, %r12d
    jne .Lns_bad
    movl $NET_SOCK_DGRAM, %ebx
    jmp .Lns_mk
.Lns_tcp:
    movl $NET_SOCK_STREAM, %ebx
.Lns_mk:
    orl $NET_SOCK_FLAGS, %ebx
    movl $NET_AF_INET, %edi
    movl %ebx, %esi
    xorl %edx, %edx
    movl $SYS_NET_SOCKET, %eax
    syscall
    testq %rax, %rax
    js .Lns_ret
    movq %rax, %rbx
    movl $1, 0(%rsp)
    movl %ebx, %edi
    movl $NET_SOL_SOCKET, %esi
    movl $NET_SO_REUSEADDR, %edx
    leaq 0(%rsp), %r10
    movl $4, %r8d
    movl $SYS_NET_SETSOCKOPT, %eax
    syscall
    testq %rax, %rax
    js .Lns_setfail
    movq %rbx, %rax
    jmp .Lns_ret
.Lns_setfail:
    movq %rax, %r12
    movl %ebx, %edi
    movl $SYS_CLOSE, %eax
    syscall
    movq %r12, %rax
    jmp .Lns_ret
.Lns_bad:
    movq $-NET_EINVAL, %rax
.Lns_ret:
    addq $16, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_socket, .-lang_rt_os_net_socket

/* int64_t lang_rt_os_net_bind(int32_t fd, int64_t spec) */
.globl lang_rt_os_net_bind
.type lang_rt_os_net_bind, @function
lang_rt_os_net_bind:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $16, %rsp
    movl %edi, %ebx
    movq %rsi, %rax
    movq %rax, %rcx
    shrq $48, %rcx
    jne .Lnb_bad
    testq %rax, %rax
    js .Lnb_bad
    movq $0, 0(%rsp)
    movq $0, 8(%rsp)
    movw $NET_AF_INET, 0(%rsp)
    movl %eax, %ecx
    andl $65535, %ecx
    rolw $8, %cx
    movw %cx, 2(%rsp)
    shrq $16, %rax
    bswapl %eax
    movl %eax, 4(%rsp)
    movl %ebx, %edi
    leaq 0(%rsp), %rsi
    movl $16, %edx
    movl $SYS_NET_BIND, %eax
    syscall
    jmp .Lnb_ret
.Lnb_bad:
    movq $-NET_EINVAL, %rax
.Lnb_ret:
    addq $16, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_bind, .-lang_rt_os_net_bind

/* int64_t lang_rt_os_net_listen(int32_t fd, int32_t backlog) */
.globl lang_rt_os_net_listen
.type lang_rt_os_net_listen, @function
lang_rt_os_net_listen:
    cmpl $0, %esi
    jl .Lnl_bad
    cmpl $128, %esi
    jg .Lnl_bad
    movslq %edi, %rdi
    movslq %esi, %rsi
    movl $SYS_NET_LISTEN, %eax
    syscall
    ret
.Lnl_bad:
    movq $-NET_EINVAL, %rax
    ret
.size lang_rt_os_net_listen, .-lang_rt_os_net_listen

/* int64_t lang_rt_os_net_accept(int32_t fd, int32_t timeout_ms) */
.globl lang_rt_os_net_accept
.type lang_rt_os_net_accept, @function
lang_rt_os_net_accept:
    pushq %rbx
    pushq %r12
    pushq %r13
    movslq %edi, %rbx
    movl %esi, %r13d
    cmpl $0, %r13d
    jl .Lnac_bad
    cmpl $NET_TIMEOUT_MAX, %r13d
    jg .Lnac_bad
    movl %r13d, %edi
    call .Lnet_deadline
    testq %rax, %rax
    js .Lnac_ret
    movq %rax, %r12
.Lnac_loop:
    movl %ebx, %edi
    movl $NET_POLLIN, %esi
    movq %r12, %rdx
    call .Lnet_wait_fd
    testq %rax, %rax
    js .Lnac_ret
    movl %ebx, %edi
    xorl %esi, %esi
    xorl %edx, %edx
    movl $NET_SOCK_FLAGS, %r10d
    movl $SYS_NET_ACCEPT4, %eax
    syscall
    cmpq $-NET_EAGAIN, %rax
    je .Lnac_loop
    cmpq $-NET_EINTR, %rax
    je .Lnac_loop
    jmp .Lnac_ret
.Lnac_bad:
    movq $-NET_EINVAL, %rax
.Lnac_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_accept, .-lang_rt_os_net_accept

/* int64_t lang_rt_os_net_connect(int32_t fd, int64_t spec) */
.globl lang_rt_os_net_connect
.type lang_rt_os_net_connect, @function
lang_rt_os_net_connect:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $32, %rsp
    movslq %edi, %rbx
    movq %rsi, %r13
    movq %r13, %rax
    shrq $48, %rax
    movl %eax, %edi
    call .Lnet_deadline
    testq %rax, %rax
    js .Lnc_ret
    movq %rax, %r12
    movq $0, 0(%rsp)
    movq $0, 8(%rsp)
    movw $NET_AF_INET, 0(%rsp)
    movl %r13d, %ecx
    andl $65535, %ecx
    rolw $8, %cx
    movw %cx, 2(%rsp)
    movq %r13, %rax
    shrq $16, %rax
    bswapl %eax
    movl %eax, 4(%rsp)
    movl %ebx, %edi
    leaq 0(%rsp), %rsi
    movl $16, %edx
    movl $SYS_NET_CONNECT, %eax
    syscall
    testq %rax, %rax
    jz .Lnc_ok
    cmpq $-NET_EINPROGRESS, %rax
    jne .Lnc_ret
.Lnc_wait:
    movl %ebx, %edi
    movl $NET_POLLOUT, %esi
    movq %r12, %rdx
    call .Lnet_wait_fd
    testq %rax, %rax
    js .Lnc_ret
    movl $0, 16(%rsp)
    movl $4, 20(%rsp)
    movl %ebx, %edi
    movl $NET_SOL_SOCKET, %esi
    movl $NET_SO_ERROR, %edx
    leaq 16(%rsp), %r10
    leaq 20(%rsp), %r8
    movl $SYS_NET_GETSOCKOPT, %eax
    syscall
    testq %rax, %rax
    js .Lnc_ret
    movslq 16(%rsp), %rax
    testq %rax, %rax
    jz .Lnc_ok
    negq %rax
    jmp .Lnc_ret
.Lnc_ok:
    xorl %eax, %eax
.Lnc_ret:
    addq $32, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_connect, .-lang_rt_os_net_connect

/* int64_t lang_rt_os_net_send(int32_t fd, const LangRtStrDesc *spec) */
.globl lang_rt_os_net_send
.type lang_rt_os_net_send, @function
lang_rt_os_net_send:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movslq %edi, %rbx
    movq %rsi, %rax
    testq %rax, %rax
    jz .Lnsd_bad
    movq 0(%rax), %r12
    movq 8(%rax), %r13
    cmpq $4, %r13
    jb .Lnsd_bad
    movl 0(%r12), %edi
    cmpl $0, %edi
    jl .Lnsd_bad
    cmpl $NET_TIMEOUT_MAX, %edi
    jg .Lnsd_bad
    subq $4, %r13
    cmpq $NET_IO_MAX, %r13
    jg .Lnsd_big
    call .Lnet_deadline
    testq %rax, %rax
    js .Lnsd_ret
    movq %rax, %r14
.Lnsd_loop:
    movl %ebx, %edi
    movl $NET_POLLOUT, %esi
    movq %r14, %rdx
    call .Lnet_wait_fd
    testq %rax, %rax
    js .Lnsd_ret
    movl %ebx, %edi
    leaq 4(%r12), %rsi
    movq %r13, %rdx
    movl $NET_MSG_NOSIGNAL, %r10d
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_NET_SENDTO, %eax
    syscall
    cmpq $-NET_EAGAIN, %rax
    je .Lnsd_loop
    cmpq $-NET_EINTR, %rax
    je .Lnsd_loop
    jmp .Lnsd_ret
.Lnsd_bad:
    movq $-NET_EINVAL, %rax
    jmp .Lnsd_ret
.Lnsd_big:
    movq $-NET_E2BIG, %rax
.Lnsd_ret:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_send, .-lang_rt_os_net_send

/* LangRtStrDesc *lang_rt_os_net_recv(int32_t fd, const LangRtStrDesc *spec)
 * Success returns payload bytes directly (length n, 0 on EOF); errors return
 * a zeroed string of length max_bytes + 4 with the i32 errno at offset 0. */
.globl lang_rt_os_net_recv
.type lang_rt_os_net_recv, @function
lang_rt_os_net_recv:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movslq %edi, %rbx
    movq %rsi, %rax
    testq %rax, %rax
    jz .Lrvc_bad
    movq 0(%rax), %r12
    movq 8(%rax), %r13
    cmpq $8, %r13
    jne .Lrvc_bad
    movl 0(%r12), %edi
    cmpl $0, %edi
    jl .Lrvc_bad
    cmpl $NET_TIMEOUT_MAX, %edi
    jg .Lrvc_bad
    movl 4(%r12), %eax
    cmpl $1, %eax
    jl .Lrvc_bad
    cmpl $NET_IO_MAX, %eax
    jg .Lrvc_big
    movslq %eax, %r13
    call .Lnet_deadline
    testq %rax, %rax
    js .Lrvc_err
    movq %rax, %r14
    movq %r13, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lnet_desc_oom
    movq %rax, %r15
.Lrvc_loop:
    movl %ebx, %edi
    movl $NET_POLLIN, %esi
    movq %r14, %rdx
    call .Lnet_wait_fd
    testq %rax, %rax
    js .Lrvc_err
    movl %ebx, %edi
    movq %r15, %rsi
    movq %r13, %rdx
    xorl %r10d, %r10d
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_NET_RECVFROM, %eax
    syscall
    testq %rax, %rax
    js .Lrvc_sys_err
    movq %rax, %rsi
    movq %r15, %rdi
    call .Los_make_desc
    jmp .Lrvc_ret
.Lrvc_sys_err:
    cmpq $-NET_EINTR, %rax
    je .Lrvc_loop
    cmpq $-NET_EAGAIN, %rax
    je .Lrvc_loop
.Lrvc_err:
    movl %eax, %r12d
    leaq 4(%r13), %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lnet_desc_oom
    movq %rax, %r15
    movq %r15, %rdi
    leaq 4(%r13), %rcx
    xorl %eax, %eax
    cld
    rep stosb
    movl %r12d, 0(%r15)
    movq %r15, %rdi
    leaq 4(%r13), %rsi
    call .Los_make_desc
    jmp .Lrvc_ret
.Lrvc_bad:
    movq $NET_IO_MAX, %r13
    movl $-NET_EINVAL, %eax
    jmp .Lrvc_err
.Lrvc_big:
    movq $NET_IO_MAX, %r13
    movl $-NET_E2BIG, %eax
    jmp .Lrvc_err
.Lrvc_ret:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_recv, .-lang_rt_os_net_recv

/* int64_t lang_rt_os_net_sendto(int32_t fd, const LangRtStrDesc *spec) */
.globl lang_rt_os_net_sendto
.type lang_rt_os_net_sendto, @function
lang_rt_os_net_sendto:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $16, %rsp
    movslq %edi, %rbx
    movq %rsi, %rax
    testq %rax, %rax
    jz .Lnto_bad
    movq 0(%rax), %r12
    movq 8(%rax), %r13
    cmpq $12, %r13
    jb .Lnto_bad
    movl 0(%r12), %edi
    cmpl $0, %edi
    jl .Lnto_bad
    cmpl $NET_TIMEOUT_MAX, %edi
    jg .Lnto_bad
    movl 4(%r12), %eax
    cmpl $0, %eax
    jl .Lnto_bad
    cmpl $65535, %eax
    jg .Lnto_bad
    subq $12, %r13
    cmpq $NET_IO_MAX, %r13
    jg .Lnto_big
    movq $0, 0(%rsp)
    movq $0, 8(%rsp)
    movw $NET_AF_INET, 0(%rsp)
    rolw $8, %ax
    movw %ax, 2(%rsp)
    movl 8(%r12), %edx
    bswapl %edx
    movl %edx, 4(%rsp)
    call .Lnet_deadline
    testq %rax, %rax
    js .Lnto_ret
    movq %rax, %r14
.Lnto_loop:
    movl %ebx, %edi
    movl $NET_POLLOUT, %esi
    movq %r14, %rdx
    call .Lnet_wait_fd
    testq %rax, %rax
    js .Lnto_ret
    movl %ebx, %edi
    leaq 12(%r12), %rsi
    movq %r13, %rdx
    movl $NET_MSG_NOSIGNAL, %r10d
    leaq 0(%rsp), %r8
    movl $16, %r9d
    movl $SYS_NET_SENDTO, %eax
    syscall
    cmpq $-NET_EAGAIN, %rax
    je .Lnto_loop
    cmpq $-NET_EINTR, %rax
    je .Lnto_loop
    jmp .Lnto_ret
.Lnto_bad:
    movq $-NET_EINVAL, %rax
    jmp .Lnto_ret
.Lnto_big:
    movq $-NET_E2BIG, %rax
.Lnto_ret:
    addq $16, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_sendto, .-lang_rt_os_net_sendto

/* LangRtStrDesc *lang_rt_os_net_recvfrom(int32_t fd, const LangRtStrDesc *spec) */
.globl lang_rt_os_net_recvfrom
.type lang_rt_os_net_recvfrom, @function
lang_rt_os_net_recvfrom:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $32, %rsp
    movslq %edi, %rbx
    movq %rsi, %rax
    testq %rax, %rax
    jz .Lrqf_bad
    movq 0(%rax), %r12
    movq 8(%rax), %r13
    cmpq $8, %r13
    jne .Lrqf_bad
    movl 0(%r12), %edi
    cmpl $0, %edi
    jl .Lrqf_bad
    cmpl $NET_TIMEOUT_MAX, %edi
    jg .Lrqf_bad
    movl 4(%r12), %eax
    cmpl $1, %eax
    jl .Lrqf_bad
    cmpl $NET_IO_MAX, %eax
    jg .Lrqf_big
    movslq %eax, %r13
    call .Lnet_deadline
    testq %rax, %rax
    js .Lrqf_early
    movq %rax, %r14
    leaq 12(%r13), %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lnet_desc_oom
    movq %rax, %r15
.Lrqf_loop:
    movl %ebx, %edi
    movl $NET_POLLIN, %esi
    movq %r14, %rdx
    call .Lnet_wait_fd
    testq %rax, %rax
    js .Lrqf_wait_err
    movl $16, 16(%rsp)
    movl %ebx, %edi
    leaq 12(%r15), %rsi
    movq %r13, %rdx
    xorl %r10d, %r10d
    leaq 0(%rsp), %r8
    leaq 16(%rsp), %r9
    movl $SYS_NET_RECVFROM, %eax
    syscall
    testq %rax, %rax
    js .Lrqf_sys_err
    movl %eax, 0(%r15)
    movzwl 2(%rsp), %ecx
    rolw $8, %cx
    movl %ecx, 4(%r15)
    movl 4(%rsp), %ecx
    bswapl %ecx
    movl %ecx, 8(%r15)
    leaq 12(%rax), %rsi
    movq %r15, %rdi
    call .Los_make_desc
    jmp .Lrqf_ret
.Lrqf_sys_err:
    cmpq $-NET_EINTR, %rax
    je .Lrqf_loop
    cmpq $-NET_EAGAIN, %rax
    je .Lrqf_loop
    movl %eax, 0(%r15)
    movl $0, 4(%r15)
    movl $0, 8(%r15)
    movq %r15, %rdi
    movq $12, %rsi
    call .Los_make_desc
    jmp .Lrqf_ret
.Lrqf_wait_err:
    movl %eax, 0(%r15)
    movl $0, 4(%r15)
    movl $0, 8(%r15)
    movq %r15, %rdi
    movq $12, %rsi
    call .Los_make_desc
    jmp .Lrqf_ret
.Lrqf_early:
    /* Return a 12-byte error descriptor with status in first i32. */
    movl %eax, %edi
    call .Lrqf_hdr_err
    jmp .Lrqf_ret
.Lrqf_bad:
    movl $-NET_EINVAL, %edi
    call .Lrqf_hdr_err
    jmp .Lrqf_ret
.Lrqf_big:
    movl $-NET_E2BIG, %edi
    call .Lrqf_hdr_err
.Lrqf_ret:
    addq $32, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
/* Internal helper inside recvfrom: edi = status -> descriptor (12 bytes). */
.Lrqf_hdr_err:
    pushq %rbx
    pushq %r12
    pushq %r13
    movl %edi, %ebx
    movl $12, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lnet_desc_oom
    movl %ebx, 0(%rax)
    movl $0, 4(%rax)
    movl $0, 8(%rax)
    movq %rax, %rdi
    movq $12, %rsi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_recvfrom, .-lang_rt_os_net_recvfrom

/* int64_t lang_rt_os_net_close(int32_t fd) */
.globl lang_rt_os_net_close
.type lang_rt_os_net_close, @function
lang_rt_os_net_close:
    movslq %edi, %rdi
    movl $SYS_CLOSE, %eax
    syscall
    ret
.size lang_rt_os_net_close, .-lang_rt_os_net_close

/* int64_t lang_rt_os_net_local_port(int32_t fd) */
.globl lang_rt_os_net_local_port
.type lang_rt_os_net_local_port, @function
lang_rt_os_net_local_port:
    subq $48, %rsp
    movq $0, 0(%rsp)
    movq $0, 8(%rsp)
    movq $0, 16(%rsp)
    movl $0, 24(%rsp)
    movl $28, 32(%rsp)
    movslq %edi, %rdi
    leaq 0(%rsp), %rsi
    leaq 32(%rsp), %rdx
    movl $SYS_NET_GETSOCKNAME, %eax
    syscall
    testq %rax, %rax
    js .Lnlp_ret
    movzwl 2(%rsp), %eax
    rolw $8, %ax
    movzwl %ax, %eax
.Lnlp_ret:
    addq $48, %rsp
    ret
.size lang_rt_os_net_local_port, .-lang_rt_os_net_local_port

/* int64_t lang_rt_os_net_socket6(int32_t kind) */
.globl lang_rt_os_net_socket6
.type lang_rt_os_net_socket6, @function
lang_rt_os_net_socket6:
    pushq %rbx
    pushq %r12
    subq $16, %rsp
    movl %edi, %r12d
    cmpl $1, %r12d
    je .Lns6_tcp
    cmpl $2, %r12d
    jne .Lns6_bad
    movl $NET_SOCK_DGRAM, %ebx
    jmp .Lns6_mk
.Lns6_tcp:
    movl $NET_SOCK_STREAM, %ebx
.Lns6_mk:
    orl $NET_SOCK_FLAGS, %ebx
    movl $NET_AF_INET6, %edi
    movl %ebx, %esi
    xorl %edx, %edx
    movl $SYS_NET_SOCKET, %eax
    syscall
    testq %rax, %rax
    js .Lns6_ret
    movq %rax, %rbx
    movl $1, 0(%rsp)
    movl %ebx, %edi
    movl $NET_SOL_SOCKET, %esi
    movl $NET_SO_REUSEADDR, %edx
    leaq 0(%rsp), %r10
    movl $4, %r8d
    movl $SYS_NET_SETSOCKOPT, %eax
    syscall
    testq %rax, %rax
    js .Lns6_setfail
    movl $0, 4(%rsp)
    movl %ebx, %edi
    movl $NET_IPPROTO_IPV6, %esi
    movl $NET_IPV6_V6ONLY, %edx
    leaq 4(%rsp), %r10
    movl $4, %r8d
    movl $SYS_NET_SETSOCKOPT, %eax
    syscall
    testq %rax, %rax
    js .Lns6_setfail
    movq %rbx, %rax
    jmp .Lns6_ret
.Lns6_setfail:
    movq %rax, %r12
    movl %ebx, %edi
    movl $SYS_CLOSE, %eax
    syscall
    movq %r12, %rax
    jmp .Lns6_ret
.Lns6_bad:
    movq $-NET_EINVAL, %rax
.Lns6_ret:
    addq $16, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_socket6, .-lang_rt_os_net_socket6

/* int64_t lang_rt_os_net_bind6(int32_t fd, const LangRtStrDesc *spec) */
.globl lang_rt_os_net_bind6
.type lang_rt_os_net_bind6, @function
lang_rt_os_net_bind6:
    pushq %rbx
    pushq %r12
    subq $32, %rsp
    movl %edi, %ebx
    testq %rsi, %rsi
    jz .Lnb6_bad
    movq 0(%rsi), %r12
    cmpq $20, 8(%rsi)
    jne .Lnb6_bad
    movl 0(%r12), %eax
    cmpl $0, %eax
    jl .Lnb6_bad
    cmpl $65535, %eax
    jg .Lnb6_bad
    movq $0, 0(%rsp)
    movq $0, 8(%rsp)
    movq $0, 16(%rsp)
    movl $0, 24(%rsp)
    movw $NET_AF_INET6, 0(%rsp)
    rolw $8, %ax
    movw %ax, 2(%rsp)
    movq 4(%r12), %rax
    movq %rax, 8(%rsp)
    movq 12(%r12), %rax
    movq %rax, 16(%rsp)
    movl %ebx, %edi
    leaq 0(%rsp), %rsi
    movl $28, %edx
    movl $SYS_NET_BIND, %eax
    syscall
    jmp .Lnb6_ret
.Lnb6_bad:
    movq $-NET_EINVAL, %rax
.Lnb6_ret:
    addq $32, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_bind6, .-lang_rt_os_net_bind6

/* int64_t lang_rt_os_net_connect6(int32_t fd, const LangRtStrDesc *spec) */
.globl lang_rt_os_net_connect6
.type lang_rt_os_net_connect6, @function
lang_rt_os_net_connect6:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $48, %rsp
    movslq %edi, %rbx
    testq %rsi, %rsi
    jz .Lnc6_bad
    movq 0(%rsi), %r12
    cmpq $24, 8(%rsi)
    jne .Lnc6_bad
    movl 0(%r12), %edi
    cmpl $0, %edi
    jl .Lnc6_bad
    cmpl $65535, %edi
    jg .Lnc6_bad
    movl 4(%r12), %eax
    cmpl $0, %eax
    jl .Lnc6_bad
    cmpl $65535, %eax
    jg .Lnc6_bad
    call .Lnet_deadline
    testq %rax, %rax
    js .Lnc6_ret
    movq %rax, %r13
    movq $0, 0(%rsp)
    movq $0, 8(%rsp)
    movq $0, 16(%rsp)
    movl $0, 24(%rsp)
    movw $NET_AF_INET6, 0(%rsp)
    movl 4(%r12), %eax
    rolw $8, %ax
    movw %ax, 2(%rsp)
    movq 8(%r12), %rax
    movq %rax, 8(%rsp)
    movq 16(%r12), %rax
    movq %rax, 16(%rsp)
    movl %ebx, %edi
    leaq 0(%rsp), %rsi
    movl $28, %edx
    movl $SYS_NET_CONNECT, %eax
    syscall
    testq %rax, %rax
    jz .Lnc6_ok
    cmpq $-NET_EINPROGRESS, %rax
    jne .Lnc6_ret
.Lnc6_wait:
    movl %ebx, %edi
    movl $NET_POLLOUT, %esi
    movq %r13, %rdx
    call .Lnet_wait_fd
    testq %rax, %rax
    js .Lnc6_ret
    movl $0, 32(%rsp)
    movl $4, 36(%rsp)
    movl %ebx, %edi
    movl $NET_SOL_SOCKET, %esi
    movl $NET_SO_ERROR, %edx
    leaq 32(%rsp), %r10
    leaq 36(%rsp), %r8
    movl $SYS_NET_GETSOCKOPT, %eax
    syscall
    testq %rax, %rax
    js .Lnc6_ret
    movslq 32(%rsp), %rax
    testq %rax, %rax
    jz .Lnc6_ok
    negq %rax
    jmp .Lnc6_ret
.Lnc6_ok:
    xorl %eax, %eax
    jmp .Lnc6_ret
.Lnc6_bad:
    movq $-NET_EINVAL, %rax
.Lnc6_ret:
    addq $48, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_connect6, .-lang_rt_os_net_connect6

/* int64_t lang_rt_os_net_sendto6(int32_t fd, const LangRtStrDesc *spec) */
.globl lang_rt_os_net_sendto6
.type lang_rt_os_net_sendto6, @function
lang_rt_os_net_sendto6:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $32, %rsp
    movslq %edi, %rbx
    testq %rsi, %rsi
    jz .Lnto6_bad
    movq 0(%rsi), %r12
    movq 8(%rsi), %r13
    cmpq $24, %r13
    jb .Lnto6_bad
    movl 0(%r12), %eax
    cmpl $0, %eax
    jl .Lnto6_bad
    cmpl $65535, %eax
    jg .Lnto6_bad
    movl 4(%r12), %ecx
    cmpl $0, %ecx
    jl .Lnto6_bad
    cmpl $65535, %ecx
    jg .Lnto6_bad
    subq $24, %r13
    cmpq $NET_IO_MAX, %r13
    jg .Lnto6_big
    movq $0, 0(%rsp)
    movq $0, 8(%rsp)
    movq $0, 16(%rsp)
    movl $0, 24(%rsp)
    movw $NET_AF_INET6, 0(%rsp)
    rolw $8, %cx
    movw %cx, 2(%rsp)
    movq 8(%r12), %rax
    movq %rax, 8(%rsp)
    movq 16(%r12), %rax
    movq %rax, 16(%rsp)
    movl 0(%r12), %edi
    call .Lnet_deadline
    testq %rax, %rax
    js .Lnto6_ret
    movq %rax, %r14
.Lnto6_loop:
    movl %ebx, %edi
    movl $NET_POLLOUT, %esi
    movq %r14, %rdx
    call .Lnet_wait_fd
    testq %rax, %rax
    js .Lnto6_ret
    movl %ebx, %edi
    leaq 24(%r12), %rsi
    movq %r13, %rdx
    movl $NET_MSG_NOSIGNAL, %r10d
    leaq 0(%rsp), %r8
    movl $28, %r9d
    movl $SYS_NET_SENDTO, %eax
    syscall
    cmpq $-NET_EAGAIN, %rax
    je .Lnto6_loop
    cmpq $-NET_EINTR, %rax
    je .Lnto6_loop
    jmp .Lnto6_ret
.Lnto6_bad:
    movq $-NET_EINVAL, %rax
    jmp .Lnto6_ret
.Lnto6_big:
    movq $-NET_E2BIG, %rax
.Lnto6_ret:
    addq $32, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_sendto6, .-lang_rt_os_net_sendto6

/* LangRtStrDesc *lang_rt_os_net_recvfrom6(int32_t fd, const LangRtStrDesc *spec) */
.globl lang_rt_os_net_recvfrom6
.type lang_rt_os_net_recvfrom6, @function
lang_rt_os_net_recvfrom6:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $48, %rsp
    movslq %edi, %rbx
    testq %rsi, %rsi
    jz .Lrf6_bad
    movq 0(%rsi), %r12
    cmpq $8, 8(%rsi)
    jne .Lrf6_bad
    movl 0(%r12), %edi
    cmpl $0, %edi
    jl .Lrf6_bad
    cmpl $65535, %edi
    jg .Lrf6_bad
    movl 4(%r12), %eax
    cmpl $1, %eax
    jl .Lrf6_bad
    cmpl $NET_IO_MAX, %eax
    jg .Lrf6_big
    movslq %eax, %r13
    call .Lnet_deadline
    testq %rax, %rax
    js .Lrf6_early
    movq %rax, %r14
    leaq 24(%r13), %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lnet_desc_oom
    movq %rax, %r15
.Lrf6_loop:
    movl %ebx, %edi
    movl $NET_POLLIN, %esi
    movq %r14, %rdx
    call .Lnet_wait_fd
    testq %rax, %rax
    js .Lrf6_errbuf
    movl $28, 32(%rsp)
    movl %ebx, %edi
    leaq 24(%r15), %rsi
    movq %r13, %rdx
    xorl %r10d, %r10d
    leaq 0(%rsp), %r8
    leaq 32(%rsp), %r9
    movl $SYS_NET_RECVFROM, %eax
    syscall
    testq %rax, %rax
    js .Lrf6_syserr
    movzwl 0(%rsp), %ecx
    cmpl $NET_AF_INET6, %ecx
    jne .Lrf6_famerr
    movl %eax, 0(%r15)
    movzwl 2(%rsp), %ecx
    rolw $8, %cx
    movzwl %cx, %ecx
    movl %ecx, 4(%r15)
    movq 8(%rsp), %rcx
    movq %rcx, 8(%r15)
    movq 16(%rsp), %rcx
    movq %rcx, 16(%r15)
    leaq 24(%rax), %rsi
    movq %r15, %rdi
    call .Los_make_desc
    jmp .Lrf6_ret
.Lrf6_famerr:
    movl $-NET_EAFNOSUPPORT, %eax
    jmp .Lrf6_errbuf
.Lrf6_syserr:
    cmpq $-NET_EINTR, %rax
    je .Lrf6_loop
    cmpq $-NET_EAGAIN, %rax
    je .Lrf6_loop
.Lrf6_errbuf:
    movl %eax, 0(%r15)
    movl $0, 4(%r15)
    movq $0, 8(%r15)
    movq $0, 16(%r15)
    movq %r15, %rdi
    movl $24, %esi
    call .Los_make_desc
    jmp .Lrf6_ret
.Lrf6_early:
    movl %eax, %edi
    call .Lrqf6_hdr_err
    jmp .Lrf6_ret
.Lrf6_bad:
    movl $-NET_EINVAL, %edi
    call .Lrqf6_hdr_err
    jmp .Lrf6_ret
.Lrf6_big:
    movl $-NET_E2BIG, %edi
    call .Lrqf6_hdr_err
.Lrf6_ret:
    addq $48, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
/* Internal helper: edi = status -> 24-byte zeroed header descriptor. */
.Lrqf6_hdr_err:
    pushq %rbx
    pushq %r12
    pushq %r13
    movl %edi, %ebx
    movl $24, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lnet_desc_oom
    movl %ebx, 0(%rax)
    movl $0, 4(%rax)
    movq $0, 8(%rax)
    movq $0, 16(%rax)
    movq %rax, %rdi
    movl $24, %esi
    call .Los_make_desc
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_recvfrom6, .-lang_rt_os_net_recvfrom6

/* int64_t lang_rt_os_net_unix_socket(int32_t kind) */
.globl lang_rt_os_net_unix_socket
.type lang_rt_os_net_unix_socket, @function
lang_rt_os_net_unix_socket:
    pushq %rbx
    pushq %r12
    movl %edi, %r12d
    cmpl $1, %r12d
    je .Lnus_tcp
    cmpl $2, %r12d
    jne .Lnus_bad
    movl $NET_SOCK_DGRAM, %ebx
    jmp .Lnus_mk
.Lnus_tcp:
    movl $NET_SOCK_STREAM, %ebx
.Lnus_mk:
    orl $NET_SOCK_FLAGS, %ebx
    movl $NET_AF_UNIX, %edi
    movl %ebx, %esi
    xorl %edx, %edx
    movl $SYS_NET_SOCKET, %eax
    syscall
    jmp .Lnus_ret
.Lnus_bad:
    movq $-NET_EINVAL, %rax
.Lnus_ret:
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_unix_socket, .-lang_rt_os_net_unix_socket

/* int64_t lang_rt_os_net_unix_bind(int32_t fd, const LangRtStrDesc *path) */
.globl lang_rt_os_net_unix_bind
.type lang_rt_os_net_unix_bind, @function
lang_rt_os_net_unix_bind:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $112, %rsp
    movl %edi, %ebx
    testq %rsi, %rsi
    jz .Lnub_bad
    movq 0(%rsi), %r12
    movq 8(%rsi), %r13
    testq %r13, %r13
    jz .Lnub_bad
    cmpq $NET_UNIX_PATH_MAX, %r13
    ja .Lnub_long
    xorq %rcx, %rcx
.Lnub_scan:
    cmpq %r13, %rcx
    jae .Lnub_scan_ok
    cmpb $0, (%r12,%rcx)
    je .Lnub_bad
    incq %rcx
    jmp .Lnub_scan
.Lnub_scan_ok:
    leaq 0(%rsp), %rdi
    xorl %eax, %eax
    movq $112, %rcx
    cld
    rep stosb
    movw $NET_AF_UNIX, 0(%rsp)
    leaq 2(%rsp), %rdi
    movq %r12, %rsi
    movq %r13, %rcx
    cld
    rep movsb
    movl %ebx, %edi
    leaq 0(%rsp), %rsi
    leaq 3(%r13), %rdx
    movl $SYS_NET_BIND, %eax
    syscall
    jmp .Lnub_ret
.Lnub_long:
    movq $-NET_ENAMETOOLONG, %rax
    jmp .Lnub_ret
.Lnub_bad:
    movq $-NET_EINVAL, %rax
.Lnub_ret:
    addq $112, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_unix_bind, .-lang_rt_os_net_unix_bind

/* int64_t lang_rt_os_net_unix_connect(int32_t fd, const LangRtStrDesc *spec) */
.globl lang_rt_os_net_unix_connect
.type lang_rt_os_net_unix_connect, @function
lang_rt_os_net_unix_connect:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $128, %rsp
    movslq %edi, %rbx
    testq %rsi, %rsi
    jz .Lnuc_bad
    movq 0(%rsi), %rax
    movq 8(%rsi), %rcx
    cmpq $4, %rcx
    jb .Lnuc_bad
    movl 0(%rax), %edi
    cmpl $0, %edi
    jl .Lnuc_bad
    cmpl $NET_TIMEOUT_MAX, %edi
    jg .Lnuc_bad
    leaq 4(%rax), %r12
    subq $4, %rcx
    movq %rcx, %r13
    testq %r13, %r13
    jz .Lnuc_bad
    cmpq $NET_UNIX_PATH_MAX, %r13
    ja .Lnuc_long
    xorq %r8, %r8
.Lnuc_scan:
    cmpq %r13, %r8
    jae .Lnuc_scan_ok
    cmpb $0, (%r12,%r8)
    je .Lnuc_bad
    incq %r8
    jmp .Lnuc_scan
.Lnuc_scan_ok:
    call .Lnet_deadline
    testq %rax, %rax
    js .Lnuc_ret
    movq %rax, %r14
    leaq 0(%rsp), %rdi
    xorl %eax, %eax
    movq $128, %rcx
    cld
    rep stosb
    movw $NET_AF_UNIX, 0(%rsp)
    leaq 2(%rsp), %rdi
    movq %r12, %rsi
    movq %r13, %rcx
    cld
    rep movsb
    movl %ebx, %edi
    leaq 0(%rsp), %rsi
    leaq 3(%r13), %rdx
    movl $SYS_NET_CONNECT, %eax
    syscall
    testq %rax, %rax
    jz .Lnuc_ok
    cmpq $-NET_EINPROGRESS, %rax
    jne .Lnuc_ret
.Lnuc_wait:
    movl %ebx, %edi
    movl $NET_POLLOUT, %esi
    movq %r14, %rdx
    call .Lnet_wait_fd
    testq %rax, %rax
    js .Lnuc_ret
    movl $0, 112(%rsp)
    movl $4, 116(%rsp)
    movl %ebx, %edi
    movl $NET_SOL_SOCKET, %esi
    movl $NET_SO_ERROR, %edx
    leaq 112(%rsp), %r10
    leaq 116(%rsp), %r8
    movl $SYS_NET_GETSOCKOPT, %eax
    syscall
    testq %rax, %rax
    js .Lnuc_ret
    movslq 112(%rsp), %rax
    testq %rax, %rax
    jz .Lnuc_ok
    negq %rax
    jmp .Lnuc_ret
.Lnuc_ok:
    xorl %eax, %eax
    jmp .Lnuc_ret
.Lnuc_long:
    movq $-NET_ENAMETOOLONG, %rax
    jmp .Lnuc_ret
.Lnuc_bad:
    movq $-NET_EINVAL, %rax
.Lnuc_ret:
    addq $128, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_os_net_unix_connect, .-lang_rt_os_net_unix_connect

/* int64_t lang_rt_os_wait(int32_t pid) */
.globl lang_rt_os_wait
.type lang_rt_os_wait, @function
lang_rt_os_wait:
    pushq %rbx
    subq $16, %rsp
    movl %edi, %ebx
    cmpl $0, %ebx
    jle .Los_wt_inval
.Los_wt_retry:
    movslq %ebx, %rdi
    movq %rsp, %rsi
    xorl %edx, %edx
    xorl %r10d, %r10d
    movl $SYS_WAIT4, %eax
    syscall
    testq %rax, %rax
    js .Los_wt_err
    movl 0(%rsp), %eax
    movl %eax, %ecx
    andl $127, %ecx
    jne .Los_wt_signal
    shrl $8, %eax
    andl $255, %eax
    jmp .Los_wt_out
.Los_wt_signal:
    cmpl $127, %ecx
    je .Los_wt_other
    addl $128, %ecx
    movl %ecx, %eax
    jmp .Los_wt_out
.Los_wt_other:
    movl $255, %eax
    jmp .Los_wt_out
.Los_wt_err:
    cmpq $-4, %rax
    je .Los_wt_retry
    jmp .Los_wt_out
.Los_wt_inval:
    movl $-22, %eax
    cltq
.Los_wt_out:
    addq $16, %rsp
    popq %rbx
    ret
.size lang_rt_os_wait, .-lang_rt_os_wait

/* ===================================================================== */
/* Frame / backtrace hook                                                */
/* ===================================================================== */

/* void lang_rt_frame_push(const LangRtFrame *frame) */
.globl lang_rt_frame_push
.type lang_rt_frame_push, @function
lang_rt_frame_push:
    testq %rdi, %rdi
    jz .Lframe_push_ret
    subq $8, %rsp
    call .Lensure_tls
    addq $8, %rsp
    movq %gs:8, %rdx
    movq TCB_FRAME_COUNT(%rdx), %rax
    cmpq $LANG_RT_MAX_FRAMES, %rax
    jae .Lframe_push_ret
    movq %rdi, TCB_FRAMES(%rdx,%rax,8)
    incq %rax
    movq %rax, TCB_FRAME_COUNT(%rdx)
.Lframe_push_ret:
    ret
.size lang_rt_frame_push, .-lang_rt_frame_push

/* void lang_rt_frame_pop(void) */
.globl lang_rt_frame_pop
.type lang_rt_frame_pop, @function
lang_rt_frame_pop:
    /* Preserve caller-saved registers: lowering may keep a return value
     * cached in RAX/RDX across this void call. */
    pushq %rax
    pushq %rcx
    pushq %rdx
    pushq %r11
    subq $8, %rsp
    call .Lensure_tls
    addq $8, %rsp
    movq %gs:8, %rdx
    movq TCB_FRAME_COUNT(%rdx), %rax
    testq %rax, %rax
    jz .Lframe_pop_ret
    decq %rax
    movq %rax, TCB_FRAME_COUNT(%rdx)
.Lframe_pop_ret:
    popq %r11
    popq %rdx
    popq %rcx
    popq %rax
    ret
.size lang_rt_frame_pop, .-lang_rt_frame_pop

/* void lang_rt_frame_reset(void) */
.globl lang_rt_frame_reset
.type lang_rt_frame_reset, @function
lang_rt_frame_reset:
    subq $8, %rsp
    call .Lensure_tls
    addq $8, %rsp
    movq %gs:8, %rdx
    movq $0, TCB_FRAME_COUNT(%rdx)
    ret
.size lang_rt_frame_reset, .-lang_rt_frame_reset

.weak __lang_bt_meta

/* void lang_rt_backtrace_print(int fd)
 *
 * Prints the thread-local shadow frame stack innermost-first when frames
 * are active (the compiler/runtime frame_push integration).  When no
 * shadow frames are active it falls back to a bounded frame-pointer chain
 * walk (x86-64 SysV rbp frames, also emitted by the direct/LLVM backends),
 * writing raw return addresses as "  at 0x<16 hex digits>\n".  The walk
 * validates alignment, monotonic growth, and a 1 MiB step bound so a
 * corrupt chain terminates instead of looping. */
.globl lang_rt_backtrace_print
.type lang_rt_backtrace_print, @function
lang_rt_backtrace_print:
    pushq %rbp
    movq %rsp, %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp
    movl %edi, %r12d          /* fd */
    call .Lensure_tls
    movq %gs:8, %r14
    movq TCB_FRAME_COUNT(%r14), %r13
    testq %r13, %r13
    jz .Lbt_raw
    addq $TCB_FRAMES, %r14
    movq %r13, %rbx           /* index = count */
.Lbt_loop:
    decq %rbx
    movq (%r14,%rbx,8), %r15
    movl %r12d, %edi
    leaq .Lbt_prefix(%rip), %rsi
    call .Lwrite_cstr
    movq 16(%r15), %rax       /* module (optional) */
    testq %rax, %rax
    jz .Lbt_no_module
    cmpb $0, (%rax)
    je .Lbt_no_module
    movl %r12d, %edi
    movq %rax, %rsi
    call .Lwrite_cstr
    movl %r12d, %edi
    leaq .Lbt_modsep(%rip), %rsi
    call .Lwrite_cstr
.Lbt_no_module:
    movq (%r15), %rsi         /* func */
    testq %rsi, %rsi
    jnz .Lbt_have_func
    leaq .Lnull_name(%rip), %rsi
.Lbt_have_func:
    movl %r12d, %edi
    call .Lwrite_cstr
    movl %r12d, %edi
    leaq .Lbt_open(%rip), %rsi
    call .Lwrite_cstr
    movq 8(%r15), %rsi        /* file */
    testq %rsi, %rsi
    jnz .Lbt_have_file
    leaq .Lnull_name(%rip), %rsi
.Lbt_have_file:
    movl %r12d, %edi
    call .Lwrite_cstr
    movl %r12d, %edi
    leaq .Lbt_colon(%rip), %rsi
    call .Lwrite_cstr
    movl %r12d, %edi
    movl 24(%r15), %esi
    call .Lwrite_u64_fd
    movl %r12d, %edi
    leaq .Lbt_colon(%rip), %rsi
    call .Lwrite_cstr
    movl %r12d, %edi
    movl 28(%r15), %esi
    call .Lwrite_u64_fd
    movl %r12d, %edi
    leaq .Lbt_close(%rip), %rsi
    call .Lwrite_cstr
    testq %rbx, %rbx
    jnz .Lbt_loop
    jmp .Lbt_done
.Lbt_raw:
    /* Raw-frame fallback: symbolization + DWARF CFI unwinding (with a
     * frame-pointer walk when no compiler metadata is present).  The helper
     * receives the caller frame's PC/SP/FP captured before the runtime's own
     * prologue frame and the optional weak `__lang_bt_meta` table. */
    movq __lang_bt_meta@GOTPCREL(%rip), %r8
    movl %r12d, %edi
    movq 8(%rbp), %rsi
    leaq 16(%rbp), %rdx
    movq 0(%rbp), %rcx
    call __lang_bt_raw_impl
    jmp .Lbt_done
.Lbt_done:
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
.size lang_rt_backtrace_print, .-lang_rt_backtrace_print

/* ===================================================================== */
/* Thread-local storage bootstrap (per-thread frames and task state)     */
/* ===================================================================== */

/* Lazily point %gs at the static main-thread TCB.  %gs is reserved for the
 * Lang TCB so hosted executables (LLVM/glibc) keep glibc's %fs TLS intact.
 * Preserves rdi/rsi; clobbers rax, rcx, r11 (syscall). */
.Lensure_tls:
    cmpl $0, lang_rt_tls_ready(%rip)
    jne .Lensure_tls_done
    pushq %rdi
    pushq %rsi
    leaq lang_rt_main_tcb(%rip), %rax
    movq %rax, TCB_SELF(%rax)
    movq $0, TCB_FRAME_COUNT(%rax)
    movq %rax, %rsi
    movl $ARCH_SET_GS, %edi
    movl $SYS_ARCH_PRCTL, %eax
    syscall
    movl $1, lang_rt_tls_ready(%rip)
    popq %rsi
    popq %rdi
.Lensure_tls_done:
    ret

/* ===================================================================== */
/* Time: monotonic clock, sleep, and cancellable/timed wait helpers       */
/* ===================================================================== */

/* .Lmonotonic_ns: CLOCK_MONOTONIC nanoseconds in rax (>= 0) or -errno.
 * Clobbers rax, rcx, r11; leaves caller-saved argument regs alone. */
.Lmonotonic_ns:
    subq $16, %rsp
    movl $CLOCK_MONOTONIC, %edi
    movq %rsp, %rsi
    movl $SYS_CLOCK_GETTIME, %eax
    syscall
    testq %rax, %rax
    js .Lmono_done
    movq 0(%rsp), %rax
    imulq $1000000000, %rax, %rax
    addq 8(%rsp), %rax
.Lmono_done:
    addq $16, %rsp
    ret

/* int64_t lang_rt_monotonic_ns(void) */
.globl lang_rt_monotonic_ns
.type lang_rt_monotonic_ns, @function
lang_rt_monotonic_ns:
    jmp .Lmonotonic_ns
.size lang_rt_monotonic_ns, .-lang_rt_monotonic_ns

/* int64_t lang_rt_sleep_ns(uint64_t ns)
 * Sleeps at least ns nanoseconds on CLOCK_MONOTONIC using absolute
 * clock_nanosleep deadlines so EINTR and clock changes cannot shorten it.
 * Returns 0 or a negative errno. */
.globl lang_rt_sleep_ns
.type lang_rt_sleep_ns, @function
lang_rt_sleep_ns:
    pushq %rbx
    pushq %r12
    subq $24, %rsp
    movq $0, 16(%rsp)         /* blocked-worker token */
    movq %rdi, %rbx
    testq %rbx, %rbx
    jz .Lsleep_zero
    /* Saturate absurdly large ns values instead of wrapping negative. */
    movabsq $WAIT_DEADLINE_INFINITE, %rcx
    cmpq %rcx, %rbx
    ja .Lsleep_clamp
    call .Lmonotonic_ns
    testq %rax, %rax
    js .Lsleep_ret
    addq %rbx, %rax
    jno .Lsleep_have_deadline
.Lsleep_clamp:
    movabsq $WAIT_DEADLINE_INFINITE, %rax
.Lsleep_have_deadline:
    movq %rax, %r12
    /* A task sleeping on a pool worker counts as blocked so the scheduler
     * can grow a helper worker when runnable work is pending. */
    call .Lblocked_worker_enter
    movq %rax, 16(%rsp)
.Lsleep_loop:
    movq %r12, %rax
    xorq %rdx, %rdx
    movl $1000000000, %ecx
    divq %rcx
    movq %rax, 0(%rsp)
    movq %rdx, 8(%rsp)
    movl $CLOCK_MONOTONIC, %edi
    movl $TIMER_ABSTIME, %esi
    movq %rsp, %rdx
    xorl %r10d, %r10d
    movl $SYS_CLOCK_NANOSLEEP, %eax
    syscall
    testq %rax, %rax
    jz .Lsleep_zero
    cmpq $-ERR_EINTR, %rax
    je .Lsleep_loop
    jmp .Lsleep_ret
.Lsleep_zero:
    xorl %eax, %eax
.Lsleep_ret:
    movq %rax, %rbx
    movq 16(%rsp), %rdi
    call .Lblocked_worker_leave
    movq %rbx, %rax
    addq $24, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_sleep_ns, .-lang_rt_sleep_ns

/* .Ltimeout_deadline: rdi = timeout_ns (<0 infinite, 0 immediate, >0
 * relative).  Returns rax = absolute CLOCK_MONOTONIC deadline (or
 * WAIT_DEADLINE_INFINITE), or negative errno from clock_gettime. */
.Ltimeout_deadline:
    testq %rdi, %rdi
    js .Ltd_infinite
    pushq %rbx
    movq %rdi, %rbx
    call .Lmonotonic_ns
    testq %rax, %rax
    js .Ltd_ret
    addq %rbx, %rax
    jno .Ltd_ret
    movabsq $WAIT_DEADLINE_INFINITE, %rax
.Ltd_ret:
    popq %rbx
    ret
.Ltd_infinite:
    movabsq $WAIT_DEADLINE_INFINITE, %rax
    ret

/* .Lcancel_tcb: returns rax = TCB that owns cancellation for current
 * thread/task (the active task TCB on a worker, else the OS-thread TCB),
 * or 0 when TLS is not initialized.  Preserves rdi/rsi; clobbers rax/rcx/r11. */
.Lcancel_tcb:
    subq $8, %rsp
    call .Lensure_tls
    movq %gs:8, %rax
    testq %rax, %rax
    jz .Lct_none
    movq TCB_TASK_CUR(%rax), %rcx
    testq %rcx, %rcx
    jz .Lct_done
    movq %rcx, %rax
.Lct_done:
    addq $8, %rsp
    ret
.Lct_none:
    xorl %eax, %eax
    addq $8, %rsp
    ret

/* .Los_tid: returns eax = kernel tid of the current OS thread, cached in
 * the thread's TCB after the first call.  The cache is only ever written by
 * its owning OS thread (TCB_OS_TID is per-TCB), so no atomics are needed.
 * Preserves rdi/rsi/rdx/r8/r9; clobbers rax, rcx, r10, r11. */
.Los_tid:
    cmpl $0, lang_rt_tls_ready(%rip)
    jne .Lhot_fast
    subq $8, %rsp
    call .Lensure_tls
    addq $8, %rsp
.Lhot_fast:
    movq %gs:8, %r10
    testq %r10, %r10
    jz .Lhot_syscall
    movl TCB_OS_TID(%r10), %eax
    testl %eax, %eax
    jnz .Lhot_done
.Lhot_syscall:
    movl $SYS_GETTID, %eax
    syscall
    testq %r10, %r10
    jz .Lhot_done
    movl %eax, TCB_OS_TID(%r10)
.Lhot_done:
    ret

/* .Lcancelled_now: returns eax = current thread/task cancellation flag.
 * Preserves rdi/rsi; clobbers rax/rcx/r11. */
.Lcancelled_now:
    subq $8, %rsp
    call .Lcancel_tcb
    testq %rax, %rax
    jz .Lcn_zero
    movl TCB_CANCEL(%rax), %eax
    addq $8, %rsp
    ret
.Lcn_zero:
    xorl %eax, %eax
    addq $8, %rsp
    ret

/* Mark the current scheduler worker as blocked and opportunistically grow
 * the worker pool if all live workers are blocked with runnable work
 * pending.  Returns rax = worker TCB to unmark, or 0.  Preserves all
 * callee-saved registers; clobbers caller-saved. */
.Lblocked_worker_enter:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    call .Lensure_tls
    movq %gs:8, %rbx
    testq %rbx, %rbx
    jz .Lbwe_none
    cmpl $0, TCB_IS_WORKER(%rbx)
    je .Lbwe_none
    cmpq $0, TCB_TASK_CUR(%rbx)
    je .Lbwe_none
    movl $1, %eax
    xchgl %eax, TCB_BLOCKED(%rbx)
    testl %eax, %eax
    jnz .Lbwe_none
    lock incl lang_rt_sched_blocked_workers(%rip)
    movq %rbx, %r12
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    call .Lmaybe_grow_workers_locked
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movq %r12, %rax
    jmp .Lbwe_done
.Lbwe_none:
    xorl %eax, %eax
.Lbwe_done:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret

/* rdi = worker TCB previously marked blocked (or 0). */
.Lblocked_worker_leave:
    testq %rdi, %rdi
    jz .Lbwl_done
    xorl %eax, %eax
    xchgl %eax, TCB_BLOCKED(%rdi)
    lock decl lang_rt_sched_blocked_workers(%rip)
.Lbwl_done:
    ret

/* Cancellation signal machinery.
 *
 * The cancel path sends SIGUSR1 to the target OS thread with tgkill so a
 * futex_wait / any other blocking syscall returns -EINTR immediately; the
 * runtime then re-checks the cancellation flag.  The handler is a bare
 * `ret` (zero memory accesses, no locks, no allocation, errno untouched),
 * so it is fully async-signal-safe and reentrant.  On x86-64 the kernel
 * needs an SA_RESTORER trampoline which performs rt_sigreturn.
 *
 * The handler is installed lazily on the first cancel (normal context,
 * not signal context), saving the previous SIGUSR1 action, and restored
 * in lang_rt_exit before exit_group.  SIGUSR1 is reserved for the runtime
 * while cancellation is in use. */
.Lcancel_sig_handler:
    ret
.Lcancel_sig_restorer:
    movl $15, %eax            /* __NR_rt_sigreturn */
    syscall
    ud2

/* Lazily install the SIGUSR1 handler.  Returns 0 or negative errno. */
.Lensure_cancel_signal:
    cmpl $1, lang_rt_cancel_sig_installed(%rip)
    je .Lecs_ok
    pushq %rbx
    leaq lang_rt_cancel_sig_lock(%rip), %rdi
    call .Lspin_lock
    cmpl $1, lang_rt_cancel_sig_installed(%rip)
    je .Lecs_unlock_ok
    subq $32, %rsp
    leaq .Lcancel_sig_handler(%rip), %rax
    movq %rax, 0(%rsp)
    movq $SA_RESTORER, 8(%rsp)
    leaq .Lcancel_sig_restorer(%rip), %rax
    movq %rax, 16(%rsp)
    movq $0, 24(%rsp)
    movl $SIGUSR1, %edi
    movq %rsp, %rsi
    leaq lang_rt_cancel_sig_old(%rip), %rdx
    movl $SIGSET_BYTES, %r10d
    movl $SYS_RT_SIGACTION, %eax
    syscall
    addq $32, %rsp
    testq %rax, %rax
    js .Lecs_unlock
    movl $1, lang_rt_cancel_sig_installed(%rip)
    xorl %eax, %eax
    jmp .Lecs_unlock
.Lecs_unlock_ok:
    xorl %eax, %eax
.Lecs_unlock:
    movq %rax, %rbx
    leaq lang_rt_cancel_sig_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rax
    popq %rbx
    ret
.Lecs_ok:
    xorl %eax, %eax
    ret

/* Restore the pre-runtime SIGUSR1 action (called only from lang_rt_exit). */
.Lrestore_cancel_signal:
    cmpl $1, lang_rt_cancel_sig_installed(%rip)
    jne .Lrcs_ret
    movl $SIGUSR1, %edi
    leaq lang_rt_cancel_sig_old(%rip), %rsi
    xorl %edx, %edx
    movl $SIGSET_BYTES, %r10d
    movl $SYS_RT_SIGACTION, %eax
    syscall
    movl $0, lang_rt_cancel_sig_installed(%rip)
.Lrcs_ret:
    ret

/* .Lwait_deadline: one futex wait cycle.
 *   rdi = futex address, esi = expected u32, rdx = absolute monotonic
 *   deadline (WAIT_DEADLINE_INFINITE for no timeout), ecx = cancellable.
 * Returns 0 to retry the caller's predicate loop, -ECANCELED if the
 * current thread/task cancellation flag was observed, -ETIMEDOUT when
 * the deadline passed, or another negative errno (clock/futex failure).
 * Cancellable waits publish their futex address in the cancellation TCB;
 * lang_rt_*_cancel signals the owner and performs a targeted futex wake,
 * so infinite waits need no polling timeout. */
.Lwait_deadline:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %rbp
    subq $8, %rsp
    movq %rdi, %rbx
    movl %esi, %r12d
    movq %rdx, %r13
    movl %ecx, %r14d
    xorl %r15d, %r15d
    xorl %ebp, %ebp
    testl %r14d, %r14d
    jz .Lwd_no_cancel
    call .Lcancel_tcb
    testq %rax, %rax
    jz .Lwd_no_cancel
    movq %rax, %r15
    /* Publish the wait address before observing the cancel flag. */
    movq %rbx, %rax
    xchgq %rax, TCB_WAIT_ADDR(%r15)
    movl TCB_CANCEL(%r15), %eax
    testl %eax, %eax
    jz .Lwd_no_cancel
    xorl %eax, %eax
    xchgq %rax, TCB_WAIT_ADDR(%r15)
    movq $-ERR_ECANCELED, %rax
    jmp .Lwd_done
.Lwd_no_cancel:
    movabsq $WAIT_DEADLINE_INFINITE, %rax
    cmpq %rax, %r13
    je .Lwd_infinite
    call .Lmonotonic_ns
    testq %rax, %rax
    js .Lwd_before_wait_err
    cmpq %r13, %rax
    jae .Lwd_timedout_pre
    movq %r13, %rdx
    subq %rax, %rdx
    jmp .Lwd_wait
.Lwd_infinite:
    movq $-1, %rdx
.Lwd_wait:
    testl %r14d, %r14d
    jz .Lwd_do_wait
    call .Lblocked_worker_enter
    movq %rax, %rbp
.Lwd_do_wait:
    movq %rbx, %rdi
    movl %r12d, %esi
    call lang_rt_futex_wait
    movq %rax, %r12
    testq %r15, %r15
    jz .Lwd_clear_done
    xorl %eax, %eax
    xchgq %rax, TCB_WAIT_ADDR(%r15)
.Lwd_clear_done:
    movq %rbp, %rdi
    call .Lblocked_worker_leave
    movq %r12, %rax
    testq %rax, %rax
    jns .Lwd_retry
    cmpq $-ERR_EAGAIN, %rax
    je .Lwd_retry
    cmpq $-ERR_EINTR, %rax
    je .Lwd_retry
    cmpq $-ERR_ETIMEDOUT, %rax
    je .Lwd_retry
    jmp .Lwd_done
.Lwd_retry:
    xorl %eax, %eax
    jmp .Lwd_done
.Lwd_timedout_pre:
    movq $-ERR_ETIMEDOUT, %rax
    jmp .Lwd_before_wait_err
.Lwd_done:
    /* Defensive clear if an error path jumped here with a registration. */
    testq %r15, %r15
    jz .Lwd_done_ret
    xorl %ecx, %ecx
    xchgq %rcx, TCB_WAIT_ADDR(%r15)
.Lwd_done_ret:
    addq $8, %rsp
    popq %rbp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lwd_before_wait_err:
    /* rax already holds negative errno / -ETIMEDOUT */
    jmp .Lwd_done

/* ===================================================================== */
/* Atomics (8/16/32/64-bit, x86-64 TSO; explicit ordering validation)     */
/*                                                                        */
/* Valid orderings: Relaxed=0 Acquire=1 Release=2 AcqRel=3 SeqCst=4.     */
/* Pure loads accept 0/1/4; pure stores accept 0/2/4; RMW accepts 0..4.  */
/* Any other ordering returns -EINVAL without accessing memory.  Narrow  */
/* observed values are zero-extended to 64 bits.                          */
/* ===================================================================== */

.macro DEF_ATOMIC_LOAD name, width
.globl \name
.type \name, @function
\name:
    cmpl $4, %esi
    ja 8f
    cmpl $2, %esi
    je 8f
    cmpl $3, %esi
    je 8f
    .if \width == 8
    movzbl (%rdi), %eax
    .elseif \width == 16
    movzwl (%rdi), %eax
    .elseif \width == 32
    movl (%rdi), %eax
    .else
    movq (%rdi), %rax
    .endif
    ret
8:
    movq $-ERR_EINVAL, %rax
    ret
.size \name, .-\name
.endm

.macro DEF_ATOMIC_STORE name, width
.globl \name
.type \name, @function
\name:
    cmpl $4, %edx
    ja 8f
    cmpl $1, %edx
    je 8f
    cmpl $3, %edx
    je 8f
    cmpl $4, %edx
    je 7f
    .if \width == 8
    movb %sil, (%rdi)
    .elseif \width == 16
    movw %si, (%rdi)
    .elseif \width == 32
    movl %esi, (%rdi)
    .else
    movq %rsi, (%rdi)
    .endif
    xorl %eax, %eax
    ret
7:
    .if \width == 8
    movb %sil, %al
    xchgb %al, (%rdi)
    .elseif \width == 16
    movw %si, %ax
    xchgw %ax, (%rdi)
    .elseif \width == 32
    movl %esi, %eax
    xchgl %eax, (%rdi)
    .else
    movq %rsi, %rax
    xchgq %rax, (%rdi)
    .endif
    xorl %eax, %eax
    ret
8:
    movq $-ERR_EINVAL, %rax
    ret
.size \name, .-\name
.endm

.macro DEF_ATOMIC_CAS name, width
.globl \name
.type \name, @function
\name:
    cmpl $4, %ecx
    ja 8f
    .if \width == 8
    movb %sil, %al
    lock cmpxchgb %dl, (%rdi)
    movzbl %al, %eax
    ret
    .elseif \width == 16
    movw %si, %ax
    lock cmpxchgw %dx, (%rdi)
    movzwl %ax, %eax
    ret
    .elseif \width == 32
    movl %esi, %eax
    lock cmpxchgl %edx, (%rdi)
    ret
    .else
    movq %rsi, %rax
    lock cmpxchgq %rdx, (%rdi)
    ret
    .endif
8:
    movq $-ERR_EINVAL, %rax
    ret
.size \name, .-\name
.endm

.macro DEF_ATOMIC_FETCH_ADD name, width
.globl \name
.type \name, @function
\name:
    cmpl $4, %edx
    ja 8f
    .if \width == 8
    movb %sil, %al
    lock xaddb %al, (%rdi)
    movzbl %al, %eax
    ret
    .elseif \width == 16
    movw %si, %ax
    lock xaddw %ax, (%rdi)
    movzwl %ax, %eax
    ret
    .elseif \width == 32
    movl %esi, %eax
    lock xaddl %eax, (%rdi)
    ret
    .else
    movq %rsi, %rax
    lock xaddq %rax, (%rdi)
    ret
    .endif
8:
    movq $-ERR_EINVAL, %rax
    ret
.size \name, .-\name
.endm

.macro DEF_ATOMIC_FETCH_SUB name, width
.globl \name
.type \name, @function
\name:
    cmpl $4, %edx
    ja 8f
    .if \width == 8
    movb %sil, %al
    negb %al
    lock xaddb %al, (%rdi)
    movzbl %al, %eax
    ret
    .elseif \width == 16
    movw %si, %ax
    negw %ax
    lock xaddw %ax, (%rdi)
    movzwl %ax, %eax
    ret
    .elseif \width == 32
    movl %esi, %eax
    negl %eax
    lock xaddl %eax, (%rdi)
    ret
    .else
    movq %rsi, %rax
    negq %rax
    lock xaddq %rax, (%rdi)
    ret
    .endif
8:
    movq $-ERR_EINVAL, %rax
    ret
.size \name, .-\name
.endm

.macro DEF_ATOMIC_SWAP name, width
.globl \name
.type \name, @function
\name:
    cmpl $4, %edx
    ja 8f
    .if \width == 8
    movb %sil, %al
    xchgb %al, (%rdi)
    movzbl %al, %eax
    ret
    .elseif \width == 16
    movw %si, %ax
    xchgw %ax, (%rdi)
    movzwl %ax, %eax
    ret
    .elseif \width == 32
    movl %esi, %eax
    xchgl %eax, (%rdi)
    ret
    .else
    movq %rsi, %rax
    xchgq %rax, (%rdi)
    ret
    .endif
8:
    movq $-ERR_EINVAL, %rax
    ret
.size \name, .-\name
.endm

/* Fetch bitwise RMW implemented as a lock cmpxchg retry loop. */
.macro DEF_ATOMIC_BITOP name, width, op8, op16, op32, op64
.globl \name
.type \name, @function
\name:
    cmpl $4, %edx
    ja 8f
    .if \width == 8
    movzbl (%rdi), %eax
7:
    movb %al, %cl
    \op8 %sil, %cl
    lock cmpxchgb %cl, (%rdi)
    jne 7b
    movzbl %al, %eax
    ret
    .elseif \width == 16
    movzwl (%rdi), %eax
7:
    movw %ax, %cx
    \op16 %si, %cx
    lock cmpxchgw %cx, (%rdi)
    jne 7b
    movzwl %ax, %eax
    ret
    .elseif \width == 32
    movl (%rdi), %eax
7:
    movl %eax, %ecx
    \op32 %esi, %ecx
    lock cmpxchgl %ecx, (%rdi)
    jne 7b
    ret
    .else
    movq (%rdi), %rax
7:
    movq %rax, %rcx
    \op64 %rsi, %rcx
    lock cmpxchgq %rcx, (%rdi)
    jne 7b
    ret
    .endif
8:
    movq $-ERR_EINVAL, %rax
    ret
.size \name, .-\name
.endm

/* 8/16/32-bit atomics. */
DEF_ATOMIC_LOAD lang_rt_atomic_load_i8, 8
DEF_ATOMIC_LOAD lang_rt_atomic_load_i16, 16
DEF_ATOMIC_LOAD lang_rt_atomic_load_i32, 32
DEF_ATOMIC_STORE lang_rt_atomic_store_i8, 8
DEF_ATOMIC_STORE lang_rt_atomic_store_i16, 16
DEF_ATOMIC_STORE lang_rt_atomic_store_i32, 32
DEF_ATOMIC_CAS lang_rt_atomic_cas_i8, 8
DEF_ATOMIC_CAS lang_rt_atomic_cas_i16, 16
DEF_ATOMIC_CAS lang_rt_atomic_cas_i32, 32
DEF_ATOMIC_FETCH_ADD lang_rt_atomic_fetch_add_i8, 8
DEF_ATOMIC_FETCH_ADD lang_rt_atomic_fetch_add_i16, 16
DEF_ATOMIC_FETCH_ADD lang_rt_atomic_fetch_add_i32, 32
DEF_ATOMIC_FETCH_SUB lang_rt_atomic_fetch_sub_i8, 8
DEF_ATOMIC_FETCH_SUB lang_rt_atomic_fetch_sub_i16, 16
DEF_ATOMIC_FETCH_SUB lang_rt_atomic_fetch_sub_i32, 32
DEF_ATOMIC_SWAP lang_rt_atomic_swap_i8, 8
DEF_ATOMIC_SWAP lang_rt_atomic_swap_i16, 16
DEF_ATOMIC_SWAP lang_rt_atomic_swap_i32, 32

/* 64-bit atomics. */
DEF_ATOMIC_LOAD lang_rt_atomic_load_i64, 64
DEF_ATOMIC_STORE lang_rt_atomic_store_i64, 64
DEF_ATOMIC_CAS lang_rt_atomic_cas_i64, 64
DEF_ATOMIC_FETCH_ADD lang_rt_atomic_fetch_add_i64, 64
DEF_ATOMIC_FETCH_SUB lang_rt_atomic_fetch_sub_i64, 64
DEF_ATOMIC_SWAP lang_rt_atomic_swap_i64, 64

/* Fetch bitwise ops at all widths. */
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_and_i8, 8, andb, andw, andl, andq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_and_i16, 16, andb, andw, andl, andq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_and_i32, 32, andb, andw, andl, andq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_and_i64, 64, andb, andw, andl, andq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_or_i8, 8, orb, orw, orl, orq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_or_i16, 16, orb, orw, orl, orq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_or_i32, 32, orb, orw, orl, orq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_or_i64, 64, orb, orw, orl, orq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_xor_i8, 8, xorb, xorw, xorl, xorq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_xor_i16, 16, xorb, xorw, xorl, xorq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_xor_i32, 32, xorb, xorw, xorl, xorq
DEF_ATOMIC_BITOP lang_rt_atomic_fetch_xor_i64, 64, xorb, xorw, xorl, xorq

/* ===================================================================== */
/* Raw futex wrappers                                                     */
/* ===================================================================== */

/* int64_t lang_rt_futex_wait(void *addr, int32_t expected, int64_t timeout_ns)
 * timeout_ns < 0 waits indefinitely; otherwise a relative timeout.
 * Returns 0 on wake, -EAGAIN if *addr != expected, -ETIMEDOUT, -EINTR,
 * or another negative errno from futex(2). */
.globl lang_rt_futex_wait
.type lang_rt_futex_wait, @function
lang_rt_futex_wait:
    subq $32, %rsp
    xorl %r10d, %r10d
    testq %rdx, %rdx
    js .Lfw_ready
    movq %rdx, %rax
    xorq %rdx, %rdx
    movl $1000000000, %ecx
    divq %rcx                 /* rax = seconds, rdx = nanoseconds */
    movq %rax, 0(%rsp)
    movq %rdx, 8(%rsp)
    movq %rsp, %r10
.Lfw_ready:
    movl %esi, %edx           /* expected */
    movl $FUTEX_WAIT, %esi
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_FUTEX, %eax
    syscall
    addq $32, %rsp
    ret
.size lang_rt_futex_wait, .-lang_rt_futex_wait

/* int64_t lang_rt_futex_wake(void *addr, int32_t count) */
.globl lang_rt_futex_wake
.type lang_rt_futex_wake, @function
lang_rt_futex_wake:
    movl %esi, %edx           /* count */
    movl $FUTEX_WAKE, %esi
    xorl %r10d, %r10d
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_FUTEX, %eax
    syscall
    ret
.size lang_rt_futex_wake, .-lang_rt_futex_wake

/* ===================================================================== */
/* Mutex handles: fair FIFO turnstile, robust poisoning, owner-checked   */
/* ===================================================================== */

/* int64_t lang_rt_mutex_create(void)
 * Legacy untyped mutex creation (no embedded payload). */
.globl lang_rt_mutex_create
.type lang_rt_mutex_create, @function
lang_rt_mutex_create:
    xorl %edi, %edi
    xorl %esi, %esi
    jmp .Lmutex_create_common
.size lang_rt_mutex_create, .-lang_rt_mutex_create

/* int64_t lang_rt_mutex_create_typed(uint64_t payload_size,
 *                                     const void *init) */
.globl lang_rt_mutex_create_typed
.type lang_rt_mutex_create_typed, @function
lang_rt_mutex_create_typed:
    testq %rdi, %rdi
    jz .Lmct_bad
    cmpq $LOCK_PAYLOAD_MAX, %rdi
    ja .Lmct_bad
    jmp .Lmutex_create_common
.Lmct_bad:
    movq $-ERR_EINVAL, %rax
    ret
.size lang_rt_mutex_create_typed, .-lang_rt_mutex_create_typed

.Lmutex_create_common:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12           /* payload_size */
    movq %rsi, %r13           /* init pointer (or NULL) */
    leaq MUTEX_PAYLOAD_OFF(%r12), %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lmc_nomem
    movq %rax, %rbx
    movq $1, OBJ_REF(%rbx)
    movl $0, MUTEX_LOCK(%rbx)
    movl $0, MUTEX_STATE(%rbx)
    movl $0, MUTEX_OWNER(%rbx)
    movl $0, MUTEX_POISON(%rbx)
    movq $0, MUTEX_OWNER_TCB(%rbx)
    movq $0, MUTEX_WAIT_HEAD(%rbx)
    movq $0, MUTEX_WAIT_TAIL(%rbx)
    movl $0, MUTEX_WAITERS(%rbx)
    movl %r12d, MUTEX_PAYLOAD_SIZE(%rbx)
    testq %r12, %r12
    jz .Lmc_payload_done
    leaq MUTEX_PAYLOAD_OFF(%rbx), %rdi
    xorl %esi, %esi
    movq %r12, %rdx
    call lang_rt_memset
    testq %r13, %r13
    jz .Lmc_payload_done
    leaq MUTEX_PAYLOAD_OFF(%rbx), %rdi
    movq %r13, %rsi
    movq %r12, %rdx
    call lang_rt_memcpy
.Lmc_payload_done:
    leaq lang_rt_mutex_handles(%rip), %rdi
    movq %rbx, %rsi
    call .Lhandle_insert
    cmpq $-1, %rax
    je .Lmc_full
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lmc_full:
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EAGAIN, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lmc_nomem:
    movq $-ERR_ENOMEM, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Internal helper: unlink waiter node rsi from mutex rdi's FIFO queue.
 * Caller holds MUTEX_LOCK(rdi).  Clobbers rax, rcx. */
.Lmutex_unlink_waiter_locked:
    movq MW_PREV(%rsi), %rax
    movq MW_NEXT(%rsi), %rcx
    testq %rax, %rax
    jz .Lmuw_head
    movq %rcx, MW_NEXT(%rax)
    jmp .Lmuw_tail
.Lmuw_head:
    movq %rcx, MUTEX_WAIT_HEAD(%rdi)
.Lmuw_tail:
    testq %rcx, %rcx
    jz .Lmuw_is_tail
    movq %rax, MW_PREV(%rcx)
    jmp .Lmuw_done
.Lmuw_is_tail:
    movq %rax, MUTEX_WAIT_TAIL(%rdi)
.Lmuw_done:
    movq $0, MW_NEXT(%rsi)
    movq $0, MW_PREV(%rsi)
    decl MUTEX_WAITERS(%rdi)
    ret

/* Internal helper: release or hand off ownership of mutex rdi to the head
 * of its FIFO waiter queue.  Caller holds MUTEX_LOCK(rdi); futex_wake runs
 * while MUTEX_LOCK is still held so the stack waiter node remains valid
 * until wake returns.  Preserves callee-saved registers. */
.Lmutex_handoff_locked:
    movq MUTEX_WAIT_HEAD(%rdi), %rdx
    testq %rdx, %rdx
    jz .Lmho_unlock
    movq MW_NEXT(%rdx), %rax
    movq %rax, MUTEX_WAIT_HEAD(%rdi)
    testq %rax, %rax
    jz .Lmho_empty
    movq $0, MW_PREV(%rax)
    jmp .Lmho_assign
.Lmho_empty:
    movq $0, MUTEX_WAIT_TAIL(%rdi)
.Lmho_assign:
    movq $0, MW_NEXT(%rdx)
    movq $0, MW_PREV(%rdx)
    decl MUTEX_WAITERS(%rdi)
    movl $1, MUTEX_STATE(%rdi)
    movl MW_TID(%rdx), %eax
    movl %eax, MUTEX_OWNER(%rdi)
    movq MW_TCB(%rdx), %rax
    movq %rax, MUTEX_OWNER_TCB(%rdi)
    movl $1, MW_STATE(%rdx)
    leaq MW_STATE(%rdx), %rdi
    movl $1, %esi
    jmp lang_rt_futex_wake
.Lmho_unlock:
    movl $0, MUTEX_STATE(%rdi)
    movl $0, MUTEX_OWNER(%rdi)
    movq $0, MUTEX_OWNER_TCB(%rdi)
    ret

/* int64_t lang_rt_mutex_lock(int64_t mutex) */
.globl lang_rt_mutex_lock
.type lang_rt_mutex_lock, @function
lang_rt_mutex_lock:
    movq $-1, %rsi            /* infinite timeout */
    movl $1, %edx             /* cancellable */
    jmp .Lmutex_lock_core
.size lang_rt_mutex_lock, .-lang_rt_mutex_lock

/* int64_t lang_rt_mutex_lock_timeout(int64_t mutex, int64_t timeout_ns) */
.globl lang_rt_mutex_lock_timeout
.type lang_rt_mutex_lock_timeout, @function
lang_rt_mutex_lock_timeout:
    movl $1, %edx             /* cancellable */
    jmp .Lmutex_lock_core
.size lang_rt_mutex_lock_timeout, .-lang_rt_mutex_lock_timeout

/* Common mutex lock: rdi=mutex handle, rsi=timeout_ns, edx=cancellable.
 * Provides fair FIFO turnstile handoff, recursive-lock detection (-EDEADLK),
 * owner-death poisoning (-EOWNERDEAD), and timed/untimed wait-graph cycle
 * detection. */
.Lmutex_lock_core:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %rbp
    subq $40, %rsp            /* 0..31: MutexWaiter node; 32: raw timeout */
    movl %edx, %r14d
    movq %rsi, 32(%rsp)
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lml_invalid
    movq %rax, %rbx
    movq 32(%rsp), %rdi
    call .Ltimeout_deadline
    testq %rax, %rax
    js .Lml_badtime
    movq %rax, %r13           /* absolute deadline */
    call .Lcancel_tcb
    movq %rax, %r15           /* self TCB */
    call .Los_tid
    movl %eax, %ebp           /* self tid */

    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $MUTEX_DESTROYED, MUTEX_STATE(%rbx)
    je .Lml_destroyed_locked
    cmpl $0, MUTEX_POISON(%rbx)
    jne .Lml_poison_locked
    cmpl $0, MUTEX_STATE(%rbx)
    jne .Lml_contended
    cmpq $0, MUTEX_WAIT_HEAD(%rbx)
    jne .Lml_contended
    /* Fast uncontended acquisition. */
    movl $1, MUTEX_STATE(%rbx)
    movl %ebp, MUTEX_OWNER(%rbx)
    movq %r15, MUTEX_OWNER_TCB(%rbx)
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    incl TCB_HELD(%r15)
    xorl %r12d, %r12d
    jmp .Lml_release

.Lml_contended:
    /* Self-recursion check: non-zero timeout (timed or untimed) returns
     * -EDEADLK; timeout_ns == 0 is a non-blocking poll -> -ETIMEDOUT. */
    cmpq $0, 32(%rsp)
    je .Lml_zero_timeout_locked
    cmpq %r15, MUTEX_OWNER_TCB(%rbx)
    je .Lml_selfdead_locked
    /* Enqueue stack-allocated FIFO waiter node before releasing MUTEX_LOCK. */
    leaq 0(%rsp), %rcx        /* mw */
    movq $0, MW_NEXT(%rcx)
    movq MUTEX_WAIT_TAIL(%rbx), %rax
    movq %rax, MW_PREV(%rcx)
    movq %r15, MW_TCB(%rcx)
    movl %ebp, MW_TID(%rcx)
    movl $0, MW_STATE(%rcx)
    testq %rax, %rax
    jz .Lml_q_empty
    movq %rcx, MW_NEXT(%rax)
    jmp .Lml_q_tail
.Lml_q_empty:
    movq %rcx, MUTEX_WAIT_HEAD(%rbx)
.Lml_q_tail:
    movq %rcx, MUTEX_WAIT_TAIL(%rbx)
    incl MUTEX_WAITERS(%rbx)
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock

    /* Register wait-graph edge (timed or untimed) and check for cycles. */
    movl $WFG_MUTEX, %esi
    cmpq $0, 32(%rsp)
    jl .Lml_wfg_add
    orl $WFG_FLAG_TIMED, %esi
.Lml_wfg_add:
    movq %rbx, %rdi
    xorl %edx, %edx
    call .Lwfg_add
    testl %eax, %eax
    jz .Lml_wait_loop
    movq $-ERR_EDEADLK, %r12
    jmp .Lml_abort_wait

.Lml_wait_loop:
    leaq MW_STATE(%rsp), %rdi
    xorl %esi, %esi
    movq %r13, %rdx
    movl %r14d, %ecx
    call .Lwait_deadline
    testq %rax, %rax
    js .Lml_wait_err
    /* Acquire MUTEX_LOCK to synchronize with handoff/poison futex_wake
     * before inspecting MW_STATE and popping the stack node. */
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_lock
    movl MW_STATE(%rsp), %eax
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    testl %eax, %eax
    jz .Lml_wait_loop         /* spurious wakeup: keep waiting */
    cmpl $1, %eax
    je .Lml_handed_off
    cmpl $2, %eax
    je .Lml_poison_after
    movq $-ERR_EINVAL, %r12
    jmp .Lml_release

.Lml_handed_off:
    incl TCB_HELD(%r15)
    xorl %r12d, %r12d
    jmp .Lml_release

.Lml_poison_after:
    movq $-ERR_EOWNERDEAD, %r12
    jmp .Lml_release

.Lml_wait_err:
    movq %rax, %r12
.Lml_abort_wait:
    /* Synchronize under MUTEX_LOCK before leaving: if ownership was already
     * handed off to us concurrently, pass the baton to the next FIFO waiter
     * (or unlock) so ownership is never leaked on timeout/cancel/deadlock. */
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_lock
    movl MW_STATE(%rsp), %eax
    testl %eax, %eax
    jnz .Lml_abort_woken
    movq %rbx, %rdi
    leaq 0(%rsp), %rsi
    call .Lmutex_unlink_waiter_locked
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    jmp .Lml_release
.Lml_abort_woken:
    cmpl $1, %eax
    jne .Lml_abort_not_owner
    movq %rbx, %rdi
    call .Lmutex_handoff_locked
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    jmp .Lml_release
.Lml_abort_not_owner:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    cmpl $2, %eax
    jne .Lml_release
    movq $-ERR_EOWNERDEAD, %r12
    jmp .Lml_release

.Lml_zero_timeout_locked:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_ETIMEDOUT, %r12
    jmp .Lml_release
.Lml_selfdead_locked:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EDEADLK, %r12
    jmp .Lml_release
.Lml_poison_locked:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EOWNERDEAD, %r12
    jmp .Lml_release
.Lml_destroyed_locked:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r12
.Lml_release:
    call .Lwfg_clear          /* before the mutex reference is dropped */
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rax
    jmp .Lml_done
.Lml_badtime:
    movq %rax, %r12
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rax
    jmp .Lml_done
.Lml_invalid:
    movq $-ERR_EINVAL, %rax
.Lml_done:
    addq $40, %rsp
    popq %rbp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* ---- Wait-for graph --------------------------------------------------
 *
 * Nodes are thread/task TCBs (.Lcancel_tcb identity).  Every blocked wait
 * (both untimed and timed with timeout_ns > 0) publishes at most one
 * outgoing edge: TCB_JOIN_TARGET (join) or TCB_WAIT_OBJ/TCB_WAIT_KIND
 * (mutex, rwlock, once, condvar, channel).  WFG_FLAG_TIMED in TCB_WAIT_KIND
 * distinguishes finite-timeout edges from untimed edges.  All edges and
 * multi-waiter lists (COND_WAITER_TCB, CHAN_SEND_WAIT_TCB, CHAN_RECV_WAIT_TCB
 * linked via TCB_WAIT_NEXT/TCB_WAIT_PREV) are updated only under
 * lang_rt_join_graph_lock, and every waiter clears its edge before leaving.
 *
 * Lifetime: a waiter's operation reference keeps its object alive while the
 * edge is published.  Owner TCBs are kept alive by .Lwfg_thread_exit, which
 * poisons held mutexes/rwlocks, clears owner records, and passes through
 * lang_rt_join_graph_lock before the TCB can be freed or reused. */

/* Resolve the holder a blocked waiter depends on.  rdi = wait object,
 * esi = masked WFG_* kind, r11 = per-edge auxiliary pointer (TCB_WAIT_AUX;
 * for a condvar this is the associated mutex object).  Returns rax = TCB
 * or 0.  Clobbers rax only. */
.Lwfg_holder_aux:
    cmpl $WFG_MUTEX, %esi
    je .Lwh_mutex
    cmpl $WFG_ONCE, %esi
    je .Lwh_once
    cmpl $WFG_COND, %esi
    je .Lwh_cond
    cmpl $WFG_CHAN_SEND, %esi
    je .Lwh_chans
    cmpl $WFG_CHAN_RECV, %esi
    je .Lwh_chanr
    movq RW_OWNER(%rdi), %rax
    testq %rax, %rax
    jnz .Lwh_ret
    cmpl $WFG_RW_WRITE, %esi
    jne .Lwh_ret
    movq RW_READER(%rdi), %rax
.Lwh_ret:
    ret
.Lwh_mutex:
    movq MUTEX_OWNER_TCB(%rdi), %rax
    ret
.Lwh_once:
    movq ONCE_RUNNER(%rdi), %rax
    ret
.Lwh_cond:
    testq %r11, %r11
    jz .Lwh_zero
    movq MUTEX_OWNER_TCB(%r11), %rax
    ret
.Lwh_chans:
    movq CHAN_RECV_WAIT_TCB(%rdi), %rax
    ret
.Lwh_chanr:
    movq CHAN_SEND_WAIT_TCB(%rdi), %rax
    ret
.Lwh_zero:
    xorl %eax, %eax
    ret

/* Internal helper (graph lock held): unlink TCB rdx from its current
 * condvar/channel waiter list (if any) and clear TCB_WAIT_* fields.
 * Clobbers rax, rcx, r8, r9, r10.  Preserves rdx. */
.Lwfg_unlink_locked:
    movq TCB_WAIT_OBJ(%rdx), %r8
    testq %r8, %r8
    jz .Lwul_ret
    movl TCB_WAIT_KIND(%rdx), %ecx
    andl $WFG_KIND_MASK, %ecx
    cmpl $WFG_COND, %ecx
    jne .Lwul_chk_cs
    leaq COND_WAITER_TCB(%r8), %r9
    jmp .Lwul_do_unlink
.Lwul_chk_cs:
    cmpl $WFG_CHAN_SEND, %ecx
    jne .Lwul_chk_cr
    leaq CHAN_SEND_WAIT_TCB(%r8), %r9
    jmp .Lwul_do_unlink
.Lwul_chk_cr:
    cmpl $WFG_CHAN_RECV, %ecx
    jne .Lwul_zero
    leaq CHAN_RECV_WAIT_TCB(%r8), %r9
.Lwul_do_unlink:
    movq TCB_WAIT_PREV(%rdx), %rax
    movq TCB_WAIT_NEXT(%rdx), %r10
    testq %rax, %rax
    jz .Lwul_is_head
    movq %r10, TCB_WAIT_NEXT(%rax)
    jmp .Lwul_fix_next
.Lwul_is_head:
    cmpq %rdx, (%r9)
    jne .Lwul_fix_next
    movq %r10, (%r9)
.Lwul_fix_next:
    testq %r10, %r10
    jz .Lwul_zero
    movq %rax, TCB_WAIT_PREV(%r10)
.Lwul_zero:
    movq $0, TCB_WAIT_OBJ(%rdx)
    movq $0, TCB_WAIT_AUX(%rdx)
    movq $0, TCB_WAIT_NEXT(%rdx)
    movq $0, TCB_WAIT_PREV(%rdx)
    movl $0, TCB_WAIT_KIND(%rdx)
.Lwul_ret:
    ret

/* Graph lock held.  rdi = first TCB (or 0), rdx = waiting TCB, r8d =
 * speculative-channel flag (set for lock-wait edge additions).  Returns
 * eax = 1 if the chain from rdi reaches rdx, else 0.  A cancelled TCB
 * (either the caller or any node along the chain) breaks the chain so
 * cancel+join races never report false deadlocks.
 * Untimed channel waiters trigger speculative cycle detection for lock
 * waits (r8d != 0); timed channel waiters do not trigger speculative cycles
 * (they time out on their own unless a real cycle leads back to rdx).
 * Clobbers rax/rcx/rsi/rdi/r8/r10/r11; preserves rdx and r9. */
.Lwfg_walk:
    cmpl $0, TCB_CANCEL(%rdx)
    jne .Lww_none
    movl $WFG_MAX_HOPS, %ecx
.Lww_loop:
    testq %rdi, %rdi
    jz .Lww_none
    /* A cancelled waiter is about to leave its wait; break the chain before
     * treating it as a blocking cycle, including when it is the start node. */
    cmpl $0, TCB_CANCEL(%rdi)
    jne .Lww_none
    cmpq %rdx, %rdi
    je .Lww_cycle
    decl %ecx
    jz .Lww_none
    movq TCB_JOIN_TARGET(%rdi), %rax
    testq %rax, %rax
    jnz .Lww_follow
    movl TCB_WAIT_KIND(%rdi), %esi
    movq TCB_WAIT_OBJ(%rdi), %r10
    testq %r10, %r10
    jz .Lww_none
    movq TCB_WAIT_AUX(%rdi), %r11
    movl %esi, %eax
    andl $WFG_KIND_MASK, %esi
    movq %r10, %rdi
    cmpl $WFG_CHAN_SEND, %esi
    je .Lww_chan_node
    cmpl $WFG_CHAN_RECV, %esi
    je .Lww_chan_node
    jmp .Lww_resolve
.Lww_chan_node:
    testl $WFG_FLAG_TIMED, %eax
    jnz .Lww_chan_list
    testl %r8d, %r8d
    jnz .Lww_cycle
.Lww_chan_list:
    /* Scan opposite-side waiter list: direct match with rdx is a cycle;
     * otherwise follow the first non-cancelled parked waiter. */
    call .Lwfg_holder_aux
    xorl %r10d, %r10d          /* first non-cancelled candidate */
.Lww_cl_loop:
    testq %rax, %rax
    jz .Lww_cl_done
    cmpq %rdx, %rax
    je .Lww_cycle
    testq %r10, %r10
    jnz .Lww_cl_next
    cmpl $0, TCB_CANCEL(%rax)
    jne .Lww_cl_next
    movq %rax, %r10
.Lww_cl_next:
    movq TCB_WAIT_NEXT(%rax), %rax
    jmp .Lww_cl_loop
.Lww_cl_done:
    movq %r10, %rdi
    jmp .Lww_loop
.Lww_resolve:
    call .Lwfg_holder_aux
    movq %rax, %rdi
    jmp .Lww_loop
.Lww_follow:
    movq %rax, %rdi
    jmp .Lww_loop
.Lww_none:
    xorl %eax, %eax
    ret
.Lww_cycle:
    movl $1, %eax
    ret

/* rdi = object the caller is about to wait on, esi = WFG_* kind (optionally
 * OR'd with WFG_FLAG_TIMED), rdx = auxiliary holder pointer (associated
 * mutex object for condvar).  Returns eax = 1 if the wait would close a
 * cycle, else 0 with the edge published.  Idempotent across retry loops.
 * Callers must run .Lwfg_clear before dropping their object reference.
 * Clobbers caller-saved registers. */
.Lwfg_add:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    subq $8, %rsp
    movq %rdi, %rbx
    movl %esi, %r12d
    movq %rdx, %r13
    call .Lcancel_tcb
    movq %rax, %r14           /* waiting TCB */
    leaq lang_rt_join_graph_lock(%rip), %rdi
    call .Lspin_lock
    /* Clear any stale edge on this TCB before re-evaluating (idempotent). */
    movq %r14, %rdx
    call .Lwfg_unlink_locked
    /* If caller is already cancelled, do not report a false deadlock. */
    cmpl $0, TCB_CANCEL(%r14)
    jne .Lwa_cancelled
    movl %r12d, %esi
    andl $WFG_KIND_MASK, %esi
    movq %rbx, %rdi
    movq %r13, %r11
    call .Lwfg_holder_aux
    movq %rax, %rdi
    movq %r14, %rdx
    xorl %r8d, %r8d
    movl %r12d, %ecx
    andl $WFG_KIND_MASK, %ecx
    cmpl $WFG_MUTEX, %ecx
    je .Lwa_spec
    cmpl $WFG_ONCE, %ecx
    je .Lwa_spec
    cmpl $WFG_RW_READ, %ecx
    je .Lwa_spec
    cmpl $WFG_RW_WRITE, %ecx
    jne .Lwa_walk
.Lwa_spec:
    movl $1, %r8d
.Lwa_walk:
    call .Lwfg_walk
    testl %eax, %eax
    jnz .Lwa_unlock
    movl %r12d, TCB_WAIT_KIND(%r14)
    movq %rbx, TCB_WAIT_OBJ(%r14)
    movq %r13, TCB_WAIT_AUX(%r14)
    movq $0, TCB_WAIT_NEXT(%r14)
    movq $0, TCB_WAIT_PREV(%r14)
    movl %r12d, %ecx
    andl $WFG_KIND_MASK, %ecx
    cmpl $WFG_COND, %ecx
    jne .Lwa_chk_cs
    leaq COND_WAITER_TCB(%rbx), %r9
    jmp .Lwa_link_list
.Lwa_chk_cs:
    cmpl $WFG_CHAN_SEND, %ecx
    jne .Lwa_chk_cr
    leaq CHAN_SEND_WAIT_TCB(%rbx), %r9
    jmp .Lwa_link_list
.Lwa_chk_cr:
    cmpl $WFG_CHAN_RECV, %ecx
    jne .Lwa_zero_ok
    leaq CHAN_RECV_WAIT_TCB(%rbx), %r9
.Lwa_link_list:
    movq (%r9), %rax
    movq %rax, TCB_WAIT_NEXT(%r14)
    movq $0, TCB_WAIT_PREV(%r14)
    testq %rax, %rax
    jz .Lwa_link_head
    movq %r14, TCB_WAIT_PREV(%rax)
.Lwa_link_head:
    movq %r14, (%r9)
.Lwa_zero_ok:
    xorl %eax, %eax
    jmp .Lwa_unlock
.Lwa_cancelled:
    xorl %eax, %eax
.Lwa_unlock:
    leaq lang_rt_join_graph_lock(%rip), %rdi
    call .Lspin_unlock        /* preserves rax */
    addq $8, %rsp
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Remove the current TCB's object edge, if any, and unlink it from any
 * condvar/channel waiter list.  Clobbers caller-saved. */
.Lwfg_clear:
    call .Lcancel_tcb
    cmpq $0, TCB_WAIT_OBJ(%rax)  /* only written by its owner */
    je .Lwc_graph_ret
    movq %rax, %rdx
    leaq lang_rt_join_graph_lock(%rip), %rdi
    call .Lspin_lock
    call .Lwfg_unlink_locked
    leaq lang_rt_join_graph_lock(%rip), %rdi
    call .Lspin_unlock
.Lwc_graph_ret:
    ret

/* rdi = TCB whose entry function has returned.  Poisons every mutex and
 * rwlock it still owns (waking blocked waiters with -EOWNERDEAD) and clears
 * tracked reader records.  Runs on the exiting thread before the TCB is
 * published as finished.  The table scan happens only when TCB_HELD != 0. */
.Lwfg_thread_exit:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %rbx
    cmpl $0, TCB_HELD(%rbx)
    je .Lwx_barrier
    movl $0, TCB_HELD(%rbx)
    leaq lang_rt_mutex_handles(%rip), %r12
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_lock
    movq HANDLE_DESC_ENTRIES(%r12), %r13
    movq HANDLE_DESC_CAP(%r12), %r14
    testq %r13, %r13
    jz .Lwx_mutex_done
.Lwx_mutex_loop:
    movq (%r13), %r15
    testq %r15, %r15
    jz .Lwx_mutex_next
    cmpq %rbx, MUTEX_OWNER_TCB(%r15)
    jne .Lwx_mutex_next
    leaq MUTEX_LOCK(%r15), %rdi
    call .Lspin_lock
    cmpq %rbx, MUTEX_OWNER_TCB(%r15)
    jne .Lwx_mutex_unlock
    movl $0, MUTEX_OWNER(%r15)
    movq $0, MUTEX_OWNER_TCB(%r15)
    movl $1, MUTEX_POISON(%r15)
    /* Drain FIFO waiter queue and wake every blocked waiter with state=2
     * (-EOWNERDEAD) while MUTEX_LOCK keeps their stack nodes alive. */
.Lwx_mutex_drain:
    movq MUTEX_WAIT_HEAD(%r15), %rax
    testq %rax, %rax
    jz .Lwx_mutex_unlock
    movq MW_NEXT(%rax), %rcx
    movq %rcx, MUTEX_WAIT_HEAD(%r15)
    testq %rcx, %rcx
    jz .Lwx_mutex_dempty
    movq $0, MW_PREV(%rcx)
    jmp .Lwx_mutex_dwake
.Lwx_mutex_dempty:
    movq $0, MUTEX_WAIT_TAIL(%r15)
.Lwx_mutex_dwake:
    movq $0, MW_NEXT(%rax)
    movq $0, MW_PREV(%rax)
    decl MUTEX_WAITERS(%r15)
    movl $2, MW_STATE(%rax)
    leaq MW_STATE(%rax), %rdi
    movl $1, %esi
    call lang_rt_futex_wake
    jmp .Lwx_mutex_drain
.Lwx_mutex_unlock:
    leaq MUTEX_LOCK(%r15), %rdi
    call .Lspin_unlock
.Lwx_mutex_next:
    addq $HANDLE_ENTRY_BYTES, %r13
    decq %r14
    jnz .Lwx_mutex_loop
.Lwx_mutex_done:
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_unlock
    leaq lang_rt_rwlock_handles(%rip), %r12
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_lock
    movq HANDLE_DESC_ENTRIES(%r12), %r13
    movq HANDLE_DESC_CAP(%r12), %r14
    testq %r13, %r13
    jz .Lwx_rw_done
.Lwx_rw_loop:
    movq (%r13), %r15
    testq %r15, %r15
    jz .Lwx_rw_next
    cmpq %rbx, RW_OWNER(%r15)
    je .Lwx_rw_fix
    cmpq %rbx, RW_READER(%r15)
    jne .Lwx_rw_next
.Lwx_rw_fix:
    leaq RW_LOCK(%r15), %rdi
    call .Lspin_lock
    cmpq %rbx, RW_READER(%r15)
    jne .Lwx_rw_writer
    movq $0, RW_READER(%r15)
.Lwx_rw_writer:
    cmpq %rbx, RW_OWNER(%r15)
    jne .Lwx_rw_unlock
    movq $0, RW_OWNER(%r15)
    movl $1, RW_POISON(%r15)
    incl RW_EPOCH(%r15)
.Lwx_rw_unlock:
    leaq RW_LOCK(%r15), %rdi
    call .Lspin_unlock
    leaq RW_EPOCH(%r15), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
.Lwx_rw_next:
    addq $HANDLE_ENTRY_BYTES, %r13
    decq %r14
    jnz .Lwx_rw_loop
.Lwx_rw_done:
    leaq HANDLE_DESC_LOCK(%r12), %rdi
    call .Lspin_unlock
.Lwx_barrier:
    /* Wait out any walk that read this TCB from an owner record. */
    leaq lang_rt_join_graph_lock(%rip), %rdi
    call .Lspin_lock
    call .Lspin_unlock
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_mutex_trylock(int64_t mutex) */
.globl lang_rt_mutex_trylock
.type lang_rt_mutex_trylock, @function
lang_rt_mutex_trylock:
    pushq %rbx
    pushq %r12
    pushq %r13
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lmt_invalid
    movq %rax, %rbx
    call .Lcancel_tcb
    movq %rax, %r13           /* self TCB */
    call .Los_tid
    movl %eax, %r12d          /* self tid */
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $MUTEX_DESTROYED, MUTEX_STATE(%rbx)
    je .Lmt_destroyed
    cmpl $0, MUTEX_POISON(%rbx)
    jne .Lmt_poison
    cmpl $0, MUTEX_STATE(%rbx)
    jne .Lmt_busy
    cmpq $0, MUTEX_WAIT_HEAD(%rbx)
    jne .Lmt_busy
    movl $1, MUTEX_STATE(%rbx)
    movl %r12d, MUTEX_OWNER(%rbx)
    movq %r13, MUTEX_OWNER_TCB(%rbx)
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    incl TCB_HELD(%r13)
    xorl %r12d, %r12d
    jmp .Lmt_release
.Lmt_poison:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EOWNERDEAD, %r12
    jmp .Lmt_release
.Lmt_busy:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EBUSY, %r12
    jmp .Lmt_release
.Lmt_destroyed:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r12
.Lmt_release:
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lmt_invalid:
    movq $-ERR_EINVAL, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_mutex_trylock, .-lang_rt_mutex_trylock

/* int64_t lang_rt_mutex_unlock(int64_t mutex)
 * Owner-checked unlock with poison recovery (-EOWNERDEAD -> unlock clears
 * poison) and fair FIFO handoff to the oldest waiting thread/task. */
.globl lang_rt_mutex_unlock
.type lang_rt_mutex_unlock, @function
lang_rt_mutex_unlock:
    pushq %rbx
    pushq %r12
    pushq %r13
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lmu_invalid
    movq %rax, %rbx
    call .Lcancel_tcb
    movq %rax, %r13           /* self TCB */
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $MUTEX_DESTROYED, MUTEX_STATE(%rbx)
    je .Lmu_destroyed
    cmpl $0, MUTEX_STATE(%rbx)
    je .Lmu_destroyed
    cmpl $0, MUTEX_POISON(%rbx)
    jne .Lmu_recover
    cmpq %r13, MUTEX_OWNER_TCB(%rbx)
    jne .Lmu_not_owner
    decl TCB_HELD(%r13)
    jmp .Lmu_handoff
.Lmu_recover:
    movl $0, MUTEX_POISON(%rbx)
.Lmu_handoff:
    movq %rbx, %rdi
    call .Lmutex_handoff_locked
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    xorl %r12d, %r12d
    jmp .Lmu_release
.Lmu_not_owner:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EPERM, %r12
    jmp .Lmu_release
.Lmu_destroyed:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r12
.Lmu_release:
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lmu_invalid:
    movq $-ERR_EINVAL, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_mutex_unlock, .-lang_rt_mutex_unlock

/* int64_t lang_rt_mutex_destroy(int64_t mutex) */
.globl lang_rt_mutex_destroy
.type lang_rt_mutex_destroy, @function
lang_rt_mutex_destroy:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lmd_invalid_noref
    movq %rax, %rbx
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $MUTEX_DESTROYED, MUTEX_STATE(%rbx)
    je .Lmd_already
    cmpl $0, MUTEX_STATE(%rbx)
    jne .Lmd_busy
    cmpl $0, MUTEX_WAITERS(%rbx)
    jne .Lmd_busy
    movl $MUTEX_DESTROYED, MUTEX_STATE(%rbx)
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq %r12, %rdi
    leaq lang_rt_mutex_handles(%rip), %rsi
    movq %rbx, %rdx
    call .Lhandle_unlink
    testq %rax, %rax
    jnz .Lmd_unlink_failed
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release         /* drop table reference */
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release         /* drop operation reference */
    xorl %eax, %eax
    jmp .Lmd_done
.Lmd_busy:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EBUSY, %r13
    jmp .Lmd_release_op
.Lmd_already:
    leaq MUTEX_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r13
    jmp .Lmd_release_op
.Lmd_unlink_failed:
    movq $-ERR_EINVAL, %r13
.Lmd_release_op:
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
    movq %r13, %rax
    jmp .Lmd_done
.Lmd_invalid_noref:
    movq $-ERR_EINVAL, %rax
.Lmd_done:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_mutex_destroy, .-lang_rt_mutex_destroy

/* int64_t lang_rt_mutex_get(int64_t mutex, void *out, uint64_t size)
 * Acquires the mutex, copies its embedded payload to out, and unlocks.
 * Returns 0, -EINVAL for bad handles/pointers/size mismatch, or the lock
 * error (e.g. -EDEADLK when called while already holding the mutex). */
.globl lang_rt_mutex_get
.type lang_rt_mutex_get, @function
lang_rt_mutex_get:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    testq %r14, %r14
    jz .Lmg_bad
    cmpq $LOCK_PAYLOAD_MAX, %r14
    ja .Lmg_bad
    testq %r13, %r13
    jz .Lmg_bad
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lmg_done
    movq %r12, %rdi
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lmg_unlock_inval
    movq %rax, %rbx
    movl MUTEX_PAYLOAD_SIZE(%rbx), %eax
    testl %eax, %eax
    jz .Lmg_release_inval
    cmpq %r14, %rax
    jne .Lmg_release_inval
    leaq MUTEX_PAYLOAD_OFF(%rbx), %rsi
    movq %r13, %rdi
    movq %r14, %rdx
    call lang_rt_memcpy
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    jmp .Lmg_done
.Lmg_release_inval:
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
.Lmg_unlock_inval:
    movq %r12, %rdi
    call lang_rt_mutex_unlock
.Lmg_bad:
    movq $-ERR_EINVAL, %rax
.Lmg_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_mutex_get, .-lang_rt_mutex_get

/* int64_t lang_rt_mutex_set(int64_t mutex, const void *value, uint64_t size) */
.globl lang_rt_mutex_set
.type lang_rt_mutex_set, @function
lang_rt_mutex_set:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    testq %r14, %r14
    jz .Lms_bad
    cmpq $LOCK_PAYLOAD_MAX, %r14
    ja .Lms_bad
    testq %r13, %r13
    jz .Lms_bad
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lms_done
    movq %r12, %rdi
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lms_unlock_inval
    movq %rax, %rbx
    movl MUTEX_PAYLOAD_SIZE(%rbx), %eax
    testl %eax, %eax
    jz .Lms_release_inval
    cmpq %r14, %rax
    jne .Lms_release_inval
    leaq MUTEX_PAYLOAD_OFF(%rbx), %rdi
    movq %r13, %rsi
    movq %r14, %rdx
    call lang_rt_memcpy
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    jmp .Lms_done
.Lms_release_inval:
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
.Lms_unlock_inval:
    movq %r12, %rdi
    call lang_rt_mutex_unlock
.Lms_bad:
    movq $-ERR_EINVAL, %rax
.Lms_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_mutex_set, .-lang_rt_mutex_set

/* int64_t lang_rt_mutex_guard_get(int64_t handle, void *ptr, uint64_t size) */
.globl lang_rt_mutex_guard_get
.type lang_rt_mutex_guard_get, @function
lang_rt_mutex_guard_get:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    testq %r14, %r14
    jz .Lmutex_guard_get_bad
    cmpq $LOCK_PAYLOAD_MAX, %r14
    ja .Lmutex_guard_get_bad
    testq %r13, %r13
    jz .Lmutex_guard_get_bad
    movq %r12, %rdi
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lmutex_guard_get_bad
    movq %rax, %rbx
    movl MUTEX_PAYLOAD_SIZE(%rbx), %eax
    testl %eax, %eax
    jz .Lmutex_guard_get_rel_bad
    cmpq %r14, %rax
    jne .Lmutex_guard_get_rel_bad
    leaq MUTEX_PAYLOAD_OFF(%rbx), %rsi
    movq %r13, %rdi
    movq %r14, %rdx
    call lang_rt_memcpy
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
    xorl %eax, %eax
    jmp .Lmutex_guard_get_done
.Lmutex_guard_get_rel_bad:
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
.Lmutex_guard_get_bad:
    movq $-ERR_EINVAL, %rax
.Lmutex_guard_get_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_mutex_guard_get, .-lang_rt_mutex_guard_get


/* int64_t lang_rt_mutex_guard_set(int64_t handle, void *ptr, uint64_t size) */
.globl lang_rt_mutex_guard_set
.type lang_rt_mutex_guard_set, @function
lang_rt_mutex_guard_set:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    testq %r14, %r14
    jz .Lmutex_guard_set_bad
    cmpq $LOCK_PAYLOAD_MAX, %r14
    ja .Lmutex_guard_set_bad
    testq %r13, %r13
    jz .Lmutex_guard_set_bad
    movq %r12, %rdi
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lmutex_guard_set_bad
    movq %rax, %rbx
    movl MUTEX_PAYLOAD_SIZE(%rbx), %eax
    testl %eax, %eax
    jz .Lmutex_guard_set_rel_bad
    cmpq %r14, %rax
    jne .Lmutex_guard_set_rel_bad
    leaq MUTEX_PAYLOAD_OFF(%rbx), %rdi
    movq %r13, %rsi
    movq %r14, %rdx
    call lang_rt_memcpy
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
    xorl %eax, %eax
    jmp .Lmutex_guard_set_done
.Lmutex_guard_set_rel_bad:
    movq %rbx, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
.Lmutex_guard_set_bad:
    movq $-ERR_EINVAL, %rax
.Lmutex_guard_set_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_mutex_guard_set, .-lang_rt_mutex_guard_set

/* ===================================================================== */
/* Bounded channels: ring of heap-owned messages + futex epoch waits     */
/* ===================================================================== */

/* int64_t lang_rt_chan_create(uint64_t capacity) */
.globl lang_rt_chan_create
.type lang_rt_chan_create, @function
lang_rt_chan_create:
    xorl %esi, %esi           /* untyped: elem_size = 0 */
    jmp .Lchan_create_common
.size lang_rt_chan_create, .-lang_rt_chan_create

/* int64_t lang_rt_chan_create_typed(uint64_t capacity, uint64_t elem_size) */
.globl lang_rt_chan_create_typed
.type lang_rt_chan_create_typed, @function
lang_rt_chan_create_typed:
    testq %rsi, %rsi
    jz .Lchan_typed_zero
    jmp .Lchan_create_common
.Lchan_typed_zero:
    movq $-ERR_EINVAL, %rax
    ret
.size lang_rt_chan_create_typed, .-lang_rt_chan_create_typed

/* Common create helper: rdi=capacity, rsi=elem_size (0 = untyped). */
.Lchan_create_common:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12           /* capacity */
    movq %rsi, %r13           /* elem_size */
    movq $0x7fffffff, %rax
    cmpq %rax, %r12
    ja .Lcc_inval
    cmpq %rax, %r13
    ja .Lcc_inval
    movl $CHAN_STRUCT_BYTES, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lcc_nomem
    movq %rax, %rbx
    movq $1, OBJ_REF(%rbx)
    movl $0, CHAN_STATE(%rbx)
    movl $0, CHAN_EPOCH(%rbx)
    movl $0, CHAN_ACTIVE(%rbx)
    movq $0, CHAN_COUNT(%rbx)
    movq $0, CHAN_HEAD(%rbx)
    movq $0, CHAN_TAIL(%rbx)
    movq %r12, CHAN_CAP(%rbx)
    movq $0, CHAN_SLOTS(%rbx)
    movq %r13, CHAN_ELEM_SIZE(%rbx)
    movl $0, CHAN_WAITERS(%rbx)
    movl $0, CHAN_RECV_WAITERS(%rbx)
    movq $0, CHAN_SEND_WAIT_TCB(%rbx)
    movq $0, CHAN_RECV_WAIT_TCB(%rbx)
    /* Capacity 0 is an unbuffered rendezvous channel: the internal ring
     * holds one in-flight slot and send blocks until recv consumes it.
     * CHAN_RING_CAP stays exactly capacity (or 1) so ring-slot sequence
     * numbers enforce the logical bound under concurrent producers. */
    movq %r12, %rax
    testq %rax, %rax
    jnz .Lcc_ring_cap_ok
    movl $1, %eax
.Lcc_ring_cap_ok:
    movq %rax, CHAN_RING_CAP(%rbx)
    movq %rax, %rdi
    shlq $5, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lcc_slots_nomem
    movq %rax, CHAN_SLOTS(%rbx)
    xorl %eax, %eax
.Lcc_init_slots:
    cmpq CHAN_RING_CAP(%rbx), %rax
    jae .Lcc_slots_ready
    movq %rax, %rdx
    shlq $5, %rdx
    movq CHAN_SLOTS(%rbx), %rcx
    movq %rax, CHAN_SLOT_SEQ(%rcx,%rdx)
    incq %rax
    jmp .Lcc_init_slots
.Lcc_slots_ready:
    leaq lang_rt_chan_handles(%rip), %rdi
    movq %rbx, %rsi
    call .Lhandle_insert
    cmpq $-1, %rax
    je .Lcc_full
    jmp .Lcc_done
.Lcc_full:
    movq %rbx, %rdi
    leaq .Lfree_chan_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EAGAIN, %rax
    jmp .Lcc_done
.Lcc_slots_nomem:
    movq %rbx, %rdi
    leaq .Lfree_chan_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_ENOMEM, %rax
    jmp .Lcc_done
.Lcc_nomem:
    movq $-ERR_ENOMEM, %rax
    jmp .Lcc_done
.Lcc_inval:
    movq $-ERR_EINVAL, %rax
.Lcc_done:
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_chan_elem_size(int64_t chan) */
.globl lang_rt_chan_elem_size
.type lang_rt_chan_elem_size, @function
lang_rt_chan_elem_size:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    leaq lang_rt_chan_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lce_invalid
    movq %rax, %rbx
    movq CHAN_ELEM_SIZE(%rbx), %r12
    movq %rbx, %rdi
    leaq .Lfree_chan_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rax
    jmp .Lce_done
.Lce_invalid:
    movq $-ERR_EINVAL, %rax
.Lce_done:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_chan_elem_size, .-lang_rt_chan_elem_size

/* int64_t lang_rt_chan_send(int64_t chan, const void *value, uint64_t size) */
.globl lang_rt_chan_send
.type lang_rt_chan_send, @function
lang_rt_chan_send:
    movq $-1, %r9             /* infinite timeout */
    xorl %r8d, %r8d           /* blocking */
    jmp .Lchan_send_impl
.size lang_rt_chan_send, .-lang_rt_chan_send

/* int64_t lang_rt_chan_send_timeout(int64_t chan, const void *value,
 *                                   uint64_t size, int64_t timeout_ns) */
.globl lang_rt_chan_send_timeout
.type lang_rt_chan_send_timeout, @function
lang_rt_chan_send_timeout:
    movq %rcx, %r9
    xorl %r8d, %r8d           /* blocking with timeout */
    jmp .Lchan_send_impl
.size lang_rt_chan_send_timeout, .-lang_rt_chan_send_timeout

/* int64_t lang_rt_chan_try_send(int64_t chan, const void *value,
 *                               uint64_t size) */
.globl lang_rt_chan_try_send
.type lang_rt_chan_try_send, @function
lang_rt_chan_try_send:
    movq $-1, %r9
    movl $1, %r8d             /* nonblocking */
    jmp .Lchan_send_impl
.size lang_rt_chan_try_send, .-lang_rt_chan_try_send

/* Atomic epoch bump + futex wake-all if waiters are present.
 * rdi = chan; preserves callee-saved registers. */
.Lchan_bump_wake:
    pushq %rbx
    movq %rdi, %rbx
    lock incl CHAN_EPOCH(%rbx)
    cmpl $0, CHAN_WAITERS(%rbx)
    je .Lcbw_done
    leaq CHAN_EPOCH(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
.Lcbw_done:
    popq %rbx
    ret

/* Common send helper: rdi=chan, rsi=value, rdx=size, r8d=nonblock,
 * r9=timeout_ns.  Lock-free MPMC ring enqueue with payload prepared
 * outside the claim window; close synchronizes via CHAN_ACTIVE. */
.Lchan_send_impl:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %rbp
    subq $24, %rsp
    movq %r9, 8(%rsp)         /* raw timeout */
    movl %r8d, %ebp
    movq %rsi, %r13           /* value */
    movq %rdx, %r14           /* size */
    leaq lang_rt_chan_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lcs_inval
    movq %rax, %r12
    movq CHAN_ELEM_SIZE(%r12), %rax
    testq %rax, %rax
    jz .Lcs_ptrcheck
    cmpq %r14, %rax
    jne .Lcs_badsize
.Lcs_ptrcheck:
    testq %r14, %r14
    jz .Lcs_deadline
    testq %r13, %r13
    jz .Lcs_fault
.Lcs_deadline:
    movq 8(%rsp), %rdi
    call .Ltimeout_deadline
    testq %rax, %rax
    js .Lcs_badtime
    movq %rax, 0(%rsp)
    xorl %r15d, %r15d         /* prepared message payload */
.Lcs_loop:
    cmpl $0, CHAN_STATE(%r12)
    jne .Lcs_closed
    /* Payloads up to 8 bytes live inline in the ring slot (no alloc);
     * larger payloads are prepared once the ring appears to have space. */
    testq %r14, %r14
    jz .Lcs_attempt
    cmpq $8, %r14
    jbe .Lcs_check_room
    testq %r15, %r15
    jnz .Lcs_attempt
.Lcs_check_room:
    movq CHAN_HEAD(%r12), %rax
    subq CHAN_TAIL(%r12), %rax
    movq CHAN_CAP(%r12), %rcx
    testq %rcx, %rcx
    jz .Lcs_has_room
    cmpq %rcx, %rax
    jae .Lcs_full
.Lcs_has_room:
    cmpq $8, %r14
    jbe .Lcs_attempt
    movq %r14, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lcs_nomem
    movq %rax, %r15
    movq %r15, %rdi
    movq %r13, %rsi
    movq %r14, %rcx
    cld
    rep movsb
.Lcs_attempt:
    lock incl CHAN_ACTIVE(%r12)
    cmpl $0, CHAN_STATE(%r12)
    jne .Lcs_attempt_closed
.Lcs_prod_retry:
    movq CHAN_HEAD(%r12), %rbx /* production position */
    movq CHAN_RING_CAP(%r12), %rcx
    leaq -1(%rcx), %rax
    testq %rcx, %rax
    jnz .Lcs_prod_div
    movq %rbx, %rdx
    andq %rax, %rdx            /* power-of-two capacity: pos & (cap-1) */
    jmp .Lcs_prod_slot
.Lcs_prod_div:
    movq %rbx, %rax
    xorl %edx, %edx
    divq %rcx
.Lcs_prod_slot:
    shlq $5, %rdx
    addq CHAN_SLOTS(%r12), %rdx /* rdx = slot */
    movq CHAN_SLOT_SEQ(%rdx), %rax
    subq %rbx, %rax            /* seq - pos */
    jz .Lcs_claim
    js .Lcs_claim_full
    jmp .Lcs_prod_retry
.Lcs_claim:
    movq %rbx, %rax
    leaq 1(%rbx), %rcx
    lock cmpxchgq %rcx, CHAN_HEAD(%r12)
    jne .Lcs_prod_retry
    movq %r15, CHAN_SLOT_PTR(%rdx)
    movq %r14, CHAN_SLOT_LEN(%rdx)
    testq %r15, %r15
    jnz .Lcs_publish
    testq %r14, %r14
    jz .Lcs_publish
    leaq CHAN_SLOT_INLINE(%rdx), %rdi
    movq %r13, %rsi
    movq %r14, %rcx
    cld
    rep movsb
.Lcs_publish:
    leaq 1(%rbx), %rax
    movq %rax, CHAN_SLOT_SEQ(%rdx) /* release slot (x86 TSO) */
    cmpq $0, CHAN_CAP(%r12)
    je .Lcs_rv_wait
    xorl %r15d, %r15d          /* ownership transferred */
    lock decl CHAN_ACTIVE(%r12)
    movq %r12, %rdi
    call .Lchan_bump_wake
    xorl %ebx, %ebx
    jmp .Lcs_release
.Lcs_rv_wait:
    /* Unbuffered rendezvous: the sender stays active until a receiver
     * consumes the slot (TAIL advances) or the operation is retracted on
     * timeout/cancel/close. */
    movq %r12, %rdi
    call .Lchan_bump_wake
    testl %ebp, %ebp
    jnz .Lcs_rv_try
.Lcs_rv_loop:
    movq CHAN_TAIL(%r12), %rax
    cmpq %rbx, %rax
    ja .Lcs_rv_done
    cmpl $0, CHAN_STATE(%r12)
    jne .Lcs_rv_retract_epipe
    cmpq $0, 8(%rsp)
    je .Lcs_rv_noedge
    movl $WFG_CHAN_SEND, %esi
    cmpq $0, 8(%rsp)
    jl .Lcs_rv_wfg
    orl $WFG_FLAG_TIMED, %esi
.Lcs_rv_wfg:
    movq %r12, %rdi
    xorl %edx, %edx
    call .Lwfg_add
    testl %eax, %eax
    jnz .Lcs_rv_deadlk
.Lcs_rv_noedge:
    movl CHAN_EPOCH(%r12), %eax
    lock incl CHAN_WAITERS(%r12)
    leaq CHAN_EPOCH(%r12), %rdi
    movl %eax, %esi
    movq 0(%rsp), %rdx
    movl $1, %ecx
    call .Lwait_deadline
    movq %rax, 16(%rsp)
    call .Lwfg_clear
    lock decl CHAN_WAITERS(%r12)
    movq 16(%rsp), %rax
    testq %rax, %rax
    jz .Lcs_rv_loop
    movq %rax, %rbp
    jmp .Lcs_rv_retract
.Lcs_rv_deadlk:
    movq $-ERR_EDEADLK, %rbp
    jmp .Lcs_rv_retract
.Lcs_rv_try:
    /* try_send succeeds only if a receiver is already parked (or won the
     * consume race), otherwise retract and return -EAGAIN. */
    cmpl $0, CHAN_RECV_WAITERS(%r12)
    jne .Lcs_rv_done
    movq $-ERR_EAGAIN, %rbp
    jmp .Lcs_rv_retract
.Lcs_rv_retract_epipe:
    movq $-ERR_EPIPE, %rbp
.Lcs_rv_retract:
    /* Retract only if no receiver consumed: CAS TAIL pos -> pos+1. */
    movq %rbx, %rax
    leaq 1(%rbx), %rcx
    lock cmpxchgq %rcx, CHAN_TAIL(%r12)
    je .Lcs_rv_retracted
.Lcs_rv_done:
    /* Receiver won the race: rendezvous completed successfully. */
    xorl %r15d, %r15d
    lock decl CHAN_ACTIVE(%r12)
    xorl %ebx, %ebx
    jmp .Lcs_release
.Lcs_rv_retracted:
    lock decl CHAN_ACTIVE(%r12)
    testq %r15, %r15
    jz .Lcs_rv_ret_err
    movq %r15, %rdi
    call lang_rt_free
    xorl %r15d, %r15d
.Lcs_rv_ret_err:
    movq %rbp, %rbx
    jmp .Lcs_release
.Lcs_claim_full:
    lock decl CHAN_ACTIVE(%r12)
.Lcs_full:
    testl %ebp, %ebp
    jnz .Lcs_full_nonblock
    cmpl $0, CHAN_STATE(%r12)
    jne .Lcs_closed
    cmpq $0, 8(%rsp)
    je .Lcs_full_noedge
    movl $WFG_CHAN_SEND, %esi
    cmpq $0, 8(%rsp)
    jl .Lcs_full_wfg
    orl $WFG_FLAG_TIMED, %esi
.Lcs_full_wfg:
    movq %r12, %rdi
    xorl %edx, %edx
    call .Lwfg_add
    testl %eax, %eax
    jnz .Lcs_full_deadlk
.Lcs_full_noedge:
    movl CHAN_EPOCH(%r12), %ebx
    lock incl CHAN_WAITERS(%r12)
    leaq CHAN_EPOCH(%r12), %rdi
    movl %ebx, %esi
    movq 0(%rsp), %rdx
    movl $1, %ecx
    call .Lwait_deadline
    movq %rax, 16(%rsp)
    call .Lwfg_clear
    lock decl CHAN_WAITERS(%r12)
    movq 16(%rsp), %rax
    testq %rax, %rax
    jz .Lcs_loop
    movq %rax, %rbx
    jmp .Lcs_free_fail
.Lcs_full_deadlk:
    movq $-ERR_EDEADLK, %rbx
    jmp .Lcs_free_fail
.Lcs_full_nonblock:
    movq $-ERR_EAGAIN, %rbx
    jmp .Lcs_free_fail
.Lcs_attempt_closed:
    lock decl CHAN_ACTIVE(%r12)
.Lcs_closed:
    movq $-ERR_EPIPE, %rbx
.Lcs_free_fail:
    testq %r15, %r15
    jz .Lcs_release
    movq %r15, %rdi
    call lang_rt_free
    xorl %r15d, %r15d
    jmp .Lcs_release
.Lcs_nomem:
    movq $-ERR_ENOMEM, %rbx
    jmp .Lcs_release
.Lcs_badsize:
    movq $-ERR_EINVAL, %rbx
    jmp .Lcs_release
.Lcs_badtime:
    movq %rax, %rbx
    jmp .Lcs_release
.Lcs_fault:
    movq $-ERR_EFAULT, %rbx
.Lcs_release:
    call .Lwfg_clear
    movq %r12, %rdi
    leaq .Lfree_chan_obj(%rip), %rsi
    call .Lobj_release
    movq %rbx, %rax
    jmp .Lcs_done
.Lcs_inval:
    movq $-ERR_EINVAL, %rax
.Lcs_done:
    addq $24, %rsp
    popq %rbp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_chan_recv(int64_t chan, void *out, uint64_t size) */
.globl lang_rt_chan_recv
.type lang_rt_chan_recv, @function
lang_rt_chan_recv:
    movq $-1, %r9             /* infinite timeout */
    xorl %r8d, %r8d           /* blocking */
    jmp .Lchan_recv_impl
.size lang_rt_chan_recv, .-lang_rt_chan_recv

/* int64_t lang_rt_chan_recv_timeout(int64_t chan, void *out, uint64_t size,
 *                                   int64_t timeout_ns) */
.globl lang_rt_chan_recv_timeout
.type lang_rt_chan_recv_timeout, @function
lang_rt_chan_recv_timeout:
    movq %rcx, %r9
    xorl %r8d, %r8d           /* blocking with timeout */
    jmp .Lchan_recv_impl
.size lang_rt_chan_recv_timeout, .-lang_rt_chan_recv_timeout

/* int64_t lang_rt_chan_try_recv(int64_t chan, void *out, uint64_t size) */
.globl lang_rt_chan_try_recv
.type lang_rt_chan_try_recv, @function
lang_rt_chan_try_recv:
    movq $-1, %r9
    movl $1, %r8d             /* nonblocking */
    jmp .Lchan_recv_impl
.size lang_rt_chan_try_recv, .-lang_rt_chan_try_recv

/* Common recv helper: rdi=chan, rsi=out, rdx=size, r8d=nonblock,
 * r9=timeout_ns.  Lock-free MPMC dequeue; payload copy/free occur after
 * releasing the ring slot. */
.Lchan_recv_impl:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %rbp
    subq $24, %rsp
    movq %r9, 8(%rsp)         /* raw timeout */
    movl %r8d, %ebp
    movq %rsi, %r13           /* out */
    movq %rdx, %r14           /* size */
    leaq lang_rt_chan_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lcr_inval
    movq %rax, %r12
    movq CHAN_ELEM_SIZE(%r12), %rax
    testq %rax, %rax
    jz .Lcr_ptrcheck
    cmpq %r14, %rax
    jne .Lcr_badsize
.Lcr_ptrcheck:
    testq %r14, %r14
    jz .Lcr_deadline
    testq %r13, %r13
    jz .Lcr_fault
.Lcr_deadline:
    movq 8(%rsp), %rdi
    call .Ltimeout_deadline
    testq %rax, %rax
    js .Lcr_badtime
    movq %rax, 0(%rsp)
.Lcr_loop:
    movq CHAN_TAIL(%r12), %rbx /* consumption position */
    movq CHAN_RING_CAP(%r12), %rcx
    leaq -1(%rcx), %rax
    testq %rcx, %rax
    jnz .Lcr_div
    movq %rbx, %rdx
    andq %rax, %rdx
    jmp .Lcr_slot
.Lcr_div:
    movq %rbx, %rax
    xorl %edx, %edx
    divq %rcx
.Lcr_slot:
    shlq $5, %rdx
    addq CHAN_SLOTS(%r12), %rdx /* rdx = slot */
    movq CHAN_SLOT_SEQ(%rdx), %rax
    leaq 1(%rbx), %rcx
    subq %rcx, %rax            /* seq - (pos+1) */
    jz .Lcr_consume
    js .Lcr_empty
    jmp .Lcr_loop
.Lcr_consume:
    cmpq CHAN_SLOT_LEN(%rdx), %r14
    jne .Lcr_mismatch
    movq %rbx, %rax
    leaq 1(%rbx), %rcx
    lock cmpxchgq %rcx, CHAN_TAIL(%r12)
    jne .Lcr_loop
    movq CHAN_SLOT_PTR(%rdx), %r15
    testq %r14, %r14
    jz .Lcr_release_slot
    testq %r15, %r15
    jnz .Lcr_release_slot
    /* Inline payload must be copied before the slot is published back. */
    movq %r13, %rdi
    leaq CHAN_SLOT_INLINE(%rdx), %rsi
    movq %r14, %rcx
    cld
    rep movsb
.Lcr_release_slot:
    movq CHAN_RING_CAP(%r12), %rax
    addq %rbx, %rax
    movq %rax, CHAN_SLOT_SEQ(%rdx) /* release slot to producers */
    movq %r12, %rdi
    call .Lchan_bump_wake
    testq %r14, %r14
    jz .Lcr_after_copy
    testq %r15, %r15
    jz .Lcr_ok
    movq %r13, %rdi
    movq %r15, %rsi
    movq %r14, %rcx
    cld
    rep movsb
.Lcr_after_copy:
    testq %r15, %r15
    jz .Lcr_ok
    movq %r15, %rdi
    call lang_rt_free
.Lcr_ok:
    xorl %ebx, %ebx
    jmp .Lcr_release
.Lcr_empty:
    cmpl $0, CHAN_STATE(%r12)
    jne .Lcr_closed_empty
    testl %ebp, %ebp
    jnz .Lcr_empty_nonblock
    cmpq $0, 8(%rsp)
    je .Lcr_empty_noedge
    movl $WFG_CHAN_RECV, %esi
    cmpq $0, 8(%rsp)
    jl .Lcr_empty_wfg
    orl $WFG_FLAG_TIMED, %esi
.Lcr_empty_wfg:
    movq %r12, %rdi
    xorl %edx, %edx
    call .Lwfg_add
    testl %eax, %eax
    jnz .Lcr_empty_deadlk
.Lcr_empty_noedge:
    movl CHAN_EPOCH(%r12), %ebx
    lock incl CHAN_WAITERS(%r12)
    lock incl CHAN_RECV_WAITERS(%r12)
    leaq CHAN_EPOCH(%r12), %rdi
    movl %ebx, %esi
    movq 0(%rsp), %rdx
    movl $1, %ecx
    call .Lwait_deadline
    movq %rax, %rbx
    call .Lwfg_clear
    lock decl CHAN_WAITERS(%r12)
    lock decl CHAN_RECV_WAITERS(%r12)
    testq %rbx, %rbx
    jz .Lcr_loop
    jmp .Lcr_release
.Lcr_empty_deadlk:
    movq $-ERR_EDEADLK, %rbx
    jmp .Lcr_release
.Lcr_empty_nonblock:
    movq $-ERR_EAGAIN, %rbx
    jmp .Lcr_release
.Lcr_closed_empty:
    movq $-ERR_ENODATA, %rbx
    jmp .Lcr_release
.Lcr_mismatch:
    movq $-ERR_EINVAL, %rbx
    jmp .Lcr_release
.Lcr_badsize:
    movq $-ERR_EINVAL, %rbx
    jmp .Lcr_release
.Lcr_badtime:
    movq %rax, %rbx
    jmp .Lcr_release
.Lcr_fault:
    movq $-ERR_EFAULT, %rbx
.Lcr_release:
    call .Lwfg_clear
    movq %r12, %rdi
    leaq .Lfree_chan_obj(%rip), %rsi
    call .Lobj_release
    movq %rbx, %rax
    jmp .Lcr_done
.Lcr_inval:
    movq $-ERR_EINVAL, %rax
.Lcr_done:
    addq $24, %rsp
    popq %rbp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_chan_close(int64_t chan) */
.globl lang_rt_chan_close
.type lang_rt_chan_close, @function
lang_rt_chan_close:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    leaq lang_rt_chan_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lch_invalid
    movq %rax, %rbx
    movl $1, %eax
    xchgl %eax, CHAN_STATE(%rbx) /* seq-cst close linearization */
    movq %rbx, %rdi
    call .Lchan_bump_wake        /* wake rendezvous/blocked senders first */
.Lch_wait_active:
    cmpl $0, CHAN_ACTIVE(%rbx)
    je .Lch_active_drained
    pause
    jmp .Lch_wait_active
.Lch_active_drained:
    movq %rbx, %rdi
    leaq .Lfree_chan_obj(%rip), %rsi
    call .Lobj_release
    xorl %eax, %eax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.Lch_invalid:
    movq $-ERR_EINVAL, %rax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_chan_close, .-lang_rt_chan_close

/* int64_t lang_rt_chan_destroy(int64_t chan) */
.globl lang_rt_chan_destroy
.type lang_rt_chan_destroy, @function
lang_rt_chan_destroy:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    leaq lang_rt_chan_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lcd_inval
    movq %rax, %rbx
    cmpl $1, CHAN_STATE(%rbx)
    jne .Lcd_busy
.Lcd_wait_active:
    cmpl $0, CHAN_ACTIVE(%rbx)
    je .Lcd_drain_loop
    pause
    jmp .Lcd_wait_active
.Lcd_drain_loop:
    movq CHAN_TAIL(%rbx), %r14
    movq CHAN_RING_CAP(%rbx), %rcx
    leaq -1(%rcx), %rax
    testq %rcx, %rax
    jnz .Lcd_div
    movq %r14, %rdx
    andq %rax, %rdx
    jmp .Lcd_slot
.Lcd_div:
    movq %r14, %rax
    xorl %edx, %edx
    divq %rcx
.Lcd_slot:
    shlq $5, %rdx
    addq CHAN_SLOTS(%rbx), %rdx
    movq CHAN_SLOT_SEQ(%rdx), %rax
    leaq 1(%r14), %rcx
    subq %rcx, %rax
    js .Lcd_drained
    jnz .Lcd_drain_loop
    movq %r14, %rax
    leaq 1(%r14), %rcx
    lock cmpxchgq %rcx, CHAN_TAIL(%rbx)
    jne .Lcd_drain_loop
    movq CHAN_SLOT_PTR(%rdx), %r15
    movq CHAN_RING_CAP(%rbx), %rax
    addq %r14, %rax
    movq %rax, CHAN_SLOT_SEQ(%rdx)
    testq %r15, %r15
    jz .Lcd_drain_loop
    movq %r15, %rdi
    call lang_rt_free
    jmp .Lcd_drain_loop
.Lcd_drained:
    movq %r12, %rdi
    leaq lang_rt_chan_handles(%rip), %rsi
    movq %rbx, %rdx
    call .Lhandle_unlink
    testq %rax, %rax
    jnz .Lcd_unlink_failed
    movq %rbx, %rdi
    leaq .Lfree_chan_obj(%rip), %rsi
    call .Lobj_release
    movq %rbx, %rdi
    leaq .Lfree_chan_obj(%rip), %rsi
    call .Lobj_release
    xorl %eax, %eax
    jmp .Lcd_done
.Lcd_busy:
    movq $-ERR_EBUSY, %r13
    jmp .Lcd_release_op
.Lcd_unlink_failed:
    movq $-ERR_EINVAL, %r13
.Lcd_release_op:
    movq %rbx, %rdi
    leaq .Lfree_chan_obj(%rip), %rsi
    call .Lobj_release
    movq %r13, %rax
    jmp .Lcd_done
.Lcd_inval:
    movq $-ERR_EINVAL, %rax
.Lcd_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_chan_destroy, .-lang_rt_chan_destroy

/* ===================================================================== */
/* RwLock handles: reader/writer exclusion via spinlock + futex epoch     */
/* ===================================================================== */

/* int64_t lang_rt_rwlock_create(void)
 * Legacy untyped rwlock creation (no embedded payload). */
.globl lang_rt_rwlock_create
.type lang_rt_rwlock_create, @function
lang_rt_rwlock_create:
    xorl %edi, %edi
    xorl %esi, %esi
    jmp .Lrwlock_create_common
.size lang_rt_rwlock_create, .-lang_rt_rwlock_create

/* int64_t lang_rt_rwlock_create_typed(uint64_t payload_size,
 *                                      const void *init) */
.globl lang_rt_rwlock_create_typed
.type lang_rt_rwlock_create_typed, @function
lang_rt_rwlock_create_typed:
    testq %rdi, %rdi
    jz .Lrwct_bad
    cmpq $LOCK_PAYLOAD_MAX, %rdi
    ja .Lrwct_bad
    jmp .Lrwlock_create_common
.Lrwct_bad:
    movq $-ERR_EINVAL, %rax
    ret
.size lang_rt_rwlock_create_typed, .-lang_rt_rwlock_create_typed

.Lrwlock_create_common:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    movq %rsi, %r13
    leaq RW_PAYLOAD_OFF(%r12), %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lrwc_nomem
    movq %rax, %rbx
    movq $1, OBJ_REF(%rbx)
    movl $0, RW_LOCK(%rbx)
    movl $0, RW_STATE(%rbx)
    movl $0, RW_READERS(%rbx)
    movl $0, RW_WRITER(%rbx)
    movl $0, RW_WAITERS(%rbx)
    movl $0, RW_EPOCH(%rbx)
    movq $0, RW_OWNER(%rbx)
    movq $0, RW_READER(%rbx)
    movl $0, RW_POISON(%rbx)
    movl $0, RW_RWAIT(%rbx)
    movl $0, RW_TURN(%rbx)
    movl %r12d, RW_PAYLOAD_SIZE(%rbx)
    testq %r12, %r12
    jz .Lrwc_payload_done
    leaq RW_PAYLOAD_OFF(%rbx), %rdi
    xorl %esi, %esi
    movq %r12, %rdx
    call lang_rt_memset
    testq %r13, %r13
    jz .Lrwc_payload_done
    leaq RW_PAYLOAD_OFF(%rbx), %rdi
    movq %r13, %rsi
    movq %r12, %rdx
    call lang_rt_memcpy
.Lrwc_payload_done:
    leaq lang_rt_rwlock_handles(%rip), %rdi
    movq %rbx, %rsi
    call .Lhandle_insert
    cmpq $-1, %rax
    je .Lrwc_full
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lrwc_full:
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EAGAIN, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lrwc_nomem:
    movq $-ERR_ENOMEM, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_rwlock_read_lock(int64_t rwlock) */
.globl lang_rt_rwlock_read_lock
.type lang_rt_rwlock_read_lock, @function
lang_rt_rwlock_read_lock:
    movq $-1, %rsi            /* infinite timeout */
    jmp .Lrw_read_lock_core
.size lang_rt_rwlock_read_lock, .-lang_rt_rwlock_read_lock

/* int64_t lang_rt_rwlock_read_lock_timeout(int64_t rwlock,
 *                                           int64_t timeout_ns) */
.globl lang_rt_rwlock_read_lock_timeout
.type lang_rt_rwlock_read_lock_timeout, @function
lang_rt_rwlock_read_lock_timeout:
    jmp .Lrw_read_lock_core
.size lang_rt_rwlock_read_lock_timeout, .-lang_rt_rwlock_read_lock_timeout

/* The helpers below take rbx = rwlock with RW_LOCK held and clobber
 * rax/rcx/r11 only.  RW_READER tracks one real reader (the first to arrive
 * while none is tracked); further readers are counted but not tracked. */

/* Count the current thread/task as an active reader. */
.Lrw_reader_admit:
    incl RW_READERS(%rbx)
    cmpq $0, RW_READER(%rbx)
    jne .Lrra_ret
    call .Lcancel_tcb
    movq %rax, RW_READER(%rbx)
    incl TCB_HELD(%rax)
.Lrra_ret:
    ret

/* Forget the tracked reader when it unlocks, or when no reader is left. */
.Lrw_reader_untrack:
    call .Lcancel_tcb
    cmpq %rax, RW_READER(%rbx)
    jne .Lrru_last
    movq $0, RW_READER(%rbx)
    decl TCB_HELD(%rax)
    ret
.Lrru_last:
    cmpl $0, RW_READERS(%rbx)
    jne .Lrru_ret
    movq $0, RW_READER(%rbx)
.Lrru_ret:
    ret

/* Record the current thread/task as the active writer. */
.Lrw_writer_admit:
    movl $1, RW_WRITER(%rbx)
    call .Lcancel_tcb
    movq %rax, RW_OWNER(%rbx)
    incl TCB_HELD(%rax)
    ret

/* Common read lock: rdi=handle, rsi=timeout_ns. */
.Lrw_read_lock_core:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsi, %r13
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lrl_invalid
    movq %rax, %rbx
    xorl %r15d, %r15d          /* counted in RW_RWAIT? */
    /* r14d: 0 = zero timeout (poll), 1 = untimed (<0), 2 = timed (>0) */
    xorl %r14d, %r14d
    testq %r13, %r13
    jz .Lrl_kind_set
    movl $1, %r14d
    js .Lrl_kind_set
    movl $2, %r14d
.Lrl_kind_set:
    movq %r13, %rdi
    call .Ltimeout_deadline
    testq %rax, %rax
    js .Lrl_badtime
    movq %rax, %r13            /* absolute deadline */
.Lrl_loop:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $RW_DESTROYED, RW_STATE(%rbx)
    je .Lrl_destroyed
    cmpl $0, RW_WRITER(%rbx)
    jne .Lrl_writer
    cmpl $0, RW_WAITERS(%rbx)
    je .Lrl_take
    /* Writers are pending.  A reader that was already waiting may use a
     * turn granted by the last write_unlock; a recursive read by the
     * tracked reader is admitted because it could never be woken. */
    testl %r15d, %r15d
    jz .Lrl_recursive
    cmpl $0, RW_TURN(%rbx)
    jne .Lrl_take
.Lrl_recursive:
    testl %r14d, %r14d
    jz .Lrl_wait
    call .Lcancel_tcb
    cmpq %rax, RW_READER(%rbx)
    jne .Lrl_wait
.Lrl_take:
    testl %r15d, %r15d
    jz .Lrl_admit
    xorl %r15d, %r15d
    decl RW_RWAIT(%rbx)
    cmpl $0, RW_TURN(%rbx)
    je .Lrl_admit
    decl RW_TURN(%rbx)
.Lrl_admit:
    call .Lrw_reader_admit
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    xorl %r12d, %r12d
    jmp .Lrl_release
.Lrl_writer:
    cmpl $0, RW_POISON(%rbx)
    je .Lrl_wait
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EOWNERDEAD, %r12
    jmp .Lrl_leave
.Lrl_wait:
    testl %r14d, %r14d
    jz .Lrl_zero_timeout
    testl %r15d, %r15d
    jnz .Lrl_counted
    incl RW_RWAIT(%rbx)
    movl $1, %r15d
.Lrl_counted:
    movl RW_EPOCH(%rbx), %r12d
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movl $WFG_RW_READ, %esi
    cmpl $2, %r14d
    jne .Lrl_wfg_add
    orl $WFG_FLAG_TIMED, %esi
.Lrl_wfg_add:
    movq %rbx, %rdi
    xorl %edx, %edx
    call .Lwfg_add
    testl %eax, %eax
    jnz .Lrl_deadlk
.Lrl_park:
    leaq RW_EPOCH(%rbx), %rdi
    movl %r12d, %esi
    movq %r13, %rdx
    movl $1, %ecx
    call .Lwait_deadline
    testq %rax, %rax
    jz .Lrl_loop
    movq %rax, %r12
    jmp .Lrl_leave
.Lrl_zero_timeout:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_ETIMEDOUT, %r12
    jmp .Lrl_leave
.Lrl_deadlk:
    movq $-ERR_EDEADLK, %r12
.Lrl_leave:
    /* Stop waiting without the lock: give back any turn that no remaining
     * waiter can use, then let writers re-check. */
    testl %r15d, %r15d
    jz .Lrl_release
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_lock
    decl RW_RWAIT(%rbx)
    movl RW_RWAIT(%rbx), %eax
    cmpl %eax, RW_TURN(%rbx)
    jbe .Lrl_turn_ok
    movl %eax, RW_TURN(%rbx)
.Lrl_turn_ok:
    incl RW_EPOCH(%rbx)
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    leaq RW_EPOCH(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    jmp .Lrl_release
.Lrl_destroyed:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r12
    jmp .Lrl_release
.Lrl_badtime:
    movq %rax, %r12
.Lrl_release:
    call .Lwfg_clear
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rax
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lrl_invalid:
    movq $-ERR_EINVAL, %rax
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_rwlock_read_trylock(int64_t rwlock) */
.globl lang_rt_rwlock_read_trylock
.type lang_rt_rwlock_read_trylock, @function
lang_rt_rwlock_read_trylock:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lrrt_invalid
    movq %rax, %rbx
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $RW_DESTROYED, RW_STATE(%rbx)
    je .Lrrt_destroyed
    cmpl $0, RW_WRITER(%rbx)
    jne .Lrrt_busy
    cmpl $0, RW_WAITERS(%rbx)
    jne .Lrrt_busy
    call .Lrw_reader_admit
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    xorl %r12d, %r12d
    jmp .Lrrt_release
.Lrrt_busy:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EBUSY, %r12
    jmp .Lrrt_release
.Lrrt_destroyed:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r12
.Lrrt_release:
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.Lrrt_invalid:
    movq $-ERR_EINVAL, %rax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_rwlock_read_trylock, .-lang_rt_rwlock_read_trylock

/* int64_t lang_rt_rwlock_read_unlock(int64_t rwlock) */
.globl lang_rt_rwlock_read_unlock
.type lang_rt_rwlock_read_unlock, @function
lang_rt_rwlock_read_unlock:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lru_invalid
    movq %rax, %rbx
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $RW_DESTROYED, RW_STATE(%rbx)
    je .Lru_inval_locked
    cmpl $0, RW_READERS(%rbx)
    je .Lru_inval_locked
    decl RW_READERS(%rbx)
    call .Lrw_reader_untrack
    xorl %r12d, %r12d          /* wake flag */
    cmpl $0, RW_READERS(%rbx)
    jne .Lru_unlock
    cmpl $0, RW_WAITERS(%rbx)
    je .Lru_unlock
    movl RW_EPOCH(%rbx), %eax
    incl %eax
    movl %eax, RW_EPOCH(%rbx)
    movl $1, %r12d
.Lru_unlock:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    testl %r12d, %r12d
    jz .Lru_ok
    leaq RW_EPOCH(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
.Lru_ok:
    xorl %r12d, %r12d
    jmp .Lru_release
.Lru_inval_locked:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r12
.Lru_release:
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.Lru_invalid:
    movq $-ERR_EINVAL, %rax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_rwlock_read_unlock, .-lang_rt_rwlock_read_unlock

/* int64_t lang_rt_rwlock_write_lock(int64_t rwlock) */
.globl lang_rt_rwlock_write_lock
.type lang_rt_rwlock_write_lock, @function
lang_rt_rwlock_write_lock:
    movq $-1, %rsi            /* infinite timeout */
    jmp .Lrw_write_lock_core
.size lang_rt_rwlock_write_lock, .-lang_rt_rwlock_write_lock

/* int64_t lang_rt_rwlock_write_lock_timeout(int64_t rwlock,
 *                                            int64_t timeout_ns) */
.globl lang_rt_rwlock_write_lock_timeout
.type lang_rt_rwlock_write_lock_timeout, @function
lang_rt_rwlock_write_lock_timeout:
    jmp .Lrw_write_lock_core
.size lang_rt_rwlock_write_lock_timeout, .-lang_rt_rwlock_write_lock_timeout

/* Common write lock: rdi=handle, rsi=timeout_ns. */
.Lrw_write_lock_core:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsi, %r14
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lwl_invalid
    movq %rax, %rbx
    /* r15d: 0 = zero timeout (poll), 1 = untimed (<0), 2 = timed (>0) */
    xorl %r15d, %r15d
    testq %r14, %r14
    jz .Lwl_kind_set
    movl $1, %r15d
    js .Lwl_kind_set
    movl $2, %r15d
.Lwl_kind_set:
    movq %r14, %rdi
    call .Ltimeout_deadline
    testq %rax, %rax
    js .Lwl_badtime
    movq %rax, %r14            /* absolute deadline */
    xorl %r12d, %r12d          /* counted in RW_WAITERS? */
.Lwl_loop:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $RW_DESTROYED, RW_STATE(%rbx)
    je .Lwl_destroyed
    cmpl $0, RW_WRITER(%rbx)
    jne .Lwl_writer
    cmpl $0, RW_READERS(%rbx)
    jne .Lwl_wait
    cmpl $0, RW_TURN(%rbx)     /* waiting readers go first */
    jne .Lwl_wait
    call .Lrw_writer_admit
    testl %r12d, %r12d
    jz .Lwl_acquired
    decl RW_WAITERS(%rbx)
    xorl %r12d, %r12d
.Lwl_acquired:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    xorl %r13d, %r13d
    jmp .Lwl_release
.Lwl_writer:
    cmpl $0, RW_POISON(%rbx)
    je .Lwl_wait
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EOWNERDEAD, %r13
    jmp .Lwl_leave
.Lwl_wait:
    testl %r15d, %r15d
    jz .Lwl_zero_timeout
    testl %r12d, %r12d
    jnz .Lwl_counted
    incl RW_WAITERS(%rbx)
    movl $1, %r12d
.Lwl_counted:
    movl RW_EPOCH(%rbx), %r13d
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movl $WFG_RW_WRITE, %esi
    cmpl $2, %r15d
    jne .Lwl_wfg_add
    orl $WFG_FLAG_TIMED, %esi
.Lwl_wfg_add:
    movq %rbx, %rdi
    xorl %edx, %edx
    call .Lwfg_add
    testl %eax, %eax
    jz .Lwl_park
    movq $-ERR_EDEADLK, %r13
    jmp .Lwl_leave
.Lwl_zero_timeout:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_ETIMEDOUT, %r13
    jmp .Lwl_leave
.Lwl_park:
    leaq RW_EPOCH(%rbx), %rdi
    movl %r13d, %esi
    movq %r14, %rdx
    movl $1, %ecx
    call .Lwait_deadline
    testq %rax, %rax
    jz .Lwl_loop
    movq %rax, %r13            /* timeout/cancel/futex error */
.Lwl_leave:
    testl %r12d, %r12d
    jz .Lwl_release
    /* Leave the writer-waiting count and wake readers that were blocked
     * behind this pending writer. */
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_lock
    decl RW_WAITERS(%rbx)
    movl RW_EPOCH(%rbx), %eax
    incl %eax
    movl %eax, RW_EPOCH(%rbx)
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    leaq RW_EPOCH(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    jmp .Lwl_release
.Lwl_destroyed:
    testl %r12d, %r12d
    jz .Lwl_destroyed_uncounted
    decl RW_WAITERS(%rbx)
.Lwl_destroyed_uncounted:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r13
    jmp .Lwl_release
.Lwl_badtime:
    movq %rax, %r13
.Lwl_release:
    call .Lwfg_clear
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    movq %r13, %rax
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lwl_invalid:
    movq $-ERR_EINVAL, %rax
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_rwlock_write_trylock(int64_t rwlock) */
.globl lang_rt_rwlock_write_trylock
.type lang_rt_rwlock_write_trylock, @function
lang_rt_rwlock_write_trylock:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lrwt_invalid
    movq %rax, %rbx
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $RW_DESTROYED, RW_STATE(%rbx)
    je .Lrwt_destroyed
    cmpl $0, RW_WRITER(%rbx)
    jne .Lrwt_busy
    cmpl $0, RW_READERS(%rbx)
    jne .Lrwt_busy
    cmpl $0, RW_WAITERS(%rbx)
    jne .Lrwt_busy
    call .Lrw_writer_admit
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    xorl %r12d, %r12d
    jmp .Lrwt_release
.Lrwt_busy:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EBUSY, %r12
    jmp .Lrwt_release
.Lrwt_destroyed:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r12
.Lrwt_release:
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.Lrwt_invalid:
    movq $-ERR_EINVAL, %rax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_rwlock_write_trylock, .-lang_rt_rwlock_write_trylock

/* int64_t lang_rt_rwlock_write_unlock(int64_t rwlock) */
.globl lang_rt_rwlock_write_unlock
.type lang_rt_rwlock_write_unlock, @function
lang_rt_rwlock_write_unlock:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lwu_invalid
    movq %rax, %rbx
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $RW_DESTROYED, RW_STATE(%rbx)
    je .Lwu_inval_locked
    cmpl $0, RW_WRITER(%rbx)
    je .Lwu_inval_locked
    call .Lcancel_tcb
    cmpq %rax, RW_OWNER(%rbx)
    jne .Lwu_not_owner         /* other thread, or recovery after poison */
    decl TCB_HELD(%rax)
.Lwu_not_owner:
    movq $0, RW_OWNER(%rbx)
    movl $0, RW_POISON(%rbx)
    movl RW_RWAIT(%rbx), %eax  /* readers waiting now precede writers */
    movl %eax, RW_TURN(%rbx)
    movl $0, RW_WRITER(%rbx)
    movl RW_EPOCH(%rbx), %eax
    incl %eax
    movl %eax, RW_EPOCH(%rbx)
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    leaq RW_EPOCH(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    xorl %r12d, %r12d
    jmp .Lwu_release
.Lwu_inval_locked:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r12
.Lwu_release:
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.Lwu_invalid:
    movq $-ERR_EINVAL, %rax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_rwlock_write_unlock, .-lang_rt_rwlock_write_unlock

/* int64_t lang_rt_rwlock_destroy(int64_t rwlock) */
.globl lang_rt_rwlock_destroy
.type lang_rt_rwlock_destroy, @function
lang_rt_rwlock_destroy:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lrwd_invalid
    movq %rax, %rbx
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $RW_DESTROYED, RW_STATE(%rbx)
    je .Lrwd_already
    cmpl $0, RW_READERS(%rbx)
    jne .Lrwd_busy
    cmpl $0, RW_WRITER(%rbx)
    jne .Lrwd_busy
    cmpl $0, RW_WAITERS(%rbx)
    jne .Lrwd_busy
    movl $RW_DESTROYED, RW_STATE(%rbx)
    movl RW_EPOCH(%rbx), %eax
    incl %eax
    movl %eax, RW_EPOCH(%rbx)
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    leaq RW_EPOCH(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    movq %r12, %rdi
    leaq lang_rt_rwlock_handles(%rip), %rsi
    movq %rbx, %rdx
    call .Lhandle_unlink
    testq %rax, %rax
    jnz .Lrwd_unlink_failed
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release         /* drop table reference */
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release         /* drop operation reference */
    xorl %eax, %eax
    jmp .Lrwd_done
.Lrwd_busy:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EBUSY, %r13
    jmp .Lrwd_release_op
.Lrwd_already:
    leaq RW_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r13
    jmp .Lrwd_release_op
.Lrwd_unlink_failed:
    movq $-ERR_EINVAL, %r13
.Lrwd_release_op:
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    movq %r13, %rax
    jmp .Lrwd_done
.Lrwd_invalid:
    movq $-ERR_EINVAL, %rax
.Lrwd_done:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_rwlock_destroy, .-lang_rt_rwlock_destroy

/* int64_t lang_rt_rwlock_get(int64_t rwlock, void *out, uint64_t size)
 * Acquires the read lock, copies the embedded payload to out, unlocks. */
.globl lang_rt_rwlock_get
.type lang_rt_rwlock_get, @function
lang_rt_rwlock_get:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    testq %r14, %r14
    jz .Lrwg_bad
    cmpq $LOCK_PAYLOAD_MAX, %r14
    ja .Lrwg_bad
    testq %r13, %r13
    jz .Lrwg_bad
    movq %r12, %rdi
    call lang_rt_rwlock_read_lock
    testq %rax, %rax
    jnz .Lrwg_done
    movq %r12, %rdi
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lrwg_unlock_inval
    movq %rax, %rbx
    movl RW_PAYLOAD_SIZE(%rbx), %eax
    testl %eax, %eax
    jz .Lrwg_release_inval
    cmpq %r14, %rax
    jne .Lrwg_release_inval
    leaq RW_PAYLOAD_OFF(%rbx), %rsi
    movq %r13, %rdi
    movq %r14, %rdx
    call lang_rt_memcpy
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
    jmp .Lrwg_done
.Lrwg_release_inval:
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
.Lrwg_unlock_inval:
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
.Lrwg_bad:
    movq $-ERR_EINVAL, %rax
.Lrwg_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_rwlock_get, .-lang_rt_rwlock_get

/* int64_t lang_rt_rwlock_set(int64_t rwlock, const void *value,
 *                            uint64_t size) */
.globl lang_rt_rwlock_set
.type lang_rt_rwlock_set, @function
lang_rt_rwlock_set:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    testq %r14, %r14
    jz .Lrws_bad
    cmpq $LOCK_PAYLOAD_MAX, %r14
    ja .Lrws_bad
    testq %r13, %r13
    jz .Lrws_bad
    movq %r12, %rdi
    call lang_rt_rwlock_write_lock
    testq %rax, %rax
    jnz .Lrws_done
    movq %r12, %rdi
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lrws_unlock_inval
    movq %rax, %rbx
    movl RW_PAYLOAD_SIZE(%rbx), %eax
    testl %eax, %eax
    jz .Lrws_release_inval
    cmpq %r14, %rax
    jne .Lrws_release_inval
    leaq RW_PAYLOAD_OFF(%rbx), %rdi
    movq %r13, %rsi
    movq %r14, %rdx
    call lang_rt_memcpy
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    movq %r12, %rdi
    call lang_rt_rwlock_write_unlock
    jmp .Lrws_done
.Lrws_release_inval:
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
.Lrws_unlock_inval:
    movq %r12, %rdi
    call lang_rt_rwlock_write_unlock
.Lrws_bad:
    movq $-ERR_EINVAL, %rax
.Lrws_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_rwlock_set, .-lang_rt_rwlock_set

/* int64_t lang_rt_rwlock_guard_get(int64_t handle, void *ptr, uint64_t size) */
.globl lang_rt_rwlock_guard_get
.type lang_rt_rwlock_guard_get, @function
lang_rt_rwlock_guard_get:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    testq %r14, %r14
    jz .Lrwlock_guard_get_bad
    cmpq $LOCK_PAYLOAD_MAX, %r14
    ja .Lrwlock_guard_get_bad
    testq %r13, %r13
    jz .Lrwlock_guard_get_bad
    movq %r12, %rdi
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lrwlock_guard_get_bad
    movq %rax, %rbx
    movl RW_PAYLOAD_SIZE(%rbx), %eax
    testl %eax, %eax
    jz .Lrwlock_guard_get_rel_bad
    cmpq %r14, %rax
    jne .Lrwlock_guard_get_rel_bad
    leaq RW_PAYLOAD_OFF(%rbx), %rsi
    movq %r13, %rdi
    movq %r14, %rdx
    call lang_rt_memcpy
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    xorl %eax, %eax
    jmp .Lrwlock_guard_get_done
.Lrwlock_guard_get_rel_bad:
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
.Lrwlock_guard_get_bad:
    movq $-ERR_EINVAL, %rax
.Lrwlock_guard_get_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_rwlock_guard_get, .-lang_rt_rwlock_guard_get


/* int64_t lang_rt_rwlock_guard_set(int64_t handle, void *ptr, uint64_t size) */
.globl lang_rt_rwlock_guard_set
.type lang_rt_rwlock_guard_set, @function
lang_rt_rwlock_guard_set:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    testq %r14, %r14
    jz .Lrwlock_guard_set_bad
    cmpq $LOCK_PAYLOAD_MAX, %r14
    ja .Lrwlock_guard_set_bad
    testq %r13, %r13
    jz .Lrwlock_guard_set_bad
    movq %r12, %rdi
    leaq lang_rt_rwlock_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lrwlock_guard_set_bad
    movq %rax, %rbx
    movl RW_PAYLOAD_SIZE(%rbx), %eax
    testl %eax, %eax
    jz .Lrwlock_guard_set_rel_bad
    cmpq %r14, %rax
    jne .Lrwlock_guard_set_rel_bad
    leaq RW_PAYLOAD_OFF(%rbx), %rdi
    movq %r13, %rsi
    movq %r14, %rdx
    call lang_rt_memcpy
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
    xorl %eax, %eax
    jmp .Lrwlock_guard_set_done
.Lrwlock_guard_set_rel_bad:
    movq %rbx, %rdi
    leaq .Lfree_rwlock_obj(%rip), %rsi
    call .Lobj_release
.Lrwlock_guard_set_bad:
    movq $-ERR_EINVAL, %rax
.Lrwlock_guard_set_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_rwlock_guard_set, .-lang_rt_rwlock_guard_set

/* ===================================================================== */
/* Condvar handles: futex sequence epoch with mutex handoff              */
/* ===================================================================== */

/* int64_t lang_rt_cond_create(void) */
.globl lang_rt_cond_create
.type lang_rt_cond_create, @function
lang_rt_cond_create:
    pushq %rbx
    movl $COND_STRUCT_BYTES, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lcondc_nomem
    movq %rax, %rbx
    movq $1, OBJ_REF(%rbx)
    movl $0, COND_LOCK(%rbx)
    movl $0, COND_STATE(%rbx)
    movl $0, COND_SEQ(%rbx)
    movl $0, COND_WAITERS(%rbx)
    movq $0, COND_WAITER_TCB(%rbx)
    leaq lang_rt_cond_handles(%rip), %rdi
    movq %rbx, %rsi
    call .Lhandle_insert
    cmpq $-1, %rax
    je .Lcondc_full
    popq %rbx
    ret
.Lcondc_full:
    movq %rbx, %rdi
    leaq .Lfree_cond_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EAGAIN, %rax
    popq %rbx
    ret
.Lcondc_nomem:
    movq $-ERR_ENOMEM, %rax
    popq %rbx
    ret
.size lang_rt_cond_create, .-lang_rt_cond_create

/* int64_t lang_rt_cond_signal(int64_t cond) */
.globl lang_rt_cond_signal
.type lang_rt_cond_signal, @function
lang_rt_cond_signal:
    pushq %rbx
    leaq lang_rt_cond_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lcsig_invalid
    movq %rax, %rbx
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $COND_DESTROYED, COND_STATE(%rbx)
    je .Lcsig_destroyed
    incl COND_SEQ(%rbx)
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    leaq COND_SEQ(%rbx), %rdi
    movl $1, %esi
    call lang_rt_futex_wake
    movq %rbx, %rdi
    leaq .Lfree_cond_obj(%rip), %rsi
    call .Lobj_release
    xorl %eax, %eax
    popq %rbx
    ret
.Lcsig_destroyed:
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq %rbx, %rdi
    leaq .Lfree_cond_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EINVAL, %rax
    popq %rbx
    ret
.Lcsig_invalid:
    movq $-ERR_EINVAL, %rax
    popq %rbx
    ret
.size lang_rt_cond_signal, .-lang_rt_cond_signal

/* int64_t lang_rt_cond_broadcast(int64_t cond) */
.globl lang_rt_cond_broadcast
.type lang_rt_cond_broadcast, @function
lang_rt_cond_broadcast:
    pushq %rbx
    leaq lang_rt_cond_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lcb_invalid
    movq %rax, %rbx
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $COND_DESTROYED, COND_STATE(%rbx)
    je .Lcb_destroyed
    incl COND_SEQ(%rbx)
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    leaq COND_SEQ(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    movq %rbx, %rdi
    leaq .Lfree_cond_obj(%rip), %rsi
    call .Lobj_release
    xorl %eax, %eax
    popq %rbx
    ret
.Lcb_destroyed:
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq %rbx, %rdi
    leaq .Lfree_cond_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EINVAL, %rax
    popq %rbx
    ret
.Lcb_invalid:
    movq $-ERR_EINVAL, %rax
    popq %rbx
    ret
.size lang_rt_cond_broadcast, .-lang_rt_cond_broadcast

/* int64_t lang_rt_cond_wait(int64_t cond, int64_t mutex) */
.globl lang_rt_cond_wait
.type lang_rt_cond_wait, @function
lang_rt_cond_wait:
    movq $-1, %rdx            /* infinite timeout */
    jmp .Lcond_wait_core
.size lang_rt_cond_wait, .-lang_rt_cond_wait

/* int64_t lang_rt_cond_wait_timeout(int64_t cond, int64_t mutex,
 *                                    int64_t timeout_ns) */
.globl lang_rt_cond_wait_timeout
.type lang_rt_cond_wait_timeout, @function
lang_rt_cond_wait_timeout:
    jmp .Lcond_wait_core
.size lang_rt_cond_wait_timeout, .-lang_rt_cond_wait_timeout

/* Common condvar wait: rdi=cond, rsi=mutex, rdx=timeout_ns.  Cancellation
 * or timeout returns with the mutex re-acquired (unless mutex re-acquire
 * itself fails) so the standard condvar invariant is preserved.  Untimed
 * waits publish a WFG_COND edge to the condvar with the associated mutex
 * object as auxiliary holder; finite timeouts keep their -ETIMEDOUT
 * contract and do not join the graph.  A detected wait cycle returns
 * -EDEADLK without blocking (the mutex cannot be re-acquired without
 * completing the cycle). */
.Lcond_wait_core:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %rbp
    subq $24, %rsp             /* 0: wait err, 8: raw timeout */
    xorl %ebp, %ebp           /* associated mutex object ref */
    movq %rdx, %r15            /* raw timeout */
    movq %rdx, 8(%rsp)
    movq %rsi, %r13            /* mutex handle (must be held) */
    leaq lang_rt_cond_handles(%rip), %rsi
    call .Lhandle_acquire      /* rdi = cond handle */
    testq %rax, %rax
    jz .Lcw_invalid
    movq %rax, %rbx
    movq %r15, %rdi
    call .Ltimeout_deadline
    testq %rax, %rax
    js .Lcw_badtime
    movq %rax, %r15            /* absolute deadline */
    /* Keep a reference on the associated mutex object for the auxiliary
     * wait-graph holder; the handle keeps its own table reference. */
    movq %r13, %rdi
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lcw_badmutex
    movq %rax, %rbp
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $COND_DESTROYED, COND_STATE(%rbx)
    je .Lcw_destroyed_locked
    movl COND_SEQ(%rbx), %r14d
    incl COND_WAITERS(%rbx)
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq %r13, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lcw_unlock_mutex_failed
.Lcw_wait_loop:
    cmpq $0, 8(%rsp)
    je .Lcw_do_wait
    movl $WFG_COND, %esi
    cmpq $0, 8(%rsp)
    jl .Lcw_wfg_add
    orl $WFG_FLAG_TIMED, %esi
.Lcw_wfg_add:
    movq %rbx, %rdi
    movq %rbp, %rdx
    call .Lwfg_add
    testl %eax, %eax
    jnz .Lcw_deadlk
.Lcw_do_wait:
    leaq COND_SEQ(%rbx), %rdi
    movl %r14d, %esi
    movq %r15, %rdx
    movl $1, %ecx
    call .Lwait_deadline
    movq %rax, 0(%rsp)
    call .Lwfg_clear          /* edge ends as soon as the wait returns */
    movq 0(%rsp), %rax
    testq %rax, %rax
    js .Lcw_wait_error
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $COND_DESTROYED, COND_STATE(%rbx)
    je .Lcw_destroyed_waiting
    movl COND_SEQ(%rbx), %eax
    cmpl %r14d, %eax
    jne .Lcw_notified
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    jmp .Lcw_wait_loop
.Lcw_notified:
    decl COND_WAITERS(%rbx)
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    /* Re-acquire the mutex non-cancellably to preserve the condvar
     * contract (caller holds the mutex when cond_wait returns). */
    movq %r13, %rdi
    movq $-1, %rsi
    xorl %edx, %edx
    call .Lmutex_lock_core
    movq %rax, %r12
    jmp .Lcw_release
.Lcw_deadlk:
    /* Cycle detected: unregister and return -EDEADLK without attempting a
     * blocking mutex re-acquire (that would close the same cycle). */
    movq $-ERR_EDEADLK, %r12
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_lock
    decl COND_WAITERS(%rbx)
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    jmp .Lcw_release
.Lcw_wait_error:
    /* Timeout or cancellation: unregister waiter, then re-acquire mutex. */
    movq %rax, %r12
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_lock
    decl COND_WAITERS(%rbx)
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq %r13, %rdi
    movq $-1, %rsi
    xorl %edx, %edx
    call .Lmutex_lock_core
    testq %rax, %rax
    jz .Lcw_release
    movq %rax, %r12
    jmp .Lcw_release
.Lcw_unlock_mutex_failed:
    movq %rax, %r12
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_lock
    decl COND_WAITERS(%rbx)
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    jmp .Lcw_release
.Lcw_destroyed_locked:
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r12
    jmp .Lcw_release
.Lcw_destroyed_waiting:
    /* Defensive: destroy should fail with -EBUSY while waiters > 0. */
    decl COND_WAITERS(%rbx)
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r12
.Lcw_release:
    call .Lwfg_clear
    movq %rbx, %rdi
    leaq .Lfree_cond_obj(%rip), %rsi
    call .Lobj_release
    testq %rbp, %rbp
    jz .Lcw_release_done
    movq %rbp, %rdi
    leaq .Lfree_mutex_obj(%rip), %rsi
    call .Lobj_release
.Lcw_release_done:
    movq %r12, %rax
    addq $24, %rsp
    popq %rbp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lcw_badtime:
    movq %rax, %r12
    jmp .Lcw_release
.Lcw_badmutex:
    movq $-ERR_EINVAL, %r12
    jmp .Lcw_release
.Lcw_invalid:
    movq $-ERR_EINVAL, %rax
    addq $24, %rsp
    popq %rbp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_cond_destroy(int64_t cond) */
.globl lang_rt_cond_destroy
.type lang_rt_cond_destroy, @function
lang_rt_cond_destroy:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    leaq lang_rt_cond_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lcondd_invalid
    movq %rax, %rbx
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $COND_DESTROYED, COND_STATE(%rbx)
    je .Lcondd_already
    cmpl $0, COND_WAITERS(%rbx)
    jne .Lcondd_busy
    movl $COND_DESTROYED, COND_STATE(%rbx)
    movl COND_SEQ(%rbx), %eax
    incl %eax
    movl %eax, COND_SEQ(%rbx)
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    leaq COND_SEQ(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    movq %r12, %rdi
    leaq lang_rt_cond_handles(%rip), %rsi
    movq %rbx, %rdx
    call .Lhandle_unlink
    testq %rax, %rax
    jnz .Lcondd_unlink_failed
    movq %rbx, %rdi
    leaq .Lfree_cond_obj(%rip), %rsi
    call .Lobj_release         /* drop table reference */
    movq %rbx, %rdi
    leaq .Lfree_cond_obj(%rip), %rsi
    call .Lobj_release         /* drop operation reference */
    xorl %eax, %eax
    jmp .Lcondd_done
.Lcondd_busy:
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EBUSY, %r13
    jmp .Lcondd_release_op
.Lcondd_already:
    leaq COND_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %r13
    jmp .Lcondd_release_op
.Lcondd_unlink_failed:
    movq $-ERR_EINVAL, %r13
.Lcondd_release_op:
    movq %rbx, %rdi
    leaq .Lfree_cond_obj(%rip), %rsi
    call .Lobj_release
    movq %r13, %rax
    jmp .Lcondd_done
.Lcondd_invalid:
    movq $-ERR_EINVAL, %rax
.Lcondd_done:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_cond_destroy, .-lang_rt_cond_destroy

/* ===================================================================== */
/* Once handles: atomic state transitions + futex completion wake        */
/* ===================================================================== */

/* int64_t lang_rt_once_create(void) */
.globl lang_rt_once_create
.type lang_rt_once_create, @function
lang_rt_once_create:
    pushq %rbx
    movl $ONCE_STRUCT_BYTES, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Loncec_nomem
    movq %rax, %rbx
    movq $1, OBJ_REF(%rbx)
    movl $0, ONCE_STATE(%rbx)
    movq $0, ONCE_RUNNER(%rbx)
    leaq lang_rt_once_handles(%rip), %rdi
    movq %rbx, %rsi
    call .Lhandle_insert
    cmpq $-1, %rax
    je .Loncec_full
    popq %rbx
    ret
.Loncec_full:
    movq %rbx, %rdi
    leaq .Lfree_once_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EAGAIN, %rax
    popq %rbx
    ret
.Loncec_nomem:
    movq $-ERR_ENOMEM, %rax
    popq %rbx
    ret
.size lang_rt_once_create, .-lang_rt_once_create

/* int64_t lang_rt_once_call(int64_t once, void (*init)(void *), void *arg) */
.globl lang_rt_once_call
.type lang_rt_once_call, @function
lang_rt_once_call:
    testq %rsi, %rsi
    jz .Loc_bad_early
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsi, %r12           /* init fn */
    movq %rdx, %r13           /* arg */
    leaq lang_rt_once_handles(%rip), %rsi
    call .Lhandle_acquire     /* rdi = once handle */
    testq %rax, %rax
    jz .Loc_invalid
    movq %rax, %rbx
.Loc_retry:
    movl ONCE_STATE(%rbx), %eax
    cmpl $ONCE_DESTROYED, %eax
    je .Loc_destroyed
    cmpl $2, %eax
    je .Loc_already
    cmpl $1, %eax
    je .Loc_wait
    testl %eax, %eax
    jnz .Loc_wait
    movl $1, %edx
    lock cmpxchgl %edx, ONCE_STATE(%rbx)
    jne .Loc_retry
    /* We won initialization: run init(arg) without holding any lock. */
    call .Lcancel_tcb
    movq %rax, ONCE_RUNNER(%rbx)
    movq %r13, %rdi
    call *%r12
    movq $0, ONCE_RUNNER(%rbx)
    /* Release-store completed state and wake all waiters. */
    movl $2, %eax
    xchgl %eax, ONCE_STATE(%rbx)
    leaq ONCE_STATE(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    xorl %r14d, %r14d
    jmp .Loc_release
.Loc_wait:
    movl %eax, %r15d           /* observed state */
    movq %rbx, %rdi
    movl $WFG_ONCE, %esi
    xorl %edx, %edx
    call .Lwfg_add
    testl %eax, %eax
    jz .Loc_park
    movq $-ERR_EDEADLK, %r14
    jmp .Loc_release
.Loc_park:
    leaq ONCE_STATE(%rbx), %rdi
    movl %r15d, %esi
    movabsq $WAIT_DEADLINE_INFINITE, %rdx
    movl $1, %ecx
    call .Lwait_deadline
    testq %rax, %rax
    js .Loc_wait_error
    jmp .Loc_retry
.Loc_wait_error:
    movq %rax, %r14
    jmp .Loc_release
.Loc_already:
    xorl %r14d, %r14d
    jmp .Loc_release
.Loc_destroyed:
    movq $-ERR_EINVAL, %r14
.Loc_release:
    call .Lwfg_clear
    movq %rbx, %rdi
    leaq .Lfree_once_obj(%rip), %rsi
    call .Lobj_release
    movq %r14, %rax
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Loc_invalid:
    movq $-ERR_EINVAL, %rax
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Loc_bad_early:
    movq $-ERR_EINVAL, %rax
    ret
.size lang_rt_once_call, .-lang_rt_once_call

/* int64_t lang_rt_once_destroy(int64_t once) */
.globl lang_rt_once_destroy
.type lang_rt_once_destroy, @function
lang_rt_once_destroy:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    leaq lang_rt_once_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lod_invalid
    movq %rax, %rbx
.Lod_retry:
    movl ONCE_STATE(%rbx), %eax
    cmpl $ONCE_DESTROYED, %eax
    je .Lod_already
    cmpl $1, %eax
    je .Lod_busy
    movl $ONCE_DESTROYED, %edx
    lock cmpxchgl %edx, ONCE_STATE(%rbx)
    jne .Lod_retry
    leaq ONCE_STATE(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    movq %r12, %rdi
    leaq lang_rt_once_handles(%rip), %rsi
    movq %rbx, %rdx
    call .Lhandle_unlink
    testq %rax, %rax
    jnz .Lod_unlink_failed
    movq %rbx, %rdi
    leaq .Lfree_once_obj(%rip), %rsi
    call .Lobj_release         /* drop table reference */
    movq %rbx, %rdi
    leaq .Lfree_once_obj(%rip), %rsi
    call .Lobj_release         /* drop operation reference */
    xorl %eax, %eax
    jmp .Lod_done
.Lod_busy:
    movq $-ERR_EBUSY, %r13
    jmp .Lod_release_op
.Lod_already:
    movq $-ERR_EINVAL, %r13
    jmp .Lod_release_op
.Lod_unlink_failed:
    movq $-ERR_EINVAL, %r13
.Lod_release_op:
    movq %rbx, %rdi
    leaq .Lfree_once_obj(%rip), %rsi
    call .Lobj_release
    movq %r13, %rax
    jmp .Lod_done
.Lod_invalid:
    movq $-ERR_EINVAL, %rax
.Lod_done:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_once_destroy, .-lang_rt_once_destroy

/* ===================================================================== */
/* OS threads and tasks: raw clone(2) with CLONE_THREAD + futex join      */
/* ===================================================================== */

/* int64_t lang_rt_thread_spawn(void (*entry)(void *), void *arg) */
.globl lang_rt_thread_spawn
.type lang_rt_thread_spawn, @function
lang_rt_thread_spawn:
    leaq lang_rt_thread_handles(%rip), %rdx
    xorl %ecx, %ecx
    jmp .Lspawn_common
.size lang_rt_thread_spawn, .-lang_rt_thread_spawn

/* int64_t lang_rt_task_spawn(void (*entry)(void *), void *arg) */
.globl lang_rt_task_spawn
.type lang_rt_task_spawn, @function
lang_rt_task_spawn:
    xorl %edx, %edx
    jmp .Ltask_spawn_common
.size lang_rt_task_spawn, .-lang_rt_task_spawn

/* Common spawn helper: rdi=entry, rsi=arg, rdx=handle table, ecx=is_task. */
.Lspawn_common:
    testq %rdi, %rdi
    jz .Lspawn_einval_early
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $64, %rsp
    movq %rdi, %rbx           /* entry */
    movq %rsi, %r12           /* arg */
    movq %rdx, %r13           /* handle table */
    movl %ecx, %r14d          /* is_task */
    call .Lensure_tls
    movl $TCB_PAGE_BYTES, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Lspawn_tcb_fail
    movq %rax, %r15           /* tcb */
    movq $1, OBJ_REF(%r15)
    movq %r15, TCB_SELF(%r15)
    movq %rbx, TCB_ENTRY(%r15)
    movq %r12, TCB_ARG(%r15)
    movl %r14d, TCB_IS_TASK(%r15)
    movl $0, TCB_STATE(%r15)
    movl $0, TCB_CANCEL(%r15)
    movl $0, TCB_TID(%r15)
    movl $0, TCB_EXIT_CANCEL(%r15)
    movq $0, TCB_FRAME_COUNT(%r15)
    movq $0, TCB_STACK_MAP(%r15)
    movq $0, TCB_STACK_MAP_SIZE(%r15)
    /* Map one guard page + usable stack; protect lowest page PROT_NONE. */
    movl $THREAD_STACK_TOTAL, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Lspawn_stack_fail
    movq %rax, 8(%rsp)        /* raw stack mapping base */
    movq %rax, %rdi
    movl $PAGE_BYTES, %esi
    movl $PROT_NONE, %edx
    movl $SYS_MPROTECT, %eax
    syscall
    cmpq $-4095, %rax
    jae .Lspawn_mprotect_fail
    movq 8(%rsp), %rax
    movq %rax, TCB_STACK_MAP(%r15)
    movq $THREAD_STACK_TOTAL, TCB_STACK_MAP_SIZE(%r15)
    leaq PAGE_BYTES(%rax), %rcx
    movq %rcx, TCB_STACK_BASE(%r15)
    movq $THREAD_STACK_BYTES, TCB_STACK_SIZE(%r15)
    /* Child stack top = end of mapping, 16-byte aligned, with tcb at top. */
    addq $THREAD_STACK_TOTAL, %rax
    andq $-16, %rax
    subq $8, %rax
    movq %r15, (%rax)
    movq %rax, 24(%rsp)
    /* Allocate a handle-table slot (object owns one table reference). */
    movq %r13, %rdi
    movq %r15, %rsi
    call .Lhandle_insert
    cmpq $-1, %rax
    je .Lspawn_full
    movq %rax, 16(%rsp)       /* handle */
    movl $CLONE_FLAGS, %edi
    movq 24(%rsp), %rsi
    xorl %edx, %edx
    leaq TCB_TID(%r15), %r10  /* child_tid / clear-on-exit word */
    movq %r15, %r8            /* TLS pointer = tcb */
    movl $SYS_CLONE, %eax
    syscall
    testq %rax, %rax
    js .Lspawn_clone_fail
    jz .Lspawn_child
    movq 16(%rsp), %rax
    jmp .Lspawn_return
.Lspawn_full:
    movq %r15, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EAGAIN, %rax
    jmp .Lspawn_return
.Lspawn_stack_fail:
    movq %rax, 32(%rsp)
    movq %r15, %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    movq 32(%rsp), %rax
    jmp .Lspawn_return
.Lspawn_mprotect_fail:
    movq %rax, 32(%rsp)
    movq 8(%rsp), %rdi
    movl $THREAD_STACK_TOTAL, %esi
    call .Lmunmap
    movq %r15, %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    movq 32(%rsp), %rax
    jmp .Lspawn_return
.Lspawn_clone_fail:
    movq %rax, 32(%rsp)
    movq 16(%rsp), %rdi
    movq %r13, %rsi
    movq %r15, %rdx
    call .Lhandle_unlink
    testq %rax, %rax
    jnz .Lspawn_clone_nofree
    movq %r15, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release
.Lspawn_clone_nofree:
    movq 32(%rsp), %rax
    jmp .Lspawn_return
.Lspawn_tcb_fail:
    jmp .Lspawn_return
.Lspawn_return:
    addq $64, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Child thread entry: kernel starts here with rsp = child_stack and
 * %fs = tcb (CLONE_SETTLS).  The tcb pointer sits at 0(%rsp). */
.Lspawn_einval_early:
    movq $-ERR_EINVAL, %rax
    ret

.Lspawn_child:
    popq %rbx
    movq %rbx, %rsi
    movl $ARCH_SET_GS, %edi
    movl $SYS_ARCH_PRCTL, %eax
    syscall
    /* Publish our kernel tid before running user code so join can wait on
     * CLONE_CHILD_CLEARTID without ever confusing "not started" with
     * "already exited". */
    movl $SYS_GETTID, %eax
    syscall
    movl %eax, TCB_TID(%rbx)
    movq TCB_ARG(%rbx), %rdi
    xorl %ebp, %ebp
    call *TCB_ENTRY(%rbx)
    call .Lalloc_cache_flush_cur
    movq %rbx, %rdi
    call .Lwfg_thread_exit
    movl TCB_CANCEL(%rbx), %eax
    movl %eax, TCB_EXIT_CANCEL(%rbx)
    movl $1, %eax
    xchgl %eax, TCB_STATE(%rbx)
    leaq TCB_STATE(%rbx), %rdi
    movl $FUTEX_WAKE, %esi
    movl $0x7fffffff, %edx
    xorl %r10d, %r10d
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_FUTEX, %eax
    syscall
    xorl %edi, %edi
    movl $SYS_EXIT, %eax
    syscall
    ud2

/* Join wait-for graph.  Every join without a timeout publishes one
 * waiter -> target edge in the waiter's TCB_JOIN_TARGET, guarded by
 * lang_rt_join_graph_lock.  The waiter's join reference keeps the target TCB
 * alive while the edge exists.  Joins share the graph (and .Lwfg_walk) with
 * mutex, rwlock and once waits. */

/* rdi = current TCB, rsi = target TCB, edx = timed flag (0 or WFG_FLAG_TIMED).
 * Returns eax = 0 with the edge published, or 1 if it would close a cycle.
 * If current TCB is already cancelled, returns 0 without reporting a false
 * cycle so cancel+join races resolve to -ECANCELED.
 * Clobbers rax/rcx/rdx/rsi/rdi/r8/r9/r10/r11. */
.Ljoin_edge_add:
    pushq %r12
    movl %edx, %r12d
    movq %rdi, %rdx
    movq %rsi, %r9
    leaq lang_rt_join_graph_lock(%rip), %rdi
    call .Lspin_lock
    cmpl $0, TCB_CANCEL(%rdx)
    jne .Ljea_cancelled
    movq %r9, %rdi
    xorl %r8d, %r8d
    call .Lwfg_walk            /* preserves rdx, r9 */
    testl %eax, %eax
    jnz .Ljea_unlock
    movq %r9, TCB_JOIN_TARGET(%rdx)
    movl %r12d, TCB_WAIT_KIND(%rdx)
    jmp .Ljea_unlock
.Ljea_cancelled:
    xorl %eax, %eax
.Ljea_unlock:
    leaq lang_rt_join_graph_lock(%rip), %rdi
    call .Lspin_unlock         /* preserves rax */
    popq %r12
    ret

/* Remove the current thread/task's edge, if any.  Must run before the join
 * reference on the target is dropped.  Clobbers rax/rcx/rdx/rdi/r11. */
.Ljoin_edge_clear:
    call .Lcancel_tcb
    cmpq $0, TCB_JOIN_TARGET(%rax)   /* only written by its owner */
    je .Ljec_ret
    movq %rax, %rdx
    leaq lang_rt_join_graph_lock(%rip), %rdi
    call .Lspin_lock
    movq $0, TCB_JOIN_TARGET(%rdx)
    movl $0, TCB_WAIT_KIND(%rdx)
    call .Lspin_unlock
.Ljec_ret:
    ret

/* Shared join helper: rdi=handle, rsi=table, edx=is_task,
 * rcx=timeout_ns (<0 infinite).  Both untimed and timed (timeout_ns > 0)
 * joins publish wait-graph edges while blocked and detect cycles. */
.Ljoin_common:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $16, %rsp
    movq %rdi, %r12
    movq %rsi, %r13
    movl %edx, %r14d
    movq %rcx, 0(%rsp)         /* raw timeout */
    movq %rcx, 8(%rsp)         /* raw timeout (replaced with deadline) */
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lj_invalid
    movq %rax, %rbx
    call .Lensure_tls
    movq %gs:8, %rcx
    movq TCB_TASK_CUR(%rcx), %rax
    testq %rax, %rax
    jz .Lj_self_check
    movq %rax, %rcx
.Lj_self_check:
    cmpq %rbx, %rcx
    je .Lj_deadlk
    movq 8(%rsp), %rdi
    call .Ltimeout_deadline
    testq %rax, %rax
    js .Lj_badtime
    movq %rax, 8(%rsp)         /* absolute deadline */
    cmpq $0, 0(%rsp)
    je .Lj_wait_state          /* timeout_ns == 0 does not block */
    call .Lcancel_tcb
    movq %rax, %rdi
    movq %rbx, %rsi
    xorl %edx, %edx
    cmpq $0, 0(%rsp)
    jl .Lj_edge_add
    movl $WFG_FLAG_TIMED, %edx
.Lj_edge_add:
    call .Ljoin_edge_add
    testl %eax, %eax
    jnz .Lj_deadlk
.Lj_wait_state:
    movl TCB_STATE(%rbx), %eax
    testl %eax, %eax
    jnz .Lj_wait_exit
    testl %r14d, %r14d
    jz .Lj_wait_state_thread
    lock incl TCB_JOIN_WAITERS(%rbx)
    leaq TCB_STATE(%rbx), %rdi
    xorl %esi, %esi
    movq 8(%rsp), %rdx
    movl $1, %ecx
    call .Lwait_deadline
    lock decl TCB_JOIN_WAITERS(%rbx)
    testq %rax, %rax
    js .Lj_wait_error
    jmp .Lj_wait_state
.Lj_wait_state_thread:
    leaq TCB_STATE(%rbx), %rdi
    xorl %esi, %esi
    movq 8(%rsp), %rdx
    movl $1, %ecx
    call .Lwait_deadline
    testq %rax, %rax
    js .Lj_wait_error
    jmp .Lj_wait_state
.Lj_wait_exit:
    movl TCB_TID(%rbx), %eax
    testl %eax, %eax
    jz .Lj_exited
    leaq TCB_TID(%rbx), %rdi
    movl %eax, %esi
    movq 8(%rsp), %rdx
    movl $1, %ecx
    call .Lwait_deadline
    testq %rax, %rax
    js .Lj_wait_error
    jmp .Lj_wait_exit
.Lj_wait_error:
    movq %rax, %r15
    call .Ljoin_edge_clear
    movq %rbx, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release         /* drop join reference only */
    movq %r15, %rax
    jmp .Lj_done
.Lj_badtime:
    movq %rax, %r15
    movq %rbx, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release
    movq %r15, %rax
    jmp .Lj_done
.Lj_exited:
    call .Ljoin_edge_clear
    movl TCB_EXIT_CANCEL(%rbx), %eax
    movl %eax, (%rsp)
    movq %r12, %rdi
    movq %r13, %rsi
    movq %rbx, %rdx
    call .Lhandle_unlink
    testq %rax, %rax
    jnz .Lj_raced
    movq %rbx, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release         /* drop table reference */
    movq %rbx, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release         /* drop join reference; may unmap stack+tcb */
    testl %r14d, %r14d
    jz .Lj_ok
    cmpl $0, (%rsp)
    jne .Lj_cancelled
.Lj_ok:
    xorl %eax, %eax
    jmp .Lj_done
.Lj_cancelled:
    movq $-ERR_ECANCELED, %rax
    jmp .Lj_done
.Lj_raced:
    movq %rbx, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release         /* drop join reference only */
    movq $-ERR_EINVAL, %rax
    jmp .Lj_done
.Lj_invalid:
    movq $-ERR_EINVAL, %rax
    jmp .Lj_done
.Lj_deadlk:
    movq %rbx, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EDEADLK, %rax
.Lj_done:
    addq $16, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_thread_join(int64_t handle) */
.globl lang_rt_thread_join
.type lang_rt_thread_join, @function
lang_rt_thread_join:
    leaq lang_rt_thread_handles(%rip), %rsi
    xorl %edx, %edx
    movq $-1, %rcx
    jmp .Ljoin_common
.size lang_rt_thread_join, .-lang_rt_thread_join

/* int64_t lang_rt_thread_join_timeout(int64_t handle, int64_t timeout_ns) */
.globl lang_rt_thread_join_timeout
.type lang_rt_thread_join_timeout, @function
lang_rt_thread_join_timeout:
    movq %rsi, %rcx
    leaq lang_rt_thread_handles(%rip), %rsi
    xorl %edx, %edx
    jmp .Ljoin_common
.size lang_rt_thread_join_timeout, .-lang_rt_thread_join_timeout

/* int64_t lang_rt_task_join(int64_t handle) */
.globl lang_rt_task_join
.type lang_rt_task_join, @function
lang_rt_task_join:
    leaq lang_rt_task_handles(%rip), %rsi
    movl $1, %edx
    movq $-1, %rcx
    jmp .Ljoin_common
.size lang_rt_task_join, .-lang_rt_task_join

/* int64_t lang_rt_task_join_timeout(int64_t handle, int64_t timeout_ns) */
.globl lang_rt_task_join_timeout
.type lang_rt_task_join_timeout, @function
lang_rt_task_join_timeout:
    movq %rsi, %rcx
    leaq lang_rt_task_handles(%rip), %rsi
    movl $1, %edx
    jmp .Ljoin_common
.size lang_rt_task_join_timeout, .-lang_rt_task_join_timeout

/* int64_t lang_rt_thread_yield(void) */
.globl lang_rt_thread_yield
.type lang_rt_thread_yield, @function
lang_rt_thread_yield:
    movl $SYS_SCHED_YIELD, %eax
    syscall
    ret
.size lang_rt_thread_yield, .-lang_rt_thread_yield

/* int64_t lang_rt_task_yield(void) */
.globl lang_rt_task_yield
.type lang_rt_task_yield, @function
lang_rt_task_yield:
    movl $SYS_SCHED_YIELD, %eax
    syscall
    ret
.size lang_rt_task_yield, .-lang_rt_task_yield

/* Common cancel helper: rdi=handle, rsi=handle table. */
.Lcancel_common:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lcancel_invalid
    movq %rax, %rbx
    movl $1, %eax
    xchgl %eax, TCB_CANCEL(%rbx)
    /* Deliver SIGUSR1 to the target OS thread (active task runner tid for
     * tasks, own tid for threads) so any blocking syscall returns EINTR.
     * The handler is a bare ret; installation is lazy and process-wide. */
    movl TCB_TID(%rbx), %r12d
    testl %r12d, %r12d
    jz .Lcancel_wake_loop
    call .Lensure_cancel_signal
    testq %rax, %rax
    js .Lcancel_wake_loop
    movl $SYS_GETPID, %eax
    syscall
    movl %eax, %edi
    movl %r12d, %esi
    movl $SIGUSR1, %edx
    movl $SYS_TGKILL, %eax
    syscall
    /* Targeted futex wake + handshake closes the register/check vs
     * futex_wait-entry race: keep waking while the target still has a
     * wait address published.  The target clears it as soon as the wake
     * (or signal EINTR) returns to the predicate loop. */
.Lcancel_wake_loop:
    movq TCB_WAIT_ADDR(%rbx), %rdi
    testq %rdi, %rdi
    jz .Lcancel_no_wake
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    movl $SYS_SCHED_YIELD, %eax
    syscall
    jmp .Lcancel_wake_loop
.Lcancel_no_wake:
    movq %rbx, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release
    xorl %eax, %eax
    jmp .Lcancel_ret
.Lcancel_invalid:
    movq $-ERR_EINVAL, %rax
.Lcancel_ret:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_thread_cancel(int64_t handle) */
.globl lang_rt_thread_cancel
.type lang_rt_thread_cancel, @function
lang_rt_thread_cancel:
    leaq lang_rt_thread_handles(%rip), %rsi
    jmp .Lcancel_common
.size lang_rt_thread_cancel, .-lang_rt_thread_cancel

/* int64_t lang_rt_task_cancel(int64_t handle) */
.globl lang_rt_task_cancel
.type lang_rt_task_cancel, @function
lang_rt_task_cancel:
    leaq lang_rt_task_handles(%rip), %rsi
    jmp .Lcancel_common
.size lang_rt_task_cancel, .-lang_rt_task_cancel

/* int64_t lang_rt_thread_cancelled(void) — current thread cancel poll */
.globl lang_rt_thread_cancelled
.type lang_rt_thread_cancelled, @function
lang_rt_thread_cancelled:
    jmp .Lcancelled_now
.size lang_rt_thread_cancelled, .-lang_rt_thread_cancelled

/* int64_t lang_rt_task_cancelled(void) — current task cancel poll */
.globl lang_rt_task_cancelled
.type lang_rt_task_cancelled, @function
lang_rt_task_cancelled:
    jmp .Lcancelled_now
.size lang_rt_task_cancelled, .-lang_rt_task_cancelled


/* ===================================================================== */
/* ABI v5: bounded M:N task scheduler, task stack/TCB pools, timers      */
/*                                                                       */
/* Tasks are queued in a futex-woken FIFO and executed by a bounded pool */
/* of N worker OS threads (N configured via task_scheduler_init, default */
/* 4, max 64).  Each running task temporarily switches the worker onto a */
/* guarded task stack acquired from a bounded stack pool and switches    */
/* back when the entry returns; stacks and TCBs are reused.  Task        */
/* handles/join/cancel semantics are those of ABI v4; language-level     */
/* tasks remain whole-run entry functions (no stackful suspension).     */
/* ===================================================================== */

/* ---- Task stack pool (guarded 512 KiB stacks, bounded cache) -------- */

/* rdi = usable stack base -> maps back to guard base = rdi - PAGE_BYTES */
.Ltask_stack_release:
    pushq %rbx
    movq %rdi, %rbx
    leaq lang_rt_sched_stack_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_sched_stack_cached(%rip), %rax
    cmpq $TASK_STACK_POOL_MAX, %rax
    jae .Ltsr_full
    movq lang_rt_sched_stack_head(%rip), %rax
    movq %rax, (%rbx)
    movq %rbx, lang_rt_sched_stack_head(%rip)
    incq lang_rt_sched_stack_cached(%rip)
    leaq lang_rt_sched_stack_lock(%rip), %rdi
    call .Lspin_unlock
    popq %rbx
    ret
.Ltsr_full:
    leaq lang_rt_sched_stack_lock(%rip), %rdi
    call .Lspin_unlock
    leaq -PAGE_BYTES(%rbx), %rdi
    movl $THREAD_STACK_TOTAL, %esi
    call .Lmunmap
    popq %rbx
    ret

/* Returns rax = usable stack base (guard base + PAGE_BYTES) or -errno. */
.Ltask_stack_acquire:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    leaq lang_rt_sched_stack_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_sched_stack_head(%rip), %rbx
    testq %rbx, %rbx
    jz .Ltsa_empty
    movq (%rbx), %rax
    movq %rax, lang_rt_sched_stack_head(%rip)
    decq lang_rt_sched_stack_cached(%rip)
    leaq lang_rt_sched_stack_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rax
    jmp .Ltsa_done
.Ltsa_empty:
    leaq lang_rt_sched_stack_lock(%rip), %rdi
    call .Lspin_unlock
    movl $THREAD_STACK_TOTAL, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Ltsa_done
    movq %rax, %rbx
    movq %rax, %rdi
    movl $PAGE_BYTES, %esi
    movl $PROT_NONE, %edx
    movl $SYS_MPROTECT, %eax
    syscall
    cmpq $-4095, %rax
    jae .Ltsa_mprot_fail
    lock incq lang_rt_sched_stack_created(%rip)
    leaq PAGE_BYTES(%rbx), %rax
    jmp .Ltsa_done
.Ltsa_mprot_fail:
    movq %rax, %r12
    movq %rbx, %rdi
    movl $THREAD_STACK_TOTAL, %esi
    call .Lmunmap
    movq %r12, %rax
.Ltsa_done:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret

/* Unmap every cached task stack (caller ensures no task is running). */
.Ltask_stack_pool_drain:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    leaq lang_rt_sched_stack_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_sched_stack_head(%rip), %rbx
    movq $0, lang_rt_sched_stack_head(%rip)
    movq $0, lang_rt_sched_stack_cached(%rip)
    leaq lang_rt_sched_stack_lock(%rip), %rdi
    call .Lspin_unlock
.Ltspd_loop:
    testq %rbx, %rbx
    jz .Ltspd_done
    movq (%rbx), %r12
    leaq -PAGE_BYTES(%rbx), %rdi
    movl $THREAD_STACK_TOTAL, %esi
    call .Lmunmap
    movq %r12, %rbx
    jmp .Ltspd_loop
.Ltspd_done:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret

/* ---- Task TCB pool (bounded cache of TCB_TASK_STRUCT_BYTES TCBs) ------ */

.Ltask_tcb_pool_release:
    cmpl $0, lang_rt_sched_started(%rip)
    je .Lttpr_free_direct
    pushq %rbx
    movq %rdi, %rbx
    leaq lang_rt_sched_tcb_lock(%rip), %rdi
    call .Lspin_lock
    /* Re-check after locking: shutdown sets started=0 before draining. */
    cmpl $0, lang_rt_sched_started(%rip)
    je .Lttpr_full
    movq lang_rt_sched_tcb_cached(%rip), %rax
    cmpq $TASK_TCB_POOL_MAX, %rax
    jae .Lttpr_full
    movq lang_rt_sched_tcb_head(%rip), %rax
    movq %rax, TCB_NEXT(%rbx)
    movq %rbx, lang_rt_sched_tcb_head(%rip)
    incq lang_rt_sched_tcb_cached(%rip)
    leaq lang_rt_sched_tcb_lock(%rip), %rdi
    call .Lspin_unlock
    popq %rbx
    ret
.Lttpr_full:
    leaq lang_rt_sched_tcb_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rdi
    popq %rbx
    jmp lang_rt_free
.Lttpr_free_direct:
    jmp lang_rt_free

.Ltask_tcb_acquire:
    pushq %rbx
    leaq lang_rt_sched_tcb_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_sched_tcb_head(%rip), %rbx
    testq %rbx, %rbx
    jz .Ltta_alloc
    movq TCB_NEXT(%rbx), %rax
    movq %rax, lang_rt_sched_tcb_head(%rip)
    decq lang_rt_sched_tcb_cached(%rip)
    leaq lang_rt_sched_tcb_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rax
    popq %rbx
    ret
.Ltta_alloc:
    leaq lang_rt_sched_tcb_lock(%rip), %rdi
    call .Lspin_unlock
    movl $TCB_TASK_STRUCT_BYTES, %edi
    call lang_rt_alloc
    popq %rbx
    ret

.Ltask_tcb_pool_drain:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    leaq lang_rt_sched_tcb_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_sched_tcb_head(%rip), %rbx
    movq $0, lang_rt_sched_tcb_head(%rip)
    movq $0, lang_rt_sched_tcb_cached(%rip)
    leaq lang_rt_sched_tcb_lock(%rip), %rdi
    call .Lspin_unlock
.Lttpd_loop:
    testq %rbx, %rbx
    jz .Lttpd_done
    movq TCB_NEXT(%rbx), %r12
    movq %rbx, %rdi
    call lang_rt_free
    movq %r12, %rbx
    jmp .Lttpd_loop
.Lttpd_done:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret

/* ---- Worker creation and loop --------------------------------------- */

/* Called with scheduler lock held. rdi = worker index.
 * Returns rax = 0 on success or negative errno. */
.Lworker_create:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12           /* index */
    movl $TCB_PAGE_BYTES, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Lwc_done
    movq %rax, %r13           /* tcb */
    movl $THREAD_STACK_TOTAL, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Lwc_stack_fail
    movq %rax, %r14           /* stack map */
    movq %rax, %rdi
    movl $PAGE_BYTES, %esi
    movl $PROT_NONE, %edx
    movl $SYS_MPROTECT, %eax
    syscall
    cmpq $-4095, %rax
    jae .Lwc_mprot_fail
    movl $SYS_GETTID, %eax
    syscall
    movq $1, OBJ_REF(%r13)
    movq %r13, TCB_SELF(%r13)
    movq $0, TCB_ENTRY(%r13)
    movq $0, TCB_ARG(%r13)
    movq %r14, TCB_STACK_MAP(%r13)
    movq $THREAD_STACK_TOTAL, TCB_STACK_MAP_SIZE(%r13)
    leaq PAGE_BYTES(%r14), %rax
    movq %rax, TCB_STACK_BASE(%r13)
    movq $THREAD_STACK_BYTES, TCB_STACK_SIZE(%r13)
    movl $0, TCB_STATE(%r13)
    movl $0, TCB_CANCEL(%r13)
    movl $0, TCB_TID(%r13)
    movl $0, TCB_EXIT_CANCEL(%r13)
    movl $0, TCB_IS_TASK(%r13)
    movl $1, TCB_IS_WORKER(%r13)
    movq $0, TCB_FRAME_COUNT(%r13)
    movq $0, TCB_TASK_CUR(%r13)
    movq %r12, TCB_NEXT(%r13)  /* worker index (never run-queued) */
    movq $0, TCB_DEADLINE(%r13)
    movq $0, TCB_DELAY_NEXT(%r13)
    leaq THREAD_STACK_TOTAL(%r14), %r15
    andq $-16, %r15
    subq $8, %r15
    movq %r13, (%r15)
    call .Lensure_tls
    movl $CLONE_FLAGS, %edi
    movq %r15, %rsi
    xorl %edx, %edx
    leaq TCB_TID(%r13), %r10
    movq %r13, %r8
    movl $SYS_CLONE, %eax
    syscall
    testq %rax, %rax
    js .Lwc_clone_fail
    jz .Lworker_child
    leaq lang_rt_sched_worker_tcbs(%rip), %rax
    movq %r13, (%rax,%r12,8)
    incq lang_rt_sched_live_workers(%rip)
    xorl %eax, %eax
    jmp .Lwc_done
.Lwc_clone_fail:
    movq %rax, %r15
    movq %r14, %rdi
    movl $THREAD_STACK_TOTAL, %esi
    call .Lmunmap
    jmp .Lwc_free_tcb
.Lwc_mprot_fail:
    movq %rax, %r15
    movq %r14, %rdi
    movl $THREAD_STACK_TOTAL, %esi
    call .Lmunmap
    jmp .Lwc_free_tcb
.Lwc_stack_fail:
    movq %rax, %r15
.Lwc_free_tcb:
    movq %r13, %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    movq %r15, %rax
    jmp .Lwc_done
.Lwc_stack_fail_done:
    movq %rax, %r15
    jmp .Lwc_free_tcb
.Lwc_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Worker kernel entry (clone child): tcb pointer is at 0(%rsp). */
.Lworker_child:
    popq %rbx
    movq %rbx, %rsi
    movl $ARCH_SET_GS, %edi
    movl $SYS_ARCH_PRCTL, %eax
    syscall
    movl $SYS_GETTID, %eax
    syscall
    movl %eax, TCB_TID(%rbx)
    movq %rbx, %rdi
    call .Lworker_loop
    call .Lalloc_cache_flush_cur
    movl $1, %eax
    xchgl %eax, TCB_STATE(%rbx)
    leaq TCB_STATE(%rbx), %rdi
    movl $FUTEX_WAKE, %esi
    movl $0x7fffffff, %edx
    xorl %r10d, %r10d
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_FUTEX, %eax
    syscall
    xorl %edi, %edi
    movl $SYS_EXIT, %eax
    syscall
    ud2

/* Worker body: rdi = worker tcb. Never returns while scheduler runs. */
.Lworker_loop:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
.Lwl_retry:
    /* Run-queue pop: own per-worker FIFO first, then steal from peers,
     * taking only the lock of the queue being popped. */
    movq TCB_NEXT(%r12), %r15  /* worker index (stable in worker TCB) */
    movq %r15, %rdi
    call .Llq_pop
    movq %rax, %rbx
    testq %rbx, %rbx
    jnz .Lwl_run_task
    /* Work stealing: scan peers round-robin starting at (idx+1) % live. */
    movl $1, %r13d
.Lwl_steal_loop:
    movq lang_rt_sched_live_workers(%rip), %rcx
    cmpq %rcx, %r13
    jae .Lwl_check_delay
    leaq (%r15,%r13), %rdi
    cmpq %rcx, %rdi
    jb .Lwl_steal_idx_ok
    subq %rcx, %rdi
.Lwl_steal_idx_ok:
    call .Llq_pop
    movq %rax, %rbx
    testq %rbx, %rbx
    jnz .Lwl_run_task
    incq %r13
    jmp .Lwl_steal_loop
/* No runnable task seen: re-check under the scheduler lock, then sleep on the
     * scheduler wake futex.  Enqueues hold the scheduler lock, so a zero
     * queue_depth here means none can be missed.  Delayed tasks and timers
     * are promoted/fired by the dedicated timer thread. */
.Lwl_check_delay:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    cmpl $0, lang_rt_sched_shutdown(%rip)
    jne .Lwl_exit_locked
    cmpq $0, lang_rt_sched_queue_depth(%rip)
    je .Lwl_sleep
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    pause
    jmp .Lwl_retry
.Lwl_sleep:
    movl lang_rt_sched_wake(%rip), %r14d
    incl lang_rt_sched_sleepers(%rip)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq lang_rt_sched_wake(%rip), %rdi
    movl %r14d, %esi
    movq $-1, %rdx
    call lang_rt_futex_wait
    lock decl lang_rt_sched_sleepers(%rip)
    jmp .Lwl_retry

.Lwl_run_task:
    movq %r12, %rdi
    movq %rbx, %rsi
    call .Lworker_run_task
    /* Account completion and publish TCB_STATE under the scheduler lock so
     * a join that observes completion also observes active_tasks already
     * decremented (shutdown(0) immediately after join is race-free). */
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    lock decq lang_rt_sched_active(%rip)  /* poppers increment it unlocked */
    incq lang_rt_sched_tasks_completed(%rip)
    movl $1, %eax
    xchgl %eax, TCB_STATE(%rbx)
    cmpl $0, TCB_JOIN_WAITERS(%rbx)
    je .Lwl_no_task_wake
    leaq TCB_STATE(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
.Lwl_no_task_wake:
    xorl %r14d, %r14d
    movq lang_rt_sched_queue_depth(%rip), %rax
    orq lang_rt_sched_delay_depth(%rip), %rax
    orq lang_rt_sched_active(%rip), %rax
    testq %rax, %rax
    jnz .Lwl_complete_unlock
    incl lang_rt_sched_idle(%rip)
    movl $1, %r14d
.Lwl_complete_unlock:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    testl %r14d, %r14d
    jz .Lwl_release_run_ref
    leaq lang_rt_sched_idle(%rip), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
.Lwl_release_run_ref:
    movq %rbx, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release
    jmp .Lwl_retry
.Lwl_exit_locked:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Dispatch one timer callback off the timer thread.  rdi = timer with an
 * extra operation reference and state TIMER_RUNNING.  The callback runs on
 * a detached helper thread so a callback that blocks (mutex, sleep, I/O)
 * cannot stall later timers or delayed-task promotion.  If a helper thread
 * cannot be created the callback runs inline on the timer thread, exactly
 * as in ABI v6. */
.Ltimer_dispatch:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx           /* timer */
    call .Lensure_tls
    movl $TCB_PAGE_BYTES, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Ltd_inline
    movq %rax, %r12           /* thread TCB */
    movq $1, OBJ_REF(%r12)
    movq %r12, TCB_SELF(%r12)
    leaq .Ltimer_thread_entry(%rip), %rax
    movq %rax, TCB_ENTRY(%r12)
    movq %rbx, TCB_ARG(%r12)
    movl $0, TCB_IS_TASK(%r12)
    movl $0, TCB_STATE(%r12)
    movl $0, TCB_CANCEL(%r12)
    movl $0, TCB_TID(%r12)
    movl $0, TCB_EXIT_CANCEL(%r12)
    movq $0, TCB_FRAME_COUNT(%r12)
    movq $0, TCB_STACK_MAP(%r12)
    movq $0, TCB_STACK_MAP_SIZE(%r12)
    movl $THREAD_STACK_TOTAL, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Ltd_tcb_fail
    movq %rax, %r13           /* stack map base */
    movq %rax, %rdi
    movl $PAGE_BYTES, %esi
    movl $PROT_NONE, %edx
    movl $SYS_MPROTECT, %eax
    syscall
    cmpq $-4095, %rax
    jae .Ltd_stack_fail
    movq %r13, TCB_STACK_MAP(%r12)
    movq $THREAD_STACK_TOTAL, TCB_STACK_MAP_SIZE(%r12)
    leaq PAGE_BYTES(%r13), %rax
    movq %rax, TCB_STACK_BASE(%r12)
    movq $THREAD_STACK_BYTES, TCB_STACK_SIZE(%r12)
    leaq THREAD_STACK_TOTAL(%r13), %rsi
    andq $-16, %rsi
    subq $8, %rsi
    movq %r12, (%rsi)
    movl $CLONE_FLAGS_DETACHED, %edi
    xorl %edx, %edx
    leaq TCB_TID(%r12), %r10
    movq %r12, %r8
    movl $SYS_CLONE, %eax
    syscall
    testq %rax, %rax
    js .Ltd_clone_fail
    jz .Ltimer_thread_entry
    popq %r13
    popq %r12
    popq %rbx
    ret
.Ltd_tcb_fail:
    movq %r12, %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    jmp .Ltd_inline
.Ltd_stack_fail:
    movq %r13, %rdi
    movl $THREAD_STACK_TOTAL, %esi
    call .Lmunmap
    movq %r12, %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    jmp .Ltd_inline
.Ltd_clone_fail:
    movq TCB_STACK_MAP(%r12), %rdi
    movl $THREAD_STACK_TOTAL, %esi
    call .Lmunmap
    movq %r12, %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
.Ltd_inline:
    movq %rbx, %rdi
    call .Lworker_run_timer
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Detached timer-callback thread: kernel enters here (the clone child
 * branch above) on the new guarded stack with the TCB at 0(%rsp). */
.Ltimer_thread_entry:
    addq $8, %rsp             /* drop the TCB slot, restore 16-byte align */
    movq %r12, %rsi
    movl $ARCH_SET_GS, %edi
    movl $SYS_ARCH_PRCTL, %eax
    syscall
    movl $SYS_GETTID, %eax
    syscall
    movl %eax, TCB_TID(%r12)
    movq TCB_ARG(%r12), %rdi
    call .Lworker_run_timer
    call .Lalloc_cache_flush_cur
    /* Nothing below may touch the stack: release it, then the TCB, then
     * exit with raw syscalls only. */
    movq TCB_STACK_MAP(%r12), %rdi
    movl $THREAD_STACK_TOTAL, %esi
    movl $SYS_MUNMAP, %eax
    syscall
    movq %r12, %rdi
    movl $TCB_PAGE_BYTES, %esi
    movl $SYS_MUNMAP, %eax
    syscall
    xorl %edi, %edi
    movl $SYS_EXIT, %eax
    syscall
    ud2

/* Run one timer callback; rdi = timer with an extra operation reference. */
.Lworker_run_timer:
    pushq %rbx
    movq %rdi, %rbx
    movq TIMER_ARG(%rbx), %rdi
    call *TIMER_CB(%rbx)
    call .Lcancel_tcb
    movq %rax, %rdi
    call .Lwfg_thread_exit
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    movl $TIMER_IDLE, TIMER_STATE(%rbx)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq TIMER_STATE(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    movq %rbx, %rdi
    leaq .Lfree_timer_obj(%rip), %rsi
    call .Lobj_release
    popq %rbx
    ret

/* ---- Dedicated timer thread ----------------------------------------- */
/* The timer thread services all armed timer handles and promotes due
 * delayed tasks into the run queues, independent of worker availability.
 * Workers no longer poll deadlines; they sleep until the timer thread or a
 * task submission wakes them. */

/* rdi = queue index (< TASK_MAX_WORKERS).  Pop the oldest task of that local
 * queue under its own lock; returns rax = task or 0.  active is raised before
 * queue_depth is lowered, so a reader that loads queue_depth first always
 * sees a task in transit.  Clobbers caller-saved registers. */
.Llq_pop:
    leaq lang_rt_sched_lq_head(%rip), %rcx
    cmpq $0, (%rcx,%rdi,8)     /* unlocked hint; sleepers re-check depth */
    je .Llqp_empty
    movq %rdi, %rdx
    shlq $6, %rdi
    leaq lang_rt_sched_lq_lock(%rip), %r8
    addq %rdi, %r8
    movq %r8, %rdi
    call .Lspin_lock
    movq (%rcx,%rdx,8), %rsi
    testq %rsi, %rsi
    jz .Llqp_unlock
    movq TCB_NEXT(%rsi), %rax
    movq %rax, (%rcx,%rdx,8)
    testq %rax, %rax
    jnz .Llqp_count
    leaq lang_rt_sched_lq_tail(%rip), %rcx
    movq $0, (%rcx,%rdx,8)
.Llqp_count:
    leaq lang_rt_sched_lq_depth(%rip), %rcx
    decq (%rcx,%rdx,8)
    lock incq lang_rt_sched_active(%rip)
    lock decq lang_rt_sched_queue_depth(%rip)
    movq $0, TCB_NEXT(%rsi)
.Llqp_unlock:
    movq %r8, %rdi
    call .Lspin_unlock
    movq %rsi, %rax
    ret
.Llqp_empty:
    xorl %eax, %eax
    ret

/* rsi = task TCB; scheduler lock held. Enqueue on a round-robin local FIFO. */
.Lqueue_task_locked:
    movq lang_rt_sched_rr_next(%rip), %rax
    movq lang_rt_sched_live_workers(%rip), %r8
    testq %r8, %r8
    jz .Lqtl_idx0
    xorl %edx, %edx
    divq %r8
    movq %rdx, %rcx
    jmp .Lqtl_have_idx
.Lqtl_idx0:
    xorl %ecx, %ecx
.Lqtl_have_idx:
    incq lang_rt_sched_rr_next(%rip)
    movq $0, TCB_NEXT(%rsi)
    movq %rcx, %rax
    shlq $6, %rax
    leaq lang_rt_sched_lq_lock(%rip), %r8
    addq %rax, %r8
    movq %r8, %rdi
    call .Lspin_lock
    shlq $3, %rcx
    leaq lang_rt_sched_lq_tail(%rip), %rdi
    movq (%rdi,%rcx), %rax
    testq %rax, %rax
    jz .Lqtl_empty
    movq %rsi, TCB_NEXT(%rax)
    movq %rsi, (%rdi,%rcx)
    jmp .Lqtl_queued
.Lqtl_empty:
    leaq lang_rt_sched_lq_head(%rip), %rdi
    movq %rsi, (%rdi,%rcx)
    leaq lang_rt_sched_lq_tail(%rip), %rdi
    movq %rsi, (%rdi,%rcx)
.Lqtl_queued:
    leaq lang_rt_sched_lq_depth(%rip), %rdi
    incq (%rdi,%rcx)
    lock incq lang_rt_sched_queue_depth(%rip)
    movq %r8, %rdi
    call .Lspin_unlock
    ret

/* Create the dedicated timer thread. Scheduler lock held.
 * Returns rax = 0 or negative errno; stores TCB in lang_rt_sched_timer_tcb. */
.Ltimer_thread_create:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movl $TCB_PAGE_BYTES, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Lttc_fail
    movq %rax, %r13           /* tcb */
    movl $THREAD_STACK_TOTAL, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Lttc_stack_fail
    movq %rax, %r14           /* stack map */
    movq %rax, %rdi
    movl $PAGE_BYTES, %esi
    movl $PROT_NONE, %edx
    movl $SYS_MPROTECT, %eax
    syscall
    cmpq $-4095, %rax
    jae .Lttc_mprot_fail
    movq $1, OBJ_REF(%r13)
    movq %r13, TCB_SELF(%r13)
    movq $0, TCB_ENTRY(%r13)
    movq $0, TCB_ARG(%r13)
    movq %r14, TCB_STACK_MAP(%r13)
    movq $THREAD_STACK_TOTAL, TCB_STACK_MAP_SIZE(%r13)
    leaq PAGE_BYTES(%r14), %rax
    movq %rax, TCB_STACK_BASE(%r13)
    movq $THREAD_STACK_BYTES, TCB_STACK_SIZE(%r13)
    movl $0, TCB_STATE(%r13)
    movl $0, TCB_CANCEL(%r13)
    movl $0, TCB_TID(%r13)
    movl $0, TCB_EXIT_CANCEL(%r13)
    movl $0, TCB_IS_TASK(%r13)
    movl $1, TCB_IS_WORKER(%r13)
    movq $0, TCB_FRAME_COUNT(%r13)
    movq $0, TCB_TASK_CUR(%r13)
    movq $0, TCB_NEXT(%r13)
    movq $0, TCB_DEADLINE(%r13)
    movq $0, TCB_DELAY_NEXT(%r13)
    movl $0, TCB_JOIN_WAITERS(%r13)
    movl $0, TCB_BLOCKED(%r13)
    movq $0, TCB_WAIT_ADDR(%r13)
    leaq THREAD_STACK_TOTAL(%r14), %r15
    andq $-16, %r15
    subq $8, %r15
    movq %r13, (%r15)
    call .Lensure_tls
    movl $CLONE_FLAGS, %edi
    movq %r15, %rsi
    xorl %edx, %edx
    leaq TCB_TID(%r13), %r10
    movq %r13, %r8
    movl $SYS_CLONE, %eax
    syscall
    testq %rax, %rax
    js .Lttc_clone_fail
    jz .Ltimer_child
    movq %r13, lang_rt_sched_timer_tcb(%rip)
    xorl %eax, %eax
    jmp .Lttc_done
.Lttc_clone_fail:
    movq %rax, %r15
    movq %r14, %rdi
    movl $THREAD_STACK_TOTAL, %esi
    call .Lmunmap
    jmp .Lttc_free_tcb
.Lttc_mprot_fail:
    movq %rax, %r15
    movq %r14, %rdi
    movl $THREAD_STACK_TOTAL, %esi
    call .Lmunmap
    jmp .Lttc_free_tcb
.Lttc_stack_fail:
    movq %rax, %r15
.Lttc_free_tcb:
    movq %r13, %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    movq %r15, %rax
    jmp .Lttc_done
.Lttc_fail:
    jmp .Lttc_done
.Lttc_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Timer thread kernel entry (clone child): tcb pointer at 0(%rsp). */
.Ltimer_child:
    popq %rbx
    movq %rbx, %rsi
    movl $ARCH_SET_GS, %edi
    movl $SYS_ARCH_PRCTL, %eax
    syscall
    movl $SYS_GETTID, %eax
    syscall
    movl %eax, TCB_TID(%rbx)
    movq %rbx, %rdi
    call .Ltimer_loop
    call .Lalloc_cache_flush_cur
    movl $1, %eax
    xchgl %eax, TCB_STATE(%rbx)
    leaq TCB_STATE(%rbx), %rdi
    movl $FUTEX_WAKE, %esi
    movl $0x7fffffff, %edx
    xorl %r10d, %r10d
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_FUTEX, %eax
    syscall
    xorl %edi, %edi
    movl $SYS_EXIT, %eax
    syscall
    ud2

/* Timer thread body. rdi = timer thread TCB. */
.Ltimer_loop:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
.Ltl_retry:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    cmpl $0, lang_rt_sched_shutdown(%rip)
    jne .Ltl_exit_locked
    call .Lmonotonic_ns
    testq %rax, %rax
    js .Ltl_time_err
    movq %rax, %r12            /* now */
    /* Promote every due delayed task to the worker run queues. */
.Ltl_promote:
    movq lang_rt_sched_delay_head(%rip), %rbx
    testq %rbx, %rbx
    jz .Ltl_promote_done
    movq TCB_DEADLINE(%rbx), %rax
    cmpq %r12, %rax
    ja .Ltl_promote_done
    movq TCB_DELAY_NEXT(%rbx), %rax
    movq %rax, lang_rt_sched_delay_head(%rip)
    testq %rax, %rax
    jnz .Ltl_dpoped
    movq $0, lang_rt_sched_delay_tail(%rip)
.Ltl_dpoped:
    decq lang_rt_sched_delay_depth(%rip)
    movq $0, TCB_DELAY_NEXT(%rbx)
    movq %rbx, %rsi
    call .Lqueue_task_locked
    incl lang_rt_sched_wake(%rip)
    jmp .Ltl_promote
.Ltl_promote_done:
    /* Grow the pool if promoted work is queued and all workers are blocked. */
    call .Lmaybe_grow_workers_locked
    /* Scan timers for a due callback and the nearest future deadline. */
    movabsq $WAIT_DEADLINE_INFINITE, %r13
    xorl %r15d, %r15d          /* due timer candidate */
    movq lang_rt_sched_timer_head(%rip), %rbx
.Ltl_tscan:
    testq %rbx, %rbx
    jz .Ltl_tscan_done
    movq TIMER_DEADLINE(%rbx), %rax
    cmpq %r13, %rax
    jae .Ltl_tnext
    movq %rax, %r13
    cmpq %r12, %rax
    ja .Ltl_tnext
    movq %rbx, %r15
.Ltl_tnext:
    movq TIMER_NEXT(%rbx), %rbx
    jmp .Ltl_tscan
.Ltl_tscan_done:
    testq %r15, %r15
    jz .Ltl_no_due
    movq %r15, %rbx
    movq %rbx, %rdi
    call .Ltimers_unlink_locked
    decq lang_rt_sched_timer_armed(%rip)
    movl $TIMER_RUNNING, TIMER_STATE(%rbx)
    lock incq TIMER_REF(%rbx)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rdi
    call .Ltimer_dispatch
    jmp .Ltl_retry
.Ltl_no_due:
    movq lang_rt_sched_delay_head(%rip), %rax
    testq %rax, %rax
    jz .Ltl_min_done
    movq TCB_DEADLINE(%rax), %rcx
    cmpq %r13, %rcx
    jae .Ltl_min_done
    movq %rcx, %r13
.Ltl_min_done:
    movabsq $WAIT_DEADLINE_INFINITE, %rax
    cmpq %rax, %r13
    je .Ltl_wait_inf
    cmpq %r12, %r13
    jbe .Ltl_retry_now
    movq %r13, %r14
    subq %r12, %r14
    jmp .Ltl_do_wait
.Ltl_wait_inf:
    movq $-1, %r14
.Ltl_do_wait:
    movl lang_rt_sched_timer_wake(%rip), %r15d
    movl lang_rt_sched_sleepers(%rip), %ebx
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    testl %ebx, %ebx
    jz .Ltl_no_sched_wake
    leaq lang_rt_sched_wake(%rip), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
.Ltl_no_sched_wake:
    leaq lang_rt_sched_timer_wake(%rip), %rdi
    movl %r15d, %esi
    movq %r14, %rdx
    call lang_rt_futex_wait
    jmp .Ltl_retry
.Ltl_retry_now:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    jmp .Ltl_retry
.Ltl_time_err:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movl $1000000, %edi
    call lang_rt_sleep_ns
    jmp .Ltl_retry
.Ltl_exit_locked:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Execute one task TCB on a pooled task stack.  rdi=worker, rsi=task.
 * Completion publishes TCB_STATE/TCB_EXIT_CANCEL and drops the run ref. */
.Lworker_run_task:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    call .Ltask_stack_acquire
    testq %rax, %rax
    js .Lwrt_no_stack
    movq %rax, %r14
    jmp .Lwrt_have_stack
.Lwrt_no_stack:
    xorl %r14d, %r14d
.Lwrt_have_stack:
    movq %r13, TCB_TASK_CUR(%r12)
    movl TCB_TID(%r12), %eax   /* runner tid for signal-based cancellation */
    movl %eax, TCB_TID(%r13)
    movq $0, TCB_FRAME_COUNT(%r12)
    movq %rsp, %r15
    testq %r14, %r14
    jz .Lwrt_same_stack
    leaq THREAD_STACK_BYTES(%r14), %rax
    andq $-16, %rax
    movq %rax, %rsp
    movq TCB_ARG(%r13), %rdi
    call *TCB_ENTRY(%r13)
    movq %r15, %rsp
    jmp .Lwrt_after_entry
.Lwrt_same_stack:
    movq TCB_ARG(%r13), %rdi
    call *TCB_ENTRY(%r13)
.Lwrt_after_entry:
    movq $0, TCB_TASK_CUR(%r12)
    xorl %eax, %eax
    xchgl %eax, TCB_TID(%r13)
    movq $0, TCB_FRAME_COUNT(%r12)
    testq %r14, %r14
    jz .Lwrt_no_release
    movq %r14, %rdi
    call .Ltask_stack_release
.Lwrt_no_release:
    movq %r13, %rdi
    call .Lwfg_thread_exit
    movl TCB_CANCEL(%r13), %eax
    movl %eax, TCB_EXIT_CANCEL(%r13)
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Unlink timer (rdi) from armed list; scheduler lock held. Clobbers rax/rcx/rdx. */
.Ltimers_unlink_locked:
    leaq lang_rt_sched_timer_head(%rip), %rax
    movq (%rax), %rcx
    testq %rcx, %rcx
    jz .Ltul_done
.Ltul_scan:
    cmpq %rdi, %rcx
    je .Ltul_head
    movq TIMER_NEXT(%rcx), %rdx
    testq %rdx, %rdx
    jz .Ltul_done
    cmpq %rdi, %rdx
    je .Ltul_prev
    movq %rdx, %rcx
    jmp .Ltul_scan
.Ltul_prev:
    movq TIMER_NEXT(%rdi), %rax
    movq %rax, TIMER_NEXT(%rcx)
    movq $0, TIMER_NEXT(%rdi)
    ret
.Ltul_head:
    movq TIMER_NEXT(%rdi), %rdx
    leaq lang_rt_sched_timer_head(%rip), %rax
    movq %rdx, (%rax)
    movq $0, TIMER_NEXT(%rdi)
.Ltul_done:
    ret

/* Worker-pool growth for blocking tasks. Scheduler lock held.
 * If every live worker is parked in a cancellable wait with runnable work
 * pending, create one more worker up to TASK_MAX_WORKERS.  Failures are
 * ignored (the task remains queued for normal wakeups). */
.Lmaybe_grow_workers_locked:
    pushq %rbx
    cmpl $0, lang_rt_sched_started(%rip)
    je .Lmgwl_done
    cmpl $0, lang_rt_sched_stopping(%rip)
    jne .Lmgwl_done
    cmpl $0, lang_rt_sched_shutdown(%rip)
    jne .Lmgwl_done
    movq lang_rt_sched_live_workers(%rip), %rcx
    testq %rcx, %rcx
    jz .Lmgwl_done
    cmpq $TASK_MAX_WORKERS, %rcx
    jae .Lmgwl_done
    movl lang_rt_sched_blocked_workers(%rip), %eax
    cmpq %rcx, %rax
    jb .Lmgwl_done
    cmpq $0, lang_rt_sched_queue_depth(%rip)
    je .Lmgwl_done
    movq %rcx, %rbx
    movq %rbx, %rdi
    call .Lworker_create
    testq %rax, %rax
    js .Lmgwl_done
.Lmgwl_done:
    popq %rbx
    ret

/* Ensure the worker pool is running. Scheduler lock must be held.
 * Returns rax = 0 or negative errno. */
.Lsched_ensure_locked:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    cmpl $0, lang_rt_sched_stopping(%rip)
    jne .Lsel_busy
    cmpl $0, lang_rt_sched_started(%rip)
    jne .Lsel_ok
    movq lang_rt_sched_configured(%rip), %r12
    testq %r12, %r12
    jnz .Lsel_have_count
    movq $TASK_DEFAULT_WORKERS, %r12
    movq %r12, lang_rt_sched_configured(%rip)
.Lsel_have_count:
    /* Fresh run counters. Timer list/armed count persists across restarts. */
    movq $0, lang_rt_sched_queue_head(%rip)
    movq $0, lang_rt_sched_queue_tail(%rip)
    movq $0, lang_rt_sched_queue_depth(%rip)
    movq $0, lang_rt_sched_delay_head(%rip)
    movq $0, lang_rt_sched_delay_tail(%rip)
    movq $0, lang_rt_sched_delay_depth(%rip)
    movq $0, lang_rt_sched_active(%rip)
    movq $0, lang_rt_sched_tasks_submitted(%rip)
    movq $0, lang_rt_sched_tasks_completed(%rip)
    movq $0, lang_rt_sched_stack_created(%rip)
    movq $0, lang_rt_sched_stack_cached(%rip)
    movq $0, lang_rt_sched_tcb_cached(%rip)
    movl $1, lang_rt_sched_started(%rip)
    movl $0, lang_rt_sched_sleepers(%rip)
    movl $0, lang_rt_sched_blocked_workers(%rip)
    movq $0, lang_rt_sched_live_workers(%rip)
    movq $0, lang_rt_sched_rr_next(%rip)
    leaq lang_rt_sched_lq_head(%rip), %rdi
    xorl %eax, %eax
    movl $(3 * TASK_MAX_WORKERS), %ecx
    rep stosq
    movq $0, lang_rt_sched_timer_tcb(%rip)
    call .Ltimer_thread_create
    testq %rax, %rax
    js .Lsel_create_fail
    xorl %r13d, %r13d
.Lsel_loop:
    cmpq %r12, %r13
    jae .Lsel_ok
    movq %r13, %rdi
    call .Lworker_create
    testq %rax, %rax
    js .Lsel_create_fail
    incq %r13
    jmp .Lsel_loop
.Lsel_create_fail:
    movq %rax, %r14
    movq lang_rt_sched_live_workers(%rip), %rax
    testq %rax, %rax
    jnz .Lsel_ok
    movl $0, lang_rt_sched_started(%rip)
    movq %r14, %rax
    jmp .Lsel_ret
.Lsel_ok:
    xorl %eax, %eax
    jmp .Lsel_ret
.Lsel_busy:
    movq $-ERR_EBUSY, %rax
.Lsel_ret:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Stop and reap one worker TCB, then unmap its stack and TCB page. */
.Lworker_stop_join:
    pushq %rbx
    movq %rdi, %rbx
.Lwsj_state:
    movl TCB_STATE(%rbx), %eax
    testl %eax, %eax
    jnz .Lwsj_state_done
    leaq TCB_STATE(%rbx), %rdi
    xorl %esi, %esi
    movabsq $WAIT_DEADLINE_INFINITE, %rdx
    xorl %ecx, %ecx
    call .Lwait_deadline
    jmp .Lwsj_state
.Lwsj_state_done:
    movl TCB_TID(%rbx), %eax
    testl %eax, %eax
    jz .Lwsj_free
    leaq TCB_TID(%rbx), %rdi
    movl %eax, %esi
    movabsq $WAIT_DEADLINE_INFINITE, %rdx
    xorl %ecx, %ecx
    call .Lwait_deadline
    jmp .Lwsj_state_done
.Lwsj_free:
    movq TCB_STACK_MAP(%rbx), %rdi
    testq %rdi, %rdi
    jz .Lwsj_tcb
    movq TCB_STACK_MAP_SIZE(%rbx), %rsi
    call .Lmunmap
.Lwsj_tcb:
    movq %rbx, %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    popq %rbx
    ret

/* ---- Task submission ------------------------------------------------ */

/* rdi=entry, rsi=arg, rdx=delay_ns (>=0). */
.Ltask_spawn_common:
    testq %rdi, %rdi
    jz .Ltsc_einval_early
    testq %rdx, %rdx
    js .Ltsc_einval_early
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    call .Ltask_tcb_acquire
    testq %rax, %rax
    jz .Ltsc_nomem
    movq %rax, %r15
    movq $1, OBJ_REF(%r15)
    movq %r12, TCB_ENTRY(%r15)
    movq %r13, TCB_ARG(%r15)
    movq $0, TCB_STACK_BASE(%r15)
    movq $0, TCB_STACK_SIZE(%r15)
    movq $0, TCB_STACK_MAP(%r15)
    movq $0, TCB_STACK_MAP_SIZE(%r15)
    movl $0, TCB_STATE(%r15)
    movl $0, TCB_CANCEL(%r15)
    movl $0, TCB_TID(%r15)
    movl $0, TCB_EXIT_CANCEL(%r15)
    movl $1, TCB_IS_TASK(%r15)
    movl $0, TCB_IS_WORKER(%r15)
    movq $0, TCB_FRAME_COUNT(%r15)
    movq $0, TCB_TASK_CUR(%r15)
    movq $0, TCB_NEXT(%r15)
    movq $0, TCB_DEADLINE(%r15)
    movq $0, TCB_DELAY_NEXT(%r15)
    movl $0, TCB_JOIN_WAITERS(%r15)
    movl $0, TCB_BLOCKED(%r15)
    movq $0, TCB_WAIT_ADDR(%r15)
    movq $0, TCB_JOIN_TARGET(%r15)
    movq $0, TCB_WAIT_OBJ(%r15)
    movq $0, TCB_WAIT_AUX(%r15)
    movq $0, TCB_WAIT_NEXT(%r15)
    movq $0, TCB_WAIT_PREV(%r15)
    movl $0, TCB_WAIT_KIND(%r15)
    movl $0, TCB_HELD(%r15)
    testq %r14, %r14
    jz .Ltsc_no_deadline
    call .Lmonotonic_ns
    testq %rax, %rax
    js .Ltsc_time_err
    addq %r14, %rax
    jno .Ltsc_store_deadline
    movabsq $WAIT_DEADLINE_INFINITE, %rax
.Ltsc_store_deadline:
    movq %rax, TCB_DEADLINE(%r15)
.Ltsc_no_deadline:
    leaq lang_rt_task_handles(%rip), %rdi
    movq %r15, %rsi
    call .Lhandle_insert
    cmpq $-1, %rax
    je .Ltsc_full
    movq %rax, %rbx
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    call .Lsched_ensure_locked
    testq %rax, %rax
    js .Ltsc_sched_fail
    lock incq OBJ_REF(%r15)
    testq %r14, %r14
    jnz .Ltsc_delay_insert
    movq %r15, %rsi
    call .Lqueue_task_locked
    jmp .Ltsc_committed
.Ltsc_delay_insert:
    movq $0, TCB_DELAY_NEXT(%r15)
    movq lang_rt_sched_delay_head(%rip), %rcx
    xorl %edx, %edx
.Ltsc_delay_loop:
    testq %rcx, %rcx
    jz .Ltsc_delay_found
    movq TCB_DEADLINE(%rcx), %rax
    cmpq TCB_DEADLINE(%r15), %rax
    jbe .Ltsc_delay_advance
    jmp .Ltsc_delay_found
.Ltsc_delay_advance:
    movq %rcx, %rdx
    movq TCB_DELAY_NEXT(%rcx), %rcx
    jmp .Ltsc_delay_loop
.Ltsc_delay_found:
    movq %rcx, TCB_DELAY_NEXT(%r15)
    testq %rdx, %rdx
    jz .Ltsc_delay_head
    movq %r15, TCB_DELAY_NEXT(%rdx)
    jmp .Ltsc_delay_tail
.Ltsc_delay_head:
    movq %r15, lang_rt_sched_delay_head(%rip)
.Ltsc_delay_tail:
    testq %rcx, %rcx
    jnz .Ltsc_delay_count
    movq %r15, lang_rt_sched_delay_tail(%rip)
.Ltsc_delay_count:
    incq lang_rt_sched_delay_depth(%rip)
.Ltsc_committed:
    testq %r14, %r14
    jnz .Ltsc_no_grow
    call .Lmaybe_grow_workers_locked
.Ltsc_no_grow:
    incq lang_rt_sched_tasks_submitted(%rip)
    testq %r14, %r14
    jnz .Ltsc_delayed_notify
    incl lang_rt_sched_wake(%rip)
    movl lang_rt_sched_sleepers(%rip), %r12d
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    testl %r12d, %r12d
    jz .Ltsc_no_wake
    leaq lang_rt_sched_wake(%rip), %rdi
    movl $1, %esi
    call lang_rt_futex_wake
    jmp .Ltsc_no_wake
.Ltsc_delayed_notify:
    incl lang_rt_sched_timer_wake(%rip)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq lang_rt_sched_timer_wake(%rip), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
.Ltsc_no_wake:
    movq %rbx, %rax
    jmp .Ltsc_done
.Ltsc_sched_fail:
    movq %rax, %r14
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rdi
    leaq lang_rt_task_handles(%rip), %rsi
    movq %r15, %rdx
    call .Lhandle_unlink
    testq %rax, %rax
    jnz .Ltsc_sf_ret
    movq %r15, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release
.Ltsc_sf_ret:
    movq %r14, %rax
    jmp .Ltsc_done
.Ltsc_time_err:
    movq %rax, %r14
    movq %r15, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release
    movq %r14, %rax
    jmp .Ltsc_done
.Ltsc_full:
    movq %r15, %rdi
    leaq .Lfree_tcb_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EAGAIN, %rax
    jmp .Ltsc_done
.Ltsc_nomem:
    movq $-ERR_ENOMEM, %rax
.Ltsc_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Ltsc_einval_early:
    movq $-ERR_EINVAL, %rax
    ret

/* int64_t lang_rt_task_spawn_delayed(void (*entry)(void *), void *arg,
 *                                   int64_t delay_ns) */
.globl lang_rt_task_spawn_delayed
.type lang_rt_task_spawn_delayed, @function
lang_rt_task_spawn_delayed:
    jmp .Ltask_spawn_common
.size lang_rt_task_spawn_delayed, .-lang_rt_task_spawn_delayed

/* ---- Scheduler control / statistics --------------------------------- */

/* int64_t lang_rt_task_scheduler_init(int64_t worker_count) */
.globl lang_rt_task_scheduler_init
.type lang_rt_task_scheduler_init, @function
lang_rt_task_scheduler_init:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    testq %r12, %r12
    js .Ltsi_einval
    cmpq $TASK_MAX_WORKERS, %r12
    ja .Ltsi_einval
    testq %r12, %r12
    jnz .Ltsi_have
    movq $TASK_DEFAULT_WORKERS, %r12
.Ltsi_have:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    cmpl $0, lang_rt_sched_started(%rip)
    jne .Ltsi_busy
    cmpl $0, lang_rt_sched_stopping(%rip)
    jne .Ltsi_busy
    movq lang_rt_sched_configured(%rip), %r13
    movq %r12, lang_rt_sched_configured(%rip)
    call .Lsched_ensure_locked
    testq %rax, %rax
    jns .Ltsi_ok
    movq %r13, lang_rt_sched_configured(%rip)
    movq %rax, %rbx
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rax
    jmp .Ltsi_done
.Ltsi_ok:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    xorl %eax, %eax
    jmp .Ltsi_done
.Ltsi_busy:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movq $-ERR_EBUSY, %rax
    jmp .Ltsi_done
.Ltsi_einval:
    movq $-ERR_EINVAL, %rax
.Ltsi_done:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_task_scheduler_init, .-lang_rt_task_scheduler_init

/* int64_t lang_rt_task_scheduler_workers(void) */
.globl lang_rt_task_scheduler_workers
.type lang_rt_task_scheduler_workers, @function
lang_rt_task_scheduler_workers:
    pushq %rbx
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_sched_configured(%rip), %rax
    testq %rax, %rax
    jnz .Ltsw_have
    movq $TASK_DEFAULT_WORKERS, %rax
.Ltsw_have:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    popq %rbx
    ret
.size lang_rt_task_scheduler_workers, .-lang_rt_task_scheduler_workers

/* int64_t lang_rt_task_scheduler_stats(LangRtTaskStats *out, uint64_t size) */
.globl lang_rt_task_scheduler_stats
.type lang_rt_task_scheduler_stats, @function
lang_rt_task_scheduler_stats:
    testq %rdi, %rdi
    jz .Ltst_einval
    cmpq $TASK_STATS_BYTES, %rsi
    jb .Ltst_einval
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_sched_configured(%rip), %rax
    testq %rax, %rax
    jnz .Ltst_conf
    movq $TASK_DEFAULT_WORKERS, %rax
.Ltst_conf:
    movq %rax, 0(%r12)
    movq lang_rt_sched_live_workers(%rip), %rax
    movq %rax, 8(%r12)
    movq lang_rt_sched_queue_depth(%rip), %rax
    movq %rax, 16(%r12)
    movq lang_rt_sched_active(%rip), %rax
    movq %rax, 24(%r12)
    movq lang_rt_sched_delay_depth(%rip), %rax
    movq %rax, 32(%r12)
    movq lang_rt_sched_tasks_submitted(%rip), %rax
    movq %rax, 40(%r12)
    movq lang_rt_sched_tasks_completed(%rip), %rax
    movq %rax, 48(%r12)
    movq lang_rt_sched_timer_armed(%rip), %rax
    movq %rax, 80(%r12)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq lang_rt_sched_stack_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_sched_stack_cached(%rip), %rax
    movq %rax, 56(%r12)
    movq lang_rt_sched_stack_created(%rip), %rax
    movq %rax, 64(%r12)
    leaq lang_rt_sched_stack_lock(%rip), %rdi
    call .Lspin_unlock
    leaq lang_rt_sched_tcb_lock(%rip), %rdi
    call .Lspin_lock
    movq lang_rt_sched_tcb_cached(%rip), %rax
    movq %rax, 72(%r12)
    leaq lang_rt_sched_tcb_lock(%rip), %rdi
    call .Lspin_unlock
    movq $0, 88(%r12)
    xorl %eax, %eax
    popq %r13
    popq %r12
    popq %rbx
    ret
.Ltst_einval:
    movq $-ERR_EINVAL, %rax
    ret
.size lang_rt_task_scheduler_stats, .-lang_rt_task_scheduler_stats

/* int64_t lang_rt_task_scheduler_shutdown(int64_t timeout_ns) */
.globl lang_rt_task_scheduler_shutdown
.type lang_rt_task_scheduler_shutdown, @function
lang_rt_task_scheduler_shutdown:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    /* Refuse shutdown from a scheduler worker/task (would self-join). */
    call .Lensure_tls
    movq %gs:8, %rax
    testq %rax, %rax
    jz .Lsh_not_worker
    cmpl $0, TCB_IS_WORKER(%rax)
    je .Lsh_not_worker
    movq $-ERR_EDEADLK, %rax
    jmp .Lsh_done
.Lsh_not_worker:
    call .Ltimeout_deadline        /* rdi = timeout_ns */
    testq %rax, %rax
    js .Lsh_done
    movq %rax, %r13                /* absolute deadline */
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    cmpl $0, lang_rt_sched_stopping(%rip)
    jne .Lsh_busy
    cmpl $0, lang_rt_sched_started(%rip)
    je .Lsh_not_started
    movl $1, lang_rt_sched_stopping(%rip)
.Lsh_wait_loop:
    movq lang_rt_sched_queue_depth(%rip), %rax
    addq lang_rt_sched_delay_depth(%rip), %rax
    addq lang_rt_sched_active(%rip), %rax
    testq %rax, %rax
    jz .Lsh_idle
    movl lang_rt_sched_idle(%rip), %ebx
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq lang_rt_sched_idle(%rip), %rdi
    movl %ebx, %esi
    movq %r13, %rdx
    xorl %ecx, %ecx
    call .Lwait_deadline
    movq %rax, %rbx
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    testq %rbx, %rbx
    js .Lsh_wait_err
    jmp .Lsh_wait_loop
.Lsh_wait_err:
    movl $0, lang_rt_sched_stopping(%rip)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rax
    jmp .Lsh_done
.Lsh_idle:
    movl $1, lang_rt_sched_shutdown(%rip)
    incl lang_rt_sched_wake(%rip)
    incl lang_rt_sched_timer_wake(%rip)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq lang_rt_sched_wake(%rip), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    leaq lang_rt_sched_timer_wake(%rip), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    /* Reap and unmap the dedicated timer thread, then all workers. */
    movq lang_rt_sched_timer_tcb(%rip), %rdi
    testq %rdi, %rdi
    jz .Lsh_join_start
    call .Lworker_stop_join
    movq $0, lang_rt_sched_timer_tcb(%rip)
.Lsh_join_start:
    /* Reap and unmap all workers. */
    leaq lang_rt_sched_worker_tcbs(%rip), %r15
    xorl %r14d, %r14d
.Lsh_join_loop:
    cmpq $TASK_MAX_WORKERS, %r14
    jae .Lsh_joined
    movq (%r15,%r14,8), %rdi
    testq %rdi, %rdi
    jz .Lsh_join_next
    call .Lworker_stop_join
    movq $0, (%r15,%r14,8)
.Lsh_join_next:
    incq %r14
    jmp .Lsh_join_loop
.Lsh_joined:
    /* Mark scheduler stopped before draining so concurrent TCB releases
     * free directly instead of re-populating the pool. */
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    movl $0, lang_rt_sched_started(%rip)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    call .Ltask_stack_pool_drain
    call .Ltask_tcb_pool_drain
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    movq $0, lang_rt_sched_live_workers(%rip)
    movl $0, lang_rt_sched_sleepers(%rip)
    movl $0, lang_rt_sched_blocked_workers(%rip)
    movq $0, lang_rt_sched_queue_head(%rip)
    movq $0, lang_rt_sched_queue_tail(%rip)
    movq $0, lang_rt_sched_queue_depth(%rip)
    movq $0, lang_rt_sched_delay_head(%rip)
    movq $0, lang_rt_sched_delay_tail(%rip)
    movq $0, lang_rt_sched_delay_depth(%rip)
    movq $0, lang_rt_sched_active(%rip)
    movq $0, lang_rt_sched_rr_next(%rip)
    leaq lang_rt_sched_lq_head(%rip), %rdi
    xorl %eax, %eax
    movl $(3 * TASK_MAX_WORKERS), %ecx
    rep stosq
    movl $0, lang_rt_sched_shutdown(%rip)
    movl $0, lang_rt_sched_stopping(%rip)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    xorl %eax, %eax
    jmp .Lsh_done
.Lsh_not_started:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    xorl %eax, %eax
    jmp .Lsh_done
.Lsh_busy:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movq $-ERR_EBUSY, %rax
.Lsh_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_task_scheduler_shutdown, .-lang_rt_task_scheduler_shutdown

/* ---- Timer handles -------------------------------------------------- */

.Lfree_timer_obj:
    jmp lang_rt_free

/* int64_t lang_rt_timer_create(void (*callback)(void *), void *arg) */
.globl lang_rt_timer_create
.type lang_rt_timer_create, @function
lang_rt_timer_create:
    xorl %edx, %edx
    jmp lang_rt_timer_create_owned
.size lang_rt_timer_create, .-lang_rt_timer_create

/* int64_t lang_rt_timer_create_owned(callback, arg, destroy_arg) */
.globl lang_rt_timer_create_owned
.type lang_rt_timer_create_owned, @function
lang_rt_timer_create_owned:
    testq %rdi, %rdi
    jz .Ltco_einval
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    movl $TIMER_STRUCT_BYTES, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Ltco_nomem
    movq %rax, %rbx
    movq $1, OBJ_REF(%rbx)
    movl $TIMER_IDLE, TIMER_STATE(%rbx)
    movq $0, TIMER_NEXT(%rbx)
    movq $0, TIMER_DEADLINE(%rbx)
    movq %r12, TIMER_CB(%rbx)
    movq %r13, TIMER_ARG(%rbx)
    movq %r14, TIMER_DTOR(%rbx)
    leaq lang_rt_timer_handles(%rip), %rdi
    movq %rbx, %rsi
    call .Lhandle_insert
    cmpq $-1, %rax
    je .Ltco_full
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Ltco_full:
    movq %rbx, %rdi
    leaq .Lfree_timer_obj(%rip), %rsi
    call .Lobj_release
    movq $-ERR_EAGAIN, %rax
    jmp .Ltco_ret
.Ltco_nomem:
    movq $-ERR_ENOMEM, %rax
.Ltco_ret:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Ltco_einval:
    movq $-ERR_EINVAL, %rax
    ret
.size lang_rt_timer_create_owned, .-lang_rt_timer_create_owned

/* int64_t lang_rt_timer_arm(int64_t timer, int64_t delay_ns) */
.globl lang_rt_timer_arm
.type lang_rt_timer_arm, @function
lang_rt_timer_arm:
    testq %rsi, %rsi
    js .Lta_einval
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movq %rsi, %r13
    leaq lang_rt_timer_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Lta_invalid
    movq %rax, %rbx
    call .Lmonotonic_ns
    testq %rax, %rax
    js .Lta_err
    addq %r13, %rax
    jno .Lta_deadline
    movabsq $WAIT_DEADLINE_INFINITE, %rax
.Lta_deadline:
    movq %rax, %r14
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    call .Lsched_ensure_locked
    testq %rax, %rax
    js .Lta_sched_fail
    movl TIMER_STATE(%rbx), %eax
    cmpl $TIMER_DESTROYED, %eax
    je .Lta_bad_state
    cmpl $TIMER_RUNNING, %eax
    je .Lta_busy_state
    cmpl $TIMER_ARMED, %eax
    je .Lta_rearm
    /* Idle -> armed. */
    movq %r14, TIMER_DEADLINE(%rbx)
    movl $TIMER_ARMED, TIMER_STATE(%rbx)
    movq lang_rt_sched_timer_head(%rip), %rax
    movq %rax, TIMER_NEXT(%rbx)
    movq %rbx, lang_rt_sched_timer_head(%rip)
    incq lang_rt_sched_timer_armed(%rip)
    jmp .Lta_armed_ok
.Lta_rearm:
    movq %rbx, %rdi
    call .Ltimers_unlink_locked
    movq %r14, TIMER_DEADLINE(%rbx)
    movq lang_rt_sched_timer_head(%rip), %rax
    movq %rax, TIMER_NEXT(%rbx)
    movq %rbx, lang_rt_sched_timer_head(%rip)
.Lta_armed_ok:
    incl lang_rt_sched_timer_wake(%rip)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq lang_rt_sched_timer_wake(%rip), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
.Lta_no_wake:
    movq %rbx, %rdi
    leaq .Lfree_timer_obj(%rip), %rsi
    call .Lobj_release
    xorl %eax, %eax
    jmp .Lta_done
.Lta_bad_state:
    movq $-ERR_EINVAL, %r15
    jmp .Lta_unlock_release
.Lta_busy_state:
    movq $-ERR_EBUSY, %r15
.Lta_unlock_release:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movq %r15, %rax
    jmp .Lta_err
.Lta_sched_fail:
    movq %rax, %r15
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movq %r15, %rax
    jmp .Lta_err
.Lta_invalid:
    movq $-ERR_EINVAL, %rax
    jmp .Lta_done
.Lta_err:
    movq %rax, %r14
    movq %rbx, %rdi
    leaq .Lfree_timer_obj(%rip), %rsi
    call .Lobj_release
    movq %r14, %rax
.Lta_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lta_einval:
    movq $-ERR_EINVAL, %rax
    ret
.size lang_rt_timer_arm, .-lang_rt_timer_arm

/* int64_t lang_rt_timer_cancel(int64_t timer) */
.globl lang_rt_timer_cancel
.type lang_rt_timer_cancel, @function
lang_rt_timer_cancel:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    leaq lang_rt_timer_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Ltcn_invalid
    movq %rax, %rbx
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    movl TIMER_STATE(%rbx), %eax
    cmpl $TIMER_DESTROYED, %eax
    je .Ltcn_bad
    cmpl $TIMER_RUNNING, %eax
    je .Ltcn_busy
    cmpl $TIMER_ARMED, %eax
    jne .Ltcn_ok
    movq %rbx, %rdi
    call .Ltimers_unlink_locked
    movl $TIMER_IDLE, TIMER_STATE(%rbx)
    decq lang_rt_sched_timer_armed(%rip)
.Ltcn_ok:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq TIMER_STATE(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    xorl %r13d, %r13d
    jmp .Ltcn_release
.Ltcn_bad:
    movq $-ERR_EINVAL, %r13
    jmp .Ltcn_unlock
.Ltcn_busy:
    movq $-ERR_EBUSY, %r13
.Ltcn_unlock:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
.Ltcn_release:
    movq %rbx, %rdi
    leaq .Lfree_timer_obj(%rip), %rsi
    call .Lobj_release
    movq %r13, %rax
    jmp .Ltcn_done
.Ltcn_invalid:
    movq $-ERR_EINVAL, %rax
.Ltcn_done:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_timer_cancel, .-lang_rt_timer_cancel

/* int64_t lang_rt_timer_destroy(int64_t timer) */
.globl lang_rt_timer_destroy
.type lang_rt_timer_destroy, @function
lang_rt_timer_destroy:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    leaq lang_rt_timer_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Ltd_invalid
    movq %rax, %rbx
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    movl TIMER_STATE(%rbx), %eax
    cmpl $TIMER_DESTROYED, %eax
    je .Ltd_bad
    cmpl $TIMER_ARMED, %eax
    je .Ltd_busy
    cmpl $TIMER_RUNNING, %eax
    je .Ltd_busy
    movl $TIMER_DESTROYED, TIMER_STATE(%rbx)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq TIMER_STATE(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    movq %r12, %rdi
    leaq lang_rt_timer_handles(%rip), %rsi
    movq %rbx, %rdx
    call .Lhandle_unlink
    testq %rax, %rax
    jnz .Ltd_unlink_fail
    movq %rbx, %rdi
    leaq .Lfree_timer_obj(%rip), %rsi
    call .Lobj_release         /* table reference */
    movq TIMER_DTOR(%rbx), %rax
    testq %rax, %rax
    jz .Ltd_dtor_done
    movq TIMER_ARG(%rbx), %rdi
    call *%rax
.Ltd_dtor_done:
    xorl %r13d, %r13d
    jmp .Ltd_release_op
.Ltd_bad:
    movq $-ERR_EINVAL, %r13
    jmp .Ltd_unlock_err
.Ltd_busy:
    movq $-ERR_EBUSY, %r13
.Ltd_unlock_err:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    jmp .Ltd_release_op
.Ltd_unlink_fail:
    movq $-ERR_EINVAL, %r13
.Ltd_release_op:
    movq %rbx, %rdi
    leaq .Lfree_timer_obj(%rip), %rsi
    call .Lobj_release         /* operation reference */
    movq %r13, %rax
    jmp .Ltd_done
.Ltd_invalid:
    movq $-ERR_EINVAL, %rax
.Ltd_done:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_timer_destroy, .-lang_rt_timer_destroy

/* Shared wait/close helper.
 * rdi=handle, rsi=timeout_ns (<0 infinite), edx=mode (0 join, 1 close).
 * Join waits until the timer is idle (not armed/running); close also
 * destroys an idle timer, unlinks its handle, and invokes its owned-arg
 * destructor.  Returns 0, -EINVAL for stale/destroyed handles, -ETIMEDOUT
 * for timed joins, or another negative errno. */
.Ltimer_wait_common:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $16, %rsp
    movq %rdi, %r12           /* handle */
    movq %rsi, %r13           /* raw timeout */
    movl %edx, %r14d          /* mode */
    leaq lang_rt_timer_handles(%rip), %rsi
    call .Lhandle_acquire
    testq %rax, %rax
    jz .Ltw_invalid
    movq %rax, %rbx
    movq %r13, %rdi
    call .Ltimeout_deadline
    testq %rax, %rax
    js .Ltw_badtime
    movq %rax, %r13           /* absolute deadline */
.Ltw_loop:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_lock
    movl TIMER_STATE(%rbx), %eax
    cmpl $TIMER_DESTROYED, %eax
    je .Ltw_destroyed
    cmpl $TIMER_IDLE, %eax
    je .Ltw_idle
    movl %eax, %r15d          /* expected state for futex wait */
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq TIMER_STATE(%rbx), %rdi
    movl %r15d, %esi
    movq %r13, %rdx
    xorl %ecx, %ecx
    testl %r14d, %r14d
    jnz .Ltw_wait_ready
    movl $1, %ecx             /* public joins are cancellation points */
.Ltw_wait_ready:
    call .Lwait_deadline
    testq %rax, %rax
    js .Ltw_wait_error
    jmp .Ltw_loop
.Ltw_wait_error:
    movq %rax, 0(%rsp)
    jmp .Ltw_release_error
.Ltw_destroyed:
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, 0(%rsp)
    jmp .Ltw_release_error
.Ltw_idle:
    testl %r14d, %r14d
    jnz .Ltw_close
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    xorl %eax, %eax
    jmp .Ltw_release_ok
.Ltw_close:
    movl $TIMER_DESTROYED, TIMER_STATE(%rbx)
    leaq lang_rt_sched_lock(%rip), %rdi
    call .Lspin_unlock
    leaq TIMER_STATE(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    movq %r12, %rdi
    leaq lang_rt_timer_handles(%rip), %rsi
    movq %rbx, %rdx
    call .Lhandle_unlink
    testq %rax, %rax
    jnz .Ltw_unlink_fail
    movq %rbx, %rdi
    leaq .Lfree_timer_obj(%rip), %rsi
    call .Lobj_release         /* table reference */
    movq TIMER_DTOR(%rbx), %rax
    testq %rax, %rax
    jz .Ltw_close_done
    movq TIMER_ARG(%rbx), %rdi
    call *%rax
.Ltw_close_done:
    xorl %eax, %eax
    jmp .Ltw_release_ok
.Ltw_unlink_fail:
    movq $-ERR_EINVAL, 0(%rsp)
    jmp .Ltw_release_error
.Ltw_badtime:
    movq %rax, 0(%rsp)
    jmp .Ltw_release_error
.Ltw_release_ok:
    movq %rbx, %rdi
    leaq .Lfree_timer_obj(%rip), %rsi
    call .Lobj_release         /* operation reference */
    xorl %eax, %eax
    jmp .Ltw_done
.Ltw_release_error:
    movq %rbx, %rdi
    leaq .Lfree_timer_obj(%rip), %rsi
    call .Lobj_release         /* operation reference */
    movq 0(%rsp), %rax
    jmp .Ltw_done
.Ltw_invalid:
    movq $-ERR_EINVAL, %rax
.Ltw_done:
    addq $16, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_timer_join(int64_t timer) */
.globl lang_rt_timer_join
.type lang_rt_timer_join, @function
lang_rt_timer_join:
    movq $-1, %rsi
    xorl %edx, %edx
    jmp .Ltimer_wait_common
.size lang_rt_timer_join, .-lang_rt_timer_join

/* int64_t lang_rt_timer_join_timeout(int64_t timer, int64_t timeout_ns) */
.globl lang_rt_timer_join_timeout
.type lang_rt_timer_join_timeout, @function
lang_rt_timer_join_timeout:
    xorl %edx, %edx
    jmp .Ltimer_wait_common
.size lang_rt_timer_join_timeout, .-lang_rt_timer_join_timeout

/* int64_t lang_rt_timer_close(int64_t timer) */
.globl lang_rt_timer_close
.type lang_rt_timer_close, @function
lang_rt_timer_close:
    movq $-1, %rsi
    movl $1, %edx
    jmp .Ltimer_wait_common
.size lang_rt_timer_close, .-lang_rt_timer_close

/* Non-executable stack note for GNU ld. */
.section .note.GNU-stack,"",@progbits




/* --- Generated raw-backtrace helper (src/runtime/backtrace_impl.c) --- */
	.text
	.local	__lang_bt_raw_impl
	.type	__lang_bt_raw_impl,@function
__lang_bt_raw_impl:                     # @__lang_bt_raw_impl
# %bb.0:
	pushq	%rbp
	pushq	%r15
	pushq	%r14
	pushq	%r13
	pushq	%r12
	pushq	%rbx
	subq	$936, %rsp                      # imm = 0x3A8
	movq	%rcx, %rbx
	movq	%rdx, 8(%rsp)                   # 8-byte Spill
	movq	%rsi, %rbp
	movq	%rdi, 16(%rsp)                  # 8-byte Spill
	testq	%r8, %r8
	je	.LbtBB0_52
# %bb.1:
	cmpl	$827605580, (%r8)               # imm = 0x3154424C
	jne	.LbtBB0_52
# %bb.2:
	movl	4(%r8), %eax
	cmpw	$1, %ax
	jne	.LbtBB0_52
# %bb.3:
	testl	$131072, %eax                   # imm = 0x20000
	jne	.LbtBB0_68
# %bb.4:
	xorps	%xmm0, %xmm0
	movaps	%xmm0, 112(%rsp)
	movaps	%xmm0, 96(%rsp)
	movaps	%xmm0, 80(%rsp)
	movaps	%xmm0, 160(%rsp)
	movaps	%xmm0, 144(%rsp)
	movaps	%xmm0, 192(%rsp)
	movaps	%xmm0, 176(%rsp)
	movaps	%xmm0, 224(%rsp)
	movaps	%xmm0, 208(%rsp)
	movaps	%xmm0, 256(%rsp)
	movaps	%xmm0, 240(%rsp)
	movaps	%xmm0, 288(%rsp)
	movaps	%xmm0, 272(%rsp)
	movaps	%xmm0, 320(%rsp)
	movaps	%xmm0, 304(%rsp)
	movq	8(%rsp), %rax                   # 8-byte Reload
	movq	%rax, 136(%rsp)
	movq	%rbx, 128(%rsp)
	addq	$67108864, %rax                 # imm = 0x4000000
	movq	$-1, %r15
	cmovaeq	%rax, %r15
	movl	16(%r8), %esi
	movl	20(%r8), %r14d
	movq	24(%r8), %rdi
	leaq	(%r14,%rsi), %rax
	cmpq	%rdi, %rax
	ja	.LbtBB0_67
# %bb.5:
	addq	%r8, %rsi
	movq	$0, 56(%rsp)                    # 8-byte Folded Spill
	movq	8(%rsp), %rax                   # 8-byte Reload
	movq	%rax, 64(%rsp)                  # 8-byte Spill
.LbtBB0_6:                                # =>This Loop Header: Depth=1
                                        #     Child Loop BB0_9 Depth 2
                                        #     Child Loop BB0_13 Depth 2
                                        #     Child Loop BB0_27 Depth 2
	movl	8(%r8), %eax
	testq	%rax, %rax
	je	.LbtBB0_67
# %bb.7:                                #   in Loop: Header=BB0_6 Depth=1
	movq	24(%r8), %rcx
	shlq	$4, %rax
	leaq	(%rax,%rax,2), %rax
	xorl	%r12d, %r12d
	jmp	.LbtBB0_9
	.p2align	4
.LbtBB0_8:                                #   in Loop: Header=BB0_9 Depth=2
	addq	$48, %r12
	cmpq	%r12, %rax
	je	.LbtBB0_67
.LbtBB0_9:                                #   Parent Loop BB0_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	leaq	80(%r12), %rdx
	cmpq	%rcx, %rdx
	ja	.LbtBB0_67
# %bb.10:                               #   in Loop: Header=BB0_9 Depth=2
	movq	32(%r8,%r12), %r13
	movq	%rbp, %rdx
	subq	%r13, %rdx
	jb	.LbtBB0_8
# %bb.11:                               #   in Loop: Header=BB0_9 Depth=2
	cmpq	40(%r8,%r12), %rdx
	jae	.LbtBB0_8
# %bb.12:                               #   in Loop: Header=BB0_6 Depth=1
	movq	%rdi, 48(%rsp)                  # 8-byte Spill
	movq	%rsi, 24(%rsp)                  # 8-byte Spill
	movq	$-1, %rdx
	xorl	%esi, %esi
	xorl	%edi, %edi
	jmp	.LbtBB0_13
.LbtBB0_22:                               #   in Loop: Header=BB0_13 Depth=2
	addq	$48, %rsi
	cmpq	%rsi, %rax
	je	.LbtBB0_23
.LbtBB0_13:                               #   Parent Loop BB0_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	leaq	80(%rsi), %r9
	cmpq	%rcx, %r9
	ja	.LbtBB0_23
# %bb.14:                               #   in Loop: Header=BB0_13 Depth=2
	movq	32(%r8,%rsi), %r9
	movq	40(%r8,%rsi), %r10
	testq	%r10, %r10
	je	.LbtBB0_19
# %bb.15:                               #   in Loop: Header=BB0_13 Depth=2
	movq	%rbp, %r11
	subq	%r9, %r11
	jb	.LbtBB0_22
# %bb.16:                               #   in Loop: Header=BB0_13 Depth=2
	cmpq	%r10, %r11
	jae	.LbtBB0_22
	jmp	.LbtBB0_17
.LbtBB0_19:                               #   in Loop: Header=BB0_13 Depth=2
	leaq	-1(%r9), %r10
	cmpq	%rbp, %r10
	jae	.LbtBB0_22
# %bb.20:                               #   in Loop: Header=BB0_13 Depth=2
	cmpq	$-1, %rdx
	sete	%r10b
	cmpq	%rdi, %r9
	seta	%r11b
	orb	%r10b, %r11b
	je	.LbtBB0_22
# %bb.21:                               #   in Loop: Header=BB0_13 Depth=2
	leaq	32(%rsi), %rdx
	movq	%r9, %rdi
	jmp	.LbtBB0_22
.LbtBB0_23:                               #   in Loop: Header=BB0_6 Depth=1
	cmpq	$-1, %rdx
	jne	.LbtBB0_18
# %bb.24:                               #   in Loop: Header=BB0_6 Depth=1
	xorl	%ecx, %ecx
	jmp	.LbtBB0_25
.LbtBB0_17:                               #   in Loop: Header=BB0_6 Depth=1
	addq	$32, %rsi
	movq	%rsi, %rdx
.LbtBB0_18:                               #   in Loop: Header=BB0_6 Depth=1
	movq	16(%rsp), %rdi                  # 8-byte Reload
	movq	%r8, %rsi
	movq	%r14, %r13
	movq	%r8, %r14
	callq	bt_print_entry
	movq	%r14, %r8
	movq	%r13, %r14
	movq	32(%r8,%r12), %r13
	cmpq	$0, 40(%r8,%r12)
	sete	%cl
.LbtBB0_25:                               #   in Loop: Header=BB0_6 Depth=1
	movq	24(%rsp), %rsi                  # 8-byte Reload
	movl	64(%r8,%r12), %edx
	movl	68(%r8,%r12), %r12d
	leaq	(%r12,%rdx), %rax
	cmpq	48(%rsp), %rax                  # 8-byte Folded Reload
	ja	.LbtBB0_67
# %bb.26:                               #   in Loop: Header=BB0_6 Depth=1
	movq	%rdx, 72(%rsp)                  # 8-byte Spill
	movl	%ecx, 36(%rsp)                  # 4-byte Spill
	movq	%r14, 40(%rsp)                  # 8-byte Spill
	movq	%r8, %r14
	movl	$31, 344(%rsp)
	movq	$0, 352(%rsp)
	movl	$19, %eax
	.p2align	4
.LbtBB0_27:                               #   Parent Loop BB0_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movb	$0, 341(%rsp,%rax)
	movq	$0, 272(%rsp,%rax,8)
	movb	$0, 342(%rsp,%rax)
	movq	$0, 280(%rsp,%rax,8)
	movb	$0, 343(%rsp,%rax)
	movq	$0, 288(%rsp,%rax,8)
	movb	$0, 344(%rsp,%rax)
	movq	$0, 296(%rsp,%rax,8)
	addq	$4, %rax
	cmpq	$83, %rax
	jne	.LbtBB0_27
# %bb.28:                               #   in Loop: Header=BB0_6 Depth=1
	leaq	344(%rsp), %rdi
	movq	40(%rsp), %rdx                  # 8-byte Reload
	xorl	%ecx, %ecx
	xorl	%r8d, %r8d
	callq	__lang_btimpl_cfi_run
	testl	%eax, %eax
	je	.LbtBB0_67
# %bb.29:                               #   in Loop: Header=BB0_6 Depth=1
	movq	72(%rsp), %rsi                  # 8-byte Reload
	addq	%r14, %rsi
	subq	%r13, %rbp
	leaq	344(%rsp), %rdi
	movq	%r12, %rdx
	movq	%rbp, %rcx
	movl	$1, %r8d
	callq	__lang_btimpl_cfi_run
	movq	48(%rsp), %rdi                  # 8-byte Reload
	testl	%eax, %eax
	je	.LbtBB0_67
# %bb.30:                               #   in Loop: Header=BB0_6 Depth=1
	movl	344(%rsp), %eax
	cmpq	$31, %rax
	ja	.LbtBB0_67
# %bb.31:                               #   in Loop: Header=BB0_6 Depth=1
	movq	%r14, %r8
	movq	80(%rsp,%rax,8), %rcx
	movq	352(%rsp), %rax
	testq	%rax, %rax
	js	.LbtBB0_33
# %bb.32:                               #   in Loop: Header=BB0_6 Depth=1
	movq	%rcx, %rdx
	addq	%rax, %rdx
	jae	.LbtBB0_34
	jmp	.LbtBB0_67
.LbtBB0_33:                               #   in Loop: Header=BB0_6 Depth=1
	movq	%rax, %rdx
	negq	%rdx
	cmpq	%rdx, %rcx
	jb	.LbtBB0_67
.LbtBB0_34:                               #   in Loop: Header=BB0_6 Depth=1
	addq	%rcx, %rax
	testb	$7, %al
	jne	.LbtBB0_67
# %bb.35:                               #   in Loop: Header=BB0_6 Depth=1
	movq	%rax, %rcx
	subq	64(%rsp), %rcx                  # 8-byte Folded Reload
	jbe	.LbtBB0_67
# %bb.36:                               #   in Loop: Header=BB0_6 Depth=1
	cmpq	$1048576, %rcx                  # imm = 0x100000
	ja	.LbtBB0_67
# %bb.37:                               #   in Loop: Header=BB0_6 Depth=1
	cmpq	8(%rsp), %rax                   # 8-byte Folded Reload
	jb	.LbtBB0_67
# %bb.38:                               #   in Loop: Header=BB0_6 Depth=1
	cmpq	%r15, %rax
	jae	.LbtBB0_67
# %bb.39:                               #   in Loop: Header=BB0_6 Depth=1
	cmpb	$1, 376(%rsp)
	jne	.LbtBB0_67
# %bb.40:                               #   in Loop: Header=BB0_6 Depth=1
	movq	552(%rsp), %rdx
	cmpq	$536870911, %rdx                # imm = 0x1FFFFFFF
	ja	.LbtBB0_67
# %bb.41:                               #   in Loop: Header=BB0_6 Depth=1
	shlq	$3, %rdx
	movq	%rax, %rcx
	subq	%rdx, %rcx
	jb	.LbtBB0_67
# %bb.42:                               #   in Loop: Header=BB0_6 Depth=1
	cmpq	8(%rsp), %rcx                   # 8-byte Folded Reload
	jb	.LbtBB0_67
# %bb.43:                               #   in Loop: Header=BB0_6 Depth=1
	leaq	-8(%r15), %rdx
	cmpq	%rdx, %rcx
	ja	.LbtBB0_67
# %bb.44:                               #   in Loop: Header=BB0_6 Depth=1
	movq	(%rcx), %rbp
	testq	%rbp, %rbp
	je	.LbtBB0_67
# %bb.45:                               #   in Loop: Header=BB0_6 Depth=1
	cmpb	$1, 366(%rsp)
	jne	.LbtBB0_51
# %bb.46:                               #   in Loop: Header=BB0_6 Depth=1
	movq	472(%rsp), %rdx
	cmpq	$536870911, %rdx                # imm = 0x1FFFFFFF
	ja	.LbtBB0_67
# %bb.47:                               #   in Loop: Header=BB0_6 Depth=1
	shlq	$3, %rdx
	movq	%rax, %rcx
	subq	%rdx, %rcx
	jb	.LbtBB0_67
# %bb.48:                               #   in Loop: Header=BB0_6 Depth=1
	cmpq	8(%rsp), %rcx                   # 8-byte Folded Reload
	jb	.LbtBB0_67
# %bb.49:                               #   in Loop: Header=BB0_6 Depth=1
	leaq	-8(%r15), %rdx
	cmpq	%rdx, %rcx
	ja	.LbtBB0_67
# %bb.50:                               #   in Loop: Header=BB0_6 Depth=1
	movq	(%rcx), %rbx
.LbtBB0_51:                               #   in Loop: Header=BB0_6 Depth=1
	movq	%rax, 136(%rsp)
	movq	%rbx, 128(%rsp)
	movq	56(%rsp), %rcx                  # 8-byte Reload
	incl	%ecx
	movq	%rcx, 56(%rsp)                  # 8-byte Spill
	cmpl	$64, %ecx
	sete	%cl
	movl	36(%rsp), %edx                  # 4-byte Reload
	orb	%cl, %dl
	movq	%rax, 64(%rsp)                  # 8-byte Spill
	movq	24(%rsp), %rsi                  # 8-byte Reload
	movq	40(%rsp), %r14                  # 8-byte Reload
	je	.LbtBB0_6
	jmp	.LbtBB0_67
.LbtBB0_52:
	movq	8(%rsp), %rax                   # 8-byte Reload
	addq	$67108864, %rax                 # imm = 0x4000000
	movq	$-1, %r12
	cmovaeq	%rax, %r12
	testq	%rbp, %rbp
	je	.LbtBB0_67
# %bb.53:
	movq	16(%rsp), %rdi                  # 8-byte Reload
	movq	%rbp, %rsi
	callq	__lang_btimpl_print_raw
	testq	%rbx, %rbx
	sete	%al
	testb	$7, %bl
	setne	%cl
	orb	%al, %cl
	jne	.LbtBB0_67
# %bb.54:
	leaq	-8(%r12), %r13
	xorl	%ebp, %ebp
	movl	$63, %r14d
	.p2align	4
.LbtBB0_55:                               # =>This Inner Loop Header: Depth=1
	cmpq	%r13, %rbx
	ja	.LbtBB0_67
# %bb.56:                               #   in Loop: Header=BB0_55 Depth=1
	cmpq	8(%rsp), %rbx                   # 8-byte Folded Reload
	jb	.LbtBB0_67
# %bb.57:                               #   in Loop: Header=BB0_55 Depth=1
	cmpq	%r12, %rbx
	jae	.LbtBB0_67
# %bb.58:                               #   in Loop: Header=BB0_55 Depth=1
	leaq	8(%rbx), %rax
	cmpq	%r13, %rax
	ja	.LbtBB0_67
# %bb.59:                               #   in Loop: Header=BB0_55 Depth=1
	cmpq	%r12, %rax
	jae	.LbtBB0_67
# %bb.60:                               #   in Loop: Header=BB0_55 Depth=1
	movq	(%rax), %rsi
	testq	%rsi, %rsi
	je	.LbtBB0_67
# %bb.61:                               #   in Loop: Header=BB0_55 Depth=1
	movq	(%rbx), %r15
	testq	%r15, %r15
	je	.LbtBB0_64
# %bb.62:                               #   in Loop: Header=BB0_55 Depth=1
	movq	%r15, %rax
	subq	%rbx, %rax
	jbe	.LbtBB0_67
# %bb.63:                               #   in Loop: Header=BB0_55 Depth=1
	cmpq	$1048576, %rax                  # imm = 0x100000
	ja	.LbtBB0_67
.LbtBB0_64:                               #   in Loop: Header=BB0_55 Depth=1
	testl	%r14d, %r14d
	je	.LbtBB0_67
# %bb.65:                               #   in Loop: Header=BB0_55 Depth=1
	incl	%ebp
	movq	16(%rsp), %rdi                  # 8-byte Reload
	callq	__lang_btimpl_print_raw
	testq	%r15, %r15
	je	.LbtBB0_67
# %bb.66:                               #   in Loop: Header=BB0_55 Depth=1
	movl	%r15d, %eax
	andl	$7, %eax
	decl	%r14d
	movq	%r15, %rbx
	testq	%rax, %rax
	je	.LbtBB0_55
.LbtBB0_67:
	addq	$936, %rsp                      # imm = 0x3A8
	popq	%rbx
	popq	%r12
	popq	%r13
	popq	%r14
	popq	%r15
	popq	%rbp
	retq
.LbtBB0_68:
	movq	16(%rsp), %rdi                  # 8-byte Reload
	movq	%rbp, %rsi
	movq	8(%rsp), %rdx                   # 8-byte Reload
	movq	%rbx, %rcx
	addq	$936, %rsp                      # imm = 0x3A8
	popq	%rbx
	popq	%r12
	popq	%r13
	popq	%r14
	popq	%r15
	popq	%rbp
	jmp	__lang_btimpl_fp_walk                      # TAILCALL
.Lfunc_end0:
	.size	__lang_bt_raw_impl, .Lfunc_end0-__lang_bt_raw_impl
                                        # -- End function
	.type	__lang_btimpl_fp_walk,@function
__lang_btimpl_fp_walk:                             # @__lang_btimpl_fp_walk
# %bb.0:
	pushq	%rbp
	pushq	%r15
	pushq	%r14
	pushq	%r13
	pushq	%r12
	pushq	%rbx
	pushq	%rax
	movq	%rdx, %rax
	addq	$67108864, %rax                 # imm = 0x4000000
	movq	$-1, %r13
	cmovaeq	%rax, %r13
	testq	%rsi, %rsi
	je	.LbtBB1_32
# %bb.1:
	movq	%r8, %rbx
	movq	%rcx, %r12
	movq	%rdx, %r14
	movq	%rdi, %r15
	xorl	%ebp, %ebp
	jmp	.LbtBB1_2
	.p2align	4
.LbtBB1_31:                               #   in Loop: Header=BB1_2 Depth=1
	incl	%ebp
	movq	%rax, %r12
	cmpl	$64, %ebp
	je	.LbtBB1_32
.LbtBB1_2:                                # =>This Loop Header: Depth=1
                                        #     Child Loop BB1_7 Depth 2
	testq	%rbx, %rbx
	je	.LbtBB1_18
# %bb.3:                                #   in Loop: Header=BB1_2 Depth=1
	cmpl	$827605580, (%rbx)              # imm = 0x3154424C
	jne	.LbtBB1_18
# %bb.4:                                #   in Loop: Header=BB1_2 Depth=1
	cmpw	$1, 4(%rbx)
	jne	.LbtBB1_18
# %bb.5:                                #   in Loop: Header=BB1_2 Depth=1
	movl	8(%rbx), %eax
	testq	%rax, %rax
	je	.LbtBB1_18
# %bb.6:                                #   in Loop: Header=BB1_2 Depth=1
	movq	24(%rbx), %rcx
	shlq	$4, %rax
	leaq	(%rax,%rax,2), %rdi
	movq	$-1, %rdx
	xorl	%eax, %eax
	xorl	%r8d, %r8d
	jmp	.LbtBB1_7
	.p2align	4
.LbtBB1_15:                               #   in Loop: Header=BB1_7 Depth=2
	addq	$48, %rax
	cmpq	%rax, %rdi
	je	.LbtBB1_16
.LbtBB1_7:                                #   Parent Loop BB1_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	leaq	80(%rax), %r9
	cmpq	%rcx, %r9
	ja	.LbtBB1_16
# %bb.8:                                #   in Loop: Header=BB1_7 Depth=2
	movq	32(%rbx,%rax), %r9
	movq	40(%rbx,%rax), %r10
	testq	%r10, %r10
	je	.LbtBB1_12
# %bb.9:                                #   in Loop: Header=BB1_7 Depth=2
	movq	%rsi, %r11
	subq	%r9, %r11
	jb	.LbtBB1_15
# %bb.10:                               #   in Loop: Header=BB1_7 Depth=2
	cmpq	%r10, %r11
	jae	.LbtBB1_15
	jmp	.LbtBB1_11
	.p2align	4
.LbtBB1_12:                               #   in Loop: Header=BB1_7 Depth=2
	leaq	-1(%r9), %r10
	cmpq	%rsi, %r10
	jae	.LbtBB1_15
# %bb.13:                               #   in Loop: Header=BB1_7 Depth=2
	cmpq	$-1, %rdx
	sete	%r10b
	cmpq	%r8, %r9
	seta	%r11b
	orb	%r10b, %r11b
	je	.LbtBB1_15
# %bb.14:                               #   in Loop: Header=BB1_7 Depth=2
	leaq	32(%rax), %rdx
	movq	%r9, %r8
	jmp	.LbtBB1_15
.LbtBB1_16:                               #   in Loop: Header=BB1_2 Depth=1
	cmpq	$-1, %rdx
	jne	.LbtBB1_17
	.p2align	4
.LbtBB1_18:                               #   in Loop: Header=BB1_2 Depth=1
	movq	%r15, %rdi
	callq	__lang_btimpl_print_raw
.LbtBB1_19:                               #   in Loop: Header=BB1_2 Depth=1
	testq	%r12, %r12
	leaq	-8(%r13), %rcx
	je	.LbtBB1_32
# %bb.20:                               #   in Loop: Header=BB1_2 Depth=1
	movl	%r12d, %eax
	andl	$7, %eax
	jne	.LbtBB1_32
# %bb.21:                               #   in Loop: Header=BB1_2 Depth=1
	cmpq	%r14, %r12
	jb	.LbtBB1_32
# %bb.22:                               #   in Loop: Header=BB1_2 Depth=1
	cmpq	%r13, %r12
	jae	.LbtBB1_32
# %bb.23:                               #   in Loop: Header=BB1_2 Depth=1
	cmpq	%rcx, %r12
	ja	.LbtBB1_32
# %bb.24:                               #   in Loop: Header=BB1_2 Depth=1
	leaq	8(%r12), %rax
	cmpq	%r14, %rax
	jb	.LbtBB1_32
# %bb.25:                               #   in Loop: Header=BB1_2 Depth=1
	cmpq	%r13, %rax
	jae	.LbtBB1_32
# %bb.26:                               #   in Loop: Header=BB1_2 Depth=1
	cmpq	%rcx, %rax
	ja	.LbtBB1_32
# %bb.27:                               #   in Loop: Header=BB1_2 Depth=1
	movq	(%rax), %rsi
	testq	%rsi, %rsi
	je	.LbtBB1_32
# %bb.28:                               #   in Loop: Header=BB1_2 Depth=1
	movq	(%r12), %rax
	testq	%rax, %rax
	je	.LbtBB1_31
# %bb.29:                               #   in Loop: Header=BB1_2 Depth=1
	movq	%rax, %rcx
	subq	%r12, %rcx
	jbe	.LbtBB1_32
# %bb.30:                               #   in Loop: Header=BB1_2 Depth=1
	cmpq	$1048576, %rcx                  # imm = 0x100000
	jbe	.LbtBB1_31
	jmp	.LbtBB1_32
.LbtBB1_11:                               #   in Loop: Header=BB1_2 Depth=1
	addq	$32, %rax
	movq	%rax, %rdx
.LbtBB1_17:                               #   in Loop: Header=BB1_2 Depth=1
	movq	%r15, %rdi
	movq	%rbx, %rsi
	callq	bt_print_entry
	jmp	.LbtBB1_19
.LbtBB1_32:
	addq	$8, %rsp
	popq	%rbx
	popq	%r12
	popq	%r13
	popq	%r14
	popq	%r15
	popq	%rbp
	retq
.Lfunc_end1:
	.size	__lang_btimpl_fp_walk, .Lfunc_end1-__lang_btimpl_fp_walk
                                        # -- End function
	.type	__lang_btimpl_print_raw,@function
__lang_btimpl_print_raw:                           # @__lang_btimpl_print_raw
# %bb.0:
	movq	%rsi, %r8
	leaq	.L.str.6(%rip), %rsi
	movl	$7, %edx
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
	movl	%r8d, %ecx
	andl	$15, %ecx
	leaq	__lang_btimpl_hex64.hex(%rip), %rax
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -9(%rsp)
	movl	%r8d, %ecx
	shrl	$4, %ecx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -10(%rsp)
	movl	%r8d, %ecx
	shrl	$8, %ecx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -11(%rsp)
	movl	%r8d, %ecx
	shrl	$12, %ecx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -12(%rsp)
	movl	%r8d, %ecx
	shrl	$16, %ecx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -13(%rsp)
	movl	%r8d, %ecx
	shrl	$20, %ecx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -14(%rsp)
	movl	%r8d, %ecx
	shrl	$24, %ecx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -15(%rsp)
	movl	%r8d, %ecx
	shrl	$28, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -16(%rsp)
	movq	%r8, %rcx
	shrq	$32, %rcx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -17(%rsp)
	movq	%r8, %rcx
	shrq	$36, %rcx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -18(%rsp)
	movq	%r8, %rcx
	shrq	$40, %rcx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -19(%rsp)
	movq	%r8, %rcx
	shrq	$44, %rcx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -20(%rsp)
	movq	%r8, %rcx
	shrq	$48, %rcx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -21(%rsp)
	movq	%r8, %rcx
	shrq	$52, %rcx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -22(%rsp)
	movq	%r8, %rcx
	shrq	$56, %rcx
	andl	$15, %ecx
	movzbl	(%rcx,%rax), %ecx
	movb	%cl, -23(%rsp)
	shrq	$60, %r8
	movzbl	(%r8,%rax), %eax
	movb	%al, -24(%rsp)
	leaq	-24(%rsp), %rsi
	movl	$16, %edx
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
	leaq	.L.str.7(%rip), %rsi
	movl	$1, %edx
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
	retq
.Lfunc_end2:
	.size	__lang_btimpl_print_raw, .Lfunc_end2-__lang_btimpl_print_raw
                                        # -- End function
	.type	bt_print_entry,@function
bt_print_entry:                         # @bt_print_entry
# %bb.0:
	pushq	%r15
	pushq	%r14
	pushq	%r12
	pushq	%rbx
	movq	%rcx, %rbx
	movq	%rsi, %r9
	movl	16(%rsi,%rdx), %eax
	movl	20(%rsi,%rdx), %r12d
	movl	24(%rsi,%rdx), %r15d
	movl	28(%rsi,%rdx), %r14d
	leaq	(%rsi,%rax), %r10
	cmpq	%rax, %rcx
	leaq	.L.str(%rip), %r8
	cmovbeq	%r8, %r10
	leaq	.L.str.1(%rip), %rsi
	movl	$5, %edx
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
	cmpb	$0, (%r10)
	cmoveq	%r8, %r10
	movq	$-1, %rdx
	.p2align	4
.LbtBB3_1:                                # =>This Inner Loop Header: Depth=1
	cmpb	$0, 1(%r10,%rdx)
	leaq	1(%rdx), %rdx
	jne	.LbtBB3_1
# %bb.2:
	addq	%r12, %r9
	cmpq	%r12, %rbx
	cmovbeq	%r8, %r9
	testq	%rdx, %rdx
	je	.LbtBB3_4
# %bb.3:
	movl	$1, %eax
	movq	%r10, %rsi
	#APP
	syscall
	#NO_APP
.LbtBB3_4:
	leaq	.L.str.2(%rip), %rsi
	movl	$2, %edx
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
	cmpb	$0, (%r9)
	cmovneq	%r9, %r8
	movq	$-1, %rdx
	.p2align	4
.LbtBB3_5:                                # =>This Inner Loop Header: Depth=1
	cmpb	$0, 1(%r8,%rdx)
	leaq	1(%rdx), %rdx
	jne	.LbtBB3_5
# %bb.6:
	testq	%rdx, %rdx
	je	.LbtBB3_8
# %bb.7:
	movl	$1, %eax
	movq	%r8, %rsi
	#APP
	syscall
	#NO_APP
.LbtBB3_8:
	leaq	.L.str.3(%rip), %rsi
	movl	$1, %r8d
	movl	$1, %edx
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
	testl	%r15d, %r15d
	je	.LbtBB3_23
# %bb.9:
	xorl	%eax, %eax
	cmpl	$10, %r15d
	jb	.LbtBB3_13
# %bb.10:
	movl	$3435973837, %ecx               # imm = 0xCCCCCCCD
	.p2align	4
.LbtBB3_11:                               # =>This Inner Loop Header: Depth=1
	leal	-10(%r15), %edx
	movq	%rdx, %rsi
	imulq	%rcx, %rsi
	shrq	$35, %rsi
	imull	$246, %esi, %r8d
	addl	%r15d, %r8d
	addl	$-10, %r8d
	movl	%esi, %r15d
	incl	%r15d
	orb	$48, %r8b
	movb	%r8b, -10(%rsp,%rax)
	incq	%rax
	cmpl	$89, %edx
	ja	.LbtBB3_11
# %bb.12:
	leaq	1(%rax), %r8
.LbtBB3_13:
	orb	$48, %r15b
	movb	%r15b, -10(%rsp,%rax)
	leal	1(%r8), %r9d
	leaq	-10(%rsp), %rax
	leaq	(%r8,%rax), %rsi
	decq	%rsi
	movl	$1, %edx
	.p2align	4
.LbtBB3_14:                               # =>This Inner Loop Header: Depth=1
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
	decl	%r9d
	decq	%rsi
	cmpl	$1, %r9d
	jg	.LbtBB3_14
	jmp	.LbtBB3_15
.LbtBB3_23:
	leaq	.L.str.5(%rip), %rsi
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
.LbtBB3_15:
	leaq	.L.str.3(%rip), %rsi
	movl	$1, %r8d
	movl	$1, %edx
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
	testl	%r14d, %r14d
	je	.LbtBB3_24
# %bb.16:
	xorl	%eax, %eax
	cmpl	$10, %r14d
	jb	.LbtBB3_20
# %bb.17:
	movl	$3435973837, %ecx               # imm = 0xCCCCCCCD
	.p2align	4
.LbtBB3_18:                               # =>This Inner Loop Header: Depth=1
	leal	-10(%r14), %edx
	movq	%rdx, %rsi
	imulq	%rcx, %rsi
	shrq	$35, %rsi
	imull	$246, %esi, %r8d
	addl	%r14d, %r8d
	addl	$-10, %r8d
	movl	%esi, %r14d
	incl	%r14d
	orb	$48, %r8b
	movb	%r8b, -10(%rsp,%rax)
	incq	%rax
	cmpl	$89, %edx
	ja	.LbtBB3_18
# %bb.19:
	leaq	1(%rax), %r8
.LbtBB3_20:
	orb	$48, %r14b
	movb	%r14b, -10(%rsp,%rax)
	leal	1(%r8), %r9d
	leaq	-10(%rsp), %rax
	leaq	(%r8,%rax), %rsi
	decq	%rsi
	movl	$1, %edx
	.p2align	4
.LbtBB3_21:                               # =>This Inner Loop Header: Depth=1
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
	decl	%r9d
	decq	%rsi
	cmpl	$1, %r9d
	jg	.LbtBB3_21
	jmp	.LbtBB3_22
.LbtBB3_24:
	leaq	.L.str.5(%rip), %rsi
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
.LbtBB3_22:
	leaq	.L.str.4(%rip), %rsi
	movl	$2, %edx
	movl	$1, %eax
	#APP
	syscall
	#NO_APP
	popq	%rbx
	popq	%r12
	popq	%r14
	popq	%r15
	retq
.Lfunc_end3:
	.size	bt_print_entry, .Lfunc_end3-bt_print_entry
                                        # -- End function
	.type	__lang_btimpl_cfi_run,@function
__lang_btimpl_cfi_run:                             # @__lang_btimpl_cfi_run
# %bb.0:
	testq	%rdx, %rdx
	je	.LbtBB4_171
# %bb.1:
	pushq	%rbp
	pushq	%r15
	pushq	%r14
	pushq	%r13
	pushq	%r12
	pushq	%rbx
	subq	$488, %rsp                      # imm = 0x1E8
	movq	%rcx, %rbp
	addq	%rsi, %rdx
                                        # implicit-def: $rax
                                        # kill: killed $rax
	xorl	%r11d, %r11d
	xorl	%r14d, %r14d
                                        # implicit-def: $eax
                                        # kill: killed $eax
	jmp	.LbtBB4_4
	.p2align	4
.LbtBB4_2:                                #   in Loop: Header=BB4_4 Depth=1
	andl	$63, %r12d
	movb	$0, 16(%rdi,%r12)
	movl	%r12d, %eax
	movq	$0, 80(%rdi,%rax,8)
.LbtBB4_3:                                #   in Loop: Header=BB4_4 Depth=1
	movq	%r15, %rsi
	cmpq	%rdx, %r15
	jae	.LbtBB4_172
.LbtBB4_4:                                # =>This Loop Header: Depth=1
                                        #     Child Loop BB4_15 Depth 2
                                        #     Child Loop BB4_41 Depth 2
                                        #     Child Loop BB4_107 Depth 2
                                        #     Child Loop BB4_148 Depth 2
                                        #     Child Loop BB4_97 Depth 2
                                        #     Child Loop BB4_136 Depth 2
                                        #     Child Loop BB4_64 Depth 2
                                        #     Child Loop BB4_115 Depth 2
                                        #     Child Loop BB4_155 Depth 2
                                        #     Child Loop BB4_102 Depth 2
                                        #     Child Loop BB4_92 Depth 2
                                        #     Child Loop BB4_57 Depth 2
                                        #     Child Loop BB4_141 Depth 2
                                        #     Child Loop BB4_112 Depth 2
                                        #     Child Loop BB4_52 Depth 2
                                        #     Child Loop BB4_122 Depth 2
                                        #     Child Loop BB4_32 Depth 2
                                        #     Child Loop BB4_71 Depth 2
                                        #     Child Loop BB4_87 Depth 2
                                        #     Child Loop BB4_160 Depth 2
                                        #     Child Loop BB4_129 Depth 2
                                        #     Child Loop BB4_75 Depth 2
                                        #     Child Loop BB4_78 Depth 2
	leaq	1(%rsi), %r15
	movzbl	(%rsi), %r12d
	movl	%r12d, %eax
	shrl	$6, %eax
	cmpl	$1, %eax
	jg	.LbtBB4_12
# %bb.5:                                #   in Loop: Header=BB4_4 Depth=1
	testl	%eax, %eax
	jne	.LbtBB4_18
# %bb.6:                                #   in Loop: Header=BB4_4 Depth=1
	xorl	%eax, %eax
	cmpl	$10, %r12d
	jg	.LbtBB4_24
# %bb.7:                                #   in Loop: Header=BB4_4 Depth=1
	cmpl	$5, %r12d
	jg	.LbtBB4_29
# %bb.8:                                #   in Loop: Header=BB4_4 Depth=1
	cmpl	$2, %r12d
	jg	.LbtBB4_44
# %bb.9:                                #   in Loop: Header=BB4_4 Depth=1
	testl	%r12d, %r12d
	je	.LbtBB4_3
# %bb.10:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$1, %r12d
	je	.LbtBB4_118
# %bb.11:                               #   in Loop: Header=BB4_4 Depth=1
	movl	$1, %ebx
	cmpl	$2, %r12d
	je	.LbtBB4_46
	jmp	.LbtBB4_173
	.p2align	4
.LbtBB4_12:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$2, %eax
	jne	.LbtBB4_2
# %bb.13:                               #   in Loop: Header=BB4_4 Depth=1
	xorl	%eax, %eax
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.14:                               #   in Loop: Header=BB4_4 Depth=1
	addq	$2, %rsi
	movq	%rsi, %r15
	xorl	%ecx, %ecx
	xorl	%esi, %esi
	.p2align	4
.LbtBB4_15:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rsi, %rbx
	movzbl	-1(%r15), %esi
	movl	%esi, %r13d
	andl	$127, %esi
	shlq	%cl, %rsi
	orq	%rbx, %rsi
	testb	%r13b, %r13b
	jns	.LbtBB4_23
# %bb.16:                               #   in Loop: Header=BB4_15 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.17:                               #   in Loop: Header=BB4_15 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_15
	jmp	.LbtBB4_173
	.p2align	4
.LbtBB4_18:                               #   in Loop: Header=BB4_4 Depth=1
	andl	$63, %r12d
	testl	%r8d, %r8d
	je	.LbtBB4_22
# %bb.19:                               #   in Loop: Header=BB4_4 Depth=1
	testl	%r12d, %r12d
	je	.LbtBB4_22
# %bb.20:                               #   in Loop: Header=BB4_4 Depth=1
	movq	%rbp, %rax
	subq	%r11, %rax
	jb	.LbtBB4_172
# %bb.21:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	%r12, %rax
	jb	.LbtBB4_172
.LbtBB4_22:                               #   in Loop: Header=BB4_4 Depth=1
	addq	%r12, %r11
	jmp	.LbtBB4_3
.LbtBB4_23:                               #   in Loop: Header=BB4_4 Depth=1
	andl	$63, %r12d
	movb	$1, 16(%rdi,%r12)
	movl	%r12d, %eax
	movq	%rsi, 80(%rdi,%rax,8)
	jmp	.LbtBB4_3
.LbtBB4_24:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$17, %r12d
	jg	.LbtBB4_35
# %bb.25:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$12, %r12d
	jle	.LbtBB4_53
# %bb.26:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$13, %r12d
	je	.LbtBB4_90
# %bb.27:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$14, %r12d
	je	.LbtBB4_100
# %bb.28:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$17, %r12d
	je	.LbtBB4_85
	jmp	.LbtBB4_173
.LbtBB4_29:                               #   in Loop: Header=BB4_4 Depth=1
	leal	-7(%r12), %ecx
	cmpl	$3, %ecx
	jae	.LbtBB4_49
# %bb.30:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.31:                               #   in Loop: Header=BB4_4 Depth=1
	leaq	2(%rsi), %r15
	addq	$3, %rsi
	xorl	%ecx, %ecx
	xorl	%ebx, %ebx
	.p2align	4
.LbtBB4_32:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rbx, %r9
	movzbl	-1(%r15), %ebx
	movl	%ebx, %r10d
	andl	$127, %ebx
	shlq	%cl, %rbx
	orq	%r9, %rbx
	testb	%r10b, %r10b
	jns	.LbtBB4_67
# %bb.33:                               #   in Loop: Header=BB4_32 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.34:                               #   in Loop: Header=BB4_32 Depth=2
	incq	%r15
	incq	%rsi
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_32
	jmp	.LbtBB4_173
.LbtBB4_35:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$19, %r12d
	jle	.LbtBB4_60
# %bb.36:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$20, %r12d
	je	.LbtBB4_95
# %bb.37:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$21, %r12d
	je	.LbtBB4_105
# %bb.38:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$46, %r12d
	jne	.LbtBB4_173
# %bb.39:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.40:                               #   in Loop: Header=BB4_4 Depth=1
	addq	$2, %rsi
	movq	%rsi, %r15
	xorl	%ecx, %ecx
	.p2align	4
.LbtBB4_41:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	cmpb	$0, -1(%r15)
	jns	.LbtBB4_3
# %bb.42:                               #   in Loop: Header=BB4_41 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.43:                               #   in Loop: Header=BB4_41 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_41
	jmp	.LbtBB4_173
.LbtBB4_44:                               #   in Loop: Header=BB4_4 Depth=1
	leal	-3(%r12), %ecx
	cmpl	$2, %ecx
	jae	.LbtBB4_84
# %bb.45:                               #   in Loop: Header=BB4_4 Depth=1
	xorl	%ecx, %ecx
	cmpl	$3, %r12d
	setne	%cl
	leaq	2(,%rcx,2), %rbx
.LbtBB4_46:                               #   in Loop: Header=BB4_4 Depth=1
	movq	%rdx, %rcx
	subq	%r15, %rcx
	cmpq	%rbx, %rcx
	jb	.LbtBB4_173
# %bb.47:                               #   in Loop: Header=BB4_4 Depth=1
	movl	%ebx, %r13d
	andl	$3, %r13d
	cmpq	$4, %rbx
	jae	.LbtBB4_74
# %bb.48:                               #   in Loop: Header=BB4_4 Depth=1
	xorl	%eax, %eax
	xorl	%r12d, %r12d
	jmp	.LbtBB4_77
.LbtBB4_49:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$6, %r12d
	je	.LbtBB4_120
# %bb.50:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$10, %r12d
	jne	.LbtBB4_173
# %bb.51:                               #   in Loop: Header=BB4_4 Depth=1
	movl	(%rdi), %eax
	movl	%eax, -124(%rsp)                # 4-byte Spill
	movl	%eax, -104(%rsp)
	movq	8(%rdi), %rax
	movq	%rax, -120(%rsp)                # 8-byte Spill
	movq	%rax, -96(%rsp)
	movl	$22, %eax
	.p2align	4
.LbtBB4_52:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movl	-6(%rdi,%rax), %ecx
	movl	%ecx, -110(%rsp,%rax)
	movups	-96(%rdi,%rax,8), %xmm0
	movups	-80(%rdi,%rax,8), %xmm1
	movups	%xmm0, -200(%rsp,%rax,8)
	movups	%xmm1, -184(%rsp,%rax,8)
	movl	-2(%rdi,%rax), %ecx
	movl	%ecx, -106(%rsp,%rax)
	movups	-64(%rdi,%rax,8), %xmm0
	movups	-48(%rdi,%rax,8), %xmm1
	movups	%xmm0, -168(%rsp,%rax,8)
	movups	%xmm1, -152(%rsp,%rax,8)
	addq	$8, %rax
	movl	$1, %r14d
	cmpq	$86, %rax
	jne	.LbtBB4_52
	jmp	.LbtBB4_3
.LbtBB4_53:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$11, %r12d
	je	.LbtBB4_110
# %bb.54:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$12, %r12d
	jne	.LbtBB4_173
# %bb.55:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.56:                               #   in Loop: Header=BB4_4 Depth=1
	leaq	2(%rsi), %rbx
	addq	$3, %rsi
	movq	%rsi, %r15
	xorl	%ecx, %ecx
	xorl	%esi, %esi
	.p2align	4
.LbtBB4_57:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rsi, %r9
	movzbl	-1(%rbx), %esi
	movl	%esi, %r10d
	andl	$127, %esi
	shlq	%cl, %rsi
	orq	%r9, %rsi
	testb	%r10b, %r10b
	jns	.LbtBB4_139
# %bb.58:                               #   in Loop: Header=BB4_57 Depth=2
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.59:                               #   in Loop: Header=BB4_57 Depth=2
	incq	%rbx
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_57
	jmp	.LbtBB4_173
.LbtBB4_60:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$18, %r12d
	je	.LbtBB4_113
# %bb.61:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$19, %r12d
	jne	.LbtBB4_173
# %bb.62:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.63:                               #   in Loop: Header=BB4_4 Depth=1
	addq	$2, %rsi
	movq	%rsi, %r15
	xorl	%esi, %esi
	xorl	%ecx, %ecx
	.p2align	4
.LbtBB4_64:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rsi, %r9
	movzbl	-1(%r15), %esi
	movl	%esi, %ebx
	andl	$127, %esi
	shlq	%cl, %rsi
	orq	%r9, %rsi
	testb	%bl, %bl
	jns	.LbtBB4_144
# %bb.65:                               #   in Loop: Header=BB4_64 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.66:                               #   in Loop: Header=BB4_64 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_64
	jmp	.LbtBB4_173
.LbtBB4_67:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	$63, %rbx
	ja	.LbtBB4_173
# %bb.68:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$9, %r12d
	jne	.LbtBB4_164
# %bb.69:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.70:                               #   in Loop: Header=BB4_4 Depth=1
	xorl	%ecx, %ecx
	.p2align	4
.LbtBB4_71:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	cmpb	$0, -1(%rsi)
	jns	.LbtBB4_163
# %bb.72:                               #   in Loop: Header=BB4_71 Depth=2
	cmpq	%rdx, %rsi
	jae	.LbtBB4_173
# %bb.73:                               #   in Loop: Header=BB4_71 Depth=2
	incq	%rsi
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_71
	jmp	.LbtBB4_173
.LbtBB4_74:                               #   in Loop: Header=BB4_4 Depth=1
	movq	%rbp, -112(%rsp)                # 8-byte Spill
	andl	$-4, %ebx
	movl	$24, %esi
	xorl	%eax, %eax
	xorl	%r12d, %r12d
	.p2align	4
.LbtBB4_75:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movzbl	(%r15,%rax), %ebp
	leal	-24(%rsi), %ecx
                                        # kill: def $cl killed $cl killed $ecx
	shlq	%cl, %rbp
	movzbl	1(%r15,%rax), %r10d
	leal	-16(%rsi), %ecx
                                        # kill: def $cl killed $cl killed $ecx
	shlq	%cl, %r10
	movzbl	2(%r15,%rax), %r9d
	leal	-8(%rsi), %ecx
                                        # kill: def $cl killed $cl killed $ecx
	shlq	%cl, %r9
	orq	%rbp, %r12
	orq	%r10, %r9
	orq	%r12, %r9
	movzbl	3(%r15,%rax), %r12d
	movl	%esi, %ecx
	shlq	%cl, %r12
	orq	%r9, %r12
	addq	$4, %rax
	addq	$32, %rsi
	cmpq	%rax, %rbx
	jne	.LbtBB4_75
# %bb.76:                               #   in Loop: Header=BB4_4 Depth=1
	addq	%rax, %r15
	testq	%r13, %r13
	movq	-112(%rsp), %rbp                # 8-byte Reload
	je	.LbtBB4_79
.LbtBB4_77:                               #   in Loop: Header=BB4_4 Depth=1
	shlq	$3, %rax
	.p2align	4
.LbtBB4_78:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movzbl	(%r15), %esi
	movl	%eax, %ecx
	shlq	%cl, %rsi
	incq	%r15
	orq	%rsi, %r12
	addq	$8, %rax
	decq	%r13
	jne	.LbtBB4_78
.LbtBB4_79:                               #   in Loop: Header=BB4_4 Depth=1
	testl	%r8d, %r8d
	je	.LbtBB4_22
# %bb.80:                               #   in Loop: Header=BB4_4 Depth=1
	testq	%r12, %r12
	je	.LbtBB4_22
# %bb.81:                               #   in Loop: Header=BB4_4 Depth=1
	movq	%rbp, %rax
	subq	%r11, %rax
	jb	.LbtBB4_172
# %bb.82:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rax, %r12
	jbe	.LbtBB4_22
	jmp	.LbtBB4_172
.LbtBB4_84:                               #   in Loop: Header=BB4_4 Depth=1
	cmpl	$5, %r12d
	jne	.LbtBB4_173
.LbtBB4_85:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.86:                               #   in Loop: Header=BB4_4 Depth=1
	leaq	2(%rsi), %rbx
	addq	$3, %rsi
	movq	%rsi, %r15
	xorl	%ecx, %ecx
	xorl	%esi, %esi
	.p2align	4
.LbtBB4_87:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rsi, %r9
	movzbl	-1(%rbx), %esi
	movl	%esi, %r10d
	andl	$127, %esi
	shlq	%cl, %rsi
	orq	%r9, %rsi
	testb	%r10b, %r10b
	jns	.LbtBB4_125
# %bb.88:                               #   in Loop: Header=BB4_87 Depth=2
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.89:                               #   in Loop: Header=BB4_87 Depth=2
	incq	%rbx
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_87
	jmp	.LbtBB4_173
.LbtBB4_90:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.91:                               #   in Loop: Header=BB4_4 Depth=1
	addq	$2, %rsi
	movq	%rsi, %r15
	xorl	%ecx, %ecx
	xorl	%esi, %esi
	.p2align	4
.LbtBB4_92:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rsi, %r9
	movzbl	-1(%r15), %esi
	movl	%esi, %r10d
	andl	$127, %esi
	shlq	%cl, %rsi
	orq	%r9, %rsi
	testb	%r10b, %r10b
	jns	.LbtBB4_132
# %bb.93:                               #   in Loop: Header=BB4_92 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.94:                               #   in Loop: Header=BB4_92 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_92
	jmp	.LbtBB4_173
.LbtBB4_95:                               #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.96:                               #   in Loop: Header=BB4_4 Depth=1
	leaq	2(%rsi), %rbx
	addq	$3, %rsi
	movq	%rsi, %r15
	xorl	%ecx, %ecx
	xorl	%esi, %esi
	.p2align	4
.LbtBB4_97:                               #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rsi, %r9
	movzbl	-1(%rbx), %esi
	movl	%esi, %r10d
	andl	$127, %esi
	shlq	%cl, %rsi
	orq	%r9, %rsi
	testb	%r10b, %r10b
	jns	.LbtBB4_134
# %bb.98:                               #   in Loop: Header=BB4_97 Depth=2
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.99:                               #   in Loop: Header=BB4_97 Depth=2
	incq	%rbx
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_97
	jmp	.LbtBB4_173
.LbtBB4_100:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.101:                              #   in Loop: Header=BB4_4 Depth=1
	addq	$2, %rsi
	movq	%rsi, %r15
	xorl	%ecx, %ecx
	xorl	%esi, %esi
	.p2align	4
.LbtBB4_102:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rsi, %r9
	movzbl	-1(%r15), %esi
	movl	%esi, %r10d
	andl	$127, %esi
	shlq	%cl, %rsi
	orq	%r9, %rsi
	testb	%r10b, %r10b
	jns	.LbtBB4_145
# %bb.103:                              #   in Loop: Header=BB4_102 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.104:                              #   in Loop: Header=BB4_102 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_102
	jmp	.LbtBB4_173
.LbtBB4_105:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.106:                              #   in Loop: Header=BB4_4 Depth=1
	leaq	2(%rsi), %rbx
	addq	$3, %rsi
	movq	%rsi, %r15
	xorl	%ecx, %ecx
	xorl	%esi, %esi
	.p2align	4
.LbtBB4_107:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rsi, %r9
	movzbl	-1(%rbx), %esi
	movl	%esi, %r10d
	andl	$127, %esi
	shlq	%cl, %rsi
	orq	%r9, %rsi
	testb	%r10b, %r10b
	jns	.LbtBB4_146
# %bb.108:                              #   in Loop: Header=BB4_107 Depth=2
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.109:                              #   in Loop: Header=BB4_107 Depth=2
	incq	%rbx
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_107
	jmp	.LbtBB4_173
.LbtBB4_110:                              #   in Loop: Header=BB4_4 Depth=1
	testl	%r14d, %r14d
	je	.LbtBB4_173
# %bb.111:                              #   in Loop: Header=BB4_4 Depth=1
	movl	-124(%rsp), %eax                # 4-byte Reload
	movl	%eax, (%rdi)
	movq	-120(%rsp), %rax                # 8-byte Reload
	movq	%rax, 8(%rdi)
	movl	$22, %eax
	.p2align	4
.LbtBB4_112:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movl	-110(%rsp,%rax), %ecx
	movl	%ecx, -6(%rdi,%rax)
	movups	-200(%rsp,%rax,8), %xmm0
	movups	-184(%rsp,%rax,8), %xmm1
	movups	%xmm0, -96(%rdi,%rax,8)
	movups	%xmm1, -80(%rdi,%rax,8)
	movl	-106(%rsp,%rax), %ecx
	movl	%ecx, -2(%rdi,%rax)
	movups	-168(%rsp,%rax,8), %xmm0
	movups	-152(%rsp,%rax,8), %xmm1
	movups	%xmm0, -64(%rdi,%rax,8)
	movups	%xmm1, -48(%rdi,%rax,8)
	addq	$8, %rax
	movl	$1, %r14d
	cmpq	$86, %rax
	jne	.LbtBB4_112
	jmp	.LbtBB4_3
.LbtBB4_113:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.114:                              #   in Loop: Header=BB4_4 Depth=1
	leaq	2(%rsi), %rbx
	addq	$3, %rsi
	movq	%rsi, %r15
	xorl	%ecx, %ecx
	xorl	%esi, %esi
	.p2align	4
.LbtBB4_115:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rsi, %r9
	movzbl	-1(%rbx), %esi
	movl	%esi, %r10d
	andl	$127, %esi
	shlq	%cl, %rsi
	orq	%r9, %rsi
	testb	%r10b, %r10b
	jns	.LbtBB4_153
# %bb.116:                              #   in Loop: Header=BB4_115 Depth=2
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.117:                              #   in Loop: Header=BB4_115 Depth=2
	incq	%rbx
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_115
	jmp	.LbtBB4_173
.LbtBB4_118:                              #   in Loop: Header=BB4_4 Depth=1
	movq	%rdx, %rcx
	subq	%r15, %rcx
	cmpq	$8, %rcx
	jb	.LbtBB4_173
# %bb.119:                              #   in Loop: Header=BB4_4 Depth=1
	addq	$9, %rsi
	movq	%rsi, %r15
	jmp	.LbtBB4_3
.LbtBB4_120:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.121:                              #   in Loop: Header=BB4_4 Depth=1
	addq	$2, %rsi
	movq	%rsi, %r15
	xorl	%ecx, %ecx
	xorl	%esi, %esi
	.p2align	4
.LbtBB4_122:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rsi, %r9
	movzbl	-1(%r15), %esi
	movl	%esi, %r10d
	andl	$127, %esi
	shlq	%cl, %rsi
	orq	%r9, %rsi
	testb	%r10b, %r10b
	jns	.LbtBB4_151
# %bb.123:                              #   in Loop: Header=BB4_122 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.124:                              #   in Loop: Header=BB4_122 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_122
	jmp	.LbtBB4_173
.LbtBB4_125:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	$63, %rsi
	ja	.LbtBB4_173
# %bb.126:                              #   in Loop: Header=BB4_4 Depth=1
	cmpl	$5, %r12d
	jne	.LbtBB4_158
# %bb.127:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.128:                              #   in Loop: Header=BB4_4 Depth=1
	xorl	%ecx, %ecx
	xorl	%ebx, %ebx
	.p2align	4
.LbtBB4_129:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rbx, %r9
	movzbl	-1(%r15), %ebx
	movl	%ebx, %r10d
	andl	$127, %ebx
	shlq	%cl, %rbx
	orq	%r9, %rbx
	testb	%r10b, %r10b
	jns	.LbtBB4_170
# %bb.130:                              #   in Loop: Header=BB4_129 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.131:                              #   in Loop: Header=BB4_129 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_129
	jmp	.LbtBB4_173
.LbtBB4_132:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	$63, %rsi
	ja	.LbtBB4_173
# %bb.133:                              #   in Loop: Header=BB4_4 Depth=1
	movl	%esi, (%rdi)
	jmp	.LbtBB4_3
.LbtBB4_134:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.135:                              #   in Loop: Header=BB4_4 Depth=1
	xorl	%ecx, %ecx
	.p2align	4
.LbtBB4_136:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	cmpb	$0, -1(%r15)
	jns	.LbtBB4_151
# %bb.137:                              #   in Loop: Header=BB4_136 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.138:                              #   in Loop: Header=BB4_136 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_136
	jmp	.LbtBB4_173
.LbtBB4_139:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.140:                              #   in Loop: Header=BB4_4 Depth=1
	xorl	%ecx, %ecx
	xorl	%ebx, %ebx
	.p2align	4
.LbtBB4_141:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rbx, %r9
	movzbl	-1(%r15), %ebx
	movl	%ebx, %r10d
	andl	$127, %ebx
	shlq	%cl, %rbx
	orq	%r9, %rbx
	testb	%r10b, %r10b
	jns	.LbtBB4_165
# %bb.142:                              #   in Loop: Header=BB4_141 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.143:                              #   in Loop: Header=BB4_141 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_141
	jmp	.LbtBB4_173
.LbtBB4_144:                              #   in Loop: Header=BB4_4 Depth=1
	movq	$-128, %rax
	shlq	%cl, %rax
	cmpb	$64, %bl
	movl	$0, %r9d
	cmovbq	%r9, %rax
	cmpq	$57, %rcx
	cmovaeq	%r9, %rax
	orq	%rax, %rsi
	shlq	$3, %rsi
	negq	%rsi
.LbtBB4_145:                              #   in Loop: Header=BB4_4 Depth=1
	movq	%rsi, 8(%rdi)
	jmp	.LbtBB4_3
.LbtBB4_146:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.147:                              #   in Loop: Header=BB4_4 Depth=1
	xorl	%ecx, %ecx
	.p2align	4
.LbtBB4_148:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	cmpb	$0, -1(%r15)
	jns	.LbtBB4_151
# %bb.149:                              #   in Loop: Header=BB4_148 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.150:                              #   in Loop: Header=BB4_148 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_148
	jmp	.LbtBB4_173
.LbtBB4_151:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	$63, %rsi
	ja	.LbtBB4_173
# %bb.152:                              #   in Loop: Header=BB4_4 Depth=1
	movb	$0, 16(%rdi,%rsi)
	movq	$0, 80(%rdi,%rsi,8)
	jmp	.LbtBB4_3
.LbtBB4_153:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.154:                              #   in Loop: Header=BB4_4 Depth=1
	xorl	%ebx, %ebx
	xorl	%ecx, %ecx
	.p2align	4
.LbtBB4_155:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rbx, %r9
	movzbl	-1(%r15), %ebx
	movl	%ebx, %r12d
	andl	$127, %ebx
	shlq	%cl, %rbx
	orq	%r9, %rbx
	testb	%r12b, %r12b
	jns	.LbtBB4_167
# %bb.156:                              #   in Loop: Header=BB4_155 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.157:                              #   in Loop: Header=BB4_155 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_155
	jmp	.LbtBB4_173
.LbtBB4_158:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	%rdx, %rbx
	jae	.LbtBB4_173
# %bb.159:                              #   in Loop: Header=BB4_4 Depth=1
	xorl	%ebx, %ebx
	xorl	%ecx, %ecx
	.p2align	4
.LbtBB4_160:                              #   Parent Loop BB4_4 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	movq	%rbx, %r9
	movzbl	-1(%r15), %ebx
	movl	%ebx, %r12d
	andl	$127, %ebx
	shlq	%cl, %rbx
	orq	%r9, %rbx
	testb	%r12b, %r12b
	jns	.LbtBB4_169
# %bb.161:                              #   in Loop: Header=BB4_160 Depth=2
	cmpq	%rdx, %r15
	jae	.LbtBB4_173
# %bb.162:                              #   in Loop: Header=BB4_160 Depth=2
	incq	%r15
	cmpq	$56, %rcx
	leaq	7(%rcx), %rcx
	jbe	.LbtBB4_160
	jmp	.LbtBB4_173
.LbtBB4_163:                              #   in Loop: Header=BB4_4 Depth=1
	movq	%rsi, %r15
.LbtBB4_164:                              #   in Loop: Header=BB4_4 Depth=1
	movb	$0, 16(%rdi,%rbx)
	movq	$0, 80(%rdi,%rbx,8)
	jmp	.LbtBB4_3
.LbtBB4_165:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	$63, %rsi
	ja	.LbtBB4_173
# %bb.166:                              #   in Loop: Header=BB4_4 Depth=1
	movl	%esi, (%rdi)
	movq	%rbx, 8(%rdi)
	jmp	.LbtBB4_3
.LbtBB4_167:                              #   in Loop: Header=BB4_4 Depth=1
	cmpq	$63, %rsi
	ja	.LbtBB4_173
# %bb.168:                              #   in Loop: Header=BB4_4 Depth=1
	movq	$-128, %rax
	shlq	%cl, %rax
	cmpb	$64, %r12b
	movl	$0, %r9d
	cmovbq	%r9, %rax
	cmpq	$57, %rcx
	cmovaeq	%r9, %rax
	orq	%rax, %rbx
	movl	%esi, (%rdi)
	shlq	$3, %rbx
	negq	%rbx
	movq	%rbx, 8(%rdi)
	jmp	.LbtBB4_3
.LbtBB4_169:                              #   in Loop: Header=BB4_4 Depth=1
	movq	$-128, %rax
	shlq	%cl, %rax
	cmpb	$64, %r12b
	movl	$0, %r9d
	cmovbq	%r9, %rax
	cmpq	$57, %rcx
	cmovaeq	%r9, %rax
	orq	%rax, %rbx
.LbtBB4_170:                              #   in Loop: Header=BB4_4 Depth=1
	movb	$1, 16(%rdi,%rsi)
	movq	%rbx, 80(%rdi,%rsi,8)
	jmp	.LbtBB4_3
.LbtBB4_171:
	movl	$1, %eax
	retq
.LbtBB4_172:
	movl	$1, %eax
.LbtBB4_173:
	addq	$488, %rsp                      # imm = 0x1E8
	popq	%rbx
	popq	%r12
	popq	%r13
	popq	%r14
	popq	%r15
	popq	%rbp
	retq
.Lfunc_end4:
	.size	__lang_btimpl_cfi_run, .Lfunc_end4-__lang_btimpl_cfi_run
                                        # -- End function
	.type	.L.str,@object                  # @.str
	.section	.rodata.str1.1,"aMS",@progbits,1
.L.str:
	.asciz	"?"
	.size	.L.str, 2

	.type	.L.str.1,@object                # @.str.1
.L.str.1:
	.asciz	"  at "
	.size	.L.str.1, 6

	.type	.L.str.2,@object                # @.str.2
.L.str.2:
	.asciz	" ("
	.size	.L.str.2, 3

	.type	.L.str.3,@object                # @.str.3
.L.str.3:
	.asciz	":"
	.size	.L.str.3, 2

	.type	.L.str.4,@object                # @.str.4
.L.str.4:
	.asciz	")\n"
	.size	.L.str.4, 3

	.type	.L.str.5,@object                # @.str.5
.L.str.5:
	.asciz	"0"
	.size	.L.str.5, 2

	.type	.L.str.6,@object                # @.str.6
.L.str.6:
	.asciz	"  at 0x"
	.size	.L.str.6, 8

	.type	.L.str.7,@object                # @.str.7
.L.str.7:
	.asciz	"\n"
	.size	.L.str.7, 2

	.type	__lang_btimpl_hex64.hex,@object            # @__lang_btimpl_hex64.hex
	.section	.rodata.str1.16,"aMS",@progbits,1
	.p2align	4, 0x0
__lang_btimpl_hex64.hex:
	.asciz	"0123456789abcdef"
	.size	__lang_btimpl_hex64.hex, 17

