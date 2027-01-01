# wfg_arm64.S — freestanding AArch64 wait-for graph extension tests:
# condvar/mutex and channel/mutex cycles, plus timed-wait non-participation.
# Modes (argv[1]):
#   c  cond_wait(C, M2) + another thread waiting on M1 held by waiter
#   h  blocking chan_send on full channel while holding a mutex
#   r  blocking chan_recv on empty channel while holding a mutex
#   t  timed channel wait still returns -ETIMEDOUT and does not join graph

.macro LOAD_ADDR reg, sym
    adrp \reg, \sym
    add \reg, \reg, :lo12:\sym
.endm

.section .rodata
.Ls_cond_ok:  .ascii "wfg-cond-ok\n"
.Ls_send_ok:  .ascii "wfg-send-ok\n"
.Ls_recv_ok:  .ascii "wfg-recv-ok\n"
.Ls_timed_ok: .ascii "wfg-timed-ok\n"

.section .bss
.balign 8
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
.type _start, %function
_start:
    ldr x0, [sp]
    cmp x0, #2
    b.lo .Lusage
    ldr x1, [sp, #16]
    ldrb w0, [x1]
    cmp w0, #99             /* 'c' */
    b.eq .Lmode_cond
    cmp w0, #104            /* 'h' */
    b.eq .Lmode_send
    cmp w0, #114            /* 'r' */
    b.eq .Lmode_recv
    cmp w0, #116            /* 't' */
    b.eq .Lmode_timed
.Lusage:
    mov x0, #2
    bl lang_rt_exit
.Lsuccess:
    mov x0, #0
    bl lang_rt_exit
.Lfail:
    mov x0, #3
    bl lang_rt_exit

/* Spin/yield until qword at x0 is non-zero. */
wait_flag:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
.Lwf_loop:
    ldr x0, [x19]
    cbnz x0, .Lwf_done
    bl lang_rt_thread_yield
    b .Lwf_loop
.Lwf_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* --- cond cycle worker: holds m1, cond_waits on cond with m2 --- */
cond_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x19, m1
    ldr x0, [x19]
    bl lang_rt_mutex_lock
    cbnz x0, .Lcw_bad
    LOAD_ADDR x19, m2
    ldr x0, [x19]
    bl lang_rt_mutex_lock
    cbnz x0, .Lcw_bad_unlock1
    LOAD_ADDR x19, ready
    mov x1, #1
    str x1, [x19]
    LOAD_ADDR x19, cond
    ldr x0, [x19]
    LOAD_ADDR x19, m2
    ldr x1, [x19]
    bl lang_rt_cond_wait
    LOAD_ADDR x19, workres
    str x0, [x19]
    cbnz x0, .Lcw_after_err
    LOAD_ADDR x19, m2
    ldr x0, [x19]
    bl lang_rt_mutex_unlock
.Lcw_after_err:
    LOAD_ADDR x19, m1
    ldr x0, [x19]
    bl lang_rt_mutex_unlock
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lcw_bad_unlock1:
    LOAD_ADDR x19, m1
    ldr x0, [x19]
    bl lang_rt_mutex_unlock
.Lcw_bad:
    LOAD_ADDR x19, workres
    mov x1, #-999
    str x1, [x19]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.Lmode_cond:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    bl lang_rt_mutex_create
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, m1
    str x0, [x1]
    bl lang_rt_mutex_create
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, m2
    str x0, [x1]
    bl lang_rt_cond_create
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, cond
    str x0, [x1]
    LOAD_ADDR x1, ready
    str xzr, [x1]
    LOAD_ADDR x1, mainres
    str xzr, [x1]
    LOAD_ADDR x1, workres
    str xzr, [x1]
    LOAD_ADDR x0, cond_worker
    mov x1, #0
    bl lang_rt_thread_spawn
    cmp x0, #0
    b.lt .Lfail
    mov x19, x0
    LOAD_ADDR x0, ready
    bl wait_flag
    /* Wait until worker released m2 inside cond_wait. */
    LOAD_ADDR x1, m2
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    cbnz x0, .Lfail
    /* Main holds m2, which cond waiter must reacquire.  Locking m1 held by
     * the cond waiter must diagnose the cycle. */
    LOAD_ADDR x1, m1
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    LOAD_ADDR x1, mainres
    str x0, [x1]
    cbnz x0, .Lmc_no_m1
    LOAD_ADDR x1, m1
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
.Lmc_no_m1:
    LOAD_ADDR x1, m2
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    LOAD_ADDR x1, cond
    ldr x0, [x1]
    bl lang_rt_cond_broadcast
    mov x0, x19
    bl lang_rt_thread_join
    cbnz x0, .Lfail
    /* At least one wait reports -EDEADLK; neither may report another error. */
    LOAD_ADDR x1, mainres
    ldr x20, [x1]
    LOAD_ADDR x1, workres
    ldr x21, [x1]
    ldr x22, =-35
    cmp x20, x22
    b.eq .Lmc_seen
    cmp x21, x22
    b.ne .Lfail
    cbnz x20, .Lfail
.Lmc_seen:
    LOAD_ADDR x1, mainres
    ldr x0, [x1]
    cbz x0, .Lmc_main_ok
    cmp x0, x22
    b.ne .Lfail
.Lmc_main_ok:
    LOAD_ADDR x1, cond
    ldr x0, [x1]
    bl lang_rt_cond_destroy
    cbnz x0, .Lfail
    LOAD_ADDR x1, m1
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    cbnz x0, .Lfail
    LOAD_ADDR x1, m2
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    cbnz x0, .Lfail
    LOAD_ADDR x0, .Ls_cond_ok
    mov x1, #12
    bl lang_rt_print_str
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    b .Lsuccess

/* --- send worker: holds m1, blocks sending on full channel --- */
send_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x19, m1
    ldr x0, [x19]
    bl lang_rt_mutex_lock
    cbnz x0, .Lsw_bad
    LOAD_ADDR x19, ready
    mov x1, #1
    str x1, [x19]
    LOAD_ADDR x19, val
    mov x1, #0x1234
    str x1, [x19]
    LOAD_ADDR x19, chan
    ldr x0, [x19]
    LOAD_ADDR x1, val
    mov x2, #8
    bl lang_rt_chan_send
    LOAD_ADDR x19, workres
    str x0, [x19]
    LOAD_ADDR x19, m1
    ldr x0, [x19]
    bl lang_rt_mutex_unlock
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lsw_bad:
    LOAD_ADDR x19, workres
    mov x1, #-999
    str x1, [x19]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.Lmode_send:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    bl lang_rt_mutex_create
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, m1
    str x0, [x1]
    mov x0, #1
    bl lang_rt_chan_create
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, chan
    str x0, [x1]
    /* Fill the capacity-1 channel. */
    LOAD_ADDR x1, val
    mov x2, #0x55
    str x2, [x1]
    LOAD_ADDR x1, chan
    ldr x0, [x1]
    LOAD_ADDR x1, val
    mov x2, #8
    bl lang_rt_chan_send
    cbnz x0, .Lfail
    LOAD_ADDR x1, ready
    str xzr, [x1]
    LOAD_ADDR x1, mainres
    str xzr, [x1]
    LOAD_ADDR x1, workres
    str xzr, [x1]
    LOAD_ADDR x0, send_worker
    mov x1, #0
    bl lang_rt_thread_spawn
    cmp x0, #0
    b.lt .Lfail
    mov x19, x0
    LOAD_ADDR x0, ready
    bl wait_flag
    ldr x0, =20000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x1, m1
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    ldr x1, =-35
    cmp x0, x1
    b.ne .Lfail
    /* Free one slot so the blocked sender completes. */
    LOAD_ADDR x1, chan
    ldr x0, [x1]
    LOAD_ADDR x1, out
    mov x2, #8
    bl lang_rt_chan_recv
    cbnz x0, .Lfail
    mov x0, x19
    bl lang_rt_thread_join
    cbnz x0, .Lfail
    LOAD_ADDR x1, workres
    ldr x0, [x1]
    cbnz x0, .Lfail
    LOAD_ADDR x1, m1
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    cbnz x0, .Lfail
    LOAD_ADDR x1, chan
    ldr x0, [x1]
    bl lang_rt_chan_close
    cbnz x0, .Lfail
    LOAD_ADDR x1, chan
    ldr x0, [x1]
    bl lang_rt_chan_destroy
    cbnz x0, .Lfail
    LOAD_ADDR x0, .Ls_send_ok
    mov x1, #12
    bl lang_rt_print_str
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    b .Lsuccess

/* --- recv worker: holds m1, blocks receiving on empty channel --- */
recv_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x19, m1
    ldr x0, [x19]
    bl lang_rt_mutex_lock
    cbnz x0, .Lrw_bad
    LOAD_ADDR x19, ready
    mov x1, #1
    str x1, [x19]
    LOAD_ADDR x19, chan
    ldr x0, [x19]
    LOAD_ADDR x1, out
    mov x2, #8
    bl lang_rt_chan_recv
    LOAD_ADDR x19, workres
    str x0, [x19]
    LOAD_ADDR x19, m1
    ldr x0, [x19]
    bl lang_rt_mutex_unlock
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lrw_bad:
    LOAD_ADDR x19, workres
    mov x1, #-999
    str x1, [x19]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.Lmode_recv:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    bl lang_rt_mutex_create
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, m1
    str x0, [x1]
    mov x0, #1
    bl lang_rt_chan_create
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, chan
    str x0, [x1]
    LOAD_ADDR x1, ready
    str xzr, [x1]
    LOAD_ADDR x1, mainres
    str xzr, [x1]
    LOAD_ADDR x1, workres
    str xzr, [x1]
    LOAD_ADDR x1, out
    str xzr, [x1]
    LOAD_ADDR x0, recv_worker
    mov x1, #0
    bl lang_rt_thread_spawn
    cmp x0, #0
    b.lt .Lfail
    mov x19, x0
    LOAD_ADDR x0, ready
    bl wait_flag
    ldr x0, =20000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x1, m1
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    ldr x1, =-35
    cmp x0, x1
    b.ne .Lfail
    LOAD_ADDR x1, out
    mov x2, #0x77
    str x2, [x1]
    LOAD_ADDR x1, chan
    ldr x0, [x1]
    LOAD_ADDR x1, out
    mov x2, #8
    bl lang_rt_chan_send
    cbnz x0, .Lfail
    mov x0, x19
    bl lang_rt_thread_join
    cbnz x0, .Lfail
    LOAD_ADDR x1, workres
    ldr x0, [x1]
    cbnz x0, .Lfail
    LOAD_ADDR x1, m1
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    cbnz x0, .Lfail
    LOAD_ADDR x1, chan
    ldr x0, [x1]
    bl lang_rt_chan_close
    cbnz x0, .Lfail
    LOAD_ADDR x1, chan
    ldr x0, [x1]
    bl lang_rt_chan_destroy
    cbnz x0, .Lfail
    LOAD_ADDR x0, .Ls_recv_ok
    mov x1, #12
    bl lang_rt_print_str
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    b .Lsuccess

/* --- timed worker: timed send on full channel times out --- */
timed_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x19, m1
    ldr x0, [x19]
    bl lang_rt_mutex_lock
    cbnz x0, .Ltw_bad
    LOAD_ADDR x19, ready
    mov x1, #1
    str x1, [x19]
    LOAD_ADDR x19, val
    mov x1, #0x99
    str x1, [x19]
    LOAD_ADDR x19, chan
    ldr x0, [x19]
    LOAD_ADDR x1, val
    mov x2, #8
    ldr x3, =20000000
    bl lang_rt_chan_send_timeout
    LOAD_ADDR x19, workres
    str x0, [x19]
    LOAD_ADDR x19, m1
    ldr x0, [x19]
    bl lang_rt_mutex_unlock
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Ltw_bad:
    LOAD_ADDR x19, workres
    mov x1, #-999
    str x1, [x19]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.Lmode_timed:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    bl lang_rt_mutex_create
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, m1
    str x0, [x1]
    mov x0, #1
    bl lang_rt_chan_create
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, chan
    str x0, [x1]
    LOAD_ADDR x1, val
    mov x2, #0x55
    str x2, [x1]
    LOAD_ADDR x1, chan
    ldr x0, [x1]
    LOAD_ADDR x1, val
    mov x2, #8
    bl lang_rt_chan_send
    cbnz x0, .Lfail
    LOAD_ADDR x1, ready
    str xzr, [x1]
    LOAD_ADDR x1, workres
    str xzr, [x1]
    LOAD_ADDR x0, timed_worker
    mov x1, #0
    bl lang_rt_thread_spawn
    cmp x0, #0
    b.lt .Lfail
    mov x19, x0
    LOAD_ADDR x0, ready
    bl wait_flag
    ldr x0, =5000000
    bl lang_rt_sleep_ns
    /* Untimed lock must block until the timed waiter gives up, not report
     * a deadlock (timed waits do not publish wait-graph edges). */
    LOAD_ADDR x1, m1
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    cbnz x0, .Lfail
    LOAD_ADDR x1, m1
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    mov x0, x19
    bl lang_rt_thread_join
    cbnz x0, .Lfail
    LOAD_ADDR x1, workres
    ldr x0, [x1]
    ldr x1, =-110
    cmp x0, x1
    b.ne .Lfail
    LOAD_ADDR x1, m1
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    cbnz x0, .Lfail
    LOAD_ADDR x1, chan
    ldr x0, [x1]
    bl lang_rt_chan_close
    cbnz x0, .Lfail
    LOAD_ADDR x1, chan
    ldr x0, [x1]
    bl lang_rt_chan_destroy
    cbnz x0, .Lfail
    LOAD_ADDR x0, .Ls_timed_ok
    mov x1, #13
    bl lang_rt_print_str
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    b .Lsuccess
