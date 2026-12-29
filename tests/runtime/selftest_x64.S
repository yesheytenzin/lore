# selftest_x64.S — freestanding x86-64 librt ABI v2 self-test program.
#
# Linked directly with src/runtime/librt_x64.o via `ld` (no libc, no CRT,
# no C compiler).  argv[1] selects one test mode so the Python harness can
# check stdout/stderr/exit status for each behavior independently.
#
# Build/run is driven by tests/runtime/test_librt.py.

.equ SYS_EXIT, 60

.macro FAIL
    jmp .Lfail
.endm


/* --------------------------------------------------------------------- */
.section .rodata

.Lstr_heap_ok:
    .ascii "heap-ok\n"
.Lstr_calc_ok:
    .ascii "calc-ok\n"
.Lstr_atomics_ok:
    .ascii "atomics-ok\n"
.Lstr_threads_ok:
    .ascii "threads-ok\n"
.Lstr_mutex_ok:
    .ascii "mutex-ok\n"
.Lstr_chan_ok:
    .ascii "chan-ok\n"
.Lstr_tasks_ok:
    .ascii "tasks-ok\n"

.Lstr_hi:
    .ascii "hi"
.Lstr_err:
    .ascii "err"
.Lstr_w:
    .ascii "W"
.Lstr_foo:
    .ascii "foo"
.Lstr_bar:
    .ascii "bar"
.Lstr_hello:
    .ascii "hello"
.Lstr_empty:
    .byte 0

.Lcode_r0001:
    .asciz "R0001"
.Lmsg_boom:
    .asciz "boom"
.Lmsg_bounds:
    .asciz "index out of bounds"
.Lname_main:
    .asciz "main"
.Lname_boom:
    .asciz "boom"
.Lfile_demo:
    .asciz "tests/demo.lore"
.Lmod_demo:
    .asciz "demo"

.align 8
frame_outer:
    .quad .Lname_main
    .quad .Lfile_demo
    .quad .Lmod_demo
    .long 10
    .long 1
frame_inner:
    .quad .Lname_boom
    .quad .Lfile_demo
    .quad .Lmod_demo
    .long 7
    .long 3

/* --------------------------------------------------------------------- */
.section .text
.globl _start
.type _start, @function
_start:
    movq (%rsp), %rax          /* argc */
    cmpq $2, %rax
    jb .Lusage
    movq 16(%rsp), %rax        /* argv[1] */
    movzbl (%rax), %eax
    cmpl $0x61, %eax           /* 'a' abi */
    je .Lmode_abi
    cmpl $0x70, %eax           /* 'p' print */
    je .Lmode_print
    cmpl $0x68, %eax           /* 'h' heap */
    je .Lmode_heap
    cmpl $0x73, %eax           /* 's' strings */
    je .Lmode_str
    cmpl $0x63, %eax           /* 'c' calc */
    je .Lmode_calc
    cmpl $0x75, %eax           /* 'u' stubs */
    je .Lmode_atomics
    cmpl $0x74, %eax           /* 't' direct trap */
    je .Lmode_trap
    cmpl $0x66, %eax           /* 'f' frame trap */
    je .Lmode_frame
    cmpl $0x67, %eax           /* 'g' frame pop/backtrace */
    je .Lmode_frame_pop
    cmpl $0x46, %eax           /* 'F' fatal/assert */
    je .Lmode_fatal
    cmpl $0x78, %eax           /* 'x' exit 7 */
    je .Lmode_exit
    cmpl $0x62, %eax           /* 'b' bounds check trap */
    je .Lmode_bounds
    cmpl $0x42, %eax           /* 'B' direct trap_bounds */
    je .Lmode_trap_bounds
    cmpl $0x6f, %eax           /* 'o' overflow add */
    je .Lmode_overflow
    cmpl $0x4f, %eax           /* 'O' trap_overflow */
    je .Lmode_trap_overflow
    cmpl $0x64, %eax           /* 'd' divide by zero */
    je .Lmode_divzero
    cmpl $0x44, %eax           /* 'D' trap_divzero */
    je .Lmode_trap_divzero
    cmpl $0x6d, %eax           /* 'm' MIN % -1 */
    je .Lmode_mod_edge
    cmpl $0x6e, %eax           /* 'n' neg INT64_MIN */
    je .Lmode_neg_edge
    cmpl $0x54, %eax           /* 'T' threads */
    je .Lmode_threads
    cmpl $0x4d, %eax           /* 'M' mutex */
    je .Lmode_mutex
    cmpl $0x43, %eax           /* 'C' channels */
    je .Lmode_chan
    cmpl $0x4b, %eax           /* 'K' tasks */
    je .Lmode_tasks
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

/* ---- 'a': ABI version ----------------------------------------------- */
.Lmode_abi:
    call lang_rt_abi_version
    cmpq $2, %rax
    jne .Lfail
    movq %rax, %rdi
    call lang_rt_print_u64
    call lang_rt_print_nl
    jmp .Lsuccess

/* ---- 'p': print / write surface ------------------------------------- */
.Lmode_print:
    leaq .Lstr_hi(%rip), %rdi
    movl $2, %esi
    call lang_rt_print_str
    call lang_rt_print_nl

    movl $-42, %edi
    call lang_rt_print_i32
    call lang_rt_print_nl

    movabsq $0x8000000000000000, %rdi
    call lang_rt_print_i64
    call lang_rt_print_nl

    movl $0xffffffff, %edi
    call lang_rt_print_u32
    call lang_rt_print_nl

    movq $-1, %rdi
    call lang_rt_print_u64
    call lang_rt_print_nl

    movl $1, %edi
    call lang_rt_print_bool
    call lang_rt_print_nl

    xorl %edi, %edi
    call lang_rt_print_bool
    call lang_rt_print_nl

    leaq .Lstr_err(%rip), %rdi
    movl $3, %esi
    call lang_rt_eprint_str
    call lang_rt_eprint_nl

    movl $1, %edi
    leaq .Lstr_w(%rip), %rsi
    movl $1, %edx
    call lang_rt_write
    cmpq $1, %rax
    jne .Lfail
    jmp .Lsuccess

/* ---- 'h': heap alloc/free/realloc ----------------------------------- */
.Lmode_heap:
    movl $32, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    testq $15, %rax
    jnz .Lfail
    movq %rax, %r12
    movabsq $0x1122334455667788, %rax
    movq %rax, (%r12)

    movq %r12, %rdi
    movl $4096, %esi
    call lang_rt_realloc
    testq %rax, %rax
    jz .Lfail
    testq $15, %rax
    jnz .Lfail
    movq %rax, %r12
    movabsq $0x1122334455667788, %rax
    cmpq %rax, (%r12)
    jne .Lfail
    movabsq $0x8877665544332211, %rax
    movq %rax, 4088(%r12)

    /* shrink keeps the same pointer and data */
    movq %r12, %rdi
    movl $16, %esi
    call lang_rt_realloc
    cmpq %r12, %rax
    jne .Lfail
    movabsq $0x1122334455667788, %rax
    cmpq %rax, (%r12)
    jne .Lfail

    movq %r12, %rdi
    call lang_rt_free

    movl $64, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    testq $15, %rax
    jnz .Lfail
    movq %rax, %r13
    movq $99, (%r13)
    movq %r13, %rdi
    call lang_rt_free

    xorl %edi, %edi
    call lang_rt_free

    xorl %edi, %edi
    movl $40, %esi
    call lang_rt_realloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %r13
    movq %r13, %rdi
    xorl %esi, %esi
    call lang_rt_realloc
    testq %rax, %rax
    jnz .Lfail

    /* allocation larger than the default 64 KiB chunk */
    movl $131072, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    testq $15, %rax
    jnz .Lfail
    movq %rax, %r13
    movq $0x5a, (%r13)
    movq $0xa5, 131064(%r13)
    movq %r13, %rdi
    call lang_rt_free

    movl $131072, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, %rdi
    call lang_rt_free

    leaq .Lstr_heap_ok(%rip), %rdi
    movl $8, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* ---- 's': string helpers -------------------------------------------- */
.Lmode_str:
    leaq .Lstr_hello(%rip), %rdi
    movl $5, %esi
    call lang_rt_str_len
    cmpq $5, %rax
    jne .Lfail

    leaq .Lstr_foo(%rip), %rdi
    movl $3, %esi
    leaq .Lstr_bar(%rip), %rdx
    movl $3, %ecx
    call lang_rt_str_concat
    testq %rax, %rax
    jz .Lfail
    cmpq $6, %rdx
    jne .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    movl $6, %esi
    call lang_rt_print_str
    call lang_rt_print_nl
    movq %r12, %rdi
    call lang_rt_free

    leaq .Lstr_empty(%rip), %rdi
    xorl %esi, %esi
    leaq .Lstr_empty(%rip), %rdx
    xorl %ecx, %ecx
    call lang_rt_str_concat
    testq %rax, %rax
    jz .Lfail
    testq %rdx, %rdx
    jnz .Lfail
    movq %rax, %rdi
    call lang_rt_free
    jmp .Lsuccess

/* ---- 'c': checked arithmetic success paths -------------------------- */
.Lmode_calc:
    movl $20, %edi
    movl $22, %esi
    call lang_rt_add_i32
    cmpl $42, %eax
    jne .Lfail

    movl $-5, %edi
    movl $3, %esi
    call lang_rt_add_i32
    cmpl $-2, %eax
    jne .Lfail

    movl $10, %edi
    movl $3, %esi
    call lang_rt_sub_i32
    cmpl $7, %eax
    jne .Lfail

    movl $6, %edi
    movl $7, %esi
    call lang_rt_mul_i32
    cmpl $42, %eax
    jne .Lfail

    movl $5, %edi
    call lang_rt_neg_i32
    cmpl $-5, %eax
    jne .Lfail

    movl $0x10000000, %edi
    movl $1, %esi
    call lang_rt_add_i64
    movabsq $0x10000001, %rcx
    cmpq %rcx, %rax
    jne .Lfail

    xorl %edi, %edi
    movl $5, %esi
    call lang_rt_sub_i64
    cmpq $-5, %rax
    jne .Lfail

    movl $0x100000, %edi
    movl $0x100000, %esi
    call lang_rt_mul_i64
    movabsq $0x10000000000, %rcx
    cmpq %rcx, %rax
    jne .Lfail

    movq $-7, %rdi
    call lang_rt_neg_i64
    cmpq $7, %rax
    jne .Lfail

    movl $-7, %edi
    movl $2, %esi
    call lang_rt_div_i32
    cmpl $-3, %eax
    jne .Lfail

    movl $-7, %edi
    movl $2, %esi
    call lang_rt_mod_i32
    cmpl $-1, %eax
    jne .Lfail

    movq $-9, %rdi
    movl $4, %esi
    call lang_rt_div_i64
    cmpq $-2, %rax
    jne .Lfail

    movq $-9, %rdi
    movl $4, %esi
    call lang_rt_mod_i64
    cmpq $-1, %rax
    jne .Lfail

    movl $0xffffffff, %edi
    movl $2, %esi
    call lang_rt_div_u32
    cmpl $0x7fffffff, %eax
    jne .Lfail

    movl $0xffffffff, %edi
    movl $2, %esi
    call lang_rt_mod_u32
    cmpl $1, %eax
    jne .Lfail

    movq $-1, %rdi
    movl $10, %esi
    call lang_rt_div_u64
    movabsq $0x1999999999999999, %rcx
    cmpq %rcx, %rax
    jne .Lfail

    movq $-1, %rdi
    movl $10, %esi
    call lang_rt_mod_u64
    cmpq $5, %rax
    jne .Lfail

    movl $2, %edi
    movl $3, %esi
    call lang_rt_bounds

    movl $1, %edi
    call lang_rt_assert

    /* memcpy/memset on a stack buffer (32 bytes preserves 16B alignment) */
    subq $32, %rsp
    movq %rsp, %rdi
    movl $0x63, %esi
    movl $8, %edx
    call lang_rt_memset
    cmpq %rsp, %rax
    jne .Lfail
    cmpb $0x63, (%rsp)
    jne .Lfail
    cmpb $0x63, 7(%rsp)
    jne .Lfail
    movq %rsp, %rdi
    leaq .Lstr_hello(%rip), %rsi
    movl $5, %edx
    call lang_rt_memcpy
    cmpq %rsp, %rax
    jne .Lfail
    cmpb $0x68, (%rsp)        /* 'h' */
    jne .Lfail
    cmpb $0x6f, 4(%rsp)       /* 'o' */
    jne .Lfail
    addq $32, %rsp

    leaq .Lstr_calc_ok(%rip), %rdi
    movl $8, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* ---- 'u': atomics and raw futex primitives -------------------------- */
.Lmode_atomics:
    leaq test_atomic_word(%rip), %r12
    movq %r12, %rdi
    movl $10, %esi
    movl $2, %edx              /* Release */
    call lang_rt_atomic_store_i64
    testq %rax, %rax
    jnz .Lfail

    movq %r12, %rdi
    movl $1, %esi              /* Acquire */
    call lang_rt_atomic_load_i64
    cmpq $10, %rax
    jne .Lfail

    movq %r12, %rdi
    movl $5, %esi
    xorl %edx, %edx            /* Relaxed */
    call lang_rt_atomic_fetch_add_i64
    cmpq $10, %rax
    jne .Lfail

    movq %r12, %rdi
    movl $4, %esi              /* SeqCst */
    call lang_rt_atomic_load_i64
    cmpq $15, %rax
    jne .Lfail

    movq %r12, %rdi
    movl $3, %esi
    movl $3, %edx              /* AcqRel */
    call lang_rt_atomic_fetch_sub_i64
    cmpq $15, %rax
    jne .Lfail

    movq %r12, %rdi
    movl $12, %esi
    movl $99, %edx
    movl $3, %ecx
    call lang_rt_atomic_cas_i64
    cmpq $12, %rax
    jne .Lfail

    movq %r12, %rdi
    movl $12, %esi
    movl $100, %edx
    movl $3, %ecx
    call lang_rt_atomic_cas_i64
    cmpq $99, %rax
    jne .Lfail

    movq %r12, %rdi
    movl $7, %esi
    movl $4, %edx
    call lang_rt_atomic_swap_i64
    cmpq $99, %rax
    jne .Lfail

    movq %r12, %rdi
    movl $0, %esi
    call lang_rt_atomic_load_i64
    cmpq $7, %rax
    jne .Lfail

    movq %r12, %rdi
    movl $42, %esi
    movl $4, %edx              /* SeqCst */
    call lang_rt_atomic_store_i64
    movq %r12, %rdi
    movl $4, %esi
    call lang_rt_atomic_load_i64
    cmpq $42, %rax
    jne .Lfail

    /* futex wait mismatch -> -EAGAIN; wake with no waiters -> 0 */
    leaq test_futex_word(%rip), %r12
    movl $0, (%r12)
    movq %r12, %rdi
    movl $1, %esi
    xorl %edx, %edx
    call lang_rt_futex_wait
    cmpq $-11, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $1, %esi
    call lang_rt_futex_wake
    cmpq $0, %rax
    jne .Lfail
    /* matching value with 1 ms timeout -> -ETIMEDOUT */
    movq %r12, %rdi
    xorl %esi, %esi
    movl $1000000, %edx
    call lang_rt_futex_wait
    cmpq $-110, %rax
    jne .Lfail
    leaq .Lstr_atomics_ok(%rip), %rdi
    movl $11, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* ---- 'T': concurrent OS threads with atomic counter ----------------- */
.Lmode_threads:
    leaq test_counter(%rip), %rax
    movq $0, (%rax)
    xorl %r12d, %r12d
.Lmt_spawn_loop:
    cmpq $8, %r12
    jae .Lmt_spawned
    leaq thread_inc_worker(%rip), %rdi
    leaq test_counter(%rip), %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq test_handles(%rip), %rcx
    movq %rax, (%rcx,%r12,8)
    incq %r12
    jmp .Lmt_spawn_loop
.Lmt_spawned:
    xorl %r12d, %r12d
.Lmt_join_loop:
    cmpq $8, %r12
    jae .Lmt_joined
    leaq test_handles(%rip), %rcx
    movq (%rcx,%r12,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r12
    jmp .Lmt_join_loop
.Lmt_joined:
    call lang_rt_thread_yield
    testq %rax, %rax
    jnz .Lfail
    movq test_counter(%rip), %rax
    movq $8000, %rcx
    cmpq %rcx, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_thread_join
    cmpq $-22, %rax
    jne .Lfail
    leaq .Lstr_threads_ok(%rip), %rdi
    movl $11, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* ---- 'M': futex mutex contention ------------------------------------ */
.Lmode_mutex:
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_mutex_trylock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_trylock
    cmpq $-16, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    leaq test_mutex_arg(%rip), %rax
    movq %r12, (%rax)
    leaq test_counter(%rip), %rcx
    movq %rcx, 8(%rax)
    movq $0, (%rcx)
    xorl %r13d, %r13d
.Lmm_spawn_loop:
    cmpq $4, %r13
    jae .Lmm_spawned
    leaq mutex_worker(%rip), %rdi
    leaq test_mutex_arg(%rip), %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq test_handles(%rip), %rcx
    movq %rax, (%rcx,%r13,8)
    incq %r13
    jmp .Lmm_spawn_loop
.Lmm_spawned:
    xorl %r13d, %r13d
.Lmm_join_loop:
    cmpq $4, %r13
    jae .Lmm_joined
    leaq test_handles(%rip), %rcx
    movq (%rcx,%r13,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r13
    jmp .Lmm_join_loop
.Lmm_joined:
    movq test_counter(%rip), %rax
    movq $4000, %rcx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq $999, %rdi
    call lang_rt_mutex_lock
    cmpq $-22, %rax
    jne .Lfail
    leaq .Lstr_mutex_ok(%rip), %rdi
    movl $9, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* ---- 'C': bounded channels, blocking producer/consumer --------------- */
.Lmode_chan:
    movl $4, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq $11, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq $22, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq $33, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    testq %rax, %rax
    jnz .Lfail
    movq test_chan_out(%rip), %rax
    cmpq $11, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    testq %rax, %rax
    jnz .Lfail
    movq test_chan_out(%rip), %rax
    cmpq $22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    testq %rax, %rax
    jnz .Lfail
    movq test_chan_out(%rip), %rax
    cmpq $33, %rax
    jne .Lfail
    /* recv size mismatch leaves message queued */
    movq $44, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $4, %edx
    call lang_rt_chan_recv
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    testq %rax, %rax
    jnz .Lfail
    movq test_chan_out(%rip), %rax
    cmpq $44, %rax
    jne .Lfail
    /* close semantics */
    movq %r12, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    cmpq $-61, %rax
    jne .Lfail
    movq $55, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    cmpq $-32, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail
    /* blocking producer/consumer with capacity 2 */
    movl $2, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    leaq chan_producer(%rip), %rdi
    movq %r12, %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    xorl %r14d, %r14d
.Lch_cons_loop:
    cmpq $200, %r14
    jae .Lch_cons_done
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    testq %rax, %rax
    jnz .Lfail
    movq test_chan_out(%rip), %rax
    cmpq %r14, %rax
    jne .Lfail
    incq %r14
    jmp .Lch_cons_loop
.Lch_cons_done:
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail
    leaq .Lstr_chan_ok(%rip), %rdi
    movl $8, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* ---- 'K': tasks, yield and cooperative cancellation ------------------ */
.Lmode_tasks:
    leaq test_counter(%rip), %rax
    movq $0, (%rax)
    leaq thread_inc_worker(%rip), %rdi
    leaq test_counter(%rip), %rsi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_task_join
    testq %rax, %rax
    jnz .Lfail
    movq test_counter(%rip), %rax
    movq $1000, %rcx
    cmpq %rcx, %rax
    jne .Lfail
    call lang_rt_task_yield
    testq %rax, %rax
    jnz .Lfail
    leaq test_task_flag(%rip), %rax
    movq $0, (%rax)
    leaq task_cancel_worker(%rip), %rdi
    leaq test_task_flag(%rip), %rsi
    call lang_rt_task_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq $1000000, %r13
.Ltk_wait_flag:
    leaq test_task_flag(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_atomic_load_i64
    testq %rax, %rax
    jnz .Ltk_flag_set
    call lang_rt_task_yield
    decq %r13
    jnz .Ltk_wait_flag
    jmp .Lfail
.Ltk_flag_set:
    movq %r12, %rdi
    call lang_rt_task_cancel
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_task_join
    cmpq $-125, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_task_cancel
    cmpq $-22, %rax
    jne .Lfail
    call lang_rt_task_cancelled
    testq %rax, %rax
    jnz .Lfail
    leaq .Lstr_tasks_ok(%rip), %rdi
    movl $9, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* ---- concurrency worker functions ----------------------------------- */
thread_inc_worker:
    pushq %r12
    pushq %r13
    pushq %r14
    movq %rdi, %r12
    movl $1000, %r13d
.Ltiw_loop:
    movq %r12, %rdi
    movl $1, %esi
    xorl %edx, %edx
    call lang_rt_atomic_fetch_add_i64
    decq %r13
    jnz .Ltiw_loop
    popq %r14
    popq %r13
    popq %r12
    ret

mutex_worker:
    pushq %r12
    pushq %r13
    pushq %r14
    movq (%rdi), %r12
    movq 8(%rdi), %r13
    movl $1000, %r14d
.Lmw_loop:
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    incq (%r13)
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    decq %r14
    jnz .Lmw_loop
    popq %r14
    popq %r13
    popq %r12
    ret

chan_producer:
    pushq %r12
    pushq %r13
    pushq %r14
    subq $16, %rsp
    movq %rdi, %r12
    xorl %r13d, %r13d
.Lcp_loop:
    cmpq $200, %r13
    jae .Lcp_done
    movq %r13, (%rsp)
    movq %r12, %rdi
    movq %rsp, %rsi
    movl $8, %edx
    call lang_rt_chan_send
    testq %rax, %rax
    jnz .Lfail
    incq %r13
    jmp .Lcp_loop
.Lcp_done:
    addq $16, %rsp
    popq %r14
    popq %r13
    popq %r12
    ret

task_cancel_worker:
    pushq %r12
    pushq %r13
    pushq %r14
    movq %rdi, %r12
    movq %r12, %rdi
    movl $1, %esi
    xorl %edx, %edx
    call lang_rt_atomic_store_i64
.Ltcw_loop:
    call lang_rt_task_cancelled
    testq %rax, %rax
    jnz .Ltcw_done
    call lang_rt_task_yield
    jmp .Ltcw_loop
.Ltcw_done:
    popq %r14
    popq %r13
    popq %r12
    ret

/* ---- 't': direct lang_rt_trap --------------------------------------- */
.Lmode_trap:
    leaq .Lcode_r0001(%rip), %rdi
    leaq .Lmsg_boom(%rip), %rsi
    call lang_rt_trap
    jmp .Lfail

/* ---- 'f': active frames appended to trap stderr --------------------- */
.Lmode_frame:
    leaq frame_outer(%rip), %rdi
    call lang_rt_frame_push
    leaq frame_inner(%rip), %rdi
    call lang_rt_frame_push
    leaq .Lcode_r0001(%rip), %rdi
    leaq .Lmsg_bounds(%rip), %rsi
    call lang_rt_trap
    jmp .Lfail

/* ---- 'g': pop/reset/backtrace_print --------------------------------- */
.Lmode_frame_pop:
    leaq frame_outer(%rip), %rdi
    call lang_rt_frame_push
    leaq frame_inner(%rip), %rdi
    call lang_rt_frame_push
    call lang_rt_frame_pop
    movl $1, %edi
    call lang_rt_backtrace_print
    call lang_rt_frame_reset
    movl $1, %edi
    call lang_rt_backtrace_print
    jmp .Lsuccess

/* ---- 'F': failed assert -> fatal exit 1 ----------------------------- */
.Lmode_fatal:
    xorl %edi, %edi
    call lang_rt_assert
    jmp .Lfail

/* ---- 'x': lang_rt_exit(7) ------------------------------------------- */
.Lmode_exit:
    movl $7, %edi
    call lang_rt_exit
    jmp .Lusage

/* ---- trap helper modes ---------------------------------------------- */
.Lmode_bounds:
    movl $3, %edi
    movl $3, %esi
    call lang_rt_bounds
    jmp .Lfail

.Lmode_trap_bounds:
    call lang_rt_trap_bounds
    jmp .Lfail

.Lmode_overflow:
    movl $0x7fffffff, %edi
    movl $1, %esi
    call lang_rt_add_i32
    jmp .Lfail

.Lmode_trap_overflow:
    call lang_rt_trap_overflow
    jmp .Lfail

.Lmode_divzero:
    movl $1, %edi
    xorl %esi, %esi
    call lang_rt_div_i32
    jmp .Lfail

.Lmode_trap_divzero:
    call lang_rt_trap_divzero
    jmp .Lfail

.Lmode_mod_edge:
    movabsq $0x8000000000000000, %rdi
    movq $-1, %rsi
    call lang_rt_mod_i64
    jmp .Lfail

.Lmode_neg_edge:
    movabsq $0x8000000000000000, %rdi
    call lang_rt_neg_i64
    jmp .Lfail

/* --------------------------------------------------------------------- */
.section .bss
.align 8
test_atomic_word:
    .zero 8
test_futex_word:
    .zero 8
test_counter:
    .zero 8
test_chan_value:
    .zero 8
test_chan_out:
    .zero 8
test_task_flag:
    .zero 8
.align 8
test_handles:
    .zero 8 * 16
test_mutex_arg:
    .zero 16

/* Non-executable stack note for GNU ld. */
.section .note.GNU-stack,"",@progbits
