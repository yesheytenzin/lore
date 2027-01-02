# selftest_arm64.S — Freestanding AArch64 selftest for librt_arm64.S (ABI v6).
#
# Linked with src/runtime/librt_arm64.S; no libc/CRT.  Run under
# qemu-aarch64-static with an optional mode argument:
#   b : basic helpers (prints deterministic output ending in basic-ok)
#   t : R0001 bounds trap with an active frame (exit 101)
#   o : R0002 overflow trap (exit 101)
#   z : R0003 divide-by-zero trap (exit 101)
#   f : assertion fatal (exit 1)
#   r : custom lang_rt_trap (exit 101)
#   c : concurrency: threads, mutex, channels, rwlock, cond, once,
#       tasks/scheduler, delayed tasks, timers, shutdown (concurrency-ok)
#   h : runtime hardening: large-free trimming, rwlock poison/turnstile,
#       wait graph (rwlock/mutex/once/join+cancel), owner tracking (harden-ok)
#   m : allocator magazines: cap/overflow, double-free safety, str_free
#       rejection, stats, thread-exit flush (magazines-ok)
#   y : mutex/rwlock embedded payload guards (lockpayload-ok)

.equ SYS_EXIT_GROUP, 94

.macro LOAD_ADDR reg, sym
    adrp \reg, \sym
    add \reg, \reg, :lo12:\sym
.endm

.macro ASSERT_EQ id
    mov x2, #\id
    bl .Lcheck
.endm

.section .rodata

.Ls_newline:    .byte 10
.Ls_hi:         .ascii "hi"
.Ls_W:          .ascii "W"
.Ls_E:          .ascii "E"
.Ls_hello:      .ascii "hello"
.Ls_arm:        .ascii "arm"
.Ls_basic_ok:   .ascii "basic-ok\n"
.Ls_conc_ok:    .ascii "concurrency-ok\n"
.Ls_bounded_ok: .ascii "bounded-ok\n"
.Ls_harden_ok:  .ascii "harden-ok\n"
.Ls_mag_ok:     .ascii "magazines-ok\n"
.Ls_lockpayload_ok: .ascii "lockpayload-ok\n"
.Ls_fail:       .ascii "FAIL "
.Ls_got:        .ascii " got="
.Ls_want:       .ascii " want="
.Ls_f_func:     .asciz "f"
.Ls_f_file:     .asciz "test.lang"
.Ls_f_mod:      .asciz "m"
.Ls_custom_code:.asciz "R0009"
.Ls_custom_msg: .asciz "custom trap"

.section .data
.balign 8
.Ltestframe:
    .quad .Ls_f_func
    .quad .Ls_f_file
    .quad .Ls_f_mod
    .word 12
    .word 34

.section .bss
.balign 8
.Latom64:   .zero 8
.Latom32:   .zero 4
.Latom16:   .zero 2
.Latom8:    .zero 1
.balign 4
.Lfutexword: .zero 4
.balign 8
.Lptrs:     .zero 64
.Lstats:    .zero 96
# Concurrency globals.
.Lg_mutex:      .zero 8
.Lg_counter:    .zero 8
.Lg_chan:       .zero 8
.Lg_arr:        .zero 64
.Lg_cond:       .zero 8
.Lg_cond_pred:  .zero 8
.Lg_once:       .zero 8
.Lg_once_count: .zero 8
.Lg_timer:      .zero 8
.Lg_timer_flag: .zero 8
.Lg_task_count: .zero 8
.Lg_task_res:   .zero 8
.Lg_handle:     .zero 8
.Lg_thread_res: .zero 8
.Lg_timer2:     .zero 8
.Lg_timer_dtor: .zero 8
.Lg_rwlock:     .zero 8
.Lg_args:       .zero 64
.Lg_cond_mutex: .zero 8
.Lg_recv_buf:   .zero 8
.Lg_val1:       .zero 8
.Lg_val2:       .zero 8
.Lg_delayed_flag:.zero 8
.Lg_task_selfres:.zero 8
.Lg_task_sleep_done:.zero 8
.Lg_chan2:      .zero 8
.Lg_rw_counter: .zero 8
.Lg_ws_ready:   .zero 8
.Lg_ws_flag:    .zero 8
.Lg_ws_counter: .zero 8
.Lg_ws_gate_h:  .zero 8
.Lg_ws_handles: .zero 64
.Lg_cap_handles: .zero 4200 * 8
.Lg_alloc_ptrs: .zero 64 * 8
.Lg_ring_ready:   .zero 8
.Lg_ring_done:    .zero 8
.Lg_ring_handles: .zero 24
.Lg_ring_results: .zero 24
.Lg_cyc_a:       .zero 48
.Lg_cyc_b:       .zero 48
.Lg_cyc_h:       .zero 16
.Lgb_chan:         .zero 8
.Lgb_recv_buf:     .zero 8
.Lgb_recv_ready:   .zero 8
.Lgb_recv_result:  .zero 8
.Lgb_timer_counter:.zero 8
.Lgb_block_mutex:  .zero 8
.Lgb_block_ready:  .zero 8
.Lgb_block_result: .zero 8
.Lgb_grow_counter: .zero 8
# Hardening-mode globals.
.Lh_rwlock:        .zero 8
.Lh_mutex:         .zero 8
.Lh_once:          .zero 8
.Lh_once_self_result: .zero 8
.Lh_turn_writer_order: .zero 8
.Lh_turn_reader_order: .zero 8
.Lh_turn_writer_started: .zero 8
.Lh_turn_reader_started: .zero 8
.Lh_turn_next_order: .zero 8
.Lh_cycle_ready_a: .zero 8
.Lh_cycle_ready_b: .zero 8
.Lh_cycle_res_a:   .zero 8
.Lh_cycle_res_b:   .zero 8
.Lh_cj_a_handle:   .zero 8
.Lh_cj_a_ready:    .zero 8
.Lh_cj_t_started:  .zero 8
.Lh_cj_a_join_res: .zero 8
.Lh_cj_t_join_res: .zero 8
# Allocator-magazine mode globals.
.Lm_ptrs:          .zero 20 * 8
.Lm_flush_ptr:     .zero 8

.section .text

.globl _start
.type _start, %function
_start:
    mov x29, #0
    mov x30, #0
    ldr x0, [sp]
    cmp x0, #2
    b.lo .Lmode_basic
    ldr x1, [sp, #16]
    ldrb w0, [x1]
    cmp w0, #98             /* 'b' */
    b.eq .Lmode_basic
    cmp w0, #116            /* 't' */
    b.eq .Lmode_trap_bounds
    cmp w0, #111            /* 'o' */
    b.eq .Lmode_trap_overflow
    cmp w0, #122            /* 'z' */
    b.eq .Lmode_trap_divzero
    cmp w0, #102            /* 'f' */
    b.eq .Lmode_fatal
    cmp w0, #114            /* 'r' */
    b.eq .Lmode_custom_trap
    cmp w0, #99             /* 'c' */
    b.eq .Lmode_concurrency
    cmp w0, #113            /* 'q' bounded/blocked/timer/cancel */
    b.eq .Lmode_bounded
    cmp w0, #104            /* 'h' hardening */
    b.eq .Lmode_hardening
    cmp w0, #109            /* 'm' allocator magazines */
    b.eq .Lmode_magazines
    cmp w0, #119            /* 'w' raw frame-pointer walk */
    b.eq .Lmode_fp_backtrace
    cmp w0, #121            /* 'y' lock payload guards */
    b.eq .Lmode_lockpayload
    b .Lmode_basic
.size _start, .-_start

/* Check x0 == x1; x2 = test id.  Prints diagnostics and exits 1 on fail. */
.Lcheck:
    cmp x0, x1
    b.eq .Lcheck_ok
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, x2
    LOAD_ADDR x0, .Ls_fail
    mov x1, #5
    bl lang_rt_print_str
    mov x0, x21
    bl lang_rt_print_i64
    LOAD_ADDR x0, .Ls_got
    mov x1, #5
    bl lang_rt_print_str
    mov x0, x19
    bl lang_rt_print_i64
    LOAD_ADDR x0, .Ls_want
    mov x1, #6
    bl lang_rt_print_str
    mov x0, x20
    bl lang_rt_print_i64
    bl lang_rt_print_nl
    mov x0, #1
    bl lang_rt_exit
.Lcheck_ok:
    ret

/* ---- Trap/fatal modes ------------------------------------------------ */

.Lmode_trap_bounds:
    LOAD_ADDR x0, .Ltestframe
    bl lang_rt_frame_push
    mov x0, #5
    mov x1, #3
    bl lang_rt_bounds
    mov x0, #99
    bl lang_rt_exit

.Lmode_trap_overflow:
    mov w0, #0x7fffffff
    mov w1, #1
    bl lang_rt_add_i32
    mov x0, #99
    bl lang_rt_exit

.Lmode_trap_divzero:
    mov x0, #1
    mov x1, #0
    bl lang_rt_div_i32
    mov x0, #99
    bl lang_rt_exit

.Lmode_fatal:
    mov x0, #0
    bl lang_rt_assert
    mov x0, #99
    bl lang_rt_exit

.Lmode_custom_trap:
    LOAD_ADDR x0, .Ls_custom_code
    LOAD_ADDR x1, .Ls_custom_msg
    bl lang_rt_trap
    mov x0, #99
    bl lang_rt_exit

/* ---- Basic helpers mode --------------------------------------------- */

/* ---- Raw frame-pointer chain walk fallback ------------------------- */
fp_bt_inner:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x0, #1
    bl lang_rt_backtrace_print
    ldp x29, x30, [sp], #16
    ret
fp_bt_outer:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl fp_bt_inner
    ldp x29, x30, [sp], #16
    ret
.Lmode_fp_backtrace:
    mov x29, #0
    bl fp_bt_outer
    mov x0, #0
    bl lang_rt_exit
    mov x0, #99
    bl lang_rt_exit

.Lmode_basic:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!

    /* ABI version. */
    bl lang_rt_abi_version
    mov x1, #6
    ASSERT_EQ 1

    /* Output helpers. */
    mov x0, #-123
    bl lang_rt_print_i64
    bl lang_rt_print_nl
    ldr x0, =456
    bl lang_rt_print_u64
    bl lang_rt_print_nl
    mov w0, #-7
    bl lang_rt_print_i32
    bl lang_rt_print_nl
    mov w0, #8
    bl lang_rt_print_u32
    bl lang_rt_print_nl
    mov w0, #1
    bl lang_rt_print_bool
    mov w0, #0
    bl lang_rt_print_bool
    bl lang_rt_print_nl
    LOAD_ADDR x0, .Ls_hi
    mov x1, #2
    bl lang_rt_print_str
    bl lang_rt_print_nl
    mov x0, #1
    LOAD_ADDR x1, .Ls_W
    mov x2, #1
    bl lang_rt_write
    mov x1, #1
    ASSERT_EQ 2
    bl lang_rt_print_nl
    LOAD_ADDR x0, .Ls_E
    mov x1, #1
    bl lang_rt_eprint_str
    bl lang_rt_eprint_nl

    /* Checked arithmetic and bounds. */
    mov x0, #2
    mov x1, #3
    bl lang_rt_bounds

    mov w0, #1
    mov w1, #2
    bl lang_rt_add_i32
    mov x1, #3
    ASSERT_EQ 3
    mov w0, #1
    mov w1, #10
    bl lang_rt_sub_i32
    mov x1, #-9
    ASSERT_EQ 4
    mov w0, #-7
    mov w1, #6
    bl lang_rt_mul_i32
    mov x1, #-42
    ASSERT_EQ 5
    mov w0, #5
    bl lang_rt_neg_i32
    mov x1, #-5
    ASSERT_EQ 6

    ldr x0, =0x10000000005
    mov x1, #7
    bl lang_rt_add_i64
    ldr x1, =0x1000000000c
    ASSERT_EQ 7
    ldr x0, =0x10000000005
    mov x1, #7
    bl lang_rt_sub_i64
    ldr x1, =0xfffffffffe
    ASSERT_EQ 8
    ldr x0, =0x100000000
    mov x1, #3
    bl lang_rt_mul_i64
    ldr x1, =0x300000000
    ASSERT_EQ 9
    ldr x0, =0x100000000
    bl lang_rt_neg_i64
    ldr x1, =0xffffffff00000000
    ASSERT_EQ 10

    mov w0, #-7
    mov w1, #2
    bl lang_rt_div_i32
    mov x1, #-3
    ASSERT_EQ 11
    mov w0, #-7
    mov w1, #2
    bl lang_rt_mod_i32
    mov x1, #-1
    ASSERT_EQ 12
    mov x0, #-100
    mov x1, #7
    bl lang_rt_div_i64
    mov x1, #-14
    ASSERT_EQ 13
    mov x0, #-100
    mov x1, #7
    bl lang_rt_mod_i64
    mov x1, #-2
    ASSERT_EQ 14
    mov w0, #100
    mov w1, #7
    bl lang_rt_div_u32
    mov x1, #14
    ASSERT_EQ 15
    mov w0, #100
    mov w1, #7
    bl lang_rt_mod_u32
    mov x1, #2
    ASSERT_EQ 16
    mov x0, #100
    mov x1, #7
    bl lang_rt_div_u64
    mov x1, #14
    ASSERT_EQ 17
    mov x0, #100
    mov x1, #7
    bl lang_rt_mod_u64
    mov x1, #2
    ASSERT_EQ 18

    /* Memory helpers and heap allocator. */
    mov x0, #32
    bl lang_rt_alloc
    cbz x0, .Lbasic_fail
    mov x19, x0
    mov x0, x19
    mov w1, #0x5a
    mov x2, #32
    bl lang_rt_memset
    cmp x0, x19
    cset x0, eq
    mov x1, #1
    ASSERT_EQ 19
    ldrb w0, [x19]
    mov x1, #0x5a
    ASSERT_EQ 20
    ldrb w0, [x19, #31]
    mov x1, #0x5a
    ASSERT_EQ 21

    mov x0, #16
    bl lang_rt_alloc
    cbz x0, .Lbasic_fail
    mov x20, x0
    mov x0, x20
    mov w1, #0x11
    mov x2, #16
    bl lang_rt_memset
    mov x0, x19
    mov x1, x20
    mov x2, #16
    bl lang_rt_memcpy
    cmp x0, x19
    cset x0, eq
    mov x1, #1
    ASSERT_EQ 22
    ldrb w0, [x19]
    mov x1, #0x11
    ASSERT_EQ 23
    ldrb w0, [x19, #16]
    mov x1, #0x5a
    ASSERT_EQ 24

    /* realloc grow preserves bytes, shrink/free semantics. */
    mov x0, #8
    bl lang_rt_alloc
    cbz x0, .Lbasic_fail
    mov x21, x0
    ldr x1, =0x1122334455667788
    str x1, [x21]
    mov x0, x21
    mov x1, #64
    bl lang_rt_realloc
    cbz x0, .Lbasic_fail
    mov x22, x0
    ldr x0, [x22]
    ldr x1, =0x1122334455667788
    ASSERT_EQ 25
    mov x0, x22
    mov x1, #64
    bl lang_rt_realloc
    cmp x0, x22
    cset x0, eq
    mov x1, #1
    ASSERT_EQ 26
    mov x0, x22
    mov x1, #0
    bl lang_rt_realloc
    mov x1, #0
    ASSERT_EQ 27
    mov x0, #0
    mov x1, #16
    bl lang_rt_realloc
    cbz x0, .Lbasic_fail
    mov x23, x0
    mov x0, x23
    bl lang_rt_free
    mov x0, #0
    bl lang_rt_free

    /* alloc(0) yields distinct non-NULL allocations. */
    mov x0, #0
    bl lang_rt_alloc
    cbz x0, .Lbasic_fail
    mov x21, x0
    mov x0, #0
    bl lang_rt_alloc
    cbz x0, .Lbasic_fail
    mov x22, x0
    cmp x21, x22
    cset x0, ne
    mov x1, #1
    ASSERT_EQ 28
    mov x0, x21
    bl lang_rt_free
    mov x0, x22
    bl lang_rt_free
    mov x0, x19
    bl lang_rt_free
    mov x0, x20
    bl lang_rt_free

    /* Deterministic allocator stress: 64 live blocks across small size
     * classes plus split/refill cycles and canary checks. */
    LOAD_ADDR x22, .Lg_alloc_ptrs
    mov x19, #0
.Lalloc_fill:
    cmp x19, #64
    b.hs .Lalloc_fill_done
    mov x20, #53
    mul x20, x19, x20
    add x20, x20, #17
    mov x0, x20
    bl lang_rt_alloc
    cbz x0, .Lbasic_fail
    tst x0, #15
    b.ne .Lbasic_fail
    str x0, [x22, x19, lsl #3]
    and w23, w19, #0xff
    strb w23, [x0]
    sub x1, x20, #1
    add x1, x0, x1
    strb w23, [x1]
    add x19, x19, #1
    b .Lalloc_fill
.Lalloc_fill_done:
    mov x19, #0
.Lalloc_free_even:
    cmp x19, #64
    b.hs .Lalloc_refill_start
    tst x19, #1
    b.ne .Lalloc_free_even_next
    ldr x0, [x22, x19, lsl #3]
    bl lang_rt_free
.Lalloc_free_even_next:
    add x19, x19, #1
    b .Lalloc_free_even
.Lalloc_refill_start:
    mov x19, #0
.Lalloc_refill:
    cmp x19, #64
    b.hs .Lalloc_verify_start
    tst x19, #1
    b.ne .Lalloc_refill_next
    mov x20, #97
    mul x20, x19, x20
    add x20, x20, #31
    mov x0, x20
    bl lang_rt_alloc
    cbz x0, .Lbasic_fail
    tst x0, #15
    b.ne .Lbasic_fail
    str x0, [x22, x19, lsl #3]
    mov w24, #0x5a
    eor w23, w19, w24
    and w23, w23, #0xff
    strb w23, [x0]
    sub x1, x20, #1
    add x1, x0, x1
    strb w23, [x1]
.Lalloc_refill_next:
    add x19, x19, #1
    b .Lalloc_refill
.Lalloc_verify_start:
    mov x19, #0
.Lalloc_verify:
    cmp x19, #64
    b.hs .Lalloc_free_all_start
    ldr x0, [x22, x19, lsl #3]
    tst x19, #1
    b.ne .Lalloc_ver_odd
    mov x20, #97
    mul x20, x19, x20
    add x20, x20, #31
    mov w24, #0x5a
    eor w23, w19, w24
    b .Lalloc_ver_cmp
.Lalloc_ver_odd:
    mov x20, #53
    mul x20, x19, x20
    add x20, x20, #17
    mov w23, w19
.Lalloc_ver_cmp:
    and w23, w23, #0xff
    ldrb w24, [x0]
    cmp w24, w23
    b.ne .Lbasic_fail
    sub x1, x20, #1
    add x1, x0, x1
    ldrb w24, [x1]
    cmp w24, w23
    b.ne .Lbasic_fail
    add x19, x19, #1
    b .Lalloc_verify
.Lalloc_free_all_start:
    mov x19, #0
.Lalloc_free_all:
    cmp x19, #64
    b.hs .Lalloc_churn_start
    ldr x0, [x22, x19, lsl #3]
    bl lang_rt_free
    add x19, x19, #1
    b .Lalloc_free_all
.Lalloc_churn_start:
    mov x19, #512
.Lalloc_churn:
    and x20, x19, #15
    mov x1, #97
    mul x20, x20, x1
    add x20, x20, #16
    mov x0, x20
    bl lang_rt_alloc
    cbz x0, .Lbasic_fail
    tst x0, #15
    b.ne .Lbasic_fail
    mov w1, #0x5a
    strb w1, [x0]
    bl lang_rt_free
    sub x19, x19, #1
    cbnz x19, .Lalloc_churn

    /* Strings. */
    LOAD_ADDR x0, .Ls_hello
    mov x1, #5
    bl lang_rt_str_len
    mov x1, #5
    ASSERT_EQ 29
    LOAD_ADDR x0, .Ls_hello
    mov x1, #5
    LOAD_ADDR x2, .Ls_arm
    mov x3, #3
    bl lang_rt_str_concat
    mov x19, x0
    mov x0, x1
    mov x1, #8
    ASSERT_EQ 30
    ldrb w0, [x19]
    mov x1, #104            /* 'h' */
    ASSERT_EQ 31
    ldrb w0, [x19, #7]
    mov x1, #109            /* 'm' */
    ASSERT_EQ 32
    mov x0, x19
    bl lang_rt_free

    /* Frame stack and backtrace. */
    LOAD_ADDR x0, .Ltestframe
    bl lang_rt_frame_push
    mov x0, #1
    bl lang_rt_backtrace_print
    bl lang_rt_frame_pop
    bl lang_rt_frame_reset

    /* Atomics: widths, orderings, RMW ops. */
    LOAD_ADDR x0, .Latom64
    ldr x1, =0x123456789abcdef0
    mov w2, #4
    bl lang_rt_atomic_store_i64
    mov x1, #0
    ASSERT_EQ 40
    LOAD_ADDR x0, .Latom64
    mov w1, #1
    bl lang_rt_atomic_load_i64
    ldr x1, =0x123456789abcdef0
    ASSERT_EQ 41
    LOAD_ADDR x0, .Latom32
    ldr x1, =0xdeadbeef
    mov w2, #0
    bl lang_rt_atomic_store_i32
    LOAD_ADDR x0, .Latom32
    mov w1, #4
    bl lang_rt_atomic_load_i32
    ldr x1, =0xdeadbeef
    ASSERT_EQ 42
    LOAD_ADDR x0, .Latom16
    ldr x1, =0x12345678
    mov w2, #2
    bl lang_rt_atomic_store_i16
    LOAD_ADDR x0, .Latom16
    mov w1, #1
    bl lang_rt_atomic_load_i16
    ldr x1, =0x5678
    ASSERT_EQ 43
    LOAD_ADDR x0, .Latom8
    ldr x1, =0x1234
    mov w2, #0
    bl lang_rt_atomic_store_i8
    LOAD_ADDR x0, .Latom8
    mov w1, #1
    bl lang_rt_atomic_load_i8
    mov x1, #0x34
    ASSERT_EQ 44

    /* Invalid ordering validation. */
    LOAD_ADDR x0, .Latom8
    mov w1, #2
    bl lang_rt_atomic_load_i8
    mov x1, #-22
    ASSERT_EQ 45
    LOAD_ADDR x0, .Latom8
    mov x1, #9
    mov w2, #1
    bl lang_rt_atomic_store_i8
    mov x1, #-22
    ASSERT_EQ 46
    LOAD_ADDR x0, .Latom8
    mov x1, #0
    mov x2, #0
    mov w3, #5
    bl lang_rt_atomic_cas_i8
    mov x1, #-22
    ASSERT_EQ 47
    LOAD_ADDR x0, .Latom8
    mov w1, #1
    bl lang_rt_atomic_load_i8
    mov x1, #0x34
    ASSERT_EQ 48

    /* CAS success/failure and swap. */
    LOAD_ADDR x0, .Latom32
    mov x1, #5
    mov w2, #0
    bl lang_rt_atomic_store_i32
    LOAD_ADDR x0, .Latom32
    mov x1, #5
    mov x2, #7
    mov w3, #3
    bl lang_rt_atomic_cas_i32
    mov x1, #5
    ASSERT_EQ 49
    LOAD_ADDR x0, .Latom32
    mov x1, #5
    mov x2, #9
    mov w3, #3
    bl lang_rt_atomic_cas_i32
    mov x1, #7
    ASSERT_EQ 50
    LOAD_ADDR x0, .Latom32
    mov w1, #0
    bl lang_rt_atomic_load_i32
    mov x1, #7
    ASSERT_EQ 51
    LOAD_ADDR x0, .Latom64
    ldr x1, =0x1111
    mov w2, #0
    bl lang_rt_atomic_store_i64
    LOAD_ADDR x0, .Latom64
    ldr x1, =0x2222
    mov w2, #1
    bl lang_rt_atomic_swap_i64
    ldr x1, =0x1111
    ASSERT_EQ 52
    LOAD_ADDR x0, .Latom64
    mov w1, #0
    bl lang_rt_atomic_load_i64
    ldr x1, =0x2222
    ASSERT_EQ 53

    /* fetch_add/sub/and/or/xor. */
    LOAD_ADDR x0, .Latom8
    mov x1, #250
    mov w2, #0
    bl lang_rt_atomic_store_i8
    LOAD_ADDR x0, .Latom8
    mov x1, #10
    mov w2, #0
    bl lang_rt_atomic_fetch_add_i8
    mov x1, #250
    ASSERT_EQ 54
    LOAD_ADDR x0, .Latom8
    mov w1, #0
    bl lang_rt_atomic_load_i8
    mov x1, #4
    ASSERT_EQ 55
    LOAD_ADDR x0, .Latom16
    mov x1, #5
    mov w2, #0
    bl lang_rt_atomic_store_i16
    LOAD_ADDR x0, .Latom16
    mov x1, #2
    mov w2, #0
    bl lang_rt_atomic_fetch_sub_i16
    mov x1, #5
    ASSERT_EQ 56
    LOAD_ADDR x0, .Latom16
    mov w1, #0
    bl lang_rt_atomic_load_i16
    mov x1, #3
    ASSERT_EQ 57
    LOAD_ADDR x0, .Latom32
    ldr x1, =0xf0f0
    mov w2, #0
    bl lang_rt_atomic_store_i32
    LOAD_ADDR x0, .Latom32
    ldr x1, =0x0ff0
    mov w2, #0
    bl lang_rt_atomic_fetch_and_i32
    ldr x1, =0xf0f0
    ASSERT_EQ 58
    LOAD_ADDR x0, .Latom32
    mov w1, #0
    bl lang_rt_atomic_load_i32
    ldr x1, =0x00f0
    ASSERT_EQ 59
    LOAD_ADDR x0, .Latom32
    ldr x1, =0x0f00
    mov w2, #0
    bl lang_rt_atomic_fetch_or_i32
    ldr x1, =0x00f0
    ASSERT_EQ 60
    LOAD_ADDR x0, .Latom32
    mov w1, #0
    bl lang_rt_atomic_load_i32
    ldr x1, =0x0ff0
    ASSERT_EQ 61
    LOAD_ADDR x0, .Latom64
    ldr x1, =0xffff
    mov w2, #0
    bl lang_rt_atomic_store_i64
    LOAD_ADDR x0, .Latom64
    ldr x1, =0x0f0f
    mov w2, #0
    bl lang_rt_atomic_fetch_xor_i64
    ldr x1, =0xffff
    ASSERT_EQ 62
    LOAD_ADDR x0, .Latom64
    mov w1, #0
    bl lang_rt_atomic_load_i64
    ldr x1, =0xf0f0
    ASSERT_EQ 63

    /* Raw futex. */
    LOAD_ADDR x0, .Lfutexword
    mov w1, #1
    bl lang_rt_futex_wake
    mov x1, #0
    ASSERT_EQ 70
    LOAD_ADDR x0, .Lfutexword
    mov w1, #1
    mov x2, #0
    bl lang_rt_futex_wait
    mov x1, #-11
    ASSERT_EQ 71
    LOAD_ADDR x0, .Lfutexword
    mov w1, #0
    ldr x2, =1000000
    bl lang_rt_futex_wait
    mov x1, #-110
    ASSERT_EQ 72

    /* Monotonic clock and sleep. */
    bl lang_rt_monotonic_ns
    cmp x0, #0
    cset x0, gt
    mov x1, #1
    ASSERT_EQ 80
    bl lang_rt_monotonic_ns
    mov x19, x0
    ldr x0, =5000000
    bl lang_rt_sleep_ns
    mov x1, #0
    ASSERT_EQ 81
    bl lang_rt_monotonic_ns
    sub x0, x0, x19
    ldr x1, =1000000
    cmp x0, x1
    cset x0, hs
    mov x1, #1
    ASSERT_EQ 82
    mov x0, #0
    bl lang_rt_sleep_ns
    mov x1, #0
    ASSERT_EQ 83

    /* Yield and cancellation polls on main thread. */
    bl lang_rt_thread_yield
    mov x1, #0
    ASSERT_EQ 84
    bl lang_rt_task_yield
    mov x1, #0
    ASSERT_EQ 85
    bl lang_rt_thread_cancelled
    mov x1, #0
    ASSERT_EQ 86
    bl lang_rt_task_cancelled
    mov x1, #0
    ASSERT_EQ 87

    LOAD_ADDR x0, .Ls_basic_ok
    mov x1, #9
    bl lang_rt_print_str
    mov x0, #0
    bl lang_rt_exit
.Lbasic_fail:
    mov x0, #2
    bl lang_rt_exit

/* ---- Concurrency entry points ---------------------------------------- */

/* Cross-thread mutex wait-cycle worker: lock own, handshake, lock peer,
 * record result (-EDEADLK on detection, 0 on acquisition). */
.Lmutex_cycle_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    ldr x0, [x19, #0]
    bl lang_rt_mutex_lock
    mov x1, #0
    ASSERT_EQ 340
    mov x1, #1
    str x1, [x19, #16]
    ldr x20, [x19, #24]
.Lcycw_spin:
    ldr x1, [x20]
    cbnz x1, .Lcycw_go
    bl lang_rt_thread_yield
    b .Lcycw_spin
.Lcycw_go:
    ldr x0, [x19, #8]
    bl lang_rt_mutex_lock
    str x0, [x19, #32]
    cbnz x0, .Lcycw_dead
    ldr x0, [x19, #8]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 341
    b .Lcycw_unlock_own
.Lcycw_dead:
    mov x1, #-35
    ASSERT_EQ 342
.Lcycw_unlock_own:
    ldr x0, [x19, #0]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 343
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Thread: increment .Lg_counter 1000 times under .Lg_mutex. */
.Lthread_counter:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, #1000
    LOAD_ADDR x1, .Lg_mutex
    ldr x20, [x1]
    LOAD_ADDR x21, .Lg_counter
1:
    mov x0, x20
    bl lang_rt_mutex_lock
    ldr x0, [x21]
    add x0, x0, #1
    str x0, [x21]
    mov x0, x20
    bl lang_rt_mutex_unlock
    subs x19, x19, #1
    b.ne 1b
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Thread: mutex_lock_timeout(.Lg_mutex, 10ms) -> .Lg_thread_res. */
.Lthread_mutex_timeout:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, .Lg_mutex
    ldr x0, [x1]
    ldr x1, =10000000
    bl lang_rt_mutex_lock_timeout
    LOAD_ADDR x1, .Lg_thread_res
    str x0, [x1]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Thread/task: blocking chan_recv(.Lg_chan, buf, 8) -> .Lg_thread_res. */
.Lthread_chan_cancel:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #8
    bl lang_rt_chan_recv
    LOAD_ADDR x1, .Lg_thread_res
    str x0, [x1]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Thread: sleep 10ms, lock cond mutex, set predicate, signal, unlock. */
.Lthread_signal:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    ldr x0, =10000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x1, .Lg_cond_mutex
    ldr x19, [x1]
    mov x0, x19
    bl lang_rt_mutex_lock
    LOAD_ADDR x1, .Lg_cond_pred
    mov x2, #1
    str x2, [x1]
    LOAD_ADDR x1, .Lg_cond
    ldr x0, [x1]
    bl lang_rt_cond_signal
    mov x0, x19
    bl lang_rt_mutex_unlock
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Thread: once_call(.Lg_once, .Linit_once, 0). */
.Lthread_once:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, .Lg_once
    ldr x0, [x1]
    LOAD_ADDR x1, .Linit_once
    mov x2, #0
    bl lang_rt_once_call
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Thread: write_lock rwlock, increment .Lg_rw_counter, write_unlock. */
.Lthread_rw_writer:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    LOAD_ADDR x1, .Lg_rwlock
    ldr x19, [x1]
    mov x0, x19
    bl lang_rt_rwlock_write_lock
    LOAD_ADDR x20, .Lg_rw_counter
    ldr x1, [x20]
    add x1, x1, #1
    str x1, [x20]
    mov x0, x19
    bl lang_rt_rwlock_write_unlock
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Thread: read_lock rwlock, snapshot .Lg_rw_counter to .Lg_thread_res. */
.Lthread_rw_reader:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    LOAD_ADDR x1, .Lg_rwlock
    ldr x19, [x1]
    mov x0, x19
    bl lang_rt_rwlock_read_lock
    LOAD_ADDR x20, .Lg_rw_counter
    ldr x1, [x20]
    LOAD_ADDR x2, .Lg_thread_res
    str x1, [x2]
    mov x0, x19
    bl lang_rt_rwlock_read_unlock
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.Linit_once:
    LOAD_ADDR x1, .Lg_once_count
    ldr x2, [x1]
    add x2, x2, #1
    str x2, [x1]
    ret

/* Task: 100 atomic increments of .Lg_task_count. */
.Ltask_counter:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, #100
    LOAD_ADDR x20, .Lg_task_count
1:
    mov x0, x20
    mov x1, #1
    mov w2, #0
    bl lang_rt_atomic_fetch_add_i64
    subs x19, x19, #1
    b.ne 1b
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Task: set .Lg_delayed_flag = 1. */
.Ltask_delayed:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    LOAD_ADDR x1, .Lg_delayed_flag
    mov x2, #1
    str x2, [x1]
    ldp x29, x30, [sp], #16
    ret

/* Task: gate for deterministic work-stealing test. */
.Ltask_ws_gate:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    LOAD_ADDR x0, .Lg_ws_ready
    mov x1, #1
    mov w2, #0
    bl lang_rt_atomic_fetch_add_i64
.Lws_gate_loop:
    LOAD_ADDR x1, .Lg_ws_flag
    ldr x2, [x1]
    cbnz x2, .Lws_gate_done
    bl lang_rt_task_yield
    b .Lws_gate_loop
.Lws_gate_done:
    ldp x29, x30, [sp], #16
    ret

/* Task: atomically increment .Lg_ws_counter. */
.Ltask_ws_inc:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    LOAD_ADDR x0, .Lg_ws_counter
    mov x1, #1
    mov w2, #0
    bl lang_rt_atomic_fetch_add_i64
    ldp x29, x30, [sp], #16
    ret

/* Task: sleep 30ms then set .Lg_task_sleep_done = 1. */
.Ltask_sleep:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    ldr x0, =30000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x1, .Lg_task_sleep_done
    mov x2, #1
    str x2, [x1]
    ldp x29, x30, [sp], #16
    ret

/* Ring member x0 = 0..2: join member (x0 + 1) % 3 with no timeout. */
.Ltask_ring:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x19, x0
.Ltask_ring_wait:
    LOAD_ADDR x1, .Lg_ring_ready
    ldar x2, [x1]
    cbnz x2, .Ltask_ring_go
    bl lang_rt_task_yield
    b .Ltask_ring_wait
.Ltask_ring_go:
    add x1, x19, #1
    cmp x1, #3
    csel x1, xzr, x1, eq
    LOAD_ADDR x2, .Lg_ring_handles
    ldr x0, [x2, x1, lsl #3]
    bl lang_rt_task_join
    LOAD_ADDR x2, .Lg_ring_results
    str x0, [x2, x19, lsl #3]
    LOAD_ADDR x0, .Lg_ring_done
    mov x1, #1
    mov w2, #4
    bl lang_rt_atomic_fetch_add_i64
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Task: verify task_cancelled=0, task_yield=0, shutdown=-EDEADLK. */
.Ltask_check:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl lang_rt_task_cancelled
    cbnz x0, .Ltask_check_bad
    bl lang_rt_task_yield
    cbnz x0, .Ltask_check_bad
    mov x0, #-1
    bl lang_rt_task_scheduler_shutdown
    mov x1, #-35
    cmp x0, x1
    b.ne .Ltask_check_bad
    mov x0, #1
    b .Ltask_check_store
.Ltask_check_bad:
    mov x0, #0
.Ltask_check_store:
    LOAD_ADDR x1, .Lg_task_selfres
    str x0, [x1]
    ldp x29, x30, [sp], #16
    ret

/* Timer callback: atomic increment .Lg_timer_flag. */
.Ltimer_cb:
    LOAD_ADDR x0, .Lg_timer_flag
    mov x1, #1
    mov w2, #0
    b lang_rt_atomic_fetch_add_i64
/* Timer owned-arg destructor: increment *arg. */
.Ltimer_dtor_cb:
    cbz x0, .Ltimer_dtor_ret
    ldr x1, [x0]
    add x1, x1, #1
    str x1, [x0]
.Ltimer_dtor_ret:
    ret

/* ---- Bounded/blocked/timer/cancel mode helpers ---------------------- */

/* x0 = qword pointer, x1 = target; waits up to ~2s (1 ms slices). x0=1 ok. */
.Lcb_wait_ge:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    mov x21, #2000
.Lcb_wg_loop:
    ldr x2, [x19]
    cmp x2, x20
    b.hs .Lcb_wg_ok
    ldr x0, =1000000
    bl lang_rt_sleep_ns
    subs x21, x21, #1
    b.ne .Lcb_wg_loop
    mov x0, #0
    b .Lcb_wg_done
.Lcb_wg_ok:
    mov x0, #1
.Lcb_wg_done:
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.Lcb_recv_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    LOAD_ADDR x1, .Lgb_recv_ready
    mov x2, #1
    str x2, [x1]
    LOAD_ADDR x1, .Lgb_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lgb_recv_buf
    mov x2, #8
    bl lang_rt_chan_recv
    LOAD_ADDR x1, .Lgb_recv_result
    str x0, [x1]
    ldp x29, x30, [sp], #16
    ret

.Lcb_timer_cb:
    LOAD_ADDR x1, .Lgb_timer_counter
    ldr x2, [x1]
    add x2, x2, #1
    str x2, [x1]
    ret

.Lcb_block_mutex_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    LOAD_ADDR x1, .Lgb_block_ready
    mov x2, #1
    str x2, [x1]
    LOAD_ADDR x1, .Lgb_block_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    LOAD_ADDR x1, .Lgb_block_result
    str x0, [x1]
    cbnz x0, .Lcb_bmw_done
    LOAD_ADDR x1, .Lgb_block_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
.Lcb_bmw_done:
    ldp x29, x30, [sp], #16
    ret

.Lcb_grow_inc_worker:
    LOAD_ADDR x1, .Lgb_grow_counter
    ldr x2, [x1]
    add x2, x2, #1
    str x2, [x1]
    ret

/* ---- Bounded pool / blocked worker / timer / cancel mode ------------ */
.Lmode_bounded:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!

    /* Phase 1: timer fires on dedicated timer thread while the only
     * worker is blocked in chan_recv. */
    mov x0, #1
    bl lang_rt_task_scheduler_init
    mov x1, #0
    ASSERT_EQ 400
    mov x0, #1
    bl lang_rt_chan_create
    LOAD_ADDR x1, .Lgb_chan
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 401
    LOAD_ADDR x1, .Lgb_recv_ready
    str xzr, [x1]
    LOAD_ADDR x1, .Lgb_recv_result
    str xzr, [x1]
    LOAD_ADDR x1, .Lgb_timer_counter
    str xzr, [x1]
    LOAD_ADDR x0, .Lcb_recv_worker
    mov x1, #0
    bl lang_rt_task_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 402
    LOAD_ADDR x0, .Lgb_recv_ready
    mov x1, #1
    bl .Lcb_wait_ge
    mov x1, #1
    ASSERT_EQ 403
    ldr x0, =15000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x0, .Lcb_timer_cb
    mov x1, #0
    bl lang_rt_timer_create
    mov x20, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 404
    mov x0, x20
    ldr x1, =15000000
    bl lang_rt_timer_arm
    mov x1, #0
    ASSERT_EQ 405
    LOAD_ADDR x0, .Lgb_timer_counter
    mov x1, #1
    bl .Lcb_wait_ge
    mov x1, #1
    ASSERT_EQ 406
    LOAD_ADDR x1, .Lgb_recv_ready
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 407
    LOAD_ADDR x1, .Lgb_chan
    ldr x0, [x1]
    bl lang_rt_chan_close
    mov x1, #0
    ASSERT_EQ 408
    mov x0, x19
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 409
    LOAD_ADDR x1, .Lgb_chan
    ldr x0, [x1]
    bl lang_rt_chan_destroy
    mov x1, #0
    ASSERT_EQ 410
    mov x0, x20
    bl lang_rt_timer_destroy
    mov x1, #0
    ASSERT_EQ 411

    /* Phase 2: cancelled blocked task returns -ECANCELED promptly. */
    bl lang_rt_mutex_create
    LOAD_ADDR x1, .Lgb_block_mutex
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 412
    LOAD_ADDR x1, .Lgb_block_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    mov x1, #0
    ASSERT_EQ 413
    LOAD_ADDR x1, .Lgb_block_ready
    str xzr, [x1]
    LOAD_ADDR x1, .Lgb_block_result
    str xzr, [x1]
    LOAD_ADDR x0, .Lcb_block_mutex_worker
    mov x1, #0
    bl lang_rt_task_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 414
    LOAD_ADDR x0, .Lgb_block_ready
    mov x1, #1
    bl .Lcb_wait_ge
    mov x1, #1
    ASSERT_EQ 415
    ldr x0, =5000000
    bl lang_rt_sleep_ns
    mov x0, x19
    bl lang_rt_task_cancel
    mov x1, #0
    ASSERT_EQ 416
    mov x0, x19
    bl lang_rt_task_join
    mov x1, #-125
    ASSERT_EQ 417
    LOAD_ADDR x1, .Lgb_block_result
    ldr x0, [x1]
    mov x1, #-125
    ASSERT_EQ 418
    LOAD_ADDR x1, .Lgb_block_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 419
    LOAD_ADDR x1, .Lgb_block_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 420

    /* Phase 3: worker growth lets runnable work proceed while all
     * configured workers are blocked in waits. */
    bl lang_rt_mutex_create
    LOAD_ADDR x1, .Lgb_block_mutex
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 421
    LOAD_ADDR x1, .Lgb_block_ready
    str xzr, [x1]
    LOAD_ADDR x1, .Lgb_block_result
    str xzr, [x1]
    LOAD_ADDR x1, .Lgb_grow_counter
    str xzr, [x1]
    LOAD_ADDR x1, .Lgb_block_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    mov x1, #0
    ASSERT_EQ 422
    LOAD_ADDR x0, .Lcb_block_mutex_worker
    mov x1, #0
    bl lang_rt_task_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 423
    LOAD_ADDR x0, .Lgb_block_ready
    mov x1, #1
    bl .Lcb_wait_ge
    mov x1, #1
    ASSERT_EQ 424
    ldr x0, =5000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x0, .Lcb_grow_inc_worker
    mov x1, #0
    bl lang_rt_task_spawn
    mov x20, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 425
    LOAD_ADDR x0, .Lgb_grow_counter
    mov x1, #1
    bl .Lcb_wait_ge
    mov x1, #1
    ASSERT_EQ 426
    LOAD_ADDR x0, .Lstats
    mov x1, #96
    bl lang_rt_task_scheduler_stats
    mov x1, #0
    ASSERT_EQ 427
    LOAD_ADDR x1, .Lstats
    ldr x2, [x1, #8]
    cmp x2, #2
    cset x0, hs
    mov x1, #1
    ASSERT_EQ 428
    LOAD_ADDR x1, .Lstats
    ldr x2, [x1, #8]
    cmp x2, #64
    cset x0, ls
    mov x1, #1
    ASSERT_EQ 429
    LOAD_ADDR x1, .Lgb_block_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 430
    mov x0, x19
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 431
    mov x0, x20
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 432
    LOAD_ADDR x1, .Lgb_block_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 433
    mov x0, #0
    bl lang_rt_task_scheduler_shutdown
    mov x1, #0
    ASSERT_EQ 434

    LOAD_ADDR x0, .Ls_bounded_ok
    mov x1, #11
    bl lang_rt_print_str
    mov x0, #0
    bl lang_rt_exit


/* ---- Hardening mode workers ----------------------------------------- */

/* RwLock writer that exits while still holding the write lock. */
.Lh_poison_writer:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_lock
    mov x1, #0
    ASSERT_EQ 500
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Turnstile writer: publish started, take write lock, record order. */
.Lh_turn_writer:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, .Lh_turn_writer_started
    mov x2, #1
    stlr x2, [x1]
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_lock
    mov x1, #0
    ASSERT_EQ 505
    LOAD_ADDR x0, .Lh_turn_next_order
    mov x1, #1
    mov w2, #4
    bl lang_rt_atomic_fetch_add_i64
    LOAD_ADDR x1, .Lh_turn_writer_order
    str x0, [x1]
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 506
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Turnstile reader: publish started, take read lock, hold briefly. */
.Lh_turn_reader:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, .Lh_turn_reader_started
    mov x2, #1
    stlr x2, [x1]
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_lock
    mov x1, #0
    ASSERT_EQ 507
    LOAD_ADDR x0, .Lh_turn_next_order
    mov x1, #1
    mov w2, #4
    bl lang_rt_atomic_fetch_add_i64
    LOAD_ADDR x1, .Lh_turn_reader_order
    str x0, [x1]
    ldr x0, =50000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_unlock
    mov x1, #0
    ASSERT_EQ 508
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* RwLock/mutex wait graph cycle worker A: holds rwlock, then mutex. */
.Lh_cycle_rw_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_lock
    mov x1, #0
    ASSERT_EQ 530
    LOAD_ADDR x1, .Lh_cycle_ready_a
    mov x2, #1
    stlr x2, [x1]
.Lh_ca_wait_b:
    LOAD_ADDR x1, .Lh_cycle_ready_b
    ldar x2, [x1]
    cbnz x2, .Lh_ca_go
    bl lang_rt_thread_yield
    b .Lh_ca_wait_b
.Lh_ca_go:
    LOAD_ADDR x1, .Lh_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    mov x19, x0
    cbnz x19, .Lh_ca_unlock_rw
    LOAD_ADDR x1, .Lh_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 531
.Lh_ca_unlock_rw:
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 532
    LOAD_ADDR x1, .Lh_cycle_res_a
    str x19, [x1]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* RwLock/mutex wait graph cycle worker B: holds mutex, then rwlock. */
.Lh_cycle_mutex_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, .Lh_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    mov x1, #0
    ASSERT_EQ 533
    LOAD_ADDR x1, .Lh_cycle_ready_b
    mov x2, #1
    stlr x2, [x1]
.Lh_cb_wait_a:
    LOAD_ADDR x1, .Lh_cycle_ready_a
    ldar x2, [x1]
    cbnz x2, .Lh_cb_go
    bl lang_rt_thread_yield
    b .Lh_cb_wait_a
.Lh_cb_go:
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_lock
    mov x19, x0
    cbnz x19, .Lh_cb_unlock_m
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 534
.Lh_cb_unlock_m:
    LOAD_ADDR x1, .Lh_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 535
    LOAD_ADDR x1, .Lh_cycle_res_b
    str x19, [x1]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Once init that recursively calls once_call on the same once handle. */
.Lh_once_self_init:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, .Lh_once
    ldr x0, [x1]
    LOAD_ADDR x1, .Lh_once_noop_init
    mov x2, #0
    bl lang_rt_once_call
    LOAD_ADDR x1, .Lh_once_self_result
    str x0, [x1]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.Lh_once_noop_init:
    ret

/* Cancel+join helper A: spawns a joiner of itself, cancels then joins it. */
.Lh_cj_thread_a:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
.Lh_cja_wait_ready:
    LOAD_ADDR x1, .Lh_cj_a_ready
    ldar x2, [x1]
    cbz x2, .Lh_cja_wait_ready
    LOAD_ADDR x0, .Lh_cj_thread_t
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 560
.Lh_cja_wait_t:
    LOAD_ADDR x1, .Lh_cj_t_started
    ldar x2, [x1]
    cbnz x2, .Lh_cja_t_started
    bl lang_rt_thread_yield
    b .Lh_cja_wait_t
.Lh_cja_t_started:
    ldr x0, =15000000
    bl lang_rt_sleep_ns
    mov x0, x19
    bl lang_rt_thread_cancel
    mov x1, #0
    ASSERT_EQ 561
    mov x0, x19
    bl lang_rt_thread_join
    LOAD_ADDR x1, .Lh_cj_a_join_res
    str x0, [x1]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* Cancel+join helper T: joins its spawner A (handle in global). */
.Lh_cj_thread_t:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    LOAD_ADDR x1, .Lh_cj_t_started
    mov x2, #1
    stlr x2, [x1]
    LOAD_ADDR x1, .Lh_cj_a_handle
    ldar x0, [x1]
    bl lang_rt_thread_join
    LOAD_ADDR x1, .Lh_cj_t_join_res
    str x0, [x1]
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* ---- Hardening mode -------------------------------------------------- */

.Lmode_hardening:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!

    /* Large free trims interior pages: reallocated block reads zero. */
    ldr x0, =400000
    bl lang_rt_alloc
    mov x19, x0
    cmp x19, #0
    cset x0, ne
    mov x1, #1
    ASSERT_EQ 501
    ldr x20, =0xa5a5a5a5a5a5a5a5
    ldr x22, =131072
    str x20, [x19, x22]
    ldr x22, =196608
    str x20, [x19, x22]
    ldr x22, =262144
    str x20, [x19, x22]
    ldr x22, =327680
    str x20, [x19, x22]
    mov x0, x19
    bl lang_rt_free
    ldr x0, =400000
    bl lang_rt_alloc
    mov x21, x0
    cmp x21, x19
    cset x0, eq
    mov x1, #1
    ASSERT_EQ 502
    ldr x22, =131072
    ldr x0, [x21, x22]
    mov x1, #0
    ASSERT_EQ 503
    ldr x22, =196608
    ldr x0, [x21, x22]
    mov x1, #0
    ASSERT_EQ 504
    ldr x22, =262144
    ldr x0, [x21, x22]
    mov x1, #0
    ASSERT_EQ 508
    ldr x22, =327680
    ldr x0, [x21, x22]
    mov x1, #0
    ASSERT_EQ 509
    mov x0, x21
    bl lang_rt_free

    /* RwLock writer exit poisons; write_lock/read_lock see -EOWNERDEAD;
     * write_unlock recovers and clears the poison. */
    bl lang_rt_rwlock_create
    LOAD_ADDR x1, .Lh_rwlock
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 510
    LOAD_ADDR x0, .Lh_poison_writer
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 511
    mov x0, x19
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 512
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_lock
    mov x1, #-130
    ASSERT_EQ 513
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 514
    /* Second writer exit; a blocked reader observes the poison too. */
    LOAD_ADDR x0, .Lh_poison_writer
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 515
    mov x0, x19
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 516
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_lock
    mov x1, #-130
    ASSERT_EQ 517
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 518
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_lock
    mov x1, #0
    ASSERT_EQ 519
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 520
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_destroy
    mov x1, #0
    ASSERT_EQ 521

    /* Reader turnstile: queued readers are admitted before the pending
     * writer when the active writer unlocks. */
    bl lang_rt_rwlock_create
    LOAD_ADDR x1, .Lh_rwlock
    str x0, [x1]
    LOAD_ADDR x1, .Lh_turn_writer_order
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_turn_reader_order
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_turn_writer_started
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_turn_reader_started
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_turn_next_order
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_lock
    mov x1, #0
    ASSERT_EQ 522
    LOAD_ADDR x0, .Lh_turn_writer
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 523
.Lh_turn_wait_w:
    LOAD_ADDR x1, .Lh_turn_writer_started
    ldar x2, [x1]
    cbnz x2, .Lh_turn_w_started
    bl lang_rt_thread_yield
    b .Lh_turn_wait_w
.Lh_turn_w_started:
    ldr x0, =20000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x0, .Lh_turn_reader
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x20, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 524
.Lh_turn_wait_r:
    LOAD_ADDR x1, .Lh_turn_reader_started
    ldar x2, [x1]
    cbnz x2, .Lh_turn_r_started
    bl lang_rt_thread_yield
    b .Lh_turn_wait_r
.Lh_turn_r_started:
    ldr x0, =20000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 525
    mov x0, x19
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 526
    mov x0, x20
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 527
    LOAD_ADDR x1, .Lh_turn_reader_order
    ldr x0, [x1]
    mov x1, #0
    ASSERT_EQ 528
    LOAD_ADDR x1, .Lh_turn_writer_order
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 529
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_destroy
    mov x1, #0
    ASSERT_EQ 558

    /* RwLock/mutex wait graph cycle: one waiter returns -EDEADLK. */
    bl lang_rt_mutex_create
    LOAD_ADDR x1, .Lh_mutex
    str x0, [x1]
    bl lang_rt_rwlock_create
    LOAD_ADDR x1, .Lh_rwlock
    str x0, [x1]
    LOAD_ADDR x1, .Lh_cycle_ready_a
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_cycle_ready_b
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_cycle_res_a
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_cycle_res_b
    str xzr, [x1]
    LOAD_ADDR x0, .Lh_cycle_rw_worker
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 536
    LOAD_ADDR x0, .Lh_cycle_mutex_worker
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x20, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 537
    mov x0, x19
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 538
    mov x0, x20
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 539
    mov x21, #0             /* any -EDEADLK observed? */
    LOAD_ADDR x1, .Lh_cycle_res_a
    ldr x0, [x1]
    cbz x0, 1f
    mov x1, #-35
    ASSERT_EQ 540
    mov x21, #1
1:
    LOAD_ADDR x1, .Lh_cycle_res_b
    ldr x0, [x1]
    cbz x0, 2f
    mov x1, #-35
    ASSERT_EQ 541
    mov x21, #1
2:
    cbnz x21, 3f
    mov x0, #1
    mov x1, #0
    ASSERT_EQ 542
3:
    LOAD_ADDR x1, .Lh_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_destroy
    mov x1, #0
    ASSERT_EQ 543
    LOAD_ADDR x1, .Lh_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 544

    /* Once wait graph: recursive once_call on the same handle reports
     * -EDEADLK instead of hanging, and the outer once still completes. */
    bl lang_rt_once_create
    LOAD_ADDR x1, .Lh_once
    str x0, [x1]
    LOAD_ADDR x1, .Lh_once_self_result
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_once
    ldr x0, [x1]
    LOAD_ADDR x1, .Lh_once_self_init
    mov x2, #0
    bl lang_rt_once_call
    mov x1, #0
    ASSERT_EQ 545
    LOAD_ADDR x1, .Lh_once_self_result
    ldr x0, [x1]
    mov x1, #-35
    ASSERT_EQ 546
    LOAD_ADDR x1, .Lh_once
    ldr x0, [x1]
    LOAD_ADDR x1, .Lh_once_noop_init
    mov x2, #0
    bl lang_rt_once_call
    mov x1, #0
    ASSERT_EQ 547
    LOAD_ADDR x1, .Lh_once
    ldr x0, [x1]
    bl lang_rt_once_destroy
    mov x1, #0
    ASSERT_EQ 548

    /* Cancel+join: a cancelled joiner breaks the join chain so joining it
     * does not falsely report -EDEADLK. */
    LOAD_ADDR x1, .Lh_cj_a_ready
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_cj_t_started
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_cj_a_join_res
    str xzr, [x1]
    LOAD_ADDR x1, .Lh_cj_t_join_res
    str xzr, [x1]
    LOAD_ADDR x0, .Lh_cj_thread_a
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 550
    LOAD_ADDR x1, .Lh_cj_a_handle
    str x19, [x1]
    LOAD_ADDR x1, .Lh_cj_a_ready
    mov x2, #1
    stlr x2, [x1]
    mov x0, x19
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 551
    LOAD_ADDR x1, .Lh_cj_a_join_res
    ldr x0, [x1]
    mov x1, #0
    ASSERT_EQ 552
    LOAD_ADDR x1, .Lh_cj_t_join_res
    ldr x0, [x1]
    mov x1, #-125
    ASSERT_EQ 553

    LOAD_ADDR x0, .Ls_harden_ok
    mov x1, #10
    bl lang_rt_print_str
    mov x0, #0
    bl lang_rt_exit

/* ---- Allocator magazine mode ----------------------------------------- */

/* Spawned thread used to verify magazine flush on thread exit. */
.Lm_flush_worker:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    mov x0, #512
    bl lang_rt_alloc
    LOAD_ADDR x1, .Lm_flush_ptr
    str x0, [x1]
    cbz x0, .Lmfw_done
    bl lang_rt_free
.Lmfw_done:
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret

/* ---- 'y': embedded mutex/rwlock payload creation and access ------- */
.Lmode_lockpayload:
    /* Invalid payload sizes are rejected without creating a handle. */
    mov x0, #0
    LOAD_ADDR x1, .Lg_val1
    bl lang_rt_mutex_create_typed
    mov x1, #-22
    ASSERT_EQ 900
    mov x0, #257
    LOAD_ADDR x1, .Lg_val1
    bl lang_rt_mutex_create_typed
    mov x1, #-22
    ASSERT_EQ 901
    mov x0, #0
    LOAD_ADDR x1, .Lg_val1
    bl lang_rt_rwlock_create_typed
    mov x1, #-22
    ASSERT_EQ 902

    /* Mutex payload initialized from init, read, updated, read again. */
    LOAD_ADDR x1, .Lg_val1
    ldr x2, =0x1122334455667788
    str x2, [x1]
    mov x0, #8
    LOAD_ADDR x1, .Lg_val1
    bl lang_rt_mutex_create_typed
    LOAD_ADDR x1, .Lg_recv_buf
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 903
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_mutex_get
    mov x1, #0
    ASSERT_EQ 904
    LOAD_ADDR x1, .Lg_val2
    ldr x0, [x1]
    ldr x1, =0x1122334455667788
    ASSERT_EQ 905
    /* Wrong size / null destination fail closed. */
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #4
    bl lang_rt_mutex_get
    mov x1, #-22
    ASSERT_EQ 906
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    mov x1, #0
    mov x2, #8
    bl lang_rt_mutex_get
    mov x1, #-22
    ASSERT_EQ 907
    LOAD_ADDR x1, .Lg_val1
    ldr x2, =0xCAFEBABE12345678
    str x2, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #8
    bl lang_rt_mutex_set
    mov x1, #0
    ASSERT_EQ 908
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #4
    bl lang_rt_mutex_set
    mov x1, #-22
    ASSERT_EQ 909
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_mutex_get
    mov x1, #0
    ASSERT_EQ 910
    LOAD_ADDR x1, .Lg_val2
    ldr x0, [x1]
    ldr x1, =0xCAFEBABE12345678
    ASSERT_EQ 911
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 912
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_mutex_get
    mov x1, #-22
    ASSERT_EQ 913

    /* NULL init zero-fills; legacy create has no payload. */
    mov x0, #8
    mov x1, #0
    bl lang_rt_mutex_create_typed
    LOAD_ADDR x1, .Lg_recv_buf
    str x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    ldr x2, =-1
    str x2, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_mutex_get
    mov x1, #0
    ASSERT_EQ 914
    LOAD_ADDR x1, .Lg_val2
    ldr x0, [x1]
    mov x1, #0
    ASSERT_EQ 915
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 916
    bl lang_rt_mutex_create
    LOAD_ADDR x1, .Lg_recv_buf
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 917
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_mutex_get
    mov x1, #-22
    ASSERT_EQ 918
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #8
    bl lang_rt_mutex_set
    mov x1, #-22
    ASSERT_EQ 919
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 920

    /* RwLock payload uses read lock for get and write lock for set. */
    LOAD_ADDR x1, .Lg_val1
    mov x2, #41
    str x2, [x1]
    mov x0, #8
    LOAD_ADDR x1, .Lg_val1
    bl lang_rt_rwlock_create_typed
    LOAD_ADDR x1, .Lg_recv_buf
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 921
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_rwlock_get
    mov x1, #0
    ASSERT_EQ 922
    LOAD_ADDR x1, .Lg_val2
    ldr x0, [x1]
    mov x1, #41
    ASSERT_EQ 923
    LOAD_ADDR x1, .Lg_val1
    mov x2, #99
    str x2, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #8
    bl lang_rt_rwlock_set
    mov x1, #0
    ASSERT_EQ 924
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_rwlock_get
    mov x1, #0
    ASSERT_EQ 925
    LOAD_ADDR x1, .Lg_val2
    ldr x0, [x1]
    mov x1, #99
    ASSERT_EQ 926
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #4
    bl lang_rt_rwlock_get
    mov x1, #-22
    ASSERT_EQ 927
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #4
    bl lang_rt_rwlock_set
    mov x1, #-22
    ASSERT_EQ 928
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_rwlock_destroy
    mov x1, #0
    ASSERT_EQ 929
    /* Guard payload access while the caller holds the mutex lock. */
    LOAD_ADDR x1, .Lg_val1
    mov x2, #19
    str x2, [x1]
    mov x0, #8
    LOAD_ADDR x1, .Lg_val1
    bl lang_rt_mutex_create_typed
    LOAD_ADDR x1, .Lg_recv_buf
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 931
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    mov x1, #0
    ASSERT_EQ 932
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_mutex_guard_get
    mov x1, #0
    ASSERT_EQ 933
    LOAD_ADDR x1, .Lg_val2
    ldr x0, [x1]
    mov x1, #19
    ASSERT_EQ 934
    LOAD_ADDR x1, .Lg_val1
    mov x2, #29
    str x2, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #8
    bl lang_rt_mutex_guard_set
    mov x1, #0
    ASSERT_EQ 935
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #4
    bl lang_rt_mutex_guard_get
    mov x1, #-22
    ASSERT_EQ 936
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    mov x1, #0
    mov x2, #8
    bl lang_rt_mutex_guard_get
    mov x1, #-22
    ASSERT_EQ 937
    mov x0, #999
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_mutex_guard_get
    mov x1, #-22
    ASSERT_EQ 938
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    mov x1, #0
    mov x2, #8
    bl lang_rt_mutex_guard_set
    mov x1, #-22
    ASSERT_EQ 939
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 940
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_mutex_get
    mov x1, #0
    ASSERT_EQ 941
    LOAD_ADDR x1, .Lg_val2
    ldr x0, [x1]
    mov x1, #29
    ASSERT_EQ 942
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 943
    bl lang_rt_mutex_create
    LOAD_ADDR x1, .Lg_recv_buf
    str x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_mutex_guard_get
    mov x1, #-22
    ASSERT_EQ 944
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 945

    /* Guard payload access while holding rwlock read/write locks. */
    LOAD_ADDR x1, .Lg_val1
    mov x2, #55
    str x2, [x1]
    mov x0, #8
    LOAD_ADDR x1, .Lg_val1
    bl lang_rt_rwlock_create_typed
    LOAD_ADDR x1, .Lg_recv_buf
    str x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_rwlock_read_lock
    mov x1, #0
    ASSERT_EQ 946
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_rwlock_guard_get
    mov x1, #0
    ASSERT_EQ 947
    LOAD_ADDR x1, .Lg_val2
    ldr x0, [x1]
    mov x1, #55
    ASSERT_EQ 948
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_rwlock_read_unlock
    mov x1, #0
    ASSERT_EQ 949
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_rwlock_write_lock
    mov x1, #0
    ASSERT_EQ 950
    LOAD_ADDR x1, .Lg_val1
    mov x2, #88
    str x2, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #8
    bl lang_rt_rwlock_guard_set
    mov x1, #0
    ASSERT_EQ 951
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_rwlock_guard_get
    mov x1, #0
    ASSERT_EQ 952
    LOAD_ADDR x1, .Lg_val2
    ldr x0, [x1]
    mov x1, #88
    ASSERT_EQ 953
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 954
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_rwlock_get
    mov x1, #0
    ASSERT_EQ 955
    LOAD_ADDR x1, .Lg_val2
    ldr x0, [x1]
    mov x1, #88
    ASSERT_EQ 956
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #4
    bl lang_rt_rwlock_guard_get
    mov x1, #-22
    ASSERT_EQ 957
    mov x0, #999
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_rwlock_guard_get
    mov x1, #-22
    ASSERT_EQ 958
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    bl lang_rt_rwlock_destroy
    mov x1, #0
    ASSERT_EQ 959
    LOAD_ADDR x0, .Ls_lockpayload_ok
    mov x1, #15
    bl lang_rt_print_str
    mov x0, #0
    bl lang_rt_exit

.Lmode_magazines:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!

    /* Fresh process: 20 exact 64-byte blocks from the global heap. */
    LOAD_ADDR x22, .Lm_ptrs
    mov x19, #0
.Lmag_alloc:
    cmp x19, #20
    b.hs .Lmag_alloc_done
    mov x0, #64
    bl lang_rt_alloc
    cbz x0, .Lbasic_fail
    str x0, [x22, x19, lsl #3]
    mov w1, w19
    strb w1, [x0]
    add x19, x19, #1
    b .Lmag_alloc
.Lmag_alloc_done:
    LOAD_ADDR x0, .Lstats
    mov x1, #80
    bl lang_rt_heap_stats
    cmp x0, #0
    cset x0, eq
    mov x1, #1
    ASSERT_EQ 601
    LOAD_ADDR x23, .Lstats
    ldr x0, [x23, #8]        /* live_bytes */
    mov x1, #1280
    ASSERT_EQ 602
    ldr x0, [x23, #16]       /* peak_live_bytes */
    mov x1, #1280
    ASSERT_EQ 603
    ldr x0, [x23, #24]       /* alloc_count */
    mov x1, #20
    ASSERT_EQ 604
    ldr x0, [x23, #32]       /* free_count */
    mov x1, #0
    ASSERT_EQ 605

    /* Free all: 16 stay in the magazine, 4 overflow to the global lists
     * and coalesce with each other (3 merge operations). */
    mov x19, #0
.Lmag_free:
    cmp x19, #20
    b.hs .Lmag_free_done
    ldr x0, [x22, x19, lsl #3]
    bl lang_rt_free
    add x19, x19, #1
    b .Lmag_free
.Lmag_free_done:
    LOAD_ADDR x0, .Lstats
    mov x1, #80
    bl lang_rt_heap_stats
    cmp x0, #0
    cset x0, eq
    mov x1, #1
    ASSERT_EQ 606
    ldr x0, [x23, #8]        /* live_bytes: cached blocks accounted free */
    mov x1, #0
    ASSERT_EQ 607
    ldr x0, [x23, #32]       /* free_count */
    mov x1, #20
    ASSERT_EQ 608
    ldr x0, [x23, #48]       /* coalesce_count: overflow blocks merged */
    mov x1, #3
    ASSERT_EQ 609
    ldr x0, [x23, #56]       /* double_free_count */
    mov x1, #0
    ASSERT_EQ 610

    /* str_free must reject a block parked in a magazine. */
    ldr x0, [x22]            /* cached ptrs[0] */
    bl lang_rt_str_free
    mov x1, #-22
    ASSERT_EQ 611
    LOAD_ADDR x0, .Lstats
    mov x1, #80
    bl lang_rt_heap_stats
    ldr x0, [x23, #56]
    mov x1, #0
    ASSERT_EQ 612

    /* Double-free with a full magazine takes the global path; free_core
     * must reject the cached flag. */
    ldr x0, [x22]
    bl lang_rt_free

    /* Pop the LIFO magazine head: allocation returns ptrs[15] and updates
     * the shared stats through the fast path. */
    mov x0, #64
    bl lang_rt_alloc
    ldr x1, [x22, #(15 * 8)]
    ASSERT_EQ 613
    mov x20, x0
    LOAD_ADDR x0, .Lstats
    mov x1, #80
    bl lang_rt_heap_stats
    ldr x0, [x23, #8]
    mov x1, #64
    ASSERT_EQ 614
    ldr x0, [x23, #24]
    mov x1, #21
    ASSERT_EQ 615
    ldr x0, [x23, #56]
    mov x1, #1
    ASSERT_EQ 616

    /* Double-free of a still-cached block with magazine room is caught by
     * the fast-path claim check and counted too. */
    ldr x0, [x22]
    bl lang_rt_free
    LOAD_ADDR x0, .Lstats
    mov x1, #80
    bl lang_rt_heap_stats
    ldr x0, [x23, #56]
    mov x1, #2
    ASSERT_EQ 617
    ldr x0, [x23, #8]
    mov x1, #64
    ASSERT_EQ 618

    /* Thread-exit flush: the helper allocates and frees a 512-byte block
     * into its own magazine.  On thread exit the magazine is flushed into
     * the global lists, where the block coalesces with the free tail of the
     * 64-byte run (coalesce_count 3 -> 4, free_count 20 -> 21). */
    LOAD_ADDR x0, .Lm_flush_ptr
    str xzr, [x0]
    LOAD_ADDR x0, .Lm_flush_worker
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 619
    mov x0, x19
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 620
    LOAD_ADDR x0, .Lm_flush_ptr
    ldr x0, [x0]
    cmp x0, #0
    cset x0, ne
    mov x1, #1
    ASSERT_EQ 621
    LOAD_ADDR x0, .Lstats
    mov x1, #80
    bl lang_rt_heap_stats
    ldr x0, [x23, #48]
    mov x1, #4
    ASSERT_EQ 622
    ldr x0, [x23, #32]
    mov x1, #21
    ASSERT_EQ 623
    ldr x0, [x23, #8]
    mov x1, #64
    ASSERT_EQ 624
    mov x0, #512
    bl lang_rt_alloc
    cbz x0, .Lbasic_fail
    mov x20, x0
    mov x0, x20
    bl lang_rt_free

    LOAD_ADDR x0, .Ls_mag_ok
    mov x1, #13
    bl lang_rt_print_str
    mov x0, #0
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    bl lang_rt_exit

/* ---- Concurrency mode ------------------------------------------------ */

.Lmode_concurrency:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!

    /* ---- Threads + mutex ------------------------------------------- */
    bl lang_rt_mutex_create
    LOAD_ADDR x1, .Lg_mutex
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 100
    LOAD_ADDR x1, .Lg_counter
    str xzr, [x1]

    mov x19, #0             /* spawn index */
    LOAD_ADDR x20, .Lg_arr
.Lc_spawn_mutex_threads:
    cmp x19, #4
    b.hs .Lc_spawned_mutex_threads
    LOAD_ADDR x0, .Lthread_counter
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x21, x0
    mov x0, x21
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 101
    LOAD_ADDR x20, .Lg_arr
    str x21, [x20, x19, lsl #3]
    add x19, x19, #1
    b .Lc_spawn_mutex_threads
.Lc_spawned_mutex_threads:

    /* Join the four mutex threads. */
    mov x19, #0
.Lc_join_mutex_threads:
    cmp x19, #4
    b.hs .Lc_joined_mutex_threads
    LOAD_ADDR x20, .Lg_arr
    ldr x0, [x20, x19, lsl #3]
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 105
    add x19, x19, #1
    b .Lc_join_mutex_threads
.Lc_joined_mutex_threads:
    LOAD_ADDR x1, .Lg_counter
    ldr x0, [x1]
    ldr x1, =4000
    ASSERT_EQ 106

    /* ---- Mutex timeout + cancellation ------------------------------ */
    LOAD_ADDR x1, .Lg_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    mov x1, #0
    ASSERT_EQ 107
    LOAD_ADDR x0, .Lthread_mutex_timeout
    mov x1, #0
    bl lang_rt_thread_spawn
    LOAD_ADDR x1, .Lg_handle
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 108
    ldr x0, =30000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 109
    LOAD_ADDR x1, .Lg_thread_res
    ldr x0, [x1]
    mov x1, #-110
    ASSERT_EQ 110
    LOAD_ADDR x1, .Lg_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 111
    LOAD_ADDR x1, .Lg_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 112
    LOAD_ADDR x1, .Lg_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #-22
    ASSERT_EQ 113
    LOAD_ADDR x1, .Lg_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    mov x1, #-22
    ASSERT_EQ 114

    /* Thread blocked on channel recv is cancelled by thread_cancel. */
    mov x0, #1
    bl lang_rt_chan_create
    LOAD_ADDR x1, .Lg_chan
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 115
    LOAD_ADDR x0, .Lthread_chan_cancel
    mov x1, #0
    bl lang_rt_thread_spawn
    LOAD_ADDR x1, .Lg_handle
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 116
    ldr x0, =20000000
    bl lang_rt_sleep_ns
    mov x1, #0
    ASSERT_EQ 117
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_thread_cancel
    mov x1, #0
    ASSERT_EQ 118
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 119
    LOAD_ADDR x1, .Lg_thread_res
    ldr x0, [x1]
    mov x1, #-125
    ASSERT_EQ 120
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    bl lang_rt_chan_close
    mov x1, #0
    ASSERT_EQ 121
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    bl lang_rt_chan_destroy
    mov x1, #0
    ASSERT_EQ 122

    /* ---- Thread join timeout (handle remains joinable) ------------- */
    LOAD_ADDR x1, .Lg_task_sleep_done
    str xzr, [x1]
    LOAD_ADDR x0, .Ltask_sleep
    mov x1, #0
    bl lang_rt_thread_spawn
    LOAD_ADDR x1, .Lg_handle
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 125
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    ldr x1, =1000000
    bl lang_rt_thread_join_timeout
    mov x1, #-110
    ASSERT_EQ 126
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 127
    LOAD_ADDR x1, .Lg_task_sleep_done
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 128

    /* ---- Typed channels -------------------------------------------- */
    mov x0, #2
    mov x1, #8
    bl lang_rt_chan_create_typed
    LOAD_ADDR x1, .Lg_chan
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 130

    /* ---- Typed channels -------------------------------------------- */
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    bl lang_rt_chan_elem_size
    mov x1, #8
    ASSERT_EQ 131
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #8
    bl lang_rt_chan_try_recv
    mov x1, #-11
    ASSERT_EQ 132
    LOAD_ADDR x1, .Lg_val1
    mov x2, #100
    str x2, [x1]
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #8
    bl lang_rt_chan_send
    mov x1, #0
    ASSERT_EQ 133
    LOAD_ADDR x1, .Lg_val2
    mov x2, #200
    str x2, [x1]
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_chan_send
    mov x1, #0
    ASSERT_EQ 134
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    bl lang_rt_chan_try_send
    mov x1, #-11
    ASSERT_EQ 135
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    ldr x3, =5000000
    bl lang_rt_chan_send_timeout
    mov x1, #-110
    ASSERT_EQ 136
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #8
    bl lang_rt_chan_recv
    mov x1, #0
    ASSERT_EQ 137
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    mov x1, #100
    ASSERT_EQ 138
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #8
    bl lang_rt_chan_recv
    mov x1, #0
    ASSERT_EQ 139
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    mov x1, #200
    ASSERT_EQ 140
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #4
    bl lang_rt_chan_send
    mov x1, #-22
    ASSERT_EQ 141
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #4
    bl lang_rt_chan_recv
    mov x1, #-22
    ASSERT_EQ 142
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    bl lang_rt_chan_close
    mov x1, #0
    ASSERT_EQ 143
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #8
    bl lang_rt_chan_send
    mov x1, #-32
    ASSERT_EQ 144
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #8
    bl lang_rt_chan_try_recv
    mov x1, #-61
    ASSERT_EQ 145
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    bl lang_rt_chan_destroy
    mov x1, #0
    ASSERT_EQ 146
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    bl lang_rt_chan_destroy
    mov x1, #-22
    ASSERT_EQ 147

    /* ---- Untyped channels ------------------------------------------ */
    mov x0, #2
    bl lang_rt_chan_create
    LOAD_ADDR x1, .Lg_chan2
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 150
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    bl lang_rt_chan_elem_size
    mov x1, #0
    ASSERT_EQ 151
    LOAD_ADDR x1, .Lg_val1
    ldr x2, =0x1122334455667788
    str x2, [x1]
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #8
    bl lang_rt_chan_send
    mov x1, #0
    ASSERT_EQ 152
    LOAD_ADDR x1, .Lg_val2
    ldr x2, =0x55667788
    str x2, [x1]
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #4
    bl lang_rt_chan_send
    mov x1, #0
    ASSERT_EQ 153
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #8
    bl lang_rt_chan_try_send
    mov x1, #-11
    ASSERT_EQ 154
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #4
    bl lang_rt_chan_try_recv
    mov x1, #-22
    ASSERT_EQ 155
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #8
    bl lang_rt_chan_recv
    mov x1, #0
    ASSERT_EQ 156
    LOAD_ADDR x1, .Lg_recv_buf
    ldr x0, [x1]
    ldr x1, =0x1122334455667788
    ASSERT_EQ 157
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #4
    bl lang_rt_chan_recv
    mov x1, #0
    ASSERT_EQ 158
    LOAD_ADDR x1, .Lg_recv_buf
    ldr w0, [x1]
    ldr x1, =0x55667788
    ASSERT_EQ 159
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    bl lang_rt_chan_close
    mov x1, #0
    ASSERT_EQ 160
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    bl lang_rt_chan_destroy
    mov x1, #0
    ASSERT_EQ 161

    /* ---- Channel timeouts ------------------------------------------ */
    mov x0, #1
    bl lang_rt_chan_create
    LOAD_ADDR x1, .Lg_chan2
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 162
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #8
    ldr x3, =5000000
    bl lang_rt_chan_recv_timeout
    mov x1, #-110
    ASSERT_EQ 163
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val1
    mov x2, #8
    bl lang_rt_chan_send
    mov x1, #0
    ASSERT_EQ 164
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_val2
    mov x2, #8
    ldr x3, =5000000
    bl lang_rt_chan_send_timeout
    mov x1, #-110
    ASSERT_EQ 165
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_recv_buf
    mov x2, #8
    bl lang_rt_chan_recv
    mov x1, #0
    ASSERT_EQ 166
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    bl lang_rt_chan_close
    mov x1, #0
    ASSERT_EQ 167
    LOAD_ADDR x1, .Lg_chan2
    ldr x0, [x1]
    bl lang_rt_chan_destroy
    mov x1, #0
    ASSERT_EQ 168

    /* ---- RwLock ---------------------------------------------------- */
    bl lang_rt_rwlock_create
    LOAD_ADDR x1, .Lg_rwlock
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 170
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_lock
    mov x1, #0
    ASSERT_EQ 171
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_lock
    mov x1, #0
    ASSERT_EQ 172
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_unlock
    mov x1, #0
    ASSERT_EQ 173
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_unlock
    mov x1, #0
    ASSERT_EQ 174
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_trylock
    mov x1, #0
    ASSERT_EQ 175
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_trylock
    mov x1, #-16
    ASSERT_EQ 176
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_trylock
    mov x1, #-16
    ASSERT_EQ 177
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 178
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_trylock
    mov x1, #0
    ASSERT_EQ 179
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_unlock
    mov x1, #0
    ASSERT_EQ 180
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_lock
    mov x1, #0
    ASSERT_EQ 181
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    ldr x1, =5000000
    bl lang_rt_rwlock_write_lock_timeout
    mov x1, #-110
    ASSERT_EQ 182
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_unlock
    mov x1, #0
    ASSERT_EQ 183
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_lock
    mov x1, #0
    ASSERT_EQ 184
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    ldr x1, =5000000
    bl lang_rt_rwlock_read_lock_timeout
    mov x1, #-110
    ASSERT_EQ 185
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 186
    /* Writer blocked behind a reader wakes on read_unlock. */
    LOAD_ADDR x1, .Lg_rw_counter
    str xzr, [x1]
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_lock
    mov x1, #0
    ASSERT_EQ 400
    LOAD_ADDR x0, .Lthread_rw_writer
    mov x1, #0
    bl lang_rt_thread_spawn
    LOAD_ADDR x1, .Lg_handle
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 401
    ldr x0, =20000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_read_unlock
    mov x1, #0
    ASSERT_EQ 402
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 403
    LOAD_ADDR x1, .Lg_rw_counter
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 404
    /* Reader blocked behind a writer wakes on write_unlock. */
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_lock
    mov x1, #0
    ASSERT_EQ 405
    LOAD_ADDR x0, .Lthread_rw_reader
    mov x1, #0
    bl lang_rt_thread_spawn
    LOAD_ADDR x1, .Lg_handle
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 406
    ldr x0, =20000000
    bl lang_rt_sleep_ns
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_write_unlock
    mov x1, #0
    ASSERT_EQ 407
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 408
    LOAD_ADDR x1, .Lg_thread_res
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 409
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_destroy
    mov x1, #0
    ASSERT_EQ 187
    LOAD_ADDR x1, .Lg_rwlock
    ldr x0, [x1]
    bl lang_rt_rwlock_destroy
    mov x1, #-22
    ASSERT_EQ 188

    /* ---- Condvar --------------------------------------------------- */
    bl lang_rt_mutex_create
    LOAD_ADDR x1, .Lg_cond_mutex
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 190
    bl lang_rt_cond_create
    LOAD_ADDR x1, .Lg_cond
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 191
    LOAD_ADDR x1, .Lg_cond_pred
    str xzr, [x1]
    LOAD_ADDR x1, .Lg_cond_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    mov x1, #0
    ASSERT_EQ 192
    LOAD_ADDR x0, .Lthread_signal
    mov x1, #0
    bl lang_rt_thread_spawn
    LOAD_ADDR x1, .Lg_handle
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 193
    LOAD_ADDR x1, .Lg_cond
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_cond_mutex
    ldr x1, [x1]
    bl lang_rt_cond_wait
    mov x1, #0
    ASSERT_EQ 194
    LOAD_ADDR x1, .Lg_cond_pred
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 195
    LOAD_ADDR x1, .Lg_cond_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 196
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 197
    LOAD_ADDR x1, .Lg_cond_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_lock
    mov x1, #0
    ASSERT_EQ 198
    LOAD_ADDR x1, .Lg_cond
    ldr x0, [x1]
    LOAD_ADDR x1, .Lg_cond_mutex
    ldr x1, [x1]
    ldr x2, =5000000
    bl lang_rt_cond_wait_timeout
    mov x1, #-110
    ASSERT_EQ 199
    LOAD_ADDR x1, .Lg_cond_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 200
    LOAD_ADDR x1, .Lg_cond
    ldr x0, [x1]
    bl lang_rt_cond_destroy
    mov x1, #0
    ASSERT_EQ 201
    LOAD_ADDR x1, .Lg_cond
    ldr x0, [x1]
    bl lang_rt_cond_destroy
    mov x1, #-22
    ASSERT_EQ 202
    LOAD_ADDR x1, .Lg_cond_mutex
    ldr x0, [x1]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 203

    /* ---- Once ------------------------------------------------------ */
    bl lang_rt_once_create
    LOAD_ADDR x1, .Lg_once
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 210
    LOAD_ADDR x1, .Lg_once_count
    str xzr, [x1]
    LOAD_ADDR x1, .Lg_once
    ldr x0, [x1]
    LOAD_ADDR x1, .Linit_once
    mov x2, #0
    bl lang_rt_once_call
    mov x1, #0
    ASSERT_EQ 211
    LOAD_ADDR x1, .Lg_once_count
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 212
    LOAD_ADDR x1, .Lg_once
    ldr x0, [x1]
    LOAD_ADDR x1, .Linit_once
    mov x2, #0
    bl lang_rt_once_call
    mov x1, #0
    ASSERT_EQ 213
    LOAD_ADDR x1, .Lg_once_count
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 214
    LOAD_ADDR x1, .Lg_once
    ldr x0, [x1]
    mov x1, #0
    mov x2, #0
    bl lang_rt_once_call
    mov x1, #-22
    ASSERT_EQ 215
    LOAD_ADDR x1, .Lg_once
    ldr x0, [x1]
    bl lang_rt_once_destroy
    mov x1, #0
    ASSERT_EQ 216
    LOAD_ADDR x1, .Lg_once
    ldr x0, [x1]
    bl lang_rt_once_destroy
    mov x1, #-22
    ASSERT_EQ 217
    bl lang_rt_once_create
    LOAD_ADDR x1, .Lg_once
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 218
    LOAD_ADDR x1, .Lg_once_count
    str xzr, [x1]
    mov x19, #0
.Lc_spawn_once:
    cmp x19, #4
    b.hs .Lc_spawned_once
    LOAD_ADDR x0, .Lthread_once
    mov x1, #0
    bl lang_rt_thread_spawn
    mov x21, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 219
    LOAD_ADDR x20, .Lg_arr
    str x21, [x20, x19, lsl #3]
    add x19, x19, #1
    b .Lc_spawn_once
.Lc_spawned_once:
    mov x19, #0
.Lc_join_once:
    cmp x19, #4
    b.hs .Lc_joined_once
    LOAD_ADDR x20, .Lg_arr
    ldr x0, [x20, x19, lsl #3]
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 220
    add x19, x19, #1
    b .Lc_join_once
.Lc_joined_once:
    LOAD_ADDR x1, .Lg_once_count
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 221
    LOAD_ADDR x1, .Lg_once
    ldr x0, [x1]
    bl lang_rt_once_destroy
    mov x1, #0
    ASSERT_EQ 222

    /* ---- Tasks + scheduler ----------------------------------------- */
    bl lang_rt_task_scheduler_workers
    mov x1, #4
    ASSERT_EQ 230
    mov x0, #2
    bl lang_rt_task_scheduler_init
    mov x1, #0
    ASSERT_EQ 231
    bl lang_rt_task_scheduler_workers
    mov x1, #2
    ASSERT_EQ 232
    mov x0, #2
    bl lang_rt_task_scheduler_init
    mov x1, #-16
    ASSERT_EQ 233
    LOAD_ADDR x1, .Lg_task_count
    str xzr, [x1]
    mov x19, #0
.Lc_spawn_tasks:
    cmp x19, #4
    b.hs .Lc_spawned_tasks
    LOAD_ADDR x0, .Ltask_counter
    mov x1, #0
    bl lang_rt_task_spawn
    mov x21, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 234
    LOAD_ADDR x20, .Lg_arr
    str x21, [x20, x19, lsl #3]
    add x19, x19, #1
    b .Lc_spawn_tasks
.Lc_spawned_tasks:
    mov x19, #0
.Lc_join_tasks:
    cmp x19, #4
    b.hs .Lc_joined_tasks
    LOAD_ADDR x20, .Lg_arr
    ldr x0, [x20, x19, lsl #3]
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 235
    add x19, x19, #1
    b .Lc_join_tasks
.Lc_joined_tasks:
    LOAD_ADDR x1, .Lg_task_count
    ldr x0, [x1]
    mov x1, #400
    ASSERT_EQ 236
    LOAD_ADDR x0, .Lstats
    mov x1, #96
    bl lang_rt_task_scheduler_stats
    mov x1, #0
    ASSERT_EQ 237
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #0]
    mov x1, #2
    ASSERT_EQ 238
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #8]
    mov x1, #2
    ASSERT_EQ 239
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #16]
    mov x1, #0
    ASSERT_EQ 240
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #24]
    mov x1, #0
    ASSERT_EQ 241
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #40]
    cmp x0, #4
    cset x0, hs
    mov x1, #1
    ASSERT_EQ 242
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #48]
    cmp x0, #4
    cset x0, hs
    mov x1, #1
    ASSERT_EQ 243
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #88]
    mov x1, #0
    ASSERT_EQ 244

    /* Delayed task. */
    LOAD_ADDR x1, .Lg_delayed_flag
    str xzr, [x1]
    bl lang_rt_monotonic_ns
    LOAD_ADDR x1, .Lg_val1
    str x0, [x1]
    LOAD_ADDR x0, .Ltask_delayed
    mov x1, #0
    ldr x2, =20000000
    bl lang_rt_task_spawn_delayed
    LOAD_ADDR x1, .Lg_handle
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 245
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 246
    bl lang_rt_monotonic_ns
    LOAD_ADDR x1, .Lg_val1
    ldr x1, [x1]
    sub x0, x0, x1
    ldr x1, =10000000
    cmp x0, x1
    cset x0, hs
    mov x1, #1
    ASSERT_EQ 247
    LOAD_ADDR x1, .Lg_delayed_flag
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 248
    LOAD_ADDR x0, .Lstats
    mov x1, #96
    bl lang_rt_task_scheduler_stats
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #32]
    mov x1, #0
    ASSERT_EQ 249

    /* Join timeout on a long-running task. */
    LOAD_ADDR x1, .Lg_task_sleep_done
    str xzr, [x1]
    LOAD_ADDR x0, .Ltask_sleep
    mov x1, #0
    bl lang_rt_task_spawn
    LOAD_ADDR x1, .Lg_handle
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 250
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    ldr x1, =1000000
    bl lang_rt_task_join_timeout
    mov x1, #-110
    ASSERT_EQ 251
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 252
    LOAD_ADDR x1, .Lg_task_sleep_done
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 253

    /* Task cancellation blocked on a channel. */
    mov x0, #1
    bl lang_rt_chan_create
    LOAD_ADDR x1, .Lg_chan
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 254
    LOAD_ADDR x0, .Lthread_chan_cancel
    mov x1, #0
    bl lang_rt_task_spawn
    LOAD_ADDR x1, .Lg_handle
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 255
    ldr x0, =20000000
    bl lang_rt_sleep_ns
    mov x1, #0
    ASSERT_EQ 256
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_task_cancel
    mov x1, #0
    ASSERT_EQ 257
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_task_join
    mov x1, #-125
    ASSERT_EQ 258
    LOAD_ADDR x1, .Lg_thread_res
    ldr x0, [x1]
    mov x1, #-125
    ASSERT_EQ 259
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    bl lang_rt_chan_close
    mov x1, #0
    ASSERT_EQ 260
    LOAD_ADDR x1, .Lg_chan
    ldr x0, [x1]
    bl lang_rt_chan_destroy
    mov x1, #0
    ASSERT_EQ 261

    /* Task self checks (cancelled/yield/shutdown -EDEADLK). */
    LOAD_ADDR x0, .Ltask_check
    mov x1, #0
    bl lang_rt_task_spawn
    LOAD_ADDR x1, .Lg_handle
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 262
    LOAD_ADDR x1, .Lg_handle
    ldr x0, [x1]
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 263
    LOAD_ADDR x1, .Lg_task_selfres
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 264

    /* Three tasks joining each other in a ring: whichever join would close
     * the cycle gets -EDEADLK, and the other two then complete with 0. */
    LOAD_ADDR x0, .Ltask_ring
    mov x1, #0
    bl lang_rt_task_spawn
    LOAD_ADDR x1, .Lg_ring_handles
    str x0, [x1]
    LOAD_ADDR x0, .Ltask_ring
    mov x1, #1
    bl lang_rt_task_spawn
    LOAD_ADDR x1, .Lg_ring_handles
    str x0, [x1, #8]
    LOAD_ADDR x0, .Ltask_ring
    mov x1, #2
    bl lang_rt_task_spawn
    LOAD_ADDR x1, .Lg_ring_handles
    str x0, [x1, #16]
    LOAD_ADDR x1, .Lg_ring_ready
    mov x2, #1
    stlr x2, [x1]
    LOAD_ADDR x0, .Lg_ring_done
    mov x1, #3
    bl .Lcb_wait_ge
    mov x1, #1
    ASSERT_EQ 265
    dmb ish
    LOAD_ADDR x1, .Lg_ring_results
    ldr x0, [x1]
    ldr x2, [x1, #8]
    add x0, x0, x2
    ldr x2, [x1, #16]
    add x0, x0, x2
    mov x1, #-35
    ASSERT_EQ 266
    /* The refused join left its target joinable. */
    LOAD_ADDR x2, .Lg_ring_results
    mov x3, #0
.Lring_find:
    ldr x4, [x2], #8
    add x3, x3, #1
    cbz x4, .Lring_find
    cmp x3, #3
    csel x3, xzr, x3, eq
    LOAD_ADDR x1, .Lg_ring_handles
    ldr x0, [x1, x3, lsl #3]
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 267

    /* ---- Timers ---------------------------------------------------- */
    LOAD_ADDR x0, .Ltimer_cb
    mov x1, #0
    bl lang_rt_timer_create
    LOAD_ADDR x1, .Lg_timer
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 270
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    ldr x1, =5000000
    bl lang_rt_timer_arm
    mov x1, #0
    ASSERT_EQ 271
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    bl lang_rt_timer_destroy
    mov x1, #-16
    ASSERT_EQ 272
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    bl lang_rt_timer_cancel
    mov x1, #0
    ASSERT_EQ 273
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    bl lang_rt_timer_destroy
    mov x1, #0
    ASSERT_EQ 274
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    bl lang_rt_timer_destroy
    mov x1, #-22
    ASSERT_EQ 275

    LOAD_ADDR x0, .Ltimer_cb
    mov x1, #0
    bl lang_rt_timer_create
    LOAD_ADDR x1, .Lg_timer2
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 276
    LOAD_ADDR x1, .Lg_timer2
    ldr x0, [x1]
    mov x1, #-1
    bl lang_rt_timer_arm
    mov x1, #-22
    ASSERT_EQ 277
    LOAD_ADDR x1, .Lg_timer_flag
    str xzr, [x1]
    LOAD_ADDR x1, .Lg_timer2
    ldr x0, [x1]
    ldr x1, =10000000
    bl lang_rt_timer_arm
    mov x1, #0
    ASSERT_EQ 278
    ldr x0, =60000000
    bl lang_rt_sleep_ns
    mov x1, #0
    ASSERT_EQ 279
    LOAD_ADDR x1, .Lg_timer_flag
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 280
    LOAD_ADDR x1, .Lg_timer2
    ldr x0, [x1]
    ldr x1, =100000000
    bl lang_rt_timer_arm
    mov x1, #0
    ASSERT_EQ 281
    LOAD_ADDR x1, .Lg_timer2
    ldr x0, [x1]
    ldr x1, =5000000
    bl lang_rt_timer_arm
    mov x1, #0
    ASSERT_EQ 282
    ldr x0, =40000000
    bl lang_rt_sleep_ns
    mov x1, #0
    ASSERT_EQ 283
    LOAD_ADDR x1, .Lg_timer_flag
    ldr x0, [x1]
    mov x1, #2
    ASSERT_EQ 284
    LOAD_ADDR x1, .Lg_timer2
    ldr x0, [x1]
    ldr x1, =200000000
    bl lang_rt_timer_arm
    mov x1, #0
    ASSERT_EQ 285
    LOAD_ADDR x1, .Lg_timer2
    ldr x0, [x1]
    bl lang_rt_timer_cancel
    mov x1, #0
    ASSERT_EQ 286
    ldr x0, =20000000
    bl lang_rt_sleep_ns
    mov x1, #0
    ASSERT_EQ 287
    LOAD_ADDR x1, .Lg_timer_flag
    ldr x0, [x1]
    mov x1, #2
    ASSERT_EQ 288
    LOAD_ADDR x1, .Lg_timer2
    ldr x0, [x1]
    bl lang_rt_timer_destroy
    mov x1, #0
    ASSERT_EQ 289
    LOAD_ADDR x1, .Lg_timer2
    ldr x0, [x1]
    bl lang_rt_timer_destroy
    mov x1, #-22
    ASSERT_EQ 290

    /* Owned-arg destructor, join_timeout, join, and close. */
    LOAD_ADDR x1, .Lg_timer_dtor
    str xzr, [x1]
    LOAD_ADDR x0, .Ltimer_cb
    LOAD_ADDR x1, .Lg_timer_dtor
    LOAD_ADDR x2, .Ltimer_dtor_cb
    bl lang_rt_timer_create_owned
    LOAD_ADDR x1, .Lg_timer
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 600
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    ldr x1, =5000000
    bl lang_rt_timer_arm
    mov x1, #0
    ASSERT_EQ 601
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    mov x1, #0
    bl lang_rt_timer_join_timeout
    mov x1, #-110
    ASSERT_EQ 602
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    bl lang_rt_timer_join
    mov x1, #0
    ASSERT_EQ 603
    LOAD_ADDR x1, .Lg_timer_dtor
    ldr x0, [x1]
    mov x1, #0
    ASSERT_EQ 604
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    bl lang_rt_timer_destroy
    mov x1, #0
    ASSERT_EQ 605
    LOAD_ADDR x1, .Lg_timer_dtor
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 606
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    bl lang_rt_timer_close
    mov x1, #-22
    ASSERT_EQ 607
    LOAD_ADDR x1, .Lg_timer_dtor
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 608
    LOAD_ADDR x1, .Lg_timer_dtor
    str xzr, [x1]
    LOAD_ADDR x0, .Ltimer_cb
    LOAD_ADDR x1, .Lg_timer_dtor
    LOAD_ADDR x2, .Ltimer_dtor_cb
    bl lang_rt_timer_create_owned
    LOAD_ADDR x1, .Lg_timer
    str x0, [x1]
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    ldr x1, =5000000
    bl lang_rt_timer_arm
    mov x1, #0
    ASSERT_EQ 609
    LOAD_ADDR x1, .Lg_timer
    ldr x0, [x1]
    bl lang_rt_timer_close
    mov x1, #0
    ASSERT_EQ 610
    LOAD_ADDR x1, .Lg_timer_dtor
    ldr x0, [x1]
    mov x1, #1
    ASSERT_EQ 611
    LOAD_ADDR x0, .Lstats
    mov x1, #96
    bl lang_rt_task_scheduler_stats
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #80]
    mov x1, #0
    ASSERT_EQ 291

    /* ---- Scheduler shutdown + restart ------------------------------ */
    mov x0, #-1
    bl lang_rt_task_scheduler_shutdown
    mov x1, #0
    ASSERT_EQ 292
    LOAD_ADDR x0, .Lstats
    mov x1, #96
    bl lang_rt_task_scheduler_stats
    mov x1, #0
    ASSERT_EQ 293
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #8]
    mov x1, #0
    ASSERT_EQ 294
    mov x0, #1
    bl lang_rt_task_scheduler_init
    mov x1, #0
    ASSERT_EQ 295
    bl lang_rt_task_scheduler_workers
    mov x1, #1
    ASSERT_EQ 296
    LOAD_ADDR x0, .Ltask_counter
    mov x1, #0
    bl lang_rt_task_spawn
    mov x19, x0
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 297
    mov x0, x19
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 298
    LOAD_ADDR x1, .Lg_task_count
    ldr x0, [x1]
    ldr x1, =500
    ASSERT_EQ 299
    mov x0, #0
    bl lang_rt_task_scheduler_shutdown
    mov x1, #0
    ASSERT_EQ 300
    mov x0, #-1
    bl lang_rt_task_scheduler_shutdown
    mov x1, #0
    ASSERT_EQ 301

    /* ---- Deterministic work stealing ------------------------------- */
    mov x0, #2
    bl lang_rt_task_scheduler_init
    mov x1, #0
    ASSERT_EQ 302
    LOAD_ADDR x1, .Lg_ws_ready
    str xzr, [x1]
    LOAD_ADDR x1, .Lg_ws_flag
    str xzr, [x1]
    LOAD_ADDR x1, .Lg_ws_counter
    str xzr, [x1]
    LOAD_ADDR x0, .Ltask_ws_gate
    mov x1, #0
    bl lang_rt_task_spawn
    LOAD_ADDR x1, .Lg_ws_gate_h
    str x0, [x1]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 303
    mov x19, #2000
.Lws_wait_ready:
    LOAD_ADDR x1, .Lg_ws_ready
    ldr x2, [x1]
    cbnz x2, .Lws_ready_ok
    ldr x0, =1000000
    bl lang_rt_sleep_ns
    subs x19, x19, #1
    b.ne .Lws_wait_ready
    mov x0, #0
    b .Lws_ready_check
.Lws_ready_ok:
    mov x0, #1
.Lws_ready_check:
    mov x1, #1
    ASSERT_EQ 304
    mov x19, #0
.Lws_spawn_loop:
    cmp x19, #8
    b.hs .Lws_spawned
    LOAD_ADDR x0, .Ltask_ws_inc
    mov x1, #0
    bl lang_rt_task_spawn
    LOAD_ADDR x20, .Lg_ws_handles
    str x0, [x20, x19, lsl #3]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 305
    add x19, x19, #1
    b .Lws_spawn_loop
.Lws_spawned:
    mov x19, #2000
.Lws_wait_done:
    LOAD_ADDR x1, .Lg_ws_counter
    ldr x2, [x1]
    cmp x2, #8
    b.hs .Lws_done_ok
    ldr x0, =1000000
    bl lang_rt_sleep_ns
    subs x19, x19, #1
    b.ne .Lws_wait_done
    mov x0, #0
    b .Lws_done_check
.Lws_done_ok:
    mov x0, #1
.Lws_done_check:
    mov x1, #1
    ASSERT_EQ 306
    LOAD_ADDR x1, .Lg_ws_flag
    ldr x0, [x1]
    mov x1, #0
    ASSERT_EQ 307
    LOAD_ADDR x1, .Lg_ws_flag
    mov x2, #1
    str x2, [x1]
    LOAD_ADDR x1, .Lg_ws_gate_h
    ldr x0, [x1]
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 308
    mov x19, #0
.Lws_join_loop:
    cmp x19, #8
    b.hs .Lws_joined
    LOAD_ADDR x20, .Lg_ws_handles
    ldr x0, [x20, x19, lsl #3]
    bl lang_rt_task_join
    mov x1, #0
    ASSERT_EQ 309
    add x19, x19, #1
    b .Lws_join_loop
.Lws_joined:
    LOAD_ADDR x1, .Lg_ws_counter
    ldr x0, [x1]
    mov x1, #8
    ASSERT_EQ 310
    LOAD_ADDR x0, .Lstats
    mov x1, #96
    bl lang_rt_task_scheduler_stats
    mov x1, #0
    ASSERT_EQ 311
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #8]
    mov x1, #2
    ASSERT_EQ 312
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #16]
    mov x1, #0
    ASSERT_EQ 313
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #24]
    mov x1, #0
    ASSERT_EQ 314
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #40]
    mov x1, #9
    ASSERT_EQ 315
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #48]
    mov x1, #9
    ASSERT_EQ 316
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #56]
    mov x1, #2
    ASSERT_EQ 317
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #64]
    mov x1, #2
    ASSERT_EQ 318
    mov x0, #0
    bl lang_rt_task_scheduler_shutdown
    mov x1, #0
    ASSERT_EQ 319
    LOAD_ADDR x0, .Lstats
    mov x1, #96
    bl lang_rt_task_scheduler_stats
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #8]
    mov x1, #0
    ASSERT_EQ 320
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #56]
    mov x1, #0
    ASSERT_EQ 321
    LOAD_ADDR x1, .Lstats
    ldr x0, [x1, #72]
    mov x1, #0
    ASSERT_EQ 322

    /* ---- Extended handle table capacity (> 4096 live handles) ------ */
    mov x21, #4200
    mov x19, #0
.Lcap_create:
    cmp x19, x21
    b.hs .Lcap_created
    bl lang_rt_mutex_create
    LOAD_ADDR x20, .Lg_cap_handles
    str x0, [x20, x19, lsl #3]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 323
    add x19, x19, #1
    b .Lcap_create
.Lcap_created:
    LOAD_ADDR x20, .Lg_cap_handles
    mov x2, #4096
    ldr x0, [x20, x2, lsl #3]
    bl lang_rt_mutex_lock
    mov x1, #0
    ASSERT_EQ 324
    LOAD_ADDR x20, .Lg_cap_handles
    mov x2, #4096
    ldr x0, [x20, x2, lsl #3]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 325
    LOAD_ADDR x20, .Lg_cap_handles
    mov x2, #4199
    ldr x0, [x20, x2, lsl #3]
    bl lang_rt_mutex_lock
    mov x1, #0
    ASSERT_EQ 326
    LOAD_ADDR x20, .Lg_cap_handles
    mov x2, #4199
    ldr x0, [x20, x2, lsl #3]
    bl lang_rt_mutex_unlock
    mov x1, #0
    ASSERT_EQ 327
    mov x19, #0
.Lcap_destroy:
    cmp x19, x21
    b.hs .Lcap_destroyed
    LOAD_ADDR x20, .Lg_cap_handles
    ldr x0, [x20, x19, lsl #3]
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 328
    add x19, x19, #1
    b .Lcap_destroy
.Lcap_destroyed:
    LOAD_ADDR x20, .Lg_cap_handles
    mov x2, #4096
    ldr x0, [x20, x2, lsl #3]   /* stale extended-slot handle */
    bl lang_rt_mutex_lock
    mov x1, #-22
    ASSERT_EQ 329

    /* ---- Cross-thread mutex wait-cycle detection -------------------- */
    bl lang_rt_mutex_create
    mov x19, x0             /* m1 */
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 344
    bl lang_rt_mutex_create
    mov x20, x0             /* m2 */
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 345
    LOAD_ADDR x21, .Lg_cyc_a
    str x19, [x21, #0]
    str x20, [x21, #8]
    str xzr, [x21, #16]
    LOAD_ADDR x22, .Lg_cyc_b
    add x22, x22, #16
    str x22, [x21, #24]
    str xzr, [x21, #32]
    LOAD_ADDR x21, .Lg_cyc_b
    str x20, [x21, #0]
    str x19, [x21, #8]
    str xzr, [x21, #16]
    LOAD_ADDR x22, .Lg_cyc_a
    add x22, x22, #16
    str x22, [x21, #24]
    str xzr, [x21, #32]
    LOAD_ADDR x0, .Lmutex_cycle_worker
    LOAD_ADDR x1, .Lg_cyc_a
    bl lang_rt_thread_spawn
    LOAD_ADDR x23, .Lg_cyc_h
    str x0, [x23, #0]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 346
    LOAD_ADDR x0, .Lmutex_cycle_worker
    LOAD_ADDR x1, .Lg_cyc_b
    bl lang_rt_thread_spawn
    LOAD_ADDR x23, .Lg_cyc_h
    str x0, [x23, #8]
    cmp x0, #0
    cset x0, ge
    mov x1, #1
    ASSERT_EQ 347
    LOAD_ADDR x23, .Lg_cyc_h
    ldr x0, [x23, #0]
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 348
    LOAD_ADDR x23, .Lg_cyc_h
    ldr x0, [x23, #8]
    bl lang_rt_thread_join
    mov x1, #0
    ASSERT_EQ 349
    mov x23, #0             /* any -EDEADLK observed? */
    LOAD_ADDR x21, .Lg_cyc_a
    ldr x0, [x21, #32]
    cbz x0, 1f
    mov x1, #-35
    ASSERT_EQ 350
    mov x23, #1
1:
    LOAD_ADDR x21, .Lg_cyc_b
    ldr x0, [x21, #32]
    cbz x0, 2f
    mov x1, #-35
    ASSERT_EQ 351
    mov x23, #1
2:
    cbnz x23, 3f
    mov x0, #1
    mov x1, #0
    ASSERT_EQ 352
3:
    mov x0, x19
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 353
    mov x0, x20
    bl lang_rt_mutex_destroy
    mov x1, #0
    ASSERT_EQ 354

    LOAD_ADDR x0, .Ls_conc_ok
    mov x1, #15
    bl lang_rt_print_str
    mov x0, #0
    bl lang_rt_exit

.section .note.GNU-stack,"",@progbits
