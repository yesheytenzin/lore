# librt_x64.S — Lang freestanding runtime ABI v2 for x86-64 Linux.
#
# GNU as (AT&T syntax), no libc, no CRT, no C compiler path.  All OS access
# is via raw Linux x86-64 syscalls.  ABI contract and struct layouts are
# defined in src/runtime/librt.h and docs/librt-abi.md.
#
# Assemble:  as --64 --fatal-warnings -o librt.o src/runtime/librt_x64.S
# Link:      ld --build-id=none -o prog prog.o librt.o

.equ LANG_RT_ABI_VERSION, 2
.equ LANG_RT_ENOSYS, 38
.equ LANG_RT_MAX_FRAMES, 256
.equ LANG_RT_TRAP_EXIT_CODE, 101
.equ LANG_RT_FATAL_EXIT_CODE, 1

.equ SYS_WRITE, 1
.equ SYS_MMAP, 9
.equ SYS_MUNMAP, 11
.equ SYS_SCHED_YIELD, 24
.equ SYS_CLONE, 56
.equ SYS_EXIT, 60
.equ SYS_ARCH_PRCTL, 158
.equ SYS_GETTID, 186
.equ SYS_FUTEX, 202
.equ SYS_EXIT_GROUP, 231

.equ PROT_READ_WRITE, 3
.equ MAP_PRIVATE_ANON, 0x22
.equ HEAP_CHUNK_BYTES, 65536
.equ PAGE_BYTES, 4096

/* Linux errno values returned as negative int64 status codes. */
.equ ERR_EINTR, 4
.equ ERR_EAGAIN, 11
.equ ERR_ENOMEM, 12
.equ ERR_EFAULT, 14
.equ ERR_EBUSY, 16
.equ ERR_EINVAL, 22
.equ ERR_EPIPE, 32
.equ ERR_EDEADLK, 35
.equ ERR_ENODATA, 61
.equ ERR_ECANCELED, 125

/* futex operations */
.equ FUTEX_WAIT, 0
.equ FUTEX_WAKE, 1

/* Raw Linux clone(2) flags for a shared-VM OS thread with a private TLS. */
.equ CLONE_VM, 0x00000100
.equ CLONE_FS, 0x00000200
.equ CLONE_FILES, 0x00000400
.equ CLONE_SIGHAND, 0x00000800
.equ CLONE_THREAD, 0x00010000
.equ CLONE_SYSVSEM, 0x00040000
.equ CLONE_SETTLS, 0x00080000
.equ CLONE_CHILD_CLEARTID, 0x00200000
.equ CLONE_FLAGS, (CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM | CLONE_SETTLS | CLONE_CHILD_CLEARTID)

.equ ARCH_SET_FS, 0x1002

/* Thread/task control block layout (one zero-filled 4 KiB mmap page). */
.equ TCB_SELF, 0            /* self pointer, also TLS word at %fs:0 */
.equ TCB_ENTRY, 8
.equ TCB_ARG, 16
.equ TCB_STACK_BASE, 24
.equ TCB_STACK_SIZE, 32
.equ TCB_STATE, 40          /* u32: 0 running, 1 entry returned */
.equ TCB_CANCEL, 44         /* u32: non-zero once cancellation requested */
.equ TCB_TID, 48            /* u32: child_tid; kernel clears on exit */
.equ TCB_EXIT_CANCEL, 52    /* u32: cancel flag observed when entry returned */
.equ TCB_IS_TASK, 56        /* u32 */
.equ TCB_FRAME_COUNT, 64    /* u64 */
.equ TCB_FRAMES, 128        /* 256 * 8 pointer entries */
.equ TCB_PAGE_BYTES, 4096
.equ THREAD_STACK_BYTES, 524288

/* Fixed-size handle tables. */
.equ MAX_HANDLES, 256

/* Bounded channel layout (allocated with lang_rt_alloc). */
.equ CHAN_LOCK, 0           /* u32 spinlock */
.equ CHAN_STATE, 4          /* u32: 0 open, 1 closed */
.equ CHAN_EPOCH, 8          /* u32 futex word bumped on every state change */
.equ CHAN_COUNT, 16         /* u64 queued messages */
.equ CHAN_HEAD, 24          /* u64 ring head */
.equ CHAN_TAIL, 32          /* u64 ring tail */
.equ CHAN_CAP, 40           /* u64 capacity (messages) */
.equ CHAN_SLOTS, 48         /* pointer to ring of {ptr,len} pairs */
.equ CHAN_STRUCT_BYTES, 64
.equ CHAN_SLOT_BYTES, 16

/* Mutex layout (allocated with lang_rt_alloc). */
.equ MUTEX_WORD, 0          /* u32: 0 unlocked, 1 locked, 2 locked+waiters */
.equ MUTEX_STRUCT_BYTES, 8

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
.align 4
lang_rt_heap_lock:
    .zero 4
lang_rt_handle_lock:
    .zero 4
lang_rt_tls_ready:
    .zero 4
.align 8
lang_rt_heap_cur:
    .zero 8
lang_rt_heap_end:
    .zero 8
lang_rt_free_head:
    .zero 8
.align 16
lang_rt_main_tcb:
    .zero 4096
.align 8
lang_rt_thread_handles:
    .zero 8 * 256
lang_rt_task_handles:
    .zero 8 * 256
lang_rt_chan_handles:
    .zero 8 * 256
lang_rt_mutex_handles:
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
    movl $SYS_EXIT_GROUP, %eax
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
    call .Lensure_tls
    movq %fs:0, %rax
    cmpq $0, TCB_FRAME_COUNT(%rax)
    je .Ltrap_exit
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

/* Internal spinlock helpers.  rdi = pointer to u32 word; clobbers rax only. */
.Lspin_lock:
    movl $1, %eax
    xchgl %eax, (%rdi)
    testl %eax, %eax
    jz .Lspin_lock_done
.Lspin_lock_wait:
    pause
    movl $1, %eax
    xchgl %eax, (%rdi)
    testl %eax, %eax
    jnz .Lspin_lock_wait
.Lspin_lock_done:
    ret

.Lspin_unlock:
    movl $0, (%rdi)
    ret

/* Raw anonymous mmap: rdi = length; rax = address or negative errno. */
.Lmmap_zero:
    movq %rdi, %rsi
    xorl %edi, %edi
    movl $PROT_READ_WRITE, %edx
    movl $MAP_PRIVATE_ANON, %r10d
    movq $-1, %r8
    xorl %r9d, %r9d
    movl $SYS_MMAP, %eax
    syscall
    ret

/* Raw munmap: rdi = address, rsi = length. */
.Lmunmap:
    movl $SYS_MUNMAP, %eax
    syscall
    ret

/* Handle table lookup (lock-free atomic pointer load).
 * rdi = handle index as signed i64, rsi = table base; rax = pointer or 0. */
.Lhandle_get:
    cmpq $0, %rdi
    jl .Lhandle_get_none
    cmpq $MAX_HANDLES, %rdi
    jae .Lhandle_get_none
    movq (%rsi,%rdi,8), %rax
    ret
.Lhandle_get_none:
    xorl %eax, %eax
    ret

/* Find first zero slot in a fixed handle table (caller holds handle lock).
 * rdi = table base; rax = index or -1. */
.Ltable_find_slot:
    xorl %eax, %eax
.Ltable_find_loop:
    cmpq $MAX_HANDLES, %rax
    jae .Ltable_find_full
    cmpq $0, (%rdi,%rax,8)
    je .Ltable_find_done
    incq %rax
    jmp .Ltable_find_loop
.Ltable_find_full:
    movq $-1, %rax
.Ltable_find_done:
    ret

/* void *lang_rt_alloc(uint64_t size) */
.globl lang_rt_alloc
.type lang_rt_alloc, @function
lang_rt_alloc:
    pushq %rbx
    movq %rdi, %rbx
    leaq lang_rt_heap_lock(%rip), %rdi
    call .Lspin_lock
    movq %rbx, %rdi
    call .Lalloc_core
    movq %rax, %rbx
    leaq lang_rt_heap_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rax
    popq %rbx
    ret
.size lang_rt_alloc, .-lang_rt_alloc

/* Internal unlocked allocator core; caller holds lang_rt_heap_lock. */
.Lalloc_core:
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

/* void lang_rt_free(void *ptr) */
.globl lang_rt_free
.type lang_rt_free, @function
lang_rt_free:
    testq %rdi, %rdi
    jz .Lfree_pub_ret
    pushq %rbx
    movq %rdi, %rbx
    leaq lang_rt_heap_lock(%rip), %rdi
    call .Lspin_lock
    movq %rbx, %rdi
    call .Lfree_core
    leaq lang_rt_heap_lock(%rip), %rdi
    call .Lspin_unlock
    popq %rbx
.Lfree_pub_ret:
    ret
.size lang_rt_free, .-lang_rt_free

.Lfree_core:
    testq %rdi, %rdi
    jz .Lfree_ret
    movq lang_rt_free_head(%rip), %rax
    movq %rax, (%rdi)
    movq %rdi, lang_rt_free_head(%rip)
.Lfree_ret:
    ret

/* void *lang_rt_realloc(void *ptr, uint64_t size) */
.globl lang_rt_realloc
.type lang_rt_realloc, @function
lang_rt_realloc:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    movq %rdi, %rbx
    movq %rsi, %r12
    leaq lang_rt_heap_lock(%rip), %rdi
    call .Lspin_lock
    movq %rbx, %rdi
    movq %r12, %rsi
    call .Lrealloc_core
    movq %rax, %rbx
    leaq lang_rt_heap_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rax
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_realloc, .-lang_rt_realloc

/* Internal unlocked realloc core; caller holds lang_rt_heap_lock. */
.Lrealloc_core:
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
    call .Lalloc_core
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
    call .Lfree_core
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
    jmp .Lalloc_core
.Lrealloc_free:
    subq $8, %rsp
    call .Lfree_core
    addq $8, %rsp
    xorl %eax, %eax
    ret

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
    subq $8, %rsp
    call .Lensure_tls
    addq $8, %rsp
    movq %fs:0, %rdx
    movq TCB_FRAME_COUNT(%rdx), %rax
    cmpq $LANG_RT_MAX_FRAMES, %rax
    jae .Lframe_push_ret
    movq %rdi, TCB_FRAMES(%rdx,%rax,8)
    incq %rax
    movq %rax, TCB_FRAME_COUNT(%rdx)
.Lframe_push_ret:
    ret
.size lang_rt_frame_push, .-lang_rt_frame_push

/* void lang_rt_frame_pop(void) */
.globl lang_rt_frame_pop
.type lang_rt_frame_pop, @function
lang_rt_frame_pop:
    subq $8, %rsp
    call .Lensure_tls
    addq $8, %rsp
    movq %fs:0, %rdx
    movq TCB_FRAME_COUNT(%rdx), %rax
    testq %rax, %rax
    jz .Lframe_pop_ret
    decq %rax
    movq %rax, TCB_FRAME_COUNT(%rdx)
.Lframe_pop_ret:
    ret
.size lang_rt_frame_pop, .-lang_rt_frame_pop

/* void lang_rt_frame_reset(void) */
.globl lang_rt_frame_reset
.type lang_rt_frame_reset, @function
lang_rt_frame_reset:
    subq $8, %rsp
    call .Lensure_tls
    addq $8, %rsp
    movq %fs:0, %rdx
    movq $0, TCB_FRAME_COUNT(%rdx)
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
    call .Lensure_tls
    movq %fs:0, %r14
    movq TCB_FRAME_COUNT(%r14), %r13
    testq %r13, %r13
    jz .Lbt_done
    addq $TCB_FRAMES, %r14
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
/* Thread-local storage bootstrap (per-thread frames and task state)     */
/* ===================================================================== */

/* Lazily point %fs at the static main-thread TCB.  Preserves rdi/rsi;
 * clobbers rax, rcx, r11 (syscall). */
.Lensure_tls:
    cmpl $0, lang_rt_tls_ready(%rip)
    jne .Lensure_tls_done
    pushq %rdi
    pushq %rsi
    leaq lang_rt_main_tcb(%rip), %rax
    movq %rax, TCB_SELF(%rax)
    movq $0, TCB_FRAME_COUNT(%rax)
    movq %rax, %rsi
    movl $ARCH_SET_FS, %edi
    movl $SYS_ARCH_PRCTL, %eax
    syscall
    movl $1, lang_rt_tls_ready(%rip)
    popq %rsi
    popq %rdi
.Lensure_tls_done:
    ret

/* ===================================================================== */
/* Atomics (x86-64 TSO; ordering values 0..4 all accepted)               */
/* ===================================================================== */

/* int64_t lang_rt_atomic_load_i64(const void *ptr, uint32_t ordering) */
.globl lang_rt_atomic_load_i64
.type lang_rt_atomic_load_i64, @function
lang_rt_atomic_load_i64:
    movq (%rdi), %rax
    ret
.size lang_rt_atomic_load_i64, .-lang_rt_atomic_load_i64

/* int64_t lang_rt_atomic_store_i64(void *ptr, int64_t value, uint32_t ord) */
.globl lang_rt_atomic_store_i64
.type lang_rt_atomic_store_i64, @function
lang_rt_atomic_store_i64:
    cmpl $4, %edx             /* SeqCst store uses xchg (full barrier) */
    je .Latom_store_seqcst
    movq %rsi, (%rdi)
    xorl %eax, %eax
    ret
.Latom_store_seqcst:
    movq %rsi, %rax
    xchgq %rax, (%rdi)
    xorl %eax, %eax
    ret
.size lang_rt_atomic_store_i64, .-lang_rt_atomic_store_i64

/* int64_t lang_rt_atomic_cas_i64(void *ptr, int64_t expected,
 *                               int64_t desired, uint32_t ordering)
 * Returns the previously observed value (compare to expected). */
.globl lang_rt_atomic_cas_i64
.type lang_rt_atomic_cas_i64, @function
lang_rt_atomic_cas_i64:
    movq %rsi, %rax
    lock cmpxchgq %rdx, (%rdi)
    ret
.size lang_rt_atomic_cas_i64, .-lang_rt_atomic_cas_i64

/* int64_t lang_rt_atomic_fetch_add_i64(void *ptr, int64_t delta, uint32_t ord)
 * Returns the previous value. */
.globl lang_rt_atomic_fetch_add_i64
.type lang_rt_atomic_fetch_add_i64, @function
lang_rt_atomic_fetch_add_i64:
    movq %rsi, %rax
    lock xaddq %rax, (%rdi)
    ret
.size lang_rt_atomic_fetch_add_i64, .-lang_rt_atomic_fetch_add_i64

/* int64_t lang_rt_atomic_fetch_sub_i64(void *ptr, int64_t delta, uint32_t ord)
 * Returns the previous value. */
.globl lang_rt_atomic_fetch_sub_i64
.type lang_rt_atomic_fetch_sub_i64, @function
lang_rt_atomic_fetch_sub_i64:
    movq %rsi, %rax
    negq %rax
    lock xaddq %rax, (%rdi)
    ret
.size lang_rt_atomic_fetch_sub_i64, .-lang_rt_atomic_fetch_sub_i64

/* int64_t lang_rt_atomic_swap_i64(void *ptr, int64_t value, uint32_t ord)
 * Returns the previous value. */
.globl lang_rt_atomic_swap_i64
.type lang_rt_atomic_swap_i64, @function
lang_rt_atomic_swap_i64:
    movq %rsi, %rax
    xchgq %rax, (%rdi)
    ret
.size lang_rt_atomic_swap_i64, .-lang_rt_atomic_swap_i64

/* ===================================================================== */
/* Raw futex wrappers                                                     */
/* ===================================================================== */

/* int64_t lang_rt_futex_wait(void *addr, int32_t expected, int64_t timeout_ns)
 * timeout_ns < 0 waits indefinitely; otherwise a relative timeout.
 * Returns 0 on wake, -EAGAIN if *addr != expected, -ETIMEDOUT, -EINTR,
 * or another negative errno from futex(2). */
.globl lang_rt_futex_wait
.type lang_rt_futex_wait, @function
lang_rt_futex_wait:
    subq $32, %rsp
    xorl %r10d, %r10d
    testq %rdx, %rdx
    js .Lfw_ready
    movq %rdx, %rax
    xorq %rdx, %rdx
    movl $1000000000, %ecx
    divq %rcx                 /* rax = seconds, rdx = nanoseconds */
    movq %rax, 0(%rsp)
    movq %rdx, 8(%rsp)
    movq %rsp, %r10
.Lfw_ready:
    movl %esi, %edx           /* expected */
    movl $FUTEX_WAIT, %esi
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_FUTEX, %eax
    syscall
    addq $32, %rsp
    ret
.size lang_rt_futex_wait, .-lang_rt_futex_wait

/* int64_t lang_rt_futex_wake(void *addr, int32_t count) */
.globl lang_rt_futex_wake
.type lang_rt_futex_wake, @function
lang_rt_futex_wake:
    movl %esi, %edx           /* count */
    movl $FUTEX_WAKE, %esi
    xorl %r10d, %r10d
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_FUTEX, %eax
    syscall
    ret
.size lang_rt_futex_wake, .-lang_rt_futex_wake

/* ===================================================================== */
/* Mutex handles: futex-backed lock word with waiter bit                 */
/* ===================================================================== */

/* int64_t lang_rt_mutex_create(void) */
.globl lang_rt_mutex_create
.type lang_rt_mutex_create, @function
lang_rt_mutex_create:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    movl $MUTEX_STRUCT_BYTES, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lmc_nomem
    movq %rax, %rbx
    movl $0, MUTEX_WORD(%rbx)
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_lock
    leaq lang_rt_mutex_handles(%rip), %rdi
    call .Ltable_find_slot
    cmpq $-1, %rax
    je .Lmc_full
    movq %rax, %r12
    leaq lang_rt_mutex_handles(%rip), %rcx
    movq %rbx, (%rcx,%r12,8)
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq %r12, %rax
    jmp .Lmc_done
.Lmc_full:
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rdi
    call lang_rt_free
    movq $-ERR_EAGAIN, %rax
    jmp .Lmc_done
.Lmc_nomem:
    movq $-ERR_ENOMEM, %rax
.Lmc_done:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_mutex_create, .-lang_rt_mutex_create

/* int64_t lang_rt_mutex_lock(int64_t mutex) */
.globl lang_rt_mutex_lock
.type lang_rt_mutex_lock, @function
lang_rt_mutex_lock:
    pushq %rbx
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_get
    testq %rax, %rax
    jz .Lml_invalid
    movq %rax, %rbx
    xorl %eax, %eax
    movl $1, %edx
    lock cmpxchgl %edx, MUTEX_WORD(%rbx)
    jz .Lml_ok
.Lml_loop:
    movl $2, %edx
    xchgl %edx, MUTEX_WORD(%rbx)
    testl %edx, %edx
    jz .Lml_ok
    movq %rbx, %rdi
    movl $2, %esi
    movq $-1, %rdx
    call lang_rt_futex_wait
    jmp .Lml_loop
.Lml_ok:
    xorl %eax, %eax
    popq %rbx
    ret
.Lml_invalid:
    movq $-ERR_EINVAL, %rax
    popq %rbx
    ret
.size lang_rt_mutex_lock, .-lang_rt_mutex_lock

/* int64_t lang_rt_mutex_trylock(int64_t mutex) */
.globl lang_rt_mutex_trylock
.type lang_rt_mutex_trylock, @function
lang_rt_mutex_trylock:
    subq $8, %rsp
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_get
    testq %rax, %rax
    jz .Lmt_invalid
    movq %rax, %rcx
    xorl %eax, %eax
    movl $1, %edx
    lock cmpxchgl %edx, MUTEX_WORD(%rcx)
    jz .Lmt_ok
    movq $-ERR_EBUSY, %rax
    addq $8, %rsp
    ret
.Lmt_ok:
    xorl %eax, %eax
    addq $8, %rsp
    ret
.Lmt_invalid:
    movq $-ERR_EINVAL, %rax
    addq $8, %rsp
    ret
.size lang_rt_mutex_trylock, .-lang_rt_mutex_trylock

/* int64_t lang_rt_mutex_unlock(int64_t mutex) */
.globl lang_rt_mutex_unlock
.type lang_rt_mutex_unlock, @function
lang_rt_mutex_unlock:
    subq $8, %rsp
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_get
    testq %rax, %rax
    jz .Lmu_invalid
    movq %rax, %rcx
    xorl %edx, %edx
    xchgl %edx, MUTEX_WORD(%rcx)
    cmpl $2, %edx
    jne .Lmu_ok
    movq %rcx, %rdi
    movl $1, %esi
    call lang_rt_futex_wake
.Lmu_ok:
    xorl %eax, %eax
    addq $8, %rsp
    ret
.Lmu_invalid:
    movq $-ERR_EINVAL, %rax
    addq $8, %rsp
    ret
.size lang_rt_mutex_unlock, .-lang_rt_mutex_unlock

/* int64_t lang_rt_mutex_destroy(int64_t mutex) */
.globl lang_rt_mutex_destroy
.type lang_rt_mutex_destroy, @function
lang_rt_mutex_destroy:
    pushq %rbx
    pushq %r12
    subq $8, %rsp
    movq %rdi, %r12
    leaq lang_rt_mutex_handles(%rip), %rsi
    call .Lhandle_get
    testq %rax, %rax
    jz .Lmd_invalid
    movq %rax, %rbx
    cmpl $0, MUTEX_WORD(%rbx)
    jne .Lmd_busy
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_lock
    leaq lang_rt_mutex_handles(%rip), %rcx
    cmpq %rbx, (%rcx,%r12,8)
    jne .Lmd_raced
    movq $0, (%rcx,%r12,8)
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rdi
    call lang_rt_free
    xorl %eax, %eax
    jmp .Lmd_done
.Lmd_raced:
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
.Lmd_invalid:
    movq $-ERR_EINVAL, %rax
    jmp .Lmd_done
.Lmd_busy:
    movq $-ERR_EBUSY, %rax
.Lmd_done:
    addq $8, %rsp
    popq %r12
    popq %rbx
    ret
.size lang_rt_mutex_destroy, .-lang_rt_mutex_destroy

/* ===================================================================== */
/* Bounded channels: ring of heap-owned messages + futex epoch waits     */
/* ===================================================================== */

/* int64_t lang_rt_chan_create(uint64_t capacity) */
.globl lang_rt_chan_create
.type lang_rt_chan_create, @function
lang_rt_chan_create:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    testq %r12, %r12
    jz .Lcc_inval
    movq $0x7fffffff, %rax
    cmpq %rax, %r12
    ja .Lcc_inval
    movl $CHAN_STRUCT_BYTES, %edi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lcc_nomem
    movq %rax, %rbx
    movl $0, CHAN_LOCK(%rbx)
    movl $0, CHAN_STATE(%rbx)
    movl $0, CHAN_EPOCH(%rbx)
    movq $0, CHAN_COUNT(%rbx)
    movq $0, CHAN_HEAD(%rbx)
    movq $0, CHAN_TAIL(%rbx)
    movq %r12, CHAN_CAP(%rbx)
    movq %r12, %rdi
    shlq $4, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lcc_slots_nomem
    movq %rax, CHAN_SLOTS(%rbx)
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_lock
    leaq lang_rt_chan_handles(%rip), %rdi
    call .Ltable_find_slot
    cmpq $-1, %rax
    je .Lcc_full
    movq %rax, %r13
    leaq lang_rt_chan_handles(%rip), %rcx
    movq %rbx, (%rcx,%r13,8)
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq %r13, %rax
    jmp .Lcc_done
.Lcc_full:
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq CHAN_SLOTS(%rbx), %rdi
    call lang_rt_free
.Lcc_struct_free:
    movq %rbx, %rdi
    call lang_rt_free
    movq $-ERR_EAGAIN, %rax
    jmp .Lcc_done
.Lcc_slots_nomem:
    movq %rbx, %rdi
    call lang_rt_free
    movq $-ERR_ENOMEM, %rax
    jmp .Lcc_done
.Lcc_nomem:
    movq $-ERR_ENOMEM, %rax
    jmp .Lcc_done
.Lcc_inval:
    movq $-ERR_EINVAL, %rax
.Lcc_done:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_chan_create, .-lang_rt_chan_create

/* int64_t lang_rt_chan_send(int64_t chan, const void *value, uint64_t size) */
.globl lang_rt_chan_send
.type lang_rt_chan_send, @function
lang_rt_chan_send:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsi, %r13           /* value */
    movq %rdx, %r14           /* size */
    leaq lang_rt_chan_handles(%rip), %rsi
    call .Lhandle_get
    testq %rax, %rax
    jz .Lcs_inval
    movq %rax, %r12
    testq %r14, %r14
    jz .Lcs_loop
    testq %r13, %r13
    jz .Lcs_fault
.Lcs_loop:
    leaq CHAN_LOCK(%r12), %rdi
    call .Lspin_lock
    cmpl $0, CHAN_STATE(%r12)
    jne .Lcs_closed
    movq CHAN_COUNT(%r12), %rax
    cmpq CHAN_CAP(%r12), %rax
    jae .Lcs_full
    testq %r14, %r14
    jz .Lcs_zero_msg
    movq %r14, %rdi
    call lang_rt_alloc
    testq %rax, %rax
    jz .Lcs_nomem
    movq %rax, %r15
    movq %r15, %rdi
    movq %r13, %rsi
    movq %r14, %rcx
    cld
    rep movsb
    jmp .Lcs_enqueue
.Lcs_zero_msg:
    xorl %r15d, %r15d
.Lcs_enqueue:
    movq CHAN_TAIL(%r12), %rbx
    movq CHAN_SLOTS(%r12), %rax
    movq %rbx, %rcx
    shlq $4, %rcx
    addq %rcx, %rax
    movq %r15, (%rax)
    movq %r14, 8(%rax)
    incq %rbx
    cmpq CHAN_CAP(%r12), %rbx
    jb .Lcs_tail_ok
    xorl %ebx, %ebx
.Lcs_tail_ok:
    movq %rbx, CHAN_TAIL(%r12)
    incq CHAN_COUNT(%r12)
    movl CHAN_EPOCH(%r12), %eax
    incl %eax
    movl %eax, CHAN_EPOCH(%r12)
    leaq CHAN_LOCK(%r12), %rdi
    call .Lspin_unlock
    leaq CHAN_EPOCH(%r12), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    xorl %eax, %eax
    jmp .Lcs_done
.Lcs_full:
    movl CHAN_EPOCH(%r12), %ebx
    leaq CHAN_LOCK(%r12), %rdi
    call .Lspin_unlock
    leaq CHAN_EPOCH(%r12), %rdi
    movl %ebx, %esi
    movq $-1, %rdx
    call lang_rt_futex_wait
    jmp .Lcs_loop
.Lcs_closed:
    leaq CHAN_LOCK(%r12), %rdi
    call .Lspin_unlock
    movq $-ERR_EPIPE, %rax
    jmp .Lcs_done
.Lcs_nomem:
    leaq CHAN_LOCK(%r12), %rdi
    call .Lspin_unlock
    movq $-ERR_ENOMEM, %rax
    jmp .Lcs_done
.Lcs_inval:
    movq $-ERR_EINVAL, %rax
    jmp .Lcs_done
.Lcs_fault:
    movq $-ERR_EFAULT, %rax
.Lcs_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_chan_send, .-lang_rt_chan_send

/* int64_t lang_rt_chan_recv(int64_t chan, void *out, uint64_t size) */
.globl lang_rt_chan_recv
.type lang_rt_chan_recv, @function
lang_rt_chan_recv:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsi, %r13           /* out */
    movq %rdx, %r14           /* size */
    leaq lang_rt_chan_handles(%rip), %rsi
    call .Lhandle_get
    testq %rax, %rax
    jz .Lcr_inval
    movq %rax, %r12
    testq %r14, %r14
    jz .Lcr_loop
    testq %r13, %r13
    jz .Lcr_fault
.Lcr_loop:
    leaq CHAN_LOCK(%r12), %rdi
    call .Lspin_lock
    movq CHAN_COUNT(%r12), %rax
    testq %rax, %rax
    jz .Lcr_empty
    movq CHAN_HEAD(%r12), %rbx
    movq CHAN_SLOTS(%r12), %rcx
    movq %rbx, %rdx
    shlq $4, %rdx
    addq %rdx, %rcx
    cmpq %r14, 8(%rcx)
    jne .Lcr_mismatch
    movq (%rcx), %r15
    incq %rbx
    cmpq CHAN_CAP(%r12), %rbx
    jb .Lcr_head_ok
    xorl %ebx, %ebx
.Lcr_head_ok:
    movq %rbx, CHAN_HEAD(%r12)
    decq CHAN_COUNT(%r12)
    movl CHAN_EPOCH(%r12), %eax
    incl %eax
    movl %eax, CHAN_EPOCH(%r12)
    leaq CHAN_LOCK(%r12), %rdi
    call .Lspin_unlock
    leaq CHAN_EPOCH(%r12), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    testq %r14, %r14
    jz .Lcr_after_copy
    movq %r13, %rdi
    movq %r15, %rsi
    movq %r14, %rcx
    cld
    rep movsb
.Lcr_after_copy:
    testq %r15, %r15
    jz .Lcr_ok
    movq %r15, %rdi
    call lang_rt_free
.Lcr_ok:
    xorl %eax, %eax
    jmp .Lcr_done
.Lcr_empty:
    cmpl $0, CHAN_STATE(%r12)
    jne .Lcr_closed_empty
    movl CHAN_EPOCH(%r12), %ebx
    leaq CHAN_LOCK(%r12), %rdi
    call .Lspin_unlock
    leaq CHAN_EPOCH(%r12), %rdi
    movl %ebx, %esi
    movq $-1, %rdx
    call lang_rt_futex_wait
    jmp .Lcr_loop
.Lcr_closed_empty:
    leaq CHAN_LOCK(%r12), %rdi
    call .Lspin_unlock
    movq $-ERR_ENODATA, %rax
    jmp .Lcr_done
.Lcr_mismatch:
    leaq CHAN_LOCK(%r12), %rdi
    call .Lspin_unlock
    movq $-ERR_EINVAL, %rax
    jmp .Lcr_done
.Lcr_inval:
    movq $-ERR_EINVAL, %rax
    jmp .Lcr_done
.Lcr_fault:
    movq $-ERR_EFAULT, %rax
.Lcr_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_chan_recv, .-lang_rt_chan_recv

/* int64_t lang_rt_chan_close(int64_t chan) */
.globl lang_rt_chan_close
.type lang_rt_chan_close, @function
lang_rt_chan_close:
    pushq %rbx
    leaq lang_rt_chan_handles(%rip), %rsi
    call .Lhandle_get
    testq %rax, %rax
    jz .Lch_invalid
    movq %rax, %rbx
    leaq CHAN_LOCK(%rbx), %rdi
    call .Lspin_lock
    movl $1, CHAN_STATE(%rbx)
    movl CHAN_EPOCH(%rbx), %eax
    incl %eax
    movl %eax, CHAN_EPOCH(%rbx)
    leaq CHAN_LOCK(%rbx), %rdi
    call .Lspin_unlock
    leaq CHAN_EPOCH(%rbx), %rdi
    movl $0x7fffffff, %esi
    call lang_rt_futex_wake
    xorl %eax, %eax
    popq %rbx
    ret
.Lch_invalid:
    movq $-ERR_EINVAL, %rax
    popq %rbx
    ret
.size lang_rt_chan_close, .-lang_rt_chan_close

/* int64_t lang_rt_chan_destroy(int64_t chan) */
.globl lang_rt_chan_destroy
.type lang_rt_chan_destroy, @function
lang_rt_chan_destroy:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12
    leaq lang_rt_chan_handles(%rip), %rsi
    call .Lhandle_get
    testq %rax, %rax
    jz .Lcd_inval
    movq %rax, %rbx
    leaq CHAN_LOCK(%rbx), %rdi
    call .Lspin_lock
    cmpl $1, CHAN_STATE(%rbx)
    jne .Lcd_busy
    movq CHAN_COUNT(%rbx), %r13
.Lcd_drain:
    testq %r13, %r13
    jz .Lcd_drained
    movq CHAN_HEAD(%rbx), %rax
    movq CHAN_SLOTS(%rbx), %rcx
    movq %rax, %rdx
    shlq $4, %rdx
    addq %rdx, %rcx
    movq (%rcx), %rdi
    incq %rax
    cmpq CHAN_CAP(%rbx), %rax
    jb .Lcd_head_ok
    xorl %eax, %eax
.Lcd_head_ok:
    movq %rax, CHAN_HEAD(%rbx)
    decq CHAN_COUNT(%rbx)
    testq %rdi, %rdi
    jz .Lcd_nofree
    call lang_rt_free
.Lcd_nofree:
    decq %r13
    jmp .Lcd_drain
.Lcd_drained:
    leaq CHAN_LOCK(%rbx), %rdi
    call .Lspin_unlock
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_lock
    leaq lang_rt_chan_handles(%rip), %rcx
    cmpq %rbx, (%rcx,%r12,8)
    jne .Lcd_raced
    movq $0, (%rcx,%r12,8)
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq CHAN_SLOTS(%rbx), %rdi
    call lang_rt_free
    movq %rbx, %rdi
    call lang_rt_free
    xorl %eax, %eax
    jmp .Lcd_done
.Lcd_raced:
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
.Lcd_inval:
    movq $-ERR_EINVAL, %rax
    jmp .Lcd_done
.Lcd_busy:
    leaq CHAN_LOCK(%rbx), %rdi
    call .Lspin_unlock
    movq $-ERR_EBUSY, %rax
.Lcd_done:
    popq %r13
    popq %r12
    popq %rbx
    ret
.size lang_rt_chan_destroy, .-lang_rt_chan_destroy

/* ===================================================================== */
/* OS threads and tasks: raw clone(2) with CLONE_THREAD + futex join      */
/* ===================================================================== */

/* int64_t lang_rt_thread_spawn(void (*entry)(void *), void *arg) */
.globl lang_rt_thread_spawn
.type lang_rt_thread_spawn, @function
lang_rt_thread_spawn:
    leaq lang_rt_thread_handles(%rip), %rdx
    xorl %ecx, %ecx
    jmp .Lspawn_common
.size lang_rt_thread_spawn, .-lang_rt_thread_spawn

/* int64_t lang_rt_task_spawn(void (*entry)(void *), void *arg) */
.globl lang_rt_task_spawn
.type lang_rt_task_spawn, @function
lang_rt_task_spawn:
    leaq lang_rt_task_handles(%rip), %rdx
    movl $1, %ecx
    jmp .Lspawn_common
.size lang_rt_task_spawn, .-lang_rt_task_spawn

/* Common spawn helper: rdi=entry, rsi=arg, rdx=handle table, ecx=is_task. */
.Lspawn_common:
    testq %rdi, %rdi
    jz .Lspawn_einval_early
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $64, %rsp
    movq %rdi, %rbx           /* entry */
    movq %rsi, %r12           /* arg */
    movq %rdx, %r13           /* handle table */
    movl %ecx, %r14d          /* is_task */
    call .Lensure_tls
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_lock
    movq %r13, %rdi
    call .Ltable_find_slot
    cmpq $-1, %rax
    je .Lspawn_no_slot
    movq %rax, 16(%rsp)       /* slot index */
    movl $TCB_PAGE_BYTES, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Lspawn_tcb_fail
    movq %rax, 0(%rsp)        /* tcb */
    movq %rax, TCB_SELF(%rax)
    movq %rbx, TCB_ENTRY(%rax)
    movq %r12, TCB_ARG(%rax)
    movl %r14d, TCB_IS_TASK(%rax)
    movl $0, TCB_STATE(%rax)
    movl $0, TCB_CANCEL(%rax)
    movl $0, TCB_TID(%rax)
    movl $0, TCB_EXIT_CANCEL(%rax)
    movq $0, TCB_FRAME_COUNT(%rax)
    movl $THREAD_STACK_BYTES, %edi
    call .Lmmap_zero
    cmpq $-4095, %rax
    jae .Lspawn_stack_fail
    movq %rax, 8(%rsp)        /* stack base */
    movq 0(%rsp), %rcx        /* tcb */
    movq %rax, TCB_STACK_BASE(%rcx)
    movq $THREAD_STACK_BYTES, TCB_STACK_SIZE(%rcx)
    leaq THREAD_STACK_BYTES(%rax), %rdx
    andq $-16, %rdx
    subq $8, %rdx
    movq %rcx, (%rdx)
    movq %rdx, 24(%rsp)       /* child stack pointer */
    movl $CLONE_FLAGS, %edi
    movq %rdx, %rsi
    xorl %edx, %edx
    leaq TCB_TID(%rcx), %r10  /* child_tid / clear-on-exit word */
    movq %rcx, %r8            /* TLS pointer = tcb */
    movl $SYS_CLONE, %eax
    syscall
    testq %rax, %rax
    js .Lspawn_clone_fail
    jz .Lspawn_child
    movq 0(%rsp), %rcx
    movq 16(%rsp), %rdx
    movq %rcx, (%r13,%rdx,8)
    movq %rdx, %rbx
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq %rbx, %rax
    jmp .Lspawn_return
.Lspawn_no_slot:
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq $-ERR_EAGAIN, %rax
    jmp .Lspawn_return
.Lspawn_tcb_fail:
    movq %rax, 32(%rsp)
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq 32(%rsp), %rax
    jmp .Lspawn_return
.Lspawn_stack_fail:
    movq %rax, 32(%rsp)
    movq 0(%rsp), %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq 32(%rsp), %rax
    jmp .Lspawn_return
.Lspawn_clone_fail:
    movq %rax, 32(%rsp)
    movq 8(%rsp), %rdi
    movl $THREAD_STACK_BYTES, %esi
    call .Lmunmap
    movq 0(%rsp), %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq 32(%rsp), %rax
    jmp .Lspawn_return
.Lspawn_return:
    addq $64, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* Child thread entry: kernel starts here with rsp = child_stack and
 * %fs = tcb (CLONE_SETTLS).  The tcb pointer sits at 0(%rsp). */
.Lspawn_einval_early:
    movq $-ERR_EINVAL, %rax
    ret

.Lspawn_child:
    popq %rbx
    /* Publish our kernel tid before running user code so join can wait on
     * CLONE_CHILD_CLEARTID without ever confusing "not started" with
     * "already exited". */
    movl $SYS_GETTID, %eax
    syscall
    movl %eax, TCB_TID(%rbx)
    movq TCB_ARG(%rbx), %rdi
    xorl %ebp, %ebp
    call *TCB_ENTRY(%rbx)
    movl TCB_CANCEL(%rbx), %eax
    movl %eax, TCB_EXIT_CANCEL(%rbx)
    movl $1, %eax
    xchgl %eax, TCB_STATE(%rbx)
    leaq TCB_STATE(%rbx), %rdi
    movl $FUTEX_WAKE, %esi
    movl $0x7fffffff, %edx
    xorl %r10d, %r10d
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_FUTEX, %eax
    syscall
    xorl %edi, %edi
    movl $SYS_EXIT, %eax
    syscall
    ud2

/* Shared join helper: rdi=handle, rsi=table, edx=is_task. */
.Ljoin_common:
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    subq $8, %rsp
    movq %rdi, %r12
    movq %rsi, %r13
    movl %edx, %r14d
    call .Lhandle_get
    testq %rax, %rax
    jz .Lj_invalid
    movq %rax, %rbx
    call .Lensure_tls
    movq %fs:0, %rcx
    cmpq %rbx, %rcx
    je .Lj_deadlk
.Lj_wait_state:
    movl TCB_STATE(%rbx), %eax
    testl %eax, %eax
    jnz .Lj_wait_exit
    leaq TCB_STATE(%rbx), %rdi
    xorl %edx, %edx
    movl $FUTEX_WAIT, %esi
    xorl %r10d, %r10d
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_FUTEX, %eax
    syscall
    jmp .Lj_wait_state
.Lj_wait_exit:
    movl TCB_TID(%rbx), %eax
    testl %eax, %eax
    jz .Lj_exited
    leaq TCB_TID(%rbx), %rdi
    movl %eax, %edx
    movl $FUTEX_WAIT, %esi
    xorl %r10d, %r10d
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    movl $SYS_FUTEX, %eax
    syscall
    jmp .Lj_wait_exit
.Lj_exited:
    movl TCB_EXIT_CANCEL(%rbx), %eax
    movl %eax, (%rsp)
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_lock
    cmpq %rbx, (%r13,%r12,8)
    jne .Lj_raced
    movq $0, (%r13,%r12,8)
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
    movq TCB_STACK_BASE(%rbx), %rdi
    movl $THREAD_STACK_BYTES, %esi
    call .Lmunmap
    movq %rbx, %rdi
    movl $TCB_PAGE_BYTES, %esi
    call .Lmunmap
    testl %r14d, %r14d
    jz .Lj_ok
    cmpl $0, (%rsp)
    jne .Lj_cancelled
.Lj_ok:
    xorl %eax, %eax
    jmp .Lj_done
.Lj_cancelled:
    movq $-ERR_ECANCELED, %rax
    jmp .Lj_done
.Lj_raced:
    leaq lang_rt_handle_lock(%rip), %rdi
    call .Lspin_unlock
.Lj_invalid:
    movq $-ERR_EINVAL, %rax
    jmp .Lj_done
.Lj_deadlk:
    movq $-ERR_EDEADLK, %rax
.Lj_done:
    addq $8, %rsp
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    ret

/* int64_t lang_rt_thread_join(int64_t handle) */
.globl lang_rt_thread_join
.type lang_rt_thread_join, @function
lang_rt_thread_join:
    leaq lang_rt_thread_handles(%rip), %rsi
    xorl %edx, %edx
    jmp .Ljoin_common
.size lang_rt_thread_join, .-lang_rt_thread_join

/* int64_t lang_rt_task_join(int64_t handle) */
.globl lang_rt_task_join
.type lang_rt_task_join, @function
lang_rt_task_join:
    leaq lang_rt_task_handles(%rip), %rsi
    movl $1, %edx
    jmp .Ljoin_common
.size lang_rt_task_join, .-lang_rt_task_join

/* int64_t lang_rt_thread_yield(void) */
.globl lang_rt_thread_yield
.type lang_rt_thread_yield, @function
lang_rt_thread_yield:
    movl $SYS_SCHED_YIELD, %eax
    syscall
    ret
.size lang_rt_thread_yield, .-lang_rt_thread_yield

/* int64_t lang_rt_task_yield(void) */
.globl lang_rt_task_yield
.type lang_rt_task_yield, @function
lang_rt_task_yield:
    movl $SYS_SCHED_YIELD, %eax
    syscall
    ret
.size lang_rt_task_yield, .-lang_rt_task_yield

/* int64_t lang_rt_task_cancel(int64_t handle) */
.globl lang_rt_task_cancel
.type lang_rt_task_cancel, @function
lang_rt_task_cancel:
    subq $8, %rsp
    leaq lang_rt_task_handles(%rip), %rsi
    call .Lhandle_get
    testq %rax, %rax
    jz .Ltk_invalid
    movq %rax, %rdx
    movl $1, %eax
    xchgl %eax, TCB_CANCEL(%rdx)
    xorl %eax, %eax
    addq $8, %rsp
    ret
.Ltk_invalid:
    movq $-ERR_EINVAL, %rax
    addq $8, %rsp
    ret
.size lang_rt_task_cancel, .-lang_rt_task_cancel

/* int64_t lang_rt_task_cancelled(void) — current task cancellation poll */
.globl lang_rt_task_cancelled
.type lang_rt_task_cancelled, @function
lang_rt_task_cancelled:
    subq $8, %rsp
    call .Lensure_tls
    movq %fs:0, %rax
    movl TCB_CANCEL(%rax), %eax
    addq $8, %rsp
    ret
.size lang_rt_task_cancelled, .-lang_rt_task_cancelled

/* Non-executable stack note for GNU ld. */
.section .note.GNU-stack,"",@progbits
