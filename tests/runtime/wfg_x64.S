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

.section .bss
.align 8
m1:        .zero 8
m2:        .zero 8
cond:      .zero 8
chan:      .zero 8
ready:     .zero 8
mainres:   .zero 8
workres:   .zero 8
val:       .zero 8
out:       .zero 8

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
