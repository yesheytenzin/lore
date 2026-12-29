# librt_x64.S — Lang freestanding runtime ABI v1 for x86-64 Linux.
#
# GNU as (AT&T syntax), no libc, no CRT, no C compiler path.  All OS access
# is via raw Linux x86-64 syscalls.  ABI contract and struct layouts are
# defined in src/runtime/librt.h and docs/librt-abi.md.
#
# Assemble:  as --64 --fatal-warnings -o librt.o src/runtime/librt_x64.S
# Link:      ld --build-id=none -o prog prog.o librt.o

.equ LANG_RT_ABI_VERSION, 1
.equ LANG_RT_ENOSYS, 38
.equ LANG_RT_MAX_FRAMES, 256
.equ LANG_RT_TRAP_EXIT_CODE, 101
.equ LANG_RT_FATAL_EXIT_CODE, 1

.equ SYS_WRITE, 1
.equ SYS_MMAP, 9
.equ SYS_EXIT, 60

.equ PROT_READ_WRITE, 3
.equ MAP_PRIVATE_ANON, 0x22
.equ HEAP_CHUNK_BYTES, 65536
.equ PAGE_BYTES, 4096

/* --------------------------------------------------------------------- */
/* Read-only data                                                        */
/* --------------------------------------------------------------------- */

.section .rodata

.Lnewline:
    .byte 10
.Lminus:
    .byte 45

.Ltrue_str:
    .ascii "true"
.Lfalse_str:
    .ascii "false"

.Lerr_prefix:
    .asciz "lang: runtime error ["
.Lerr_mid:
    .asciz "]: "
.Lfatal_prefix:
    .asciz "lang: runtime error: "

.Lcode_r0001:
    .asciz "R0001"
.Lcode_r0002:
    .asciz "R0002"
.Lcode_r0003:
    .asciz "R0003"

.Lmsg_bounds:
    .asciz "index out of bounds"
.Lmsg_overflow:
    .asciz "integer overflow"
.Lmsg_divzero:
    .asciz "divide by zero"
.Lmsg_oom:
    .asciz "out of memory"
.Lmsg_str_too_large:
    .asciz "string too large"
.Lmsg_assert:
    .asciz "assertion failed"

.Lbt_prefix:
    .asciz "  at "
.Lbt_modsep:
    .asciz "::"
.Lbt_open:
    .asciz " ("
.Lbt_colon:
    .asciz ":"
.Lbt_close:
    .asciz ")\n"
.Lnull_name:
    .asciz "?"

/* --------------------------------------------------------------------- */
/* Mutable runtime state (zero-initialized .bss)                         */
/* --------------------------------------------------------------------- */

.section .bss
.align 8
lang_rt_heap_cur:
    .zero 8
lang_rt_heap_end:
    .zero 8
lang_rt_free_head:
    .zero 8
lang_rt_frame_count:
    .zero 8
.align 8
lang_rt_frames:
    .zero 8 * 256

/* --------------------------------------------------------------------- */
/* Code                                                                  */
/* --------------------------------------------------------------------- */

.section .text

/* ===================================================================== */
/* ABI identity and process control                                      */
/* ===================================================================== */

.globl lang_rt_abi_version
.type lang_rt_abi_version, @function
lang_rt_abi_version:
    movl $LANG_RT_ABI_VERSION, %eax
    ret
.size lang_rt_abi_version, .-lang_rt_abi_version

.globl lang_rt_exit
.type lang_rt_exit, @function
lang_rt_exit:
    movl $SYS_EXIT, %eax
    syscall
    ud2
.size lang_rt_exit, .-lang_rt_exit

/* ===================================================================== */
/* Raw output                                                            */
/* ===================================================================== */

/* int64_t lang_rt_write(int fd, const void *buf, uint64_t len) */
.globl lang_rt_write
.type lang_rt_write, @function
lang_rt_write:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    movl %edi, %r12d          /* fd */
    movq %rsi, %r13           /* buf cursor */
    movq %rdx, %r14           /* remaining */
    xorq %rbx, %rbx           /* total written */
.Lwrite_loop:
    testq %r14, %r14
    jz .Lwrite_done
    movl $SYS_WRITE, %eax
    movl %r12d, %edi
    movq %r13, %rsi
    movq %r14, %rdx
    syscall
    testq %rax, %rax
    js .Lwrite_error
    jz .Lwrite_done
    addq %rax, %rbx
    addq %rax, %r13
    subq %rax, %r14
    jmp .Lwrite_loop
.Lwrite_error:
    cmpq $-4, %rax            /* -EINTR: retry */
    je .Lwrite_loop
    testq %rbx, %rbx
    jnz .Lwrite_done          /* report partial byte count */
    jmp .Lwrite_ret           /* return negative errno */
.Lwrite_done:
    movq %rbx, %rax
.Lwrite_ret:
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_write, .-lang_rt_write

/* Internal: write NUL-terminated string at rsi to fd edi. */
.Lwrite_cstr:
    testq %rsi, %rsi
    jz .Lwrite_cstr_ret
    movq %rsi, %rdx
.Lwrite_cstr_len:
    cmpb $0, (%rdx)
    je .Lwrite_cstr_have
    incq %rdx
    jmp .Lwrite_cstr_len
.Lwrite_cstr_have:
    subq %rsi, %rdx
    jmp lang_rt_write
.Lwrite_cstr_ret:
    ret

/* void lang_rt_print_str(LangStr s) */
.globl lang_rt_print_str
.type lang_rt_print_str, @function
lang_rt_print_str:
    movq %rsi, %rdx           /* len */
    movq %rdi, %rsi           /* data */
    movl $1, %edi
    jmp lang_rt_write
.size lang_rt_print_str, .-lang_rt_print_str

/* void lang_rt_eprint_str(LangStr s) */
.globl lang_rt_eprint_str
.type lang_rt_eprint_str, @function
lang_rt_eprint_str:
    movq %rsi, %rdx
    movq %rdi, %rsi
    movl $2, %edi
    jmp lang_rt_write
.size lang_rt_eprint_str, .-lang_rt_eprint_str

/* void lang_rt_print_nl(void) */
.globl lang_rt_print_nl
.type lang_rt_print_nl, @function
lang_rt_print_nl:
    leaq .Lnewline(%rip), %rsi
    movl $1, %edx
    movl $1, %edi
    jmp lang_rt_write
.size lang_rt_print_nl, .-lang_rt_print_nl

/* void lang_rt_eprint_nl(void) */
.globl lang_rt_eprint_nl
.type lang_rt_eprint_nl, @function
lang_rt_eprint_nl:
    leaq .Lnewline(%rip), %rsi
    movl $1, %edx
    movl $2, %edi
    jmp lang_rt_write
.size lang_rt_eprint_nl, .-lang_rt_eprint_nl

/* Internal: write unsigned value rsi in decimal to fd edi. */
.Lwrite_u64_fd:
    pushq %rbx
    pushq %r12
    pushq %r13
    subq $32, %rsp
    movl %edi, %r12d
    movq %rsi, %rax
    leaq 32(%rsp), %r13
    movq %r13, %rbx
    movq $10, %rcx
.Lu64_digit:
    xorl %edx, %edx
    divq %rcx
    addb $48, %dl
    decq %rbx
    movb %dl, (%rbx)
    testq %rax, %rax
    jnz .Lu64_digit
    movl %r12d, %edi
    movq %rbx, %rsi
    movq %r13, %rdx
    subq %rbx, %rdx
    call lang_rt_write
    addq $32, %rsp
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Internal: write signed value rsi in decimal to fd edi. */
.Lwrite_i64_fd:
    testq %rsi, %rsi
    jns .Lwrite_u64_fd
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    movl %edi, %r12d
    movq %rsi, %rbx
    movl %r12d, %edi
    leaq .Lminus(%rip), %rsi
    movl $1, %edx
    call lang_rt_write
    negq %rbx
    movl %r12d, %edi
    movq %rbx, %rsi
    call .Lwrite_u64_fd
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret

.globl lang_rt_print_u64
.type lang_rt_print_u64, @function
lang_rt_print_u64:
    movq %rdi, %rsi
    movl $1, %edi
    jmp .Lwrite_u64_fd
.size lang_rt_print_u64, .-lang_rt_print_u64

.globl lang_rt_print_i64
.type lang_rt_print_i64, @function
lang_rt_print_i64:
    movq %rdi, %rsi
    movl $1, %edi
    jmp .Lwrite_i64_fd
.size lang_rt_print_i64, .-lang_rt_print_i64

.globl lang_rt_print_u32
.type lang_rt_print_u32, @function
lang_rt_print_u32:
    movl %edi, %esi           /* zero-extends to rsi */
    movl $1, %edi
    jmp .Lwrite_u64_fd
.size lang_rt_print_u32, .-lang_rt_print_u32

.globl lang_rt_print_i32
.type lang_rt_print_i32, @function
lang_rt_print_i32:
    movslq %edi, %rsi
    movl $1, %edi
    jmp .Lwrite_i64_fd
.size lang_rt_print_i32, .-lang_rt_print_i32

.globl lang_rt_print_bool
.type lang_rt_print_bool, @function
lang_rt_print_bool:
    testb %dil, %dil
    jz .Lbool_false
    leaq .Ltrue_str(%rip), %rsi
    movl $4, %edx
    movl $1, %edi
    jmp lang_rt_write
.Lbool_false:
    leaq .Lfalse_str(%rip), %rsi
    movl $5, %edx
    movl $1, %edi
    jmp lang_rt_write
.size lang_rt_print_bool, .-lang_rt_print_bool

/* ===================================================================== */
/* Traps, fatal errors, assertions                                       */
/* ===================================================================== */

/* void lang_rt_trap(const char *code, const char *msg) */
.globl lang_rt_trap
.type lang_rt_trap, @function
lang_rt_trap:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12           /* code */
    movq %rsi, %r13           /* msg */
    movl $2, %edi
    leaq .Lerr_prefix(%rip), %rsi
    call .Lwrite_cstr
    movl $2, %edi
    movq %r12, %rsi
    call .Lwrite_cstr
    movl $2, %edi
    leaq .Lerr_mid(%rip), %rsi
    call .Lwrite_cstr
    movl $2, %edi
    movq %r13, %rsi
    call .Lwrite_cstr
    movl $2, %edi
    leaq .Lnewline(%rip), %rsi
    movl $1, %edx
    call lang_rt_write
    movq lang_rt_frame_count(%rip), %rax
    testq %rax, %rax
    jz .Ltrap_exit
    movl $2, %edi
    call lang_rt_backtrace_print
.Ltrap_exit:
    movl $LANG_RT_TRAP_EXIT_CODE, %edi
    call lang_rt_exit
    ud2
.size lang_rt_trap, .-lang_rt_trap

/* void lang_rt_fatal(const char *msg) */
.globl lang_rt_fatal
.type lang_rt_fatal, @function
lang_rt_fatal:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    movq %rdi, %r12
    movl $2, %edi
    leaq .Lfatal_prefix(%rip), %rsi
    call .Lwrite_cstr
    movl $2, %edi
    movq %r12, %rsi
    call .Lwrite_cstr
    movl $2, %edi
    leaq .Lnewline(%rip), %rsi
    movl $1, %edx
    call lang_rt_write
    movl $LANG_RT_FATAL_EXIT_CODE, %edi
    call lang_rt_exit
    ud2
.size lang_rt_fatal, .-lang_rt_fatal

/* void lang_rt_assert(bool v) */
.globl lang_rt_assert
.type lang_rt_assert, @function
lang_rt_assert:
    testb %dil, %dil
    jz .Lassert_fail
    ret
.Lassert_fail:
    leaq .Lmsg_assert(%rip), %rdi
    jmp lang_rt_fatal
.size lang_rt_assert, .-lang_rt_assert

.globl lang_rt_trap_bounds
.type lang_rt_trap_bounds, @function
lang_rt_trap_bounds:
    leaq .Lcode_r0001(%rip), %rdi
    leaq .Lmsg_bounds(%rip), %rsi
    jmp lang_rt_trap
.size lang_rt_trap_bounds, .-lang_rt_trap_bounds

.globl lang_rt_trap_overflow
.type lang_rt_trap_overflow, @function
lang_rt_trap_overflow:
    leaq .Lcode_r0002(%rip), %rdi
    leaq .Lmsg_overflow(%rip), %rsi
    jmp lang_rt_trap
.size lang_rt_trap_overflow, .-lang_rt_trap_overflow

.globl lang_rt_trap_divzero
.type lang_rt_trap_divzero, @function
lang_rt_trap_divzero:
    leaq .Lcode_r0003(%rip), %rdi
    leaq .Lmsg_divzero(%rip), %rsi
    jmp lang_rt_trap
.size lang_rt_trap_divzero, .-lang_rt_trap_divzero

/* ===================================================================== */
/* Bounds and checked arithmetic helpers                                 */
/* ===================================================================== */

/* void lang_rt_bounds(uint64_t index, uint64_t len) */
.globl lang_rt_bounds
.type lang_rt_bounds, @function
lang_rt_bounds:
    cmpq %rsi, %rdi
    jb .Lbounds_ok
    jmp lang_rt_trap_bounds
.Lbounds_ok:
    ret
.size lang_rt_bounds, .-lang_rt_bounds

.globl lang_rt_add_i32
.type lang_rt_add_i32, @function
lang_rt_add_i32:
    movl %edi, %eax
    addl %esi, %eax
    jo lang_rt_trap_overflow
    movslq %eax, %rax
    ret
.size lang_rt_add_i32, .-lang_rt_add_i32

.globl lang_rt_sub_i32
.type lang_rt_sub_i32, @function
lang_rt_sub_i32:
    movl %edi, %eax
    subl %esi, %eax
    jo lang_rt_trap_overflow
    movslq %eax, %rax
    ret
.size lang_rt_sub_i32, .-lang_rt_sub_i32

.globl lang_rt_mul_i32
.type lang_rt_mul_i32, @function
lang_rt_mul_i32:
    movl %edi, %eax
    imull %esi, %eax
    jo lang_rt_trap_overflow
    movslq %eax, %rax
    ret
.size lang_rt_mul_i32, .-lang_rt_mul_i32

.globl lang_rt_neg_i32
.type lang_rt_neg_i32, @function
lang_rt_neg_i32:
    movl %edi, %eax
    negl %eax
    jo lang_rt_trap_overflow
    movslq %eax, %rax
    ret
.size lang_rt_neg_i32, .-lang_rt_neg_i32

.globl lang_rt_add_i64
.type lang_rt_add_i64, @function
lang_rt_add_i64:
    movq %rdi, %rax
    addq %rsi, %rax
    jo lang_rt_trap_overflow
    ret
.size lang_rt_add_i64, .-lang_rt_add_i64

.globl lang_rt_sub_i64
.type lang_rt_sub_i64, @function
lang_rt_sub_i64:
    movq %rdi, %rax
    subq %rsi, %rax
    jo lang_rt_trap_overflow
    ret
.size lang_rt_sub_i64, .-lang_rt_sub_i64

.globl lang_rt_mul_i64
.type lang_rt_mul_i64, @function
lang_rt_mul_i64:
    movq %rdi, %rax
    imulq %rsi, %rax
    jo lang_rt_trap_overflow
    ret
.size lang_rt_mul_i64, .-lang_rt_mul_i64

.globl lang_rt_neg_i64
.type lang_rt_neg_i64, @function
lang_rt_neg_i64:
    movq %rdi, %rax
    negq %rax
    jo lang_rt_trap_overflow
    ret
.size lang_rt_neg_i64, .-lang_rt_neg_i64

.globl lang_rt_div_i32
.type lang_rt_div_i32, @function
lang_rt_div_i32:
    testl %esi, %esi
    jz lang_rt_trap_divzero
    cmpl $-2147483648, %edi
    jne .Ldiv_i32_do
    cmpl $-1, %esi
    je lang_rt_trap_overflow
.Ldiv_i32_do:
    movl %edi, %eax
    cltd
    idivl %esi
    movslq %eax, %rax
    ret
.size lang_rt_div_i32, .-lang_rt_div_i32

.globl lang_rt_mod_i32
.type lang_rt_mod_i32, @function
lang_rt_mod_i32:
    testl %esi, %esi
    jz lang_rt_trap_divzero
    cmpl $-2147483648, %edi
    jne .Lmod_i32_do
    cmpl $-1, %esi
    je lang_rt_trap_overflow
.Lmod_i32_do:
    movl %edi, %eax
    cltd
    idivl %esi
    movslq %edx, %rax
    ret
.size lang_rt_mod_i32, .-lang_rt_mod_i32

.globl lang_rt_div_i64
.type lang_rt_div_i64, @function
lang_rt_div_i64:
    testq %rsi, %rsi
    jz lang_rt_trap_divzero
    movabsq $0x8000000000000000, %rcx
    cmpq %rcx, %rdi
    jne .Ldiv_i64_do
    cmpq $-1, %rsi
    je lang_rt_trap_overflow
.Ldiv_i64_do:
    movq %rdi, %rax
    cqto
    idivq %rsi
    ret
.size lang_rt_div_i64, .-lang_rt_div_i64

.globl lang_rt_mod_i64
.type lang_rt_mod_i64, @function
lang_rt_mod_i64:
    testq %rsi, %rsi
    jz lang_rt_trap_divzero
    movabsq $0x8000000000000000, %rcx
    cmpq %rcx, %rdi
    jne .Lmod_i64_do
    cmpq $-1, %rsi
    je lang_rt_trap_overflow
.Lmod_i64_do:
    movq %rdi, %rax
    cqto
    idivq %rsi
    movq %rdx, %rax
    ret
.size lang_rt_mod_i64, .-lang_rt_mod_i64

.globl lang_rt_div_u32
.type lang_rt_div_u32, @function
lang_rt_div_u32:
    testl %esi, %esi
    jz lang_rt_trap_divzero
    movl %edi, %eax
    xorl %edx, %edx
    divl %esi
    ret
.size lang_rt_div_u32, .-lang_rt_div_u32

.globl lang_rt_mod_u32
.type lang_rt_mod_u32, @function
lang_rt_mod_u32:
    testl %esi, %esi
    jz lang_rt_trap_divzero
    movl %edi, %eax
    xorl %edx, %edx
    divl %esi
    movl %edx, %eax
    ret
.size lang_rt_mod_u32, .-lang_rt_mod_u32

.globl lang_rt_div_u64
.type lang_rt_div_u64, @function
lang_rt_div_u64:
    testq %rsi, %rsi
    jz lang_rt_trap_divzero
    movq %rdi, %rax
    xorq %rdx, %rdx
    divq %rsi
    ret
.size lang_rt_div_u64, .-lang_rt_div_u64

.globl lang_rt_mod_u64
.type lang_rt_mod_u64, @function
lang_rt_mod_u64:
    testq %rsi, %rsi
    jz lang_rt_trap_divzero
    movq %rdi, %rax
    xorq %rdx, %rdx
    divq %rsi
    movq %rdx, %rax
    ret
.size lang_rt_mod_u64, .-lang_rt_mod_u64

/* ===================================================================== */
/* Memory helpers                                                        */
/* ===================================================================== */

.globl lang_rt_memcpy
.type lang_rt_memcpy, @function
lang_rt_memcpy:
    movq %rdi, %rax
    movq %rdx, %rcx
    cld
    rep movsb
    ret
.size lang_rt_memcpy, .-lang_rt_memcpy

.globl lang_rt_memset
.type lang_rt_memset, @function
lang_rt_memset:
    movq %rdi, %r8
    movl %esi, %eax
    movq %rdx, %rcx
    cld
    rep stosb
    movq %r8, %rax
    ret
.size lang_rt_memset, .-lang_rt_memset

/* ===================================================================== */
/* Heap: mmap-backed deterministic bump + first-fit free list            */
/*                                                                       */
/* Block layout (16-byte header, 16-byte aligned payload):               */
/*   payload - 16 : capacity in bytes (multiple of 16)                   */
/*   payload - 8  : reserved (0)                                         */
/*   freed payload: next free-list pointer (offset 0)                    */
/* ===================================================================== */

/* void *lang_rt_alloc(uint64_t size) */
.globl lang_rt_alloc
.type lang_rt_alloc, @function
lang_rt_alloc:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    movq %rdi, %rax
    testq %rax, %rax
    jnz .Lalloc_nonzero
    movl $16, %eax
.Lalloc_nonzero:
    addq $15, %rax
    jc .Lalloc_fail
    andq $-16, %rax
    jz .Lalloc_fail
    movq %rax, %r12           /* capacity */
    addq $16, %rax
    jc .Lalloc_fail
    movq %rax, %r13           /* total block bytes */

    /* First-fit search of the free list. */
    leaq lang_rt_free_head(%rip), %rbx
    movq (%rbx), %rcx
.Lalloc_search:
    testq %rcx, %rcx
    jz .Lalloc_bump
    movq -16(%rcx), %rax
    cmpq %r12, %rax
    jae .Lalloc_take
    movq %rcx, %rbx
    movq (%rcx), %rcx
    jmp .Lalloc_search
.Lalloc_take:
    movq (%rcx), %rax
    movq %rax, (%rbx)
    movq %rcx, %rax
    jmp .Lalloc_ret

.Lalloc_bump:
    movq lang_rt_heap_cur(%rip), %rax
    movq lang_rt_heap_end(%rip), %rdx
    movq %rax, %r14
    addq %r13, %r14
    jc .Lalloc_newchunk
    cmpq %rdx, %r14
    ja .Lalloc_newchunk
    movq %r14, lang_rt_heap_cur(%rip)
    movq %r12, (%rax)
    movq $0, 8(%rax)
    addq $16, %rax
    jmp .Lalloc_ret

.Lalloc_newchunk:
    /* mmap length = max(HEAP_CHUNK_BYTES, round_up(total, PAGE_BYTES)). */
    movl $HEAP_CHUNK_BYTES, %ebx
    movq %r13, %rax
    addq $(PAGE_BYTES - 1), %rax
    jc .Lalloc_fail
    andq $-PAGE_BYTES, %rax
    cmpq %rbx, %rax
    jbe .Lalloc_do_mmap
    movq %rax, %rbx
.Lalloc_do_mmap:
    xorl %edi, %edi           /* addr = NULL */
    movq %rbx, %rsi           /* length */
    movl $PROT_READ_WRITE, %edx
    movl $MAP_PRIVATE_ANON, %r10d
    movq $-1, %r8             /* fd = -1 */
    xorl %r9d, %r9d           /* offset = 0 */
    movl $SYS_MMAP, %eax
    syscall
    cmpq $-4095, %rax
    jae .Lalloc_fail
    movq %rax, %r14           /* chunk base */
    leaq (%r14, %r13), %rcx
    movq %rcx, lang_rt_heap_cur(%rip)
    leaq (%r14, %rbx), %rcx
    movq %rcx, lang_rt_heap_end(%rip)
    movq %r12, (%r14)
    movq $0, 8(%r14)
    leaq 16(%r14), %rax
    jmp .Lalloc_ret

.Lalloc_fail:
    xorl %eax, %eax
.Lalloc_ret:
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_alloc, .-lang_rt_alloc

/* void lang_rt_free(void *ptr) */
.globl lang_rt_free
.type lang_rt_free, @function
lang_rt_free:
    testq %rdi, %rdi
    jz .Lfree_ret
    movq lang_rt_free_head(%rip), %rax
    movq %rax, (%rdi)
    movq %rdi, lang_rt_free_head(%rip)
.Lfree_ret:
    ret
.size lang_rt_free, .-lang_rt_free

/* void *lang_rt_realloc(void *ptr, uint64_t size) */
.globl lang_rt_realloc
.type lang_rt_realloc, @function
lang_rt_realloc:
    testq %rdi, %rdi
    jz .Lrealloc_alloc
    testq %rsi, %rsi
    jz .Lrealloc_free
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %rbx           /* old payload */
    movq %rsi, %r12           /* requested size */
    movq -16(%rbx), %rax
    cmpq %r12, %rax
    jae .Lrealloc_same
    movq %r12, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lrealloc_fail
    movq %rax, %r13           /* new payload */
    movq -16(%rbx), %rcx
    cmpq %r12, %rcx
    jbe .Lrealloc_copy
    movq %r12, %rcx
.Lrealloc_copy:
    movq %r13, %rdi
    movq %rbx, %rsi
    cld
    rep movsb
    movq %rbx, %rdi
    call lang_rt_free
    movq %r13, %rax
    jmp .Lrealloc_ret
.Lrealloc_same:
    movq %rbx, %rax
    jmp .Lrealloc_ret
.Lrealloc_fail:
    xorl %eax, %eax
.Lrealloc_ret:
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lrealloc_alloc:
    movq %rsi, %rdi
    jmp lang_rt_alloc
.Lrealloc_free:
    subq $8, %rsp
    call lang_rt_free
    addq $8, %rsp
    xorl %eax, %eax
    ret
.size lang_rt_realloc, .-lang_rt_realloc

/* ===================================================================== */
/* Strings                                                               */
/* ===================================================================== */

/* uint64_t lang_rt_str_len(LangStr s) */
.globl lang_rt_str_len
.type lang_rt_str_len, @function
lang_rt_str_len:
    movq %rsi, %rax
    ret
.size lang_rt_str_len, .-lang_rt_str_len

/* LangStr lang_rt_str_concat(LangStr a, LangStr b) */
.globl lang_rt_str_concat
.type lang_rt_str_concat, @function
lang_rt_str_concat:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rdi, %r12           /* a.data */
    movq %rsi, %r13           /* a.len */
    movq %rdx, %r14           /* b.data */
    movq %rcx, %r15           /* b.len */
    movq %r13, %rbx
    addq %r15, %rbx
    jc .Lconcat_too_large
    movq %rbx, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lconcat_oom
    movq %rax, %r8            /* result data */
    movq %r8, %rdi
    movq %r12, %rsi
    movq %r13, %rcx
    cld
    rep movsb
    movq %r14, %rsi
    movq %r15, %rcx
    rep movsb
    movq %r8, %rax
    movq %rbx, %rdx
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.Lconcat_too_large:
    leaq .Lmsg_str_too_large(%rip), %rdi
    call lang_rt_fatal
    ud2
.Lconcat_oom:
    leaq .Lmsg_oom(%rip), %rdi
    call lang_rt_fatal
    ud2
.size lang_rt_str_concat, .-lang_rt_str_concat

/* ===================================================================== */
/* Frame / backtrace hook                                                */
/* ===================================================================== */

/* void lang_rt_frame_push(const LangRtFrame *frame) */
.globl lang_rt_frame_push
.type lang_rt_frame_push, @function
lang_rt_frame_push:
    testq %rdi, %rdi
    jz .Lframe_push_ret
    movq lang_rt_frame_count(%rip), %rax
    cmpq $LANG_RT_MAX_FRAMES, %rax
    jae .Lframe_push_ret
    leaq lang_rt_frames(%rip), %rcx
    movq %rdi, (%rcx,%rax,8)
    incq %rax
    movq %rax, lang_rt_frame_count(%rip)
.Lframe_push_ret:
    ret
.size lang_rt_frame_push, .-lang_rt_frame_push

/* void lang_rt_frame_pop(void) */
.globl lang_rt_frame_pop
.type lang_rt_frame_pop, @function
lang_rt_frame_pop:
    movq lang_rt_frame_count(%rip), %rax
    testq %rax, %rax
    jz .Lframe_pop_ret
    decq %rax
    movq %rax, lang_rt_frame_count(%rip)
.Lframe_pop_ret:
    ret
.size lang_rt_frame_pop, .-lang_rt_frame_pop

/* void lang_rt_frame_reset(void) */
.globl lang_rt_frame_reset
.type lang_rt_frame_reset, @function
lang_rt_frame_reset:
    movq $0, lang_rt_frame_count(%rip)
    ret
.size lang_rt_frame_reset, .-lang_rt_frame_reset

/* void lang_rt_backtrace_print(int fd) */
.globl lang_rt_backtrace_print
.type lang_rt_backtrace_print, @function
lang_rt_backtrace_print:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movl %edi, %r12d          /* fd */
    movq lang_rt_frame_count(%rip), %r13
    testq %r13, %r13
    jz .Lbt_done
    leaq lang_rt_frames(%rip), %r14
    movq %r13, %rbx           /* index = count */
.Lbt_loop:
    decq %rbx
    movq (%r14,%rbx,8), %r15
    movl %r12d, %edi
    leaq .Lbt_prefix(%rip), %rsi
    call .Lwrite_cstr
    movq 16(%r15), %rax       /* module (optional) */
    testq %rax, %rax
    jz .Lbt_no_module
    cmpb $0, (%rax)
    je .Lbt_no_module
    movl %r12d, %edi
    movq %rax, %rsi
    call .Lwrite_cstr
    movl %r12d, %edi
    leaq .Lbt_modsep(%rip), %rsi
    call .Lwrite_cstr
.Lbt_no_module:
    movq (%r15), %rsi         /* func */
    testq %rsi, %rsi
    jnz .Lbt_have_func
    leaq .Lnull_name(%rip), %rsi
.Lbt_have_func:
    movl %r12d, %edi
    call .Lwrite_cstr
    movl %r12d, %edi
    leaq .Lbt_open(%rip), %rsi
    call .Lwrite_cstr
    movq 8(%r15), %rsi        /* file */
    testq %rsi, %rsi
    jnz .Lbt_have_file
    leaq .Lnull_name(%rip), %rsi
.Lbt_have_file:
    movl %r12d, %edi
    call .Lwrite_cstr
    movl %r12d, %edi
    leaq .Lbt_colon(%rip), %rsi
    call .Lwrite_cstr
    movl %r12d, %edi
    movl 24(%r15), %esi
    call .Lwrite_u64_fd
    movl %r12d, %edi
    leaq .Lbt_colon(%rip), %rsi
    call .Lwrite_cstr
    movl %r12d, %edi
    movl 28(%r15), %esi
    call .Lwrite_u64_fd
    movl %r12d, %edi
    leaq .Lbt_close(%rip), %rsi
    call .Lwrite_cstr
    testq %rbx, %rbx
    jnz .Lbt_loop
.Lbt_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_backtrace_print, .-lang_rt_backtrace_print

/* ===================================================================== */
/* Reserved concurrency ABI v1 stubs: return -LANG_RT_ENOSYS             */
/* ===================================================================== */

.macro LANG_RT_STUB name
.globl \name
.type \name, @function
\name:
    movq $-LANG_RT_ENOSYS, %rax
    ret
.size \name, .-\name
.endm

LANG_RT_STUB lang_rt_atomic_load_i64
LANG_RT_STUB lang_rt_atomic_store_i64
LANG_RT_STUB lang_rt_atomic_cas_i64
LANG_RT_STUB lang_rt_atomic_fetch_add_i64

LANG_RT_STUB lang_rt_thread_spawn
LANG_RT_STUB lang_rt_thread_join
LANG_RT_STUB lang_rt_thread_yield

LANG_RT_STUB lang_rt_chan_create
LANG_RT_STUB lang_rt_chan_send
LANG_RT_STUB lang_rt_chan_recv
LANG_RT_STUB lang_rt_chan_close

LANG_RT_STUB lang_rt_task_spawn
LANG_RT_STUB lang_rt_task_join
LANG_RT_STUB lang_rt_task_cancel
LANG_RT_STUB lang_rt_task_yield

/* Non-executable stack note for GNU ld. */
.section .note.GNU-stack,"",@progbits
