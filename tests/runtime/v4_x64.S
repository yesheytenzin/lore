# v4_x64.S — freestanding x86-64 ABI v4 librt tests: monotonic timing,
# timed *_timeout waits, thread/task cancellation waking blocked waits,
# and the extended 65536-slot handle tables.
#
# Linked with src/runtime/librt_x64.S via raw `ld` (no libc/CRT/C).
# Modes (argv[1]):
#   t  timed primitives / *_timeout / join_timeout
#   c  cancellation of blocked mutex/cond/chan/rwlock/once/join waits
#   h  handle-table capacity > 4096 (5000 simultaneous mutexes)
#
# Build/run is driven by tests/runtime/test_librt.py.

.equ SYS_EXIT, 60
.equ SYS_RT_SIGACTION, 13
.equ SIGUSR1, 10
.equ SA_RESTORER, 0x04000000
.equ SA_RESTART, 0x10000000

.macro FAIL
    jmp .Lfail
.endm

/* --------------------------------------------------------------------- */
.section .rodata
.Lstr_timed_ok:
    .ascii "timed-ok\n"
.Lstr_cancel_ok:
    .ascii "cancel-ok\n"
.Lstr_handles_ok:
    .ascii "handles-ok\n"

/* --------------------------------------------------------------------- */
.section .text
.globl _start
.type _start, @function
_start:
    movq (%rsp), %rax
    cmpq $2, %rax
    jb .Lusage
    movq 16(%rsp), %rax
    movzbl (%rax), %eax
    cmpl $0x74, %eax           /* 't' timed */
    je .Lmode_timed
    cmpl $0x63, %eax           /* 'c' cancellation */
    je .Lmode_cancel
    cmpl $0x68, %eax           /* 'h' handles */
    je .Lmode_handles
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

/* Spin (yielding) until the qword at rdi is non-zero. */
wait_nonzero:
    pushq %rbx
    movq %rdi, %rbx
.Lwn_loop:
    movq (%rbx), %rax
    testq %rax, %rax
    jnz .Lwn_done
    call lang_rt_thread_yield
    jmp .Lwn_loop
.Lwn_done:
    popq %rbx
    ret

/* ===================================================================== */
/* Mode t: timed primitives and *_timeout entry points                   */
/* ===================================================================== */
.Lmode_timed:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14

    /* --- monotonic clock + sleep_ns --- */
    call lang_rt_monotonic_ns
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    xorl %edi, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movl $5000000, %edi        /* 5 ms */
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    call lang_rt_monotonic_ns
    testq %rax, %rax
    js .Lfail
    subq %r12, %rax
    cmpq $4000000, %rax
    jb .Lfail
    cmpq $2000000000, %rax
    ja .Lfail

    /* --- channel timed recv on empty, timed send on full --- */
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12            /* chan */
    call lang_rt_monotonic_ns
    movq %rax, %r13
    movq %r12, %rdi
    leaq t_out(%rip), %rsi
    movl $8, %edx
    movl $5000000, %ecx
    call lang_rt_chan_recv_timeout
    cmpq $-110, %rax
    jne .Lfail
    call lang_rt_monotonic_ns
    subq %r13, %rax
    cmpq $4000000, %rax
    jb .Lfail
    cmpq $2000000000, %rax
    ja .Lfail
    /* timeout_ns == 0 is an immediate attempt -> -ETIMEDOUT */
    movq %r12, %rdi
    leaq t_out(%rip), %rsi
    movl $8, %edx
    xorl %ecx, %ecx
    call lang_rt_chan_recv_timeout
    cmpq $-110, %rax
    jne .Lfail

    movq $0x1234, t_val(%rip)
    movq %r12, %rdi
    leaq t_val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq t_out(%rip), %rsi
    movl $8, %edx
    movl $5000000, %ecx
    call lang_rt_chan_recv_timeout
    testq %rax, %rax
    jnz .Lfail
    cmpq $0x1234, t_out(%rip)
    jne .Lfail

    movq $0x5678, t_val(%rip)
    movq %r12, %rdi
    leaq t_val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    call lang_rt_monotonic_ns
    movq %rax, %r13
    movq %r12, %rdi
    leaq t_val(%rip), %rsi
    movl $8, %edx
    movl $5000000, %ecx
    call lang_rt_chan_send_timeout
    cmpq $-110, %rax
    jne .Lfail
    call lang_rt_monotonic_ns
    subq %r13, %rax
    cmpq $4000000, %rax
    jb .Lfail
    cmpq $2000000000, %rax
    ja .Lfail
    movq %r12, %rdi
    leaq t_val(%rip), %rsi
    movl $8, %edx
    xorl %ecx, %ecx
    call lang_rt_chan_send_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq t_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    testq %rax, %rax
    jnz .Lfail
    cmpq $0x5678, t_out(%rip)
    jne .Lfail
    /* closed-channel errors take precedence over timeout */
    movq %r12, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq t_out(%rip), %rsi
    movl $8, %edx
    movl $5000000, %ecx
    call lang_rt_chan_recv_timeout
    cmpq $-61, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq t_val(%rip), %rsi
    movl $8, %edx
    movl $5000000, %ecx
    call lang_rt_chan_send_timeout
    cmpq $-32, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- mutex_lock_timeout --- */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %rax, c_mutex(%rip)
    /* Self-recursion with positive timeout detects cycle -> -EDEADLK;
     * zero timeout is a non-blocking poll -> -ETIMEDOUT. */
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_mutex_lock_timeout
    cmpq $-35, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_mutex_lock_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    /* Held by another thread (no cycle): times out with -ETIMEDOUT. */
    movq $0, t_gate(%rip)
    movq $0, t_ready(%rip)
    leaq t_hold_mutex_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %rbx
    leaq t_ready(%rip), %rdi
    call wait_nonzero
    call lang_rt_monotonic_ns
    movq %rax, %r13
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_mutex_lock_timeout
    cmpq $-110, %rax
    jne .Lfail
    call lang_rt_monotonic_ns
    subq %r13, %rax
    cmpq $4000000, %rax
    jb .Lfail
    cmpq $2000000000, %rax
    ja .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_mutex_lock_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq $1, t_gate(%rip)
    movq %rbx, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_mutex_lock_timeout
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq $999999, %rdi
    movl $5000000, %esi
    call lang_rt_mutex_lock_timeout
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- cond_wait_timeout (mutex re-acquired on timeout) --- */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    call lang_rt_cond_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    call lang_rt_monotonic_ns
    movq %rax, %r14
    movq %r13, %rdi
    movq %r12, %rsi
    movl $5000000, %edx
    call lang_rt_cond_wait_timeout
    cmpq $-110, %rax
    jne .Lfail
    call lang_rt_monotonic_ns
    subq %r14, %rax
    cmpq $4000000, %rax
    jb .Lfail
    cmpq $2000000000, %rax
    ja .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_trylock
    cmpq $-16, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_cond_destroy
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- rwlock timed read/write lock --- */
    call lang_rt_rwlock_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %rax, c_rw(%rip)
    /* Self-deadlock with positive timeout -> -EDEADLK; zero -> -ETIMEDOUT. */
    movq %r12, %rdi
    call lang_rt_rwlock_write_lock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_rwlock_read_lock_timeout
    cmpq $-35, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_rwlock_read_lock_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_write_unlock
    testq %rax, %rax
    jnz .Lfail
    /* Held for writing by another thread: read_lock_timeout -> -ETIMEDOUT. */
    movq $0, t_gate(%rip)
    movq $0, t_ready(%rip)
    leaq t_hold_rww_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %rbx
    leaq t_ready(%rip), %rdi
    call wait_nonzero
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_rwlock_read_lock_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_rwlock_read_lock_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq $1, t_gate(%rip)
    movq %rbx, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    /* Self-upgrade with positive timeout -> -EDEADLK; zero -> -ETIMEDOUT. */
    movq %r12, %rdi
    call lang_rt_rwlock_read_lock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_rwlock_write_lock_timeout
    cmpq $-35, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_rwlock_write_lock_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
    testq %rax, %rax
    jnz .Lfail
    /* Held for reading by another thread: write_lock_timeout -> -ETIMEDOUT. */
    movq $0, t_gate(%rip)
    movq $0, t_ready(%rip)
    leaq t_hold_rwr_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %rbx
    leaq t_ready(%rip), %rdi
    call wait_nonzero
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_rwlock_write_lock_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_rwlock_write_lock_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq $1, t_gate(%rip)
    movq %rbx, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- thread_join_timeout: timeout keeps the handle joinable --- */
    movq $0, t_gate(%rip)
    movq $0, t_ready(%rip)
    leaq t_gate_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq t_ready(%rip), %rdi
    call wait_nonzero
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_thread_join_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq $1, t_gate(%rip)
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail

    /* --- task_join_timeout --- */
    movq $0, t_gate(%rip)
    movq $0, t_ready(%rip)
    leaq t_gate_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq t_ready(%rip), %rdi
    call wait_nonzero
    movq %r12, %rdi
    movl $5000000, %esi
    call lang_rt_task_join_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq $1, t_gate(%rip)
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail

    leaq .Lstr_timed_ok(%rip), %rdi
    movl $9, %esi
    call lang_rt_print_str
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* Worker: publish ready, then block until t_gate is set. */
t_gate_worker:
    subq $8, %rsp
    movq $1, t_ready(%rip)
.Ltgw_loop:
    cmpq $0, t_gate(%rip)
    jne .Ltgw_done
    call lang_rt_thread_yield
    jmp .Ltgw_loop
.Ltgw_done:
    addq $8, %rsp
    ret

t_hold_mutex_worker:
    subq $8, %rsp
    movq c_mutex(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq $1, t_ready(%rip)
.Lthmw_loop:
    cmpq $0, t_gate(%rip)
    jne .Lthmw_done
    call lang_rt_thread_yield
    jmp .Lthmw_loop
.Lthmw_done:
    movq c_mutex(%rip), %rdi
    call lang_rt_mutex_unlock
    addq $8, %rsp
    ret

t_hold_rww_worker:
    subq $8, %rsp
    movq c_rw(%rip), %rdi
    call lang_rt_rwlock_write_lock
    testq %rax, %rax
    jnz .Lfail
    movq $1, t_ready(%rip)
.Lthrww_loop:
    cmpq $0, t_gate(%rip)
    jne .Lthrww_done
    call lang_rt_thread_yield
    jmp .Lthrww_loop
.Lthrww_done:
    movq c_rw(%rip), %rdi
    call lang_rt_rwlock_write_unlock
    addq $8, %rsp
    ret

t_hold_rwr_worker:
    subq $8, %rsp
    movq c_rw(%rip), %rdi
    call lang_rt_rwlock_read_lock
    testq %rax, %rax
    jnz .Lfail
    movq $1, t_ready(%rip)
.Lthrwr_loop:
    cmpq $0, t_gate(%rip)
    jne .Lthrwr_done
    call lang_rt_thread_yield
    jmp .Lthrwr_loop
.Lthrwr_done:
    movq c_rw(%rip), %rdi
    call lang_rt_rwlock_read_unlock
    addq $8, %rsp
    ret

/* ===================================================================== */
/* Mode c: cancellation wakes blocked futex waits                        */
/* ===================================================================== */

/* --- mutex lock cancellation --- */
c_mutex_worker:
    subq $8, %rsp
    movq $1, c_ready(%rip)
    movq c_mutex(%rip), %rdi
    call lang_rt_mutex_lock
    movq %rax, c_result(%rip)
    call lang_rt_thread_cancelled
    movq %rax, c_poll(%rip)
    addq $8, %rsp
    ret

/* --- channel recv/send cancellation --- */
c_recv_worker:
    subq $8, %rsp
    movq $1, c_ready(%rip)
    movq c_chan(%rip), %rdi
    leaq c_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    movq %rax, c_result(%rip)
    call lang_rt_thread_cancelled
    movq %rax, c_poll(%rip)
    addq $8, %rsp
    ret

c_send_worker:
    subq $8, %rsp
    movq $1, c_ready(%rip)
    movq c_chan(%rip), %rdi
    leaq c_val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    movq %rax, c_result(%rip)
    call lang_rt_thread_cancelled
    movq %rax, c_poll(%rip)
    addq $8, %rsp
    ret

/* --- cond_wait cancellation (mutex stays held on return) --- */
c_cond_worker:
    subq $8, %rsp
    movq c_mutex(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq $1, c_ready(%rip)
    movq c_cond(%rip), %rdi
    movq c_mutex(%rip), %rsi
    call lang_rt_cond_wait
    movq %rax, c_result(%rip)
    movq c_mutex(%rip), %rdi
    call lang_rt_mutex_trylock
    movq %rax, c_extra(%rip)
    movq c_mutex(%rip), %rdi
    call lang_rt_mutex_unlock
    movq %rax, c_extra2(%rip)
    addq $8, %rsp
    ret

/* --- rwlock read/write lock cancellation --- */
c_rw_read_worker:
    subq $8, %rsp
    movq $1, c_ready(%rip)
    movq c_rw(%rip), %rdi
    call lang_rt_rwlock_read_lock
    movq %rax, c_result(%rip)
    call lang_rt_thread_cancelled
    movq %rax, c_poll(%rip)
    addq $8, %rsp
    ret

c_rw_write_worker:
    subq $8, %rsp
    movq $1, c_ready(%rip)
    movq c_rw(%rip), %rdi
    call lang_rt_rwlock_write_lock
    movq %rax, c_result(%rip)
    call lang_rt_thread_cancelled
    movq %rax, c_poll(%rip)
    addq $8, %rsp
    ret

/* --- join cancellation target/joiners --- */
c_target_worker:
    subq $8, %rsp
    movq $1, c_target_ready(%rip)
.Lctw_loop:
    cmpq $0, c_target_gate(%rip)
    jne .Lctw_done
    call lang_rt_thread_yield
    jmp .Lctw_loop
.Lctw_done:
    addq $8, %rsp
    ret

c_join_worker:
    subq $8, %rsp
    movq $1, c_ready(%rip)
    movq c_target(%rip), %rdi
    call lang_rt_thread_join
    movq %rax, c_result(%rip)
    call lang_rt_thread_cancelled
    movq %rax, c_poll(%rip)
    addq $8, %rsp
    ret

c_task_join_worker:
    subq $8, %rsp
    movq $1, c_ready(%rip)
    movq c_target(%rip), %rdi
    call lang_rt_task_join
    movq %rax, c_result(%rip)
    call lang_rt_thread_cancelled
    movq %rax, c_poll(%rip)
    addq $8, %rsp
    ret

/* --- once_call wait cancellation --- */
c_once_init_fn:
    subq $8, %rsp
    movq $1, c_init_ready(%rip)
.Lcoif_loop:
    cmpq $0, c_once_gate(%rip)
    jne .Lcoif_done
    call lang_rt_thread_yield
    jmp .Lcoif_loop
.Lcoif_done:
    incq c_once_count(%rip)
    addq $8, %rsp
    ret

c_once_init_worker:
    subq $8, %rsp
    movq c_once(%rip), %rdi
    leaq c_once_init_fn(%rip), %rsi
    xorl %edx, %edx
    call lang_rt_once_call
    movq %rax, c_extra(%rip)
    addq $8, %rsp
    ret

c_once_wait_worker:
    subq $8, %rsp
    movq $1, c_ready(%rip)
    movq c_once(%rip), %rdi
    leaq c_once_init_fn(%rip), %rsi
    xorl %edx, %edx
    call lang_rt_once_call
    movq %rax, c_result(%rip)
    addq $8, %rsp
    ret

.Lmode_cancel:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14

    /* main thread starts uncancelled */
    call lang_rt_thread_cancelled
    testq %rax, %rax
    jnz .Lfail
    call lang_rt_task_cancelled
    testq %rax, %rax
    jnz .Lfail

    /* --- 1. blocked mutex_lock wakes on thread_cancel --- */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %rax, c_mutex(%rip)
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq $0, c_ready(%rip)
    movq $0, c_result(%rip)
    movq $0, c_poll(%rip)
    leaq c_mutex_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq c_ready(%rip), %rdi
    call wait_nonzero
    movl $20000000, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-125, c_result(%rip)
    jne .Lfail
    cmpq $1, c_poll(%rip)
    jne .Lfail
    movq %r13, %rdi
    call lang_rt_thread_cancel
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- 2. blocked chan_recv wakes on thread_cancel --- */
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %rax, c_chan(%rip)
    movq $0, c_ready(%rip)
    movq $0, c_result(%rip)
    movq $0, c_poll(%rip)
    leaq c_recv_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq c_ready(%rip), %rdi
    call wait_nonzero
    movl $20000000, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-125, c_result(%rip)
    jne .Lfail
    cmpq $1, c_poll(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- 3. blocked chan_send wakes on thread_cancel --- */
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %rax, c_chan(%rip)
    movq $0x1111, c_val(%rip)
    movq %r12, %rdi
    leaq c_val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq $0, c_ready(%rip)
    movq $0, c_result(%rip)
    movq $0, c_poll(%rip)
    leaq c_send_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq c_ready(%rip), %rdi
    call wait_nonzero
    movl $20000000, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-125, c_result(%rip)
    jne .Lfail
    cmpq $1, c_poll(%rip)
    jne .Lfail
    /* the original message is still queued and was not overwritten */
    movq %r12, %rdi
    leaq c_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    testq %rax, %rax
    jnz .Lfail
    cmpq $0x1111, c_out(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- 4. blocked task chan_recv wakes on task_cancel --- */
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %rax, c_chan(%rip)
    movq $0, c_ready(%rip)
    movq $0, c_result(%rip)
    movq $0, c_poll(%rip)
    leaq c_recv_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq c_ready(%rip), %rdi
    call wait_nonzero
    movl $20000000, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_task_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_task_join
    cmpq $-125, %rax
    jne .Lfail
    cmpq $-125, c_result(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- 5. blocked cond_wait wakes on cancel, mutex stays held --- */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %rax, c_mutex(%rip)
    call lang_rt_cond_create
    testq %rax, %rax
    js .Lfail
    movq %rax, c_cond(%rip)
    movq $0, c_ready(%rip)
    movq $0, c_result(%rip)
    movq $0, c_extra(%rip)
    movq $0, c_extra2(%rip)
    leaq c_cond_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq c_ready(%rip), %rdi
    call wait_nonzero
    movl $20000000, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-125, c_result(%rip)
    jne .Lfail
    cmpq $-16, c_extra(%rip)
    jne .Lfail
    cmpq $0, c_extra2(%rip)
    jne .Lfail
    movq c_cond(%rip), %rdi
    call lang_rt_cond_destroy
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- 6. blocked rwlock read/write lock cancellation --- */
    call lang_rt_rwlock_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %rax, c_rw(%rip)
    movq %r12, %rdi
    call lang_rt_rwlock_write_lock
    testq %rax, %rax
    jnz .Lfail
    movq $0, c_ready(%rip)
    movq $0, c_result(%rip)
    movq $0, c_poll(%rip)
    leaq c_rw_read_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq c_ready(%rip), %rdi
    call wait_nonzero
    movl $20000000, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-125, c_result(%rip)
    jne .Lfail
    cmpq $1, c_poll(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_write_unlock
    testq %rax, %rax
    jnz .Lfail

    movq %r12, %rdi
    call lang_rt_rwlock_read_lock
    testq %rax, %rax
    jnz .Lfail
    movq $0, c_ready(%rip)
    movq $0, c_result(%rip)
    movq $0, c_poll(%rip)
    leaq c_rw_write_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq c_ready(%rip), %rdi
    call wait_nonzero
    movl $20000000, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-125, c_result(%rip)
    jne .Lfail
    cmpq $1, c_poll(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
    testq %rax, %rax
    jnz .Lfail
    /* cancelled writer must not leave RW_WAITERS behind */
    movq %r12, %rdi
    movl $50000000, %esi
    call lang_rt_rwlock_read_lock_timeout
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- 7. blocked thread_join wakes on cancel; target stays joinable --- */
    movq $0, c_target_ready(%rip)
    movq $0, c_target_gate(%rip)
    movq $0, c_ready(%rip)
    movq $0, c_result(%rip)
    leaq c_target_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12            /* target thread */
    movq %rax, c_target(%rip)
    leaq c_target_ready(%rip), %rdi
    call wait_nonzero
    leaq c_join_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13            /* joiner thread */
    leaq c_ready(%rip), %rdi
    call wait_nonzero
    movl $20000000, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-125, c_result(%rip)
    jne .Lfail
    cmpq $1, c_poll(%rip)
    jne .Lfail
    movq $1, c_target_gate(%rip)
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail

    /* --- 8. blocked task_join wakes on task_cancel; target stays joinable --- */
    movq $0, c_target_ready(%rip)
    movq $0, c_target_gate(%rip)
    movq $0, c_ready(%rip)
    movq $0, c_result(%rip)
    leaq c_target_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12            /* target task */
    movq %rax, c_target(%rip)
    leaq c_target_ready(%rip), %rdi
    call wait_nonzero
    leaq c_task_join_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13            /* joiner task */
    leaq c_ready(%rip), %rdi
    call wait_nonzero
    movl $20000000, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_task_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_task_join
    cmpq $-125, %rax
    jne .Lfail
    cmpq $-125, c_result(%rip)
    jne .Lfail
    cmpq $1, c_poll(%rip)
    jne .Lfail
    movq $1, c_target_gate(%rip)
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail

    /* --- 9. blocked once_call wakes on cancel; init still completes once --- */
    call lang_rt_once_create
    testq %rax, %rax
    js .Lfail
    movq %rax, c_once(%rip)
    movq $0, c_init_ready(%rip)
    movq $0, c_once_gate(%rip)
    movq $0, c_ready(%rip)
    movq $0, c_result(%rip)
    movq $0, c_extra(%rip)
    movq $0, c_once_count(%rip)
    leaq c_once_init_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12            /* init thread running init */
    leaq c_init_ready(%rip), %rdi
    call wait_nonzero
    leaq c_once_wait_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13            /* waiter thread */
    leaq c_ready(%rip), %rdi
    call wait_nonzero
    movl $20000000, %edi
    call lang_rt_sleep_ns
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-125, c_result(%rip)
    jne .Lfail
    movq $1, c_once_gate(%rip)
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $0, c_extra(%rip)
    jne .Lfail
    cmpq $1, c_once_count(%rip)
    jne .Lfail
    movq c_once(%rip), %rdi
    call lang_rt_once_destroy
    testq %rax, %rax
    jnz .Lfail

    /* 8. cancellation installed the runtime SIGUSR1 handler (no SA_RESTART
     *    so blocking waits return EINTR) with an x86-64 SA_RESTORER stub. */
    movl $SIGUSR1, %edi
    xorl %esi, %esi
    leaq c_sigact(%rip), %rdx
    movl $8, %r10d
    movl $SYS_RT_SIGACTION, %eax
    syscall
    testq %rax, %rax
    js .Lfail
    movq c_sigact(%rip), %rax
    cmpq $1, %rax
    jbe .Lfail
    movq c_sigact+8(%rip), %rax
    testq $SA_RESTORER, %rax
    jz .Lfail
    testq $SA_RESTART, %rax
    jnz .Lfail

    leaq .Lstr_cancel_ok(%rip), %rdi
    movl $10, %esi
    call lang_rt_print_str
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* ===================================================================== */
/* Mode h: extended 65536-slot handle tables (> 4096 live handles)       */
/* ===================================================================== */
.Lmode_handles:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    xorl %r12d, %r12d
.Lh_create_loop:
    cmpq $5000, %r12
    jae .Lh_created
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    leaq h_handles(%rip), %rcx
    movq %rax, (%rcx,%r12,8)
    incq %r12
    jmp .Lh_create_loop
.Lh_created:
    /* spot-check locks on first and last live handles */
    leaq h_handles(%rip), %rcx
    movq (%rcx), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    leaq h_handles(%rip), %rcx
    movq (%rcx), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    leaq h_handles(%rip), %rcx
    movq 32768(%rcx), %rdi     /* index 4096 (extended slot bits) */
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    leaq h_handles(%rip), %rcx
    movq 32768(%rcx), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    leaq h_handles(%rip), %rcx
    movq 39992(%rcx), %rdi     /* index 4999 */
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    leaq h_handles(%rip), %rcx
    movq 39992(%rcx), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    xorl %r12d, %r12d
.Lh_destroy_loop:
    cmpq $5000, %r12
    jae .Lh_destroyed
    leaq h_handles(%rip), %rcx
    movq (%rcx,%r12,8), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    incq %r12
    jmp .Lh_destroy_loop
.Lh_destroyed:
    leaq h_handles(%rip), %rcx
    movq (%rcx), %rdi
    call lang_rt_mutex_lock
    cmpq $-22, %rax
    jne .Lfail
    leaq h_handles(%rip), %rcx
    movq 39992(%rcx), %rdi     /* stale extended-slot handle */
    call lang_rt_mutex_lock
    cmpq $-22, %rax
    jne .Lfail
    leaq .Lstr_handles_ok(%rip), %rdi
    movl $11, %esi
    call lang_rt_print_str
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* --------------------------------------------------------------------- */
.section .bss
.align 8
t_val:            .zero 8
t_out:            .zero 8
t_ready:          .zero 8
t_gate:           .zero 8
c_ready:          .zero 8
c_result:         .zero 8
c_poll:           .zero 8
c_extra:          .zero 8
c_extra2:         .zero 8
c_mutex:          .zero 8
c_chan:           .zero 8
c_cond:           .zero 8
c_rw:             .zero 8
c_val:            .zero 8
c_out:            .zero 8
c_target:         .zero 8
c_target_ready:   .zero 8
c_target_gate:    .zero 8
c_once:           .zero 8
c_once_count:     .zero 8
c_once_gate:      .zero 8
c_init_ready:     .zero 8
c_sigact:         .zero 32
.align 8
h_handles:        .zero 5000 * 8

.section .note.GNU-stack,"",@progbits
