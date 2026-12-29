# stress_x64.S — freestanding x86-64 race/stress and stack-guard tests
# for the ABI v5 librt (ABI v4 modes preserved).  Linked with src/runtime/librt_x64.S via raw `ld`
# (no libc, no CRT, no C compiler), driven by tests/runtime/test_librt.py.
#
# Modes:
#   R  concurrent double-join / stale-handle generation, task cancel vs
#      join race, duplicate mutex destroy, mutex destroy vs lock/unlock,
#      channel destroy vs blocked recv/send and duplicate destroy
#   G  thread stack guard-page layout and unmap-on-join via /proc/self/maps

.equ SYS_READ, 0
.equ SYS_OPEN, 2
.equ SYS_CLOSE, 3
.equ SYS_EXIT, 60

/* --------------------------------------------------------------------- */
.section .rodata

.Lstr_race_ok:
    .ascii "race-ok\n"
.Lstr_guard_ok:
    .ascii "guard-ok\n"
.Lstr_maps_before:
    .ascii "maps-before\n"
.Lstr_maps_after:
    .ascii "maps-after\n"
.Lpath_maps:
    .asciz "/proc/self/maps"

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
    cmpl $0x52, %eax           /* 'R' race/stress */
    je .Lmode_r
    cmpl $0x47, %eax           /* 'G' stack guard */
    je .Lmode_g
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

/* --------------------------------------------------------------------- */
/* Internal helpers                                                      */
/* --------------------------------------------------------------------- */

/* Wait until qword at rdi is non-zero (yielding while spinning). */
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

/* Dump /proc/self/maps to stdout via raw syscalls.  Returns 0 or -1. */
dump_maps:
    pushq %rbx
    pushq %r12
    pushq %r13
    leaq .Lpath_maps(%rip), %rdi
    xorl %esi, %esi            /* O_RDONLY */
    xorl %edx, %edx
    movl $SYS_OPEN, %eax
    syscall
    testq %rax, %rax
    js .Ldm_fail
    movq %rax, %rbx            /* fd */
.Ldm_read:
    movl $SYS_READ, %eax
    movq %rbx, %rdi
    leaq guard_buf(%rip), %rsi
    movl $32768, %edx
    syscall
    testq %rax, %rax
    js .Ldm_error
    jz .Ldm_done
    movq %rax, %r12
    movl $1, %edi
    leaq guard_buf(%rip), %rsi
    movq %r12, %rdx
    call lang_rt_write
    testq %rax, %rax
    js .Ldm_error
    jmp .Ldm_read
.Ldm_done:
    movl $SYS_CLOSE, %eax
    movq %rbx, %rdi
    syscall
    xorl %eax, %eax
    jmp .Ldm_ret
.Ldm_error:
    movl $SYS_CLOSE, %eax
    movq %rbx, %rdi
    syscall
.Ldm_fail:
    movq $-1, %rax
.Ldm_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret

/* --------------------------------------------------------------------- */
/* Worker functions                                                      */
/* --------------------------------------------------------------------- */

/* Target for concurrent double-join; exits immediately. */
race_target_worker:
    ret

/* Slow worker for stale-handle generation check. */
race_slow_worker:
    subq $8, %rsp
    leaq race_gate2(%rip), %rdi
    call wait_flag
    addq $8, %rsp
    ret

/* Concurrent joiner: all threads race to join race_join_target. */
race_joiner_worker:
    pushq %rbx
    leaq race_gate1(%rip), %rdi
    call wait_flag
    movq race_join_target(%rip), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jz .Lrj_ok
    cmpq $-22, %rax
    je .Lrj_einval
    lock addq $1, race_join_fail(%rip)
    jmp .Lrj_done
.Lrj_ok:
    lock addq $1, race_join_ok(%rip)
    jmp .Lrj_done
.Lrj_einval:
    lock addq $1, race_join_einval(%rip)
.Lrj_done:
    popq %rbx
    ret

/* Short task: yields race_task_delay times then returns. */
race_task_worker:
    pushq %rbx
    movq race_task_delay(%rip), %rbx
.Lrtw_loop:
    testq %rbx, %rbx
    jz .Lrtw_done
    call lang_rt_thread_yield
    decq %rbx
    jmp .Lrtw_loop
.Lrtw_done:
    popq %rbx
    ret

/* Canceler racing task_join from a separate OS thread. */
race_cancel_worker:
    pushq %rbx
    leaq race_cancel_gate(%rip), %rdi
    call wait_flag
    movq race_cancel_handle(%rip), %rdi
    call lang_rt_task_cancel
    movq %rax, race_cancel_result(%rip)
    popq %rbx
    ret

/* Concurrent mutex destroy racer. */
race_mutex_destroy_worker:
    pushq %rbx
    leaq race_destroy_gate(%rip), %rdi
    call wait_flag
    movq race_mutex_handle(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jz .Lrmd_ok
    cmpq $-22, %rax
    je .Lrmd_einval
    lock addq $1, race_destroy_fail(%rip)
    jmp .Lrmd_done
.Lrmd_ok:
    lock addq $1, race_destroy_ok(%rip)
    jmp .Lrmd_done
.Lrmd_einval:
    lock addq $1, race_destroy_einval(%rip)
.Lrmd_done:
    popq %rbx
    ret

/* Mutex lock/unlock loop racing destroy. */
race_mutex_locker_worker:
    pushq %rbx
    movq race_mutex_handle(%rip), %rbx
.Lrml_loop:
    movq %rbx, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jz .Lrml_locked
    cmpq $-22, %rax
    je .Lrml_done
    jmp .Lrml_fail
.Lrml_locked:
    lock addq $1, race_mutex_iters(%rip)
    call lang_rt_thread_yield
    movq %rbx, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jz .Lrml_next
    cmpq $-22, %rax
    je .Lrml_done
    jmp .Lrml_fail
.Lrml_next:
    call lang_rt_thread_yield
    movq race_mutex_iters(%rip), %rax
    cmpq $50000, %rax
    jb .Lrml_loop
.Lrml_done:
    popq %rbx
    ret
.Lrml_fail:
    lock addq $1, race_fail_flag(%rip)
    popq %rbx
    ret

/* Channel destroy racer (also used for duplicate destroy). */
race_chan_destroy_worker:
    pushq %rbx
    leaq race_chan_gate(%rip), %rdi
    call wait_flag
    movq race_chan_handle(%rip), %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jz .Lrcd_ok
    cmpq $-22, %rax
    je .Lrcd_einval
    lock addq $1, race_destroy_fail(%rip)
    jmp .Lrcd_done
.Lrcd_ok:
    lock addq $1, race_destroy_ok(%rip)
    jmp .Lrcd_done
.Lrcd_einval:
    lock addq $1, race_destroy_einval(%rip)
.Lrcd_done:
    popq %rbx
    ret

/* Blocking receiver (blocks on channel until close/destroy). */
race_chan_recv_worker:
    pushq %rbx
    movq $1, race_recv_ready(%rip)
    movq race_chan_handle(%rip), %rdi
    leaq race_recv_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    movq %rax, race_recv_result(%rip)
    popq %rbx
    ret

/* Blocking sender (blocks on full capacity-1 channel). */
race_chan_send_worker:
    pushq %rbx
    movq $1, race_send_ready(%rip)
    movq race_chan_handle(%rip), %rdi
    leaq race_send_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    movq %rax, race_send_result(%rip)
    popq %rbx
    ret

/* Guard test worker: waits on guard_flag then exits. */
guard_worker:
    subq $8, %rsp
    movq $1, guard_ready(%rip)
    leaq guard_flag(%rip), %rdi
    call wait_flag
    addq $8, %rsp
    ret

/* --------------------------------------------------------------------- */
/* Mode R: concurrency race/stress tests                                 */
/* --------------------------------------------------------------------- */
.Lmode_r:
    /* ---- 1. concurrent multi-join on one thread handle ---- */
    movq $0, race_gate1(%rip)
    movq $0, race_gate2(%rip)
    movq $0, race_join_ok(%rip)
    movq $0, race_join_einval(%rip)
    movq $0, race_join_fail(%rip)
    leaq race_target_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, race_join_target(%rip)
    movq %rax, %r13            /* old target handle */
    xorl %r12d, %r12d
.Lr_join_spawn:
    cmpq $4, %r12
    jae .Lr_join_spawned
    leaq race_joiner_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq race_r_handles(%rip), %rcx
    movq %rax, (%rcx,%r12,8)
    incq %r12
    jmp .Lr_join_spawn
.Lr_join_spawned:
    movq $1, race_gate1(%rip)
    xorl %r12d, %r12d
.Lr_join_wait:
    cmpq $4, %r12
    jae .Lr_join_waited
    leaq race_r_handles(%rip), %rcx
    movq (%rcx,%r12,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r12
    jmp .Lr_join_wait
.Lr_join_waited:
    cmpq $1, race_join_ok(%rip)
    jne .Lfail
    cmpq $3, race_join_einval(%rip)
    jne .Lfail
    cmpq $0, race_join_fail(%rip)
    jne .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    cmpq $-22, %rax
    jne .Lfail
    /* spawn a live worker (likely reuses the freed slot): generation makes
     * the stale handle a different token and join(stale) must fail. */
    leaq race_slow_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r14
    cmpq %r13, %rax
    je .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    cmpq $-22, %rax
    jne .Lfail
    movq $1, race_gate2(%rip)
    movq %r14, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail

    /* ---- 2. task cancel vs join race ---- */
    xorl %r12d, %r12d
.Lr_task_loop:
    cmpq $100, %r12
    jae .Lr_task_done
    movq $0, race_cancel_gate(%rip)
    movq $0, race_cancel_result(%rip)
    movq %r12, %rax
    andq $3, %rax
    cmpq $1, %rax
    je .Lr_task_d1
    cmpq $2, %rax
    je .Lr_task_d10
    cmpq $3, %rax
    je .Lr_task_d40
    xorl %eax, %eax
    jmp .Lr_task_setd
.Lr_task_d1:
    movl $1, %eax
    jmp .Lr_task_setd
.Lr_task_d10:
    movl $10, %eax
    jmp .Lr_task_setd
.Lr_task_d40:
    movl $40, %eax
.Lr_task_setd:
    movq %rax, race_task_delay(%rip)
    leaq race_task_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, race_cancel_handle(%rip)
    movq %rax, %r13
    leaq race_cancel_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r14
    movq $1, race_cancel_gate(%rip)
    movq %r13, %rdi
    call lang_rt_task_join
    movq %rax, %r15
    movq %r14, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    testq %r15, %r15
    jz .Lr_task_join_ok
    cmpq $-125, %r15
    jne .Lfail
.Lr_task_join_ok:
    movq race_cancel_result(%rip), %rax
    testq %rax, %rax
    jz .Lr_task_cancel_ok
    cmpq $-22, %rax
    jne .Lfail
.Lr_task_cancel_ok:
    incq %r12
    jmp .Lr_task_loop
.Lr_task_done:

    /* ---- 3. concurrent duplicate mutex destroy ---- */
    xorl %r12d, %r12d
.Lr_md_loop:
    cmpq $20, %r12
    jae .Lr_md_done
    movq $0, race_destroy_gate(%rip)
    movq $0, race_destroy_ok(%rip)
    movq $0, race_destroy_einval(%rip)
    movq $0, race_destroy_fail(%rip)
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, race_mutex_handle(%rip)
    xorl %r13d, %r13d
.Lr_md_spawn:
    cmpq $2, %r13
    jae .Lr_md_spawned
    leaq race_mutex_destroy_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq race_r_handles(%rip), %rcx
    movq %rax, (%rcx,%r13,8)
    incq %r13
    jmp .Lr_md_spawn
.Lr_md_spawned:
    movq $1, race_destroy_gate(%rip)
    xorl %r13d, %r13d
.Lr_md_join:
    cmpq $2, %r13
    jae .Lr_md_joined
    leaq race_r_handles(%rip), %rcx
    movq (%rcx,%r13,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r13
    jmp .Lr_md_join
.Lr_md_joined:
    cmpq $1, race_destroy_ok(%rip)
    jne .Lfail
    cmpq $1, race_destroy_einval(%rip)
    jne .Lfail
    cmpq $0, race_destroy_fail(%rip)
    jne .Lfail
    incq %r12
    jmp .Lr_md_loop
.Lr_md_done:

    /* ---- 4. mutex destroy vs lock/unlock race ---- */
    movq $0, race_mutex_iters(%rip)
    movq $0, race_fail_flag(%rip)
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, race_mutex_handle(%rip)
    leaq race_mutex_locker_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    movl $1000000, %r14d
.Lr_ml_wait:
    cmpq $10, race_mutex_iters(%rip)
    jae .Lr_ml_destroy
    call lang_rt_thread_yield
    decq %r14
    jnz .Lr_ml_wait
    jmp .Lfail
.Lr_ml_destroy:
    movl $1000000, %r14d
.Lr_ml_try_destroy:
    movq race_mutex_handle(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jz .Lr_ml_destroyed
    cmpq $-16, %rax
    jne .Lfail
    call lang_rt_thread_yield
    decq %r14
    jnz .Lr_ml_try_destroy
    jmp .Lfail
.Lr_ml_destroyed:
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $0, race_fail_flag(%rip)
    jne .Lfail

    /* ---- 5. channel destroy vs blocked recv + duplicate destroy ---- */
    xorl %r12d, %r12d
.Lr_cr_loop:
    cmpq $30, %r12
    jae .Lr_cr_done
    movq $0, race_chan_gate(%rip)
    movq $0, race_recv_ready(%rip)
    movq $0, race_recv_result(%rip)
    movq $0, race_destroy_ok(%rip)
    movq $0, race_destroy_einval(%rip)
    movq $0, race_destroy_fail(%rip)
    movl $4, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, race_chan_handle(%rip)
    movq %rax, %r13
    leaq race_chan_recv_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %rbx
    movl $1000000, %r14d
.Lr_cr_wait_ready:
    cmpq $0, race_recv_ready(%rip)
    jne .Lr_cr_ready
    call lang_rt_thread_yield
    decq %r14
    jnz .Lr_cr_wait_ready
    jmp .Lfail
.Lr_cr_ready:
    movl $50, %r14d
.Lr_cr_yield:
    call lang_rt_thread_yield
    decq %r14
    jnz .Lr_cr_yield
    xorl %r14d, %r14d
.Lr_cr_spawn:
    cmpq $2, %r14
    jae .Lr_cr_spawned
    leaq race_chan_destroy_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq race_r_handles(%rip), %rcx
    movq %rax, (%rcx,%r14,8)
    incq %r14
    jmp .Lr_cr_spawn
.Lr_cr_spawned:
    movq %r13, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq $1, race_chan_gate(%rip)
    xorl %r14d, %r14d
.Lr_cr_join_dest:
    cmpq $2, %r14
    jae .Lr_cr_joined_dest
    leaq race_r_handles(%rip), %rcx
    movq (%rcx,%r14,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r14
    jmp .Lr_cr_join_dest
.Lr_cr_joined_dest:
    movq %rbx, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $1, race_destroy_ok(%rip)
    jne .Lfail
    cmpq $1, race_destroy_einval(%rip)
    jne .Lfail
    cmpq $0, race_destroy_fail(%rip)
    jne .Lfail
    movq race_recv_result(%rip), %rax
    cmpq $-61, %rax
    je .Lr_cr_res_ok
    cmpq $-22, %rax
    jne .Lfail
.Lr_cr_res_ok:
    movq %r13, %rdi
    call lang_rt_chan_close
    cmpq $-22, %rax
    jne .Lfail
    movq %r13, %rdi
    call lang_rt_chan_destroy
    cmpq $-22, %rax
    jne .Lfail
    incq %r12
    jmp .Lr_cr_loop
.Lr_cr_done:

    /* ---- 6. channel destroy vs blocked send + duplicate destroy ---- */
    xorl %r12d, %r12d
.Lr_cs_loop:
    cmpq $20, %r12
    jae .Lr_cs_done
    movq $0, race_chan_gate(%rip)
    movq $0, race_send_ready(%rip)
    movq $0, race_send_result(%rip)
    movq $0, race_destroy_ok(%rip)
    movq $0, race_destroy_einval(%rip)
    movq $0, race_destroy_fail(%rip)
    movl $1, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, race_chan_handle(%rip)
    movq %rax, %r13
    movq $777, race_fill_value(%rip)
    movq %r13, %rdi
    leaq race_fill_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    leaq race_chan_send_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %rbx
    movl $1000000, %r14d
.Lr_cs_wait_ready:
    cmpq $0, race_send_ready(%rip)
    jne .Lr_cs_ready
    call lang_rt_thread_yield
    decq %r14
    jnz .Lr_cs_wait_ready
    jmp .Lfail
.Lr_cs_ready:
    movl $50, %r14d
.Lr_cs_yield:
    call lang_rt_thread_yield
    decq %r14
    jnz .Lr_cs_yield
    xorl %r14d, %r14d
.Lr_cs_spawn:
    cmpq $2, %r14
    jae .Lr_cs_spawned
    leaq race_chan_destroy_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq race_r_handles(%rip), %rcx
    movq %rax, (%rcx,%r14,8)
    incq %r14
    jmp .Lr_cs_spawn
.Lr_cs_spawned:
    movq %r13, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq $1, race_chan_gate(%rip)
    xorl %r14d, %r14d
.Lr_cs_join_dest:
    cmpq $2, %r14
    jae .Lr_cs_joined_dest
    leaq race_r_handles(%rip), %rcx
    movq (%rcx,%r14,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r14
    jmp .Lr_cs_join_dest
.Lr_cs_joined_dest:
    movq %rbx, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $1, race_destroy_ok(%rip)
    jne .Lfail
    cmpq $1, race_destroy_einval(%rip)
    jne .Lfail
    cmpq $0, race_destroy_fail(%rip)
    jne .Lfail
    movq race_send_result(%rip), %rax
    cmpq $-32, %rax
    je .Lr_cs_res_ok
    cmpq $-22, %rax
    jne .Lfail
.Lr_cs_res_ok:
    movq %r13, %rdi
    call lang_rt_chan_destroy
    cmpq $-22, %rax
    jne .Lfail
    incq %r12
    jmp .Lr_cs_loop
.Lr_cs_done:

    movl $1, %edi
    leaq .Lstr_race_ok(%rip), %rsi
    movl $8, %edx
    call lang_rt_write
    jmp .Lsuccess

/* --------------------------------------------------------------------- */
/* Mode G: stack guard page + unmap on join                              */
/* --------------------------------------------------------------------- */
.Lmode_g:
    movq $0, guard_flag(%rip)
    movq $0, guard_ready(%rip)
    leaq guard_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    movl $1000000, %r14d
.Lg_wait_ready:
    cmpq $0, guard_ready(%rip)
    jne .Lg_ready
    call lang_rt_thread_yield
    decq %r14
    jnz .Lg_wait_ready
    jmp .Lfail
.Lg_ready:
    movl $1, %edi
    leaq .Lstr_maps_before(%rip), %rsi
    movl $12, %edx
    call lang_rt_write
    call dump_maps
    testq %rax, %rax
    js .Lfail
    movq $1, guard_flag(%rip)
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    movl $1, %edi
    leaq .Lstr_maps_after(%rip), %rsi
    movl $11, %edx
    call lang_rt_write
    call dump_maps
    testq %rax, %rax
    js .Lfail
    movl $1, %edi
    leaq .Lstr_guard_ok(%rip), %rsi
    movl $9, %edx
    call lang_rt_write
    jmp .Lsuccess

/* --------------------------------------------------------------------- */
.section .bss
.align 8
race_gate1:            .zero 8
race_gate2:            .zero 8
race_join_target:      .zero 8
race_join_ok:          .zero 8
race_join_einval:      .zero 8
race_join_fail:        .zero 8
race_task_delay:       .zero 8
race_cancel_gate:      .zero 8
race_cancel_handle:    .zero 8
race_cancel_result:    .zero 8
race_mutex_handle:     .zero 8
race_mutex_iters:      .zero 8
race_destroy_gate:     .zero 8
race_destroy_ok:       .zero 8
race_destroy_einval:   .zero 8
race_destroy_fail:     .zero 8
race_fail_flag:        .zero 8
race_chan_handle:      .zero 8
race_chan_gate:        .zero 8
race_recv_ready:       .zero 8
race_recv_result:      .zero 8
race_recv_out:         .zero 8
race_send_ready:       .zero 8
race_send_result:      .zero 8
race_send_value:       .zero 8
race_fill_value:       .zero 8
guard_flag:            .zero 8
guard_ready:           .zero 8
.align 8
race_r_handles:        .zero 64
guard_buf:             .zero 32768

.section .note.GNU-stack,"",@progbits
