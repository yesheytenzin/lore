# stress_arm64.S — freestanding AArch64 heap reclamation/coalescing/
# string-free (ABI v6) + multithreaded heap + scheduler stress.
# Run under qemu-aarch64-static; linked with src/runtime/librt_arm64.S.
# Modes: a (allocator/GC), t (multithread heap), c (sleep growth/cancel).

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

.macro LOAD_ADDR reg, sym
    adrp \reg, \sym
    add \reg, \reg, :lo12:\sym
.endm

.section .rodata
.Ls_gc_ok:      .ascii "gc-ok\n"
.Ls_heapmt_ok:  .ascii "heapmt-ok\n"
.Ls_cancel_ok:  .ascii "cancel-ok\n"
.Ls_ro:         .ascii "static"
.Ls_a:          .ascii "abc"
.Ls_b:          .ascii "defghij"
.Ls_fill_a:     .ascii "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
.Ls_fill_b:     .ascii "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"

.section .bss
.balign 8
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

.section .text
.globl _start
.type _start, %function
_start:
    mov x29, #0
    mov x30, #0
    ldr x0, [sp]
    cmp x0, #2
    b.lo .Lusage
    ldr x1, [sp, #16]
    ldrb w0, [x1]
    cmp w0, #97             /* 'a' */
    b.eq .Lmode_gc
    cmp w0, #116            /* 't' */
    b.eq .Lmode_heapmt
    cmp w0, #99             /* 'c' */
    b.eq .Lmode_cancel
.Lusage:
    mov x0, #2
    bl lang_rt_exit
.Lsuccess:
    mov x0, #0
    bl lang_rt_exit
.Lfail:
    mov x0, #3
    bl lang_rt_exit

/* Wait until qword at x0 is nonzero (yield loop, bounded).  x0 -> 1/0. */
wait_flag_yield:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    ldr x20, =500000
.Lwfy_loop:
    ldr x1, [x19]
    cbnz x1, .Lwfy_ok
    bl lang_rt_task_yield
    subs x20, x20, #1
    b.ne .Lwfy_loop
    mov x0, #0
    b .Lwfy_ret
.Lwfy_ok:
    mov x0, #1
.Lwfy_ret:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Poll qword at x0 until >= x1 with 1 ms sleeps (max ~1s). */
wait_ge_sleep:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    ldr x21, =1000
.Lwgs_loop:
    ldr x2, [x19]
    cmp x2, x20
    b.hs .Lwgs_ok
    ldr x0, =1000000
    bl lang_rt_sleep_ns
    subs x21, x21, #1
    b.ne .Lwgs_loop
    mov x0, #0
    b .Lwgs_ret
.Lwgs_ok:
    mov x0, #1
.Lwgs_ret:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Fill x0 for x1 bytes with 32-byte pattern at x2 repeating. */
fill_pattern:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
.Lfp_loop:
    cbz x20, .Lfp_done
    mov x22, #32
    cmp x20, x22
    csel x22, x20, x22, lo
    mov x0, x19
    mov x1, x21
    mov x2, x22
    bl lang_rt_memcpy
    add x19, x19, x22
    sub x20, x20, x22
    b .Lfp_loop
.Lfp_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* --------------------------------------------------------------------- */
.Lmode_gc:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!

    /* Invalid args and baseline stats. */
    mov x0, #0
    mov x1, #HEAP_STATS_BYTES
    bl lang_rt_heap_stats
    mov x1, #-22
    cmp x0, x1
    b.ne .Lfail
    LOAD_ADDR x0, stats0
    mov x1, #(HEAP_STATS_BYTES - 1)
    bl lang_rt_heap_stats
    mov x1, #-22
    cmp x0, x1
    b.ne .Lfail
    LOAD_ADDR x0, stats0
    mov x1, #HEAP_STATS_BYTES
    bl lang_rt_heap_stats
    cbnz x0, .Lfail
    LOAD_ADDR x1, stats0
    ldr x0, [x1, #ST_RESERVED]
    cbnz x0, .Lfail
    ldr x0, [x1, #ST_LIVE]
    LOAD_ADDR x2, base_live
    str x0, [x2]

    /* Coalescing: 3x4096 adjacent -> free all -> alloc 12000 at c0. */
    mov x0, #4096
    bl lang_rt_alloc
    cbz x0, .Lfail
    mov x19, x0
    mov x0, #4096
    bl lang_rt_alloc
    cbz x0, .Lfail
    mov x20, x0
    mov x0, #4096
    bl lang_rt_alloc
    cbz x0, .Lfail
    mov x21, x0
    ldr x1, =4112
    add x1, x19, x1
    cmp x20, x1
    b.ne .Lfail
    ldr x1, =8224
    add x1, x19, x1
    cmp x21, x1
    b.ne .Lfail
    mov x0, x19
    bl lang_rt_free
    mov x0, x21
    bl lang_rt_free
    mov x0, x20
    bl lang_rt_free
    ldr x0, =12000
    bl lang_rt_alloc
    cbz x0, .Lfail
    cmp x0, x19
    b.ne .Lfail
    mov w1, #0xa5
    strb w1, [x0]
    mov w2, #0x5a
    ldr x4, =11999
    add x4, x0, x4
    strb w2, [x4]
    ldrb w3, [x0]
    cmp w3, w1
    b.ne .Lfail
    ldrb w3, [x4]
    cmp w3, w2
    b.ne .Lfail
    bl lang_rt_free

    LOAD_ADDR x0, stats0
    mov x1, #HEAP_STATS_BYTES
    bl lang_rt_heap_stats
    cbnz x0, .Lfail
    LOAD_ADDR x2, stats1
    LOAD_ADDR x0, stats0
    ldr x1, [x0, #ST_COALESCE]
    ldr x3, [x2, #ST_COALESCE]
    sub x3, x3, x1
    cmp x3, #2
    b.lo .Lfail

    /* realloc grow/shrink/zero/NULL preservation. */
    mov x0, #64
    bl lang_rt_alloc
    cbz x0, .Lfail
    mov x19, x0
    mov x9, #0
.Lg_fill1:
    strb w9, [x19, x9]
    add x9, x9, #1
    cmp x9, #64
    b.lo .Lg_fill1
    mov x0, x19
    mov x1, #256
    bl lang_rt_realloc
    cbz x0, .Lfail
    mov x20, x0
    mov x9, #0
.Lg_vgrow:
    ldrb w10, [x20, x9]
    cmp w10, w9
    b.ne .Lfail
    add x9, x9, #1
    cmp x9, #64
    b.lo .Lg_vgrow
    mov x0, x20
    mov x1, #16
    bl lang_rt_realloc
    cmp x0, x20
    b.ne .Lfail
    mov x9, #0
.Lg_vshrink:
    ldrb w10, [x20, x9]
    cmp w10, w9
    b.ne .Lfail
    add x9, x9, #1
    cmp x9, #16
    b.lo .Lg_vshrink
    mov x0, x20
    mov x1, #0
    bl lang_rt_realloc
    cbnz x0, .Lfail
    mov x0, #0
    mov x1, #128
    bl lang_rt_realloc
    cbz x0, .Lfail
    bl lang_rt_free

    /* Double free safety + stats. */
    LOAD_ADDR x0, stats1
    mov x1, #HEAP_STATS_BYTES
    bl lang_rt_heap_stats
    LOAD_ADDR x0, stats1
    ldr x24, [x0, #ST_LIVE]     /* live snapshot */
    ldr x25, [x0, #ST_DFREE]    /* dfree snapshot */
    mov x0, #64
    bl lang_rt_alloc
    cbz x0, .Lfail
    mov x19, x0
    bl lang_rt_free
    mov x0, x19
    bl lang_rt_free
    LOAD_ADDR x0, stats2
    mov x1, #HEAP_STATS_BYTES
    bl lang_rt_heap_stats
    LOAD_ADDR x0, stats2
    ldr x1, [x0, #ST_LIVE]
    cmp x1, x24
    b.ne .Lfail
    ldr x1, [x0, #ST_DFREE]
    sub x1, x1, x25
    cmp x1, #1
    b.ne .Lfail

    /* Mixed-size churn 1500 rounds x 32 slots. */
    mov x19, #0                 /* round */
.Lg_churn:
    cmp x19, #1500
    b.hs .Lg_churn_done
    and x20, x19, #31           /* idx */
    LOAD_ADDR x0, gc_ptrs
    ldr x21, [x0, x20, lsl #3]  /* ptr */
    LOAD_ADDR x0, gc_sizes
    ldr x22, [x0, x20, lsl #3]  /* size */
    cbz x21, .Lg_churn_alloc
    mov x23, x20
    mov x1, #7
    mul x23, x23, x1
    add x23, x23, #5
    and x23, x23, #0xff
    ldrb w2, [x21]
    cmp w2, w23
    b.ne .Lfail
    add x3, x21, x22
    ldrb w2, [x3, #-1]
    cmp w2, w23
    b.ne .Lfail
    tst x19, #7
    b.ne .Lg_churn_free
    mov x0, x21
    add x1, x22, #96
    bl lang_rt_realloc
    cbz x0, .Lfail
    mov x21, x0
    add x22, x22, #96
    mov w2, w23
    strb w2, [x21]
    add x3, x21, x22
    strb w2, [x3, #-1]
    LOAD_ADDR x0, gc_ptrs
    str x21, [x0, x20, lsl #3]
    LOAD_ADDR x0, gc_sizes
    str x22, [x0, x20, lsl #3]
    b .Lg_churn_next
.Lg_churn_free:
    mov x0, x21
    bl lang_rt_free
    LOAD_ADDR x0, gc_ptrs
    str xzr, [x0, x20, lsl #3]
    LOAD_ADDR x0, gc_sizes
    str xzr, [x0, x20, lsl #3]
.Lg_churn_alloc:
    mov x1, #53
    mul x2, x19, x1
    mov x1, #17
    mul x3, x20, x1
    add x2, x2, x3
    and x2, x2, #511
    add x22, x2, #16
    mov x0, x22
    bl lang_rt_alloc
    cbz x0, .Lfail
    tst x0, #15
    b.ne .Lfail
    mov x21, x0
    mov x23, x20
    mov x1, #7
    mul x23, x23, x1
    add x23, x23, #5
    and x23, x23, #0xff
    strb w23, [x21]
    add x3, x21, x22
    strb w23, [x3, #-1]
    LOAD_ADDR x0, gc_ptrs
    str x21, [x0, x20, lsl #3]
    LOAD_ADDR x0, gc_sizes
    str x22, [x0, x20, lsl #3]
.Lg_churn_next:
    add x19, x19, #1
    b .Lg_churn
.Lg_churn_done:
    mov x19, #0
.Lg_free_rest:
    cmp x19, #32
    b.hs .Lg_free_rest_done
    LOAD_ADDR x0, gc_ptrs
    ldr x0, [x0, x19, lsl #3]
    cbz x0, .Lg_free_rest_next
    bl lang_rt_free
.Lg_free_rest_next:
    add x19, x19, #1
    b .Lg_free_rest
.Lg_free_rest_done:

    /* String concat -> str_free reclamation loop. */
    mov x19, #500
.Lg_str_loop:
    LOAD_ADDR x0, .Ls_a
    mov x1, #3
    LOAD_ADDR x2, .Ls_b
    mov x3, #7
    bl lang_rt_str_concat
    cmp x1, #10
    b.ne .Lfail
    mov x20, x0
    ldrb w1, [x20]
    cmp w1, #97
    b.ne .Lfail
    ldrb w1, [x20, #9]
    cmp w1, #106
    b.ne .Lfail
    mov x0, x20
    mov x1, #10
    bl lang_rt_str_free
    cbnz x0, .Lfail
    mov x0, x20
    mov x1, #10
    bl lang_rt_str_free
    mov x1, #-22
    cmp x0, x1
    b.ne .Lfail
    subs x19, x19, #1
    b.ne .Lg_str_loop

    /* Static and interior pointers rejected. */
    LOAD_ADDR x0, .Ls_ro
    mov x1, #6
    bl lang_rt_str_free
    mov x1, #-22
    cmp x0, x1
    b.ne .Lfail
    mov x0, #64
    bl lang_rt_alloc
    cbz x0, .Lfail
    mov x19, x0
    add x0, x19, #16
    mov x1, #16
    bl lang_rt_str_free
    mov x1, #-22
    cmp x0, x1
    b.ne .Lfail
    mov x0, x19
    bl lang_rt_free

    /* Large >64 KiB concat forces multi-chunk allocation. */
    ldr x0, =40000
    bl lang_rt_alloc
    cbz x0, .Lfail
    mov x19, x0
    ldr x1, =40000
    LOAD_ADDR x2, .Ls_fill_a
    mov x0, x19
    bl fill_pattern
    ldr x0, =40000
    bl lang_rt_alloc
    cbz x0, .Lfail
    mov x20, x0
    ldr x1, =40000
    LOAD_ADDR x2, .Ls_fill_b
    mov x0, x20
    bl fill_pattern
    mov x0, x19
    ldr x1, =40000
    mov x2, x20
    ldr x3, =40000
    bl lang_rt_str_concat
    mov x21, x0
    mov x22, x1
    ldr x2, =80000
    cmp x22, x2
    b.ne .Lfail
    ldrb w1, [x21]
    cmp w1, #65             /* 'A' */
    b.ne .Lfail
    ldr x2, =39999
    add x3, x21, x2
    ldrb w1, [x3]
    cmp w1, #65
    b.ne .Lfail
    ldr x4, =40000
    add x3, x21, x4
    ldrb w1, [x3]
    cmp w1, #66             /* 'B' */
    b.ne .Lfail
    ldr x2, =79999
    add x3, x21, x2
    ldrb w1, [x3]
    cmp w1, #66
    b.ne .Lfail
    mov x0, x21
    mov x1, x22
    bl lang_rt_str_free
    cbnz x0, .Lfail
    mov x0, x19
    bl lang_rt_free
    mov x0, x20
    bl lang_rt_free

    /* Final stats: all live reclaimed, alloc/free balanced. */
    LOAD_ADDR x0, stats2
    mov x1, #HEAP_STATS_BYTES
    bl lang_rt_heap_stats
    cbnz x0, .Lfail
    LOAD_ADDR x2, stats2
    ldr x1, [x2, #ST_LIVE]
    LOAD_ADDR x3, base_live
    ldr x0, [x3]
    cmp x1, x0
    b.ne .Lfail
    ldr x1, [x2, #ST_PEAK]
    cmp x1, x0
    b.ls .Lfail
    ldr x1, [x2, #ST_ALLOC]
    ldr x3, [x2, #ST_FREE]
    cmp x1, x3
    b.ne .Lfail
    ldr x1, [x2, #ST_CHUNKS]
    cmp x1, #2
    b.lo .Lfail
    LOAD_ADDR x0, .Ls_gc_ok
    mov x1, #6
    bl lang_rt_print_str
    mov x0, #0
    bl lang_rt_exit

/* --------------------------------------------------------------------- */
/* Mode T: multithreaded allocator + string reclamation stress           */
/* --------------------------------------------------------------------- */
heap_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    mov x19, x0                 /* thread index */
    mov x20, #500               /* rounds */
.Lhw_loop:
    mov x1, #37
    mul x2, x19, x1
    mov x1, #53
    mul x3, x20, x1
    add x2, x2, x3
    and x2, x2, #1023
    add x22, x2, #16            /* size */
    mov x0, x22
    bl lang_rt_alloc
    cbz x0, .Lhw_fail
    mov x21, x0
    mov x1, #11
    mul x23, x19, x1
    add x23, x23, x20
    and x23, x23, #0xff         /* tag */
    strb w23, [x21]
    add x3, x21, x22
    strb w23, [x3, #-1]
    tst x20, #7
    b.ne .Lhw_free
    mov x0, x21
    add x1, x22, #64
    bl lang_rt_realloc
    cbz x0, .Lhw_fail
    mov x21, x0
    add x22, x22, #64
    mov x1, #11
    mul x23, x19, x1
    add x23, x23, x20
    and x23, x23, #0xff
    strb w23, [x21]
    add x3, x21, x22
    strb w23, [x3, #-1]
.Lhw_free:
    mov x0, x21
    bl lang_rt_free
    tst x20, #3
    b.ne .Lhw_next
    LOAD_ADDR x0, .Ls_a
    mov x1, #3
    LOAD_ADDR x2, .Ls_b
    mov x3, #7
    bl lang_rt_str_concat
    cmp x1, #10
    b.ne .Lhw_fail
    mov x21, x0
    ldrb w2, [x21]
    cmp w2, #97
    b.ne .Lhw_fail
    mov x0, x21
    mov x1, #10
    bl lang_rt_str_free
    cbnz x0, .Lhw_fail
.Lhw_next:
    subs x20, x20, #1
    b.ne .Lhw_loop
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.Lhw_fail:
    LOAD_ADDR x0, thread_fail
    mov x1, #1
    mov x2, #4
    bl lang_rt_atomic_fetch_add_i64
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.Lmode_heapmt:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    LOAD_ADDR x0, stats0
    mov x1, #HEAP_STATS_BYTES
    bl lang_rt_heap_stats
    cbnz x0, .Lfail
    LOAD_ADDR x1, stats0
    ldr x0, [x1, #ST_LIVE]
    LOAD_ADDR x2, base_live
    str x0, [x2]
    ldr x0, [x1, #ST_ALLOC]
    mov x23, x0
    ldr x0, [x1, #ST_DFREE]
    mov x24, x0
    LOAD_ADDR x0, thread_fail
    str xzr, [x0]
    mov x19, #0
.Lhm_spawn:
    cmp x19, #4
    b.hs .Lhm_join_start
    LOAD_ADDR x0, heap_worker
    mov x1, x19
    bl lang_rt_thread_spawn
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, thread_handles
    str x0, [x1, x19, lsl #3]
    add x19, x19, #1
    b .Lhm_spawn
.Lhm_join_start:
    mov x19, #0
.Lhm_join:
    cmp x19, #4
    b.hs .Lhm_joined
    LOAD_ADDR x0, thread_handles
    ldr x0, [x0, x19, lsl #3]
    bl lang_rt_thread_join
    cbnz x0, .Lfail
    add x19, x19, #1
    b .Lhm_join
.Lhm_joined:
    LOAD_ADDR x0, thread_fail
    ldr x0, [x0]
    cbnz x0, .Lfail
    LOAD_ADDR x0, stats1
    mov x1, #HEAP_STATS_BYTES
    bl lang_rt_heap_stats
    cbnz x0, .Lfail
    LOAD_ADDR x1, stats1
    ldr x0, [x1, #ST_LIVE]
    LOAD_ADDR x2, base_live
    ldr x3, [x2]
    cmp x0, x3
    b.ne .Lfail
    ldr x0, [x1, #ST_DFREE]
    cmp x0, x24
    b.ne .Lfail
    ldr x0, [x1, #ST_ALLOC]
    sub x0, x0, x23
    cmp x0, #2000
    b.lo .Lfail
    LOAD_ADDR x1, stats1
    ldr x0, [x1, #ST_COALESCE]
    LOAD_ADDR x2, stats0
    ldr x3, [x2, #ST_COALESCE]
    sub x0, x0, x3
    cmp x0, #1
    b.lo .Lfail
    LOAD_ADDR x0, .Ls_heapmt_ok
    mov x1, #10
    bl lang_rt_print_str
    mov x0, #0
    bl lang_rt_exit

/* --------------------------------------------------------------------- */
/* Mode C: sleep growth + repeated cancellation latency                  */
/* --------------------------------------------------------------------- */
sleep_task_arm:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    LOAD_ADDR x0, sleep_started
    mov x1, #1
    str x1, [x0]
    ldr x0, =20000000           /* 20 ms */
    bl lang_rt_sleep_ns
    LOAD_ADDR x0, sleep_done
    mov x1, #1
    str x1, [x0]
    ldp x29, x30, [sp], #16
    ret

inc_task_arm:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    LOAD_ADDR x0, grow_counter
    mov x1, #1
    mov x2, #4
    bl lang_rt_atomic_fetch_add_i64
    ldp x29, x30, [sp], #16
    ret

block_mutex_task_arm:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    LOAD_ADDR x0, block_ready
    mov x1, #1
    str x1, [x0]
    LOAD_ADDR x0, block_mutex
    ldr x0, [x0]
    bl lang_rt_mutex_lock
    LOAD_ADDR x1, block_result
    str x0, [x1]
    ldp x29, x30, [sp], #16
    ret

.Lmode_cancel:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!

    mov x0, #1
    bl lang_rt_task_scheduler_init
    cbnz x0, .Lfail

    /* Sleep-growth nested-wait avoidance. */
    LOAD_ADDR x0, sleep_started
    str xzr, [x0]
    LOAD_ADDR x0, sleep_done
    str xzr, [x0]
    LOAD_ADDR x0, grow_counter
    str xzr, [x0]
    LOAD_ADDR x0, sleep_task_arm
    mov x1, #0
    bl lang_rt_task_spawn
    cmp x0, #0
    b.lt .Lfail
    mov x19, x0
    LOAD_ADDR x0, sleep_started
    bl wait_flag_yield
    cbz x0, .Lfail
    ldr x0, =2000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x0, inc_task_arm
    mov x1, #0
    bl lang_rt_task_spawn
    cmp x0, #0
    b.lt .Lfail
    mov x20, x0
    LOAD_ADDR x0, grow_counter
    mov x1, #1
    bl wait_ge_sleep
    cbz x0, .Lfail
    LOAD_ADDR x0, grow_counter
    ldr x1, [x0]
    cmp x1, #1
    b.ne .Lfail
    LOAD_ADDR x0, sleep_done
    ldr x1, [x0]
    cbnz x1, .Lfail
    LOAD_ADDR x0, stats0
    mov x1, #96
    bl lang_rt_task_scheduler_stats
    cbnz x0, .Lfail
    LOAD_ADDR x0, stats0
    ldr x1, [x0, #8]
    cmp x1, #2
    b.lo .Lfail
    mov x0, x20
    bl lang_rt_task_join
    cbnz x0, .Lfail
    mov x0, x19
    bl lang_rt_task_join
    cbnz x0, .Lfail

    /* Repeated mutation-blocked cancellation latency loop. */
    bl lang_rt_mutex_create
    cmp x0, #0
    b.lt .Lfail
    LOAD_ADDR x1, block_mutex
    str x0, [x1]
    mov x19, x0
    bl lang_rt_mutex_lock
    cbnz x0, .Lfail
    LOAD_ADDR x0, max_cancel_ns
    str xzr, [x0]
    mov x20, #15
.Lgc_cancel_loop:
    LOAD_ADDR x0, block_ready
    str xzr, [x0]
    LOAD_ADDR x0, block_result
    str xzr, [x0]
    LOAD_ADDR x0, block_mutex_task_arm
    mov x1, #0
    bl lang_rt_task_spawn
    cmp x0, #0
    b.lt .Lfail
    mov x21, x0
    LOAD_ADDR x0, block_ready
    bl wait_flag_yield
    cbz x0, .Lfail
    ldr x0, =500000
    bl lang_rt_sleep_ns
    bl lang_rt_monotonic_ns
    mov x22, x0
    mov x0, x21
    bl lang_rt_task_cancel
    cbnz x0, .Lfail
    mov x0, x21
    bl lang_rt_task_join
    mov x1, #-125
    cmp x0, x1
    b.ne .Lfail
    LOAD_ADDR x1, block_result
    ldr x0, [x1]
    mov x1, #-125
    cmp x0, x1
    b.ne .Lfail
    bl lang_rt_monotonic_ns
    sub x1, x0, x22
    LOAD_ADDR x2, max_cancel_ns
    ldr x3, [x2]
    cmp x1, x3
    b.ls .Lgc_cancel_slow_skip
    str x1, [x2]
.Lgc_cancel_slow_skip:
    subs x20, x20, #1
    b.ne .Lgc_cancel_loop
    LOAD_ADDR x0, max_cancel_ns
    ldr x1, [x0]
    ldr x2, =20000000
    cmp x1, x2
    b.hi .Lfail
    mov x0, x19
    bl lang_rt_mutex_unlock
    cbnz x0, .Lfail
    mov x0, x19
    bl lang_rt_mutex_destroy
    cbnz x0, .Lfail
    mov x0, #0
    bl lang_rt_task_scheduler_shutdown
    cbnz x0, .Lfail
    LOAD_ADDR x0, .Ls_cancel_ok
    mov x1, #10
    bl lang_rt_print_str
    mov x0, #0
    bl lang_rt_exit

.section .note.GNU-stack,"",@progbits
