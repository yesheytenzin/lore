# gc_x64.S — freestanding x86-64 heap reclamation, coalescing, realloc,
# string-free (ABI v6), multithreaded heap stress and scheduler
# cancellation/sleep-growth stress.  Linked with src/runtime/librt_x64.S.
#
# Modes (argv[1]):
#   A  single-thread allocator/realloc/coalescing/string reclamation stress
#   T  multithreaded allocator + string reclamation stress
#   C  sleep-growth nested-wait avoidance + repeated cancellation latency

.equ HEAP_STATS_BYTES, 80
.equ ST_CHUNK, 0
.equ ST_LIVE, 8
.equ ST_PEAK, 16
.equ ST_ALLOC, 24
.equ ST_FREE, 32
.equ ST_REALLOC, 40
.equ ST_COALESCE, 48
.equ ST_DFREE, 56
.equ ST_CHUNKS, 64
.equ ST_RESERVED, 72

.section .rodata
.Ls_gc_ok:      .ascii "gc-ok\n"
.Ls_heapmt_ok:  .ascii "heapmt-ok\n"
.Ls_cancel_ok:  .ascii "cancel-ok\n"
.Ls_shard_ok:   .ascii "sharded-ok\n"
.Ls_ro:         .ascii "static"
.Ls_a:          .ascii "abc"
.Ls_b:          .ascii "defghij"
.Ls_fill_a:     .ascii "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
.Ls_fill_b:     .ascii "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"

.section .bss
.align 8
stats0:         .zero HEAP_STATS_BYTES
stats1:         .zero HEAP_STATS_BYTES
stats2:         .zero HEAP_STATS_BYTES
base_live:      .zero 8
gc_ptrs:        .zero 32 * 8
gc_sizes:       .zero 32 * 8
thread_fail:    .zero 8
thread_handles: .zero 8 * 8
sleep_started:  .zero 8
sleep_done:     .zero 8
grow_counter:   .zero 8
block_mutex:    .zero 8
block_ready:    .zero 8
block_result:   .zero 8
max_cancel_ns:  .zero 8
shard_chan:     .zero 8
shard_prods:    .zero 4 * 8
shard_cons:     .zero 4 * 8

.section .text
.globl _start
.type _start, @function
_start:
    movq (%rsp), %rax
    cmpq $2, %rax
    jb .Lusage
    movq 16(%rsp), %rax
    movzbl (%rax), %eax
    cmpl $0x41, %eax           /* 'A' */
    je .Lmode_gc
    cmpl $0x54, %eax           /* 'T' */
    je .Lmode_heapmt
    cmpl $0x43, %eax           /* 'C' */
    je .Lmode_cancel
    cmpl $0x53, %eax           /* 'S' sharded arenas + cross-thread free + trim */
    je .Lmode_shard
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

/* Spin (yielding) until qword at rdi is non-zero; bounded ~2M iterations.
 * Returns 1 on success, 0 on timeout. */
wait_flag_yield:
    pushq %rbx
    pushq %r12
    movq %rdi, %rbx
    movl $2000000, %r12d
.Lwfy_loop:
    movq (%rbx), %rax
    testq %rax, %rax
    jnz .Lwfy_ok
    call lang_rt_task_yield
    decq %r12
    jnz .Lwfy_loop
    xorl %eax, %eax
    jmp .Lwfy_ret
.Lwfy_ok:
    movl $1, %eax
.Lwfy_ret:
    popq %r12
    popq %rbx
    ret

/* Poll qword at rdi until >= rsi, sleeping 1 ms between checks (max ~1s). */
wait_ge_sleep:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx
    movq %rsi, %r12
    movl $1000, %r13d
.Lwgs_loop:
    movq (%rbx), %rax
    cmpq %r12, %rax
    jae .Lwgs_ok
    movl $1000000, %edi
    call lang_rt_sleep_ns
    decq %r13
    jnz .Lwgs_loop
    xorl %eax, %eax
    jmp .Lwgs_ret
.Lwgs_ok:
    movl $1, %eax
.Lwgs_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Fill rdi with rsi repetitions of 32-byte pattern at rdx, total rcx bytes.
 * Only used by the large concat test. */
fill_pattern:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    movq %rdi, %rbx
    movq %rsi, %r12
    movq %rdx, %r13
    movq %rcx, %r14
.Lfp_loop:
    testq %r14, %r14
    jz .Lfp_done
    movq %r12, %rcx
    cmpq $32, %rcx
    jbe .Lfp_copy
    movl $32, %ecx
.Lfp_copy:
    movq %rbx, %rdi
    movq %r13, %rsi
    movq %rcx, %rdx
    pushq %rcx
    call lang_rt_memcpy
    popq %rcx
    addq %rcx, %rbx
    subq %rcx, %r14
    jmp .Lfp_loop
.Lfp_done:
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* --------------------------------------------------------------------- */
/* Mode A: single-thread GC/allocator/string reclamation stress          */
/* --------------------------------------------------------------------- */
.Lmode_gc:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp

    /* Invalid heap_stats arguments. */
    xorl %edi, %edi
    movl $HEAP_STATS_BYTES, %esi
    call lang_rt_heap_stats
    cmpq $-22, %rax
    jne .Lfail
    leaq stats0(%rip), %rdi
    movl $(HEAP_STATS_BYTES - 1), %esi
    call lang_rt_heap_stats
    cmpq $-22, %rax
    jne .Lfail
    leaq stats0(%rip), %rdi
    movl $HEAP_STATS_BYTES, %esi
    call lang_rt_heap_stats
    testq %rax, %rax
    jnz .Lfail
    cmpq $0, stats0+ST_RESERVED(%rip)
    jne .Lfail
    movq stats0+ST_LIVE(%rip), %rax
    movq %rax, base_live(%rip)

    /* Coalescing: three adjacent 4096-byte blocks free into one block that
     * satisfies a 12000-byte allocation at the original address. */
    movl $4096, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r12
    movl $4096, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r13
    movl $4096, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r14
    leaq 4112(%r12), %rax
    cmpq %rax, %r13
    jne .Lfail
    leaq 8224(%r12), %rax
    cmpq %rax, %r14
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_free
    movq %r14, %rdi
    call lang_rt_free
    movq %r13, %rdi
    call lang_rt_free
    movl $12000, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    cmpq %r12, %rax
    jne .Lfail
    movb $0xa5, (%rax)
    movb $0x5a, 11999(%rax)
    cmpb $0xa5, (%rax)
    jne .Lfail
    cmpb $0x5a, 11999(%rax)
    jne .Lfail
    movq %rax, %rdi
    call lang_rt_free

    leaq stats1(%rip), %rdi
    movl $HEAP_STATS_BYTES, %esi
    call lang_rt_heap_stats
    testq %rax, %rax
    jnz .Lfail
    movq stats1+ST_COALESCE(%rip), %rax
    subq stats0+ST_COALESCE(%rip), %rax
    cmpq $2, %rax
    jb .Lfail

    /* realloc grow/shrink/zero/NULL with byte preservation. */
    movl $64, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r12
    xorl %ecx, %ecx
.Lgc_fill1:
    movb %cl, (%r12,%rcx)
    incq %rcx
    cmpq $64, %rcx
    jb .Lgc_fill1
    movq %r12, %rdi
    movl $256, %esi
    call lang_rt_realloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r13
    xorl %ecx, %ecx
.Lgc_verify_grow:
    cmpb %cl, (%r13,%rcx)
    jne .Lfail
    incq %rcx
    cmpq $64, %rcx
    jb .Lgc_verify_grow
    movb $0x77, 255(%r13)
    movq %r13, %rdi
    movl $16, %esi
    call lang_rt_realloc
    cmpq %r13, %rax
    jne .Lfail
    xorl %ecx, %ecx
.Lgc_verify_shrink:
    cmpb %cl, (%r13,%rcx)
    jne .Lfail
    incq %rcx
    cmpq $16, %rcx
    jb .Lgc_verify_shrink
    movq %r13, %rdi
    xorl %esi, %esi
    call lang_rt_realloc
    testq %rax, %rax
    jnz .Lfail
    xorl %edi, %edi
    movl $128, %esi
    call lang_rt_realloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %rdi
    call lang_rt_free

    /* Double free is safe and counted; live bytes unchanged. */
    leaq stats1(%rip), %rdi
    movl $HEAP_STATS_BYTES, %esi
    call lang_rt_heap_stats
    movq stats1+ST_LIVE(%rip), %r15
    movl $64, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_free
    movq %r12, %rdi
    call lang_rt_free
    leaq stats2(%rip), %rdi
    movl $HEAP_STATS_BYTES, %esi
    call lang_rt_heap_stats
    cmpq %r15, stats2+ST_LIVE(%rip)
    jne .Lfail
    movq stats2+ST_DFREE(%rip), %rax
    subq stats1+ST_DFREE(%rip), %rax
    cmpq $1, %rax
    jne .Lfail

    /* Mixed-size churn: 32 live slots, 3000 rounds, canaries and realloc. */
    xorl %r12d, %r12d
.Lgc_churn:
    cmpq $3000, %r12
    jae .Lgc_churn_done
    movq %r12, %r13
    andq $31, %r13
    leaq gc_ptrs(%rip), %rax
    movq (%rax,%r13,8), %r14
    leaq gc_sizes(%rip), %rax
    movq (%rax,%r13,8), %r15
    testq %r14, %r14
    jz .Lgc_churn_alloc
    movq %r13, %rbx
    imulq $7, %rbx
    addq $5, %rbx
    andq $0xff, %rbx
    cmpb %bl, (%r14)
    jne .Lfail
    movq %r14, %rax
    addq %r15, %rax
    cmpb %bl, -1(%rax)
    jne .Lfail
    testq $7, %r12
    jnz .Lgc_churn_free
    movq %r14, %rdi
    leaq 96(%r15), %rsi
    call lang_rt_realloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r14
    addq $96, %r15
    movb %bl, (%r14)
    movq %r14, %rax
    addq %r15, %rax
    movb %bl, -1(%rax)
    leaq gc_ptrs(%rip), %rax
    movq %r14, (%rax,%r13,8)
    leaq gc_sizes(%rip), %rax
    movq %r15, (%rax,%r13,8)
    jmp .Lgc_churn_next
.Lgc_churn_free:
    movq %r14, %rdi
    call lang_rt_free
    leaq gc_ptrs(%rip), %rax
    movq $0, (%rax,%r13,8)
    leaq gc_sizes(%rip), %rax
    movq $0, (%rax,%r13,8)
.Lgc_churn_alloc:
    movq %r12, %rax
    imulq $53, %rax
    movq %r13, %rcx
    imulq $17, %rcx
    addq %rcx, %rax
    xorl %edx, %edx
    movl $480, %ecx
    divq %rcx
    leaq 16(%rdx), %r15
    movq %r15, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    testq $15, %rax
    jnz .Lfail
    movq %rax, %r14
    movq %r13, %rbx
    imulq $7, %rbx
    addq $5, %rbx
    andq $0xff, %rbx
    movb %bl, (%r14)
    movq %r14, %rax
    addq %r15, %rax
    movb %bl, -1(%rax)
    leaq gc_ptrs(%rip), %rax
    movq %r14, (%rax,%r13,8)
    leaq gc_sizes(%rip), %rax
    movq %r15, (%rax,%r13,8)
.Lgc_churn_next:
    incq %r12
    jmp .Lgc_churn
.Lgc_churn_done:
    xorl %r13d, %r13d
.Lgc_free_rest:
    cmpq $32, %r13
    jae .Lgc_free_rest_done
    leaq gc_ptrs(%rip), %rax
    movq (%rax,%r13,8), %rdi
    testq %rdi, %rdi
    jz .Lgc_free_rest_next
    call lang_rt_free
.Lgc_free_rest_next:
    incq %r13
    jmp .Lgc_free_rest
.Lgc_free_rest_done:

    /* String concat -> lang_rt_str_free reclamation loop. */
    movl $2000, %r12d
.Lgc_str_loop:
    leaq .Ls_a(%rip), %rdi
    movl $3, %esi
    leaq .Ls_b(%rip), %rdx
    movl $7, %ecx
    call lang_rt_str_concat
    cmpq $10, %rdx
    jne .Lfail
    movq %rax, %r13
    cmpb $'a', (%r13)
    jne .Lfail
    cmpb $'j', 9(%r13)
    jne .Lfail
    movq %r13, %rdi
    movl $10, %esi
    call lang_rt_str_free
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    movl $10, %esi
    call lang_rt_str_free
    cmpq $-22, %rax
    jne .Lfail
    decq %r12
    jnz .Lgc_str_loop

    /* Static/rodata and interior pointers rejected without corruption. */
    leaq .Ls_ro(%rip), %rdi
    movl $6, %esi
    call lang_rt_str_free
    cmpq $-22, %rax
    jne .Lfail
    movl $64, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r12
    leaq 16(%r12), %rdi
    movl $16, %esi
    call lang_rt_str_free
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_free

    /* Large >64 KiB concat forces a multi-chunk string allocation. */
    movl $40000, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r12
    /* Fill A using fill_pattern(dst, total, pattern, total). */
    movq %r12, %rdi
    movl $40000, %esi
    leaq .Ls_fill_a(%rip), %rdx
    movl $40000, %ecx
    call fill_pattern
    movl $40000, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r13
    movq %r13, %rdi
    movl $40000, %esi
    leaq .Ls_fill_b(%rip), %rdx
    movl $40000, %ecx
    call fill_pattern
    movq %r12, %rdi
    movl $40000, %esi
    movq %r13, %rdx
    movl $40000, %ecx
    call lang_rt_str_concat
    cmpq $80000, %rdx
    jne .Lfail
    movq %rax, %r14
    cmpb $'A', (%r14)
    jne .Lfail
    cmpb $'A', 39999(%r14)
    jne .Lfail
    cmpb $'B', 40000(%r14)
    jne .Lfail
    cmpb $'B', 79999(%r14)
    jne .Lfail
    movq %r14, %rdi
    movl $80000, %esi
    call lang_rt_str_free
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_free
    movq %r13, %rdi
    call lang_rt_free

    /* Final reclamation check: all live bytes returned, stats coherent. */
    leaq stats2(%rip), %rdi
    movl $HEAP_STATS_BYTES, %esi
    call lang_rt_heap_stats
    movq base_live(%rip), %rax
    cmpq %rax, stats2+ST_LIVE(%rip)
    jne .Lfail
    movq stats2+ST_PEAK(%rip), %rax
    cmpq base_live(%rip), %rax
    jbe .Lfail
    movq stats2+ST_FREE(%rip), %rax
    cmpq stats2+ST_ALLOC(%rip), %rax
    jne .Lfail
    movq stats2+ST_CHUNKS(%rip), %rax
    cmpq $2, %rax
    jb .Lfail

    movl $1, %edi
    leaq .Ls_gc_ok(%rip), %rsi
    movl $6, %edx
    call lang_rt_write
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* --------------------------------------------------------------------- */
/* Mode T: multithreaded heap + string reclamation stress                */
/* --------------------------------------------------------------------- */
/* Worker arg rdi = thread index. */
heap_worker:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12
    movl $1200, %r13d
.Lhw_loop:
    movq %r12, %rax
    imulq $37, %rax
    movq %r13, %rcx
    imulq $53, %rcx
    addq %rcx, %rax
    xorl %edx, %edx
    movl $1024, %ecx
    divq %rcx
    leaq 16(%rdx), %r14
    movq %r14, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lhw_fail
    movq %rax, %r15
    movq %r12, %rax
    imulq $11, %rax
    addq %r13, %rax
    andq $0xff, %rax
    movb %al, (%r15)
    movq %r15, %rcx
    addq %r14, %rcx
    movb %al, -1(%rcx)
    testq $7, %r13
    jnz .Lhw_free
    movq %r15, %rdi
    leaq 64(%r14), %rsi
    call lang_rt_realloc
    testq %rax, %rax
    jz .Lhw_fail
    movq %rax, %r15
    addq $64, %r14
    movq %r12, %rax
    imulq $11, %rax
    addq %r13, %rax
    andq $0xff, %rax
    movb %al, (%r15)
    movq %r15, %rcx
    addq %r14, %rcx
    movb %al, -1(%rcx)
.Lhw_free:
    movq %r15, %rdi
    call lang_rt_free
    testq $3, %r13
    jnz .Lhw_next
    leaq .Ls_a(%rip), %rdi
    movl $3, %esi
    leaq .Ls_b(%rip), %rdx
    movl $7, %ecx
    call lang_rt_str_concat
    cmpq $10, %rdx
    jne .Lhw_fail
    movq %rax, %r15
    cmpb $'a', (%r15)
    jne .Lhw_fail
    movq %r15, %rdi
    movl $10, %esi
    call lang_rt_str_free
    testq %rax, %rax
    jnz .Lhw_fail
.Lhw_next:
    decq %r13
    jnz .Lhw_loop
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lhw_fail:
    lock incq thread_fail(%rip)
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

.Lmode_heapmt:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp
    leaq stats0(%rip), %rdi
    movl $HEAP_STATS_BYTES, %esi
    call lang_rt_heap_stats
    testq %rax, %rax
    jnz .Lfail
    movq stats0+ST_LIVE(%rip), %rax
    movq %rax, base_live(%rip)
    movq stats0+ST_ALLOC(%rip), %r15
    movq stats0+ST_DFREE(%rip), %r14
    movq $0, thread_fail(%rip)
    xorl %r12d, %r12d
.Lhm_spawn:
    cmpq $4, %r12
    jae .Lhm_join_start
    leaq heap_worker(%rip), %rdi
    movq %r12, %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq thread_handles(%rip), %rcx
    movq %rax, (%rcx,%r12,8)
    incq %r12
    jmp .Lhm_spawn
.Lhm_join_start:
    xorl %r12d, %r12d
.Lhm_join:
    cmpq $4, %r12
    jae .Lhm_joined
    leaq thread_handles(%rip), %rcx
    movq (%rcx,%r12,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r12
    jmp .Lhm_join
.Lhm_joined:
    cmpq $0, thread_fail(%rip)
    jne .Lfail
    leaq stats1(%rip), %rdi
    movl $HEAP_STATS_BYTES, %esi
    call lang_rt_heap_stats
    testq %rax, %rax
    jnz .Lfail
    movq base_live(%rip), %rax
    cmpq %rax, stats1+ST_LIVE(%rip)
    jne .Lfail
    cmpq %r14, stats1+ST_DFREE(%rip)
    jne .Lfail
    movq stats1+ST_ALLOC(%rip), %rax
    subq %r15, %rax
    cmpq $4800, %rax
    jb .Lfail
    movq stats1+ST_COALESCE(%rip), %rax
    subq stats0+ST_COALESCE(%rip), %rax
    cmpq $1, %rax
    jb .Lfail
    movl $1, %edi
    leaq .Ls_heapmt_ok(%rip), %rsi
    movl $10, %edx
    call lang_rt_write
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* --------------------------------------------------------------------- */
/* Mode C: sleep-growth + cancellation latency stress                    */
/* --------------------------------------------------------------------- */
sleep_task:
    pushq %rbx
    movq $1, sleep_started(%rip)
    movl $50000000, %edi       /* 50 ms */
    call lang_rt_sleep_ns
    movq $1, sleep_done(%rip)
    popq %rbx
    ret

inc_task:
    lock incq grow_counter(%rip)
    ret

block_mutex_task:
    pushq %rbx
    movq $1, block_ready(%rip)
    movq block_mutex(%rip), %rdi
    call lang_rt_mutex_lock
    movq %rax, block_result(%rip)
    popq %rbx
    ret

.Lmode_cancel:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp

    movl $1, %edi
    call lang_rt_task_scheduler_init
    testq %rax, %rax
    jnz .Lfail

    /* Sleep-growth: one configured worker sleeps; a second runnable task
     * must still complete via opportunistic helper-worker growth. */
    movq $0, sleep_started(%rip)
    movq $0, sleep_done(%rip)
    movq $0, grow_counter(%rip)
    leaq sleep_task(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq sleep_started(%rip), %rdi
    call wait_flag_yield
    testq %rax, %rax
    jz .Lfail
    movl $2000000, %edi        /* let the worker enter sleep_ns */
    call lang_rt_sleep_ns
    leaq inc_task(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq grow_counter(%rip), %rdi
    movl $1, %esi
    call wait_ge_sleep
    testq %rax, %rax
    jz .Lfail
    cmpq $1, grow_counter(%rip)
    jne .Lfail
    cmpq $0, sleep_done(%rip)
    jne .Lfail
    leaq stats0(%rip), %rdi
    movl $96, %esi
    call lang_rt_task_scheduler_stats
    testq %rax, %rax
    jnz .Lfail
    movq stats0+8(%rip), %rax  /* worker_threads */
    cmpq $2, %rax
    jb .Lfail
    movq %r13, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail

    /* Repeated cancellation latency on a mutex-blocked task. */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, block_mutex(%rip)
    movq %rax, %r14
    movq %r14, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq $0, max_cancel_ns(%rip)
    movl $30, %r12d
.Lgc_cancel_loop:
    movq $0, block_ready(%rip)
    movq $0, block_result(%rip)
    leaq block_mutex_task(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    leaq block_ready(%rip), %rdi
    call wait_flag_yield
    testq %rax, %rax
    jz .Lfail
    movl $500000, %edi
    call lang_rt_sleep_ns
    call lang_rt_monotonic_ns
    movq %rax, %r15
    movq %r13, %rdi
    call lang_rt_task_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_task_join
    cmpq $-125, %rax
    jne .Lfail
    cmpq $-125, block_result(%rip)
    jne .Lfail
    call lang_rt_monotonic_ns
    subq %r15, %rax
    cmpq max_cancel_ns(%rip), %rax
    jbe .Lgc_cancel_slow_skip
    movq %rax, max_cancel_ns(%rip)
.Lgc_cancel_slow_skip:
    decq %r12
    jnz .Lgc_cancel_loop
    movq max_cancel_ns(%rip), %rax
    cmpq $20000000, %rax       /* max <= 20 ms */
    ja .Lfail
    movq %r14, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r14, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    xorl %edi, %edi
    call lang_rt_task_scheduler_shutdown
    testq %rax, %rax
    jnz .Lfail
    movl $1, %edi
    leaq .Ls_cancel_ok(%rip), %rsi
    movl $10, %edx
    call lang_rt_write
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

/* --------------------------------------------------------------------- */
/* Mode S: sharded allocator arenas, cross-thread large/small free, trim */
/* --------------------------------------------------------------------- */
/* Message sent from producer to consumer: {ptr, size, tag}. */
.equ SHARD_MSG_BYTES, 24

/* Producer: arg rdi = producer id (0..3).  Allocates mixed small (64..512)
 * and large (8192..163840) blocks, realloc-grows some, writes canaries,
 * and hands them to consumers on shard_chan for cross-thread freeing. */
shard_producer:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $32, %rsp
    movq %rdi, %r12
    movl $120, %r13d
.Lsp_loop:
    /* Every 4th iteration allocates a large block (8 KiB..140 KiB); others
     * allocate small blocks (64..512 B). */
    testq $3, %r13
    jnz .Lsp_small
    movq %r13, %rax
    andq $15, %rax
    imulq $9000, %rax
    leaq 8192(%rax), %r14
    jmp .Lsp_do_alloc
.Lsp_small:
    movq %r13, %rax
    imulq $37, %rax
    xorl %edx, %edx
    movl $448, %ecx
    divq %rcx
    leaq 64(%rdx), %r14
.Lsp_do_alloc:
    movq %r14, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lsp_fail
    movq %rax, %r15
    movq %r12, %rbx
    imulq $19, %rbx
    addq %r13, %rbx
    andq $0xff, %rbx
    movb %bl, (%r15)
    movq %r15, %rcx
    addq %r14, %rcx
    movb %bl, -1(%rcx)
    /* Realloc-grow every 8th block across sizes. */
    testq $7, %r13
    jnz .Lsp_send
    movq %r15, %rdi
    leaq 4096(%r14), %rsi
    call lang_rt_realloc
    testq %rax, %rax
    jz .Lsp_fail
    movq %rax, %r15
    addq $4096, %r14
    cmpb %bl, (%r15)
    jne .Lsp_fail
    movq %r15, %rcx
    addq %r14, %rcx
    movb %bl, -1(%rcx)
.Lsp_send:
    movq %r15, 0(%rsp)
    movq %r14, 8(%rsp)
    movq %rbx, 16(%rsp)
    movq shard_chan(%rip), %rdi
    leaq 0(%rsp), %rsi
    movl $SHARD_MSG_BYTES, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lsp_fail
    decq %r13
    jnz .Lsp_loop
    addq $32, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lsp_fail:
    lock incq thread_fail(%rip)
    addq $32, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Consumer: receives {ptr, size, tag}, checks canaries, and frees across
 * arenas (including str_concat + str_free interleaved). */
shard_consumer:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $32, %rsp
.Lsc_loop:
    movq shard_chan(%rip), %rdi
    leaq 0(%rsp), %rsi
    movl $SHARD_MSG_BYTES, %edx
    call lang_rt_chan_recv
    cmpq $-61, %rax            /* -ENODATA */
    je .Lsc_done
    testq %rax, %rax
    jnz .Lsc_fail
    movq 0(%rsp), %rbx         /* ptr */
    movq 8(%rsp), %r12         /* size */
    movq 16(%rsp), %r13        /* tag */
    cmpb %r13b, (%rbx)
    jne .Lsc_fail
    movq %rbx, %rcx
    addq %r12, %rcx
    cmpb %r13b, -1(%rcx)
    jne .Lsc_fail
    /* Every 3rd message uses validated lang_rt_str_free; others lang_rt_free. */
    testq $3, %r13
    jnz .Lsc_free
    movq %rbx, %rdi
    movq %r12, %rsi
    call lang_rt_str_free
    testq %rax, %rax
    jnz .Lsc_fail
    jmp .Lsc_loop
.Lsc_free:
    movq %rbx, %rdi
    call lang_rt_free
    jmp .Lsc_loop
.Lsc_fail:
    lock incq thread_fail(%rip)
.Lsc_done:
    addq $32, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret

.Lmode_shard:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp

    /* 1. Large-block madvise(MADV_DONTNEED) trim check on arena 0. */
    movl $200000, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r12
    leaq (16 + 65536 - 1)(%r12), %r13
    andq $-65536, %r13         /* aligned interior 64 KiB granule */
    movb $0xaa, (%r13)
    movb $0xbb, 4096(%r13)
    movq %r12, %rdi
    call lang_rt_free
    movl $200000, %edi
    call lang_rt_alloc
    cmpq %r12, %rax
    jne .Lfail
    cmpb $0, (%r13)
    jne .Lfail
    cmpb $0, 4096(%r13)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_free

    /* 2. Cross-thread 4-producer / 4-consumer sharded-arena stress. */
    leaq stats0(%rip), %rdi
    movl $HEAP_STATS_BYTES, %esi
    call lang_rt_heap_stats
    testq %rax, %rax
    jnz .Lfail
    movq stats0+ST_LIVE(%rip), %rax
    movq %rax, base_live(%rip)
    movq stats0+ST_DFREE(%rip), %r14
    movq stats0+ST_CHUNKS(%rip), %r15
    movq $0, thread_fail(%rip)

    movl $32, %edi
    movl $SHARD_MSG_BYTES, %esi
    call lang_rt_chan_create_typed
    testq %rax, %rax
    js .Lfail
    movq %rax, shard_chan(%rip)

    xorl %r12d, %r12d
.Lms_spawn_cons:
    cmpq $4, %r12
    jae .Lms_spawn_prods
    leaq shard_consumer(%rip), %rdi
    movq %r12, %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq shard_cons(%rip), %rcx
    movq %rax, (%rcx,%r12,8)
    incq %r12
    jmp .Lms_spawn_cons
.Lms_spawn_prods:
    xorl %r12d, %r12d
.Lms_spawn_prods_loop:
    cmpq $4, %r12
    jae .Lms_join_prods
    leaq shard_producer(%rip), %rdi
    movq %r12, %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq shard_prods(%rip), %rcx
    movq %rax, (%rcx,%r12,8)
    incq %r12
    jmp .Lms_spawn_prods_loop
.Lms_join_prods:
    xorl %r12d, %r12d
.Lms_join_prods_loop:
    cmpq $4, %r12
    jae .Lms_close_chan
    leaq shard_prods(%rip), %rcx
    movq (%rcx,%r12,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r12
    jmp .Lms_join_prods_loop
.Lms_close_chan:
    movq shard_chan(%rip), %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    xorl %r12d, %r12d
.Lms_join_cons_loop:
    cmpq $4, %r12
    jae .Lms_destroy_chan
    leaq shard_cons(%rip), %rcx
    movq (%rcx,%r12,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r12
    jmp .Lms_join_cons_loop
.Lms_destroy_chan:
    movq shard_chan(%rip), %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail

    cmpq $0, thread_fail(%rip)
    jne .Lfail
    leaq stats1(%rip), %rdi
    movl $HEAP_STATS_BYTES, %esi
    call lang_rt_heap_stats
    testq %rax, %rax
    jnz .Lfail
    movq base_live(%rip), %rax
    cmpq %rax, stats1+ST_LIVE(%rip)
    jne .Lfail
    cmpq %r14, stats1+ST_DFREE(%rip)
    jne .Lfail
    movq stats1+ST_CHUNKS(%rip), %rax
    subq %r15, %rax
    cmpq $4, %rax              /* 4 producer arenas mapped independent chunks */
    jb .Lfail

    movl $1, %edi
    leaq .Ls_shard_ok(%rip), %rsi
    movl $11, %edx
    call lang_rt_write
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    jmp .Lsuccess

.section .note.GNU-stack,"",@progbits
