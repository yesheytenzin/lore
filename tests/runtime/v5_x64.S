# v5_x64.S — freestanding x86-64 ABI v5 librt tests: bounded M:N task
# scheduler on few workers, FIFO ordering, join/join_timeout/cancel edges,
# delayed tasks, timer handles, scheduler stats/layout, graceful shutdown
# and restart/cleanup.
#
# Linked with src/runtime/librt_x64.S via raw `ld` (no libc/CRT/C).
# Modes (argv[1]):
#   m  many tasks on few workers + stack/TCB reuse + stats layout
#   o  ordering / join / timeout / cancel / self-join / delayed tasks
#   t  timer create/arm/rearm/cancel/destroy semantics
#   s  lazy default pool, shutdown timeout/drain, restart, cleanup
#   w  deterministic work stealing, stress cycles, scheduler counters
#
# Build/run is driven by tests/runtime/test_librt.py.

.equ SYS_EXIT, 60
.equ SYS_GETTID, 186

.macro FAIL
    jmp .Lfail
.endm

.section .rodata
.Lstr_many_ok:
    .ascii "many-ok\n"
.Lstr_order_ok:
    .ascii "order-ok\n"
.Lstr_timers_ok:
    .ascii "timers-ok\n"
.Lstr_shutdown_ok:
    .ascii "shutdown-ok\n"
.Lstr_worksteal_ok:
    .ascii "worksteal-ok\n"
.Lstr_bounded_ok:
    .ascii "bounded-ok\n"
.Lstr_rendezvous_ok:
    .ascii "rendezvous-ok\n"

.section .text
.globl _start
.type _start, @function
_start:
    movq (%rsp), %rax
    cmpq $2, %rax
    jb .Lusage
    movq 16(%rsp), %rax
    movzbl (%rax), %eax
    cmpl $0x6d, %eax           /* 'm' many tasks */
    je .Lmode_many
    cmpl $0x6f, %eax           /* 'o' ordering/join/cancel/delayed */
    je .Lmode_order
    cmpl $0x74, %eax           /* 't' timers */
    je .Lmode_timers
    cmpl $0x73, %eax           /* 's' shutdown/restart */
    je .Lmode_shutdown
    cmpl $0x77, %eax           /* 'w' work stealing/stress */
    je .Lmode_worksteal
    cmpl $0x62, %eax           /* 'b' bounded/blocked/timer/cancel */
    je .Lmode_bounded
    cmpl $0x72, %eax           /* 'r' unbuffered rendezvous channels */
    je .Lmode_rendezvous
    jmp .Lusage

.Lsuccess:
    xorl %edi, %edi
    call lang_rt_exit
.Lusage:
    movl $2, %edi
    call lang_rt_exit
.Lfail:
    movl $3, %edi
    call lang_rt_exit

/* Spin (yielding) until qword at rdi is non-zero, bounded iterations. */
wait_nonzero:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx
    movl $5000000, %r12d
.Lwn_loop:
    movq (%rbx), %rax
    testq %rax, %rax
    jnz .Lwn_ok
    call lang_rt_task_yield
    decq %r12
    jnz .Lwn_loop
    xorl %eax, %eax
    jmp .Lwn_ret
.Lwn_ok:
    movl $1, %eax
.Lwn_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Poll qword at rdi until >= rsi, sleeping 1 ms between checks (max ~2s).
 * Returns 1 on success, 0 on timeout. */
wait_ge:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx
    movq %rsi, %r12
    movl $2000, %r13d
.Lwg_loop:
    movq (%rbx), %rax
    cmpq %r12, %rax
    jae .Lwg_ok
    movl $1000000, %edi
    call lang_rt_sleep_ns
    decq %r13
    jnz .Lwg_loop
    xorl %eax, %eax
    jmp .Lwg_ret
.Lwg_ok:
    movl $1, %eax
.Lwg_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret

gate_worker:
    lock addq $1, gate_ready(%rip)
.Lgw_spin:
    cmpq $0, gate_flag(%rip)
    jne .Lgw_done
    call lang_rt_task_yield
    jmp .Lgw_spin
.Lgw_done:
    ret

many_worker:
    pushq %rbx
    pushq %r12
    movq %rdi, %rbx
    movl $SYS_GETTID, %eax
    syscall
    movq %rax, (%rbx)
    movl $10, %r12d
.Lmw_loop:
    leaq many_counter(%rip), %rdi
    movl $1, %esi
    movl $4, %edx
    call lang_rt_atomic_fetch_add_i64
    decq %r12
    jnz .Lmw_loop
    popq %r12
    popq %rbx
    ret

order_worker:
    movq (%rdi), %rax
    leaq order_pos(%rip), %rcx
    movq (%rcx), %rdx
    leaq order_arr(%rip), %r8
    movq %rax, (%r8,%rdx,8)
    incq (%rcx)
    ret

self_join_worker:
    leaq self_handle(%rip), %rdi
    call wait_nonzero
    testq %rax, %rax
    jz .Lsjw_done
    movq self_handle(%rip), %rdi
    call lang_rt_task_join
    movq %rax, self_result(%rip)
.Lsjw_done:
    ret

/* Ring member rdi = 0..2: join member (rdi + 1) % 3 with no timeout. */
ring_join_worker:
    pushq %rbx
    movq %rdi, %rbx
    leaq ring_ready(%rip), %rdi
    call wait_nonzero
    leaq 1(%rbx), %rax
    cmpq $3, %rax
    jb .Lrjw_have_target
    xorl %eax, %eax
.Lrjw_have_target:
    leaq ring_handles(%rip), %rcx
    movq (%rcx,%rax,8), %rdi
    call lang_rt_task_join
    leaq ring_results(%rip), %rcx
    movq %rax, (%rcx,%rbx,8)
    lock addq $1, ring_done(%rip)
    popq %rbx
    ret

recv_worker:
    movq $1, recv_ready(%rip)
    movq recv_chan(%rip), %rdi
    leaq recv_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    movq %rax, recv_result(%rip)
    ret

delayed_inc_worker:
    lock addq $1, delayed_counter(%rip)
    ret

tiny_inc_worker:
    lock addq $1, steal_counter(%rip)
    ret

shutdown_worker:
    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    movq %rax, shutdown_result(%rip)
    ret

block_mutex_worker:
    movq $1, block_ready(%rip)
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_lock
    movq %rax, block_result(%rip)
    testq %rax, %rax
    jnz .Lbmw_done
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_unlock
.Lbmw_done:
    ret

grow_inc_worker:
    lock addq $1, grow_counter(%rip)
    ret

timer_cb:
    lock addq $1, timer_counter(%rip)
    ret

/* Timer callback that blocks on block_mutex before counting completion. */
timer_block_cb:
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_lock
    lock addq $1, blocked_timer_counter(%rip)
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_unlock
    ret

timer_dtor_cb:
    testq %rdi, %rdi
    jz .Ltimer_dtor_null
    lock addq $1, (%rdi)
.Ltimer_dtor_null:
    ret

/* ===================================================================== */
/* Mode m: many tasks on few workers, concurrency, pooling, stats layout */
/* ===================================================================== */
.Lmode_many:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /* defaults and init argument validation */
    call lang_rt_task_scheduler_workers
    cmpq $4, %rax
    jne .Lfail
    movq $-1, %rdi
    call lang_rt_task_scheduler_init
    cmpq $-22, %rax
    jne .Lfail
    movq $65, %rdi
    call lang_rt_task_scheduler_init
    cmpq $-22, %rax
    jne .Lfail
    movq $2, %rdi
    call lang_rt_task_scheduler_init
    testq %rax, %rax
    jnz .Lfail
    movq $3, %rdi
    call lang_rt_task_scheduler_init
    cmpq $-16, %rax
    jne .Lfail
    call lang_rt_task_scheduler_workers
    cmpq $2, %rax
    jne .Lfail

    /* stats buffer validation */
    leaq stats_buf(%rip), %rdi
    movl $95, %esi
    call lang_rt_task_scheduler_stats
    cmpq $-22, %rax
    jne .Lfail
    xorl %edi, %edi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    cmpq $-22, %rax
    jne .Lfail

    /* Two gate tasks must run concurrently on the 2 workers. */
    movq $0, gate_ready(%rip)
    movq $0, gate_flag(%rip)
    leaq gate_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq gate_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq gate_ready(%rip), %rdi
    movl $2, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    movq $1, gate_flag(%rip)
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail

    /* 100 tasks * 10 atomic increments on 2 workers. */
    movq $0, many_counter(%rip)
    xorl %r12d, %r12d
.Lm_spawn:
    cmpq $100, %r12
    jae .Lm_spawned
    leaq many_worker(%rip), %rdi
    leaq many_slots(%rip), %rsi
    movq %r12, %rax
    shlq $3, %rax
    addq %rax, %rsi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    leaq many_handles(%rip), %rcx
    movq %rax, (%rcx,%r12,8)
    incq %r12
    jmp .Lm_spawn
.Lm_spawned:
    xorl %r12d, %r12d
.Lm_join:
    cmpq $100, %r12
    jae .Lm_joined
    leaq many_handles(%rip), %rcx
    movq (%rcx,%r12,8), %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    incq %r12
    jmp .Lm_join
.Lm_joined:
    cmpq $1000, many_counter(%rip)
    jne .Lfail

    /* Distinct worker tids used by the 100 tasks: at most 2 (N workers). */
    xorl %r12d, %r12d
    xorl %r13d, %r13d          /* unique count */
    xorl %r14d, %r14d          /* first tid */
    xorl %r15d, %r15d          /* second tid */
.Lm_tid_scan:
    cmpq $100, %r12
    jae .Lm_tid_done
    leaq many_slots(%rip), %rax
    movq (%rax,%r12,8), %rcx
    testq %rcx, %rcx
    jz .Lfail
    cmpq %r14, %rcx
    je .Lm_tid_next
    testq %r14, %r14
    jz .Lm_tid_first
    cmpq %r15, %rcx
    je .Lm_tid_next
    testq %r15, %r15
    jz .Lm_tid_second
    jmp .Lfail
.Lm_tid_first:
    movq %rcx, %r14
    incq %r13
    jmp .Lm_tid_next
.Lm_tid_second:
    movq %rcx, %r15
    incq %r13
.Lm_tid_next:
    incq %r12
    jmp .Lm_tid_scan
.Lm_tid_done:
    cmpq $1, %r13
    jb .Lfail
    cmpq $2, %r13
    ja .Lfail

    /* Stats: 102 submitted/completed, stacks pooled/reused (<=2 created). */
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rax
    cmpq $2, 0(%rax)           /* workers_configured */
    jne .Lfail
    cmpq $2, 8(%rax)           /* worker_threads */
    jne .Lfail
    cmpq $0, 16(%rax)          /* queue_depth */
    jne .Lfail
    cmpq $0, 24(%rax)          /* active_tasks */
    jne .Lfail
    cmpq $0, 32(%rax)          /* delayed_tasks */
    jne .Lfail
    cmpq $102, 40(%rax)        /* tasks_submitted */
    jne .Lfail
    cmpq $102, 48(%rax)        /* tasks_completed */
    jne .Lfail
    cmpq $2, 56(%rax)          /* task_stacks_cached (reused) */
    jne .Lfail
    cmpq $2, 64(%rax)          /* task_stacks_created */
    jne .Lfail
    cmpq $0, 72(%rax)          /* task_tcbs_cached > 0 below */
    je .Lfail
    cmpq $0, 80(%rax)          /* timers_armed */
    jne .Lfail
    cmpq $0, 88(%rax)          /* reserved */
    jne .Lfail

    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rax
    cmpq $0, 8(%rax)           /* worker_threads gone */
    jne .Lfail
    cmpq $0, 56(%rax)          /* stack pool drained */
    jne .Lfail
    cmpq $0, 72(%rax)          /* TCB pool drained */
    jne .Lfail
    cmpq $102, 40(%rax)
    jne .Lfail
    cmpq $102, 48(%rax)
    jne .Lfail

    leaq .Lstr_many_ok(%rip), %rdi
    movl $8, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* ===================================================================== */
/* Mode o: FIFO ordering, join/timeout/cancel, self-join, delayed tasks  */
/* ===================================================================== */
.Lmode_order:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /* invalid spawn args */
    xorl %edi, %edi
    xorl %esi, %esi
    call lang_rt_task_spawn
    cmpq $-22, %rax
    jne .Lfail
    leaq gate_worker(%rip), %rdi
    xorl %esi, %esi
    movq $-1, %rdx
    call lang_rt_task_spawn_delayed
    cmpq $-22, %rax
    jne .Lfail

    movq $1, %rdi
    call lang_rt_task_scheduler_init
    testq %rax, %rax
    jnz .Lfail

    /* FIFO ordering on a single worker. */
    movq $0, order_pos(%rip)
    movq $10, order_args+0(%rip)
    movq $20, order_args+8(%rip)
    movq $30, order_args+16(%rip)
    xorl %r12d, %r12d
.Lo_spawn:
    cmpq $3, %r12
    jae .Lo_spawned
    leaq order_worker(%rip), %rdi
    leaq order_args(%rip), %rsi
    movq %r12, %rax
    shlq $3, %rax
    addq %rax, %rsi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    leaq many_handles(%rip), %rcx
    movq %rax, (%rcx,%r12,8)
    incq %r12
    jmp .Lo_spawn
.Lo_spawned:
    xorl %r12d, %r12d
.Lo_join:
    cmpq $3, %r12
    jae .Lo_joined
    leaq many_handles(%rip), %rcx
    movq (%rcx,%r12,8), %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    incq %r12
    jmp .Lo_join
.Lo_joined:
    cmpq $3, order_pos(%rip)
    jne .Lfail
    cmpq $10, order_arr+0(%rip)
    jne .Lfail
    cmpq $20, order_arr+8(%rip)
    jne .Lfail
    cmpq $30, order_arr+16(%rip)
    jne .Lfail

    /* Double-join and invalid-handle errors. */
    leaq many_handles(%rip), %rcx
    movq (%rcx), %rdi
    call lang_rt_task_join
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_task_join
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_task_cancel
    cmpq $-22, %rax
    jne .Lfail

    /* join_timeout -> -ETIMEDOUT, handle stays joinable. */
    movq $0, gate_ready(%rip)
    movq $0, gate_flag(%rip)
    leaq gate_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq gate_ready(%rip), %rdi
    call wait_nonzero
    testq %rax, %rax
    jz .Lfail
    /* A blocking wait must not overwrite the caller's shadow frames: keep
     * two active across the wait, then walk them (to an invalid fd, so only
     * the frame pointers are exercised). */
    leaq empty_frame(%rip), %rdi
    call lang_rt_frame_push
    leaq empty_frame(%rip), %rdi
    call lang_rt_frame_push
    movq %r12, %rdi
    movl $20000000, %esi
    call lang_rt_task_join_timeout
    cmpq $-110, %rax
    jne .Lfail
    movl $-1, %edi
    call lang_rt_backtrace_print
    call lang_rt_frame_pop
    call lang_rt_frame_pop
    movq $1, gate_flag(%rip)
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail

    /* Cancelled blocked task: task_cancel -> blocked recv returns -ECANCELED. */
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, recv_chan(%rip)
    movq $0, recv_ready(%rip)
    movq $0, recv_result(%rip)
    leaq recv_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq recv_ready(%rip), %rdi
    call wait_nonzero
    testq %rax, %rax
    jz .Lfail
    movl $20000000, %edi
    call lang_rt_sleep_ns
    movq %r12, %rdi
    call lang_rt_task_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    cmpq $-125, %rax
    jne .Lfail
    cmpq $-125, recv_result(%rip)
    jne .Lfail
    movq recv_chan(%rip), %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq recv_chan(%rip), %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail

    /* Self-join from inside a task -> -EDEADLK, no deadlock. */
    movq $0, self_handle(%rip)
    movq $0, self_result(%rip)
    leaq self_join_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %rax, self_handle(%rip)
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-35, self_result(%rip)
    jne .Lfail

    /* Three tasks joining each other in a ring: whichever join would close
     * the cycle gets -EDEADLK, and the other two then complete with 0. */
    xorl %r12d, %r12d
.Lo_ring_spawn:
    leaq ring_join_worker(%rip), %rdi
    movq %r12, %rsi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    leaq ring_handles(%rip), %rcx
    movq %rax, (%rcx,%r12,8)
    incq %r12
    cmpq $3, %r12
    jb .Lo_ring_spawn
    movq $1, ring_ready(%rip)
    leaq ring_done(%rip), %rdi
    movl $3, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    movq ring_results+0(%rip), %rax
    addq ring_results+8(%rip), %rax
    addq ring_results+16(%rip), %rax
    cmpq $-35, %rax
    jne .Lfail
    /* The refused join left its target joinable. */
    leaq ring_results(%rip), %rcx
    xorl %eax, %eax
.Lo_ring_find:
    movq (%rcx,%rax,8), %rdx
    incq %rax
    testq %rdx, %rdx
    jz .Lo_ring_find
    cmpq $-35, %rdx
    jne .Lfail
    cmpq $3, %rax
    jb .Lo_ring_join
    xorl %eax, %eax
.Lo_ring_join:
    leaq ring_handles(%rip), %rcx
    movq (%rcx,%rax,8), %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail

    /* Delayed task: not visible before its deadline; elapsed lower bound. */
    movq $0, delayed_counter(%rip)
    call lang_rt_monotonic_ns
    movq %rax, %r13
    leaq delayed_inc_worker(%rip), %rdi
    xorl %esi, %esi
    movl $50000000, %edx       /* 50 ms */
    call lang_rt_task_spawn_delayed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movl $5000000, %edi        /* 5 ms */
    call lang_rt_sleep_ns
    cmpq $0, delayed_counter(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    call lang_rt_monotonic_ns
    subq %r13, %rax
    cmpq $40000000, %rax
    jb .Lfail
    cmpq $2000000000, %rax
    ja .Lfail
    cmpq $1, delayed_counter(%rip)
    jne .Lfail

    /* Delayed ordering by deadline: 20ms (A) submitted before 5ms (B). */
    movq $0, order_pos(%rip)
    movq $77, order_args+0(%rip)
    movq $88, order_args+8(%rip)
    leaq order_worker(%rip), %rdi
    leaq order_args(%rip), %rsi
    movl $100000000, %edx
    call lang_rt_task_spawn_delayed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq order_worker(%rip), %rdi
    leaq order_args+8(%rip), %rsi
    movl $20000000, %edx
    call lang_rt_task_spawn_delayed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $2, order_pos(%rip)
    jne .Lfail
    cmpq $88, order_arr+0(%rip)
    jne .Lfail
    cmpq $77, order_arr+8(%rip)
    jne .Lfail

    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail

    leaq .Lstr_order_ok(%rip), %rdi
    movl $9, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* ===================================================================== */
/* Mode t: timer handles                                                 */
/* ===================================================================== */
.Lmode_timers:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq $2, %rdi
    call lang_rt_task_scheduler_init
    testq %rax, %rax
    jnz .Lfail

    xorl %edi, %edi
    xorl %esi, %esi
    call lang_rt_timer_create
    cmpq $-22, %rax
    jne .Lfail

    /* Basic 20ms one-shot timer. */
    movq $0, timer_counter(%rip)
    leaq timer_cb(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_timer_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    call lang_rt_monotonic_ns
    movq %rax, %r13
    movq %r12, %rdi
    movl $20000000, %esi
    call lang_rt_timer_arm
    testq %rax, %rax
    jnz .Lfail
    leaq timer_counter(%rip), %rdi
    movl $1, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    call lang_rt_monotonic_ns
    subq %r13, %rax
    cmpq $15000000, %rax
    jb .Lfail
    cmpq $2000000000, %rax
    ja .Lfail
    cmpq $1, timer_counter(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_timer_destroy
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_timer_destroy
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $1000000, %esi
    call lang_rt_timer_arm
    cmpq $-22, %rax
    jne .Lfail

    /* Cancel pending; sleep past deadline; callback must not run. */
    movq $0, timer_counter(%rip)
    leaq timer_cb(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_timer_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    movl $30000000, %esi
    call lang_rt_timer_arm
    testq %rax, %rax
    jnz .Lfail
    /* destroy while armed -> -EBUSY */
    movq %r12, %rdi
    call lang_rt_timer_destroy
    cmpq $-16, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_timer_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_timer_cancel
    testq %rax, %rax
    jnz .Lfail
    movl $40000000, %edi
    call lang_rt_sleep_ns
    cmpq $0, timer_counter(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_timer_destroy
    testq %rax, %rax
    jnz .Lfail
    movq $999, %rdi
    call lang_rt_timer_cancel
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_timer_arm
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_timer_destroy
    cmpq $-22, %rax
    jne .Lfail

    /* Re-arm replaces deadline: 100ms then 5ms fires quickly. */
    movq $0, timer_counter(%rip)
    leaq timer_cb(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_timer_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    movl $100000000, %esi
    call lang_rt_timer_arm
    testq %rax, %rax
    jnz .Lfail
    call lang_rt_monotonic_ns
    movq %rax, %r13
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_timer_arm
    testq %rax, %rax
    jnz .Lfail
    leaq timer_counter(%rip), %rdi
    movl $1, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    call lang_rt_monotonic_ns
    subq %r13, %rax
    cmpq $80000000, %rax
    jae .Lfail
    movq %r12, %rdi
    call lang_rt_timer_destroy
    testq %rax, %rax
    jnz .Lfail
    movq $0, %rdi
    movl $1000000, %esi
    call lang_rt_timer_arm
    cmpq $-22, %rax
    jne .Lfail

    /* A blocking timer callback must not stall later timers.  Hold a mutex
     * so the 10ms callback parks inside lang_rt_mutex_lock, then verify the
     * 30ms callback still fires; unlock and verify the blocked one finishes.
     * The check is deterministic: the blocked callback cannot complete
     * before main unlocks. */
    movq $0, timer_counter(%rip)
    movq $0, blocked_timer_counter(%rip)
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r14
    movq %r14, block_mutex(%rip)
    movq %r14, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    leaq timer_block_cb(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_timer_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq timer_cb(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_timer_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    movq %r12, %rdi
    movl $10000000, %esi
    call lang_rt_timer_arm
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    movl $30000000, %esi
    call lang_rt_timer_arm
    testq %rax, %rax
    jnz .Lfail
    leaq timer_counter(%rip), %rdi
    movl $1, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    cmpq $0, blocked_timer_counter(%rip)
    jne .Lfail
    movq %r14, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    leaq blocked_timer_counter(%rip), %rdi
    movl $1, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    movq %r12, %rdi
    call lang_rt_timer_destroy
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_timer_destroy
    testq %rax, %rax
    jnz .Lfail
    movq %r14, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq $0, block_mutex(%rip)

    /* ABI v6 owned-timer destructor, join/timeout, and scope close. */
    movq $0, timer_dtor_counter(%rip)
    movq $0, timer_counter(%rip)
    leaq timer_cb(%rip), %rdi
    leaq timer_dtor_counter(%rip), %rsi
    leaq timer_dtor_cb(%rip), %rdx
    call lang_rt_timer_create_owned
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_timer_arm
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_timer_join_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq $0, timer_counter(%rip)
    movq %r12, %rdi
    call lang_rt_timer_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $1, timer_counter(%rip)
    jne .Lfail
    cmpq $0, timer_dtor_counter(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_timer_destroy
    testq %rax, %rax
    jnz .Lfail
    cmpq $1, timer_dtor_counter(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_timer_destroy
    cmpq $-22, %rax
    jne .Lfail
    cmpq $1, timer_dtor_counter(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_timer_close
    cmpq $-22, %rax
    jne .Lfail
    cmpq $1, timer_dtor_counter(%rip)
    jne .Lfail

    /* close joins an armed timer, runs its callback, then destroys/reclaims */
    movq $0, timer_counter(%rip)
    leaq timer_cb(%rip), %rdi
    leaq timer_dtor_counter(%rip), %rsi
    leaq timer_dtor_cb(%rip), %rdx
    call lang_rt_timer_create_owned
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_timer_arm
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_timer_close
    testq %rax, %rax
    jnz .Lfail
    cmpq $1, timer_counter(%rip)
    jne .Lfail
    cmpq $2, timer_dtor_counter(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_timer_close
    cmpq $-22, %rax
    jne .Lfail

    /* join_timeout leaves an armed timer live; cancel makes join immediate */
    leaq timer_block_cb(%rip), %rdi
    leaq timer_dtor_counter(%rip), %rsi
    leaq timer_dtor_cb(%rip), %rdx
    call lang_rt_timer_create_owned
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    movl $100000000, %esi
    call lang_rt_timer_arm
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $1000000, %esi
    call lang_rt_timer_join_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_timer_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $0, %esi
    call lang_rt_timer_join_timeout
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_timer_destroy
    testq %rax, %rax
    jnz .Lfail
    cmpq $3, timer_dtor_counter(%rip)
    jne .Lfail

    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail
    leaq .Lstr_timers_ok(%rip), %rdi
    movl $10, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* ===================================================================== */
/* Mode s: lazy default pool, shutdown timeout/drain, restart, cleanup   */
/* ===================================================================== */
.Lmode_shutdown:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /* shutdown when never started is a no-op */
    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail

    /* Lazy default pool: 4 workers, no explicit init. */
    movq $0, delayed_counter(%rip)
    leaq delayed_inc_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rax
    cmpq $4, 0(%rax)           /* default configured */
    jne .Lfail
    cmpq $4, 8(%rax)           /* 4 live worker threads */
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $1, delayed_counter(%rip)
    jne .Lfail
    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail

    /* Shutdown timeout with a blocked task; handle remains alive. */
    movq $1, %rdi
    call lang_rt_task_scheduler_init
    testq %rax, %rax
    jnz .Lfail
    movq $0, gate_ready(%rip)
    movq $0, gate_flag(%rip)
    leaq gate_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq gate_ready(%rip), %rdi
    call wait_nonzero
    testq %rax, %rax
    jz .Lfail
    movl $20000000, %edi       /* 20 ms timeout */
    call lang_rt_task_scheduler_shutdown
    cmpq $-110, %rax
    jne .Lfail
    /* pool still alive; task still running */
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rax
    cmpq $1, 8(%rax)
    jne .Lfail
    cmpq $1, 24(%rax)          /* active_tasks */
    jne .Lfail
    movq $1, gate_flag(%rip)
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail

    /* shutdown from inside a task -> -EDEADLK */
    movq $0, shutdown_result(%rip)
    leaq shutdown_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-35, shutdown_result(%rip)
    jne .Lfail
    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail

    /* Graceful infinite shutdown waits for a delayed task, then cleans up. */
    movq $1, %rdi
    call lang_rt_task_scheduler_init
    testq %rax, %rax
    jnz .Lfail
    movq $0, delayed_counter(%rip)
    leaq delayed_inc_worker(%rip), %rdi
    xorl %esi, %esi
    movl $100000000, %edx      /* 100 ms delayed task */
    call lang_rt_task_spawn_delayed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    cmpq $-110, %rax
    jne .Lfail
    movq $-1, %rdi             /* wait forever */
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail
    cmpq $1, delayed_counter(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rax
    cmpq $0, 8(%rax)
    jne .Lfail
    cmpq $0, 16(%rax)
    jne .Lfail
    cmpq $0, 24(%rax)
    jne .Lfail
    cmpq $0, 32(%rax)
    jne .Lfail
    cmpq $0, 56(%rax)
    jne .Lfail
    cmpq $1, 64(%rax)          /* one task stack created for this run */
    jne .Lfail
    cmpq $0, 72(%rax)
    jne .Lfail

    /* Restart after shutdown works; configured count persists (1). */
    leaq delayed_inc_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rax
    cmpq $1, 8(%rax)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail

    leaq .Lstr_shutdown_ok(%rip), %rdi
    movl $12, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

.Lmode_worksteal:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq $2, %rdi
    call lang_rt_task_scheduler_init
    testq %rax, %rax
    jnz .Lfail

    /* Deterministic stealing: gate task pins worker 0; round-robin
     * submission puts half of the 16 tiny tasks in worker 0's local FIFO.
     * Worker 1 must drain its own FIFO and then steal worker 0's queue while
     * the gate remains blocked.  Without stealing this times out at 8. */
    movq $0, gate_ready(%rip)
    movq $0, gate_flag(%rip)
    movq $0, steal_counter(%rip)
    leaq gate_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12            /* gate handle */
    leaq gate_ready(%rip), %rdi
    movl $1, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    xorl %r13d, %r13d
.Lws_spawn:
    cmpq $16, %r13
    jae .Lws_spawned
    leaq tiny_inc_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    leaq steal_handles(%rip), %rcx
    movq %rax, (%rcx,%r13,8)
    incq %r13
    jmp .Lws_spawn
.Lws_spawned:
    leaq steal_counter(%rip), %rdi
    movl $16, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    cmpq $0, gate_flag(%rip)   /* gate must still be blocked */
    jne .Lfail
    movq $1, gate_flag(%rip)
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    xorl %r13d, %r13d
.Lws_join:
    cmpq $16, %r13
    jae .Lws_joined
    leaq steal_handles(%rip), %rcx
    movq (%rcx,%r13,8), %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    incq %r13
    jmp .Lws_join
.Lws_joined:
    cmpq $16, steal_counter(%rip)
    jne .Lfail

    /* Performance/counter snapshot: 17 submitted/completed, drained queues,
     * exactly two stacks created (gate + tiny task concurrent) and reused. */
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rax
    cmpq $2, 0(%rax)           /* workers_configured */
    jne .Lfail
    cmpq $2, 8(%rax)           /* worker_threads */
    jne .Lfail
    cmpq $0, 16(%rax)          /* queue_depth */
    jne .Lfail
    cmpq $0, 24(%rax)          /* active_tasks */
    jne .Lfail
    cmpq $0, 32(%rax)          /* delayed_tasks */
    jne .Lfail
    cmpq $17, 40(%rax)         /* tasks_submitted */
    jne .Lfail
    cmpq $17, 48(%rax)         /* tasks_completed */
    jne .Lfail
    cmpq $2, 56(%rax)          /* task_stacks_cached */
    jne .Lfail
    cmpq $2, 64(%rax)          /* task_stacks_created */
    jne .Lfail
    cmpq $0, 72(%rax)          /* task_tcbs_cached > 0 */
    je .Lfail

    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rax
    cmpq $0, 8(%rax)           /* worker_threads gone */
    jne .Lfail
    cmpq $0, 56(%rax)          /* stack pool drained */
    jne .Lfail
    cmpq $0, 72(%rax)          /* TCB pool drained */
    jne .Lfail
    cmpq $17, 40(%rax)
    jne .Lfail
    cmpq $17, 48(%rax)
    jne .Lfail

    /* Repeat stress: 5 shutdown/restart cycles x 40 tasks, checking run
     * counters reset per start, exact completion, bounded stack reuse, and
     * clean pool drain after each shutdown. */
    movl $5, %r14d
.Lws_cycle:
    movq $0, steal_counter(%rip)
    movq $2, %rdi
    call lang_rt_task_scheduler_init
    testq %rax, %rax
    jnz .Lfail
    xorl %r13d, %r13d
.Lws_cycle_spawn:
    cmpq $40, %r13
    jae .Lws_cycle_spawned
    leaq tiny_inc_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    leaq steal_handles(%rip), %rcx
    movq %rax, (%rcx,%r13,8)
    incq %r13
    jmp .Lws_cycle_spawn
.Lws_cycle_spawned:
    xorl %r13d, %r13d
.Lws_cycle_join:
    cmpq $40, %r13
    jae .Lws_cycle_joined
    leaq steal_handles(%rip), %rcx
    movq (%rcx,%r13,8), %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    incq %r13
    jmp .Lws_cycle_join
.Lws_cycle_joined:
    cmpq $40, steal_counter(%rip)
    jne .Lfail
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rax
    cmpq $2, 8(%rax)
    jne .Lfail
    cmpq $0, 16(%rax)
    jne .Lfail
    cmpq $0, 24(%rax)
    jne .Lfail
    cmpq $40, 40(%rax)
    jne .Lfail
    cmpq $40, 48(%rax)
    jne .Lfail
    cmpq $0, 56(%rax)
    je .Lfail
    cmpq $2, 56(%rax)          /* cached stacks bounded by workers */
    ja .Lfail
    cmpq $2, 64(%rax)          /* created bounded by workers */
    ja .Lfail
    cmpq $0, 64(%rax)
    je .Lfail
    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    leaq stats_buf(%rip), %rax
    cmpq $0, 8(%rax)
    jne .Lfail
    cmpq $0, 56(%rax)
    jne .Lfail
    cmpq $0, 72(%rax)
    jne .Lfail
    cmpq $40, 40(%rax)
    jne .Lfail
    cmpq $40, 48(%rax)
    jne .Lfail
    decl %r14d
    jnz .Lws_cycle

    leaq .Lstr_worksteal_ok(%rip), %rdi
    movl $13, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess


/* ===================================================================== */
/* Mode b: blocked-pool timer/cancel/growth behavior                     */
/* ===================================================================== */
.Lmode_bounded:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /* Phase 1: dedicated timer thread fires while the only worker is
     * blocked in chan_recv (no worker polling/timed futex needed). */
    movq $1, %rdi
    call lang_rt_task_scheduler_init
    testq %rax, %rax
    jnz .Lfail
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, recv_chan(%rip)
    movq $0, recv_ready(%rip)
    movq $0, recv_result(%rip)
    leaq recv_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq recv_ready(%rip), %rdi
    movl $1, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    movl $15000000, %edi
    call lang_rt_sleep_ns       /* give worker time to park in futex */
    movq $0, timer_counter(%rip)
    leaq timer_cb(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_timer_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    movq %r13, %rdi
    movl $15000000, %esi
    call lang_rt_timer_arm
    testq %rax, %rax
    jnz .Lfail
    leaq timer_counter(%rip), %rdi
    movl $1, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    cmpq $1, timer_counter(%rip)
    jne .Lfail
    cmpq $1, recv_ready(%rip)
    jne .Lfail
    movq recv_chan(%rip), %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    movq recv_chan(%rip), %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_timer_destroy
    testq %rax, %rax
    jnz .Lfail

    /* Phase 2: cooperative cancel of a task blocked on a mutex wakes
     * promptly (targeted futex wake) and returns -ECANCELED. */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, block_mutex(%rip)
    movq $0, block_ready(%rip)
    movq $0, block_result(%rip)
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    leaq block_mutex_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq block_ready(%rip), %rdi
    movl $1, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    movl $5000000, %edi
    call lang_rt_sleep_ns
    call lang_rt_monotonic_ns
    movq %rax, %r14
    movq %r12, %rdi
    call lang_rt_task_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    cmpq $-125, %rax
    jne .Lfail
    call lang_rt_monotonic_ns
    subq %r14, %rax
    cmpq $50000000, %rax       /* < 50 ms bound (direct wake) */
    jae .Lfail
    cmpq $-125, block_result(%rip)
    jne .Lfail
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    /* Phase 3: bounded-pool blocking caveat. With 1 configured worker,
     * spawn a task that blocks on a mutex, then another runnable task;
     * the runtime grows one helper worker so the runnable task completes
     * while the first worker stays blocked. */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, block_mutex(%rip)
    movq $0, block_ready(%rip)
    movq $0, block_result(%rip)
    movq $0, grow_counter(%rip)
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    leaq block_mutex_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq block_ready(%rip), %rdi
    movl $1, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    movl $5000000, %edi
    call lang_rt_sleep_ns
    leaq grow_inc_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq grow_counter(%rip), %rdi
    movl $1, %esi
    call wait_ge
    testq %rax, %rax
    jz .Lfail
    cmpq $1, grow_counter(%rip)
    jne .Lfail
    leaq stats_buf(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    movq stats_buf+8(%rip), %rax
    cmpq $2, %rax
    jb .Lfail
    cmpq $64, %rax
    ja .Lfail
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail

    leaq .Lstr_bounded_ok(%rip), %rdi
    movl $11, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* Rendezvous channel test helpers. */
rv_recv_task:
    pushq %rbx
    movq rv_chan(%rip), %rdi
    leaq rv_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    movq %rax, rv_recv_res(%rip)
    movq $1, rv_got(%rip)
    popq %rbx
    ret
rv_close_task:
    movl $20000000, %edi
    call lang_rt_sleep_ns
    movq rv_chan(%rip), %rdi
    call lang_rt_chan_close
    ret
rv_try_recv_task:
    movq rv_chan(%rip), %rdi
    leaq rv_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_recv
    movq %rax, rv_recv_res(%rip)
    movq $1, rv_got(%rip)
    ret

.Lmode_rendezvous:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    /* capacity 0 succeeds and reports elem_size 8 for typed channel */
    xorl %edi, %edi
    movl $8, %esi
    call lang_rt_chan_create_typed
    testq %rax, %rax
    js .Lfail
    movq %rax, rv_chan(%rip)
    movq %rax, %rdi
    call lang_rt_chan_elem_size
    cmpq $8, %rax
    jne .Lfail
    movq rv_chan(%rip), %rdi
    leaq rv_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_recv
    cmpq $-11, %rax
    jne .Lfail
    movq $123, rv_val(%rip)
    movq rv_chan(%rip), %rdi
    leaq rv_val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_send
    cmpq $-11, %rax
    jne .Lfail
    /* Handoff: task receives, main send returns only after consume. */
    movq $0, rv_got(%rip)
    movq $0, rv_recv_res(%rip)
    leaq rv_recv_task(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq $456, rv_val(%rip)
    movq rv_chan(%rip), %rdi
    leaq rv_val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $1, rv_got(%rip)
    jne .Lfail
    cmpq $0, rv_recv_res(%rip)
    jne .Lfail
    cmpq $456, rv_out(%rip)
    jne .Lfail
    /* Timed send with no receiver times out and retracts cleanly. */
    movq rv_chan(%rip), %rdi
    leaq rv_val(%rip), %rsi
    movl $8, %edx
    movl $2000000, %ecx
    call lang_rt_chan_send_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq rv_chan(%rip), %rdi
    leaq rv_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_recv
    cmpq $-11, %rax
    jne .Lfail
    /* Close wakes a blocked rendezvous sender with -EPIPE. */
    movq $0, rv_val(%rip)
    leaq rv_close_task(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq rv_chan(%rip), %rdi
    leaq rv_val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    cmpq $-32, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    movq rv_chan(%rip), %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail
    leaq .Lstr_rendezvous_ok(%rip), %rdi
    movl $14, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

.section .bss
.align 8
rv_chan:           .zero 8
rv_val:            .zero 8
rv_out:            .zero 8
rv_got:            .zero 8
rv_recv_res:       .zero 8
steal_counter:     .zero 8
steal_handles:     .zero 64 * 8
gate_ready:        .zero 8
gate_flag:         .zero 8
many_counter:      .zero 8
many_slots:        .zero 800
many_handles:      .zero 800
order_pos:         .zero 8
order_args:        .zero 24
order_arr:         .zero 64
self_handle:       .zero 8
self_result:       .zero 8
ring_ready:        .zero 8
ring_done:         .zero 8
ring_handles:      .zero 24
ring_results:      .zero 24
empty_frame:       .zero 32
recv_chan:         .zero 8
recv_ready:        .zero 8
recv_result:       .zero 8
recv_out:          .zero 8
delayed_counter:   .zero 8
shutdown_result:   .zero 8
timer_counter:     .zero 8
timer_dtor_counter: .zero 8
stats_buf:         .zero 96
block_mutex:       .zero 8
blocked_timer_counter: .zero 8
block_ready:       .zero 8
block_result:      .zero 8
grow_counter:      .zero 8

.section .note.GNU-stack,"",@progbits
