# selftest_x64.S — freestanding x86-64 librt ABI v1 self-test program.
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

.macro EXPECT_STUB fn
    call \fn
    cmpq $-38, %rax
    jne .Lfail
.endm

/* --------------------------------------------------------------------- */
.section .rodata

.Lstr_heap_ok:
    .ascii "heap-ok\n"
.Lstr_calc_ok:
    .ascii "calc-ok\n"
.Lstr_stubs_ok:
    .ascii "stubs-ok\n"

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
    je .Lmode_stubs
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
    cmpq $1, %rax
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

/* ---- 'u': reserved concurrency stubs return -ENOSYS ----------------- */
.Lmode_stubs:
    EXPECT_STUB lang_rt_atomic_load_i64
    EXPECT_STUB lang_rt_atomic_store_i64
    EXPECT_STUB lang_rt_atomic_cas_i64
    EXPECT_STUB lang_rt_atomic_fetch_add_i64
    EXPECT_STUB lang_rt_thread_spawn
    EXPECT_STUB lang_rt_thread_join
    EXPECT_STUB lang_rt_thread_yield
    EXPECT_STUB lang_rt_chan_create
    EXPECT_STUB lang_rt_chan_send
    EXPECT_STUB lang_rt_chan_recv
    EXPECT_STUB lang_rt_chan_close
    EXPECT_STUB lang_rt_task_spawn
    EXPECT_STUB lang_rt_task_join
    EXPECT_STUB lang_rt_task_cancel
    EXPECT_STUB lang_rt_task_yield
    leaq .Lstr_stubs_ok(%rip), %rdi
    movl $9, %esi
    call lang_rt_print_str
    jmp .Lsuccess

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

/* Non-executable stack note for GNU ld. */
.section .note.GNU-stack,"",@progbits
