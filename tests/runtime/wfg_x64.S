# wfg_x64.S — freestanding x86-64 wait-for graph extension tests:
# condvar/mutex and channel/mutex cycles, plus timed-wait non-participation.
# Modes (argv[1]):
#   c  cond_wait(C, M2) + another thread waiting on M1 held by waiter
#   h  blocking chan_send on full channel while holding a mutex
#   r  blocking chan_recv on empty channel while holding a mutex
#   t  timed channel wait still returns -ETIMEDOUT and does not join graph

.equ ST_CLASSES, 24

.macro FAIL
    jmp .Lfail
.endm

.section .rodata
.Ls_cond_ok:  .ascii "wfg-cond-ok\n"
.Ls_send_ok:  .ascii "wfg-send-ok\n"
.Ls_recv_ok:  .ascii "wfg-recv-ok\n"
.Ls_timed_ok: .ascii "wfg-timed-ok\n"
.Ls_tcyc_ok:  .ascii "wfg-tcyc-ok\n"
.Ls_mrob_ok:  .ascii "mutex-robust-ok\n"

.section .bss
.align 8
m1:        .zero 8
m2:        .zero 8
cond:      .zero 8
chan:      .zero 8
ready:     .zero 8
ready2:    .zero 8
gate:      .zero 8
mainres:   .zero 8
workres:   .zero 8
workres2:  .zero 8
val:       .zero 8
out:       .zero 8
th1:       .zero 8
th2:       .zero 8
fifo_idx:  .zero 8
fifo_ord:  .zero 32

.section .text
.globl _start
.type _start, @function
_start:
    movq (%rsp), %rax
    cmpq $2, %rax
    jb .Lusage
    movq 16(%rsp), %rax
    movzbl (%rax), %eax
    cmpl $0x63, %eax           /* 'c' */
    je .Lmode_cond
    cmpl $0x68, %eax           /* 'h' */
    je .Lmode_send
    cmpl $0x72, %eax           /* 'r' */
    je .Lmode_recv
    cmpl $0x74, %eax           /* 't' */
    je .Lmode_timed
    cmpl $0x6d, %eax           /* 'm' timed cycles + multi-waiter */
    je .Lmode_tcyc
    cmpl $0x70, %eax           /* 'p' mutex robustness/poison/FIFO */
    je .Lmode_mrob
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

/* Spin/yield until qword at rdi is non-zero. */
wait_flag:
    pushq %rbx
    movq %rdi, %rbx
.Lwf_loop:
    movq (%rbx), %rax
    testq %rax, %rax
    jnz .Lwf_done
    call lang_rt_thread_yield
    jmp .Lwf_loop
.Lwf_done:
    popq %rbx
    ret

/* --- cond cycle worker: holds m1, cond_waits on cond with m2 --- */
cond_worker:
    pushq %rbx
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lcwbad
    movq m2(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lcwbad_unlock1
    movq $1, ready(%rip)
    movq cond(%rip), %rdi
    movq m2(%rip), %rsi
    call lang_rt_cond_wait
    movq %rax, workres(%rip)
    testq %rax, %rax
    jnz .Lcw_after_err
    movq m2(%rip), %rdi
    call lang_rt_mutex_unlock
.Lcw_after_err:
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    popq %rbx
    ret
.Lcwbad_unlock1:
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
.Lcwbad:
    movq $-999, workres(%rip)
    popq %rbx
    ret

.Lmode_cond:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m1(%rip)
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m2(%rip)
    call lang_rt_cond_create
    testq %rax, %rax
    js .Lfail
    movq %rax, cond(%rip)
    movq $0, ready(%rip)
    movq $0, mainres(%rip)
    movq $0, workres(%rip)
    leaq cond_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq ready(%rip), %rdi
    call wait_flag
    /* Wait until the worker has released m2 inside cond_wait. */
    movq m2(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    /* Main holds m2, which the cond waiter must re-acquire.  Another lock
     * cycle through m1 held by the cond waiter must be diagnosed. */
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    movq %rax, mainres(%rip)
    testq %rax, %rax
    jnz .Lmc_no_m1
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
.Lmc_no_m1:
    movq m2(%rip), %rdi
    call lang_rt_mutex_unlock
    movq cond(%rip), %rdi
    call lang_rt_cond_broadcast
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    /* At least one of the two waits must have reported -EDEADLK; neither
     * may report any other error and the worker must have run to completion. */
    movq mainres(%rip), %rax
    movq workres(%rip), %rcx
    cmpq $-35, %rax
    je .Lmc_seen
    cmpq $-35, %rcx
    jne .Lfail
    testq %rax, %rax
    jnz .Lfail
    testq %rcx, %rcx
    jz .Lmc_seen
    cmpq $-35, %rcx
    jne .Lfail
.Lmc_seen:
    movq mainres(%rip), %rax
    testq %rax, %rax
    jz .Lmc_main_ok
    cmpq $-35, %rax
    jne .Lfail
.Lmc_main_ok:
    movq cond(%rip), %rdi
    call lang_rt_cond_destroy
    testq %rax, %rax
    jnz .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq m2(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    leaq .Ls_cond_ok(%rip), %rdi
    movl $12, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* --- send worker: holds m1, blocks sending on full channel --- */
send_worker:
    pushq %rbx
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lsw_bad
    movq $1, ready(%rip)
    movq $0x1234, val(%rip)
    movq chan(%rip), %rdi
    leaq val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    movq %rax, workres(%rip)
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    popq %rbx
    ret
.Lsw_bad:
    movq $-999, workres(%rip)
    popq %rbx
    ret

.Lmode_send:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m1(%rip)
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, chan(%rip)
    /* Fill the capacity-1 channel. */
    movq $0x55, val(%rip)
    movq chan(%rip), %rdi
    leaq val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq $0, ready(%rip)
    movq $0, mainres(%rip)
    movq $0, workres(%rip)
    leaq send_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq ready(%rip), %rdi
    call wait_flag
    movl $20000000, %edi
    call lang_rt_sleep_ns
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    movq %rax, mainres(%rip)
    cmpq $-35, %rax
    jne .Lfail
    /* Free one slot so the blocked sender completes. */
    movq chan(%rip), %rdi
    leaq out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $0, workres(%rip)
    jne .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq chan(%rip), %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq chan(%rip), %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail
    leaq .Ls_send_ok(%rip), %rdi
    movl $12, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* --- recv worker: holds m1, blocks receiving on empty channel --- */
recv_worker:
    pushq %rbx
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lrw_bad
    movq $1, ready(%rip)
    movq chan(%rip), %rdi
    leaq out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    movq %rax, workres(%rip)
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    popq %rbx
    ret
.Lrw_bad:
    movq $-999, workres(%rip)
    popq %rbx
    ret

.Lmode_recv:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m1(%rip)
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, chan(%rip)
    movq $0, ready(%rip)
    movq $0, mainres(%rip)
    movq $0, workres(%rip)
    movq $0, out(%rip)
    leaq recv_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq ready(%rip), %rdi
    call wait_flag
    movl $20000000, %edi
    call lang_rt_sleep_ns
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    cmpq $-35, %rax
    jne .Lfail
    movq $0x77, out(%rip)
    movq chan(%rip), %rdi
    leaq out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $0, workres(%rip)
    jne .Lfail
    movq $0, out(%rip)
    movq m1(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq chan(%rip), %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq chan(%rip), %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail
    leaq .Ls_recv_ok(%rip), %rdi
    movl $12, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* --- timed worker: timed send on full channel times out --- */
timed_worker:
    pushq %rbx
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Ltw_bad
    movq $1, ready(%rip)
    movq $0x99, val(%rip)
    movq chan(%rip), %rdi
    leaq val(%rip), %rsi
    movl $8, %edx
    movl $20000000, %ecx
    call lang_rt_chan_send_timeout
    movq %rax, workres(%rip)
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    popq %rbx
    ret
.Ltw_bad:
    movq $-999, workres(%rip)
    popq %rbx
    ret

.Lmode_timed:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m1(%rip)
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, chan(%rip)
    movq $0x55, val(%rip)
    movq chan(%rip), %rdi
    leaq val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq $0, ready(%rip)
    movq $0, workres(%rip)
    leaq timed_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq ready(%rip), %rdi
    call wait_flag
    movl $5000000, %edi
    call lang_rt_sleep_ns
    /* Untimed lock must block until the timed waiter gives up, not report
     * a deadlock (timed waits do not publish wait-graph edges). */
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-110, workres(%rip)
    jne .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq chan(%rip), %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq chan(%rip), %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail
    leaq .Ls_timed_ok(%rip), %rdi
    movl $13, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* ===================================================================== */
/* Mode m: timed-wait cycles (mutex, condvar, join) + multi-waiter list  */
/* ===================================================================== */

/* Worker: holds m2, waits for ready, then timed-locks m1 (500ms). */
tcyc_mutex_worker:
    pushq %rbx
    movq m2(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Ltmw_bad
    movq $1, ready(%rip)
    leaq gate(%rip), %rdi
    call wait_flag
    movq m1(%rip), %rdi
    movl $500000000, %esi
    call lang_rt_mutex_lock_timeout
    movq %rax, workres(%rip)
    testq %rax, %rax
    jnz .Ltmw_unlock2
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
.Ltmw_unlock2:
    movq m2(%rip), %rdi
    call lang_rt_mutex_unlock
    popq %rbx
    ret
.Ltmw_bad:
    movq $-999, workres(%rip)
    popq %rbx
    ret

/* Worker: holds m1, locks m2, timed cond_wait(cond, m2, 500ms). */
tcyc_cond_worker:
    pushq %rbx
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Ltcw_bad
    movq m2(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Ltcw_u1
    movq $1, ready(%rip)
    movq cond(%rip), %rdi
    movq m2(%rip), %rsi
    movl $500000000, %edx
    call lang_rt_cond_wait_timeout
    movq %rax, workres(%rip)
    cmpq $-35, %rax
    je .Ltcw_u1
    movq m2(%rip), %rdi
    call lang_rt_mutex_unlock
.Ltcw_u1:
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    popq %rbx
    ret
.Ltcw_bad:
    movq $-999, workres(%rip)
    popq %rbx
    ret

/* Join-cycle worker 1: waits for gate, then thread_join_timeout(th2, 500ms). */
tcyc_join_w1:
    subq $8, %rsp
    movq $1, ready(%rip)
    leaq gate(%rip), %rdi
    call wait_flag
    movq th2(%rip), %rdi
    movl $500000000, %esi
    call lang_rt_thread_join_timeout
    movq %rax, workres(%rip)
    addq $8, %rsp
    ret

/* Join-cycle worker 2: waits for gate, then thread_join_timeout(th1, 500ms). */
tcyc_join_w2:
    subq $8, %rsp
    movq $1, ready2(%rip)
    leaq gate(%rip), %rdi
    call wait_flag
    movq th1(%rip), %rdi
    movl $500000000, %esi
    call lang_rt_thread_join_timeout
    movq %rax, workres2(%rip)
    addq $8, %rsp
    ret

/* Multi-waiter channel worker 2: timed send (15ms) that times out while
 * worker 1 remains parked untimed on the same channel. */
mw_chan_w2:
    subq $8, %rsp
    movq $1, ready2(%rip)
    movq $0x42, val(%rip)
    movq chan(%rip), %rdi
    leaq val(%rip), %rsi
    movl $8, %edx
    movl $15000000, %ecx
    call lang_rt_chan_send_timeout
    movq %rax, workres2(%rip)
    addq $8, %rsp
    ret

.Lmode_tcyc:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /* 1. Timed mutex cycle: both threads use 500ms timeout; cycle must be
     * detected with -EDEADLK well before 500ms. */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m1(%rip)
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m2(%rip)
    movq $0, ready(%rip)
    movq $0, gate(%rip)
    movq $0, mainres(%rip)
    movq $0, workres(%rip)
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    leaq tcyc_mutex_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq ready(%rip), %rdi
    call wait_flag
    call lang_rt_monotonic_ns
    movq %rax, %r13
    movq $1, gate(%rip)
    movq m2(%rip), %rdi
    movl $500000000, %esi
    call lang_rt_mutex_lock_timeout
    movq %rax, mainres(%rip)
    testq %rax, %rax
    jnz .Lmtc_no_m2
    movq m2(%rip), %rdi
    call lang_rt_mutex_unlock
.Lmtc_no_m2:
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    call lang_rt_monotonic_ns
    subq %r13, %rax
    cmpq $300000000, %rax      /* must not wait out the 500ms timeout */
    ja .Lfail
    movq mainres(%rip), %rax
    movq workres(%rip), %rcx
    cmpq $-35, %rax
    je .Lmtc_m1_ok
    cmpq $-35, %rcx
    jne .Lfail
.Lmtc_m1_ok:
    movq m1(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq m2(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    /* 2. Timed condvar + timed mutex cycle. */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m1(%rip)
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m2(%rip)
    call lang_rt_cond_create
    testq %rax, %rax
    js .Lfail
    movq %rax, cond(%rip)
    movq $0, ready(%rip)
    movq $0, mainres(%rip)
    movq $0, workres(%rip)
    leaq tcyc_cond_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq ready(%rip), %rdi
    call wait_flag
    movq m2(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movl $10000000, %edi
    call lang_rt_sleep_ns
    call lang_rt_monotonic_ns
    movq %rax, %r13
    movq m1(%rip), %rdi
    movl $500000000, %esi
    call lang_rt_mutex_lock_timeout
    movq %rax, mainres(%rip)
    testq %rax, %rax
    jnz .Lmtc_c_no_m1
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
.Lmtc_c_no_m1:
    movq m2(%rip), %rdi
    call lang_rt_mutex_unlock
    movq cond(%rip), %rdi
    call lang_rt_cond_broadcast
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    call lang_rt_monotonic_ns
    subq %r13, %rax
    cmpq $300000000, %rax
    ja .Lfail
    movq mainres(%rip), %rax
    movq workres(%rip), %rcx
    cmpq $-35, %rax
    je .Lmtc_c_ok
    cmpq $-35, %rcx
    jne .Lfail
.Lmtc_c_ok:
    movq cond(%rip), %rdi
    call lang_rt_cond_destroy
    testq %rax, %rax
    jnz .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq m2(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    /* 3. Timed join cycle: two threads join each other with 500ms timeout. */
    movq $0, ready(%rip)
    movq $0, ready2(%rip)
    movq $0, gate(%rip)
    movq $0, workres(%rip)
    movq $0, workres2(%rip)
    leaq tcyc_join_w1(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, th1(%rip)
    leaq tcyc_join_w2(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, th2(%rip)
    leaq ready(%rip), %rdi
    call wait_flag
    leaq ready2(%rip), %rdi
    call wait_flag
    call lang_rt_monotonic_ns
    movq %rax, %r13
    movq $1, gate(%rip)
    /* Join both from main (one may already be joined by the other -> 0 or -EINVAL). */
    movq th1(%rip), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jz .Lmtc_j1_ok
    cmpq $-22, %rax
    jne .Lfail
.Lmtc_j1_ok:
    movq th2(%rip), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jz .Lmtc_j2_ok
    cmpq $-22, %rax
    jne .Lfail
.Lmtc_j2_ok:
    call lang_rt_monotonic_ns
    subq %r13, %rax
    cmpq $300000000, %rax
    ja .Lfail
    movq workres(%rip), %rax
    movq workres2(%rip), %rcx
    cmpq $-35, %rax
    je .Lmtc_j_ok
    cmpq $-35, %rcx
    jne .Lfail
.Lmtc_j_ok:

    /* 4. Multi-waiter channel list: worker 1 holds m1 and parks untimed on
     * full channel; worker 2 parks timed (15ms) on same channel and times out;
     * worker 1's edge must remain intact so main's mutex_lock(m1) still sees -EDEADLK. */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m1(%rip)
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, chan(%rip)
    movq $0x55, val(%rip)
    movq chan(%rip), %rdi
    leaq val(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq $0, ready(%rip)
    movq $0, ready2(%rip)
    movq $0, workres(%rip)
    movq $0, workres2(%rip)
    leaq send_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq ready(%rip), %rdi
    call wait_flag
    movl $10000000, %edi
    call lang_rt_sleep_ns
    leaq mw_chan_w2(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r14
    movq %r14, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-110, workres2(%rip)
    jne .Lfail
    /* Worker 1 is still parked on chan; main locking m1 must see -EDEADLK. */
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    cmpq $-35, %rax
    jne .Lfail
    movq chan(%rip), %rdi
    leaq out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $0, workres(%rip)
    jne .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq chan(%rip), %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq chan(%rip), %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail

    leaq .Ls_tcyc_ok(%rip), %rdi
    movl $12, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* ===================================================================== */
/* Mode p: mutex poisoning (-EOWNERDEAD), owner-checked unlock, FIFO     */
/* ===================================================================== */

/* Exits while still holding m1 -> must poison m1. */
poison_owner_worker:
    subq $8, %rsp
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq $1, ready(%rip)
    leaq gate(%rip), %rdi
    call wait_flag
    addq $8, %rsp
    ret

/* Blocks on m1 waiting for owner; must wake with -EOWNERDEAD. */
poison_waiter_worker:
    subq $8, %rsp
    movq $1, ready2(%rip)
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    movq %rax, workres(%rip)
    addq $8, %rsp
    ret

/* Attempts to unlock m1 owned by another thread -> must get -EPERM (-1). */
wrong_unlock_worker:
    subq $8, %rsp
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    movq %rax, workres(%rip)
    addq $8, %rsp
    ret

/* Fair FIFO worker: arg rdi = worker id (1..3).  Sets ready, blocks on m1,
 * records its id in fifo_ord[fifo_idx++], then unlocks m1. */
fifo_worker:
    pushq %rbx
    movq %rdi, %rbx
    movq $1, ready(%rip)
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq fifo_idx(%rip), %rax
    leaq fifo_ord(%rip), %rcx
    movq %rbx, (%rcx,%rax,8)
    incq %rax
    movq %rax, fifo_idx(%rip)
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    popq %rbx
    ret

.Lmode_mrob:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /* 1. Owner-checked unlock & unlocked-mutex unlock error. */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, m1(%rip)
    movq %rax, %rdi
    call lang_rt_mutex_unlock
    cmpq $-22, %rax            /* unlocking unlocked mutex -> -EINVAL */
    jne .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq $0, workres(%rip)
    leaq wrong_unlock_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-1, workres(%rip)    /* non-owner unlock -> -EPERM */
    jne .Lfail
    /* Recursive lock checks while main still owns m1. */
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    cmpq $-35, %rax
    jne .Lfail
    movq m1(%rip), %rdi
    movl $50000000, %esi
    call lang_rt_mutex_lock_timeout
    cmpq $-35, %rax
    jne .Lfail
    movq m1(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_mutex_lock_timeout
    cmpq $-110, %rax
    jne .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_trylock
    cmpq $-16, %rax
    jne .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail

    /* 2. Owner-death poisoning (uncontended after exit) + recovery. */
    movq $0, ready(%rip)
    movq $1, gate(%rip)
    leaq poison_owner_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    cmpq $-130, %rax           /* -EOWNERDEAD */
    jne .Lfail
    movq m1(%rip), %rdi
    movl $5000000, %esi
    call lang_rt_mutex_lock_timeout
    cmpq $-130, %rax
    jne .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_trylock
    cmpq $-130, %rax
    jne .Lfail
    /* Recover by calling mutex_unlock -> clears poison. */
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail

    /* 3. Owner-death poisoning wakes a live blocked waiter with -EOWNERDEAD. */
    movq $0, ready(%rip)
    movq $0, ready2(%rip)
    movq $0, gate(%rip)
    movq $0, workres(%rip)
    leaq poison_owner_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq ready(%rip), %rdi
    call wait_flag
    leaq poison_waiter_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq ready2(%rip), %rdi
    call wait_flag
    movl $15000000, %edi
    call lang_rt_sleep_ns
    movq $1, gate(%rip)
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $-130, workres(%rip)
    jne .Lfail
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail

    /* 4. Fair FIFO handoff: 3 waiters park in order 1, 2, 3 and must acquire
     * in exact FIFO order [1, 2, 3] when main unlocks. */
    movq $0, fifo_idx(%rip)
    movq m1(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq $0, ready(%rip)
    leaq fifo_worker(%rip), %rdi
    movl $1, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq ready(%rip), %rdi
    call wait_flag
    movl $15000000, %edi
    call lang_rt_sleep_ns
    movq $0, ready(%rip)
    leaq fifo_worker(%rip), %rdi
    movl $2, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq ready(%rip), %rdi
    call wait_flag
    movl $15000000, %edi
    call lang_rt_sleep_ns
    movq $0, ready(%rip)
    leaq fifo_worker(%rip), %rdi
    movl $3, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r14
    leaq ready(%rip), %rdi
    call wait_flag
    movl $15000000, %edi
    call lang_rt_sleep_ns
    movq m1(%rip), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    movq %r14, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $3, fifo_idx(%rip)
    jne .Lfail
    leaq fifo_ord(%rip), %rcx
    cmpq $1, 0(%rcx)
    jne .Lfail
    cmpq $2, 8(%rcx)
    jne .Lfail
    cmpq $3, 16(%rcx)
    jne .Lfail

    movq m1(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    leaq .Ls_mrob_ok(%rip), %rdi
    movl $16, %esi
    call lang_rt_print_str
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess
