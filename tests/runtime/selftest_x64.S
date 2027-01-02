# selftest_x64.S — freestanding x86-64 librt ABI v6 self-test program.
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
.Lstr_atomics2_ok:
    .ascii "atomics2-ok\n"
.Lstr_chan2_ok:
    .ascii "chan2-ok\n"
.Lstr_rwlock_ok:
    .ascii "rwlock-ok\n"
.Lstr_sync_ok:
    .ascii "sync-ok\n"
.Lstr_selfdl_ok:
    .ascii "selfdead-ok\n"
.Lstr_lockpayload_ok:
    .ascii "lockpayload-ok\n"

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
    cmpl $0x6a, %eax           /* 'j' raw frame-pointer walk */
    je .Lmode_fp_backtrace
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
    cmpl $0x41, %eax           /* 'A' extended atomics */
    je .Lmode_atomics2
    cmpl $0x4e, %eax           /* 'N' channel try/typed */
    je .Lmode_chan2
    cmpl $0x57, %eax           /* 'W' rwlock */
    je .Lmode_rwlock
    cmpl $0x56, %eax           /* 'V' condvar/once */
    je .Lmode_sync
    cmpl $0x45, %eax           /* 'E' mutex self-deadlock diagnostics */
    je .Lmode_selfdead
    cmpl $0x59, %eax           /* 'Y' mutex/rwlock payload guards */
    je .Lmode_lockpayload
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
    cmpq $6, %rax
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

    /* Deterministic allocator stress: 64 live blocks across all small size
     * classes plus split/refill cycles and canary checks. */
    leaq test_alloc_ptrs(%rip), %r14
    xorl %r15d, %r15d
.Lheap_fill:
    cmpq $64, %r15
    jae .Lheap_fill_done
    movq %r15, %rax
    imulq $53, %rax, %rax
    addq $17, %rax
    movq %rax, %r12           /* size */
    movq %r12, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    testq $15, %rax
    jnz .Lfail
    movq %rax, (%r14,%r15,8)
    movb %r15b, (%rax)
    leaq -1(%rax,%r12), %rdx
    movb %r15b, (%rdx)
    incq %r15
    jmp .Lheap_fill
.Lheap_fill_done:
    xorl %r15d, %r15d
.Lheap_free_even:
    cmpq $64, %r15
    jae .Lheap_refill_start
    testq $1, %r15
    jnz .Lheap_free_even_next
    movq (%r14,%r15,8), %rdi
    call lang_rt_free
.Lheap_free_even_next:
    incq %r15
    jmp .Lheap_free_even
.Lheap_refill_start:
    xorl %r15d, %r15d
.Lheap_refill:
    cmpq $64, %r15
    jae .Lheap_verify_start
    testq $1, %r15
    jnz .Lheap_refill_next
    movq %r15, %rax
    imulq $97, %rax, %rax
    addq $31, %rax
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    movq %rax, (%r14,%r15,8)
    movq %r15, %r13
    xorb $0x5a, %r13b
    movb %r13b, (%rax)
    leaq -1(%rax,%r12), %rdx
    movb %r13b, (%rdx)
.Lheap_refill_next:
    incq %r15
    jmp .Lheap_refill
.Lheap_verify_start:
    xorl %r15d, %r15d
.Lheap_verify:
    cmpq $64, %r15
    jae .Lheap_free_all_start
    movq (%r14,%r15,8), %rax
    movq %r15, %r13
    testq $1, %r15
    jnz .Lheap_ver_odd
    movq %r15, %r12
    imulq $97, %r12, %r12
    addq $31, %r12
    xorb $0x5a, %r13b
    jmp .Lheap_ver_cmp
.Lheap_ver_odd:
    movq %r15, %r12
    imulq $53, %r12, %r12
    addq $17, %r12
.Lheap_ver_cmp:
    cmpb %r13b, (%rax)
    jne .Lfail
    leaq -1(%rax,%r12), %rdx
    cmpb %r13b, (%rdx)
    jne .Lfail
    incq %r15
    jmp .Lheap_verify
.Lheap_free_all_start:
    xorl %r15d, %r15d
.Lheap_free_all:
    cmpq $64, %r15
    jae .Lheap_churn_start
    movq (%r14,%r15,8), %rdi
    call lang_rt_free
    incq %r15
    jmp .Lheap_free_all
.Lheap_churn_start:
    movl $512, %r15d
.Lheap_churn:
    movq %r15, %rax
    andq $15, %rax
    imulq $97, %rax, %rax
    addq $16, %rax
    movq %rax, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lfail
    testq $15, %rax
    jnz .Lfail
    movb $0x5a, (%rax)
    movq %rax, %rdi
    call lang_rt_free
    decq %r15
    jnz .Lheap_churn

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

/* ---- 'E': mutex ownership / self-deadlock diagnostics ---------------- */
/* A thread that re-locks a mutex it already owns must get -EDEADLK from
 * lock()/lock_timeout() instead of blocking forever, while trylock() keeps
 * reporting -EBUSY and an unlocked mutex remains fully usable. */
.Lmode_selfdead:
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_lock
    cmpq $-35, %rax           /* -EDEADLK */
    jne .Lfail
    movq %r12, %rdi
    movq $-1, %rsi
    call lang_rt_mutex_lock_timeout
    cmpq $-35, %rax
    jne .Lfail
    movq %r12, %rdi
    movq $0, %rsi
    call lang_rt_mutex_lock_timeout
    cmpq $-110, %rax          /* timed waits keep -ETIMEDOUT */
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_trylock
    cmpq $-16, %rax           /* -EBUSY */
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    /* Ownership was cleared: locking again succeeds and unlocks cleanly. */
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    /* Cross-thread wait-cycle detection: A owns m1, B owns m2, then each
     * tries to lock the other's mutex.  At least one waiter must observe
     * the cycle and return -EDEADLK instead of hanging; the other either
     * also detects it or acquires after the detector releases its own lock. */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13            /* m1 */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r14            /* m2 */
    movq %r13, cycle_arg_a(%rip)
    movq %r14, cycle_arg_a+8(%rip)
    movq $0, cycle_arg_a+16(%rip)
    leaq cycle_arg_b+16(%rip), %rax
    movq %rax, cycle_arg_a+24(%rip)
    movq $0, cycle_arg_a+32(%rip)
    movq %r14, cycle_arg_b(%rip)
    movq %r13, cycle_arg_b+8(%rip)
    movq $0, cycle_arg_b+16(%rip)
    leaq cycle_arg_a+16(%rip), %rax
    movq %rax, cycle_arg_b+24(%rip)
    movq $0, cycle_arg_b+32(%rip)
    leaq mutex_cycle_worker(%rip), %rdi
    leaq cycle_arg_a(%rip), %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r15
    leaq mutex_cycle_worker(%rip), %rdi
    leaq cycle_arg_b(%rip), %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %rbx
    movq %r15, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    movq %rbx, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    movq cycle_arg_a+32(%rip), %rax
    testq %rax, %rax
    jz .Lcyc_a_ok
    cmpq $-35, %rax
    jne .Lfail
    movq $1, %rcx
    jmp .Lcyc_a_done
.Lcyc_a_ok:
    xorl %ecx, %ecx
.Lcyc_a_done:
    movq cycle_arg_b+32(%rip), %rax
    testq %rax, %rax
    jz .Lcyc_b_ok
    cmpq $-35, %rax
    jne .Lfail
    movq $1, %rdx
    jmp .Lcyc_b_done
.Lcyc_b_ok:
    xorl %edx, %edx
.Lcyc_b_done:
    orq %rdx, %rcx
    testq %rcx, %rcx
    jz .Lfail                 /* neither waiter detected the cycle */
    movq %r13, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq %r14, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    leaq .Lstr_selfdl_ok(%rip), %rdi
    movl $12, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* ---- 'Y': embedded mutex/rwlock payload creation and access ---------- */
.Lmode_lockpayload:
    /* Invalid payload sizes are rejected without creating a handle. */
    movq $0, %rdi
    leaq test_chan_value(%rip), %rsi
    call lang_rt_mutex_create_typed
    cmpq $-22, %rax
    jne .Lfail
    movq $257, %rdi
    leaq test_chan_value(%rip), %rsi
    call lang_rt_mutex_create_typed
    cmpq $-22, %rax
    jne .Lfail
    movq $0, %rdi
    leaq .Lstr_hi(%rip), %rsi
    call lang_rt_rwlock_create_typed
    cmpq $-22, %rax
    jne .Lfail

    /* Mutex payload initialized from init, read, updated, read again. */
    movabsq $0x1122334455667788, %rax
    movq %rax, test_chan_value(%rip)
    movq $8, %rdi
    leaq test_chan_value(%rip), %rsi
    call lang_rt_mutex_create_typed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq $0, test_chan_out(%rip)
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_get
    testq %rax, %rax
    jnz .Lfail
    movq test_chan_out(%rip), %rax
    movq $0x1122334455667788, %rcx
    cmpq %rcx, %rax
    jne .Lfail
    /* Wrong size / null destination / legacy untyped lock fail closed. */
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $4, %edx
    call lang_rt_mutex_get
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    movl $8, %edx
    call lang_rt_mutex_get
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    xorl %edx, %edx
    call lang_rt_mutex_get
    cmpq $-22, %rax
    jne .Lfail
    movabsq $0xCAFEBABE12345678, %rax
    movq %rax, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_set
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $4, %edx
    call lang_rt_mutex_set
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_get
    testq %rax, %rax
    jnz .Lfail
    movq test_chan_out(%rip), %rax
    movq $0xCAFEBABE12345678, %rcx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_get
    cmpq $-22, %rax
    jne .Lfail

    /* NULL init zero-fills the payload; legacy create has no payload. */
    xorl %esi, %esi
    movq $8, %rdi
    call lang_rt_mutex_create_typed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq $-1, test_chan_out(%rip)
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_get
    testq %rax, %rax
    jnz .Lfail
    cmpq $0, test_chan_out(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_get
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_set
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    /* RwLock payload uses read lock for get and write lock for set. */
    movq $41, test_chan_value(%rip)
    movq $8, %rdi
    leaq test_chan_value(%rip), %rsi
    call lang_rt_rwlock_create_typed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_rwlock_get
    testq %rax, %rax
    jnz .Lfail
    cmpq $41, test_chan_out(%rip)
    jne .Lfail
    movq $99, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_rwlock_set
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_rwlock_get
    testq %rax, %rax
    jnz .Lfail
    cmpq $99, test_chan_out(%rip)
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $4, %edx
    call lang_rt_rwlock_get
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $4, %edx
    call lang_rt_rwlock_set
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_destroy
    testq %rax, %rax
    jnz .Lfail
    movq $999, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_rwlock_get
    cmpq $-22, %rax
    jne .Lfail

    /* Guard payload access while the caller holds the mutex lock. */
    movq $0x1111222233334444, %rax
    movq %rax, test_chan_value(%rip)
    movq $8, %rdi
    leaq test_chan_value(%rip), %rsi
    call lang_rt_mutex_create_typed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_guard_get
    testq %rax, %rax
    jnz .Lfail
    movq test_chan_out(%rip), %rax
    movq $0x1111222233334444, %rcx
    cmpq %rcx, %rax
    jne .Lfail
    movq $0x5555666677778888, %rax
    movq %rax, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_guard_set
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $4, %edx
    call lang_rt_mutex_guard_get
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    movl $8, %edx
    call lang_rt_mutex_guard_get
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_guard_get
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    movl $8, %edx
    call lang_rt_mutex_guard_set
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_get
    testq %rax, %rax
    jnz .Lfail
    movq test_chan_out(%rip), %rax
    movq $0x5555666677778888, %rcx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_mutex_guard_get
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    /* Guard payload access while holding rwlock read/write locks. */
    movq $55, test_chan_value(%rip)
    movq $8, %rdi
    leaq test_chan_value(%rip), %rsi
    call lang_rt_rwlock_create_typed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_rwlock_read_lock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_rwlock_guard_get
    testq %rax, %rax
    jnz .Lfail
    cmpq $55, test_chan_out(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_write_lock
    testq %rax, %rax
    jnz .Lfail
    movq $88, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_rwlock_guard_set
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_rwlock_guard_get
    testq %rax, %rax
    jnz .Lfail
    cmpq $88, test_chan_out(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_write_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_rwlock_get
    testq %rax, %rax
    jnz .Lfail
    cmpq $88, test_chan_out(%rip)
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $4, %edx
    call lang_rt_rwlock_guard_get
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_rwlock_guard_get
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_destroy
    testq %rax, %rax
    jnz .Lfail

    leaq .Lstr_lockpayload_ok(%rip), %rdi
    movl $15, %esi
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

/* Cross-thread wait-cycle worker: lock own mutex, handshake with peer,
 * then lock peer's mutex and record the result.  A detector releases only
 * its own lock; a successful acquirer releases both. */
mutex_cycle_worker:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx
    movq 0(%rbx), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq $1, 16(%rbx)
    movq 24(%rbx), %r12
.Lmcw_spin:
    movq (%r12), %rax
    testq %rax, %rax
    jnz .Lmcw_go
    call lang_rt_thread_yield
    jmp .Lmcw_spin
.Lmcw_go:
    movq 8(%rbx), %rdi
    call lang_rt_mutex_lock
    movq %rax, 32(%rbx)
    testq %rax, %rax
    jnz .Lmcw_dead
    movq 8(%rbx), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    jmp .Lmcw_unlock_own
.Lmcw_dead:
    cmpq $-35, %rax
    jne .Lfail
.Lmcw_unlock_own:
    movq 0(%rbx), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    popq %r13
    popq %r12
    popq %rbx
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

/* ---- 'j': raw frame-pointer chain walk fallback --------------------- */
/* Nested standard SysV rbp frames: fp_bt_inner calls backtrace_print and
 * fp_bt_outer calls fp_bt_inner, so the walk must report three return
 * addresses (inner, outer, mode function) and stop at the zeroed outer
 * frame link. */
fp_bt_inner:
    pushq %rbp
    movq %rsp, %rbp
    movl $1, %edi
    call lang_rt_backtrace_print
    popq %rbp
    ret
fp_bt_outer:
    pushq %rbp
    movq %rsp, %rbp
    call fp_bt_inner
    popq %rbp
    ret
.Lmode_fp_backtrace:
    xorl %ebp, %ebp
    call fp_bt_outer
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

/* ---- 'A': extended atomics (widths, bitwise RMW, ordering checks) --- */
.Lmode_atomics2:
    leaq test_atomic8(%rip), %r12
    movq %r12, %rdi
    movl $0x1ab, %esi
    movl $2, %edx              /* Release */
    call lang_rt_atomic_store_i8
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $1, %esi              /* Acquire */
    call lang_rt_atomic_load_i8
    cmpq $0xab, %rax
    jne .Lfail
    /* invalid store ordering (Acquire on store) rejected, value unchanged */
    movq %r12, %rdi
    movl $0x12, %esi
    movl $1, %edx
    call lang_rt_atomic_store_i8
    cmpq $-22, %rax
    jne .Lfail
    /* invalid load ordering (Release on load) rejected */
    movq %r12, %rdi
    movl $2, %esi
    call lang_rt_atomic_load_i8
    cmpq $-22, %rax
    jne .Lfail
    /* out-of-range ordering rejected on load/store */
    movq %r12, %rdi
    movl $5, %esi
    call lang_rt_atomic_load_i8
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $9, %esi
    movl $5, %edx
    call lang_rt_atomic_store_i8
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_atomic_load_i8
    cmpq $0xab, %rax
    jne .Lfail
    /* cas i8 invalid ordering */
    movq %r12, %rdi
    movl $0xab, %esi
    movl $3, %edx
    movl $5, %ecx
    call lang_rt_atomic_cas_i8
    cmpq $-22, %rax
    jne .Lfail
    /* cas i8 success (desired truncated to 0xff) */
    movq %r12, %rdi
    movl $0xab, %esi
    movl $0x1ff, %edx
    movl $3, %ecx
    call lang_rt_atomic_cas_i8
    cmpq $0xab, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $4, %esi
    call lang_rt_atomic_load_i8
    cmpq $0xff, %rax
    jne .Lfail
    /* cas i8 failure returns observed value */
    movq %r12, %rdi
    movl $0x7f, %esi
    movl $9, %edx
    movl $3, %ecx
    call lang_rt_atomic_cas_i8
    cmpq $0xff, %rax
    jne .Lfail
    /* cas i8 success */
    movq %r12, %rdi
    movl $0xff, %esi
    movl $3, %edx
    movl $4, %ecx
    call lang_rt_atomic_cas_i8
    cmpq $0xff, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_atomic_load_i8
    cmpq $3, %rax
    jne .Lfail
    /* fetch_add i8 invalid ordering */
    movq %r12, %rdi
    movl $1, %esi
    movl $5, %edx
    call lang_rt_atomic_fetch_add_i8
    cmpq $-22, %rax
    jne .Lfail
    /* fetch_add / fetch_sub i8 wrap modulo 256 */
    movq %r12, %rdi
    movl $250, %esi
    xorl %edx, %edx
    call lang_rt_atomic_store_i8
    movq %r12, %rdi
    movl $10, %esi
    movl $4, %edx
    call lang_rt_atomic_fetch_add_i8
    cmpq $250, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $4, %esi
    call lang_rt_atomic_load_i8
    cmpq $4, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $5, %esi
    movl $3, %edx
    call lang_rt_atomic_fetch_sub_i8
    cmpq $4, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $4, %esi
    call lang_rt_atomic_load_i8
    cmpq $255, %rax
    jne .Lfail
    /* swap i8 truncates new value, returns old value */
    movq %r12, %rdi
    movl $0x123, %esi
    movl $4, %edx
    call lang_rt_atomic_swap_i8
    cmpq $255, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $4, %esi
    call lang_rt_atomic_load_i8
    cmpq $0x23, %rax
    jne .Lfail
    /* fetch_and/or/xor i8 */
    movq %r12, %rdi
    movl $0x0f, %esi
    xorl %edx, %edx
    call lang_rt_atomic_store_i8
    movq %r12, %rdi
    movl $0x03, %esi
    movl $2, %edx
    call lang_rt_atomic_fetch_and_i8
    cmpq $0x0f, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0x10, %esi
    movl $3, %edx
    call lang_rt_atomic_fetch_or_i8
    cmpq $3, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0xff, %esi
    movl $4, %edx
    call lang_rt_atomic_fetch_xor_i8
    cmpq $0x13, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $4, %esi
    call lang_rt_atomic_load_i8
    cmpq $0xec, %rax
    jne .Lfail

    /* 16-bit atomics */
    leaq test_atomic16(%rip), %r12
    movq %r12, %rdi
    movl $0x12345, %esi
    movl $2, %edx
    call lang_rt_atomic_store_i16
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $1, %esi
    call lang_rt_atomic_load_i16
    cmpq $0x2345, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0x99, %esi
    movl $3, %edx              /* invalid ordering on store */
    call lang_rt_atomic_store_i16
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0x100, %esi
    xorl %edx, %edx
    call lang_rt_atomic_fetch_add_i16
    cmpq $0x2345, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0x45, %esi
    movl $4, %edx
    call lang_rt_atomic_fetch_sub_i16
    cmpq $0x2445, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0x2400, %esi
    movl $0x1beef, %edx
    movl $3, %ecx
    call lang_rt_atomic_cas_i16
    cmpq $0x2400, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0, %esi
    call lang_rt_atomic_load_i16
    cmpq $0xbeef, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0, %esi
    movl $1, %edx
    movl $3, %ecx
    call lang_rt_atomic_cas_i16
    cmpq $0xbeef, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0x10000, %esi
    movl $4, %edx
    call lang_rt_atomic_swap_i16
    cmpq $0xbeef, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_atomic_load_i16
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $1, %esi
    movl $5, %edx
    call lang_rt_atomic_fetch_add_i16
    cmpq $-22, %rax
    jne .Lfail

    /* 32-bit atomics */
    leaq test_atomic32(%rip), %r12
    movq %r12, %rdi
    movabsq $0x123456789, %rsi
    movl $2, %edx
    call lang_rt_atomic_store_i32
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $1, %esi
    call lang_rt_atomic_load_i32
    movl $0x23456789, %ecx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0, %esi
    movl $1, %edx              /* Acquire invalid on store */
    call lang_rt_atomic_store_i32
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $1, %esi
    xorl %edx, %edx
    call lang_rt_atomic_fetch_add_i32
    movl $0x23456789, %ecx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $10, %esi
    movl $4, %edx
    call lang_rt_atomic_fetch_sub_i32
    movl $0x2345678a, %ecx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $1, %esi
    call lang_rt_atomic_load_i32
    movl $0x23456780, %ecx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0x23456780, %esi
    movabsq $0x1deadbeef, %rdx
    movl $3, %ecx
    call lang_rt_atomic_cas_i32
    movl $0x23456780, %ecx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $4, %esi
    call lang_rt_atomic_load_i32
    movl $0xdeadbeef, %ecx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    movl $1, %edx
    movl $3, %ecx
    call lang_rt_atomic_cas_i32
    movl $0xdeadbeef, %ecx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    movq $-1, %rsi
    movl $4, %edx
    call lang_rt_atomic_swap_i32
    movl $0xdeadbeef, %ecx
    cmpq %rcx, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    call lang_rt_atomic_load_i32
    movl $0xffffffff, %ecx
    cmpq %rcx, %rax
    jne .Lfail
    /* fetch bitops i32 */
    movq %r12, %rdi
    movl $0xf0, %esi
    movl $5, %edx
    call lang_rt_atomic_fetch_xor_i32
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0xf0, %esi
    xorl %edx, %edx
    call lang_rt_atomic_store_i32
    movq %r12, %rdi
    movl $0x3c, %esi
    movl $1, %edx
    call lang_rt_atomic_fetch_and_i32
    cmpq $0xf0, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0x03, %esi
    movl $4, %edx
    call lang_rt_atomic_fetch_or_i32
    cmpq $0x30, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0xff, %esi
    xorl %edx, %edx
    call lang_rt_atomic_fetch_xor_i32
    cmpq $0x33, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $4, %esi
    call lang_rt_atomic_load_i32
    cmpq $0xcc, %rax
    jne .Lfail

    /* 64-bit fetch_and/or/xor */
    leaq test_atomic64(%rip), %r12
    movq %r12, %rdi
    movl $0x0f, %esi
    movl $2, %edx
    call lang_rt_atomic_store_i64
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    movl $0x06, %esi
    movl $2, %edx
    call lang_rt_atomic_fetch_and_i64
    cmpq $0x0f, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0x30, %esi
    movl $4, %edx
    call lang_rt_atomic_fetch_or_i64
    cmpq $6, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0xff, %esi
    movl $3, %edx
    call lang_rt_atomic_fetch_xor_i64
    cmpq $0x36, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0x55, %esi
    movl $5, %edx              /* out-of-range ordering */
    call lang_rt_atomic_fetch_and_i64
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    movl $0, %esi
    call lang_rt_atomic_load_i64
    cmpq $0xc9, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    movl $1, %edx              /* Acquire valid on RMW */
    call lang_rt_atomic_fetch_or_i64
    cmpq $0xc9, %rax
    jne .Lfail
    leaq .Lstr_atomics2_ok(%rip), %rdi
    movl $12, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* ---- 'N': nonblocking channel ops + typed element sizes ------------- */
.Lmode_chan2:
    movl $2, %edi
    call lang_rt_chan_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    /* try_recv on empty open -> -EAGAIN */
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_recv
    cmpq $-11, %rax
    jne .Lfail
    /* null pointer checks */
    movq %r12, %rdi
    xorl %esi, %esi
    movl $8, %edx
    call lang_rt_chan_try_recv
    cmpq $-14, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    movl $8, %edx
    call lang_rt_chan_try_send
    cmpq $-14, %rax
    jne .Lfail
    movq $11, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_send
    testq %rax, %rax
    jnz .Lfail
    movq $22, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_send
    testq %rax, %rax
    jnz .Lfail
    /* full -> -EAGAIN */
    movq $33, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_send
    cmpq $-11, %rax
    jne .Lfail
    /* bad handles */
    movq $999, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_send
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_recv
    cmpq $-22, %rax
    jne .Lfail
    /* queued values preserved after full try_send */
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_recv
    testq %rax, %rax
    jnz .Lfail
    cmpq $11, test_chan_out(%rip)
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_recv
    testq %rax, %rax
    jnz .Lfail
    cmpq $22, test_chan_out(%rip)
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_recv
    cmpq $-11, %rax
    jne .Lfail
    /* untyped elem_size == 0 */
    movq %r12, %rdi
    call lang_rt_chan_elem_size
    testq %rax, %rax
    jnz .Lfail
    /* close: try_send -> -EPIPE, try_recv -> -ENODATA */
    movq %r12, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_send
    cmpq $-32, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_recv
    cmpq $-61, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail

    /* typed channel creation errors; capacity 0 is unbuffered rendezvous */
    xorl %edi, %edi
    movl $4, %esi
    call lang_rt_chan_create_typed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail
    movl $2, %edi
    xorl %esi, %esi
    call lang_rt_chan_create_typed
    cmpq $-22, %rax
    jne .Lfail
    movl $2, %edi
    movl $0x80000000, %esi
    call lang_rt_chan_create_typed
    cmpq $-22, %rax
    jne .Lfail
    movl $0x80000000, %edi
    movl $4, %esi
    call lang_rt_chan_create_typed
    cmpq $-22, %rax
    jne .Lfail
    /* typed channel capacity 2, element size 4 */
    movl $2, %edi
    movl $4, %esi
    call lang_rt_chan_create_typed
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_chan_elem_size
    cmpq $4, %rax
    jne .Lfail
    /* wrong send size rejected before queueing/blocking */
    movq $0x11223344, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_send
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $4, %edx
    call lang_rt_chan_try_recv
    cmpq $-11, %rax
    jne .Lfail
    /* null pointer with correct size -> -EFAULT */
    movq %r12, %rdi
    xorl %esi, %esi
    movl $4, %edx
    call lang_rt_chan_try_send
    cmpq $-14, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    movl $4, %edx
    call lang_rt_chan_try_recv
    cmpq $-14, %rax
    jne .Lfail
    /* send two 4-byte elements */
    movq $0x11223344, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_send
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $4, %edx
    call lang_rt_chan_try_send
    testq %rax, %rax
    jnz .Lfail
    movq $0x55667788, test_chan_value(%rip)
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $4, %edx
    call lang_rt_chan_try_send
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $4, %edx
    call lang_rt_chan_try_send
    cmpq $-11, %rax
    jne .Lfail
    /* wrong recv size rejected and leaves queued messages intact */
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_try_recv
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $4, %edx
    call lang_rt_chan_try_recv
    testq %rax, %rax
    jnz .Lfail
    cmpq $0x11223344, test_chan_out(%rip)
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $4, %edx
    call lang_rt_chan_try_recv
    testq %rax, %rax
    jnz .Lfail
    cmpq $0x55667788, test_chan_out(%rip)
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $4, %edx
    call lang_rt_chan_try_recv
    cmpq $-11, %rax
    jne .Lfail
    /* blocking send/recv reject wrong size too */
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_send
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $8, %edx
    call lang_rt_chan_recv
    cmpq $-22, %rax
    jne .Lfail
    /* typed close semantics */
    movq %r12, %rdi
    call lang_rt_chan_close
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_chan_elem_size
    cmpq $4, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_value(%rip), %rsi
    movl $4, %edx
    call lang_rt_chan_try_send
    cmpq $-32, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq test_chan_out(%rip), %rsi
    movl $4, %edx
    call lang_rt_chan_try_recv
    cmpq $-61, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_chan_destroy
    testq %rax, %rax
    jnz .Lfail
    movq $999, %rdi
    call lang_rt_chan_elem_size
    cmpq $-22, %rax
    jne .Lfail
    leaq .Lstr_chan2_ok(%rip), %rdi
    movl $9, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* ---- 'W': RwLock semantics and reader/writer contention ------------- */
.Lmode_rwlock:
    call lang_rt_rwlock_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_rwlock_read_lock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_lock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_write_trylock
    cmpq $-16, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_write_trylock
    cmpq $-16, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_write_trylock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_write_trylock
    cmpq $-16, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_trylock
    cmpq $-16, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_destroy
    cmpq $-16, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_write_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_write_unlock
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_trylock
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_destroy
    cmpq $-16, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
    testq %rax, %rax
    jnz .Lfail
    /* invalid handles */
    movq $999, %rdi
    call lang_rt_rwlock_read_lock
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_rwlock_read_trylock
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_rwlock_read_unlock
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_rwlock_write_lock
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_rwlock_write_trylock
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_rwlock_write_unlock
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_rwlock_destroy
    cmpq $-22, %rax
    jne .Lfail
    /* handle-table capacity > 256: create/destroy 300 live rwlocks */
    xorl %r13d, %r13d
.Lrw_cap_create:
    cmpq $300, %r13
    jae .Lrw_cap_created
    call lang_rt_rwlock_create
    testq %rax, %rax
    js .Lfail
    leaq rw_cap_handles(%rip), %rcx
    movq %rax, (%rcx,%r13,8)
    incq %r13
    jmp .Lrw_cap_create
.Lrw_cap_created:
    xorl %r13d, %r13d
.Lrw_cap_destroy:
    cmpq $300, %r13
    jae .Lrw_cap_destroyed
    leaq rw_cap_handles(%rip), %rcx
    movq (%rcx,%r13,8), %rdi
    call lang_rt_rwlock_destroy
    testq %rax, %rax
    jnz .Lfail
    incq %r13
    jmp .Lrw_cap_destroy
.Lrw_cap_destroyed:
    /* contention: 2 writers x 1000 increments, 3 readers re-checking */
    movq $0, rw_counter(%rip)
    movq %r12, rw_handle(%rip)
    xorl %r13d, %r13d
.Lrw_spawn:
    cmpq $5, %r13
    jae .Lrw_spawned
    cmpq $2, %r13
    jb .Lrw_spawn_writer
    leaq rw_reader_worker(%rip), %rdi
    jmp .Lrw_spawn_do
.Lrw_spawn_writer:
    leaq rw_writer_worker(%rip), %rdi
.Lrw_spawn_do:
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq test_handles(%rip), %rcx
    movq %rax, (%rcx,%r13,8)
    incq %r13
    jmp .Lrw_spawn
.Lrw_spawned:
    xorl %r13d, %r13d
.Lrw_join:
    cmpq $5, %r13
    jae .Lrw_joined
    leaq test_handles(%rip), %rcx
    movq (%rcx,%r13,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r13
    jmp .Lrw_join
.Lrw_joined:
    cmpq $2000, rw_counter(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_destroy
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_destroy
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_lock
    cmpq $-22, %rax
    jne .Lfail
    leaq .Lstr_rwlock_ok(%rip), %rdi
    movl $10, %esi
    call lang_rt_print_str
    jmp .Lsuccess

rw_writer_worker:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq rw_handle(%rip), %r12
    movl $1000, %r13d
.Lrww_loop:
    movq %r12, %rdi
    call lang_rt_rwlock_write_lock
    testq %rax, %rax
    jnz .Lfail
    incq rw_counter(%rip)
    movq %r12, %rdi
    call lang_rt_rwlock_write_unlock
    testq %rax, %rax
    jnz .Lfail
    decq %r13
    jnz .Lrww_loop
    popq %r13
    popq %r12
    popq %rbx
    ret

rw_reader_worker:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq rw_handle(%rip), %r12
    movl $300, %r13d
.Lrwr_loop:
    movq %r12, %rdi
    call lang_rt_rwlock_read_lock
    testq %rax, %rax
    jnz .Lfail
    movq rw_counter(%rip), %rbx
    call lang_rt_thread_yield
    testq %rax, %rax
    jnz .Lfail
    cmpq rw_counter(%rip), %rbx
    jne .Lfail
    cmpq $2000, %rbx
    ja .Lfail
    movq %r12, %rdi
    call lang_rt_rwlock_read_unlock
    testq %rax, %rax
    jnz .Lfail
    decq %r13
    jnz .Lrwr_loop
    popq %r13
    popq %r12
    popq %rbx
    ret

/* ---- 'V': condvar wait/signal/broadcast + once semantics ------------ */
.Lmode_sync:
    /* --- single waiter condvar --- */
    call lang_rt_mutex_create
    testq %rax, %rax
    js .Lfail
    movq %rax, cond_mutex_handle(%rip)
    call lang_rt_cond_create
    testq %rax, %rax
    js .Lfail
    movq %rax, cond_handle(%rip)
    movq cond_handle(%rip), %rdi
    call lang_rt_cond_signal
    testq %rax, %rax
    jnz .Lfail
    movq cond_handle(%rip), %rdi
    call lang_rt_cond_broadcast
    testq %rax, %rax
    jnz .Lfail
    movq $0, cond_flag(%rip)
    movq $0, cond_data(%rip)
    movq $0, cond_ready(%rip)
    movq $0, cond_observed1(%rip)
    leaq cond_waiter_worker(%rip), %rdi
    leaq cond_observed1(%rip), %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    movq %rax, %r13
    movl $2000000, %r14d
.Lcd_wait_ready1:
    cmpq $1, cond_ready(%rip)
    jae .Lcd_ready1
    call lang_rt_thread_yield
    decq %r14
    jnz .Lcd_wait_ready1
    jmp .Lfail
.Lcd_ready1:
    /* Locking the mutex blocks until the waiter is inside cond_wait. */
    movq cond_mutex_handle(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    /* destroy while a waiter is blocked must report busy */
    movq cond_handle(%rip), %rdi
    call lang_rt_cond_destroy
    cmpq $-16, %rax
    jne .Lfail
    movq $42, cond_data(%rip)
    movq $1, cond_flag(%rip)
    movq cond_handle(%rip), %rdi
    call lang_rt_cond_signal
    testq %rax, %rax
    jnz .Lfail
    movq cond_mutex_handle(%rip), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    movq %r13, %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $42, cond_observed1(%rip)
    jne .Lfail

    /* --- broadcast waking two waiters --- */
    movq $0, cond_flag(%rip)
    movq $0, cond_data(%rip)
    movq $0, cond_ready(%rip)
    movq $0, cond_observed1(%rip)
    movq $0, cond_observed2(%rip)
    leaq cond_waiter_worker(%rip), %rdi
    leaq cond_observed1(%rip), %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq test_handles(%rip), %rcx
    movq %rax, (%rcx)
    leaq cond_waiter_worker(%rip), %rdi
    leaq cond_observed2(%rip), %rsi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq test_handles(%rip), %rcx
    movq %rax, 8(%rcx)
    movl $2000000, %r14d
.Lcd_wait_ready2:
    cmpq $2, cond_ready(%rip)
    jae .Lcd_ready2
    call lang_rt_thread_yield
    decq %r14
    jnz .Lcd_wait_ready2
    jmp .Lfail
.Lcd_ready2:
    movq cond_mutex_handle(%rip), %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    movq $77, cond_data(%rip)
    movq $1, cond_flag(%rip)
    movq cond_handle(%rip), %rdi
    call lang_rt_cond_broadcast
    testq %rax, %rax
    jnz .Lfail
    movq cond_mutex_handle(%rip), %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    leaq test_handles(%rip), %rcx
    movq (%rcx), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    leaq test_handles(%rip), %rcx
    movq 8(%rcx), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    cmpq $77, cond_observed1(%rip)
    jne .Lfail
    cmpq $77, cond_observed2(%rip)
    jne .Lfail

    /* condvar error paths */
    movq $999, %rdi
    call lang_rt_cond_signal
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_cond_broadcast
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    call lang_rt_cond_destroy
    cmpq $-22, %rax
    jne .Lfail
    movq $999, %rdi
    movq cond_mutex_handle(%rip), %rsi
    call lang_rt_cond_wait
    cmpq $-22, %rax
    jne .Lfail
    movq cond_handle(%rip), %rdi
    movq $999, %rsi
    call lang_rt_cond_wait
    cmpq $-22, %rax
    jne .Lfail
    movq cond_handle(%rip), %rdi
    call lang_rt_cond_destroy
    testq %rax, %rax
    jnz .Lfail
    movq cond_handle(%rip), %rdi
    call lang_rt_cond_destroy
    cmpq $-22, %rax
    jne .Lfail
    movq cond_handle(%rip), %rdi
    call lang_rt_cond_signal
    cmpq $-22, %rax
    jne .Lfail
    movq cond_mutex_handle(%rip), %rdi
    call lang_rt_mutex_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- once: sequential, null/invalid checks, destroy while running --- */
    call lang_rt_once_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq $0, once_count(%rip)
    movq $0, once_arg(%rip)
    movq $0x1234, once_arg_value(%rip)
    movq %r12, %rdi
    leaq once_init_worker(%rip), %rsi
    leaq once_arg_value(%rip), %rdx
    call lang_rt_once_call
    testq %rax, %rax
    jnz .Lfail
    cmpq $1, once_count(%rip)
    jne .Lfail
    cmpq $0x1234, once_arg(%rip)
    jne .Lfail
    movq %r12, %rdi
    leaq once_init_worker(%rip), %rsi
    leaq once_arg_value(%rip), %rdx
    call lang_rt_once_call
    testq %rax, %rax
    jnz .Lfail
    cmpq $1, once_count(%rip)
    jne .Lfail
    movq $999, %rdi
    leaq once_init_worker(%rip), %rsi
    leaq once_arg_value(%rip), %rdx
    call lang_rt_once_call
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    xorl %esi, %esi
    leaq once_arg_value(%rip), %rdx
    call lang_rt_once_call
    cmpq $-22, %rax
    jne .Lfail
    cmpq $1, once_count(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_once_destroy
    testq %rax, %rax
    jnz .Lfail
    movq %r12, %rdi
    call lang_rt_once_destroy
    cmpq $-22, %rax
    jne .Lfail
    movq %r12, %rdi
    leaq once_init_worker(%rip), %rsi
    leaq once_arg_value(%rip), %rdx
    call lang_rt_once_call
    cmpq $-22, %rax
    jne .Lfail
    /* destroy of a never-called pending once succeeds */
    call lang_rt_once_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, %rdi
    call lang_rt_once_destroy
    testq %rax, %rax
    jnz .Lfail
    /* destroy racing its own init returns -EBUSY */
    call lang_rt_once_create
    testq %rax, %rax
    js .Lfail
    movq %rax, %r12
    movq %r12, once_self_arg(%rip)
    movq $0, once_self_arg+8(%rip)
    movq %r12, %rdi
    leaq once_self_destroy_init(%rip), %rsi
    leaq once_self_arg(%rip), %rdx
    call lang_rt_once_call
    testq %rax, %rax
    jnz .Lfail
    cmpq $-16, once_self_arg+8(%rip)
    jne .Lfail
    movq %r12, %rdi
    call lang_rt_once_destroy
    testq %rax, %rax
    jnz .Lfail

    /* --- once: 8 rounds of 4 threads racing init --- */
    movq $0, once_round(%rip)
.Loc_round:
    cmpq $8, once_round(%rip)
    jae .Loc_rounds_done
    call lang_rt_once_create
    testq %rax, %rax
    js .Lfail
    movq %rax, once_handle(%rip)
    movq $0, once_count(%rip)
    movq $0, once_arg(%rip)
    movq $0, once_ready(%rip)
    movq $0, once_gate(%rip)
    movq $0x5678, once_arg_value(%rip)
    xorl %r13d, %r13d
.Loc_spawn:
    cmpq $4, %r13
    jae .Loc_spawned
    leaq once_thread_worker(%rip), %rdi
    xorl %esi, %esi
    call lang_rt_thread_spawn
    testq %rax, %rax
    js .Lfail
    leaq once_threads(%rip), %rcx
    movq %rax, (%rcx,%r13,8)
    incq %r13
    jmp .Loc_spawn
.Loc_spawned:
    movl $2000000, %r14d
.Loc_wait_ready:
    leaq once_ready(%rip), %rdi
    movl $4, %esi
    call lang_rt_atomic_load_i64
    cmpq $4, %rax
    jae .Loc_ready
    call lang_rt_thread_yield
    decq %r14
    jnz .Loc_wait_ready
    jmp .Lfail
.Loc_ready:
    leaq once_gate(%rip), %rdi
    movl $1, %esi
    movl $4, %edx
    call lang_rt_atomic_store_i64
    xorl %r13d, %r13d
.Loc_join:
    cmpq $4, %r13
    jae .Loc_joined
    leaq once_threads(%rip), %rcx
    movq (%rcx,%r13,8), %rdi
    call lang_rt_thread_join
    testq %rax, %rax
    jnz .Lfail
    incq %r13
    jmp .Loc_join
.Loc_joined:
    cmpq $1, once_count(%rip)
    jne .Lfail
    cmpq $0x5678, once_arg(%rip)
    jne .Lfail
    movq once_handle(%rip), %rdi
    call lang_rt_once_destroy
    testq %rax, %rax
    jnz .Lfail
    incq once_round(%rip)
    jmp .Loc_round
.Loc_rounds_done:
    leaq .Lstr_sync_ok(%rip), %rdi
    movl $8, %esi
    call lang_rt_print_str
    jmp .Lsuccess

/* Condvar waiter: rdi = qword output slot.  Assumes mutex/cond handles
 * in globals; increments cond_ready under the mutex before waiting. */
cond_waiter_worker:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx
    movq cond_mutex_handle(%rip), %r12
    movq cond_handle(%rip), %r13
    movq %r12, %rdi
    call lang_rt_mutex_lock
    testq %rax, %rax
    jnz .Lfail
    incq cond_ready(%rip)
.Lcdw_loop:
    cmpq $0, cond_flag(%rip)
    jne .Lcdw_awake
    movq %r13, %rdi
    movq %r12, %rsi
    call lang_rt_cond_wait
    testq %rax, %rax
    jnz .Lfail
    jmp .Lcdw_loop
.Lcdw_awake:
    movq cond_data(%rip), %rax
    movq %rax, (%rbx)
    movq %r12, %rdi
    call lang_rt_mutex_unlock
    testq %rax, %rax
    jnz .Lfail
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Once init callback: rdi = pointer to arg qword. */
once_init_worker:
    pushq %rbx
    movq %rdi, %rbx
    incq once_count(%rip)
    movq (%rbx), %rax
    movq %rax, once_arg(%rip)
    call lang_rt_thread_yield
    popq %rbx
    ret

/* Once init callback that attempts to destroy its own once handle:
 * arg points to {handle, result}. */
once_self_destroy_init:
    pushq %rbx
    movq %rdi, %rbx
    movq (%rbx), %rdi
    call lang_rt_once_destroy
    movq %rax, 8(%rbx)
    popq %rbx
    ret

/* Thread racing once_call: waits at once_gate then calls once_call. */
once_thread_worker:
    subq $8, %rsp
    leaq once_ready(%rip), %rdi
    movl $1, %esi
    xorl %edx, %edx
    call lang_rt_atomic_fetch_add_i64
.Lotw_gate:
    leaq once_gate(%rip), %rdi
    movl $1, %esi
    call lang_rt_atomic_load_i64
    testq %rax, %rax
    jnz .Lotw_go
    call lang_rt_thread_yield
    jmp .Lotw_gate
.Lotw_go:
    movq once_handle(%rip), %rdi
    leaq once_init_worker(%rip), %rsi
    leaq once_arg_value(%rip), %rdx
    call lang_rt_once_call
    testq %rax, %rax
    jnz .Lfail
    addq $8, %rsp
    ret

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
test_atomic8:
    .zero 8
test_atomic16:
    .zero 8
test_atomic32:
    .zero 8
test_atomic64:
    .zero 8
test_handles:
    .zero 8 * 16
test_mutex_arg:
    .zero 16
.align 8
cycle_arg_a:
    .zero 48
cycle_arg_b:
    .zero 48
rw_handle:
    .zero 8
rw_counter:
    .zero 8
rw_cap_handles:
    .zero 8 * 300
cond_handle:
    .zero 8
cond_mutex_handle:
    .zero 8
cond_flag:
    .zero 8
cond_data:
    .zero 8
cond_ready:
    .zero 8
cond_observed1:
    .zero 8
cond_observed2:
    .zero 8
once_handle:
    .zero 8
once_count:
    .zero 8
once_arg:
    .zero 8
once_arg_value:
    .zero 8
once_ready:
    .zero 8
once_gate:
    .zero 8
once_round:
    .zero 8
once_threads:
    .zero 8 * 8
once_self_arg:
    .zero 16
.align 8
test_alloc_ptrs:
    .zero 64 * 8

/* Non-executable stack note for GNU ld. */
.section .note.GNU-stack,"",@progbits
