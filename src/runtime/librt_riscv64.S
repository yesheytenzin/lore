# librt_riscv64.S — Lang freestanding shared runtime ABI v6 for RISC-V 64 Linux.
#
# Freestanding LP64 RISC-V (rv64ima) implementation: raw Linux syscalls via
# ecall (a7 = syscall number), no libc/CRT, no undefined symbols.  Exports
# exactly the 220 lang_rt_* symbols declared in src/runtime/librt.h.
#
# Assemble: clang --target=riscv64-linux-gnu -c src/runtime/librt_riscv64.S \
#               -o librt_riscv64.o

.equ LANG_RT_ABI_VERSION, 6
	.attribute	4, 16
	.attribute	5, "rv64i2p1_m2p0_a2p1_zmmul1p0_zaamo1p0_zalrsc1p0"
	.file	"librt_riscv64.S"
	.text
	.globl	lang_rt_memcpy                  # -- Begin function lang_rt_memcpy
	.p2align	2
	.type	lang_rt_memcpy,@function
lang_rt_memcpy:                         # @lang_rt_memcpy
# %bb.0:
	beqz	a2, .LBB0_4
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	add	a2, a0, a2
	mv	a3, a0
.LBB0_2:                                # =>This Inner Loop Header: Depth=1
	lbu	a4, 0(a1)
	sb	a4, 0(a3)
	addi	a3, a3, 1
	addi	a1, a1, 1
	bne	a3, a2, .LBB0_2
# %bb.3:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB0_4:
	ret
.Lfunc_end0:
	.size	lang_rt_memcpy, .Lfunc_end0-lang_rt_memcpy
                                        # -- End function
	.globl	lang_rt_memset                  # -- Begin function lang_rt_memset
	.p2align	2
	.type	lang_rt_memset,@function
lang_rt_memset:                         # @lang_rt_memset
# %bb.0:
	beqz	a2, .LBB1_4
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	add	a2, a0, a2
	mv	a3, a0
.LBB1_2:                                # =>This Inner Loop Header: Depth=1
	sb	a1, 0(a3)
	addi	a3, a3, 1
	bne	a3, a2, .LBB1_2
# %bb.3:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB1_4:
	ret
.Lfunc_end1:
	.size	lang_rt_memset, .Lfunc_end1-lang_rt_memset
                                        # -- End function
	.globl	lang_rt_abi_version             # -- Begin function lang_rt_abi_version
	.p2align	2
	.type	lang_rt_abi_version,@function
lang_rt_abi_version:                    # @lang_rt_abi_version
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a0, 6
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end2:
	.size	lang_rt_abi_version, .Lfunc_end2-lang_rt_abi_version
                                        # -- End function
	.globl	lang_rt_exit                    # -- Begin function lang_rt_exit
	.p2align	2
	.type	lang_rt_exit,@function
lang_rt_exit:                           # @lang_rt_exit
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a7, 94
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB3_1:                                # =>This Inner Loop Header: Depth=1
	j	.LBB3_1
.Lfunc_end3:
	.size	lang_rt_exit, .Lfunc_end3-lang_rt_exit
                                        # -- End function
	.globl	lang_rt_os_exit                 # -- Begin function lang_rt_os_exit
	.p2align	2
	.type	lang_rt_os_exit,@function
lang_rt_os_exit:                        # @lang_rt_os_exit
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_exit
.Lfunc_end4:
	.size	lang_rt_os_exit, .Lfunc_end4-lang_rt_os_exit
                                        # -- End function
	.globl	lang_rt_write                   # -- Begin function lang_rt_write
	.p2align	2
	.type	lang_rt_write,@function
lang_rt_write:                          # @lang_rt_write
# %bb.0:
	beqz	a2, .LBB5_7
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	t0, a0
	li	a6, 0
	li	t1, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB5_4
.LBB5_2:                                #   in Loop: Header=BB5_4 Depth=1
	bne	a0, t1, .LBB5_8
# %bb.3:                                #   in Loop: Header=BB5_4 Depth=1
	beqz	a2, .LBB5_11
.LBB5_4:                                # =>This Inner Loop Header: Depth=1
	mv	a0, t0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB5_2
# %bb.5:                                #   in Loop: Header=BB5_4 Depth=1
	beqz	a0, .LBB5_11
# %bb.6:                                #   in Loop: Header=BB5_4 Depth=1
	add	a6, a0, a6
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB5_4
	j	.LBB5_11
.LBB5_7:
	li	a0, 0
	ret
.LBB5_8:
	beqz	a6, .LBB5_10
# %bb.9:
	mv	a0, a6
.LBB5_10:
	mv	a6, a0
.LBB5_11:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	mv	a0, a6
	ret
.Lfunc_end5:
	.size	lang_rt_write, .Lfunc_end5-lang_rt_write
                                        # -- End function
	.globl	lang_rt_print_str               # -- Begin function lang_rt_print_str
	.p2align	2
	.type	lang_rt_print_str,@function
lang_rt_print_str:                      # @lang_rt_print_str
# %bb.0:
	mv	a2, a1
	beqz	a1, .LBB6_8
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a1, a0
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB6_4
.LBB6_2:                                #   in Loop: Header=BB6_4 Depth=1
	bne	a0, a6, .LBB6_7
# %bb.3:                                #   in Loop: Header=BB6_4 Depth=1
	beqz	a2, .LBB6_7
.LBB6_4:                                # =>This Inner Loop Header: Depth=1
	li	a0, 1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB6_2
# %bb.5:                                #   in Loop: Header=BB6_4 Depth=1
	beqz	a0, .LBB6_7
# %bb.6:                                #   in Loop: Header=BB6_4 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB6_4
.LBB6_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB6_8:
	ret
.Lfunc_end6:
	.size	lang_rt_print_str, .Lfunc_end6-lang_rt_print_str
                                        # -- End function
	.globl	lang_rt_eprint_str              # -- Begin function lang_rt_eprint_str
	.p2align	2
	.type	lang_rt_eprint_str,@function
lang_rt_eprint_str:                     # @lang_rt_eprint_str
# %bb.0:
	mv	a2, a1
	beqz	a1, .LBB7_8
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a1, a0
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB7_4
.LBB7_2:                                #   in Loop: Header=BB7_4 Depth=1
	bne	a0, a6, .LBB7_7
# %bb.3:                                #   in Loop: Header=BB7_4 Depth=1
	beqz	a2, .LBB7_7
.LBB7_4:                                # =>This Inner Loop Header: Depth=1
	li	a0, 2
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB7_2
# %bb.5:                                #   in Loop: Header=BB7_4 Depth=1
	beqz	a0, .LBB7_7
# %bb.6:                                #   in Loop: Header=BB7_4 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB7_4
.LBB7_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB7_8:
	ret
.Lfunc_end7:
	.size	lang_rt_eprint_str, .Lfunc_end7-lang_rt_eprint_str
                                        # -- End function
	.globl	lang_rt_print_nl                # -- Begin function lang_rt_print_nl
	.p2align	2
	.type	lang_rt_print_nl,@function
lang_rt_print_nl:                       # @lang_rt_print_nl
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	li	a0, 10
	li	a2, 1
	sb	a0, 15(sp)
	addi	a1, sp, 15
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB8_3
.LBB8_1:                                #   in Loop: Header=BB8_3 Depth=1
	bne	a0, a6, .LBB8_6
# %bb.2:                                #   in Loop: Header=BB8_3 Depth=1
	beqz	a2, .LBB8_6
.LBB8_3:                                # =>This Inner Loop Header: Depth=1
	li	a0, 1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB8_1
# %bb.4:                                #   in Loop: Header=BB8_3 Depth=1
	beqz	a0, .LBB8_6
# %bb.5:                                #   in Loop: Header=BB8_3 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB8_3
.LBB8_6:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end8:
	.size	lang_rt_print_nl, .Lfunc_end8-lang_rt_print_nl
                                        # -- End function
	.globl	lang_rt_eprint_nl               # -- Begin function lang_rt_eprint_nl
	.p2align	2
	.type	lang_rt_eprint_nl,@function
lang_rt_eprint_nl:                      # @lang_rt_eprint_nl
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	li	a0, 10
	li	a2, 1
	sb	a0, 15(sp)
	addi	a1, sp, 15
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB9_3
.LBB9_1:                                #   in Loop: Header=BB9_3 Depth=1
	bne	a0, a6, .LBB9_6
# %bb.2:                                #   in Loop: Header=BB9_3 Depth=1
	beqz	a2, .LBB9_6
.LBB9_3:                                # =>This Inner Loop Header: Depth=1
	li	a0, 2
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB9_1
# %bb.4:                                #   in Loop: Header=BB9_3 Depth=1
	beqz	a0, .LBB9_6
# %bb.5:                                #   in Loop: Header=BB9_3 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB9_3
.LBB9_6:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end9:
	.size	lang_rt_eprint_nl, .Lfunc_end9-lang_rt_eprint_nl
                                        # -- End function
	.globl	lang_rt_print_u64               # -- Begin function lang_rt_print_u64
	.p2align	2
	.type	lang_rt_print_u64,@function
lang_rt_print_u64:                      # @lang_rt_print_u64
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 48
	li	a1, 0
	li	a2, 0
	lui	a3, 838861
	addi	a4, a3, -819
	slli	a5, a4, 32
	addi	a3, sp, 31
	add	a4, a4, a5
	li	a5, 246
	li	a6, 1
	slli	a6, a6, 32
	li	a7, 9
.LBB10_1:                               # =>This Inner Loop Header: Depth=1
	mv	t0, a0
	mulhu	a0, a0, a4
	srli	a0, a0, 3
	mul	t1, a0, a5
	add	t1, t1, t0
	addi	t1, t1, 48
	add	a2, a2, a6
	sb	t1, 0(a3)
	addi	a1, a1, 1
	addi	a3, a3, -1
	bltu	a7, t0, .LBB10_1
# %bb.2:
	beqz	a1, .LBB10_9
# %bb.3:
	addi	a0, sp, 8
	sub	a0, a0, a1
	addi	a1, a0, 24
	srai	a2, a2, 32
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB10_6
.LBB10_4:                               #   in Loop: Header=BB10_6 Depth=1
	bne	a0, a6, .LBB10_9
# %bb.5:                                #   in Loop: Header=BB10_6 Depth=1
	beqz	a2, .LBB10_9
.LBB10_6:                               # =>This Inner Loop Header: Depth=1
	li	a0, 1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB10_4
# %bb.7:                                #   in Loop: Header=BB10_6 Depth=1
	beqz	a0, .LBB10_9
# %bb.8:                                #   in Loop: Header=BB10_6 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB10_6
.LBB10_9:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end10:
	.size	lang_rt_print_u64, .Lfunc_end10-lang_rt_print_u64
                                        # -- End function
	.globl	lang_rt_print_i64               # -- Begin function lang_rt_print_i64
	.p2align	2
	.type	lang_rt_print_i64,@function
lang_rt_print_i64:                      # @lang_rt_print_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_write_i64_fd
.Lfunc_end11:
	.size	lang_rt_print_i64, .Lfunc_end11-lang_rt_print_i64
                                        # -- End function
	.p2align	2                               # -- Begin function rt_write_i64_fd
	.type	rt_write_i64_fd,@function
rt_write_i64_fd:                        # @rt_write_i64_fd
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 48
	mv	a6, a0
	li	a2, 1
	slli	t0, a2, 32
	bltz	a0, .LBB12_10
# %bb.1:
	li	a0, 0
	li	a2, 0
	lui	a1, 838861
	addi	a3, a1, -819
	slli	a4, a3, 32
	addi	a1, sp, 31
	add	a3, a3, a4
	li	a4, 246
	li	a5, 9
.LBB12_2:                               # =>This Inner Loop Header: Depth=1
	mv	a7, a6
	mulhu	a6, a6, a3
	srli	a6, a6, 3
	mul	t1, a6, a4
	add	t1, t1, a7
	addi	t1, t1, 48
	add	a2, a2, t0
	sb	t1, 0(a1)
	addi	a0, a0, 1
	addi	a1, a1, -1
	bltu	a5, a7, .LBB12_2
# %bb.3:
	beqz	a0, .LBB12_25
# %bb.4:
	addi	a1, sp, 8
	sub	a1, a1, a0
	addi	a1, a1, 24
	srai	a2, a2, 32
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB12_7
.LBB12_5:                               #   in Loop: Header=BB12_7 Depth=1
	bne	a0, a6, .LBB12_25
# %bb.6:                                #   in Loop: Header=BB12_7 Depth=1
	beqz	a2, .LBB12_25
.LBB12_7:                               # =>This Inner Loop Header: Depth=1
	li	a0, 1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB12_5
# %bb.8:                                #   in Loop: Header=BB12_7 Depth=1
	beqz	a0, .LBB12_25
# %bb.9:                                #   in Loop: Header=BB12_7 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB12_7
	j	.LBB12_25
.LBB12_10:
	li	a0, 45
	sb	a0, 7(sp)
	addi	a1, sp, 7
	li	t1, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB12_13
.LBB12_11:                              #   in Loop: Header=BB12_13 Depth=1
	bne	a0, t1, .LBB12_16
# %bb.12:                               #   in Loop: Header=BB12_13 Depth=1
	beqz	a2, .LBB12_16
.LBB12_13:                              # =>This Inner Loop Header: Depth=1
	li	a0, 1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB12_11
# %bb.14:                               #   in Loop: Header=BB12_13 Depth=1
	beqz	a0, .LBB12_16
# %bb.15:                               #   in Loop: Header=BB12_13 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB12_13
.LBB12_16:
	li	a0, 0
	li	a2, 0
	lui	a1, 838861
	addi	a3, a1, -819
	neg	a6, a6
	slli	a4, a3, 32
	addi	a1, sp, 31
	add	a3, a3, a4
	li	a4, 246
	li	a5, 9
.LBB12_17:                              # =>This Inner Loop Header: Depth=1
	mv	a7, a6
	mulhu	a6, a6, a3
	srli	a6, a6, 3
	mul	t1, a6, a4
	add	t1, t1, a7
	addi	t1, t1, 48
	add	a2, a2, t0
	sb	t1, 0(a1)
	addi	a0, a0, 1
	addi	a1, a1, -1
	bltu	a5, a7, .LBB12_17
# %bb.18:
	beqz	a0, .LBB12_25
# %bb.19:
	addi	a1, sp, 8
	sub	a1, a1, a0
	addi	a1, a1, 24
	srai	a2, a2, 32
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB12_22
.LBB12_20:                              #   in Loop: Header=BB12_22 Depth=1
	bne	a0, a6, .LBB12_25
# %bb.21:                               #   in Loop: Header=BB12_22 Depth=1
	beqz	a2, .LBB12_25
.LBB12_22:                              # =>This Inner Loop Header: Depth=1
	li	a0, 1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB12_20
# %bb.23:                               #   in Loop: Header=BB12_22 Depth=1
	beqz	a0, .LBB12_25
# %bb.24:                               #   in Loop: Header=BB12_22 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB12_22
.LBB12_25:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end12:
	.size	rt_write_i64_fd, .Lfunc_end12-rt_write_i64_fd
                                        # -- End function
	.globl	lang_rt_print_u32               # -- Begin function lang_rt_print_u32
	.p2align	2
	.type	lang_rt_print_u32,@function
lang_rt_print_u32:                      # @lang_rt_print_u32
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 48
	li	a1, 0
	li	a2, 0
	lui	a3, 838861
	slli	a0, a0, 32
	addi	a3, a3, -819
	srli	a5, a0, 32
	slli	a4, a3, 32
	addi	a0, sp, 31
	add	a3, a3, a4
	li	a4, 246
	li	a6, 1
	slli	a6, a6, 32
	li	a7, 9
.LBB13_1:                               # =>This Inner Loop Header: Depth=1
	mv	t0, a5
	mulhu	a5, a5, a3
	srli	a5, a5, 3
	mul	t1, a5, a4
	add	t1, t1, t0
	addi	t1, t1, 48
	add	a2, a2, a6
	sb	t1, 0(a0)
	addi	a1, a1, 1
	addi	a0, a0, -1
	bltu	a7, t0, .LBB13_1
# %bb.2:
	beqz	a1, .LBB13_9
# %bb.3:
	addi	a0, sp, 8
	sub	a0, a0, a1
	addi	a1, a0, 24
	srai	a2, a2, 32
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB13_6
.LBB13_4:                               #   in Loop: Header=BB13_6 Depth=1
	bne	a0, a6, .LBB13_9
# %bb.5:                                #   in Loop: Header=BB13_6 Depth=1
	beqz	a2, .LBB13_9
.LBB13_6:                               # =>This Inner Loop Header: Depth=1
	li	a0, 1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB13_4
# %bb.7:                                #   in Loop: Header=BB13_6 Depth=1
	beqz	a0, .LBB13_9
# %bb.8:                                #   in Loop: Header=BB13_6 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB13_6
.LBB13_9:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end13:
	.size	lang_rt_print_u32, .Lfunc_end13-lang_rt_print_u32
                                        # -- End function
	.globl	lang_rt_print_i32               # -- Begin function lang_rt_print_i32
	.p2align	2
	.type	lang_rt_print_i32,@function
lang_rt_print_i32:                      # @lang_rt_print_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_write_i64_fd
.Lfunc_end14:
	.size	lang_rt_print_i32, .Lfunc_end14-lang_rt_print_i32
                                        # -- End function
	.globl	lang_rt_print_bool              # -- Begin function lang_rt_print_bool
	.p2align	2
	.type	lang_rt_print_bool,@function
lang_rt_print_bool:                     # @lang_rt_print_bool
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	beqz	a0, .LBB15_7
# %bb.1:
	li	a2, 4
	lui	a1, %hi(.L.str)
	addi	a1, a1, %lo(.L.str)
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB15_4
.LBB15_2:                               #   in Loop: Header=BB15_4 Depth=1
	bne	a0, a6, .LBB15_13
# %bb.3:                                #   in Loop: Header=BB15_4 Depth=1
	beqz	a2, .LBB15_13
.LBB15_4:                               # =>This Inner Loop Header: Depth=1
	li	a0, 1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB15_2
# %bb.5:                                #   in Loop: Header=BB15_4 Depth=1
	beqz	a0, .LBB15_13
# %bb.6:                                #   in Loop: Header=BB15_4 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB15_4
	j	.LBB15_13
.LBB15_7:
	li	a2, 5
	lui	a1, %hi(.L.str.1)
	addi	a1, a1, %lo(.L.str.1)
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB15_10
.LBB15_8:                               #   in Loop: Header=BB15_10 Depth=1
	bne	a0, a6, .LBB15_13
# %bb.9:                                #   in Loop: Header=BB15_10 Depth=1
	beqz	a2, .LBB15_13
.LBB15_10:                              # =>This Inner Loop Header: Depth=1
	li	a0, 1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB15_8
# %bb.11:                               #   in Loop: Header=BB15_10 Depth=1
	beqz	a0, .LBB15_13
# %bb.12:                               #   in Loop: Header=BB15_10 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB15_10
.LBB15_13:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end15:
	.size	lang_rt_print_bool, .Lfunc_end15-lang_rt_print_bool
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_trap
.LCPI16_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_trap
	.p2align	2
	.type	lang_rt_trap,@function
lang_rt_trap:                           # @lang_rt_trap
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a6, a1
	mv	t0, a0
	li	a2, 21
	lui	a1, %hi(.L.str.2)
	addi	a1, a1, %lo(.L.str.2)
	li	t1, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB16_3
.LBB16_1:                               #   in Loop: Header=BB16_3 Depth=1
	bne	a0, t1, .LBB16_6
# %bb.2:                                #   in Loop: Header=BB16_3 Depth=1
	beqz	a2, .LBB16_6
.LBB16_3:                               # =>This Inner Loop Header: Depth=1
	li	a0, 2
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB16_1
# %bb.4:                                #   in Loop: Header=BB16_3 Depth=1
	beqz	a0, .LBB16_6
# %bb.5:                                #   in Loop: Header=BB16_3 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB16_3
.LBB16_6:
	beqz	t0, .LBB16_16
# %bb.7:
	li	a0, 1
	mv	a1, t0
.LBB16_8:                               # =>This Inner Loop Header: Depth=1
	lbu	a2, 0(a1)
	addi	a0, a0, -1
	addi	a1, a1, 1
	bnez	a2, .LBB16_8
# %bb.9:
	beqz	a0, .LBB16_16
# %bb.10:
	neg	a2, a0
	li	t1, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB16_13
.LBB16_11:                              #   in Loop: Header=BB16_13 Depth=1
	bne	a0, t1, .LBB16_16
# %bb.12:                               #   in Loop: Header=BB16_13 Depth=1
	beqz	a2, .LBB16_16
.LBB16_13:                              # =>This Inner Loop Header: Depth=1
	li	a0, 2
	mv	a1, t0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB16_11
# %bb.14:                               #   in Loop: Header=BB16_13 Depth=1
	beqz	a0, .LBB16_16
# %bb.15:                               #   in Loop: Header=BB16_13 Depth=1
	add	t0, t0, a0
	sub	a2, a2, a0
	bnez	a2, .LBB16_13
.LBB16_16:
	li	a2, 3
	lui	a1, %hi(.L.str.3)
	addi	a1, a1, %lo(.L.str.3)
	li	t0, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB16_19
.LBB16_17:                              #   in Loop: Header=BB16_19 Depth=1
	bne	a0, t0, .LBB16_22
# %bb.18:                               #   in Loop: Header=BB16_19 Depth=1
	beqz	a2, .LBB16_22
.LBB16_19:                              # =>This Inner Loop Header: Depth=1
	li	a0, 2
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB16_17
# %bb.20:                               #   in Loop: Header=BB16_19 Depth=1
	beqz	a0, .LBB16_22
# %bb.21:                               #   in Loop: Header=BB16_19 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB16_19
.LBB16_22:
	beqz	a6, .LBB16_32
# %bb.23:
	li	a0, 1
	mv	a1, a6
.LBB16_24:                              # =>This Inner Loop Header: Depth=1
	lbu	a2, 0(a1)
	addi	a0, a0, -1
	addi	a1, a1, 1
	bnez	a2, .LBB16_24
# %bb.25:
	beqz	a0, .LBB16_32
# %bb.26:
	neg	a2, a0
	li	t0, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB16_29
.LBB16_27:                              #   in Loop: Header=BB16_29 Depth=1
	bne	a0, t0, .LBB16_32
# %bb.28:                               #   in Loop: Header=BB16_29 Depth=1
	beqz	a2, .LBB16_32
.LBB16_29:                              # =>This Inner Loop Header: Depth=1
	li	a0, 2
	mv	a1, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB16_27
# %bb.30:                               #   in Loop: Header=BB16_29 Depth=1
	beqz	a0, .LBB16_32
# %bb.31:                               #   in Loop: Header=BB16_29 Depth=1
	add	a6, a6, a0
	sub	a2, a2, a0
	bnez	a2, .LBB16_29
.LBB16_32:
	li	a2, 1
	lui	a1, %hi(.L.str.4)
	addi	a1, a1, %lo(.L.str.4)
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB16_35
.LBB16_33:                              #   in Loop: Header=BB16_35 Depth=1
	bne	a0, a6, .LBB16_38
# %bb.34:                               #   in Loop: Header=BB16_35 Depth=1
	beqz	a2, .LBB16_38
.LBB16_35:                              # =>This Inner Loop Header: Depth=1
	li	a0, 2
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB16_33
# %bb.36:                               #   in Loop: Header=BB16_35 Depth=1
	beqz	a0, .LBB16_38
# %bb.37:                               #   in Loop: Header=BB16_35 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB16_35
.LBB16_38:
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB16_41
# %bb.39:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB16_41
# %bb.40:
	lui	a0, %hi(.LCPI16_0)
	ld	a1, %lo(.LCPI16_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a2, 1
	sd	a2, 0(a0)
	sd	a1, 8(a0)
.LBB16_41:
	ld	a0, 80(a0)
	beqz	a0, .LBB16_43
# %bb.42:
	li	a0, 2
	call	lang_rt_backtrace_print
.LBB16_43:
	li	a0, 101
	call	lang_rt_exit
.Lfunc_end16:
	.size	lang_rt_trap, .Lfunc_end16-lang_rt_trap
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_backtrace_print
.LCPI17_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_backtrace_print
	.p2align	2
	.type	lang_rt_backtrace_print,@function
lang_rt_backtrace_print:                # @lang_rt_backtrace_print
# %bb.0:
	#APP
	mv	t0, tp
	#NO_APP
	mv	a6, a0
	bnez	t0, .LBB17_3
# %bb.1:
	lui	t0, %hi(rt_main_tcb)
	addi	t0, t0, %lo(rt_main_tcb)
	ld	a0, 8(t0)
	bnez	a0, .LBB17_3
# %bb.2:
	lui	a0, %hi(.LCPI17_0)
	ld	a0, %lo(.LCPI17_0)(a0)
	li	a1, 1
	sd	a1, 0(t0)
	sd	a0, 8(t0)
.LBB17_3:
	addi	sp, sp, -128
	sd	ra, 120(sp)                     # 8-byte Folded Spill
	sd	s0, 112(sp)                     # 8-byte Folded Spill
	sd	s1, 104(sp)                     # 8-byte Folded Spill
	sd	s2, 96(sp)                      # 8-byte Folded Spill
	sd	s3, 88(sp)                      # 8-byte Folded Spill
	sd	s4, 80(sp)                      # 8-byte Folded Spill
	sd	s5, 72(sp)                      # 8-byte Folded Spill
	sd	s6, 64(sp)                      # 8-byte Folded Spill
	sd	s7, 56(sp)                      # 8-byte Folded Spill
	sd	s8, 48(sp)                      # 8-byte Folded Spill
	sd	s9, 40(sp)                      # 8-byte Folded Spill
	sd	s10, 32(sp)                     # 8-byte Folded Spill
	sd	s11, 24(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 128
	ld	t1, 80(t0)
	beqz	t1, .LBB17_93
# %bb.4:
	li	t4, 1
	addi	t2, sp, 24
	addi	t3, sp, 23
	slli	t4, t4, 32
	addi	t5, sp, 23
	lui	t6, %hi(.L.str.9)
	addi	t6, t6, %lo(.L.str.9)
	li	s1, -4
	lui	s2, %hi(.L.str.11)
	addi	s2, s2, %lo(.L.str.11)
	lui	s3, %hi(.L.str.12)
	addi	s3, s3, %lo(.L.str.12)
	lui	a0, 838861
	lui	s4, %hi(.L.str.13)
	addi	s4, s4, %lo(.L.str.13)
	addi	s5, a0, -819
	li	s6, 246
	li	s7, 9
	lui	s8, %hi(.L.str.14)
	addi	s8, s8, %lo(.L.str.14)
	lui	s9, %hi(.L.str.10)
	addi	s9, s9, %lo(.L.str.10)
	j	.LBB17_6
.LBB17_5:                               #   in Loop: Header=BB17_6 Depth=1
	addi	t1, t1, -1
	beqz	t1, .LBB17_167
.LBB17_6:                               # =>This Loop Header: Depth=1
                                        #     Child Loop BB17_9 Depth 2
                                        #     Child Loop BB17_15 Depth 2
                                        #     Child Loop BB17_20 Depth 2
                                        #     Child Loop BB17_26 Depth 2
                                        #     Child Loop BB17_32 Depth 2
                                        #     Child Loop BB17_37 Depth 2
                                        #     Child Loop BB17_43 Depth 2
                                        #     Child Loop BB17_49 Depth 2
                                        #     Child Loop BB17_54 Depth 2
                                        #     Child Loop BB17_60 Depth 2
                                        #     Child Loop BB17_64 Depth 2
                                        #     Child Loop BB17_69 Depth 2
                                        #     Child Loop BB17_75 Depth 2
                                        #     Child Loop BB17_79 Depth 2
                                        #     Child Loop BB17_84 Depth 2
                                        #     Child Loop BB17_90 Depth 2
	slli	a0, t1, 3
	add	a0, t0, a0
	ld	s10, 80(a0)
	li	a2, 5
	mv	a1, t6
	j	.LBB17_9
.LBB17_7:                               #   in Loop: Header=BB17_9 Depth=2
	bne	a0, s1, .LBB17_12
# %bb.8:                                #   in Loop: Header=BB17_9 Depth=2
	beqz	a2, .LBB17_12
.LBB17_9:                               #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_7
# %bb.10:                               #   in Loop: Header=BB17_9 Depth=2
	beqz	a0, .LBB17_12
# %bb.11:                               #   in Loop: Header=BB17_9 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_9
.LBB17_12:                              #   in Loop: Header=BB17_6 Depth=1
	ld	a1, 16(s10)
	beqz	a1, .LBB17_29
# %bb.13:                               #   in Loop: Header=BB17_6 Depth=1
	lbu	a0, 0(a1)
	beqz	a0, .LBB17_29
# %bb.14:                               #   in Loop: Header=BB17_6 Depth=1
	li	a0, 1
	mv	a2, a1
.LBB17_15:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lbu	a3, 0(a2)
	addi	a0, a0, -1
	addi	a2, a2, 1
	bnez	a3, .LBB17_15
# %bb.16:                               #   in Loop: Header=BB17_6 Depth=1
	beqz	a0, .LBB17_23
# %bb.17:                               #   in Loop: Header=BB17_6 Depth=1
	neg	a2, a0
	j	.LBB17_20
.LBB17_18:                              #   in Loop: Header=BB17_20 Depth=2
	bne	a0, s1, .LBB17_23
# %bb.19:                               #   in Loop: Header=BB17_20 Depth=2
	beqz	a2, .LBB17_23
.LBB17_20:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_18
# %bb.21:                               #   in Loop: Header=BB17_20 Depth=2
	beqz	a0, .LBB17_23
# %bb.22:                               #   in Loop: Header=BB17_20 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_20
.LBB17_23:                              #   in Loop: Header=BB17_6 Depth=1
	li	a2, 2
	mv	a1, s9
	j	.LBB17_26
.LBB17_24:                              #   in Loop: Header=BB17_26 Depth=2
	bne	a0, s1, .LBB17_29
# %bb.25:                               #   in Loop: Header=BB17_26 Depth=2
	beqz	a2, .LBB17_29
.LBB17_26:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_24
# %bb.27:                               #   in Loop: Header=BB17_26 Depth=2
	beqz	a0, .LBB17_29
# %bb.28:                               #   in Loop: Header=BB17_26 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_26
.LBB17_29:                              #   in Loop: Header=BB17_6 Depth=1
	ld	a0, 0(s10)
	mv	a1, s2
	beqz	a0, .LBB17_31
# %bb.30:                               #   in Loop: Header=BB17_6 Depth=1
	mv	a1, a0
.LBB17_31:                              #   in Loop: Header=BB17_6 Depth=1
	li	a0, 1
	mv	a2, a1
.LBB17_32:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lbu	a3, 0(a2)
	addi	a0, a0, -1
	addi	a2, a2, 1
	bnez	a3, .LBB17_32
# %bb.33:                               #   in Loop: Header=BB17_6 Depth=1
	beqz	a0, .LBB17_40
# %bb.34:                               #   in Loop: Header=BB17_6 Depth=1
	neg	a2, a0
	j	.LBB17_37
.LBB17_35:                              #   in Loop: Header=BB17_37 Depth=2
	bne	a0, s1, .LBB17_40
# %bb.36:                               #   in Loop: Header=BB17_37 Depth=2
	beqz	a2, .LBB17_40
.LBB17_37:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_35
# %bb.38:                               #   in Loop: Header=BB17_37 Depth=2
	beqz	a0, .LBB17_40
# %bb.39:                               #   in Loop: Header=BB17_37 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_37
.LBB17_40:                              #   in Loop: Header=BB17_6 Depth=1
	li	a2, 2
	mv	a1, s3
	j	.LBB17_43
.LBB17_41:                              #   in Loop: Header=BB17_43 Depth=2
	bne	a0, s1, .LBB17_46
# %bb.42:                               #   in Loop: Header=BB17_43 Depth=2
	beqz	a2, .LBB17_46
.LBB17_43:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_41
# %bb.44:                               #   in Loop: Header=BB17_43 Depth=2
	beqz	a0, .LBB17_46
# %bb.45:                               #   in Loop: Header=BB17_43 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_43
.LBB17_46:                              #   in Loop: Header=BB17_6 Depth=1
	ld	a0, 8(s10)
	mv	a1, s2
	beqz	a0, .LBB17_48
# %bb.47:                               #   in Loop: Header=BB17_6 Depth=1
	mv	a1, a0
.LBB17_48:                              #   in Loop: Header=BB17_6 Depth=1
	li	a0, 1
	mv	a2, a1
.LBB17_49:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lbu	a3, 0(a2)
	addi	a0, a0, -1
	addi	a2, a2, 1
	bnez	a3, .LBB17_49
# %bb.50:                               #   in Loop: Header=BB17_6 Depth=1
	beqz	a0, .LBB17_57
# %bb.51:                               #   in Loop: Header=BB17_6 Depth=1
	neg	a2, a0
	j	.LBB17_54
.LBB17_52:                              #   in Loop: Header=BB17_54 Depth=2
	bne	a0, s1, .LBB17_57
# %bb.53:                               #   in Loop: Header=BB17_54 Depth=2
	beqz	a2, .LBB17_57
.LBB17_54:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_52
# %bb.55:                               #   in Loop: Header=BB17_54 Depth=2
	beqz	a0, .LBB17_57
# %bb.56:                               #   in Loop: Header=BB17_54 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_54
.LBB17_57:                              #   in Loop: Header=BB17_6 Depth=1
	li	a2, 1
	mv	a1, s4
	j	.LBB17_60
.LBB17_58:                              #   in Loop: Header=BB17_60 Depth=2
	bne	a0, s1, .LBB17_63
# %bb.59:                               #   in Loop: Header=BB17_60 Depth=2
	beqz	a2, .LBB17_63
.LBB17_60:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_58
# %bb.61:                               #   in Loop: Header=BB17_60 Depth=2
	beqz	a0, .LBB17_63
# %bb.62:                               #   in Loop: Header=BB17_60 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_60
.LBB17_63:                              #   in Loop: Header=BB17_6 Depth=1
	li	a0, 0
	li	a2, 0
	lwu	a3, 24(s10)
	mv	a1, t3
.LBB17_64:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	slli	s11, s5, 32
	mv	a4, a3
	add	s11, s5, s11
	mulhu	a3, a3, s11
	srli	a3, a3, 3
	mul	a5, a3, s6
	add	a5, a5, a4
	addi	a5, a5, 48
	add	a2, a2, t4
	sb	a5, 0(a1)
	addi	a0, a0, 1
	addi	a1, a1, -1
	bltu	s7, a4, .LBB17_64
# %bb.65:                               #   in Loop: Header=BB17_6 Depth=1
	beqz	a0, .LBB17_72
# %bb.66:                               #   in Loop: Header=BB17_6 Depth=1
	sub	a1, t2, a0
	srai	a2, a2, 32
	j	.LBB17_69
.LBB17_67:                              #   in Loop: Header=BB17_69 Depth=2
	bne	a0, s1, .LBB17_72
# %bb.68:                               #   in Loop: Header=BB17_69 Depth=2
	beqz	a2, .LBB17_72
.LBB17_69:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_67
# %bb.70:                               #   in Loop: Header=BB17_69 Depth=2
	beqz	a0, .LBB17_72
# %bb.71:                               #   in Loop: Header=BB17_69 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_69
.LBB17_72:                              #   in Loop: Header=BB17_6 Depth=1
	li	a2, 1
	mv	a1, s4
	j	.LBB17_75
.LBB17_73:                              #   in Loop: Header=BB17_75 Depth=2
	bne	a0, s1, .LBB17_78
# %bb.74:                               #   in Loop: Header=BB17_75 Depth=2
	beqz	a2, .LBB17_78
.LBB17_75:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_73
# %bb.76:                               #   in Loop: Header=BB17_75 Depth=2
	beqz	a0, .LBB17_78
# %bb.77:                               #   in Loop: Header=BB17_75 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_75
.LBB17_78:                              #   in Loop: Header=BB17_6 Depth=1
	li	a0, 0
	li	a2, 0
	lwu	a3, 28(s10)
	mv	a1, t5
.LBB17_79:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	mv	a4, a3
	mulhu	a3, a3, s11
	srli	a3, a3, 3
	mul	a5, a3, s6
	add	a5, a5, a4
	addi	a5, a5, 48
	add	a2, a2, t4
	sb	a5, 0(a1)
	addi	a0, a0, 1
	addi	a1, a1, -1
	bltu	s7, a4, .LBB17_79
# %bb.80:                               #   in Loop: Header=BB17_6 Depth=1
	beqz	a0, .LBB17_87
# %bb.81:                               #   in Loop: Header=BB17_6 Depth=1
	sub	a1, t2, a0
	srai	a2, a2, 32
	j	.LBB17_84
.LBB17_82:                              #   in Loop: Header=BB17_84 Depth=2
	bne	a0, s1, .LBB17_87
# %bb.83:                               #   in Loop: Header=BB17_84 Depth=2
	beqz	a2, .LBB17_87
.LBB17_84:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_82
# %bb.85:                               #   in Loop: Header=BB17_84 Depth=2
	beqz	a0, .LBB17_87
# %bb.86:                               #   in Loop: Header=BB17_84 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_84
.LBB17_87:                              #   in Loop: Header=BB17_6 Depth=1
	li	a2, 2
	mv	a1, s8
	j	.LBB17_90
.LBB17_88:                              #   in Loop: Header=BB17_90 Depth=2
	bne	a0, s1, .LBB17_5
# %bb.89:                               #   in Loop: Header=BB17_90 Depth=2
	beqz	a2, .LBB17_5
.LBB17_90:                              #   Parent Loop BB17_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_88
# %bb.91:                               #   in Loop: Header=BB17_90 Depth=2
	beqz	a0, .LBB17_5
# %bb.92:                               #   in Loop: Header=BB17_90 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_90
	j	.LBB17_5
.LBB17_93:
	#APP
	mv	t0, s0
	#NO_APP
	andi	a0, t0, 7
	seqz	a1, t0
	snez	a0, a0
	or	a0, a1, a0
	bnez	a0, .LBB17_167
# %bb.94:
	ld	s4, -8(t0)
	ld	t1, -16(t0)
	beqz	s4, .LBB17_167
# %bb.95:
	li	a0, 0
	lui	t2, %hi(.L.str.15)
	addi	t2, t2, %lo(.L.str.15)
	li	t3, -4
	li	t4, 10
	li	t5, 5
	lui	t6, %hi(.L.str.4)
	addi	t6, t6, %lo(.L.str.4)
	lui	s1, 256
	li	s2, 63
.LBB17_96:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB17_99 Depth 2
                                        #     Child Loop BB17_153 Depth 2
                                        #     Child Loop BB17_159 Depth 2
	mv	s3, a0
	li	a2, 7
	mv	a1, t2
	j	.LBB17_99
.LBB17_97:                              #   in Loop: Header=BB17_99 Depth=2
	bne	a0, t3, .LBB17_102
# %bb.98:                               #   in Loop: Header=BB17_99 Depth=2
	beqz	a2, .LBB17_102
.LBB17_99:                              #   Parent Loop BB17_96 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_97
# %bb.100:                              #   in Loop: Header=BB17_99 Depth=2
	beqz	a0, .LBB17_102
# %bb.101:                              #   in Loop: Header=BB17_99 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_99
.LBB17_102:                             #   in Loop: Header=BB17_96 Depth=1
	andi	a0, s4, 15
	bltu	a0, t4, .LBB17_104
# %bb.103:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a0, 87
	j	.LBB17_105
.LBB17_104:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a0, 48
.LBB17_105:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 56
	srli	a1, a1, 60
	sb	a0, 15(sp)
	bltu	a1, t4, .LBB17_107
# %bb.106:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_108
.LBB17_107:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_108:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 52
	srli	a1, a1, 60
	sb	a0, 14(sp)
	bltu	a1, t4, .LBB17_110
# %bb.109:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_111
.LBB17_110:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_111:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 48
	srli	a1, a1, 60
	sb	a0, 13(sp)
	bltu	a1, t4, .LBB17_113
# %bb.112:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_114
.LBB17_113:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_114:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 44
	srli	a1, a1, 60
	sb	a0, 12(sp)
	bltu	a1, t4, .LBB17_116
# %bb.115:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_117
.LBB17_116:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_117:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 40
	srli	a1, a1, 60
	sb	a0, 11(sp)
	bltu	a1, t4, .LBB17_119
# %bb.118:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_120
.LBB17_119:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_120:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 36
	srli	a1, a1, 60
	sb	a0, 10(sp)
	bltu	a1, t4, .LBB17_122
# %bb.121:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_123
.LBB17_122:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_123:                             #   in Loop: Header=BB17_96 Depth=1
	srliw	a1, s4, 28
	sb	a0, 9(sp)
	bltu	a1, t4, .LBB17_125
# %bb.124:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_126
.LBB17_125:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_126:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 28
	srli	a1, a1, 60
	sb	a0, 8(sp)
	bltu	a1, t4, .LBB17_128
# %bb.127:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_129
.LBB17_128:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_129:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 24
	srli	a1, a1, 60
	sb	a0, 7(sp)
	bltu	a1, t4, .LBB17_131
# %bb.130:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_132
.LBB17_131:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_132:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 20
	srli	a1, a1, 60
	sb	a0, 6(sp)
	bltu	a1, t4, .LBB17_134
# %bb.133:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_135
.LBB17_134:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_135:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 16
	srli	a1, a1, 60
	sb	a0, 5(sp)
	bltu	a1, t4, .LBB17_137
# %bb.136:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_138
.LBB17_137:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_138:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 12
	srli	a1, a1, 60
	sb	a0, 4(sp)
	bltu	a1, t4, .LBB17_140
# %bb.139:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_141
.LBB17_140:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_141:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 8
	srli	a1, a1, 60
	sb	a0, 3(sp)
	bltu	a1, t4, .LBB17_143
# %bb.142:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_144
.LBB17_143:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_144:                             #   in Loop: Header=BB17_96 Depth=1
	slli	a1, s4, 4
	srli	a1, a1, 60
	sb	a0, 2(sp)
	bltu	a1, t4, .LBB17_146
# %bb.145:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 87
	j	.LBB17_147
.LBB17_146:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a1, 48
.LBB17_147:                             #   in Loop: Header=BB17_96 Depth=1
	srli	a1, s4, 61
	sb	a0, 1(sp)
	srli	a0, s4, 60
	bltu	a1, t5, .LBB17_149
# %bb.148:                              #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a0, 87
	j	.LBB17_150
.LBB17_149:                             #   in Loop: Header=BB17_96 Depth=1
	addi	a0, a0, 48
.LBB17_150:                             #   in Loop: Header=BB17_96 Depth=1
	sb	a0, 0(sp)
	li	a2, 16
	mv	a1, sp
	j	.LBB17_153
.LBB17_151:                             #   in Loop: Header=BB17_153 Depth=2
	bne	a0, t3, .LBB17_156
# %bb.152:                              #   in Loop: Header=BB17_153 Depth=2
	beqz	a2, .LBB17_156
.LBB17_153:                             #   Parent Loop BB17_96 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_151
# %bb.154:                              #   in Loop: Header=BB17_153 Depth=2
	beqz	a0, .LBB17_156
# %bb.155:                              #   in Loop: Header=BB17_153 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_153
.LBB17_156:                             #   in Loop: Header=BB17_96 Depth=1
	li	a2, 1
	mv	a1, t6
	j	.LBB17_159
.LBB17_157:                             #   in Loop: Header=BB17_159 Depth=2
	bne	a0, t3, .LBB17_162
# %bb.158:                              #   in Loop: Header=BB17_159 Depth=2
	beqz	a2, .LBB17_162
.LBB17_159:                             #   Parent Loop BB17_96 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB17_157
# %bb.160:                              #   in Loop: Header=BB17_159 Depth=2
	beqz	a0, .LBB17_162
# %bb.161:                              #   in Loop: Header=BB17_159 Depth=2
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB17_159
.LBB17_162:                             #   in Loop: Header=BB17_96 Depth=1
	andi	a0, t1, 7
	bnez	a0, .LBB17_167
# %bb.163:                              #   in Loop: Header=BB17_96 Depth=1
	bgeu	t0, t1, .LBB17_167
# %bb.164:                              #   in Loop: Header=BB17_96 Depth=1
	sub	a0, t1, t0
	bltu	s1, a0, .LBB17_167
# %bb.165:                              #   in Loop: Header=BB17_96 Depth=1
	ld	s4, -8(t1)
	ld	a1, -16(t1)
	beqz	s4, .LBB17_167
# %bb.166:                              #   in Loop: Header=BB17_96 Depth=1
	addiw	a0, s3, 1
	mv	t0, t1
	mv	t1, a1
	bltu	s3, s2, .LBB17_96
.LBB17_167:
	ld	ra, 120(sp)                     # 8-byte Folded Reload
	ld	s0, 112(sp)                     # 8-byte Folded Reload
	ld	s1, 104(sp)                     # 8-byte Folded Reload
	ld	s2, 96(sp)                      # 8-byte Folded Reload
	ld	s3, 88(sp)                      # 8-byte Folded Reload
	ld	s4, 80(sp)                      # 8-byte Folded Reload
	ld	s5, 72(sp)                      # 8-byte Folded Reload
	ld	s6, 64(sp)                      # 8-byte Folded Reload
	ld	s7, 56(sp)                      # 8-byte Folded Reload
	ld	s8, 48(sp)                      # 8-byte Folded Reload
	ld	s9, 40(sp)                      # 8-byte Folded Reload
	ld	s10, 32(sp)                     # 8-byte Folded Reload
	ld	s11, 24(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 128
	ret
.Lfunc_end17:
	.size	lang_rt_backtrace_print, .Lfunc_end17-lang_rt_backtrace_print
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_fatal
.LCPI18_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_fatal
	.p2align	2
	.type	lang_rt_fatal,@function
lang_rt_fatal:                          # @lang_rt_fatal
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a6, a0
	li	a2, 21
	lui	a1, %hi(.L.str.5)
	addi	a1, a1, %lo(.L.str.5)
	li	t0, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB18_3
.LBB18_1:                               #   in Loop: Header=BB18_3 Depth=1
	bne	a0, t0, .LBB18_6
# %bb.2:                                #   in Loop: Header=BB18_3 Depth=1
	beqz	a2, .LBB18_6
.LBB18_3:                               # =>This Inner Loop Header: Depth=1
	li	a0, 2
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB18_1
# %bb.4:                                #   in Loop: Header=BB18_3 Depth=1
	beqz	a0, .LBB18_6
# %bb.5:                                #   in Loop: Header=BB18_3 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB18_3
.LBB18_6:
	beqz	a6, .LBB18_16
# %bb.7:
	li	a0, 1
	mv	a1, a6
.LBB18_8:                               # =>This Inner Loop Header: Depth=1
	lbu	a2, 0(a1)
	addi	a0, a0, -1
	addi	a1, a1, 1
	bnez	a2, .LBB18_8
# %bb.9:
	beqz	a0, .LBB18_16
# %bb.10:
	neg	a2, a0
	li	t0, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB18_13
.LBB18_11:                              #   in Loop: Header=BB18_13 Depth=1
	bne	a0, t0, .LBB18_16
# %bb.12:                               #   in Loop: Header=BB18_13 Depth=1
	beqz	a2, .LBB18_16
.LBB18_13:                              # =>This Inner Loop Header: Depth=1
	li	a0, 2
	mv	a1, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB18_11
# %bb.14:                               #   in Loop: Header=BB18_13 Depth=1
	beqz	a0, .LBB18_16
# %bb.15:                               #   in Loop: Header=BB18_13 Depth=1
	add	a6, a6, a0
	sub	a2, a2, a0
	bnez	a2, .LBB18_13
.LBB18_16:
	li	a2, 1
	lui	a1, %hi(.L.str.4)
	addi	a1, a1, %lo(.L.str.4)
	li	a6, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB18_19
.LBB18_17:                              #   in Loop: Header=BB18_19 Depth=1
	bne	a0, a6, .LBB18_22
# %bb.18:                               #   in Loop: Header=BB18_19 Depth=1
	beqz	a2, .LBB18_22
.LBB18_19:                              # =>This Inner Loop Header: Depth=1
	li	a0, 2
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB18_17
# %bb.20:                               #   in Loop: Header=BB18_19 Depth=1
	beqz	a0, .LBB18_22
# %bb.21:                               #   in Loop: Header=BB18_19 Depth=1
	add	a1, a1, a0
	sub	a2, a2, a0
	bnez	a2, .LBB18_19
.LBB18_22:
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB18_25
# %bb.23:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB18_25
# %bb.24:
	lui	a0, %hi(.LCPI18_0)
	ld	a1, %lo(.LCPI18_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a2, 1
	sd	a2, 0(a0)
	sd	a1, 8(a0)
.LBB18_25:
	ld	a0, 80(a0)
	beqz	a0, .LBB18_27
# %bb.26:
	li	a0, 2
	call	lang_rt_backtrace_print
.LBB18_27:
	li	a0, 1
	call	lang_rt_exit
.Lfunc_end18:
	.size	lang_rt_fatal, .Lfunc_end18-lang_rt_fatal
                                        # -- End function
	.globl	lang_rt_assert                  # -- Begin function lang_rt_assert
	.p2align	2
	.type	lang_rt_assert,@function
lang_rt_assert:                         # @lang_rt_assert
# %bb.0:
	beqz	a0, .LBB19_2
# %bb.1:
	ret
.LBB19_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a0, %hi(rt_msg_assert)
	addi	a0, a0, %lo(rt_msg_assert)
	call	lang_rt_fatal
.Lfunc_end19:
	.size	lang_rt_assert, .Lfunc_end19-lang_rt_assert
                                        # -- End function
	.globl	lang_rt_trap_bounds             # -- Begin function lang_rt_trap_bounds
	.p2align	2
	.type	lang_rt_trap_bounds,@function
lang_rt_trap_bounds:                    # @lang_rt_trap_bounds
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a0, %hi(.L.str.6)
	addi	a0, a0, %lo(.L.str.6)
	lui	a1, %hi(rt_msg_bounds)
	addi	a1, a1, %lo(rt_msg_bounds)
	call	lang_rt_trap
.Lfunc_end20:
	.size	lang_rt_trap_bounds, .Lfunc_end20-lang_rt_trap_bounds
                                        # -- End function
	.globl	lang_rt_trap_overflow           # -- Begin function lang_rt_trap_overflow
	.p2align	2
	.type	lang_rt_trap_overflow,@function
lang_rt_trap_overflow:                  # @lang_rt_trap_overflow
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a0, %hi(.L.str.7)
	addi	a0, a0, %lo(.L.str.7)
	lui	a1, %hi(rt_msg_overflow)
	addi	a1, a1, %lo(rt_msg_overflow)
	call	lang_rt_trap
.Lfunc_end21:
	.size	lang_rt_trap_overflow, .Lfunc_end21-lang_rt_trap_overflow
                                        # -- End function
	.globl	lang_rt_trap_divzero            # -- Begin function lang_rt_trap_divzero
	.p2align	2
	.type	lang_rt_trap_divzero,@function
lang_rt_trap_divzero:                   # @lang_rt_trap_divzero
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a0, %hi(.L.str.8)
	addi	a0, a0, %lo(.L.str.8)
	lui	a1, %hi(rt_msg_divzero)
	addi	a1, a1, %lo(rt_msg_divzero)
	call	lang_rt_trap
.Lfunc_end22:
	.size	lang_rt_trap_divzero, .Lfunc_end22-lang_rt_trap_divzero
                                        # -- End function
	.globl	lang_rt_bounds                  # -- Begin function lang_rt_bounds
	.p2align	2
	.type	lang_rt_bounds,@function
lang_rt_bounds:                         # @lang_rt_bounds
# %bb.0:
	bgeu	a0, a1, .LBB23_2
# %bb.1:
	ret
.LBB23_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_bounds
.Lfunc_end23:
	.size	lang_rt_bounds, .Lfunc_end23-lang_rt_bounds
                                        # -- End function
	.globl	lang_rt_add_i32                 # -- Begin function lang_rt_add_i32
	.p2align	2
	.type	lang_rt_add_i32,@function
lang_rt_add_i32:                        # @lang_rt_add_i32
# %bb.0:
	add	a2, a0, a1
	addw	a0, a0, a1
	bne	a0, a2, .LBB24_2
# %bb.1:
	ret
.LBB24_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_overflow
.Lfunc_end24:
	.size	lang_rt_add_i32, .Lfunc_end24-lang_rt_add_i32
                                        # -- End function
	.globl	lang_rt_sub_i32                 # -- Begin function lang_rt_sub_i32
	.p2align	2
	.type	lang_rt_sub_i32,@function
lang_rt_sub_i32:                        # @lang_rt_sub_i32
# %bb.0:
	sub	a2, a0, a1
	subw	a0, a0, a1
	bne	a0, a2, .LBB25_2
# %bb.1:
	ret
.LBB25_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_overflow
.Lfunc_end25:
	.size	lang_rt_sub_i32, .Lfunc_end25-lang_rt_sub_i32
                                        # -- End function
	.globl	lang_rt_mul_i32                 # -- Begin function lang_rt_mul_i32
	.p2align	2
	.type	lang_rt_mul_i32,@function
lang_rt_mul_i32:                        # @lang_rt_mul_i32
# %bb.0:
	mul	a2, a0, a1
	mulw	a0, a0, a1
	bne	a0, a2, .LBB26_2
# %bb.1:
	sext.w	a0, a2
	ret
.LBB26_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_overflow
.Lfunc_end26:
	.size	lang_rt_mul_i32, .Lfunc_end26-lang_rt_mul_i32
                                        # -- End function
	.globl	lang_rt_neg_i32                 # -- Begin function lang_rt_neg_i32
	.p2align	2
	.type	lang_rt_neg_i32,@function
lang_rt_neg_i32:                        # @lang_rt_neg_i32
# %bb.0:
	neg	a1, a0
	negw	a0, a0
	bne	a0, a1, .LBB27_2
# %bb.1:
	ret
.LBB27_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_overflow
.Lfunc_end27:
	.size	lang_rt_neg_i32, .Lfunc_end27-lang_rt_neg_i32
                                        # -- End function
	.globl	lang_rt_add_i64                 # -- Begin function lang_rt_add_i64
	.p2align	2
	.type	lang_rt_add_i64,@function
lang_rt_add_i64:                        # @lang_rt_add_i64
# %bb.0:
	mv	a2, a0
	add	a0, a0, a1
	slt	a2, a0, a2
	srli	a1, a1, 63
	bne	a1, a2, .LBB28_2
# %bb.1:
	ret
.LBB28_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_overflow
.Lfunc_end28:
	.size	lang_rt_add_i64, .Lfunc_end28-lang_rt_add_i64
                                        # -- End function
	.globl	lang_rt_sub_i64                 # -- Begin function lang_rt_sub_i64
	.p2align	2
	.type	lang_rt_sub_i64,@function
lang_rt_sub_i64:                        # @lang_rt_sub_i64
# %bb.0:
	mv	a2, a0
	sub	a0, a0, a1
	slt	a1, a2, a1
	srli	a2, a0, 63
	bne	a1, a2, .LBB29_2
# %bb.1:
	ret
.LBB29_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_overflow
.Lfunc_end29:
	.size	lang_rt_sub_i64, .Lfunc_end29-lang_rt_sub_i64
                                        # -- End function
	.globl	lang_rt_mul_i64                 # -- Begin function lang_rt_mul_i64
	.p2align	2
	.type	lang_rt_mul_i64,@function
lang_rt_mul_i64:                        # @lang_rt_mul_i64
# %bb.0:
	mv	a2, a0
	mul	a0, a0, a1
	mulh	a1, a2, a1
	srai	a2, a0, 63
	bne	a1, a2, .LBB30_2
# %bb.1:
	ret
.LBB30_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_overflow
.Lfunc_end30:
	.size	lang_rt_mul_i64, .Lfunc_end30-lang_rt_mul_i64
                                        # -- End function
	.globl	lang_rt_neg_i64                 # -- Begin function lang_rt_neg_i64
	.p2align	2
	.type	lang_rt_neg_i64,@function
lang_rt_neg_i64:                        # @lang_rt_neg_i64
# %bb.0:
	mv	a1, a0
	neg	a0, a0
	sgtz	a1, a1
	srli	a2, a0, 63
	bne	a1, a2, .LBB31_2
# %bb.1:
	ret
.LBB31_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_overflow
.Lfunc_end31:
	.size	lang_rt_neg_i64, .Lfunc_end31-lang_rt_neg_i64
                                        # -- End function
	.globl	lang_rt_div_i32                 # -- Begin function lang_rt_div_i32
	.p2align	2
	.type	lang_rt_div_i32,@function
lang_rt_div_i32:                        # @lang_rt_div_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	beqz	a1, .LBB32_3
# %bb.1:
	lui	a2, 524288
	xor	a2, a0, a2
	not	a3, a1
	or	a2, a2, a3
	beqz	a2, .LBB32_4
# %bb.2:
	divw	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB32_3:
	call	lang_rt_trap_divzero
.LBB32_4:
	call	lang_rt_trap_overflow
.Lfunc_end32:
	.size	lang_rt_div_i32, .Lfunc_end32-lang_rt_div_i32
                                        # -- End function
	.globl	lang_rt_mod_i32                 # -- Begin function lang_rt_mod_i32
	.p2align	2
	.type	lang_rt_mod_i32,@function
lang_rt_mod_i32:                        # @lang_rt_mod_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	beqz	a1, .LBB33_3
# %bb.1:
	lui	a2, 524288
	xor	a2, a0, a2
	not	a3, a1
	or	a2, a2, a3
	beqz	a2, .LBB33_4
# %bb.2:
	remw	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB33_3:
	call	lang_rt_trap_divzero
.LBB33_4:
	call	lang_rt_trap_overflow
.Lfunc_end33:
	.size	lang_rt_mod_i32, .Lfunc_end33-lang_rt_mod_i32
                                        # -- End function
	.globl	lang_rt_div_i64                 # -- Begin function lang_rt_div_i64
	.p2align	2
	.type	lang_rt_div_i64,@function
lang_rt_div_i64:                        # @lang_rt_div_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	beqz	a1, .LBB34_3
# %bb.1:
	li	a2, -1
	slli	a2, a2, 63
	xor	a2, a0, a2
	not	a3, a1
	or	a2, a2, a3
	beqz	a2, .LBB34_4
# %bb.2:
	div	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB34_3:
	call	lang_rt_trap_divzero
.LBB34_4:
	call	lang_rt_trap_overflow
.Lfunc_end34:
	.size	lang_rt_div_i64, .Lfunc_end34-lang_rt_div_i64
                                        # -- End function
	.globl	lang_rt_mod_i64                 # -- Begin function lang_rt_mod_i64
	.p2align	2
	.type	lang_rt_mod_i64,@function
lang_rt_mod_i64:                        # @lang_rt_mod_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	beqz	a1, .LBB35_3
# %bb.1:
	li	a2, -1
	slli	a2, a2, 63
	xor	a2, a0, a2
	not	a3, a1
	or	a2, a2, a3
	beqz	a2, .LBB35_4
# %bb.2:
	rem	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB35_3:
	call	lang_rt_trap_divzero
.LBB35_4:
	call	lang_rt_trap_overflow
.Lfunc_end35:
	.size	lang_rt_mod_i64, .Lfunc_end35-lang_rt_mod_i64
                                        # -- End function
	.globl	lang_rt_div_u32                 # -- Begin function lang_rt_div_u32
	.p2align	2
	.type	lang_rt_div_u32,@function
lang_rt_div_u32:                        # @lang_rt_div_u32
# %bb.0:
	beqz	a1, .LBB36_2
# %bb.1:
	divuw	a0, a0, a1
	ret
.LBB36_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_divzero
.Lfunc_end36:
	.size	lang_rt_div_u32, .Lfunc_end36-lang_rt_div_u32
                                        # -- End function
	.globl	lang_rt_mod_u32                 # -- Begin function lang_rt_mod_u32
	.p2align	2
	.type	lang_rt_mod_u32,@function
lang_rt_mod_u32:                        # @lang_rt_mod_u32
# %bb.0:
	beqz	a1, .LBB37_2
# %bb.1:
	remuw	a0, a0, a1
	ret
.LBB37_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_divzero
.Lfunc_end37:
	.size	lang_rt_mod_u32, .Lfunc_end37-lang_rt_mod_u32
                                        # -- End function
	.globl	lang_rt_div_u64                 # -- Begin function lang_rt_div_u64
	.p2align	2
	.type	lang_rt_div_u64,@function
lang_rt_div_u64:                        # @lang_rt_div_u64
# %bb.0:
	beqz	a1, .LBB38_2
# %bb.1:
	divu	a0, a0, a1
	ret
.LBB38_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_divzero
.Lfunc_end38:
	.size	lang_rt_div_u64, .Lfunc_end38-lang_rt_div_u64
                                        # -- End function
	.globl	lang_rt_mod_u64                 # -- Begin function lang_rt_mod_u64
	.p2align	2
	.type	lang_rt_mod_u64,@function
lang_rt_mod_u64:                        # @lang_rt_mod_u64
# %bb.0:
	beqz	a1, .LBB39_2
# %bb.1:
	remu	a0, a0, a1
	ret
.LBB39_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	lang_rt_trap_divzero
.Lfunc_end39:
	.size	lang_rt_mod_u64, .Lfunc_end39-lang_rt_mod_u64
                                        # -- End function
	.globl	lang_rt_str_len                 # -- Begin function lang_rt_str_len
	.p2align	2
	.type	lang_rt_str_len,@function
lang_rt_str_len:                        # @lang_rt_str_len
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end40:
	.size	lang_rt_str_len, .Lfunc_end40-lang_rt_str_len
                                        # -- End function
	.globl	lang_rt_str_eq                  # -- Begin function lang_rt_str_eq
	.p2align	2
	.type	lang_rt_str_eq,@function
lang_rt_str_eq:                         # @lang_rt_str_eq
# %bb.0:
	bne	a1, a3, .LBB41_5
# %bb.1:
	mv	a4, a0
	li	a0, 1
	beqz	a1, .LBB41_6
# %bb.2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
.LBB41_3:                               # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(a4)
	lbu	a5, 0(a2)
	bne	a3, a5, .LBB41_7
# %bb.4:                                #   in Loop: Header=BB41_3 Depth=1
	addi	a1, a1, -1
	addi	a2, a2, 1
	addi	a4, a4, 1
	bnez	a1, .LBB41_3
	j	.LBB41_8
.LBB41_5:
	li	a0, 0
.LBB41_6:
	ret
.LBB41_7:
	li	a0, 0
.LBB41_8:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end41:
	.size	lang_rt_str_eq, .Lfunc_end41-lang_rt_str_eq
                                        # -- End function
	.globl	lang_rt_str_cmp                 # -- Begin function lang_rt_str_cmp
	.p2align	2
	.type	lang_rt_str_cmp,@function
lang_rt_str_cmp:                        # @lang_rt_str_cmp
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a4, a0
	mv	a5, a1
	bltu	a1, a3, .LBB42_2
# %bb.1:
	mv	a5, a3
.LBB42_2:
	li	a0, -1
	beqz	a5, .LBB42_8
# %bb.3:
                                        # implicit-def: $x16
.LBB42_4:                               # =>This Inner Loop Header: Depth=1
	lbu	t0, 0(a4)
	lbu	t1, 0(a2)
	bgeu	t1, t0, .LBB42_6
# %bb.5:                                #   in Loop: Header=BB42_4 Depth=1
	li	a6, 1
.LBB42_6:                               #   in Loop: Header=BB42_4 Depth=1
	sltu	a7, t0, t1
	xor	t2, t0, t1
	neg	t3, a7
	snez	a7, t2
	or	a6, t3, a6
	bne	t0, t1, .LBB42_9
# %bb.7:                                #   in Loop: Header=BB42_4 Depth=1
	addi	a5, a5, -1
	addi	a2, a2, 1
	addi	a4, a4, 1
	bnez	a5, .LBB42_4
	j	.LBB42_10
.LBB42_8:
	li	a7, 0
	j	.LBB42_10
.LBB42_9:
	mv	a0, a6
.LBB42_10:
	sltu	a2, a1, a3
	or	a2, a2, a7
	bnez	a2, .LBB42_12
# %bb.11:
	sltu	a0, a3, a1
.LBB42_12:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end42:
	.size	lang_rt_str_cmp, .Lfunc_end42-lang_rt_str_cmp
                                        # -- End function
	.globl	lang_rt_str_concat              # -- Begin function lang_rt_str_concat
	.p2align	2
	.type	lang_rt_str_concat,@function
lang_rt_str_concat:                     # @lang_rt_str_concat
# %bb.0:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	sd	s1, 40(sp)                      # 8-byte Folded Spill
	sd	s2, 32(sp)                      # 8-byte Folded Spill
	sd	s3, 24(sp)                      # 8-byte Folded Spill
	sd	s4, 16(sp)                      # 8-byte Folded Spill
	sd	s5, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 64
	mv	s5, a1
	not	a1, a3
	bltu	a1, s5, .LBB43_14
# %bb.1:
	mv	s3, a3
	mv	s1, a2
	mv	s4, a0
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	add	s2, a3, s5
	beqz	a2, .LBB43_6
# %bb.2:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB43_4
.LBB43_3:                               #   in Loop: Header=BB43_4 Depth=1
	#APP
	#NO_APP
.LBB43_4:                               # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB43_3
# %bb.5:                                #   in Loop: Header=BB43_4 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB43_4
.LBB43_6:
	mv	a0, s2
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB43_15
# %bb.7:
	add	a1, a0, s5
	beqz	s5, .LBB43_10
# %bb.8:
	mv	a2, a0
.LBB43_9:                               # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(s4)
	sb	a3, 0(a2)
	addi	a2, a2, 1
	addi	s4, s4, 1
	bne	a2, a1, .LBB43_9
.LBB43_10:
	beqz	s3, .LBB43_13
# %bb.11:
	add	a2, a0, s2
.LBB43_12:                              # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(s1)
	sb	a3, 0(a1)
	addi	a1, a1, 1
	addi	s1, s1, 1
	bne	a1, a2, .LBB43_12
.LBB43_13:
	mv	a1, s2
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	ld	s1, 40(sp)                      # 8-byte Folded Reload
	ld	s2, 32(sp)                      # 8-byte Folded Reload
	ld	s3, 24(sp)                      # 8-byte Folded Reload
	ld	s4, 16(sp)                      # 8-byte Folded Reload
	ld	s5, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 64
	ret
.LBB43_14:
	lui	a0, %hi(rt_msg_strlarge)
	addi	a0, a0, %lo(rt_msg_strlarge)
	call	lang_rt_fatal
.LBB43_15:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end43:
	.size	lang_rt_str_concat, .Lfunc_end43-lang_rt_str_concat
                                        # -- End function
	.globl	lang_rt_alloc                   # -- Begin function lang_rt_alloc
	.p2align	2
	.type	lang_rt_alloc,@function
lang_rt_alloc:                          # @lang_rt_alloc
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	li	a2, 1
	amoswap.w.aq	a3, a2, (a1)
	beqz	a3, .LBB44_5
# %bb.1:
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB44_3
.LBB44_2:                               #   in Loop: Header=BB44_3 Depth=1
	#APP
	#NO_APP
.LBB44_3:                               # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB44_2
# %bb.4:                                #   in Loop: Header=BB44_3 Depth=1
	amoswap.w.aq	a4, a2, (a1)
	bnez	a4, .LBB44_3
.LBB44_5:
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end44:
	.size	lang_rt_alloc, .Lfunc_end44-lang_rt_alloc
                                        # -- End function
	.p2align	2                               # -- Begin function rt_alloc_core
	.type	rt_alloc_core,@function
rt_alloc_core:                          # @rt_alloc_core
# %bb.0:
	bnez	a0, .LBB45_2
# %bb.1:
	li	a0, 16
.LBB45_2:
	li	a1, -16
	bltu	a1, a0, .LBB45_4
# %bb.3:
	li	a1, -32
	bgeu	a1, a0, .LBB45_5
.LBB45_4:
	li	a0, 0
	ret
.LBB45_5:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	addi	a2, a0, 15
	andi	a6, a2, -16
	lui	a3, 1
	sltu	a4, a3, a6
	mv	a1, a0
	sltu	a0, a3, a0
	or	a0, a4, a0
	addi	t1, a6, 16
	lui	t0, %hi(.L_MergedGlobals)
	addi	t0, t0, %lo(.L_MergedGlobals)
	bnez	a0, .LBB45_9
# %bb.6:
	srli	a0, a2, 4
	slli	a3, a0, 3
	lui	a2, %hi(rt_free_small)
	addi	a2, a2, %lo(rt_free_small)
	add	a4, a3, a2
	addi	a3, a0, -257
	addi	a4, a4, -8
.LBB45_7:                               # =>This Inner Loop Header: Depth=1
	ld	a0, 0(a4)
	bnez	a0, .LBB45_23
# %bb.8:                                #   in Loop: Header=BB45_7 Depth=1
	addi	a3, a3, 1
	addi	a4, a4, 8
	bnez	a3, .LBB45_7
.LBB45_9:
	ld	a0, 184(t0)
	beqz	a0, .LBB45_12
.LBB45_10:                              # =>This Inner Loop Header: Depth=1
	ld	a3, -16(a0)
	ld	a2, 0(a0)
	bgeu	a3, a6, .LBB45_26
# %bb.11:                               #   in Loop: Header=BB45_10 Depth=1
	mv	a0, a2
	bnez	a2, .LBB45_10
.LBB45_12:
	ld	a0, 192(t0)
	beqz	a0, .LBB45_16
# %bb.13:
	ld	a2, 200(t0)
	bltu	a2, a0, .LBB45_16
# %bb.14:
	sub	a2, a2, a0
	bltu	a2, t1, .LBB45_16
# %bb.15:
	ld	a1, 8(a0)
	andi	a1, a1, -16
	sd	a6, 0(a0)
	sd	a1, 8(a0)
	ld	a1, 192(t0)
	add	a1, a1, t1
	sd	a1, 192(t0)
	sd	zero, 0(a1)
	sd	t1, 8(a1)
	ld	a3, 56(t0)
	ld	a1, 64(t0)
	add	a3, a3, a6
	addi	a0, a0, 16
	sd	a3, 56(t0)
	bltu	a1, a3, .LBB45_47
	j	.LBB45_48
.LBB45_16:
	not	a0, a0
	addi	a2, t1, 16
	sltu	a0, a0, t1
	seqz	a2, a2
	or	a0, a2, a0
	bnez	a0, .LBB45_25
# %bb.17:
	lui	a0, 1
	addi	a0, a0, 31
	add	a1, a1, a0
	lui	a0, 16
	bltu	a0, a1, .LBB45_19
# %bb.18:
	lui	a1, 16
.LBB45_19:
	lui	a0, 1048575
	li	a2, 3
	li	a3, 34
	and	a1, a1, a0
	li	a4, -1
	li	a7, 222
	li	a5, 0
	li	a0, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB45_25
# %bb.20:
	add	a2, a0, a1
	add	a3, a0, t1
	addi	a4, a2, -16
	sd	a3, 192(t0)
	sd	a4, 200(t0)
	sd	a6, 0(a0)
	sd	zero, 8(a0)
	sd	zero, 0(a3)
	sd	t1, 8(a3)
	sd	zero, -16(a2)
	sd	zero, -8(a2)
	ld	a3, 48(t0)
	ld	a2, 112(t0)
	add	a3, a3, a1
	srli	a4, a2, 12
	sd	a3, 48(t0)
	bnez	a4, .LBB45_22
# %bb.21:
	slli	a3, a2, 3
	lui	a4, %hi(rt_heap_chunk_base)
	addi	a4, a4, %lo(rt_heap_chunk_base)
	lui	a5, %hi(rt_heap_chunk_len)
	addi	a5, a5, %lo(rt_heap_chunk_len)
	add	a4, a4, a3
	add	a3, a5, a3
	sd	a0, 0(a4)
	sd	a1, 0(a3)
.LBB45_22:
	ld	a3, 56(t0)
	ld	a1, 64(t0)
	add	a3, a3, a6
	addi	a2, a2, 1
	sd	a3, 56(t0)
	sd	a2, 112(t0)
	addi	a0, a0, 16
	bltu	a1, a3, .LBB45_47
	j	.LBB45_48
.LBB45_23:
	ld	a1, 8(a0)
	ld	a3, 0(a0)
	beqz	a1, .LBB45_28
# %bb.24:
	sd	a3, 0(a1)
	bnez	a3, .LBB45_34
	j	.LBB45_38
.LBB45_25:
	li	a0, 0
	j	.LBB45_49
.LBB45_26:
	ld	a1, 8(a0)
	beqz	a1, .LBB45_30
# %bb.27:
	sd	a2, 0(a1)
	bnez	a2, .LBB45_37
	j	.LBB45_38
.LBB45_28:
	ld	a4, -16(a0)
	lui	a5, 1
	addi	a5, a5, 1
	bltu	a4, a5, .LBB45_32
# %bb.29:
	addi	a2, t0, 184
	j	.LBB45_33
.LBB45_30:
	lui	a4, 1
	addi	a4, a4, 1
	bltu	a3, a4, .LBB45_35
# %bb.31:
	addi	a3, t0, 184
	j	.LBB45_36
.LBB45_32:
	srli	a4, a4, 1
	andi	a4, a4, -8
	add	a2, a2, a4
	addi	a2, a2, -8
.LBB45_33:
	sd	a3, 0(a2)
	beqz	a3, .LBB45_38
.LBB45_34:
	sd	a1, 8(a3)
	j	.LBB45_38
.LBB45_35:
	srli	a3, a3, 1
	andi	a3, a3, -8
	lui	a4, %hi(rt_free_small)
	addi	a4, a4, %lo(rt_free_small)
	add	a3, a4, a3
	addi	a3, a3, -8
.LBB45_36:
	sd	a2, 0(a3)
	beqz	a2, .LBB45_38
.LBB45_37:
	sd	a1, 8(a2)
.LBB45_38:
	sd	zero, 0(a0)
	sd	zero, 8(a0)
	ld	a3, -16(a0)
	addi	a1, a6, 32
	bgeu	a3, a1, .LBB45_40
# %bb.39:
	ld	a1, -8(a0)
	andi	a1, a1, -2
	sd	a1, -8(a0)
	mv	a6, a3
	j	.LBB45_46
.LBB45_40:
	ld	a4, -8(a0)
	addi	a1, a0, -16
	add	a2, a1, a6
	add	a5, a1, a3
	andi	a4, a4, -2
	sd	t1, 24(a2)
	sd	a4, -8(a0)
	ld	a4, 24(a5)
	sub	a3, a3, a6
	andi	a7, a3, -16
	andi	a4, a4, 15
	or	a4, a4, a7
	sd	a4, 24(a5)
	ld	a4, 24(a2)
	addi	a3, a3, -16
	lui	a5, 1
	ori	a4, a4, 1
	addi	a5, a5, 1
	sd	a6, -16(a0)
	sd	a3, 16(a2)
	sd	a4, 24(a2)
	bltu	a3, a5, .LBB45_42
# %bb.41:
	addi	a3, t0, 184
	j	.LBB45_43
.LBB45_42:
	srli	a3, a3, 1
	andi	a3, a3, -8
	lui	a4, %hi(rt_free_small)
	addi	a4, a4, %lo(rt_free_small)
	add	a3, a4, a3
	addi	a3, a3, -8
.LBB45_43:
	ld	a5, 0(a3)
	addi	a4, a2, 32
	sd	a5, 32(a2)
	sd	zero, 40(a2)
	beqz	a5, .LBB45_45
# %bb.44:
	sd	a4, 8(a5)
	ld	a6, 0(a1)
.LBB45_45:
	sd	a4, 0(a3)
	mv	a3, a6
.LBB45_46:
	ld	a1, 56(t0)
	ld	a2, 64(t0)
	add	a3, a1, a3
	sd	a3, 56(t0)
	bgeu	a2, a3, .LBB45_48
.LBB45_47:
	sd	a3, 64(t0)
.LBB45_48:
	ld	a1, 72(t0)
	addi	a1, a1, 1
	sd	a1, 72(t0)
	addi	a1, t0, 120
	amoadd.d	zero, a6, (a1)
.LBB45_49:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end45:
	.size	rt_alloc_core, .Lfunc_end45-rt_alloc_core
                                        # -- End function
	.globl	lang_rt_free                    # -- Begin function lang_rt_free
	.p2align	2
	.type	lang_rt_free,@function
lang_rt_free:                           # @lang_rt_free
# %bb.0:
	beqz	a0, .LBB46_7
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	li	a2, 1
	amoswap.w.aq	a3, a2, (a1)
	beqz	a3, .LBB46_6
# %bb.2:
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB46_4
.LBB46_3:                               #   in Loop: Header=BB46_4 Depth=1
	#APP
	#NO_APP
.LBB46_4:                               # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB46_3
# %bb.5:                                #   in Loop: Header=BB46_4 Depth=1
	amoswap.w.aq	a4, a2, (a1)
	bnez	a4, .LBB46_4
.LBB46_6:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB46_7:
	ret
.Lfunc_end46:
	.size	lang_rt_free, .Lfunc_end46-lang_rt_free
                                        # -- End function
	.p2align	2                               # -- Begin function rt_free_core
	.type	rt_free_core,@function
rt_free_core:                           # @rt_free_core
# %bb.0:
	ld	t2, -8(a0)
	andi	a1, t2, 3
	beqz	a1, .LBB47_2
# %bb.1:
	lui	a0, %hi(.L_MergedGlobals+104)
	ld	a1, %lo(.L_MergedGlobals+104)(a0)
	addi	a1, a1, 1
	sd	a1, %lo(.L_MergedGlobals+104)(a0)
	ret
.LBB47_2:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a6, %hi(.L_MergedGlobals)
	addi	a6, a6, %lo(.L_MergedGlobals)
	ld	t0, -16(a0)
	ld	a1, 56(a6)
	ld	a2, 80(a6)
	sub	a3, a1, t0
	sltu	a1, a1, a3
	addi	a1, a1, -1
	addi	t1, t2, 1
	and	a1, a1, a3
	srli	a3, t0, 17
	addi	a2, a2, 1
	sd	a1, 56(a6)
	sd	a2, 80(a6)
	addi	t3, a0, -16
	sd	t1, -8(a0)
	beqz	a3, .LBB47_5
# %bb.3:
	lui	a1, 16
	addi	a1, a1, 15
	add	a1, a0, a1
	lui	a2, 1048560
	add	a3, t0, a0
	and	a0, a1, a2
	and	a1, a3, a2
	bgeu	a0, a1, .LBB47_5
# %bb.4:
	sub	a1, a1, a0
	li	a2, 4
	li	a7, 233
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB47_5:
	andi	a0, t2, -16
	addi	a2, a0, -1
	lui	a1, %hi(rt_free_small)
	addi	a1, a1, %lo(rt_free_small)
	bgeu	a2, t3, .LBB47_7
# %bb.6:
	sub	a0, t3, a0
	lbu	a2, 8(a0)
	andi	a2, a2, 1
	bnez	a2, .LBB47_8
.LBB47_7:
	mv	a0, t3
	j	.LBB47_12
.LBB47_8:
	ld	a2, 24(a0)
	ld	a3, 16(a0)
	beqz	a2, .LBB47_28
# %bb.9:
	sd	a3, 0(a2)
	beqz	a3, .LBB47_11
.LBB47_10:
	sd	a2, 8(a3)
.LBB47_11:
	sd	zero, 16(a0)
	sd	zero, 24(a0)
	ld	a2, 96(a6)
	addi	a2, a2, 1
	sd	a2, 96(a6)
	ld	a2, 0(a0)
	ld	t1, 8(a0)
	add	a2, t0, a2
	addi	t0, a2, 16
.LBB47_12:
	add	a5, a0, t0
	ld	a3, 16(a5)
	beqz	a3, .LBB47_22
# %bb.13:
	lui	a4, 1
	addi	a2, a6, 184
	addi	a4, a4, 1
	j	.LBB47_16
.LBB47_14:                              #   in Loop: Header=BB47_16 Depth=1
	sd	a7, 8(t2)
.LBB47_15:                              #   in Loop: Header=BB47_16 Depth=1
	sd	zero, 32(a5)
	sd	zero, 40(a5)
	ld	a5, 96(a6)
	add	a3, t0, a3
	addi	a5, a5, 1
	addi	t0, a3, 16
	sd	a5, 96(a6)
	add	a5, a0, t0
	ld	a3, 16(a5)
	beqz	a3, .LBB47_22
.LBB47_16:                              # =>This Inner Loop Header: Depth=1
	lbu	a7, 24(a5)
	andi	a7, a7, 1
	beqz	a7, .LBB47_22
# %bb.17:                               #   in Loop: Header=BB47_16 Depth=1
	ld	a7, 40(a5)
	ld	t2, 32(a5)
	beqz	a7, .LBB47_19
# %bb.18:                               #   in Loop: Header=BB47_16 Depth=1
	sd	t2, 0(a7)
	bnez	t2, .LBB47_14
	j	.LBB47_15
.LBB47_19:                              #   in Loop: Header=BB47_16 Depth=1
	bltu	a3, a4, .LBB47_21
# %bb.20:                               #   in Loop: Header=BB47_16 Depth=1
	sd	t2, 0(a2)
	bnez	t2, .LBB47_14
	j	.LBB47_15
.LBB47_21:                              #   in Loop: Header=BB47_16 Depth=1
	srli	t3, a3, 1
	andi	t3, t3, -8
	add	t3, a1, t3
	addi	t3, t3, -8
	sd	t2, 0(t3)
	bnez	t2, .LBB47_14
	j	.LBB47_15
.LBB47_22:
	add	a2, a0, t0
	ld	a3, 24(a2)
	andi	a4, t1, -16
	andi	a5, t0, -16
	andi	a3, a3, 15
	or	a3, a5, a3
	lui	a5, 1
	addi	a4, a4, 1
	addi	a3, a3, 16
	addi	a5, a5, 1
	sd	a3, 24(a2)
	sd	t0, 0(a0)
	sd	a4, 8(a0)
	bltu	t0, a5, .LBB47_24
# %bb.23:
	addi	a1, a6, 184
	j	.LBB47_25
.LBB47_24:
	srli	a2, t0, 1
	andi	a2, a2, -8
	add	a1, a1, a2
	addi	a1, a1, -8
.LBB47_25:
	ld	a3, 0(a1)
	addi	a2, a0, 16
	sd	a3, 16(a0)
	sd	zero, 24(a0)
	beqz	a3, .LBB47_27
# %bb.26:
	sd	a2, 8(a3)
.LBB47_27:
	sd	a2, 0(a1)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB47_28:
	ld	a4, 0(a0)
	lui	a5, 1
	addi	a5, a5, 1
	bltu	a4, a5, .LBB47_30
# %bb.29:
	addi	a4, a6, 184
	j	.LBB47_31
.LBB47_30:
	srli	a4, a4, 1
	andi	a4, a4, -8
	add	a4, a1, a4
	addi	a4, a4, -8
.LBB47_31:
	sd	a3, 0(a4)
	bnez	a3, .LBB47_10
	j	.LBB47_11
.Lfunc_end47:
	.size	rt_free_core, .Lfunc_end47-rt_free_core
                                        # -- End function
	.globl	lang_rt_realloc                 # -- Begin function lang_rt_realloc
	.p2align	2
	.type	lang_rt_realloc,@function
lang_rt_realloc:                        # @lang_rt_realloc
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	a2, %hi(.L_MergedGlobals)
	addi	a2, a2, %lo(.L_MergedGlobals)
	li	a3, 1
	amoswap.w.aq	a4, a3, (a2)
	beqz	a4, .LBB48_5
# %bb.1:
	lui	a4, %hi(.L_MergedGlobals)
	j	.LBB48_3
.LBB48_2:                               #   in Loop: Header=BB48_3 Depth=1
	#APP
	#NO_APP
.LBB48_3:                               # =>This Inner Loop Header: Depth=1
	lw	a5, %lo(.L_MergedGlobals)(a4)
	bnez	a5, .LBB48_2
# %bb.4:                                #   in Loop: Header=BB48_3 Depth=1
	amoswap.w.aq	a5, a3, (a2)
	bnez	a5, .LBB48_3
.LBB48_5:
	beqz	a0, .LBB48_13
# %bb.6:
	beqz	a1, .LBB48_14
# %bb.7:
	ld	a3, 88(a2)
	addi	a3, a3, 1
	sd	a3, 88(a2)
	ld	s1, -16(a0)
	bgeu	s1, a1, .LBB48_15
# %bb.8:
	mv	s2, a0
	mv	a0, a1
	call	rt_alloc_core
	beqz	a0, .LBB48_15
# %bb.9:
	mv	a1, s2
	beqz	s1, .LBB48_12
# %bb.10:
	add	s1, a0, s1
	mv	a2, a1
	mv	a3, a0
.LBB48_11:                              # =>This Inner Loop Header: Depth=1
	lbu	a4, 0(a2)
	sb	a4, 0(a3)
	addi	a3, a3, 1
	addi	a2, a2, 1
	bne	a3, s1, .LBB48_11
.LBB48_12:
	mv	s1, a0
	mv	a0, a1
	call	rt_free_core
	mv	a0, s1
	j	.LBB48_15
.LBB48_13:
	mv	a0, a1
	call	rt_alloc_core
	j	.LBB48_15
.LBB48_14:
	call	rt_free_core
	li	a0, 0
.LBB48_15:
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end48:
	.size	lang_rt_realloc, .Lfunc_end48-lang_rt_realloc
                                        # -- End function
	.globl	lang_rt_heap_stats              # -- Begin function lang_rt_heap_stats
	.p2align	2
	.type	lang_rt_heap_stats,@function
lang_rt_heap_stats:                     # @lang_rt_heap_stats
# %bb.0:
	seqz	a2, a0
	sltiu	a1, a1, 80
	or	a1, a2, a1
	beqz	a1, .LBB49_2
# %bb.1:
	li	a0, -22
	ret
.LBB49_2:
	lui	a2, %hi(.L_MergedGlobals)
	addi	a2, a2, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a3, a1, (a2)
	beqz	a3, .LBB49_8
# %bb.3:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB49_5
.LBB49_4:                               #   in Loop: Header=BB49_5 Depth=1
	#APP
	#NO_APP
.LBB49_5:                               # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB49_4
# %bb.6:                                #   in Loop: Header=BB49_5 Depth=1
	amoswap.w.aq	a4, a1, (a2)
	bnez	a4, .LBB49_5
# %bb.7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB49_8:
	ld	a3, 48(a2)
	sd	a3, 0(a0)
	ld	a3, 56(a2)
	sd	a3, 8(a0)
	ld	a3, 64(a2)
	sd	a3, 16(a0)
	ld	a3, 72(a2)
	sd	a3, 24(a0)
	ld	a3, 80(a2)
	sd	a3, 32(a0)
	ld	a3, 88(a2)
	sd	a3, 40(a0)
	ld	a3, 96(a2)
	sd	a3, 48(a0)
	ld	a3, 104(a2)
	sd	a3, 56(a0)
	ld	a3, 112(a2)
	sd	zero, 72(a0)
	sd	a3, 64(a0)
	fence	rw, w
	sw	zero, 0(a2)
	li	a0, 0
	ret
.Lfunc_end49:
	.size	lang_rt_heap_stats, .Lfunc_end49-lang_rt_heap_stats
                                        # -- End function
	.globl	lang_rt_heap_alloc_bytes        # -- Begin function lang_rt_heap_alloc_bytes
	.p2align	2
	.type	lang_rt_heap_alloc_bytes,@function
lang_rt_heap_alloc_bytes:               # @lang_rt_heap_alloc_bytes
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a0, %hi(.L_MergedGlobals+120)
	ld	a0, %lo(.L_MergedGlobals+120)(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end50:
	.size	lang_rt_heap_alloc_bytes, .Lfunc_end50-lang_rt_heap_alloc_bytes
                                        # -- End function
	.globl	lang_rt_str_free                # -- Begin function lang_rt_str_free
	.p2align	2
	.type	lang_rt_str_free,@function
lang_rt_str_free:                       # @lang_rt_str_free
# %bb.0:
	beqz	a0, .LBB51_20
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	li	a2, 1
	amoswap.w.aq	a3, a2, (a1)
	beqz	a3, .LBB51_6
# %bb.2:
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB51_4
.LBB51_3:                               #   in Loop: Header=BB51_4 Depth=1
	#APP
	#NO_APP
.LBB51_4:                               # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB51_3
# %bb.5:                                #   in Loop: Header=BB51_4 Depth=1
	amoswap.w.aq	a4, a2, (a1)
	bnez	a4, .LBB51_4
.LBB51_6:
	ld	a2, 112(a1)
	lui	a1, 1
	mv	a4, a2
	bltu	a2, a1, .LBB51_8
# %bb.7:
	lui	a4, 1
.LBB51_8:
	li	a1, -22
	beqz	a2, .LBB51_14
# %bb.9:
	lui	a5, %hi(rt_heap_chunk_base)
	addi	a5, a5, %lo(rt_heap_chunk_base)
	lui	a6, %hi(rt_heap_chunk_len)
	addi	a6, a6, %lo(rt_heap_chunk_len)
	j	.LBB51_11
.LBB51_10:                              #   in Loop: Header=BB51_11 Depth=1
	addi	a4, a4, -1
	addi	a5, a5, 8
	addi	a6, a6, 8
	beqz	a4, .LBB51_14
.LBB51_11:                              # =>This Inner Loop Header: Depth=1
	ld	a2, 0(a5)
	bltu	a0, a2, .LBB51_10
# %bb.12:                               #   in Loop: Header=BB51_11 Depth=1
	ld	a3, 0(a6)
	add	a3, a3, a2
	bgeu	a0, a3, .LBB51_10
# %bb.13:
	addi	a4, a2, 16
	bgeu	a3, a4, .LBB51_15
.LBB51_14:
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	mv	a0, a1
	ret
.LBB51_15:                              # =>This Inner Loop Header: Depth=1
	ld	a5, 0(a2)
	beqz	a5, .LBB51_14
# %bb.16:                               #   in Loop: Header=BB51_15 Depth=1
	beq	a4, a0, .LBB51_21
# %bb.17:                               #   in Loop: Header=BB51_15 Depth=1
	bltu	a0, a4, .LBB51_14
# %bb.18:                               #   in Loop: Header=BB51_15 Depth=1
	sub	a4, a3, a2
	bltu	a4, a5, .LBB51_14
# %bb.19:                               #   in Loop: Header=BB51_15 Depth=1
	add	a2, a2, a5
	addi	a4, a2, 32
	addi	a2, a2, 16
	bgeu	a3, a4, .LBB51_15
	j	.LBB51_14
.LBB51_20:
	li	a0, -22
	ret
.LBB51_21:
	lbu	a2, 8(a2)
	andi	a2, a2, 3
	bnez	a2, .LBB51_14
# %bb.22:
	call	rt_free_core
	li	a1, 0
	j	.LBB51_14
.Lfunc_end51:
	.size	lang_rt_str_free, .Lfunc_end51-lang_rt_str_free
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_frame_push
.LCPI52_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_frame_push
	.p2align	2
	.type	lang_rt_frame_push,@function
lang_rt_frame_push:                     # @lang_rt_frame_push
# %bb.0:
	beqz	a0, .LBB52_7
# %bb.1:
	#APP
	mv	a1, tp
	#NO_APP
	bnez	a1, .LBB52_4
# %bb.2:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a2, 8(a1)
	bnez	a2, .LBB52_4
# %bb.3:
	lui	a1, %hi(.LCPI52_0)
	ld	a2, %lo(.LCPI52_0)(a1)
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	li	a3, 1
	sd	a3, 0(a1)
	sd	a2, 8(a1)
.LBB52_4:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	ld	a2, 80(a1)
	li	a3, 255
	bltu	a3, a2, .LBB52_6
# %bb.5:
	slli	a3, a2, 3
	add	a3, a1, a3
	addi	a2, a2, 1
	sd	a0, 88(a3)
	sd	a2, 80(a1)
.LBB52_6:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB52_7:
	ret
.Lfunc_end52:
	.size	lang_rt_frame_push, .Lfunc_end52-lang_rt_frame_push
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_frame_pop
.LCPI53_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_frame_pop
	.p2align	2
	.type	lang_rt_frame_pop,@function
lang_rt_frame_pop:                      # @lang_rt_frame_pop
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB53_3
# %bb.1:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB53_3
# %bb.2:
	lui	a0, %hi(.LCPI53_0)
	ld	a1, %lo(.LCPI53_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a2, 1
	sd	a2, 0(a0)
	sd	a1, 8(a0)
.LBB53_3:
	ld	a1, 80(a0)
	beqz	a1, .LBB53_5
# %bb.4:
	addi	a1, a1, -1
	sd	a1, 80(a0)
.LBB53_5:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end53:
	.size	lang_rt_frame_pop, .Lfunc_end53-lang_rt_frame_pop
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_frame_reset
.LCPI54_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_frame_reset
	.p2align	2
	.type	lang_rt_frame_reset,@function
lang_rt_frame_reset:                    # @lang_rt_frame_reset
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB54_3
# %bb.1:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB54_3
# %bb.2:
	lui	a0, %hi(.LCPI54_0)
	ld	a1, %lo(.LCPI54_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a2, 1
	sd	a2, 0(a0)
	sd	a1, 8(a0)
.LBB54_3:
	sd	zero, 80(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end54:
	.size	lang_rt_frame_reset, .Lfunc_end54-lang_rt_frame_reset
                                        # -- End function
	.globl	lang_rt_monotonic_ns            # -- Begin function lang_rt_monotonic_ns
	.p2align	2
	.type	lang_rt_monotonic_ns,@function
lang_rt_monotonic_ns:                   # @lang_rt_monotonic_ns
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	sd	zero, 0(sp)
	sd	zero, 8(sp)
	mv	a1, sp
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB55_2
# %bb.1:
	ld	a0, 0(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 8(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB55_2:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end55:
	.size	lang_rt_monotonic_ns, .Lfunc_end55-lang_rt_monotonic_ns
                                        # -- End function
	.p2align	2                               # -- Begin function rt_monotonic_raw
	.type	rt_monotonic_raw,@function
rt_monotonic_raw:                       # @rt_monotonic_raw
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	sd	zero, 0(sp)
	sd	zero, 8(sp)
	mv	a1, sp
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB56_2
# %bb.1:
	ld	a0, 0(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 8(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB56_2:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end56:
	.size	rt_monotonic_raw, .Lfunc_end56-rt_monotonic_raw
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_sleep_ns
.LCPI57_0:
	.quad	19342813113834067               # 0x44b82fa09b5a53
	.text
	.globl	lang_rt_sleep_ns
	.p2align	2
	.type	lang_rt_sleep_ns,@function
lang_rt_sleep_ns:                       # @lang_rt_sleep_ns
# %bb.0:
	beqz	a0, .LBB57_7
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	a6, a0
	sd	zero, 0(sp)
	sd	zero, 8(sp)
	mv	a1, sp
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB57_6
# %bb.2:
	ld	a0, 0(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 8(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
	bltz	a0, .LBB57_6
# %bb.3:
	add	a0, a6, a0
	lui	a2, %hi(.LCPI57_0)
	sltu	a3, a0, a6
	ld	a2, %lo(.LCPI57_0)(a2)
	neg	a3, a3
	or	a0, a3, a0
	srli	a3, a0, 9
	mulhu	a2, a3, a2
	srli	a6, a2, 11
	mul	a1, a6, a1
	sub	t0, a0, a1
	li	t1, -4
	li	a1, 1
	li	a7, 115
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB57_4:                               # =>This Inner Loop Header: Depth=1
	sd	a6, 0(sp)
	sd	t0, 8(sp)
	mv	a2, sp
	li	a0, 1
	#APP
	ecall
	#NO_APP
	beq	a0, t1, .LBB57_4
# %bb.5:
	srai	a1, a0, 63
	and	a0, a0, a1
.LBB57_6:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
.LBB57_7:
	ret
.Lfunc_end57:
	.size	lang_rt_sleep_ns, .Lfunc_end57-lang_rt_sleep_ns
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_futex_wait
.LCPI58_0:
	.quad	19342813113834067               # 0x44b82fa09b5a53
	.text
	.globl	lang_rt_futex_wait
	.p2align	2
	.type	lang_rt_futex_wait,@function
lang_rt_futex_wait:                     # @lang_rt_futex_wait
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	bltz	a2, .LBB58_2
# %bb.1:
	lui	a3, %hi(.LCPI58_0)
	ld	a3, %lo(.LCPI58_0)(a3)
	srli	a4, a2, 9
	mulhu	a3, a4, a3
	lui	a4, 244141
	srli	a3, a3, 11
	addi	a4, a4, -1536
	mul	a4, a3, a4
	sub	a2, a2, a4
	sd	a3, 0(sp)
	sd	a2, 8(sp)
	mv	a3, sp
	j	.LBB58_3
.LBB58_2:
	li	a3, 0
.LBB58_3:
	slli	a1, a1, 32
	li	a7, 98
	srli	a2, a1, 32
	li	a1, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end58:
	.size	lang_rt_futex_wait, .Lfunc_end58-lang_rt_futex_wait
                                        # -- End function
	.globl	lang_rt_futex_wake              # -- Begin function lang_rt_futex_wake
	.p2align	2
	.type	lang_rt_futex_wake,@function
lang_rt_futex_wake:                     # @lang_rt_futex_wake
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a2, a1
	li	a1, 1
	slli	a2, a2, 32
	li	a7, 98
	srli	a2, a2, 32
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end59:
	.size	lang_rt_futex_wake, .Lfunc_end59-lang_rt_futex_wake
                                        # -- End function
	.globl	lang_rt_os_args_count           # -- Begin function lang_rt_os_args_count
	.p2align	2
	.type	lang_rt_os_args_count,@function
lang_rt_os_args_count:                  # @lang_rt_os_args_count
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	sd	zero, 8(sp)
	lui	a0, %hi(.L.str.16)
	addi	a0, a0, %lo(.L.str.16)
	addi	a1, sp, 8
	call	rt_os_read_proc_buf
	beqz	a0, .LBB60_4
# %bb.1:
	ld	a2, 8(sp)
	beqz	a2, .LBB60_4
# %bb.2:
	li	a1, 0
	add	a2, a0, a2
.LBB60_3:                               # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(a0)
	addi	a0, a0, 1
	seqz	a3, a3
	add	a1, a1, a3
	bne	a0, a2, .LBB60_3
	j	.LBB60_5
.LBB60_4:
	li	a1, 0
.LBB60_5:
	mv	a0, a1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end60:
	.size	lang_rt_os_args_count, .Lfunc_end60-lang_rt_os_args_count
                                        # -- End function
	.p2align	2                               # -- Begin function rt_os_read_proc_buf
	.type	rt_os_read_proc_buf,@function
rt_os_read_proc_buf:                    # @rt_os_read_proc_buf
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	mv	s2, a1
	mv	a1, a0
	li	a7, 56
	li	a0, -100
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB61_15
# %bb.1:
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB61_6
# %bb.2:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB61_4
.LBB61_3:                               #   in Loop: Header=BB61_4 Depth=1
	#APP
	#NO_APP
.LBB61_4:                               # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB61_3
# %bb.5:                                #   in Loop: Header=BB61_4 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB61_4
.LBB61_6:
	lui	a0, 64
	lui	s3, 64
	call	rt_alloc_core
	mv	a6, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	a6, .LBB61_13
# %bb.7:
	li	t0, 0
	li	t1, -4
	li	a7, 63
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB61_9
.LBB61_8:                               #   in Loop: Header=BB61_9 Depth=1
	srli	a0, t0, 18
	bnez	a0, .LBB61_12
.LBB61_9:                               # =>This Inner Loop Header: Depth=1
	add	a1, a6, t0
	sub	a2, s3, t0
	mv	a0, s1
	#APP
	ecall
	#NO_APP
	beq	a0, t1, .LBB61_8
# %bb.10:                               #   in Loop: Header=BB61_9 Depth=1
	bltz	a0, .LBB61_14
# %bb.11:                               #   in Loop: Header=BB61_9 Depth=1
	add	t0, a0, t0
	bnez	a0, .LBB61_8
.LBB61_12:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	t0, 0(s2)
	j	.LBB61_16
.LBB61_13:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
	j	.LBB61_16
.LBB61_14:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB61_15:
	li	a6, 0
.LBB61_16:
	mv	a0, a6
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end61:
	.size	rt_os_read_proc_buf, .Lfunc_end61-rt_os_read_proc_buf
                                        # -- End function
	.globl	lang_rt_os_arg                  # -- Begin function lang_rt_os_arg
	.p2align	2
	.type	lang_rt_os_arg,@function
lang_rt_os_arg:                         # @lang_rt_os_arg
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	bltz	a0, .LBB62_12
# %bb.1:
	mv	s1, a0
	sd	zero, 0(sp)
	lui	a0, %hi(.L.str.16)
	addi	a0, a0, %lo(.L.str.16)
	mv	a1, sp
	call	rt_os_read_proc_buf
	beqz	a0, .LBB62_19
# %bb.2:
	ld	a1, 0(sp)
	beqz	s1, .LBB62_25
# %bb.3:
	beqz	a1, .LBB62_7
# %bb.4:
	li	a2, 0
	li	a4, -1
	mv	a5, a0
	li	a3, -1
.LBB62_5:                               # =>This Inner Loop Header: Depth=1
	lbu	a6, 0(a5)
	seqz	a6, a6
	add	a2, a2, a6
	bge	a2, s1, .LBB62_24
# %bb.6:                                #   in Loop: Header=BB62_5 Depth=1
	addi	a3, a3, -1
	add	a6, a1, a3
	addi	a5, a5, 1
	bne	a6, a4, .LBB62_5
.LBB62_7:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB62_42
# %bb.8:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB62_10
.LBB62_9:                               #   in Loop: Header=BB62_10 Depth=1
	#APP
	#NO_APP
.LBB62_10:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB62_9
# %bb.11:                               #   in Loop: Header=BB62_10 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB62_10
	j	.LBB62_42
.LBB62_12:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB62_17
# %bb.13:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB62_15
.LBB62_14:                              #   in Loop: Header=BB62_15 Depth=1
	#APP
	#NO_APP
.LBB62_15:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB62_14
# %bb.16:                               #   in Loop: Header=BB62_15 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB62_15
.LBB62_17:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB62_46
# %bb.18:
	sd	zero, 0(a0)
	sd	zero, 8(a0)
	j	.LBB62_45
.LBB62_19:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB62_42
# %bb.20:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB62_22
.LBB62_21:                              #   in Loop: Header=BB62_22 Depth=1
	#APP
	#NO_APP
.LBB62_22:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB62_21
# %bb.23:                               #   in Loop: Header=BB62_22 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB62_22
	j	.LBB62_42
.LBB62_24:
	neg	s1, a3
.LBB62_25:
	bgeu	s1, a1, .LBB62_37
# %bb.26:
	mv	s2, s1
.LBB62_27:                              # =>This Inner Loop Header: Depth=1
	add	a2, a0, s2
	lbu	a2, 0(a2)
	beqz	a2, .LBB62_30
# %bb.28:                               #   in Loop: Header=BB62_27 Depth=1
	addi	s2, s2, 1
	bne	a1, s2, .LBB62_27
# %bb.29:
	mv	s2, a1
.LBB62_30:
	mv	s3, a0
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB62_35
# %bb.31:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB62_33
.LBB62_32:                              #   in Loop: Header=BB62_33 Depth=1
	#APP
	#NO_APP
.LBB62_33:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB62_32
# %bb.34:                               #   in Loop: Header=BB62_33 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB62_33
.LBB62_35:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB62_46
# %bb.36:
	add	s3, s3, s1
	sub	a1, s2, s1
	sd	s3, 0(a0)
	j	.LBB62_44
.LBB62_37:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB62_42
# %bb.38:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB62_40
.LBB62_39:                              #   in Loop: Header=BB62_40 Depth=1
	#APP
	#NO_APP
.LBB62_40:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB62_39
# %bb.41:                               #   in Loop: Header=BB62_40 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB62_40
.LBB62_42:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB62_46
# %bb.43:
	li	a1, 0
	sd	zero, 0(a0)
.LBB62_44:
	sd	a1, 8(a0)
.LBB62_45:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.LBB62_46:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end62:
	.size	lang_rt_os_arg, .Lfunc_end62-lang_rt_os_arg
                                        # -- End function
	.globl	lang_rt_os_env                  # -- Begin function lang_rt_os_env
	.p2align	2
	.type	lang_rt_os_env,@function
lang_rt_os_env:                         # @lang_rt_os_env
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 48
	addi	a1, sp, 8
	mv	a2, sp
	call	rt_os_env_lookup
	beqz	a0, .LBB63_8
# %bb.1:
	ld	s2, 8(sp)
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	ld	s1, 0(sp)
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB63_6
# %bb.2:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB63_4
.LBB63_3:                               #   in Loop: Header=BB63_4 Depth=1
	#APP
	#NO_APP
.LBB63_4:                               # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB63_3
# %bb.5:                                #   in Loop: Header=BB63_4 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB63_4
.LBB63_6:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB63_16
# %bb.7:
	sd	s2, 0(a0)
	j	.LBB63_15
.LBB63_8:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB63_13
# %bb.9:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB63_11
.LBB63_10:                              #   in Loop: Header=BB63_11 Depth=1
	#APP
	#NO_APP
.LBB63_11:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB63_10
# %bb.12:                               #   in Loop: Header=BB63_11 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB63_11
.LBB63_13:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB63_16
# %bb.14:
	li	s1, 0
	sd	zero, 0(a0)
.LBB63_15:
	sd	s1, 8(a0)
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.LBB63_16:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end63:
	.size	lang_rt_os_env, .Lfunc_end63-lang_rt_os_env
                                        # -- End function
	.p2align	2                               # -- Begin function rt_os_env_lookup
	.type	rt_os_env_lookup,@function
rt_os_env_lookup:                       # @rt_os_env_lookup
# %bb.0:
	sd	zero, 0(a1)
	sd	zero, 0(a2)
	beqz	a0, .LBB64_21
# %bb.1:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	sd	s1, 40(sp)                      # 8-byte Folded Spill
	sd	s2, 32(sp)                      # 8-byte Folded Spill
	sd	s3, 24(sp)                      # 8-byte Folded Spill
	sd	s4, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 64
	mv	s1, a2
	mv	s2, a1
	ld	s4, 0(a0)
	ld	s3, 8(a0)
	sd	zero, 8(sp)
	lui	a0, %hi(.L.str.17)
	addi	a0, a0, %lo(.L.str.17)
	addi	a1, sp, 8
	call	rt_os_read_proc_buf
	beqz	a0, .LBB64_20
# %bb.2:
	ld	a1, 8(sp)
	beqz	a1, .LBB64_19
# %bb.3:
	li	a5, 0
	add	a2, a0, s3
	addi	a3, s3, 1
	li	a4, 61
	j	.LBB64_6
.LBB64_4:                               #   in Loop: Header=BB64_6 Depth=1
	add	a5, a2, a5
	lbu	t1, 0(a5)
	beq	t1, a4, .LBB64_22
.LBB64_5:                               #   in Loop: Header=BB64_6 Depth=1
	seqz	a5, a7
	add	a5, a6, a5
	bgeu	a5, a1, .LBB64_19
.LBB64_6:                               # =>This Loop Header: Depth=1
                                        #     Child Loop BB64_9 Depth 2
                                        #     Child Loop BB64_16 Depth 2
	addi	a6, a5, 1
	mv	t0, a1
	bltu	a6, a1, .LBB64_8
# %bb.7:                                #   in Loop: Header=BB64_6 Depth=1
	mv	t0, a6
.LBB64_8:                               #   in Loop: Header=BB64_6 Depth=1
	sub	t1, t0, a5
	add	t2, a0, a5
	mv	a6, a5
.LBB64_9:                               #   Parent Loop BB64_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lbu	a7, 0(t2)
	beqz	a7, .LBB64_12
# %bb.10:                               #   in Loop: Header=BB64_9 Depth=2
	addi	t1, t1, -1
	addi	a6, a6, 1
	addi	t2, t2, 1
	bnez	t1, .LBB64_9
# %bb.11:                               #   in Loop: Header=BB64_6 Depth=1
	mv	a6, t0
.LBB64_12:                              #   in Loop: Header=BB64_6 Depth=1
	beq	a6, a5, .LBB64_5
# %bb.13:                               #   in Loop: Header=BB64_6 Depth=1
	sub	t0, a6, a5
	bltu	t0, a3, .LBB64_5
# %bb.14:                               #   in Loop: Header=BB64_6 Depth=1
	beqz	s3, .LBB64_4
# %bb.15:                               #   in Loop: Header=BB64_6 Depth=1
	add	t1, a0, a5
	mv	t3, s4
	mv	t2, s3
.LBB64_16:                              #   Parent Loop BB64_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lbu	t4, 0(t1)
	lbu	t5, 0(t3)
	bne	t4, t5, .LBB64_18
# %bb.17:                               #   in Loop: Header=BB64_16 Depth=2
	addi	t2, t2, -1
	addi	t3, t3, 1
	addi	t1, t1, 1
	bnez	t2, .LBB64_16
	j	.LBB64_4
.LBB64_18:                              #   in Loop: Header=BB64_6 Depth=1
	bnez	t2, .LBB64_5
	j	.LBB64_4
.LBB64_19:
	li	a0, 0
.LBB64_20:
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	ld	s1, 40(sp)                      # 8-byte Folded Reload
	ld	s2, 32(sp)                      # 8-byte Folded Reload
	ld	s3, 24(sp)                      # 8-byte Folded Reload
	ld	s4, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 64
.LBB64_21:
	ret
.LBB64_22:
	addi	a5, a5, 1
	not	a0, s3
	sd	a5, 0(s2)
	add	a0, t0, a0
	sd	a0, 0(s1)
	li	a0, 1
	j	.LBB64_20
.Lfunc_end64:
	.size	rt_os_env_lookup, .Lfunc_end64-rt_os_env_lookup
                                        # -- End function
	.globl	lang_rt_os_env_exists           # -- Begin function lang_rt_os_env_exists
	.p2align	2
	.type	lang_rt_os_env_exists,@function
lang_rt_os_env_exists:                  # @lang_rt_os_env_exists
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	addi	a1, sp, 8
	mv	a2, sp
	call	rt_os_env_lookup
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end65:
	.size	lang_rt_os_env_exists, .Lfunc_end65-lang_rt_os_env_exists
                                        # -- End function
	.globl	lang_rt_os_cwd                  # -- Begin function lang_rt_os_cwd
	.p2align	2
	.type	lang_rt_os_cwd,@function
lang_rt_os_cwd:                         # @lang_rt_os_cwd
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s3, %hi(.L_MergedGlobals)
	addi	s3, s3, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s3)
	beqz	a1, .LBB66_5
# %bb.1:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB66_3
.LBB66_2:                               #   in Loop: Header=BB66_3 Depth=1
	#APP
	#NO_APP
.LBB66_3:                               # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB66_2
# %bb.4:                                #   in Loop: Header=BB66_3 Depth=1
	amoswap.w.aq	a2, a0, (s3)
	bnez	a2, .LBB66_3
.LBB66_5:
	lui	a0, 1
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB66_14
# %bb.6:
	lui	a1, 1
	li	a7, 17
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, s1
	#APP
	ecall
	#NO_APP
	blez	a0, .LBB66_19
# %bb.7:
	mv	s2, a0
	li	a0, 1
	amoswap.w.aq	a1, a0, (s3)
	beqz	a1, .LBB66_12
# %bb.8:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB66_10
.LBB66_9:                               #   in Loop: Header=BB66_10 Depth=1
	#APP
	#NO_APP
.LBB66_10:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB66_9
# %bb.11:                               #   in Loop: Header=BB66_10 Depth=1
	amoswap.w.aq	a2, a0, (s3)
	bnez	a2, .LBB66_10
.LBB66_12:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB66_27
# %bb.13:
	addi	s2, s2, -1
	sd	s1, 0(a0)
	j	.LBB66_26
.LBB66_14:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s3)
	beqz	a1, .LBB66_24
# %bb.15:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB66_17
.LBB66_16:                              #   in Loop: Header=BB66_17 Depth=1
	#APP
	#NO_APP
.LBB66_17:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB66_16
# %bb.18:                               #   in Loop: Header=BB66_17 Depth=1
	amoswap.w.aq	a2, a0, (s3)
	bnez	a2, .LBB66_17
	j	.LBB66_24
.LBB66_19:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s3)
	beqz	a1, .LBB66_24
# %bb.20:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB66_22
.LBB66_21:                              #   in Loop: Header=BB66_22 Depth=1
	#APP
	#NO_APP
.LBB66_22:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB66_21
# %bb.23:                               #   in Loop: Header=BB66_22 Depth=1
	amoswap.w.aq	a2, a0, (s3)
	bnez	a2, .LBB66_22
.LBB66_24:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB66_27
# %bb.25:
	li	s2, 0
	sd	zero, 0(a0)
.LBB66_26:
	sd	s2, 8(a0)
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.LBB66_27:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end66:
	.size	lang_rt_os_cwd, .Lfunc_end66-lang_rt_os_cwd
                                        # -- End function
	.globl	lang_rt_os_chdir                # -- Begin function lang_rt_os_chdir
	.p2align	2
	.type	lang_rt_os_chdir,@function
lang_rt_os_chdir:                       # @lang_rt_os_chdir
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	rt_os_cstr_alloc
	li	a7, 49
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end67:
	.size	lang_rt_os_chdir, .Lfunc_end67-lang_rt_os_chdir
                                        # -- End function
	.p2align	2                               # -- Begin function rt_os_cstr_alloc
	.type	rt_os_cstr_alloc,@function
rt_os_cstr_alloc:                       # @rt_os_cstr_alloc
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	beqz	a0, .LBB68_14
# %bb.1:
	mv	s1, a0
	ld	a0, 8(a0)
	addi	a0, a0, 1
	beqz	a0, .LBB68_14
# %bb.2:
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	li	a2, 1
	amoswap.w.aq	a3, a2, (a1)
	beqz	a3, .LBB68_7
# %bb.3:
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB68_5
.LBB68_4:                               #   in Loop: Header=BB68_5 Depth=1
	#APP
	#NO_APP
.LBB68_5:                               # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB68_4
# %bb.6:                                #   in Loop: Header=BB68_5 Depth=1
	amoswap.w.aq	a4, a2, (a1)
	bnez	a4, .LBB68_5
.LBB68_7:
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB68_14
# %bb.8:
	ld	a2, 8(s1)
	beqz	a2, .LBB68_12
# %bb.9:
	ld	a1, 0(s1)
	add	a2, a0, a2
	mv	a3, a0
.LBB68_10:                              # =>This Inner Loop Header: Depth=1
	lbu	a4, 0(a1)
	sb	a4, 0(a3)
	addi	a3, a3, 1
	addi	a1, a1, 1
	bne	a3, a2, .LBB68_10
# %bb.11:
	ld	a1, 8(s1)
	j	.LBB68_13
.LBB68_12:
	li	a1, 0
.LBB68_13:
	add	a1, a0, a1
	sb	zero, 0(a1)
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB68_14:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end68:
	.size	rt_os_cstr_alloc, .Lfunc_end68-rt_os_cstr_alloc
                                        # -- End function
	.globl	lang_rt_os_file_exists          # -- Begin function lang_rt_os_file_exists
	.p2align	2
	.type	lang_rt_os_file_exists,@function
lang_rt_os_file_exists:                 # @lang_rt_os_file_exists
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	rt_os_cstr_alloc
	mv	a1, a0
	li	a7, 48
	li	a0, -100
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	seqz	a0, a0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end69:
	.size	lang_rt_os_file_exists, .Lfunc_end69-lang_rt_os_file_exists
                                        # -- End function
	.globl	lang_rt_os_file_read            # -- Begin function lang_rt_os_file_read
	.p2align	2
	.type	lang_rt_os_file_read,@function
lang_rt_os_file_read:                   # @lang_rt_os_file_read
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 48
	call	rt_os_cstr_alloc
	sd	zero, 8(sp)
	addi	a1, sp, 8
	call	rt_os_read_proc_buf
	beqz	a0, .LBB70_8
# %bb.1:
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	ld	s2, 8(sp)
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB70_6
# %bb.2:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB70_4
.LBB70_3:                               #   in Loop: Header=BB70_4 Depth=1
	#APP
	#NO_APP
.LBB70_4:                               # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB70_3
# %bb.5:                                #   in Loop: Header=BB70_4 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB70_4
.LBB70_6:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB70_16
# %bb.7:
	sd	s1, 0(a0)
	j	.LBB70_15
.LBB70_8:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB70_13
# %bb.9:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB70_11
.LBB70_10:                              #   in Loop: Header=BB70_11 Depth=1
	#APP
	#NO_APP
.LBB70_11:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB70_10
# %bb.12:                               #   in Loop: Header=BB70_11 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB70_11
.LBB70_13:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB70_16
# %bb.14:
	li	s2, 0
	sd	zero, 0(a0)
.LBB70_15:
	sd	s2, 8(a0)
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.LBB70_16:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end70:
	.size	lang_rt_os_file_read, .Lfunc_end70-lang_rt_os_file_read
                                        # -- End function
	.globl	lang_rt_os_file_remove          # -- Begin function lang_rt_os_file_remove
	.p2align	2
	.type	lang_rt_os_file_remove,@function
lang_rt_os_file_remove:                 # @lang_rt_os_file_remove
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	rt_os_cstr_alloc
	mv	a1, a0
	li	a7, 35
	li	a0, -100
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end71:
	.size	lang_rt_os_file_remove, .Lfunc_end71-lang_rt_os_file_remove
                                        # -- End function
	.globl	lang_rt_os_file_write           # -- Begin function lang_rt_os_file_write
	.p2align	2
	.type	lang_rt_os_file_write,@function
lang_rt_os_file_write:                  # @lang_rt_os_file_write
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	s1, a1
	call	rt_os_cstr_alloc
	mv	a1, a0
	li	a2, 577
	li	a3, 420
	li	a7, 56
	li	a0, -100
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a6, a0
	bltz	a0, .LBB72_10
# %bb.1:
	beqz	s1, .LBB72_8
# %bb.2:
	ld	t1, 8(s1)
	beqz	t1, .LBB72_8
# %bb.3:
	li	t0, 0
	ld	t2, 0(s1)
	li	t3, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB72_5
.LBB72_4:                               #   in Loop: Header=BB72_5 Depth=1
	bgeu	t0, t1, .LBB72_9
.LBB72_5:                               # =>This Inner Loop Header: Depth=1
	add	a1, t2, t0
	sub	a2, t1, t0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	beq	a0, t3, .LBB72_4
# %bb.6:                                #   in Loop: Header=BB72_5 Depth=1
	bltz	a0, .LBB72_11
# %bb.7:                                #   in Loop: Header=BB72_5 Depth=1
	add	t0, a0, t0
	bnez	a0, .LBB72_4
	j	.LBB72_9
.LBB72_8:
	li	t0, 0
.LBB72_9:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a6, t0
.LBB72_10:
	mv	a0, a6
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB72_11:
	mv	t0, a0
	j	.LBB72_9
.Lfunc_end72:
	.size	lang_rt_os_file_write, .Lfunc_end72-lang_rt_os_file_write
                                        # -- End function
	.globl	lang_rt_os_file_append          # -- Begin function lang_rt_os_file_append
	.p2align	2
	.type	lang_rt_os_file_append,@function
lang_rt_os_file_append:                 # @lang_rt_os_file_append
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	s1, a1
	call	rt_os_cstr_alloc
	mv	a1, a0
	li	a2, 1089
	li	a3, 420
	li	a7, 56
	li	a0, -100
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a6, a0
	bltz	a0, .LBB73_10
# %bb.1:
	beqz	s1, .LBB73_8
# %bb.2:
	ld	t1, 8(s1)
	beqz	t1, .LBB73_8
# %bb.3:
	li	t0, 0
	ld	t2, 0(s1)
	li	t3, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB73_5
.LBB73_4:                               #   in Loop: Header=BB73_5 Depth=1
	bgeu	t0, t1, .LBB73_9
.LBB73_5:                               # =>This Inner Loop Header: Depth=1
	add	a1, t2, t0
	sub	a2, t1, t0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	beq	a0, t3, .LBB73_4
# %bb.6:                                #   in Loop: Header=BB73_5 Depth=1
	bltz	a0, .LBB73_11
# %bb.7:                                #   in Loop: Header=BB73_5 Depth=1
	add	t0, a0, t0
	bnez	a0, .LBB73_4
	j	.LBB73_9
.LBB73_8:
	li	t0, 0
.LBB73_9:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a6, t0
.LBB73_10:
	mv	a0, a6
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB73_11:
	mv	t0, a0
	j	.LBB73_9
.Lfunc_end73:
	.size	lang_rt_os_file_append, .Lfunc_end73-lang_rt_os_file_append
                                        # -- End function
	.globl	lang_rt_os_file_size            # -- Begin function lang_rt_os_file_size
	.p2align	2
	.type	lang_rt_os_file_size,@function
lang_rt_os_file_size:                   # @lang_rt_os_file_size
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	rt_os_cstr_alloc
	mv	a1, a0
	li	a7, 56
	li	a0, -100
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB74_2
# %bb.1:
	li	a2, 2
	li	a7, 62
	li	a1, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a6, a0
	#APP
	ecall
	#NO_APP
	mv	t0, a0
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, t0
.LBB74_2:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end74:
	.size	lang_rt_os_file_size, .Lfunc_end74-lang_rt_os_file_size
                                        # -- End function
	.globl	lang_rt_os_file_copy            # -- Begin function lang_rt_os_file_copy
	.p2align	2
	.type	lang_rt_os_file_copy,@function
lang_rt_os_file_copy:                   # @lang_rt_os_file_copy
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	s1, a1
	call	rt_os_cstr_alloc
	mv	s2, a0
	mv	a0, s1
	call	rt_os_cstr_alloc
	mv	a6, a0
	li	a7, 56
	li	a0, -100
	mv	a1, s2
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	s2, a0
	bltz	a0, .LBB75_19
# %bb.1:
	li	a2, 577
	li	a3, 420
	li	a7, 56
	li	a0, -100
	mv	a1, a6
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	s1, a0
	bltz	a0, .LBB75_20
# %bb.2:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB75_7
# %bb.3:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB75_5
.LBB75_4:                               #   in Loop: Header=BB75_5 Depth=1
	#APP
	#NO_APP
.LBB75_5:                               # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB75_4
# %bb.6:                                #   in Loop: Header=BB75_5 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB75_5
.LBB75_7:
	lui	a0, 64
	call	rt_alloc_core
	mv	a6, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	a6, .LBB75_21
# %bb.8:
	li	t1, 0
	li	t2, -4
.LBB75_9:                               # =>This Loop Header: Depth=1
                                        #     Child Loop BB75_14 Depth 2
	lui	a2, 64
	li	a7, 63
	mv	a1, a6
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, s2
	#APP
	ecall
	#NO_APP
	beq	a0, t2, .LBB75_9
# %bb.10:                               #   in Loop: Header=BB75_9 Depth=1
	mv	t0, a0
	bltz	a0, .LBB75_24
# %bb.11:                               #   in Loop: Header=BB75_9 Depth=1
	beqz	t0, .LBB75_24
# %bb.12:                               #   in Loop: Header=BB75_9 Depth=1
	li	t3, 0
	j	.LBB75_14
.LBB75_13:                              #   in Loop: Header=BB75_14 Depth=2
	bgeu	t3, t0, .LBB75_18
.LBB75_14:                              #   Parent Loop BB75_9 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	add	a1, a6, t3
	sub	a2, t0, t3
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, s1
	#APP
	ecall
	#NO_APP
	beq	a0, t2, .LBB75_13
# %bb.15:                               #   in Loop: Header=BB75_14 Depth=2
	bltz	a0, .LBB75_22
# %bb.16:                               #   in Loop: Header=BB75_14 Depth=2
	beqz	a0, .LBB75_23
# %bb.17:                               #   in Loop: Header=BB75_14 Depth=2
	add	t3, a0, t3
	j	.LBB75_13
.LBB75_18:                              #   in Loop: Header=BB75_9 Depth=1
	add	t1, t0, t1
	j	.LBB75_9
.LBB75_19:
	mv	s1, s2
	j	.LBB75_31
.LBB75_20:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s2
	li	a5, 0
	#APP
	ecall
	#NO_APP
	j	.LBB75_31
.LBB75_21:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s2
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	s1, -12
	j	.LBB75_31
.LBB75_22:
	mv	t0, a0
	j	.LBB75_24
.LBB75_23:
	li	t0, -5
.LBB75_24:
	li	a1, 0
	li	a2, 0
	mv	a0, s2
	li	a3, 0
	li	a4, 0
	li	a5, 0
	li	a7, 57
	#APP
	ecall
	#NO_APP
	mv	a6, a0
	seqz	a0, t0
	srli	a1, a6, 63
	and	a0, a0, a1
	bnez	a0, .LBB75_26
# %bb.25:
	mv	a6, t0
.LBB75_26:
	li	a1, 0
	li	a2, 0
	mv	a0, s1
	li	a3, 0
	li	a4, 0
	li	a5, 0
	li	a7, 57
	#APP
	ecall
	#NO_APP
	seqz	a1, a6
	srli	a2, a0, 63
	and	a1, a1, a2
	bnez	a1, .LBB75_28
# %bb.27:
	mv	a0, a6
.LBB75_28:
	beqz	a0, .LBB75_30
# %bb.29:
	mv	t1, a0
.LBB75_30:
	mv	s1, t1
.LBB75_31:
	mv	a0, s1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end75:
	.size	lang_rt_os_file_copy, .Lfunc_end75-lang_rt_os_file_copy
                                        # -- End function
	.globl	lang_rt_os_mkdir                # -- Begin function lang_rt_os_mkdir
	.p2align	2
	.type	lang_rt_os_mkdir,@function
lang_rt_os_mkdir:                       # @lang_rt_os_mkdir
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	rt_os_cstr_alloc
	mv	a1, a0
	li	a2, 493
	li	a7, 34
	li	a0, -100
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end76:
	.size	lang_rt_os_mkdir, .Lfunc_end76-lang_rt_os_mkdir
                                        # -- End function
	.globl	lang_rt_os_rmdir                # -- Begin function lang_rt_os_rmdir
	.p2align	2
	.type	lang_rt_os_rmdir,@function
lang_rt_os_rmdir:                       # @lang_rt_os_rmdir
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	rt_os_cstr_alloc
	mv	a1, a0
	li	a2, 512
	li	a7, 35
	li	a0, -100
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end77:
	.size	lang_rt_os_rmdir, .Lfunc_end77-lang_rt_os_rmdir
                                        # -- End function
	.globl	lang_rt_os_rename               # -- Begin function lang_rt_os_rename
	.p2align	2
	.type	lang_rt_os_rename,@function
lang_rt_os_rename:                      # @lang_rt_os_rename
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	s1, a1
	call	rt_os_cstr_alloc
	mv	s2, a0
	mv	a0, s1
	call	rt_os_cstr_alloc
	mv	a3, a0
	li	a2, -100
	li	a7, 276
	li	a0, -100
	mv	a1, s2
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end78:
	.size	lang_rt_os_rename, .Lfunc_end78-lang_rt_os_rename
                                        # -- End function
	.globl	lang_rt_os_dir_exists           # -- Begin function lang_rt_os_dir_exists
	.p2align	2
	.type	lang_rt_os_dir_exists,@function
lang_rt_os_dir_exists:                  # @lang_rt_os_dir_exists
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	call	rt_os_cstr_alloc
	mv	a1, a0
	lui	a2, 144
	li	a7, 56
	li	a0, -100
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB79_2
# %bb.1:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, 1
	j	.LBB79_3
.LBB79_2:
	li	a0, 0
.LBB79_3:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end79:
	.size	lang_rt_os_dir_exists, .Lfunc_end79-lang_rt_os_dir_exists
                                        # -- End function
	.globl	lang_rt_os_wall_time_secs       # -- Begin function lang_rt_os_wall_time_secs
	.p2align	2
	.type	lang_rt_os_wall_time_secs,@function
lang_rt_os_wall_time_secs:              # @lang_rt_os_wall_time_secs
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	sd	zero, 0(sp)
	sd	zero, 8(sp)
	mv	a1, sp
	li	a7, 113
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	li	a0, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB80_2
# %bb.1:
	ld	a0, 0(sp)
.LBB80_2:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end80:
	.size	lang_rt_os_wall_time_secs, .Lfunc_end80-lang_rt_os_wall_time_secs
                                        # -- End function
	.globl	lang_rt_os_wall_time_ns         # -- Begin function lang_rt_os_wall_time_ns
	.p2align	2
	.type	lang_rt_os_wall_time_ns,@function
lang_rt_os_wall_time_ns:                # @lang_rt_os_wall_time_ns
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	sd	zero, 0(sp)
	sd	zero, 8(sp)
	mv	a1, sp
	li	a7, 113
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	li	a0, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB81_2
# %bb.1:
	ld	a0, 0(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 8(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB81_2:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end81:
	.size	lang_rt_os_wall_time_ns, .Lfunc_end81-lang_rt_os_wall_time_ns
                                        # -- End function
	.globl	lang_rt_os_fd_open              # -- Begin function lang_rt_os_fd_open
	.p2align	2
	.type	lang_rt_os_fd_open,@function
lang_rt_os_fd_open:                     # @lang_rt_os_fd_open
# %bb.0:
	li	a2, 63
	bltu	a2, a1, .LBB82_7
# %bb.1:
	andi	a3, a1, 3
	li	a2, 1
	blt	a2, a3, .LBB82_4
# %bb.2:
	lui	a2, 128
	beqz	a3, .LBB82_6
# %bb.3:
	addi	a2, a2, 1
	j	.LBB82_6
.LBB82_4:
	li	a2, 2
	bne	a3, a2, .LBB82_7
# %bb.5:
	lui	a2, 128
	addi	a2, a2, 2
.LBB82_6:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	sltiu	a3, a1, 32
	slli	a4, a1, 4
	slli	a1, a1, 6
	andi	a4, a4, 64
	andi	a1, a1, 1536
	xori	a3, a3, 1
	or	a1, a1, a4
	or	a1, a2, a1
	slli	a3, a3, 7
	or	s1, a1, a3
	call	rt_os_cstr_alloc
	mv	a1, a0
	li	a3, 420
	li	a7, 56
	li	a0, -100
	mv	a2, s1
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB82_7:
	li	a0, -22
	ret
.Lfunc_end82:
	.size	lang_rt_os_fd_open, .Lfunc_end82-lang_rt_os_fd_open
                                        # -- End function
	.globl	lang_rt_os_fd_read              # -- Begin function lang_rt_os_fd_read
	.p2align	2
	.type	lang_rt_os_fd_read,@function
lang_rt_os_fd_read:                     # @lang_rt_os_fd_read
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	mv	s2, a1
	lui	a1, 4096
	addi	a1, a1, 1
	bltu	s2, a1, .LBB83_12
# %bb.1:
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s2)
	beqz	a1, .LBB83_6
# %bb.2:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB83_4
.LBB83_3:                               #   in Loop: Header=BB83_4 Depth=1
	#APP
	#NO_APP
.LBB83_4:                               # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB83_3
# %bb.5:                                #   in Loop: Header=BB83_4 Depth=1
	amoswap.w.aq	a2, a0, (s2)
	bnez	a2, .LBB83_4
.LBB83_6:
	li	a0, 4
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB83_36
# %bb.7:
	li	a0, -22
	li	a1, -1
	sb	a0, 0(s1)
	sb	a1, 1(s1)
	sb	a1, 2(s1)
	sb	a1, 3(s1)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s2)
	beqz	a1, .LBB83_33
# %bb.8:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB83_10
.LBB83_9:                               #   in Loop: Header=BB83_10 Depth=1
	#APP
	#NO_APP
.LBB83_10:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB83_9
# %bb.11:                               #   in Loop: Header=BB83_10 Depth=1
	amoswap.w.aq	a2, a0, (s2)
	bnez	a2, .LBB83_10
	j	.LBB83_33
.LBB83_12:
	mv	s3, a0
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (s4)
	addi	a0, s2, 4
	beqz	a2, .LBB83_17
# %bb.13:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB83_15
.LBB83_14:                              #   in Loop: Header=BB83_15 Depth=1
	#APP
	#NO_APP
.LBB83_15:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB83_14
# %bb.16:                               #   in Loop: Header=BB83_15 Depth=1
	amoswap.w.aq	a3, a1, (s4)
	bnez	a3, .LBB83_15
.LBB83_17:
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB83_36
# %bb.18:
	addi	a1, s1, 4
	li	a6, -4
	li	a7, 63
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB83_19:                              # =>This Inner Loop Header: Depth=1
	mv	a2, s2
	mv	a0, s3
	#APP
	ecall
	#NO_APP
	beq	a0, a6, .LBB83_19
# %bb.20:
	srli	a1, a0, 8
	srli	a2, a0, 16
	srli	a3, a0, 24
	sb	a0, 0(s1)
	sb	a1, 1(s1)
	sb	a2, 2(s1)
	sb	a3, 3(s1)
	bltz	a0, .LBB83_28
# %bb.21:
	mv	s2, a0
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB83_26
# %bb.22:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB83_24
.LBB83_23:                              #   in Loop: Header=BB83_24 Depth=1
	#APP
	#NO_APP
.LBB83_24:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB83_23
# %bb.25:                               #   in Loop: Header=BB83_24 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB83_24
.LBB83_26:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB83_36
# %bb.27:
	addi	s2, s2, 4
	sd	s1, 0(a0)
	j	.LBB83_35
.LBB83_28:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB83_33
# %bb.29:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB83_31
.LBB83_30:                              #   in Loop: Header=BB83_31 Depth=1
	#APP
	#NO_APP
.LBB83_31:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB83_30
# %bb.32:                               #   in Loop: Header=BB83_31 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB83_31
.LBB83_33:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB83_36
# %bb.34:
	sd	s1, 0(a0)
	li	s2, 4
.LBB83_35:
	sd	s2, 8(a0)
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.LBB83_36:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end83:
	.size	lang_rt_os_fd_read, .Lfunc_end83-lang_rt_os_fd_read
                                        # -- End function
	.globl	lang_rt_os_fd_write             # -- Begin function lang_rt_os_fd_write
	.p2align	2
	.type	lang_rt_os_fd_write,@function
lang_rt_os_fd_write:                    # @lang_rt_os_fd_write
# %bb.0:
	beqz	a1, .LBB84_4
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a6, a1
	mv	t0, a0
	li	t1, -4
	li	a7, 64
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB84_2:                               # =>This Inner Loop Header: Depth=1
	ld	a1, 0(a6)
	ld	a2, 8(a6)
	mv	a0, t0
	#APP
	ecall
	#NO_APP
	beq	a0, t1, .LBB84_2
# %bb.3:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB84_4:
	li	a0, -14
	ret
.Lfunc_end84:
	.size	lang_rt_os_fd_write, .Lfunc_end84-lang_rt_os_fd_write
                                        # -- End function
	.globl	lang_rt_os_fd_seek_set          # -- Begin function lang_rt_os_fd_seek_set
	.p2align	2
	.type	lang_rt_os_fd_seek_set,@function
lang_rt_os_fd_seek_set:                 # @lang_rt_os_fd_seek_set
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a6, a0
	li	t0, -4
	li	a7, 62
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB85_1:                               # =>This Inner Loop Header: Depth=1
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	beq	a0, t0, .LBB85_1
# %bb.2:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end85:
	.size	lang_rt_os_fd_seek_set, .Lfunc_end85-lang_rt_os_fd_seek_set
                                        # -- End function
	.globl	lang_rt_os_fd_seek_cur          # -- Begin function lang_rt_os_fd_seek_cur
	.p2align	2
	.type	lang_rt_os_fd_seek_cur,@function
lang_rt_os_fd_seek_cur:                 # @lang_rt_os_fd_seek_cur
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a6, a0
	li	t0, -4
	li	a2, 1
	li	a7, 62
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB86_1:                               # =>This Inner Loop Header: Depth=1
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	beq	a0, t0, .LBB86_1
# %bb.2:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end86:
	.size	lang_rt_os_fd_seek_cur, .Lfunc_end86-lang_rt_os_fd_seek_cur
                                        # -- End function
	.globl	lang_rt_os_fd_seek_end          # -- Begin function lang_rt_os_fd_seek_end
	.p2align	2
	.type	lang_rt_os_fd_seek_end,@function
lang_rt_os_fd_seek_end:                 # @lang_rt_os_fd_seek_end
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a6, a0
	li	t0, -4
	li	a2, 2
	li	a7, 62
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB87_1:                               # =>This Inner Loop Header: Depth=1
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	beq	a0, t0, .LBB87_1
# %bb.2:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end87:
	.size	lang_rt_os_fd_seek_end, .Lfunc_end87-lang_rt_os_fd_seek_end
                                        # -- End function
	.globl	lang_rt_os_fd_close             # -- Begin function lang_rt_os_fd_close
	.p2align	2
	.type	lang_rt_os_fd_close,@function
lang_rt_os_fd_close:                    # @lang_rt_os_fd_close
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end88:
	.size	lang_rt_os_fd_close, .Lfunc_end88-lang_rt_os_fd_close
                                        # -- End function
	.globl	lang_rt_os_fd_stat              # -- Begin function lang_rt_os_fd_stat
	.p2align	2
	.type	lang_rt_os_fd_stat,@function
lang_rt_os_fd_stat:                     # @lang_rt_os_fd_stat
# %bb.0:
	addi	sp, sp, -160
	sd	ra, 152(sp)                     # 8-byte Folded Spill
	sd	s0, 144(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 160
	mv	a1, sp
	addi	a2, sp, 144
.LBB89_1:                               # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a2, .LBB89_1
# %bb.2:
	mv	a1, sp
	li	a7, 80
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a1, a0
	mv	a0, sp
	call	rt_os_stat_emit
	ld	ra, 152(sp)                     # 8-byte Folded Reload
	ld	s0, 144(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 160
	ret
.Lfunc_end89:
	.size	lang_rt_os_fd_stat, .Lfunc_end89-lang_rt_os_fd_stat
                                        # -- End function
	.p2align	2                               # -- Begin function rt_os_stat_emit
	.type	rt_os_stat_emit,@function
rt_os_stat_emit:                        # @rt_os_stat_emit
# %bb.0:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	sd	s1, 40(sp)                      # 8-byte Folded Spill
	sd	s2, 32(sp)                      # 8-byte Folded Spill
	sd	s3, 24(sp)                      # 8-byte Folded Spill
	sd	s4, 16(sp)                      # 8-byte Folded Spill
	sd	s5, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 64
	mv	s3, a1
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (s4)
	mv	s2, a0
	beqz	a2, .LBB90_5
# %bb.1:
	lui	a0, %hi(.L_MergedGlobals)
	j	.LBB90_3
.LBB90_2:                               #   in Loop: Header=BB90_3 Depth=1
	#APP
	#NO_APP
.LBB90_3:                               # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB90_2
# %bb.4:                                #   in Loop: Header=BB90_3 Depth=1
	amoswap.w.aq	a2, a1, (s4)
	bnez	a2, .LBB90_3
.LBB90_5:
	li	a0, 40
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB90_22
# %bb.6:
	sb	zero, 0(s1)
	sb	zero, 1(s1)
	sb	zero, 2(s1)
	sb	zero, 3(s1)
	sb	zero, 4(s1)
	sb	zero, 5(s1)
	sb	zero, 6(s1)
	sb	zero, 7(s1)
	sb	zero, 8(s1)
	sb	zero, 9(s1)
	sb	zero, 10(s1)
	sb	zero, 11(s1)
	sb	zero, 12(s1)
	sb	zero, 13(s1)
	sb	zero, 14(s1)
	sb	zero, 15(s1)
	sb	zero, 16(s1)
	sb	zero, 17(s1)
	sb	zero, 18(s1)
	sb	zero, 19(s1)
	sb	zero, 20(s1)
	sb	zero, 21(s1)
	sb	zero, 22(s1)
	sb	zero, 23(s1)
	sb	zero, 24(s1)
	sb	zero, 25(s1)
	sb	zero, 26(s1)
	sb	zero, 27(s1)
	sb	zero, 28(s1)
	sb	zero, 29(s1)
	sb	zero, 30(s1)
	sb	zero, 31(s1)
	sb	zero, 32(s1)
	sb	zero, 33(s1)
	sb	zero, 34(s1)
	sb	zero, 35(s1)
	sb	zero, 36(s1)
	sb	zero, 37(s1)
	sb	zero, 38(s1)
	sb	zero, 39(s1)
	beqz	s3, .LBB90_12
# %bb.7:
	srli	a0, s3, 8
	srli	a1, s3, 16
	srli	a2, s3, 24
	sb	s3, 0(s1)
	sb	a0, 1(s1)
	sb	a1, 2(s1)
	sb	a2, 3(s1)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB90_20
# %bb.8:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB90_10
.LBB90_9:                               #   in Loop: Header=BB90_10 Depth=1
	#APP
	#NO_APP
.LBB90_10:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB90_9
# %bb.11:                               #   in Loop: Header=BB90_10 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB90_10
	j	.LBB90_20
.LBB90_12:
	lbu	a1, 17(s2)
	lbu	a0, 16(s2)
	srli	a2, a1, 4
	addi	a2, a2, -1
	li	a3, 11
	bltu	a3, a2, .LBB90_14
# %bb.13:
	lui	a3, %hi(.Lswitch.table.rt_os_stat_emit)
	addi	a3, a3, %lo(.Lswitch.table.rt_os_stat_emit)
	add	a2, a3, a2
	lbu	a2, 0(a2)
	j	.LBB90_15
.LBB90_14:
	li	a2, 0
.LBB90_15:
	sb	a2, 4(s1)
	sb	zero, 5(s1)
	sb	zero, 6(s1)
	sb	zero, 7(s1)
	andi	a1, a1, 15
	sb	a0, 8(s1)
	sb	a1, 9(s1)
	sb	zero, 10(s1)
	sb	zero, 11(s1)
	lbu	a0, 24(s2)
	lbu	a1, 25(s2)
	lbu	a2, 26(s2)
	lbu	a3, 27(s2)
	sb	a0, 12(s1)
	sb	a1, 13(s1)
	sb	a2, 14(s1)
	sb	a3, 15(s1)
	lbu	a0, 28(s2)
	lbu	a1, 29(s2)
	lbu	a2, 30(s2)
	lbu	a3, 31(s2)
	sb	a0, 16(s1)
	sb	a1, 17(s1)
	sb	a2, 18(s1)
	sb	a3, 19(s1)
	lbu	a0, 20(s2)
	lbu	a1, 21(s2)
	lbu	a2, 22(s2)
	lbu	a3, 23(s2)
	sb	a0, 20(s1)
	sb	a1, 21(s1)
	sb	a2, 22(s1)
	sb	a3, 23(s1)
	lbu	a3, 49(s2)
	lbu	a5, 50(s2)
	lbu	a0, 89(s2)
	lbu	a1, 88(s2)
	lbu	a6, 48(s2)
	lbu	a7, 51(s2)
	lbu	a2, 90(s2)
	lbu	a4, 91(s2)
	slli	t0, a3, 8
	slli	t1, a0, 8
	slli	t2, a5, 16
	or	t0, t0, a6
	or	t1, t1, a1
	slli	t3, a2, 16
	slli	t4, a7, 24
	or	t2, t4, t2
	slli	t4, a4, 24
	lbu	t5, 52(s2)
	lbu	t6, 53(s2)
	or	t0, t2, t0
	or	t2, t4, t3
	lbu	t3, 92(s2)
	lbu	t4, 93(s2)
	lbu	s3, 54(s2)
	lbu	s5, 55(s2)
	slli	t5, t5, 32
	slli	t6, t6, 40
	or	t1, t2, t1
	or	t2, t5, t6
	lbu	t5, 94(s2)
	lbu	t6, 95(s2)
	slli	t3, t3, 32
	slli	t4, t4, 40
	or	t0, t2, t0
	or	t2, t3, t4
	or	t1, t2, t1
	slli	s3, s3, 48
	slli	t5, t5, 48
	slli	s5, s5, 56
	or	t2, s3, s5
	slli	t6, t6, 56
	or	t2, t2, t0
	or	t3, t5, t6
	or	t3, t3, t1
	sb	a6, 24(s1)
	sb	a3, 25(s1)
	sb	a5, 26(s1)
	sb	a7, 27(s1)
	srli	a3, t0, 32
	srli	a5, t0, 40
	srli	a6, t2, 48
	srli	a7, t2, 56
	sb	a3, 28(s1)
	sb	a5, 29(s1)
	sb	a6, 30(s1)
	sb	a7, 31(s1)
	sb	a1, 32(s1)
	sb	a0, 33(s1)
	sb	a2, 34(s1)
	sb	a4, 35(s1)
	srli	a0, t1, 32
	srli	a1, t1, 40
	srli	a2, t3, 48
	srli	a3, t3, 56
	sb	a0, 36(s1)
	sb	a1, 37(s1)
	sb	a2, 38(s1)
	sb	a3, 39(s1)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB90_20
# %bb.16:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB90_18
.LBB90_17:                              #   in Loop: Header=BB90_18 Depth=1
	#APP
	#NO_APP
.LBB90_18:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB90_17
# %bb.19:                               #   in Loop: Header=BB90_18 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB90_18
.LBB90_20:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB90_22
# %bb.21:
	li	a1, 40
	sd	s1, 0(a0)
	sd	a1, 8(a0)
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	ld	s1, 40(sp)                      # 8-byte Folded Reload
	ld	s2, 32(sp)                      # 8-byte Folded Reload
	ld	s3, 24(sp)                      # 8-byte Folded Reload
	ld	s4, 16(sp)                      # 8-byte Folded Reload
	ld	s5, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 64
	ret
.LBB90_22:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end90:
	.size	rt_os_stat_emit, .Lfunc_end90-rt_os_stat_emit
                                        # -- End function
	.globl	lang_rt_os_stat                 # -- Begin function lang_rt_os_stat
	.p2align	2
	.type	lang_rt_os_stat,@function
lang_rt_os_stat:                        # @lang_rt_os_stat
# %bb.0:
	addi	sp, sp, -160
	sd	ra, 152(sp)                     # 8-byte Folded Spill
	sd	s0, 144(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 160
	mv	a1, sp
	addi	a2, sp, 144
.LBB91_1:                               # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a2, .LBB91_1
# %bb.2:
	call	rt_os_cstr_alloc
	mv	a1, a0
	mv	a2, sp
	li	a7, 79
	li	a0, -100
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a1, a0
	mv	a0, sp
	call	rt_os_stat_emit
	ld	ra, 152(sp)                     # 8-byte Folded Reload
	ld	s0, 144(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 160
	ret
.Lfunc_end91:
	.size	lang_rt_os_stat, .Lfunc_end91-lang_rt_os_stat
                                        # -- End function
	.globl	lang_rt_os_lstat                # -- Begin function lang_rt_os_lstat
	.p2align	2
	.type	lang_rt_os_lstat,@function
lang_rt_os_lstat:                       # @lang_rt_os_lstat
# %bb.0:
	addi	sp, sp, -160
	sd	ra, 152(sp)                     # 8-byte Folded Spill
	sd	s0, 144(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 160
	mv	a1, sp
	addi	a2, sp, 144
.LBB92_1:                               # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a2, .LBB92_1
# %bb.2:
	call	rt_os_cstr_alloc
	mv	a1, a0
	mv	a2, sp
	li	a3, 256
	li	a7, 79
	li	a0, -100
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a1, a0
	mv	a0, sp
	call	rt_os_stat_emit
	ld	ra, 152(sp)                     # 8-byte Folded Reload
	ld	s0, 144(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 160
	ret
.Lfunc_end92:
	.size	lang_rt_os_lstat, .Lfunc_end92-lang_rt_os_lstat
                                        # -- End function
	.globl	lang_rt_os_fd_truncate          # -- Begin function lang_rt_os_fd_truncate
	.p2align	2
	.type	lang_rt_os_fd_truncate,@function
lang_rt_os_fd_truncate:                 # @lang_rt_os_fd_truncate
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a6, a0
	li	t0, -4
	li	a7, 46
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB93_1:                               # =>This Inner Loop Header: Depth=1
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	beq	a0, t0, .LBB93_1
# %bb.2:
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end93:
	.size	lang_rt_os_fd_truncate, .Lfunc_end93-lang_rt_os_fd_truncate
                                        # -- End function
	.globl	lang_rt_os_truncate             # -- Begin function lang_rt_os_truncate
	.p2align	2
	.type	lang_rt_os_truncate,@function
lang_rt_os_truncate:                    # @lang_rt_os_truncate
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	s1, a1
	call	rt_os_cstr_alloc
	mv	a6, a0
	li	t0, -4
	li	a7, 45
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB94_1:                               # =>This Inner Loop Header: Depth=1
	mv	a1, s1
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	beq	a0, t0, .LBB94_1
# %bb.2:
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end94:
	.size	lang_rt_os_truncate, .Lfunc_end94-lang_rt_os_truncate
                                        # -- End function
	.globl	lang_rt_os_chmod                # -- Begin function lang_rt_os_chmod
	.p2align	2
	.type	lang_rt_os_chmod,@function
lang_rt_os_chmod:                       # @lang_rt_os_chmod
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	s1, a1
	call	rt_os_cstr_alloc
	mv	a1, a0
	slli	a2, s1, 32
	li	a7, 53
	srli	a2, a2, 32
	li	a0, -100
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end95:
	.size	lang_rt_os_chmod, .Lfunc_end95-lang_rt_os_chmod
                                        # -- End function
	.globl	lang_rt_os_fchmod               # -- Begin function lang_rt_os_fchmod
	.p2align	2
	.type	lang_rt_os_fchmod,@function
lang_rt_os_fchmod:                      # @lang_rt_os_fchmod
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	slli	a1, a1, 32
	li	a7, 52
	srli	a1, a1, 32
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end96:
	.size	lang_rt_os_fchmod, .Lfunc_end96-lang_rt_os_fchmod
                                        # -- End function
	.globl	lang_rt_os_symlink              # -- Begin function lang_rt_os_symlink
	.p2align	2
	.type	lang_rt_os_symlink,@function
lang_rt_os_symlink:                     # @lang_rt_os_symlink
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	s1, a1
	call	rt_os_cstr_alloc
	mv	s2, a0
	mv	a0, s1
	call	rt_os_cstr_alloc
	li	a1, -100
	li	a7, 36
	mv	a2, a0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, s2
	#APP
	ecall
	#NO_APP
	srai	a1, a0, 63
	and	a0, a0, a1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end97:
	.size	lang_rt_os_symlink, .Lfunc_end97-lang_rt_os_symlink
                                        # -- End function
	.globl	lang_rt_os_readlink             # -- Begin function lang_rt_os_readlink
	.p2align	2
	.type	lang_rt_os_readlink,@function
lang_rt_os_readlink:                    # @lang_rt_os_readlink
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	call	rt_os_cstr_alloc
	lui	s3, %hi(.L_MergedGlobals)
	addi	s3, s3, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (s3)
	mv	s2, a0
	beqz	a2, .LBB98_5
# %bb.1:
	lui	a0, %hi(.L_MergedGlobals)
	j	.LBB98_3
.LBB98_2:                               #   in Loop: Header=BB98_3 Depth=1
	#APP
	#NO_APP
.LBB98_3:                               # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB98_2
# %bb.4:                                #   in Loop: Header=BB98_3 Depth=1
	amoswap.w.aq	a2, a1, (s3)
	bnez	a2, .LBB98_3
.LBB98_5:
	lui	a0, 1
	addi	a0, a0, 4
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB98_24
# %bb.6:
	addi	a2, s1, 4
	li	a6, -4
	lui	a3, 1
	li	a7, 78
	li	a4, 0
	li	a5, 0
.LBB98_7:                               # =>This Inner Loop Header: Depth=1
	li	a0, -100
	mv	a1, s2
	#APP
	ecall
	#NO_APP
	beq	a0, a6, .LBB98_7
# %bb.8:
	srli	a1, a0, 8
	srli	a2, a0, 16
	srli	a3, a0, 24
	sb	a0, 0(s1)
	sb	a1, 1(s1)
	sb	a2, 2(s1)
	sb	a3, 3(s1)
	bltz	a0, .LBB98_16
# %bb.9:
	mv	s2, a0
	li	a0, 1
	amoswap.w.aq	a1, a0, (s3)
	beqz	a1, .LBB98_14
# %bb.10:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB98_12
.LBB98_11:                              #   in Loop: Header=BB98_12 Depth=1
	#APP
	#NO_APP
.LBB98_12:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB98_11
# %bb.13:                               #   in Loop: Header=BB98_12 Depth=1
	amoswap.w.aq	a2, a0, (s3)
	bnez	a2, .LBB98_12
.LBB98_14:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB98_24
# %bb.15:
	addi	s2, s2, 4
	j	.LBB98_23
.LBB98_16:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s3)
	beqz	a1, .LBB98_21
# %bb.17:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB98_19
.LBB98_18:                              #   in Loop: Header=BB98_19 Depth=1
	#APP
	#NO_APP
.LBB98_19:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB98_18
# %bb.20:                               #   in Loop: Header=BB98_19 Depth=1
	amoswap.w.aq	a2, a0, (s3)
	bnez	a2, .LBB98_19
.LBB98_21:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB98_24
# %bb.22:
	li	s2, 4
.LBB98_23:
	sd	s1, 0(a0)
	sd	s2, 8(a0)
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.LBB98_24:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end98:
	.size	lang_rt_os_readlink, .Lfunc_end98-lang_rt_os_readlink
                                        # -- End function
	.globl	lang_rt_os_pipe                 # -- Begin function lang_rt_os_pipe
	.p2align	2
	.type	lang_rt_os_pipe,@function
lang_rt_os_pipe:                        # @lang_rt_os_pipe
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	li	a0, -1
	lui	a1, 128
	li	a7, 59
	sd	a0, 8(sp)
	addi	a0, sp, 8
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB99_2
# %bb.1:
	lw	a0, 8(sp)
	lwu	a1, 12(sp)
	slli	a0, a0, 32
	or	a0, a0, a1
.LBB99_2:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end99:
	.size	lang_rt_os_pipe, .Lfunc_end99-lang_rt_os_pipe
                                        # -- End function
	.globl	lang_rt_os_list_dir             # -- Begin function lang_rt_os_list_dir
	.p2align	2
	.type	lang_rt_os_list_dir,@function
lang_rt_os_list_dir:                    # @lang_rt_os_list_dir
# %bb.0:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	sd	s1, 40(sp)                      # 8-byte Folded Spill
	sd	s2, 32(sp)                      # 8-byte Folded Spill
	sd	s3, 24(sp)                      # 8-byte Folded Spill
	sd	s4, 16(sp)                      # 8-byte Folded Spill
	sd	s5, 8(sp)                       # 8-byte Folded Spill
	sd	s6, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 64
	call	rt_os_cstr_alloc
	li	a3, 0
	mv	a1, a0
	li	a4, 0
	li	a5, 0
	lui	a2, 144
	li	a0, -100
	li	a7, 56
	#APP
	ecall
	#NO_APP
	mv	s2, a0
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a0, a0, (s4)
	bltz	s2, .LBB100_36
# %bb.1:
	beqz	a0, .LBB100_6
# %bb.2:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB100_4
.LBB100_3:                              #   in Loop: Header=BB100_4 Depth=1
	#APP
	#NO_APP
.LBB100_4:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB100_3
# %bb.5:                                #   in Loop: Header=BB100_4 Depth=1
	amoswap.w.aq	a2, a1, (s4)
	bnez	a2, .LBB100_4
.LBB100_6:
	lui	a0, 8
	call	rt_alloc_core
	fence	rw, w
	sw	zero, 0(s4)
	li	a1, 1
	amoswap.w.aq	a2, a1, (s4)
	mv	s3, a0
	beqz	a2, .LBB100_11
# %bb.7:
	lui	a0, %hi(.L_MergedGlobals)
	j	.LBB100_9
.LBB100_8:                              #   in Loop: Header=BB100_9 Depth=1
	#APP
	#NO_APP
.LBB100_9:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB100_8
# %bb.10:                               #   in Loop: Header=BB100_9 Depth=1
	amoswap.w.aq	a2, a1, (s4)
	bnez	a2, .LBB100_9
.LBB100_11:
	lui	a0, 64
	addi	a0, a0, 4
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s3, .LBB100_71
# %bb.12:
	beqz	s1, .LBB100_71
# %bb.13:
	li	s5, 4
	li	a6, -4
	li	t0, 19
	li	t1, 2
	lui	t4, 1048512
	li	t2, 46
	addi	t3, t4, -4
	addi	t4, t4, -5
	li	t5, 1
.LBB100_14:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB100_18 Depth 2
                                        #       Child Loop BB100_23 Depth 3
                                        #       Child Loop BB100_33 Depth 3
	lui	a2, 8
	li	a7, 61
	mv	a1, s3
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, s2
	#APP
	ecall
	#NO_APP
	beq	a0, a6, .LBB100_14
# %bb.15:                               #   in Loop: Header=BB100_14 Depth=1
	bltz	a0, .LBB100_47
# %bb.16:                               #   in Loop: Header=BB100_14 Depth=1
	beqz	a0, .LBB100_48
# %bb.17:                               #   in Loop: Header=BB100_14 Depth=1
	mv	a1, s3
.LBB100_18:                             #   Parent Loop BB100_14 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB100_23 Depth 3
                                        #       Child Loop BB100_33 Depth 3
	li	t6, -5
	bltu	a0, t0, .LBB100_57
# %bb.19:                               #   in Loop: Header=BB100_18 Depth=2
	lbu	a2, 17(a1)
	lbu	a3, 16(a1)
	slli	a2, a2, 8
	or	a2, a2, a3
	bltu	a2, t0, .LBB100_57
# %bb.20:                               #   in Loop: Header=BB100_18 Depth=2
	bltu	a0, a2, .LBB100_57
# %bb.21:                               #   in Loop: Header=BB100_18 Depth=2
	addi	a5, a2, -19
	beqz	a5, .LBB100_57
# %bb.22:                               #   in Loop: Header=BB100_18 Depth=2
	li	a3, 0
	addi	a4, a1, 19
.LBB100_23:                             #   Parent Loop BB100_14 Depth=1
                                        #     Parent Loop BB100_18 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	add	a7, a4, a3
	lbu	a7, 0(a7)
	beqz	a7, .LBB100_25
# %bb.24:                               #   in Loop: Header=BB100_23 Depth=3
	addi	a3, a3, 1
	bltu	a3, a5, .LBB100_23
	j	.LBB100_57
.LBB100_25:                             #   in Loop: Header=BB100_18 Depth=2
	beq	a3, t1, .LBB100_28
# %bb.26:                               #   in Loop: Header=BB100_18 Depth=2
	bne	a3, t5, .LBB100_30
# %bb.27:                               #   in Loop: Header=BB100_18 Depth=2
	lbu	a5, 0(a4)
	bne	a5, t2, .LBB100_30
	j	.LBB100_35
.LBB100_28:                             #   in Loop: Header=BB100_18 Depth=2
	lbu	a5, 0(a4)
	bne	a5, t2, .LBB100_30
# %bb.29:                               #   in Loop: Header=BB100_18 Depth=2
	lbu	a5, 20(a1)
	beq	a5, t2, .LBB100_35
.LBB100_30:                             #   in Loop: Header=BB100_18 Depth=2
	add	a5, s5, a3
	add	a7, a5, t3
	bltu	a7, t4, .LBB100_56
# %bb.31:                               #   in Loop: Header=BB100_18 Depth=2
	add	s5, s1, s5
	beqz	a3, .LBB100_34
# %bb.32:                               #   in Loop: Header=BB100_18 Depth=2
	add	a7, s1, a5
	mv	t6, s5
.LBB100_33:                             #   Parent Loop BB100_14 Depth=1
                                        #     Parent Loop BB100_18 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lbu	s6, 0(a4)
	sb	s6, 0(t6)
	addi	t6, t6, 1
	addi	a4, a4, 1
	bne	t6, a7, .LBB100_33
.LBB100_34:                             #   in Loop: Header=BB100_18 Depth=2
	add	a3, s5, a3
	sb	zero, 0(a3)
	addi	s5, a5, 1
.LBB100_35:                             #   in Loop: Header=BB100_18 Depth=2
	sub	a0, a0, a2
	add	a1, a1, a2
	bnez	a0, .LBB100_18
	j	.LBB100_14
.LBB100_36:
	beqz	a0, .LBB100_41
# %bb.37:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB100_39
.LBB100_38:                             #   in Loop: Header=BB100_39 Depth=1
	#APP
	#NO_APP
.LBB100_39:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB100_38
# %bb.40:                               #   in Loop: Header=BB100_39 Depth=1
	amoswap.w.aq	a2, a1, (s4)
	bnez	a2, .LBB100_39
.LBB100_41:
	li	a0, 4
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB100_71
# %bb.42:
	srli	a0, s2, 8
	srli	a1, s2, 16
	srli	a2, s2, 24
	sb	s2, 0(s1)
	sb	a0, 1(s1)
	sb	a1, 2(s1)
	sb	a2, 3(s1)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB100_63
# %bb.43:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB100_45
.LBB100_44:                             #   in Loop: Header=BB100_45 Depth=1
	#APP
	#NO_APP
.LBB100_45:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB100_44
# %bb.46:                               #   in Loop: Header=BB100_45 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB100_45
	j	.LBB100_63
.LBB100_47:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	t6, a0
	mv	a0, s2
	li	a5, 0
	#APP
	ecall
	#NO_APP
	j	.LBB100_58
.LBB100_48:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, s2
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB100_66
# %bb.49:
	sb	zero, 0(s1)
	sb	zero, 1(s1)
	sb	zero, 2(s1)
	sb	zero, 3(s1)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB100_54
# %bb.50:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB100_52
.LBB100_51:                             #   in Loop: Header=BB100_52 Depth=1
	#APP
	#NO_APP
.LBB100_52:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB100_51
# %bb.53:                               #   in Loop: Header=BB100_52 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB100_52
.LBB100_54:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB100_71
# %bb.55:
	sd	s1, 0(a0)
	j	.LBB100_65
.LBB100_56:
	li	t6, -7
.LBB100_57:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s2
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB100_58:
	srli	a0, t6, 8
	srli	a1, t6, 16
	srli	a2, t6, 24
	sb	t6, 0(s1)
	sb	a0, 1(s1)
	sb	a1, 2(s1)
	sb	a2, 3(s1)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB100_63
# %bb.59:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB100_61
.LBB100_60:                             #   in Loop: Header=BB100_61 Depth=1
	#APP
	#NO_APP
.LBB100_61:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB100_60
# %bb.62:                               #   in Loop: Header=BB100_61 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB100_61
.LBB100_63:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB100_71
# %bb.64:
	sd	s1, 0(a0)
	li	s5, 4
.LBB100_65:
	sd	s5, 8(a0)
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	ld	s1, 40(sp)                      # 8-byte Folded Reload
	ld	s2, 32(sp)                      # 8-byte Folded Reload
	ld	s3, 24(sp)                      # 8-byte Folded Reload
	ld	s4, 16(sp)                      # 8-byte Folded Reload
	ld	s5, 8(sp)                       # 8-byte Folded Reload
	ld	s6, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 64
	ret
.LBB100_66:
	srli	a1, a0, 8
	srli	a2, a0, 16
	srli	a3, a0, 24
	sb	a0, 0(s1)
	sb	a1, 1(s1)
	sb	a2, 2(s1)
	sb	a3, 3(s1)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB100_63
# %bb.67:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB100_69
.LBB100_68:                             #   in Loop: Header=BB100_69 Depth=1
	#APP
	#NO_APP
.LBB100_69:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB100_68
# %bb.70:                               #   in Loop: Header=BB100_69 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB100_69
	j	.LBB100_63
.LBB100_71:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end100:
	.size	lang_rt_os_list_dir, .Lfunc_end100-lang_rt_os_list_dir
                                        # -- End function
	.globl	lang_rt_os_env_raw              # -- Begin function lang_rt_os_env_raw
	.p2align	2
	.type	lang_rt_os_env_raw,@function
lang_rt_os_env_raw:                     # @lang_rt_os_env_raw
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 48
	sd	zero, 8(sp)
	lui	a0, %hi(.L.str.17)
	addi	a0, a0, %lo(.L.str.17)
	addi	a1, sp, 8
	call	rt_os_read_proc_buf
	beqz	a0, .LBB101_8
# %bb.1:
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	ld	s2, 8(sp)
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB101_6
# %bb.2:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB101_4
.LBB101_3:                              #   in Loop: Header=BB101_4 Depth=1
	#APP
	#NO_APP
.LBB101_4:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB101_3
# %bb.5:                                #   in Loop: Header=BB101_4 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB101_4
.LBB101_6:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB101_16
# %bb.7:
	sd	s1, 0(a0)
	j	.LBB101_15
.LBB101_8:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB101_13
# %bb.9:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB101_11
.LBB101_10:                             #   in Loop: Header=BB101_11 Depth=1
	#APP
	#NO_APP
.LBB101_11:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB101_10
# %bb.12:                               #   in Loop: Header=BB101_11 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB101_11
.LBB101_13:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB101_16
# %bb.14:
	li	s2, 0
	sd	zero, 0(a0)
.LBB101_15:
	sd	s2, 8(a0)
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.LBB101_16:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end101:
	.size	lang_rt_os_env_raw, .Lfunc_end101-lang_rt_os_env_raw
                                        # -- End function
	.globl	lang_rt_os_spawn_ex             # -- Begin function lang_rt_os_spawn_ex
	.p2align	2
	.type	lang_rt_os_spawn_ex,@function
lang_rt_os_spawn_ex:                    # @lang_rt_os_spawn_ex
# %bb.0:
	addi	sp, sp, -160
	sd	ra, 152(sp)                     # 8-byte Folded Spill
	sd	s0, 144(sp)                     # 8-byte Folded Spill
	sd	s1, 136(sp)                     # 8-byte Folded Spill
	sd	s2, 128(sp)                     # 8-byte Folded Spill
	sd	s3, 120(sp)                     # 8-byte Folded Spill
	sd	s4, 112(sp)                     # 8-byte Folded Spill
	sd	s5, 104(sp)                     # 8-byte Folded Spill
	sd	s6, 96(sp)                      # 8-byte Folded Spill
	sd	s7, 88(sp)                      # 8-byte Folded Spill
	sd	s8, 80(sp)                      # 8-byte Folded Spill
	sd	s9, 72(sp)                      # 8-byte Folded Spill
	sd	s10, 64(sp)                     # 8-byte Folded Spill
	sd	s11, 56(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 160
	mv	a2, a0
	seqz	a0, a0
	seqz	a3, a1
	or	a3, a0, a3
	li	a0, -22
	bnez	a3, .LBB102_3
# %bb.1:
	ld	s6, 0(a1)
	beqz	s6, .LBB102_3
# %bb.2:
	ld	a1, 8(a1)
	li	a3, 28
	bgeu	a1, a3, .LBB102_4
.LBB102_3:
	ld	ra, 152(sp)                     # 8-byte Folded Reload
	ld	s0, 144(sp)                     # 8-byte Folded Reload
	ld	s1, 136(sp)                     # 8-byte Folded Reload
	ld	s2, 128(sp)                     # 8-byte Folded Reload
	ld	s3, 120(sp)                     # 8-byte Folded Reload
	ld	s4, 112(sp)                     # 8-byte Folded Reload
	ld	s5, 104(sp)                     # 8-byte Folded Reload
	ld	s6, 96(sp)                      # 8-byte Folded Reload
	ld	s7, 88(sp)                      # 8-byte Folded Reload
	ld	s8, 80(sp)                      # 8-byte Folded Reload
	ld	s9, 72(sp)                      # 8-byte Folded Reload
	ld	s10, 64(sp)                     # 8-byte Folded Reload
	ld	s11, 56(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 160
	ret
.LBB102_4:
	lbu	a3, 1(s6)
	lbu	a4, 2(s6)
	lbu	a5, 3(s6)
	lbu	a6, 0(s6)
	slli	a3, a3, 8
	slli	a4, a4, 16
	slliw	s11, a5, 24
	or	a3, a3, a6
	or	a4, a4, s11
	or	s3, a3, a4
	li	a3, -1
	blt	s3, a3, .LBB102_3
# %bb.5:
	lbu	a4, 5(s6)
	lbu	a5, 6(s6)
	lbu	a6, 7(s6)
	lbu	a7, 4(s6)
	slli	a4, a4, 8
	slli	a5, a5, 16
	slliw	s10, a6, 24
	or	a4, a4, a7
	or	a5, a5, s10
	or	s2, a4, a5
	blt	s2, a3, .LBB102_3
# %bb.6:
	lbu	a3, 9(s6)
	lbu	a4, 10(s6)
	lbu	a5, 11(s6)
	lbu	a6, 8(s6)
	slli	a3, a3, 8
	slli	a4, a4, 16
	slliw	s9, a5, 24
	or	a3, a3, a6
	or	a4, a4, s9
	or	t3, a3, a4
	li	a3, -1
	blt	t3, a3, .LBB102_3
# %bb.7:
	lbu	a3, 25(s6)
	lbu	a4, 26(s6)
	lbu	a5, 27(s6)
	lbu	a6, 24(s6)
	slli	a3, a3, 8
	slli	a4, a4, 16
	slliw	a5, a5, 24
	or	a3, a3, a6
	or	a4, a4, a5
	or	s5, a3, a4
	li	a3, 1
	bltu	a3, s5, .LBB102_3
# %bb.8:
	lbu	a3, 13(s6)
	lbu	a4, 14(s6)
	lbu	a5, 15(s6)
	lbu	a6, 12(s6)
	lbu	a7, 21(s6)
	lbu	t0, 22(s6)
	slli	a3, a3, 8
	slli	a4, a4, 16
	slliw	a5, a5, 24
	or	a3, a3, a6
	or	a4, a4, a5
	lbu	a5, 20(s6)
	lbu	a6, 23(s6)
	or	s8, a3, a4
	slli	a7, a7, 8
	slli	t0, t0, 16
	lbu	a3, 17(s6)
	lbu	a4, 16(s6)
	lbu	t1, 18(s6)
	slli	a6, a6, 24
	lbu	t2, 19(s6)
	or	a5, a7, a5
	or	a6, t0, a6
	or	s7, a5, a6
	slli	a3, a3, 8
	or	a3, a3, a4
	slli	t1, t1, 16
	slli	t2, t2, 24
	slli	s1, s8, 32
	or	a4, t1, t2
	srli	s1, s1, 32
	or	s4, a3, a4
	add	a3, s1, s7
	add	a3, a3, s4
	addi	a3, a3, 28
	bne	a3, a1, .LBB102_3
# %bb.9:
	sd	t3, 32(sp)                      # 8-byte Folded Spill
	mv	a0, a2
	call	rt_os_cstr_alloc
	sd	a0, 24(sp)                      # 8-byte Folded Spill
	addi	s6, s6, 28
	beqz	s8, .LBB102_17
# %bb.10:
	mv	a1, s1
	mv	a2, s6
	li	a0, -22
.LBB102_11:                             # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(a2)
	beqz	a3, .LBB102_3
# %bb.12:                               #   in Loop: Header=BB102_11 Depth=1
	addi	a1, a1, -1
	addi	a2, a2, 1
	bnez	a1, .LBB102_11
# %bb.13:
	addi	a0, s1, 1
	call	lang_rt_alloc
	beqz	a0, .LBB102_68
# %bb.14:
	mv	s8, a0
	add	a0, a0, s1
	mv	a1, s6
	mv	a2, s8
.LBB102_15:                             # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(a1)
	sb	a3, 0(a2)
	addi	a2, a2, 1
	addi	a1, a1, 1
	bne	a2, a0, .LBB102_15
# %bb.16:
	sb	zero, 0(a0)
.LBB102_17:
	li	a0, 1
	add	s1, s6, s1
	bne	s5, a0, .LBB102_23
# %bb.18:
	addi	a0, s7, 1
	call	lang_rt_alloc
	beqz	a0, .LBB102_68
# %bb.19:
	mv	s6, a0
	sd	s8, 8(sp)                       # 8-byte Folded Spill
	add	a0, a0, s7
	beqz	s7, .LBB102_22
# %bb.20:
	mv	a1, s1
	mv	a2, s6
.LBB102_21:                             # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(a1)
	sb	a3, 0(a2)
	addi	a2, a2, 1
	addi	a1, a1, 1
	bne	a2, a0, .LBB102_21
.LBB102_22:
	sb	zero, 0(a0)
	mv	a0, s6
	mv	a1, s7
	call	rt_os_validate_env
	mv	s8, s7
	bnez	a0, .LBB102_3
	j	.LBB102_30
.LBB102_23:
	sd	zero, 48(sp)
	lui	a0, %hi(.L.str.17)
	addi	a0, a0, %lo(.L.str.17)
	addi	a1, sp, 48
	call	rt_os_read_proc_buf
	beqz	a0, .LBB102_27
# %bb.24:
	mv	s6, a0
	sd	s8, 8(sp)                       # 8-byte Folded Spill
	ld	s8, 48(sp)
	lui	a0, 64
	addi	a0, a0, -1
	bltu	s8, a0, .LBB102_26
# %bb.25:
	mv	s8, a0
.LBB102_26:
	add	a0, s6, s8
	j	.LBB102_29
.LBB102_27:
	li	a0, 1
	call	lang_rt_alloc
	beqz	a0, .LBB102_68
# %bb.28:
	mv	s6, a0
	sd	s8, 8(sp)                       # 8-byte Folded Spill
	li	s8, 0
.LBB102_29:
	sb	zero, 0(a0)
.LBB102_30:
	sd	s1, 16(sp)                      # 8-byte Folded Spill
	li	s1, 0
	beqz	s8, .LBB102_41
# %bb.31:
	li	a0, 0
.LBB102_32:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB102_35 Depth 2
	add	a1, s6, a0
	lbu	a1, 0(a1)
	bnez	a1, .LBB102_34
# %bb.33:                               #   in Loop: Header=BB102_32 Depth=1
	addi	a0, a0, 1
	bltu	a0, s8, .LBB102_32
	j	.LBB102_41
.LBB102_34:                             #   in Loop: Header=BB102_32 Depth=1
	bgeu	a0, s8, .LBB102_38
.LBB102_35:                             #   Parent Loop BB102_32 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	add	a1, s6, a0
	lbu	a1, 0(a1)
	beqz	a1, .LBB102_39
# %bb.36:                               #   in Loop: Header=BB102_35 Depth=2
	addi	a0, a0, 1
	bne	s8, a0, .LBB102_35
# %bb.37:                               #   in Loop: Header=BB102_32 Depth=1
	li	a1, 0
	mv	a0, s8
	j	.LBB102_40
.LBB102_38:                             #   in Loop: Header=BB102_32 Depth=1
	li	a1, 0
	j	.LBB102_40
.LBB102_39:                             #   in Loop: Header=BB102_32 Depth=1
	li	a1, 1
.LBB102_40:                             #   in Loop: Header=BB102_32 Depth=1
	add	a0, a1, a0
	addi	s1, s1, 1
	bltu	a0, s8, .LBB102_32
.LBB102_41:
	li	a0, 1
	bne	s5, a0, .LBB102_43
# %bb.42:
	mv	a0, s6
	mv	a1, s8
	call	rt_os_validate_env
	bnez	a0, .LBB102_3
.LBB102_43:
	slli	a0, s1, 3
	addi	a0, a0, 8
	call	lang_rt_alloc
	mv	a1, a0
	li	a0, -12
	beqz	a1, .LBB102_3
# %bb.44:
	li	a0, 0
	beqz	s8, .LBB102_55
# %bb.45:
	li	a2, 0
	ld	s1, 16(sp)                      # 8-byte Folded Reload
.LBB102_46:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB102_49 Depth 2
	add	a3, s6, a2
	lbu	a4, 0(a3)
	bnez	a4, .LBB102_48
# %bb.47:                               #   in Loop: Header=BB102_46 Depth=1
	addi	a2, a2, 1
	bltu	a2, s8, .LBB102_46
	j	.LBB102_56
.LBB102_48:                             #   in Loop: Header=BB102_46 Depth=1
	slli	a4, a0, 3
	add	a4, a1, a4
	sd	a3, 0(a4)
	bgeu	a2, s8, .LBB102_52
.LBB102_49:                             #   Parent Loop BB102_46 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	add	a3, s6, a2
	lbu	a3, 0(a3)
	beqz	a3, .LBB102_53
# %bb.50:                               #   in Loop: Header=BB102_49 Depth=2
	addi	a2, a2, 1
	bne	s8, a2, .LBB102_49
# %bb.51:                               #   in Loop: Header=BB102_46 Depth=1
	li	a3, 0
	mv	a2, s8
	j	.LBB102_54
.LBB102_52:                             #   in Loop: Header=BB102_46 Depth=1
	li	a3, 0
	j	.LBB102_54
.LBB102_53:                             #   in Loop: Header=BB102_46 Depth=1
	li	a3, 1
.LBB102_54:                             #   in Loop: Header=BB102_46 Depth=1
	add	a2, a3, a2
	addi	a0, a0, 1
	bltu	a2, s8, .LBB102_46
	j	.LBB102_56
.LBB102_55:
	ld	s1, 16(sp)                      # 8-byte Folded Reload
.LBB102_56:
	slli	a0, a0, 3
	mv	s6, a1
	add	a0, a1, a0
	sd	zero, 0(a0)
	addi	a0, s4, 1
	call	lang_rt_alloc
	beqz	a0, .LBB102_68
# %bb.57:
	add	a2, a0, s4
	beqz	s4, .LBB102_78
# %bb.58:
	add	s7, s1, s7
	mv	a1, a0
.LBB102_59:                             # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(s7)
	sb	a3, 0(a1)
	addi	a1, a1, 1
	addi	s7, s7, 1
	bne	a1, a2, .LBB102_59
# %bb.60:
	li	a1, 0
	sb	zero, 0(a2)
	li	a2, 1
	j	.LBB102_63
.LBB102_61:                             #   in Loop: Header=BB102_63 Depth=1
	mv	a1, a3
.LBB102_62:                             #   in Loop: Header=BB102_63 Depth=1
	seqz	a3, a6
	add	a1, a1, a3
	bgeu	a1, s4, .LBB102_69
.LBB102_63:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB102_66 Depth 2
	addi	a4, a1, 1
	mv	a3, s4
	bltu	a4, s4, .LBB102_65
# %bb.64:                               #   in Loop: Header=BB102_63 Depth=1
	mv	a3, a4
.LBB102_65:                             #   in Loop: Header=BB102_63 Depth=1
	addi	a2, a2, 1
	sub	a4, a3, a1
	add	a5, a0, a1
.LBB102_66:                             #   Parent Loop BB102_63 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lbu	a6, 0(a5)
	beqz	a6, .LBB102_62
# %bb.67:                               #   in Loop: Header=BB102_66 Depth=2
	addi	a4, a4, -1
	addi	a1, a1, 1
	addi	a5, a5, 1
	bnez	a4, .LBB102_66
	j	.LBB102_61
.LBB102_68:
	li	a0, -12
	j	.LBB102_3
.LBB102_69:
	mv	s1, a0
	slli	a0, a2, 3
	addi	a0, a0, 8
	call	lang_rt_alloc
	mv	a2, a0
	li	a0, -12
	beqz	a2, .LBB102_3
# %bb.70:
	li	a1, 0
	ld	a0, 24(sp)                      # 8-byte Folded Reload
	sd	a0, 0(a2)
	li	a0, 1
	mv	a3, s1
	ld	t0, 32(sp)                      # 8-byte Folded Reload
	j	.LBB102_73
.LBB102_71:                             #   in Loop: Header=BB102_73 Depth=1
	mv	a1, a5
.LBB102_72:                             #   in Loop: Header=BB102_73 Depth=1
	seqz	a4, a7
	add	a1, a1, a4
	bgeu	a1, s4, .LBB102_80
.LBB102_73:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB102_76 Depth 2
	add	a4, a3, a1
	slli	a5, a0, 3
	add	a5, a2, a5
	addi	a6, a1, 1
	sd	a4, 0(a5)
	mv	a5, s4
	bltu	a6, s4, .LBB102_75
# %bb.74:                               #   in Loop: Header=BB102_73 Depth=1
	mv	a5, a6
.LBB102_75:                             #   in Loop: Header=BB102_73 Depth=1
	addi	a0, a0, 1
	sub	a6, a5, a1
.LBB102_76:                             #   Parent Loop BB102_73 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lbu	a7, 0(a4)
	beqz	a7, .LBB102_72
# %bb.77:                               #   in Loop: Header=BB102_76 Depth=2
	addi	a6, a6, -1
	addi	a1, a1, 1
	addi	a4, a4, 1
	bnez	a6, .LBB102_76
	j	.LBB102_71
.LBB102_78:
	sb	zero, 0(a2)
	li	a0, 16
	call	lang_rt_alloc
	mv	a2, a0
	li	a0, -12
	beqz	a2, .LBB102_3
# %bb.79:
	ld	a0, 24(sp)                      # 8-byte Folded Reload
	sd	a0, 0(a2)
	li	a0, 1
	ld	t0, 32(sp)                      # 8-byte Folded Reload
.LBB102_80:
	slli	a0, a0, 3
	li	a3, -1
	lui	a1, 128
	mv	a6, a2
	add	a0, a2, a0
	sd	zero, 0(a0)
	sd	a3, 48(sp)
	li	a7, 59
	addi	a0, sp, 48
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB102_3
# %bb.81:
	bltz	s11, .LBB102_84
# %bb.82:
	lw	a0, 48(sp)
	beq	s3, a0, .LBB102_96
# %bb.83:
	lw	a1, 52(sp)
	beq	s3, a1, .LBB102_96
.LBB102_84:
	bltz	s10, .LBB102_87
# %bb.85:
	lw	a0, 48(sp)
	beq	s2, a0, .LBB102_96
# %bb.86:
	lw	a1, 52(sp)
	beq	s2, a1, .LBB102_96
.LBB102_87:
	bltz	s9, .LBB102_90
# %bb.88:
	lw	a0, 48(sp)
	beq	t0, a0, .LBB102_96
# %bb.89:
	lw	a1, 52(sp)
	beq	t0, a1, .LBB102_96
.LBB102_90:
	li	a7, 220
	li	a0, 17
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB102_97
# %bb.91:
	beqz	a0, .LBB102_99
# %bb.92:
	mv	t0, a0
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	lw	a0, 52(sp)
	li	a7, 57
	#APP
	ecall
	#NO_APP
	sw	zero, 40(sp)
	li	a6, -4
	li	a2, 4
	li	a7, 63
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB102_93:                             # =>This Inner Loop Header: Depth=1
	lw	a0, 48(sp)
	addi	a1, sp, 40
	#APP
	ecall
	#NO_APP
	beq	a0, a6, .LBB102_93
# %bb.94:
	lw	a5, 48(sp)
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a6, a0
	mv	a0, a5
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a1, 4
	bne	a6, a1, .LBB102_113
# %bb.95:
	sw	zero, 44(sp)
	addi	a1, sp, 44
	li	a7, 260
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, t0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	lw	a0, 40(sp)
	neg	a0, a0
	j	.LBB102_3
.LBB102_96:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	lw	a0, 52(sp)
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, -9
	j	.LBB102_3
.LBB102_97:
	lw	a5, 48(sp)
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a6, a0
	mv	a0, a5
	li	a5, 0
	#APP
	ecall
	#NO_APP
	lw	a0, 52(sp)
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB102_98:
	mv	a0, a6
	j	.LBB102_3
.LBB102_99:
	li	a1, 22
	lw	a0, 48(sp)
	sw	a1, 44(sp)
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	ld	a0, 8(sp)                       # 8-byte Folded Reload
	beqz	a0, .LBB102_101
# %bb.100:
	li	a7, 49
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB102_110
.LBB102_101:
	blez	s3, .LBB102_103
# %bb.102:
	li	a7, 24
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, s3
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB102_110
.LBB102_103:
	bltz	s10, .LBB102_106
# %bb.104:
	li	a0, 1
	beq	s2, a0, .LBB102_106
# %bb.105:
	li	a1, 1
	li	a7, 24
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, s2
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB102_110
.LBB102_106:
	bltz	s9, .LBB102_109
# %bb.107:
	li	a0, 2
	ld	a1, 32(sp)                      # 8-byte Folded Reload
	beq	a1, a0, .LBB102_109
# %bb.108:
	li	a1, 2
	li	a7, 24
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	ld	a0, 32(sp)                      # 8-byte Folded Reload
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB102_110
.LBB102_109:
	li	a7, 221
	mv	a1, a6
	mv	a2, s6
	li	a3, 0
	li	a4, 0
	li	a5, 0
	ld	a0, 24(sp)                      # 8-byte Folded Reload
	#APP
	ecall
	#NO_APP
	bgez	a0, .LBB102_111
.LBB102_110:
	neg	a0, a0
	sw	a0, 44(sp)
.LBB102_111:
	li	a3, 0
	li	a4, 0
	li	a5, 0
	lw	a0, 52(sp)
	addi	a1, sp, 44
	li	a2, 4
	li	a7, 64
	#APP
	ecall
	#NO_APP
	lw	a0, 52(sp)
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a7, 94
	li	a0, 127
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB102_112:                            # =>This Inner Loop Header: Depth=1
	j	.LBB102_112
.LBB102_113:
	bltz	a6, .LBB102_115
# %bb.114:
	mv	a0, t0
	j	.LBB102_3
.LBB102_115:
	sw	zero, 44(sp)
	addi	a1, sp, 44
	li	a7, 260
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, t0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	j	.LBB102_98
.Lfunc_end102:
	.size	lang_rt_os_spawn_ex, .Lfunc_end102-lang_rt_os_spawn_ex
                                        # -- End function
	.p2align	2                               # -- Begin function rt_os_validate_env
	.type	rt_os_validate_env,@function
rt_os_validate_env:                     # @rt_os_validate_env
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	beqz	a1, .LBB103_16
# %bb.1:
	li	a4, 0
	li	a3, 61
	j	.LBB103_3
.LBB103_2:                              #   in Loop: Header=BB103_3 Depth=1
	addi	a4, a4, 1
	bgeu	a4, a1, .LBB103_16
.LBB103_3:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB103_10 Depth 2
	add	a2, a0, a4
	lbu	a5, 0(a2)
	beqz	a5, .LBB103_2
# %bb.4:                                #   in Loop: Header=BB103_3 Depth=1
	li	a2, -22
	bgeu	a4, a1, .LBB103_17
# %bb.5:                                #   in Loop: Header=BB103_3 Depth=1
	beq	a5, a3, .LBB103_17
# %bb.6:                                #   in Loop: Header=BB103_3 Depth=1
	addi	a4, a4, 1
	beq	a4, a1, .LBB103_17
# %bb.7:                                #   in Loop: Header=BB103_3 Depth=1
	li	a5, 0
	li	a6, -1
	j	.LBB103_10
.LBB103_8:                              #   in Loop: Header=BB103_10 Depth=2
	beqz	a7, .LBB103_14
.LBB103_9:                              #   in Loop: Header=BB103_10 Depth=2
	addi	a4, a4, 1
	addi	a6, a6, -1
	beq	a1, a4, .LBB103_13
.LBB103_10:                             #   Parent Loop BB103_3 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	add	a7, a0, a4
	lbu	a7, 0(a7)
	bne	a7, a3, .LBB103_8
# %bb.11:                               #   in Loop: Header=BB103_10 Depth=2
	beqz	a6, .LBB103_17
# %bb.12:                               #   in Loop: Header=BB103_10 Depth=2
	li	a5, 1
	j	.LBB103_9
.LBB103_13:                             #   in Loop: Header=BB103_3 Depth=1
	li	a6, 0
	mv	a4, a1
	bnez	a5, .LBB103_15
	j	.LBB103_17
.LBB103_14:                             #   in Loop: Header=BB103_3 Depth=1
	li	a6, 1
	beqz	a5, .LBB103_17
.LBB103_15:                             #   in Loop: Header=BB103_3 Depth=1
	add	a4, a6, a4
	bltu	a4, a1, .LBB103_3
.LBB103_16:
	li	a2, 0
.LBB103_17:
	mv	a0, a2
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end103:
	.size	rt_os_validate_env, .Lfunc_end103-rt_os_validate_env
                                        # -- End function
	.globl	lang_rt_os_spawn                # -- Begin function lang_rt_os_spawn
	.p2align	2
	.type	lang_rt_os_spawn,@function
lang_rt_os_spawn:                       # @lang_rt_os_spawn
# %bb.0:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	sd	s1, 40(sp)                      # 8-byte Folded Spill
	sd	s2, 32(sp)                      # 8-byte Folded Spill
	sd	s3, 24(sp)                      # 8-byte Folded Spill
	sd	s4, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 64
	mv	s1, a0
	seqz	a0, a0
	seqz	a2, a1
	or	a2, a0, a2
	li	a0, -22
	bnez	a2, .LBB104_13
# %bb.1:
	ld	s3, 8(a1)
	srli	a2, s3, 32
	bnez	a2, .LBB104_13
# %bb.2:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a2, 1
	amoswap.w.aq	a3, a2, (a0)
	addi	s2, s3, 28
	beqz	a3, .LBB104_7
# %bb.3:
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB104_5
.LBB104_4:                              #   in Loop: Header=BB104_5 Depth=1
	#APP
	#NO_APP
.LBB104_5:                              # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB104_4
# %bb.6:                                #   in Loop: Header=BB104_5 Depth=1
	amoswap.w.aq	a4, a2, (a0)
	bnez	a4, .LBB104_5
.LBB104_7:
	mv	s4, a1
	mv	a0, s2
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB104_12
# %bb.8:
	li	a1, -1
	sb	a1, 0(a0)
	sb	a1, 1(a0)
	sb	a1, 2(a0)
	sb	a1, 3(a0)
	sb	a1, 4(a0)
	sb	a1, 5(a0)
	sb	a1, 6(a0)
	sb	a1, 7(a0)
	sb	a1, 8(a0)
	sb	a1, 9(a0)
	sb	a1, 10(a0)
	sb	a1, 11(a0)
	sb	zero, 12(a0)
	sb	zero, 13(a0)
	sb	zero, 14(a0)
	sb	zero, 15(a0)
	srli	a1, s3, 8
	srli	a2, s3, 16
	srli	a3, s3, 24
	sb	s3, 16(a0)
	sb	a1, 17(a0)
	sb	a2, 18(a0)
	sb	a3, 19(a0)
	sb	zero, 20(a0)
	sb	zero, 21(a0)
	sb	zero, 22(a0)
	sb	zero, 23(a0)
	sb	zero, 24(a0)
	sb	zero, 25(a0)
	sb	zero, 26(a0)
	sb	zero, 27(a0)
	beqz	s3, .LBB104_11
# %bb.9:
	ld	a1, 0(s4)
	addi	a2, a0, 28
	add	s3, a2, s3
.LBB104_10:                             # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(a1)
	sb	a3, 0(a2)
	addi	a2, a2, 1
	addi	a1, a1, 1
	bne	a2, s3, .LBB104_10
.LBB104_11:
	sd	a0, 0(sp)
	sd	s2, 8(sp)
	mv	a1, sp
	mv	a0, s1
	call	lang_rt_os_spawn_ex
	j	.LBB104_13
.LBB104_12:
	li	a0, -12
.LBB104_13:
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	ld	s1, 40(sp)                      # 8-byte Folded Reload
	ld	s2, 32(sp)                      # 8-byte Folded Reload
	ld	s3, 24(sp)                      # 8-byte Folded Reload
	ld	s4, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 64
	ret
.Lfunc_end104:
	.size	lang_rt_os_spawn, .Lfunc_end104-lang_rt_os_spawn
                                        # -- End function
	.globl	lang_rt_os_wait                 # -- Begin function lang_rt_os_wait
	.p2align	2
	.type	lang_rt_os_wait,@function
lang_rt_os_wait:                        # @lang_rt_os_wait
# %bb.0:
	blez	a0, .LBB105_7
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	a6, a0
	sw	zero, 12(sp)
	li	t0, -4
	li	a7, 260
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB105_2:                              # =>This Inner Loop Header: Depth=1
	addi	a1, sp, 12
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	beq	a0, t0, .LBB105_2
# %bb.3:
	bltz	a0, .LBB105_10
# %bb.4:
	lw	a1, 12(sp)
	andi	a0, a1, 127
	beqz	a0, .LBB105_8
# %bb.5:
	li	a1, 127
	bne	a0, a1, .LBB105_9
# %bb.6:
	li	a0, 255
	j	.LBB105_10
.LBB105_7:
	li	a0, -22
	ret
.LBB105_8:
	slli	a0, a1, 48
	srli	a0, a0, 56
	j	.LBB105_10
.LBB105_9:
	addiw	a0, a0, 128
.LBB105_10:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end105:
	.size	lang_rt_os_wait, .Lfunc_end105-lang_rt_os_wait
                                        # -- End function
	.globl	lang_rt_atomic_load_i8          # -- Begin function lang_rt_atomic_load_i8
	.p2align	2
	.type	lang_rt_atomic_load_i8,@function
lang_rt_atomic_load_i8:                 # @lang_rt_atomic_load_i8
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a2, 4
	beq	a1, a2, .LBB106_4
# %bb.1:
	li	a2, 1
	beq	a1, a2, .LBB106_5
# %bb.2:
	bnez	a1, .LBB106_7
# %bb.3:
	lb	a0, 0(a0)
	j	.LBB106_6
.LBB106_4:
	fence	rw, rw
.LBB106_5:
	lb	a0, 0(a0)
	fence	r, rw
.LBB106_6:
	zext.b	a0, a0
	j	.LBB106_8
.LBB106_7:
	li	a0, -22
.LBB106_8:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end106:
	.size	lang_rt_atomic_load_i8, .Lfunc_end106-lang_rt_atomic_load_i8
                                        # -- End function
	.globl	lang_rt_atomic_store_i8         # -- Begin function lang_rt_atomic_store_i8
	.p2align	2
	.type	lang_rt_atomic_store_i8,@function
lang_rt_atomic_store_i8:                # @lang_rt_atomic_store_i8
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a4, 4
	mv	a3, a0
	beq	a2, a4, .LBB107_5
# %bb.1:
	li	a0, 2
	beq	a2, a0, .LBB107_4
# %bb.2:
	bnez	a2, .LBB107_6
# %bb.3:
	li	a0, 0
	sb	a1, 0(a3)
	j	.LBB107_7
.LBB107_4:
	li	a0, 0
	fence	rw, w
	sb	a1, 0(a3)
	j	.LBB107_7
.LBB107_5:
	li	a0, 0
	fence	rw, w
	sb	a1, 0(a3)
	fence	rw, rw
	j	.LBB107_7
.LBB107_6:
	li	a0, -22
.LBB107_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end107:
	.size	lang_rt_atomic_store_i8, .Lfunc_end107-lang_rt_atomic_store_i8
                                        # -- End function
	.globl	lang_rt_atomic_cas_i8           # -- Begin function lang_rt_atomic_cas_i8
	.p2align	2
	.type	lang_rt_atomic_cas_i8,@function
lang_rt_atomic_cas_i8:                  # @lang_rt_atomic_cas_i8
# %bb.0:
	li	a4, 4
	bltu	a4, a3, .LBB108_8
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	slli	a3, a3, 2
	lui	a4, %hi(.LJTI108_0)
	addi	a4, a4, %lo(.LJTI108_0)
	add	a3, a4, a3
	lw	a3, 0(a3)
	jr	a3
.LBB108_2:
	slli	a3, a0, 3
	li	a4, 255
	andi	a0, a0, -4
	sllw	a4, a4, a3
	zext.b	a1, a1
	zext.b	a2, a2
	sllw	a1, a1, a3
	sllw	a2, a2, a3
.LBB108_9:                              # =>This Inner Loop Header: Depth=1
	lr.w	a5, (a0)
	and	a6, a5, a4
	bne	a6, a1, .LBB108_11
# %bb.10:                               #   in Loop: Header=BB108_9 Depth=1
	xor	a6, a5, a2
	and	a6, a6, a4
	xor	a6, a5, a6
	sc.w	a6, a6, (a0)
	bnez	a6, .LBB108_9
.LBB108_11:
	j	.LBB108_7
.LBB108_3:
	slli	a3, a0, 3
	li	a4, 255
	andi	a0, a0, -4
	sllw	a4, a4, a3
	zext.b	a1, a1
	zext.b	a2, a2
	sllw	a1, a1, a3
	sllw	a2, a2, a3
.LBB108_12:                             # =>This Inner Loop Header: Depth=1
	lr.w.aqrl	a5, (a0)
	and	a6, a5, a4
	bne	a6, a1, .LBB108_14
# %bb.13:                               #   in Loop: Header=BB108_12 Depth=1
	xor	a6, a5, a2
	and	a6, a6, a4
	xor	a6, a5, a6
	sc.w.rl	a6, a6, (a0)
	bnez	a6, .LBB108_12
.LBB108_14:
	j	.LBB108_7
.LBB108_4:
	slli	a3, a0, 3
	li	a4, 255
	andi	a0, a0, -4
	sllw	a4, a4, a3
	zext.b	a1, a1
	zext.b	a2, a2
	sllw	a1, a1, a3
	sllw	a2, a2, a3
.LBB108_15:                             # =>This Inner Loop Header: Depth=1
	lr.w	a5, (a0)
	and	a6, a5, a4
	bne	a6, a1, .LBB108_17
# %bb.16:                               #   in Loop: Header=BB108_15 Depth=1
	xor	a6, a5, a2
	and	a6, a6, a4
	xor	a6, a5, a6
	sc.w.rl	a6, a6, (a0)
	bnez	a6, .LBB108_15
.LBB108_17:
	j	.LBB108_7
.LBB108_5:
	slli	a3, a0, 3
	li	a4, 255
	andi	a0, a0, -4
	sllw	a4, a4, a3
	zext.b	a1, a1
	zext.b	a2, a2
	sllw	a1, a1, a3
	sllw	a2, a2, a3
.LBB108_18:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a5, (a0)
	and	a6, a5, a4
	bne	a6, a1, .LBB108_20
# %bb.19:                               #   in Loop: Header=BB108_18 Depth=1
	xor	a6, a5, a2
	and	a6, a6, a4
	xor	a6, a5, a6
	sc.w.rl	a6, a6, (a0)
	bnez	a6, .LBB108_18
.LBB108_20:
	j	.LBB108_7
.LBB108_6:
	slli	a3, a0, 3
	li	a4, 255
	andi	a0, a0, -4
	sllw	a4, a4, a3
	zext.b	a1, a1
	zext.b	a2, a2
	sllw	a1, a1, a3
	sllw	a2, a2, a3
.LBB108_21:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a5, (a0)
	and	a6, a5, a4
	bne	a6, a1, .LBB108_23
# %bb.22:                               #   in Loop: Header=BB108_21 Depth=1
	xor	a6, a5, a2
	and	a6, a6, a4
	xor	a6, a5, a6
	sc.w	a6, a6, (a0)
	bnez	a6, .LBB108_21
.LBB108_23:
.LBB108_7:
	srlw	a0, a5, a3
	zext.b	a0, a0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB108_8:
	li	a0, -22
	ret
.Lfunc_end108:
	.size	lang_rt_atomic_cas_i8, .Lfunc_end108-lang_rt_atomic_cas_i8
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI108_0:
	.word	.LBB108_2
	.word	.LBB108_6
	.word	.LBB108_4
	.word	.LBB108_5
	.word	.LBB108_3
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_add_i8     # -- Begin function lang_rt_atomic_fetch_add_i8
	.p2align	2
	.type	lang_rt_atomic_fetch_add_i8,@function
lang_rt_atomic_fetch_add_i8:            # @lang_rt_atomic_fetch_add_i8
# %bb.0:
	li	a3, 4
	bltu	a3, a2, .LBB109_8
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI109_0)
	addi	a3, a3, %lo(.LJTI109_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB109_2:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB109_9:                              # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	add	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB109_9
# %bb.10:
	j	.LBB109_7
.LBB109_3:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB109_11:                             # =>This Inner Loop Header: Depth=1
	lr.w.aqrl	a4, (a2)
	add	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB109_11
# %bb.12:
	j	.LBB109_7
.LBB109_4:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB109_13:                             # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	add	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB109_13
# %bb.14:
	j	.LBB109_7
.LBB109_5:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB109_15:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	add	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB109_15
# %bb.16:
	j	.LBB109_7
.LBB109_6:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB109_17:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	add	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB109_17
# %bb.18:
.LBB109_7:
	srlw	a0, a4, a0
	zext.b	a0, a0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB109_8:
	li	a0, -22
	ret
.Lfunc_end109:
	.size	lang_rt_atomic_fetch_add_i8, .Lfunc_end109-lang_rt_atomic_fetch_add_i8
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI109_0:
	.word	.LBB109_2
	.word	.LBB109_6
	.word	.LBB109_4
	.word	.LBB109_5
	.word	.LBB109_3
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_sub_i8     # -- Begin function lang_rt_atomic_fetch_sub_i8
	.p2align	2
	.type	lang_rt_atomic_fetch_sub_i8,@function
lang_rt_atomic_fetch_sub_i8:            # @lang_rt_atomic_fetch_sub_i8
# %bb.0:
	li	a3, 4
	bltu	a3, a2, .LBB110_8
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI110_0)
	addi	a3, a3, %lo(.LJTI110_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB110_2:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB110_9:                              # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	sub	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB110_9
# %bb.10:
	j	.LBB110_7
.LBB110_3:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB110_11:                             # =>This Inner Loop Header: Depth=1
	lr.w.aqrl	a4, (a2)
	sub	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB110_11
# %bb.12:
	j	.LBB110_7
.LBB110_4:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB110_13:                             # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	sub	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB110_13
# %bb.14:
	j	.LBB110_7
.LBB110_5:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB110_15:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	sub	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB110_15
# %bb.16:
	j	.LBB110_7
.LBB110_6:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB110_17:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	sub	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB110_17
# %bb.18:
.LBB110_7:
	srlw	a0, a4, a0
	zext.b	a0, a0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB110_8:
	li	a0, -22
	ret
.Lfunc_end110:
	.size	lang_rt_atomic_fetch_sub_i8, .Lfunc_end110-lang_rt_atomic_fetch_sub_i8
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI110_0:
	.word	.LBB110_2
	.word	.LBB110_6
	.word	.LBB110_4
	.word	.LBB110_5
	.word	.LBB110_3
                                        # -- End function
	.text
	.globl	lang_rt_atomic_swap_i8          # -- Begin function lang_rt_atomic_swap_i8
	.p2align	2
	.type	lang_rt_atomic_swap_i8,@function
lang_rt_atomic_swap_i8:                 # @lang_rt_atomic_swap_i8
# %bb.0:
	li	a3, 4
	bltu	a3, a2, .LBB111_8
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI111_0)
	addi	a3, a3, %lo(.LJTI111_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB111_2:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB111_9:                              # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	mv	a5, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB111_9
# %bb.10:
	j	.LBB111_7
.LBB111_3:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB111_11:                             # =>This Inner Loop Header: Depth=1
	lr.w.aqrl	a4, (a2)
	mv	a5, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB111_11
# %bb.12:
	j	.LBB111_7
.LBB111_4:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB111_13:                             # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	mv	a5, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB111_13
# %bb.14:
	j	.LBB111_7
.LBB111_5:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB111_15:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	mv	a5, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB111_15
# %bb.16:
	j	.LBB111_7
.LBB111_6:
	andi	a2, a0, -4
	slli	a0, a0, 3
	li	a3, 255
	zext.b	a1, a1
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB111_17:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	mv	a5, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB111_17
# %bb.18:
.LBB111_7:
	srlw	a0, a4, a0
	zext.b	a0, a0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB111_8:
	li	a0, -22
	ret
.Lfunc_end111:
	.size	lang_rt_atomic_swap_i8, .Lfunc_end111-lang_rt_atomic_swap_i8
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI111_0:
	.word	.LBB111_2
	.word	.LBB111_6
	.word	.LBB111_4
	.word	.LBB111_5
	.word	.LBB111_3
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_and_i8     # -- Begin function lang_rt_atomic_fetch_and_i8
	.p2align	2
	.type	lang_rt_atomic_fetch_and_i8,@function
lang_rt_atomic_fetch_and_i8:            # @lang_rt_atomic_fetch_and_i8
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB112_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI112_0)
	addi	a3, a3, %lo(.LJTI112_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB112_2:
	slli	a2, a0, 3
	li	a3, 255
	sllw	a3, a3, a2
	zext.b	a1, a1
	not	a3, a3
	sllw	a1, a1, a2
	andi	a0, a0, -4
	or	a1, a1, a3
	amoand.w.aqrl	a0, a1, (a0)
	j	.LBB112_6
.LBB112_3:
	slli	a2, a0, 3
	li	a3, 255
	sllw	a3, a3, a2
	zext.b	a1, a1
	not	a3, a3
	sllw	a1, a1, a2
	andi	a0, a0, -4
	or	a1, a1, a3
	amoand.w.rl	a0, a1, (a0)
	j	.LBB112_6
.LBB112_4:
	slli	a2, a0, 3
	li	a3, 255
	sllw	a3, a3, a2
	zext.b	a1, a1
	not	a3, a3
	sllw	a1, a1, a2
	andi	a0, a0, -4
	or	a1, a1, a3
	amoand.w	a0, a1, (a0)
	j	.LBB112_6
.LBB112_5:
	slli	a2, a0, 3
	li	a3, 255
	sllw	a3, a3, a2
	zext.b	a1, a1
	not	a3, a3
	sllw	a1, a1, a2
	andi	a0, a0, -4
	or	a1, a1, a3
	amoand.w.aq	a0, a1, (a0)
.LBB112_6:
	srlw	a0, a0, a2
	zext.b	a0, a0
.LBB112_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB112_8:
	li	a0, -22
	j	.LBB112_7
.Lfunc_end112:
	.size	lang_rt_atomic_fetch_and_i8, .Lfunc_end112-lang_rt_atomic_fetch_and_i8
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI112_0:
	.word	.LBB112_4
	.word	.LBB112_5
	.word	.LBB112_3
	.word	.LBB112_2
	.word	.LBB112_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_or_i8      # -- Begin function lang_rt_atomic_fetch_or_i8
	.p2align	2
	.type	lang_rt_atomic_fetch_or_i8,@function
lang_rt_atomic_fetch_or_i8:             # @lang_rt_atomic_fetch_or_i8
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB113_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI113_0)
	addi	a3, a3, %lo(.LJTI113_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB113_2:
	slli	a2, a0, 3
	zext.b	a1, a1
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoor.w.aqrl	a0, a1, (a0)
	j	.LBB113_6
.LBB113_3:
	slli	a2, a0, 3
	zext.b	a1, a1
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoor.w.rl	a0, a1, (a0)
	j	.LBB113_6
.LBB113_4:
	slli	a2, a0, 3
	zext.b	a1, a1
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoor.w	a0, a1, (a0)
	j	.LBB113_6
.LBB113_5:
	slli	a2, a0, 3
	zext.b	a1, a1
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoor.w.aq	a0, a1, (a0)
.LBB113_6:
	srlw	a0, a0, a2
	zext.b	a0, a0
.LBB113_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB113_8:
	li	a0, -22
	j	.LBB113_7
.Lfunc_end113:
	.size	lang_rt_atomic_fetch_or_i8, .Lfunc_end113-lang_rt_atomic_fetch_or_i8
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI113_0:
	.word	.LBB113_4
	.word	.LBB113_5
	.word	.LBB113_3
	.word	.LBB113_2
	.word	.LBB113_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_xor_i8     # -- Begin function lang_rt_atomic_fetch_xor_i8
	.p2align	2
	.type	lang_rt_atomic_fetch_xor_i8,@function
lang_rt_atomic_fetch_xor_i8:            # @lang_rt_atomic_fetch_xor_i8
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB114_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI114_0)
	addi	a3, a3, %lo(.LJTI114_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB114_2:
	slli	a2, a0, 3
	zext.b	a1, a1
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoxor.w.aqrl	a0, a1, (a0)
	j	.LBB114_6
.LBB114_3:
	slli	a2, a0, 3
	zext.b	a1, a1
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoxor.w.rl	a0, a1, (a0)
	j	.LBB114_6
.LBB114_4:
	slli	a2, a0, 3
	zext.b	a1, a1
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoxor.w	a0, a1, (a0)
	j	.LBB114_6
.LBB114_5:
	slli	a2, a0, 3
	zext.b	a1, a1
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoxor.w.aq	a0, a1, (a0)
.LBB114_6:
	srlw	a0, a0, a2
	zext.b	a0, a0
.LBB114_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB114_8:
	li	a0, -22
	j	.LBB114_7
.Lfunc_end114:
	.size	lang_rt_atomic_fetch_xor_i8, .Lfunc_end114-lang_rt_atomic_fetch_xor_i8
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI114_0:
	.word	.LBB114_4
	.word	.LBB114_5
	.word	.LBB114_3
	.word	.LBB114_2
	.word	.LBB114_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_load_i16         # -- Begin function lang_rt_atomic_load_i16
	.p2align	2
	.type	lang_rt_atomic_load_i16,@function
lang_rt_atomic_load_i16:                # @lang_rt_atomic_load_i16
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a2, 4
	beq	a1, a2, .LBB115_4
# %bb.1:
	li	a2, 1
	beq	a1, a2, .LBB115_5
# %bb.2:
	bnez	a1, .LBB115_7
# %bb.3:
	lh	a0, 0(a0)
	j	.LBB115_6
.LBB115_4:
	fence	rw, rw
.LBB115_5:
	lh	a0, 0(a0)
	fence	r, rw
.LBB115_6:
	slli	a0, a0, 48
	srli	a0, a0, 48
	j	.LBB115_8
.LBB115_7:
	li	a0, -22
.LBB115_8:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end115:
	.size	lang_rt_atomic_load_i16, .Lfunc_end115-lang_rt_atomic_load_i16
                                        # -- End function
	.globl	lang_rt_atomic_store_i16        # -- Begin function lang_rt_atomic_store_i16
	.p2align	2
	.type	lang_rt_atomic_store_i16,@function
lang_rt_atomic_store_i16:               # @lang_rt_atomic_store_i16
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a4, 4
	mv	a3, a0
	beq	a2, a4, .LBB116_5
# %bb.1:
	li	a0, 2
	beq	a2, a0, .LBB116_4
# %bb.2:
	bnez	a2, .LBB116_6
# %bb.3:
	li	a0, 0
	sh	a1, 0(a3)
	j	.LBB116_7
.LBB116_4:
	li	a0, 0
	fence	rw, w
	sh	a1, 0(a3)
	j	.LBB116_7
.LBB116_5:
	li	a0, 0
	fence	rw, w
	sh	a1, 0(a3)
	fence	rw, rw
	j	.LBB116_7
.LBB116_6:
	li	a0, -22
.LBB116_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end116:
	.size	lang_rt_atomic_store_i16, .Lfunc_end116-lang_rt_atomic_store_i16
                                        # -- End function
	.globl	lang_rt_atomic_cas_i16          # -- Begin function lang_rt_atomic_cas_i16
	.p2align	2
	.type	lang_rt_atomic_cas_i16,@function
lang_rt_atomic_cas_i16:                 # @lang_rt_atomic_cas_i16
# %bb.0:
	li	a4, 4
	bltu	a4, a3, .LBB117_8
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	slli	a3, a3, 2
	lui	a4, %hi(.LJTI117_0)
	addi	a4, a4, %lo(.LJTI117_0)
	add	a3, a4, a3
	lw	a3, 0(a3)
	jr	a3
.LBB117_2:
	lui	a3, 16
	slli	a4, a0, 3
	addi	a3, a3, -1
	andi	a0, a0, -4
	sllw	a5, a3, a4
	and	a1, a1, a3
	and	a2, a2, a3
	sllw	a1, a1, a4
	sllw	a2, a2, a4
.LBB117_9:                              # =>This Inner Loop Header: Depth=1
	lr.w	a3, (a0)
	and	a6, a3, a5
	bne	a6, a1, .LBB117_11
# %bb.10:                               #   in Loop: Header=BB117_9 Depth=1
	xor	a6, a3, a2
	and	a6, a6, a5
	xor	a6, a3, a6
	sc.w	a6, a6, (a0)
	bnez	a6, .LBB117_9
.LBB117_11:
	j	.LBB117_7
.LBB117_3:
	lui	a3, 16
	slli	a4, a0, 3
	addi	a3, a3, -1
	andi	a0, a0, -4
	sllw	a5, a3, a4
	and	a1, a1, a3
	and	a2, a2, a3
	sllw	a1, a1, a4
	sllw	a2, a2, a4
.LBB117_12:                             # =>This Inner Loop Header: Depth=1
	lr.w.aqrl	a3, (a0)
	and	a6, a3, a5
	bne	a6, a1, .LBB117_14
# %bb.13:                               #   in Loop: Header=BB117_12 Depth=1
	xor	a6, a3, a2
	and	a6, a6, a5
	xor	a6, a3, a6
	sc.w.rl	a6, a6, (a0)
	bnez	a6, .LBB117_12
.LBB117_14:
	j	.LBB117_7
.LBB117_4:
	lui	a3, 16
	slli	a4, a0, 3
	addi	a3, a3, -1
	andi	a0, a0, -4
	sllw	a5, a3, a4
	and	a1, a1, a3
	and	a2, a2, a3
	sllw	a1, a1, a4
	sllw	a2, a2, a4
.LBB117_15:                             # =>This Inner Loop Header: Depth=1
	lr.w	a3, (a0)
	and	a6, a3, a5
	bne	a6, a1, .LBB117_17
# %bb.16:                               #   in Loop: Header=BB117_15 Depth=1
	xor	a6, a3, a2
	and	a6, a6, a5
	xor	a6, a3, a6
	sc.w.rl	a6, a6, (a0)
	bnez	a6, .LBB117_15
.LBB117_17:
	j	.LBB117_7
.LBB117_5:
	lui	a3, 16
	slli	a4, a0, 3
	addi	a3, a3, -1
	andi	a0, a0, -4
	sllw	a5, a3, a4
	and	a1, a1, a3
	and	a2, a2, a3
	sllw	a1, a1, a4
	sllw	a2, a2, a4
.LBB117_18:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a3, (a0)
	and	a6, a3, a5
	bne	a6, a1, .LBB117_20
# %bb.19:                               #   in Loop: Header=BB117_18 Depth=1
	xor	a6, a3, a2
	and	a6, a6, a5
	xor	a6, a3, a6
	sc.w.rl	a6, a6, (a0)
	bnez	a6, .LBB117_18
.LBB117_20:
	j	.LBB117_7
.LBB117_6:
	lui	a3, 16
	slli	a4, a0, 3
	addi	a3, a3, -1
	andi	a0, a0, -4
	sllw	a5, a3, a4
	and	a1, a1, a3
	and	a2, a2, a3
	sllw	a1, a1, a4
	sllw	a2, a2, a4
.LBB117_21:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a3, (a0)
	and	a6, a3, a5
	bne	a6, a1, .LBB117_23
# %bb.22:                               #   in Loop: Header=BB117_21 Depth=1
	xor	a6, a3, a2
	and	a6, a6, a5
	xor	a6, a3, a6
	sc.w	a6, a6, (a0)
	bnez	a6, .LBB117_21
.LBB117_23:
.LBB117_7:
	srlw	a0, a3, a4
	slli	a0, a0, 48
	srli	a0, a0, 48
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB117_8:
	li	a0, -22
	ret
.Lfunc_end117:
	.size	lang_rt_atomic_cas_i16, .Lfunc_end117-lang_rt_atomic_cas_i16
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI117_0:
	.word	.LBB117_2
	.word	.LBB117_6
	.word	.LBB117_4
	.word	.LBB117_5
	.word	.LBB117_3
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_add_i16    # -- Begin function lang_rt_atomic_fetch_add_i16
	.p2align	2
	.type	lang_rt_atomic_fetch_add_i16,@function
lang_rt_atomic_fetch_add_i16:           # @lang_rt_atomic_fetch_add_i16
# %bb.0:
	li	a3, 4
	bltu	a3, a2, .LBB118_8
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI118_0)
	addi	a3, a3, %lo(.LJTI118_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB118_2:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB118_9:                              # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	add	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB118_9
# %bb.10:
	j	.LBB118_7
.LBB118_3:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB118_11:                             # =>This Inner Loop Header: Depth=1
	lr.w.aqrl	a4, (a2)
	add	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB118_11
# %bb.12:
	j	.LBB118_7
.LBB118_4:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB118_13:                             # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	add	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB118_13
# %bb.14:
	j	.LBB118_7
.LBB118_5:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB118_15:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	add	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB118_15
# %bb.16:
	j	.LBB118_7
.LBB118_6:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB118_17:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	add	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB118_17
# %bb.18:
.LBB118_7:
	srlw	a0, a4, a0
	slli	a0, a0, 48
	srli	a0, a0, 48
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB118_8:
	li	a0, -22
	ret
.Lfunc_end118:
	.size	lang_rt_atomic_fetch_add_i16, .Lfunc_end118-lang_rt_atomic_fetch_add_i16
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI118_0:
	.word	.LBB118_2
	.word	.LBB118_6
	.word	.LBB118_4
	.word	.LBB118_5
	.word	.LBB118_3
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_sub_i16    # -- Begin function lang_rt_atomic_fetch_sub_i16
	.p2align	2
	.type	lang_rt_atomic_fetch_sub_i16,@function
lang_rt_atomic_fetch_sub_i16:           # @lang_rt_atomic_fetch_sub_i16
# %bb.0:
	li	a3, 4
	bltu	a3, a2, .LBB119_8
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI119_0)
	addi	a3, a3, %lo(.LJTI119_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB119_2:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB119_9:                              # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	sub	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB119_9
# %bb.10:
	j	.LBB119_7
.LBB119_3:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB119_11:                             # =>This Inner Loop Header: Depth=1
	lr.w.aqrl	a4, (a2)
	sub	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB119_11
# %bb.12:
	j	.LBB119_7
.LBB119_4:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB119_13:                             # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	sub	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB119_13
# %bb.14:
	j	.LBB119_7
.LBB119_5:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB119_15:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	sub	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB119_15
# %bb.16:
	j	.LBB119_7
.LBB119_6:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB119_17:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	sub	a5, a4, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB119_17
# %bb.18:
.LBB119_7:
	srlw	a0, a4, a0
	slli	a0, a0, 48
	srli	a0, a0, 48
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB119_8:
	li	a0, -22
	ret
.Lfunc_end119:
	.size	lang_rt_atomic_fetch_sub_i16, .Lfunc_end119-lang_rt_atomic_fetch_sub_i16
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI119_0:
	.word	.LBB119_2
	.word	.LBB119_6
	.word	.LBB119_4
	.word	.LBB119_5
	.word	.LBB119_3
                                        # -- End function
	.text
	.globl	lang_rt_atomic_swap_i16         # -- Begin function lang_rt_atomic_swap_i16
	.p2align	2
	.type	lang_rt_atomic_swap_i16,@function
lang_rt_atomic_swap_i16:                # @lang_rt_atomic_swap_i16
# %bb.0:
	li	a3, 4
	bltu	a3, a2, .LBB120_8
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI120_0)
	addi	a3, a3, %lo(.LJTI120_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB120_2:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB120_9:                              # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	mv	a5, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB120_9
# %bb.10:
	j	.LBB120_7
.LBB120_3:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB120_11:                             # =>This Inner Loop Header: Depth=1
	lr.w.aqrl	a4, (a2)
	mv	a5, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB120_11
# %bb.12:
	j	.LBB120_7
.LBB120_4:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB120_13:                             # =>This Inner Loop Header: Depth=1
	lr.w	a4, (a2)
	mv	a5, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB120_13
# %bb.14:
	j	.LBB120_7
.LBB120_5:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB120_15:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	mv	a5, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w.rl	a5, a5, (a2)
	bnez	a5, .LBB120_15
# %bb.16:
	j	.LBB120_7
.LBB120_6:
	andi	a2, a0, -4
	slli	a0, a0, 3
	lui	a3, 16
	slli	a1, a1, 48
	addi	a3, a3, -1
	srli	a1, a1, 48
	sllw	a3, a3, a0
	sllw	a1, a1, a0
.LBB120_17:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a4, (a2)
	mv	a5, a1
	xor	a5, a4, a5
	and	a5, a5, a3
	xor	a5, a4, a5
	sc.w	a5, a5, (a2)
	bnez	a5, .LBB120_17
# %bb.18:
.LBB120_7:
	srlw	a0, a4, a0
	slli	a0, a0, 48
	srli	a0, a0, 48
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB120_8:
	li	a0, -22
	ret
.Lfunc_end120:
	.size	lang_rt_atomic_swap_i16, .Lfunc_end120-lang_rt_atomic_swap_i16
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI120_0:
	.word	.LBB120_2
	.word	.LBB120_6
	.word	.LBB120_4
	.word	.LBB120_5
	.word	.LBB120_3
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_and_i16    # -- Begin function lang_rt_atomic_fetch_and_i16
	.p2align	2
	.type	lang_rt_atomic_fetch_and_i16,@function
lang_rt_atomic_fetch_and_i16:           # @lang_rt_atomic_fetch_and_i16
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB121_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI121_0)
	addi	a3, a3, %lo(.LJTI121_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB121_2:
	slli	a2, a0, 3
	lui	a3, 16
	addi	a3, a3, -1
	slli	a1, a1, 48
	sllw	a3, a3, a2
	srli	a1, a1, 48
	not	a3, a3
	sllw	a1, a1, a2
	andi	a0, a0, -4
	or	a1, a1, a3
	amoand.w.aqrl	a0, a1, (a0)
	j	.LBB121_6
.LBB121_3:
	slli	a2, a0, 3
	lui	a3, 16
	addi	a3, a3, -1
	slli	a1, a1, 48
	sllw	a3, a3, a2
	srli	a1, a1, 48
	not	a3, a3
	sllw	a1, a1, a2
	andi	a0, a0, -4
	or	a1, a1, a3
	amoand.w.rl	a0, a1, (a0)
	j	.LBB121_6
.LBB121_4:
	slli	a2, a0, 3
	lui	a3, 16
	addi	a3, a3, -1
	slli	a1, a1, 48
	sllw	a3, a3, a2
	srli	a1, a1, 48
	not	a3, a3
	sllw	a1, a1, a2
	andi	a0, a0, -4
	or	a1, a1, a3
	amoand.w	a0, a1, (a0)
	j	.LBB121_6
.LBB121_5:
	slli	a2, a0, 3
	lui	a3, 16
	addi	a3, a3, -1
	slli	a1, a1, 48
	sllw	a3, a3, a2
	srli	a1, a1, 48
	not	a3, a3
	sllw	a1, a1, a2
	andi	a0, a0, -4
	or	a1, a1, a3
	amoand.w.aq	a0, a1, (a0)
.LBB121_6:
	srlw	a0, a0, a2
	slli	a0, a0, 48
	srli	a0, a0, 48
.LBB121_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB121_8:
	li	a0, -22
	j	.LBB121_7
.Lfunc_end121:
	.size	lang_rt_atomic_fetch_and_i16, .Lfunc_end121-lang_rt_atomic_fetch_and_i16
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI121_0:
	.word	.LBB121_4
	.word	.LBB121_5
	.word	.LBB121_3
	.word	.LBB121_2
	.word	.LBB121_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_or_i16     # -- Begin function lang_rt_atomic_fetch_or_i16
	.p2align	2
	.type	lang_rt_atomic_fetch_or_i16,@function
lang_rt_atomic_fetch_or_i16:            # @lang_rt_atomic_fetch_or_i16
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB122_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI122_0)
	addi	a3, a3, %lo(.LJTI122_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB122_2:
	slli	a1, a1, 48
	slli	a2, a0, 3
	srli	a1, a1, 48
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoor.w.aqrl	a0, a1, (a0)
	j	.LBB122_6
.LBB122_3:
	slli	a1, a1, 48
	slli	a2, a0, 3
	srli	a1, a1, 48
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoor.w.rl	a0, a1, (a0)
	j	.LBB122_6
.LBB122_4:
	slli	a1, a1, 48
	slli	a2, a0, 3
	srli	a1, a1, 48
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoor.w	a0, a1, (a0)
	j	.LBB122_6
.LBB122_5:
	slli	a1, a1, 48
	slli	a2, a0, 3
	srli	a1, a1, 48
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoor.w.aq	a0, a1, (a0)
.LBB122_6:
	srlw	a0, a0, a2
	slli	a0, a0, 48
	srli	a0, a0, 48
.LBB122_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB122_8:
	li	a0, -22
	j	.LBB122_7
.Lfunc_end122:
	.size	lang_rt_atomic_fetch_or_i16, .Lfunc_end122-lang_rt_atomic_fetch_or_i16
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI122_0:
	.word	.LBB122_4
	.word	.LBB122_5
	.word	.LBB122_3
	.word	.LBB122_2
	.word	.LBB122_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_xor_i16    # -- Begin function lang_rt_atomic_fetch_xor_i16
	.p2align	2
	.type	lang_rt_atomic_fetch_xor_i16,@function
lang_rt_atomic_fetch_xor_i16:           # @lang_rt_atomic_fetch_xor_i16
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB123_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI123_0)
	addi	a3, a3, %lo(.LJTI123_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB123_2:
	slli	a1, a1, 48
	slli	a2, a0, 3
	srli	a1, a1, 48
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoxor.w.aqrl	a0, a1, (a0)
	j	.LBB123_6
.LBB123_3:
	slli	a1, a1, 48
	slli	a2, a0, 3
	srli	a1, a1, 48
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoxor.w.rl	a0, a1, (a0)
	j	.LBB123_6
.LBB123_4:
	slli	a1, a1, 48
	slli	a2, a0, 3
	srli	a1, a1, 48
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoxor.w	a0, a1, (a0)
	j	.LBB123_6
.LBB123_5:
	slli	a1, a1, 48
	slli	a2, a0, 3
	srli	a1, a1, 48
	andi	a0, a0, -4
	sllw	a1, a1, a2
	amoxor.w.aq	a0, a1, (a0)
.LBB123_6:
	srlw	a0, a0, a2
	slli	a0, a0, 48
	srli	a0, a0, 48
.LBB123_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB123_8:
	li	a0, -22
	j	.LBB123_7
.Lfunc_end123:
	.size	lang_rt_atomic_fetch_xor_i16, .Lfunc_end123-lang_rt_atomic_fetch_xor_i16
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI123_0:
	.word	.LBB123_4
	.word	.LBB123_5
	.word	.LBB123_3
	.word	.LBB123_2
	.word	.LBB123_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_load_i32         # -- Begin function lang_rt_atomic_load_i32
	.p2align	2
	.type	lang_rt_atomic_load_i32,@function
lang_rt_atomic_load_i32:                # @lang_rt_atomic_load_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a2, 4
	beq	a1, a2, .LBB124_4
# %bb.1:
	li	a2, 1
	beq	a1, a2, .LBB124_5
# %bb.2:
	bnez	a1, .LBB124_7
# %bb.3:
	lw	a0, 0(a0)
	j	.LBB124_6
.LBB124_4:
	fence	rw, rw
.LBB124_5:
	lw	a0, 0(a0)
	fence	r, rw
.LBB124_6:
	slli	a0, a0, 32
	srli	a0, a0, 32
	j	.LBB124_8
.LBB124_7:
	li	a0, -22
.LBB124_8:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end124:
	.size	lang_rt_atomic_load_i32, .Lfunc_end124-lang_rt_atomic_load_i32
                                        # -- End function
	.globl	lang_rt_atomic_store_i32        # -- Begin function lang_rt_atomic_store_i32
	.p2align	2
	.type	lang_rt_atomic_store_i32,@function
lang_rt_atomic_store_i32:               # @lang_rt_atomic_store_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a4, 4
	mv	a3, a0
	beq	a2, a4, .LBB125_5
# %bb.1:
	li	a0, 2
	beq	a2, a0, .LBB125_4
# %bb.2:
	bnez	a2, .LBB125_6
# %bb.3:
	li	a0, 0
	sw	a1, 0(a3)
	j	.LBB125_7
.LBB125_4:
	li	a0, 0
	fence	rw, w
	sw	a1, 0(a3)
	j	.LBB125_7
.LBB125_5:
	li	a0, 0
	fence	rw, w
	sw	a1, 0(a3)
	fence	rw, rw
	j	.LBB125_7
.LBB125_6:
	li	a0, -22
.LBB125_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end125:
	.size	lang_rt_atomic_store_i32, .Lfunc_end125-lang_rt_atomic_store_i32
                                        # -- End function
	.globl	lang_rt_atomic_cas_i32          # -- Begin function lang_rt_atomic_cas_i32
	.p2align	2
	.type	lang_rt_atomic_cas_i32,@function
lang_rt_atomic_cas_i32:                 # @lang_rt_atomic_cas_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a4, 4
	bltu	a4, a3, .LBB126_9
# %bb.1:
	slli	a3, a3, 2
	lui	a4, %hi(.LJTI126_0)
	addi	a4, a4, %lo(.LJTI126_0)
	add	a3, a4, a3
	lw	a3, 0(a3)
	jr	a3
.LBB126_2:
	sext.w	a3, a1
.LBB126_10:                             # =>This Inner Loop Header: Depth=1
	lr.w	a1, (a0)
	bne	a1, a3, .LBB126_12
# %bb.11:                               #   in Loop: Header=BB126_10 Depth=1
	sc.w	a4, a2, (a0)
	bnez	a4, .LBB126_10
.LBB126_12:
	j	.LBB126_7
.LBB126_3:
	sext.w	a3, a1
.LBB126_13:                             # =>This Inner Loop Header: Depth=1
	lr.w.aqrl	a1, (a0)
	bne	a1, a3, .LBB126_15
# %bb.14:                               #   in Loop: Header=BB126_13 Depth=1
	sc.w.rl	a4, a2, (a0)
	bnez	a4, .LBB126_13
.LBB126_15:
	j	.LBB126_7
.LBB126_4:
	sext.w	a3, a1
.LBB126_16:                             # =>This Inner Loop Header: Depth=1
	lr.w	a1, (a0)
	bne	a1, a3, .LBB126_18
# %bb.17:                               #   in Loop: Header=BB126_16 Depth=1
	sc.w.rl	a4, a2, (a0)
	bnez	a4, .LBB126_16
.LBB126_18:
	j	.LBB126_7
.LBB126_5:
	sext.w	a3, a1
.LBB126_19:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a1, (a0)
	bne	a1, a3, .LBB126_21
# %bb.20:                               #   in Loop: Header=BB126_19 Depth=1
	sc.w.rl	a4, a2, (a0)
	bnez	a4, .LBB126_19
.LBB126_21:
	j	.LBB126_7
.LBB126_6:
	sext.w	a3, a1
.LBB126_22:                             # =>This Inner Loop Header: Depth=1
	lr.w.aq	a1, (a0)
	bne	a1, a3, .LBB126_24
# %bb.23:                               #   in Loop: Header=BB126_22 Depth=1
	sc.w	a4, a2, (a0)
	bnez	a4, .LBB126_22
.LBB126_24:
.LBB126_7:
	slli	a0, a1, 32
	srli	a0, a0, 32
.LBB126_8:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB126_9:
	li	a0, -22
	j	.LBB126_8
.Lfunc_end126:
	.size	lang_rt_atomic_cas_i32, .Lfunc_end126-lang_rt_atomic_cas_i32
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI126_0:
	.word	.LBB126_2
	.word	.LBB126_6
	.word	.LBB126_4
	.word	.LBB126_5
	.word	.LBB126_3
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_add_i32    # -- Begin function lang_rt_atomic_fetch_add_i32
	.p2align	2
	.type	lang_rt_atomic_fetch_add_i32,@function
lang_rt_atomic_fetch_add_i32:           # @lang_rt_atomic_fetch_add_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB127_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI127_0)
	addi	a3, a3, %lo(.LJTI127_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB127_2:
	amoadd.w.aqrl	a0, a1, (a0)
	j	.LBB127_6
.LBB127_3:
	amoadd.w.rl	a0, a1, (a0)
	j	.LBB127_6
.LBB127_4:
	amoadd.w	a0, a1, (a0)
	j	.LBB127_6
.LBB127_5:
	amoadd.w.aq	a0, a1, (a0)
.LBB127_6:
	slli	a0, a0, 32
	srli	a0, a0, 32
.LBB127_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB127_8:
	li	a0, -22
	j	.LBB127_7
.Lfunc_end127:
	.size	lang_rt_atomic_fetch_add_i32, .Lfunc_end127-lang_rt_atomic_fetch_add_i32
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI127_0:
	.word	.LBB127_4
	.word	.LBB127_5
	.word	.LBB127_3
	.word	.LBB127_2
	.word	.LBB127_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_sub_i32    # -- Begin function lang_rt_atomic_fetch_sub_i32
	.p2align	2
	.type	lang_rt_atomic_fetch_sub_i32,@function
lang_rt_atomic_fetch_sub_i32:           # @lang_rt_atomic_fetch_sub_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB128_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI128_0)
	addi	a3, a3, %lo(.LJTI128_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB128_2:
	neg	a1, a1
	amoadd.w.aqrl	a0, a1, (a0)
	j	.LBB128_6
.LBB128_3:
	neg	a1, a1
	amoadd.w.rl	a0, a1, (a0)
	j	.LBB128_6
.LBB128_4:
	neg	a1, a1
	amoadd.w	a0, a1, (a0)
	j	.LBB128_6
.LBB128_5:
	neg	a1, a1
	amoadd.w.aq	a0, a1, (a0)
.LBB128_6:
	slli	a0, a0, 32
	srli	a0, a0, 32
.LBB128_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB128_8:
	li	a0, -22
	j	.LBB128_7
.Lfunc_end128:
	.size	lang_rt_atomic_fetch_sub_i32, .Lfunc_end128-lang_rt_atomic_fetch_sub_i32
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI128_0:
	.word	.LBB128_4
	.word	.LBB128_5
	.word	.LBB128_3
	.word	.LBB128_2
	.word	.LBB128_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_swap_i32         # -- Begin function lang_rt_atomic_swap_i32
	.p2align	2
	.type	lang_rt_atomic_swap_i32,@function
lang_rt_atomic_swap_i32:                # @lang_rt_atomic_swap_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB129_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI129_0)
	addi	a3, a3, %lo(.LJTI129_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB129_2:
	amoswap.w.aqrl	a0, a1, (a0)
	j	.LBB129_6
.LBB129_3:
	amoswap.w.rl	a0, a1, (a0)
	j	.LBB129_6
.LBB129_4:
	amoswap.w	a0, a1, (a0)
	j	.LBB129_6
.LBB129_5:
	amoswap.w.aq	a0, a1, (a0)
.LBB129_6:
	slli	a0, a0, 32
	srli	a0, a0, 32
.LBB129_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB129_8:
	li	a0, -22
	j	.LBB129_7
.Lfunc_end129:
	.size	lang_rt_atomic_swap_i32, .Lfunc_end129-lang_rt_atomic_swap_i32
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI129_0:
	.word	.LBB129_4
	.word	.LBB129_5
	.word	.LBB129_3
	.word	.LBB129_2
	.word	.LBB129_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_and_i32    # -- Begin function lang_rt_atomic_fetch_and_i32
	.p2align	2
	.type	lang_rt_atomic_fetch_and_i32,@function
lang_rt_atomic_fetch_and_i32:           # @lang_rt_atomic_fetch_and_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB130_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI130_0)
	addi	a3, a3, %lo(.LJTI130_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB130_2:
	amoand.w.aqrl	a0, a1, (a0)
	j	.LBB130_6
.LBB130_3:
	amoand.w.rl	a0, a1, (a0)
	j	.LBB130_6
.LBB130_4:
	amoand.w	a0, a1, (a0)
	j	.LBB130_6
.LBB130_5:
	amoand.w.aq	a0, a1, (a0)
.LBB130_6:
	slli	a0, a0, 32
	srli	a0, a0, 32
.LBB130_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB130_8:
	li	a0, -22
	j	.LBB130_7
.Lfunc_end130:
	.size	lang_rt_atomic_fetch_and_i32, .Lfunc_end130-lang_rt_atomic_fetch_and_i32
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI130_0:
	.word	.LBB130_4
	.word	.LBB130_5
	.word	.LBB130_3
	.word	.LBB130_2
	.word	.LBB130_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_or_i32     # -- Begin function lang_rt_atomic_fetch_or_i32
	.p2align	2
	.type	lang_rt_atomic_fetch_or_i32,@function
lang_rt_atomic_fetch_or_i32:            # @lang_rt_atomic_fetch_or_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB131_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI131_0)
	addi	a3, a3, %lo(.LJTI131_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB131_2:
	amoor.w.aqrl	a0, a1, (a0)
	j	.LBB131_6
.LBB131_3:
	amoor.w.rl	a0, a1, (a0)
	j	.LBB131_6
.LBB131_4:
	amoor.w	a0, a1, (a0)
	j	.LBB131_6
.LBB131_5:
	amoor.w.aq	a0, a1, (a0)
.LBB131_6:
	slli	a0, a0, 32
	srli	a0, a0, 32
.LBB131_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB131_8:
	li	a0, -22
	j	.LBB131_7
.Lfunc_end131:
	.size	lang_rt_atomic_fetch_or_i32, .Lfunc_end131-lang_rt_atomic_fetch_or_i32
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI131_0:
	.word	.LBB131_4
	.word	.LBB131_5
	.word	.LBB131_3
	.word	.LBB131_2
	.word	.LBB131_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_xor_i32    # -- Begin function lang_rt_atomic_fetch_xor_i32
	.p2align	2
	.type	lang_rt_atomic_fetch_xor_i32,@function
lang_rt_atomic_fetch_xor_i32:           # @lang_rt_atomic_fetch_xor_i32
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB132_8
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI132_0)
	addi	a3, a3, %lo(.LJTI132_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB132_2:
	amoxor.w.aqrl	a0, a1, (a0)
	j	.LBB132_6
.LBB132_3:
	amoxor.w.rl	a0, a1, (a0)
	j	.LBB132_6
.LBB132_4:
	amoxor.w	a0, a1, (a0)
	j	.LBB132_6
.LBB132_5:
	amoxor.w.aq	a0, a1, (a0)
.LBB132_6:
	slli	a0, a0, 32
	srli	a0, a0, 32
.LBB132_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB132_8:
	li	a0, -22
	j	.LBB132_7
.Lfunc_end132:
	.size	lang_rt_atomic_fetch_xor_i32, .Lfunc_end132-lang_rt_atomic_fetch_xor_i32
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI132_0:
	.word	.LBB132_4
	.word	.LBB132_5
	.word	.LBB132_3
	.word	.LBB132_2
	.word	.LBB132_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_load_i64         # -- Begin function lang_rt_atomic_load_i64
	.p2align	2
	.type	lang_rt_atomic_load_i64,@function
lang_rt_atomic_load_i64:                # @lang_rt_atomic_load_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a2, 4
	beq	a1, a2, .LBB133_4
# %bb.1:
	li	a2, 1
	beq	a1, a2, .LBB133_5
# %bb.2:
	bnez	a1, .LBB133_6
# %bb.3:
	ld	a0, 0(a0)
	j	.LBB133_7
.LBB133_4:
	fence	rw, rw
.LBB133_5:
	ld	a0, 0(a0)
	fence	r, rw
	j	.LBB133_7
.LBB133_6:
	li	a0, -22
.LBB133_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end133:
	.size	lang_rt_atomic_load_i64, .Lfunc_end133-lang_rt_atomic_load_i64
                                        # -- End function
	.globl	lang_rt_atomic_store_i64        # -- Begin function lang_rt_atomic_store_i64
	.p2align	2
	.type	lang_rt_atomic_store_i64,@function
lang_rt_atomic_store_i64:               # @lang_rt_atomic_store_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a4, 4
	mv	a3, a0
	beq	a2, a4, .LBB134_5
# %bb.1:
	li	a0, 2
	beq	a2, a0, .LBB134_4
# %bb.2:
	bnez	a2, .LBB134_6
# %bb.3:
	li	a0, 0
	sd	a1, 0(a3)
	j	.LBB134_7
.LBB134_4:
	li	a0, 0
	fence	rw, w
	sd	a1, 0(a3)
	j	.LBB134_7
.LBB134_5:
	li	a0, 0
	fence	rw, w
	sd	a1, 0(a3)
	fence	rw, rw
	j	.LBB134_7
.LBB134_6:
	li	a0, -22
.LBB134_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end134:
	.size	lang_rt_atomic_store_i64, .Lfunc_end134-lang_rt_atomic_store_i64
                                        # -- End function
	.globl	lang_rt_atomic_cas_i64          # -- Begin function lang_rt_atomic_cas_i64
	.p2align	2
	.type	lang_rt_atomic_cas_i64,@function
lang_rt_atomic_cas_i64:                 # @lang_rt_atomic_cas_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a5, 4
	bltu	a5, a3, .LBB135_7
# %bb.1:
	mv	a4, a0
	slli	a3, a3, 2
	lui	a0, %hi(.LJTI135_0)
	addi	a0, a0, %lo(.LJTI135_0)
	add	a0, a0, a3
	lw	a0, 0(a0)
	jr	a0
.LBB135_2:
.LBB135_9:                              # =>This Inner Loop Header: Depth=1
	lr.d	a0, (a4)
	bne	a0, a1, .LBB135_11
# %bb.10:                               #   in Loop: Header=BB135_9 Depth=1
	sc.d	a3, a2, (a4)
	bnez	a3, .LBB135_9
.LBB135_11:
	j	.LBB135_8
.LBB135_3:
.LBB135_12:                             # =>This Inner Loop Header: Depth=1
	lr.d.aqrl	a0, (a4)
	bne	a0, a1, .LBB135_14
# %bb.13:                               #   in Loop: Header=BB135_12 Depth=1
	sc.d.rl	a3, a2, (a4)
	bnez	a3, .LBB135_12
.LBB135_14:
	j	.LBB135_8
.LBB135_4:
.LBB135_15:                             # =>This Inner Loop Header: Depth=1
	lr.d	a0, (a4)
	bne	a0, a1, .LBB135_17
# %bb.16:                               #   in Loop: Header=BB135_15 Depth=1
	sc.d.rl	a3, a2, (a4)
	bnez	a3, .LBB135_15
.LBB135_17:
	j	.LBB135_8
.LBB135_5:
.LBB135_18:                             # =>This Inner Loop Header: Depth=1
	lr.d.aq	a0, (a4)
	bne	a0, a1, .LBB135_20
# %bb.19:                               #   in Loop: Header=BB135_18 Depth=1
	sc.d.rl	a3, a2, (a4)
	bnez	a3, .LBB135_18
.LBB135_20:
	j	.LBB135_8
.LBB135_6:
.LBB135_21:                             # =>This Inner Loop Header: Depth=1
	lr.d.aq	a0, (a4)
	bne	a0, a1, .LBB135_23
# %bb.22:                               #   in Loop: Header=BB135_21 Depth=1
	sc.d	a3, a2, (a4)
	bnez	a3, .LBB135_21
.LBB135_23:
	j	.LBB135_8
.LBB135_7:
	li	a0, -22
.LBB135_8:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end135:
	.size	lang_rt_atomic_cas_i64, .Lfunc_end135-lang_rt_atomic_cas_i64
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI135_0:
	.word	.LBB135_2
	.word	.LBB135_6
	.word	.LBB135_4
	.word	.LBB135_5
	.word	.LBB135_3
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_add_i64    # -- Begin function lang_rt_atomic_fetch_add_i64
	.p2align	2
	.type	lang_rt_atomic_fetch_add_i64,@function
lang_rt_atomic_fetch_add_i64:           # @lang_rt_atomic_fetch_add_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB136_6
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI136_0)
	addi	a3, a3, %lo(.LJTI136_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB136_2:
	amoadd.d.aqrl	a0, a1, (a0)
	j	.LBB136_7
.LBB136_3:
	amoadd.d.rl	a0, a1, (a0)
	j	.LBB136_7
.LBB136_4:
	amoadd.d	a0, a1, (a0)
	j	.LBB136_7
.LBB136_5:
	amoadd.d.aq	a0, a1, (a0)
	j	.LBB136_7
.LBB136_6:
	li	a0, -22
.LBB136_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end136:
	.size	lang_rt_atomic_fetch_add_i64, .Lfunc_end136-lang_rt_atomic_fetch_add_i64
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI136_0:
	.word	.LBB136_4
	.word	.LBB136_5
	.word	.LBB136_3
	.word	.LBB136_2
	.word	.LBB136_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_sub_i64    # -- Begin function lang_rt_atomic_fetch_sub_i64
	.p2align	2
	.type	lang_rt_atomic_fetch_sub_i64,@function
lang_rt_atomic_fetch_sub_i64:           # @lang_rt_atomic_fetch_sub_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB137_6
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI137_0)
	addi	a3, a3, %lo(.LJTI137_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB137_2:
	neg	a1, a1
	amoadd.d.aqrl	a0, a1, (a0)
	j	.LBB137_7
.LBB137_3:
	neg	a1, a1
	amoadd.d.rl	a0, a1, (a0)
	j	.LBB137_7
.LBB137_4:
	neg	a1, a1
	amoadd.d	a0, a1, (a0)
	j	.LBB137_7
.LBB137_5:
	neg	a1, a1
	amoadd.d.aq	a0, a1, (a0)
	j	.LBB137_7
.LBB137_6:
	li	a0, -22
.LBB137_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end137:
	.size	lang_rt_atomic_fetch_sub_i64, .Lfunc_end137-lang_rt_atomic_fetch_sub_i64
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI137_0:
	.word	.LBB137_4
	.word	.LBB137_5
	.word	.LBB137_3
	.word	.LBB137_2
	.word	.LBB137_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_swap_i64         # -- Begin function lang_rt_atomic_swap_i64
	.p2align	2
	.type	lang_rt_atomic_swap_i64,@function
lang_rt_atomic_swap_i64:                # @lang_rt_atomic_swap_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB138_6
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI138_0)
	addi	a3, a3, %lo(.LJTI138_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB138_2:
	amoswap.d.aqrl	a0, a1, (a0)
	j	.LBB138_7
.LBB138_3:
	amoswap.d.rl	a0, a1, (a0)
	j	.LBB138_7
.LBB138_4:
	amoswap.d	a0, a1, (a0)
	j	.LBB138_7
.LBB138_5:
	amoswap.d.aq	a0, a1, (a0)
	j	.LBB138_7
.LBB138_6:
	li	a0, -22
.LBB138_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end138:
	.size	lang_rt_atomic_swap_i64, .Lfunc_end138-lang_rt_atomic_swap_i64
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI138_0:
	.word	.LBB138_4
	.word	.LBB138_5
	.word	.LBB138_3
	.word	.LBB138_2
	.word	.LBB138_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_and_i64    # -- Begin function lang_rt_atomic_fetch_and_i64
	.p2align	2
	.type	lang_rt_atomic_fetch_and_i64,@function
lang_rt_atomic_fetch_and_i64:           # @lang_rt_atomic_fetch_and_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB139_6
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI139_0)
	addi	a3, a3, %lo(.LJTI139_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB139_2:
	amoand.d.aqrl	a0, a1, (a0)
	j	.LBB139_7
.LBB139_3:
	amoand.d.rl	a0, a1, (a0)
	j	.LBB139_7
.LBB139_4:
	amoand.d	a0, a1, (a0)
	j	.LBB139_7
.LBB139_5:
	amoand.d.aq	a0, a1, (a0)
	j	.LBB139_7
.LBB139_6:
	li	a0, -22
.LBB139_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end139:
	.size	lang_rt_atomic_fetch_and_i64, .Lfunc_end139-lang_rt_atomic_fetch_and_i64
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI139_0:
	.word	.LBB139_4
	.word	.LBB139_5
	.word	.LBB139_3
	.word	.LBB139_2
	.word	.LBB139_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_or_i64     # -- Begin function lang_rt_atomic_fetch_or_i64
	.p2align	2
	.type	lang_rt_atomic_fetch_or_i64,@function
lang_rt_atomic_fetch_or_i64:            # @lang_rt_atomic_fetch_or_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB140_6
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI140_0)
	addi	a3, a3, %lo(.LJTI140_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB140_2:
	amoor.d.aqrl	a0, a1, (a0)
	j	.LBB140_7
.LBB140_3:
	amoor.d.rl	a0, a1, (a0)
	j	.LBB140_7
.LBB140_4:
	amoor.d	a0, a1, (a0)
	j	.LBB140_7
.LBB140_5:
	amoor.d.aq	a0, a1, (a0)
	j	.LBB140_7
.LBB140_6:
	li	a0, -22
.LBB140_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end140:
	.size	lang_rt_atomic_fetch_or_i64, .Lfunc_end140-lang_rt_atomic_fetch_or_i64
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI140_0:
	.word	.LBB140_4
	.word	.LBB140_5
	.word	.LBB140_3
	.word	.LBB140_2
	.word	.LBB140_2
                                        # -- End function
	.text
	.globl	lang_rt_atomic_fetch_xor_i64    # -- Begin function lang_rt_atomic_fetch_xor_i64
	.p2align	2
	.type	lang_rt_atomic_fetch_xor_i64,@function
lang_rt_atomic_fetch_xor_i64:           # @lang_rt_atomic_fetch_xor_i64
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 4
	bltu	a3, a2, .LBB141_6
# %bb.1:
	slli	a2, a2, 2
	lui	a3, %hi(.LJTI141_0)
	addi	a3, a3, %lo(.LJTI141_0)
	add	a2, a3, a2
	lw	a2, 0(a2)
	jr	a2
.LBB141_2:
	amoxor.d.aqrl	a0, a1, (a0)
	j	.LBB141_7
.LBB141_3:
	amoxor.d.rl	a0, a1, (a0)
	j	.LBB141_7
.LBB141_4:
	amoxor.d	a0, a1, (a0)
	j	.LBB141_7
.LBB141_5:
	amoxor.d.aq	a0, a1, (a0)
	j	.LBB141_7
.LBB141_6:
	li	a0, -22
.LBB141_7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end141:
	.size	lang_rt_atomic_fetch_xor_i64, .Lfunc_end141-lang_rt_atomic_fetch_xor_i64
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI141_0:
	.word	.LBB141_4
	.word	.LBB141_5
	.word	.LBB141_3
	.word	.LBB141_2
	.word	.LBB141_2
                                        # -- End function
	.text
	.globl	lang_rt_os_net_socket           # -- Begin function lang_rt_os_net_socket
	.p2align	2
	.type	lang_rt_os_net_socket,@function
lang_rt_os_net_socket:                  # @lang_rt_os_net_socket
# %bb.0:
	li	a1, 1
	beq	a0, a1, .LBB142_3
# %bb.1:
	li	a1, 2
	bne	a0, a1, .LBB142_7
# %bb.2:
	lui	a1, 129
	addi	a1, a1, -2046
	j	.LBB142_4
.LBB142_3:
	lui	a1, 129
	addi	a1, a1, -2047
.LBB142_4:
	li	a7, 198
	li	a0, 2
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB142_10
# %bb.5:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	li	a3, 1
	li	a1, 1
	li	a2, 2
	sw	a3, 12(sp)
	addi	a3, sp, 12
	li	a4, 4
	li	a7, 208
	li	a5, 0
	mv	a6, a0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB142_8
# %bb.6:
	mv	a0, a6
	j	.LBB142_9
.LBB142_7:
	li	a0, -22
	ret
.LBB142_8:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	t0, a0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, t0
.LBB142_9:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
.LBB142_10:
	ret
.Lfunc_end142:
	.size	lang_rt_os_net_socket, .Lfunc_end142-lang_rt_os_net_socket
                                        # -- End function
	.globl	lang_rt_os_net_socket6          # -- Begin function lang_rt_os_net_socket6
	.p2align	2
	.type	lang_rt_os_net_socket6,@function
lang_rt_os_net_socket6:                 # @lang_rt_os_net_socket6
# %bb.0:
	li	a1, 1
	beq	a0, a1, .LBB143_3
# %bb.1:
	li	a1, 2
	bne	a0, a1, .LBB143_8
# %bb.2:
	lui	a1, 129
	addi	a1, a1, -2046
	j	.LBB143_4
.LBB143_3:
	lui	a1, 129
	addi	a1, a1, -2047
.LBB143_4:
	li	a7, 198
	li	a0, 10
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB143_13
# %bb.5:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	li	a3, 1
	li	a1, 1
	li	a2, 2
	sw	a3, 12(sp)
	addi	a3, sp, 12
	li	a4, 4
	li	a7, 208
	li	a5, 0
	mv	a6, a0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB143_9
# %bb.6:
	sw	zero, 8(sp)
	li	a1, 41
	li	a2, 26
	addi	a3, sp, 8
	li	a4, 4
	li	a7, 208
	li	a5, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB143_10
# %bb.7:
	mv	a0, a6
	j	.LBB143_12
.LBB143_8:
	li	a0, -22
	ret
.LBB143_9:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	t0, a0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	j	.LBB143_11
.LBB143_10:
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	t0, a0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB143_11:
	mv	a0, t0
.LBB143_12:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
.LBB143_13:
	ret
.Lfunc_end143:
	.size	lang_rt_os_net_socket6, .Lfunc_end143-lang_rt_os_net_socket6
                                        # -- End function
	.globl	lang_rt_os_net_bind             # -- Begin function lang_rt_os_net_bind
	.p2align	2
	.type	lang_rt_os_net_bind,@function
lang_rt_os_net_bind:                    # @lang_rt_os_net_bind
# %bb.0:
	srli	a2, a1, 48
	bnez	a2, .LBB144_2
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 32
	sb	zero, 0(sp)
	sb	zero, 1(sp)
	sb	zero, 2(sp)
	sb	zero, 3(sp)
	sb	zero, 4(sp)
	sb	zero, 5(sp)
	sb	zero, 6(sp)
	sb	zero, 7(sp)
	sb	zero, 8(sp)
	sb	zero, 9(sp)
	sb	zero, 10(sp)
	sb	zero, 11(sp)
	sb	zero, 12(sp)
	sb	zero, 13(sp)
	sb	zero, 14(sp)
	sb	zero, 15(sp)
	li	a2, 2
	srli	a3, a1, 8
	sb	a2, 0(sp)
	sb	zero, 1(sp)
	sb	a3, 2(sp)
	sb	a1, 3(sp)
	srli	a2, a1, 16
	srli	a3, a1, 24
	srli	a4, a1, 40
	srli	a1, a1, 32
	sb	a4, 4(sp)
	sb	a1, 5(sp)
	sb	a3, 6(sp)
	sb	a2, 7(sp)
	mv	a1, sp
	li	a2, 16
	li	a7, 200
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB144_2:
	li	a0, -22
	ret
.Lfunc_end144:
	.size	lang_rt_os_net_bind, .Lfunc_end144-lang_rt_os_net_bind
                                        # -- End function
	.globl	lang_rt_os_net_listen           # -- Begin function lang_rt_os_net_listen
	.p2align	2
	.type	lang_rt_os_net_listen,@function
lang_rt_os_net_listen:                  # @lang_rt_os_net_listen
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a2, 128
	bgeu	a2, a1, .LBB145_2
# %bb.1:
	li	a0, -22
	j	.LBB145_3
.LBB145_2:
	li	a7, 201
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB145_3:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end145:
	.size	lang_rt_os_net_listen, .Lfunc_end145-lang_rt_os_net_listen
                                        # -- End function
	.globl	lang_rt_os_net_accept           # -- Begin function lang_rt_os_net_accept
	.p2align	2
	.type	lang_rt_os_net_accept,@function
lang_rt_os_net_accept:                  # @lang_rt_os_net_accept
# %bb.0:
	mv	a6, a1
	srliw	a1, a1, 16
	beqz	a1, .LBB146_2
# %bb.1:
	li	a0, -22
	ret
.LBB146_2:
	addi	sp, sp, -80
	sd	ra, 72(sp)                      # 8-byte Folded Spill
	sd	s0, 64(sp)                      # 8-byte Folded Spill
	sd	s1, 56(sp)                      # 8-byte Folded Spill
	sd	s2, 48(sp)                      # 8-byte Folded Spill
	sd	s3, 40(sp)                      # 8-byte Folded Spill
	sd	s4, 32(sp)                      # 8-byte Folded Spill
	sd	s5, 24(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 80
	mv	s1, a0
	sd	zero, 8(sp)
	sd	zero, 16(sp)
	addi	a1, sp, 8
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB146_4
# %bb.3:
	ld	a0, 8(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 16(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB146_4:
	lui	a1, 244
	addi	a1, a1, 576
	mul	a1, a6, a1
	srli	a2, a0, 63
	addi	a2, a2, -1
	and	a1, a2, a1
	add	s2, a1, a0
	bltz	s2, .LBB146_10
# %bb.5:
	li	a1, 1
	mv	a0, s1
	mv	a2, s2
	call	rt_net_wait_fd
	bltz	a0, .LBB146_11
# %bb.6:
	lui	s3, 129
	addi	s3, s3, -2048
	li	s4, -4
	li	s5, -11
	j	.LBB146_8
.LBB146_7:                              #   in Loop: Header=BB146_8 Depth=1
	li	a1, 1
	mv	a0, s1
	mv	a2, s2
	call	rt_net_wait_fd
	bltz	a0, .LBB146_11
.LBB146_8:                              # =>This Inner Loop Header: Depth=1
	li	a7, 242
	li	a1, 0
	li	a2, 0
	mv	a3, s3
	li	a4, 0
	li	a5, 0
	mv	a0, s1
	#APP
	ecall
	#NO_APP
	beq	a0, s4, .LBB146_7
# %bb.9:                                #   in Loop: Header=BB146_8 Depth=1
	beq	a0, s5, .LBB146_7
	j	.LBB146_11
.LBB146_10:
	mv	a0, s2
.LBB146_11:
	ld	ra, 72(sp)                      # 8-byte Folded Reload
	ld	s0, 64(sp)                      # 8-byte Folded Reload
	ld	s1, 56(sp)                      # 8-byte Folded Reload
	ld	s2, 48(sp)                      # 8-byte Folded Reload
	ld	s3, 40(sp)                      # 8-byte Folded Reload
	ld	s4, 32(sp)                      # 8-byte Folded Reload
	ld	s5, 24(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 80
	ret
.Lfunc_end146:
	.size	lang_rt_os_net_accept, .Lfunc_end146-lang_rt_os_net_accept
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_net_wait_fd
.LCPI147_0:
	.quad	19342813113834067               # 0x44b82fa09b5a53
	.text
	.p2align	2
	.type	rt_net_wait_fd,@function
rt_net_wait_fd:                         # @rt_net_wait_fd
# %bb.0:
	bltz	a0, .LBB147_12
# %bb.1:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	sd	s1, 40(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 64
	mv	a6, a2
	mv	t0, a0
	mv	t1, a1
	sd	zero, 24(sp)
	sd	zero, 32(sp)
	addi	a1, sp, 24
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB147_15
# %bb.2:
	lui	a0, %hi(.LCPI147_0)
	lui	a1, 244141
	ld	t2, %lo(.LCPI147_0)(a0)
	addi	t3, a1, -1536
	srliw	t4, t0, 8
	srliw	t5, t0, 16
	srliw	t6, t0, 24
	li	s1, -4
	j	.LBB147_5
.LBB147_3:                              #   in Loop: Header=BB147_5 Depth=1
	bgeu	a0, a6, .LBB147_13
.LBB147_4:                              #   in Loop: Header=BB147_5 Depth=1
	sd	zero, 24(sp)
	sd	zero, 32(sp)
	addi	a1, sp, 24
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB147_15
.LBB147_5:                              # =>This Inner Loop Header: Depth=1
	ld	a0, 24(sp)
	ld	a1, 32(sp)
	mul	a0, a0, t3
	add	a0, a0, a1
	bltz	a0, .LBB147_15
# %bb.6:                                #   in Loop: Header=BB147_5 Depth=1
	bgeu	a0, a6, .LBB147_13
# %bb.7:                                #   in Loop: Header=BB147_5 Depth=1
	sub	a0, a6, a0
	srli	a1, a0, 9
	mulhu	a1, a1, t2
	srli	a3, a1, 11
	mul	a5, a3, t3
	sb	t0, 0(sp)
	sb	t4, 1(sp)
	sb	t5, 2(sp)
	sb	t6, 3(sp)
	sb	t1, 4(sp)
	sb	zero, 5(sp)
	sh	zero, 6(sp)
	li	a1, 1
	addi	a2, sp, 8
	li	a4, 8
	li	a7, 73
	sub	a5, a0, a5
	mv	a0, sp
	sd	a3, 8(sp)
	sd	a5, 16(sp)
	li	a3, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bgtz	a0, .LBB147_14
# %bb.8:                                #   in Loop: Header=BB147_5 Depth=1
	beq	a0, s1, .LBB147_4
# %bb.9:                                #   in Loop: Header=BB147_5 Depth=1
	bnez	a0, .LBB147_15
# %bb.10:                               #   in Loop: Header=BB147_5 Depth=1
	sd	zero, 24(sp)
	sd	zero, 32(sp)
	addi	a1, sp, 24
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB147_3
# %bb.11:                               #   in Loop: Header=BB147_5 Depth=1
	ld	a0, 24(sp)
	ld	a1, 32(sp)
	mul	a0, a0, t3
	add	a0, a0, a1
	j	.LBB147_3
.LBB147_12:
	li	a0, -9
	ret
.LBB147_13:
	li	a0, -110
	j	.LBB147_15
.LBB147_14:
	li	a0, 0
.LBB147_15:
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	ld	s1, 40(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 64
	ret
.Lfunc_end147:
	.size	rt_net_wait_fd, .Lfunc_end147-rt_net_wait_fd
                                        # -- End function
	.globl	lang_rt_os_net_connect          # -- Begin function lang_rt_os_net_connect
	.p2align	2
	.type	lang_rt_os_net_connect,@function
lang_rt_os_net_connect:                 # @lang_rt_os_net_connect
# %bb.0:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	sd	s1, 40(sp)                      # 8-byte Folded Spill
	sd	s2, 32(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 64
	mv	a6, a1
	mv	s1, a0
	sd	zero, 16(sp)
	sd	zero, 24(sp)
	addi	a1, sp, 16
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	srli	a1, a6, 48
	bltz	a0, .LBB148_2
# %bb.1:
	ld	a0, 16(sp)
	lui	a2, 244141
	addi	a2, a2, -1536
	ld	a3, 24(sp)
	mul	a0, a0, a2
	add	a0, a0, a3
.LBB148_2:
	lui	a2, 244
	addi	a2, a2, 576
	mul	a1, a1, a2
	srli	a2, a0, 63
	addi	a2, a2, -1
	and	a1, a2, a1
	add	a0, a1, a0
	bltz	a0, .LBB148_8
# %bb.3:
	mv	t0, a0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, s1
	sb	zero, 16(sp)
	sb	zero, 17(sp)
	sb	zero, 18(sp)
	sb	zero, 19(sp)
	sb	zero, 20(sp)
	sb	zero, 21(sp)
	sb	zero, 22(sp)
	sb	zero, 23(sp)
	sb	zero, 24(sp)
	sb	zero, 25(sp)
	sb	zero, 26(sp)
	sb	zero, 27(sp)
	sb	zero, 28(sp)
	sb	zero, 29(sp)
	sb	zero, 30(sp)
	sb	zero, 31(sp)
	srli	a1, a6, 16
	li	a2, 2
	srli	a7, a6, 8
	srli	t1, a6, 40
	sb	a2, 16(sp)
	sb	a7, 18(sp)
	sb	a6, 19(sp)
	sb	t1, 20(sp)
	srli	a2, a6, 32
	srli	a6, a6, 24
	sb	a2, 21(sp)
	sb	a6, 22(sp)
	sb	a1, 23(sp)
	addi	a1, sp, 16
	li	a2, 16
	li	a7, 203
	#APP
	ecall
	#NO_APP
	li	a1, -115
	bne	a0, a1, .LBB148_8
# %bb.4:
	li	a1, 4
	mv	a0, s1
	mv	a2, t0
	li	s2, 4
	call	rt_net_wait_fd
	bltz	a0, .LBB148_8
# %bb.5:
	sw	zero, 12(sp)
	sw	s2, 8(sp)
	li	a1, 1
	li	a2, 4
	addi	a3, sp, 12
	addi	a4, sp, 8
	li	a7, 209
	li	a5, 0
	mv	a0, s1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB148_8
# %bb.6:
	lw	a0, 12(sp)
	beqz	a0, .LBB148_8
# %bb.7:
	neg	a0, a0
.LBB148_8:
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	ld	s1, 40(sp)                      # 8-byte Folded Reload
	ld	s2, 32(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 64
	ret
.Lfunc_end148:
	.size	lang_rt_os_net_connect, .Lfunc_end148-lang_rt_os_net_connect
                                        # -- End function
	.globl	lang_rt_os_net_send             # -- Begin function lang_rt_os_net_send
	.p2align	2
	.type	lang_rt_os_net_send,@function
lang_rt_os_net_send:                    # @lang_rt_os_net_send
# %bb.0:
	addi	sp, sp, -80
	sd	ra, 72(sp)                      # 8-byte Folded Spill
	sd	s0, 64(sp)                      # 8-byte Folded Spill
	sd	s1, 56(sp)                      # 8-byte Folded Spill
	sd	s2, 48(sp)                      # 8-byte Folded Spill
	sd	s3, 40(sp)                      # 8-byte Folded Spill
	sd	s4, 32(sp)                      # 8-byte Folded Spill
	sd	s5, 24(sp)                      # 8-byte Folded Spill
	sd	s6, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 80
	mv	s2, a0
	li	a0, -22
	beqz	a1, .LBB149_15
# %bb.1:
	mv	s1, a1
	ld	a1, 0(a1)
	beqz	a1, .LBB149_15
# %bb.2:
	ld	s3, 8(s1)
	li	a2, 4
	bltu	s3, a2, .LBB149_15
# %bb.3:
	lbu	a2, 1(a1)
	lbu	a3, 2(a1)
	lbu	a4, 3(a1)
	lbu	a1, 0(a1)
	slli	a2, a2, 8
	slli	a3, a3, 16
	slliw	a4, a4, 24
	or	a1, a2, a1
	or	a3, a3, a4
	or	a6, a1, a3
	srliw	a1, a6, 16
	bnez	a1, .LBB149_15
# %bb.4:
	addi	s3, s3, -4
	lui	a0, 256
	bgeu	a0, s3, .LBB149_6
# %bb.5:
	li	a0, -7
	j	.LBB149_15
.LBB149_6:
	sd	zero, 0(sp)
	sd	zero, 8(sp)
	mv	a1, sp
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB149_8
# %bb.7:
	ld	a0, 0(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 8(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB149_8:
	lui	a1, 244
	addi	a1, a1, 576
	mul	a1, a6, a1
	srli	a2, a0, 63
	addi	a2, a2, -1
	and	a1, a2, a1
	add	s4, a1, a0
	bltz	s4, .LBB149_14
# %bb.9:
	li	a1, 4
	mv	a0, s2
	mv	a2, s4
	call	rt_net_wait_fd
	bltz	a0, .LBB149_15
# %bb.10:
	li	s5, -4
	li	s6, -11
	j	.LBB149_12
.LBB149_11:                             #   in Loop: Header=BB149_12 Depth=1
	li	a1, 4
	mv	a0, s2
	mv	a2, s4
	call	rt_net_wait_fd
	bltz	a0, .LBB149_15
.LBB149_12:                             # =>This Inner Loop Header: Depth=1
	ld	a1, 0(s1)
	lui	a3, 4
	li	a7, 206
	addi	a1, a1, 4
	mv	a2, s3
	li	a4, 0
	li	a5, 0
	mv	a0, s2
	#APP
	ecall
	#NO_APP
	beq	a0, s5, .LBB149_11
# %bb.13:                               #   in Loop: Header=BB149_12 Depth=1
	beq	a0, s6, .LBB149_11
	j	.LBB149_15
.LBB149_14:
	mv	a0, s4
.LBB149_15:
	ld	ra, 72(sp)                      # 8-byte Folded Reload
	ld	s0, 64(sp)                      # 8-byte Folded Reload
	ld	s1, 56(sp)                      # 8-byte Folded Reload
	ld	s2, 48(sp)                      # 8-byte Folded Reload
	ld	s3, 40(sp)                      # 8-byte Folded Reload
	ld	s4, 32(sp)                      # 8-byte Folded Reload
	ld	s5, 24(sp)                      # 8-byte Folded Reload
	ld	s6, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 80
	ret
.Lfunc_end149:
	.size	lang_rt_os_net_send, .Lfunc_end149-lang_rt_os_net_send
                                        # -- End function
	.globl	lang_rt_os_net_recv             # -- Begin function lang_rt_os_net_recv
	.p2align	2
	.type	lang_rt_os_net_recv,@function
lang_rt_os_net_recv:                    # @lang_rt_os_net_recv
# %bb.0:
	addi	sp, sp, -96
	sd	ra, 88(sp)                      # 8-byte Folded Spill
	sd	s0, 80(sp)                      # 8-byte Folded Spill
	sd	s1, 72(sp)                      # 8-byte Folded Spill
	sd	s2, 64(sp)                      # 8-byte Folded Spill
	sd	s3, 56(sp)                      # 8-byte Folded Spill
	sd	s4, 48(sp)                      # 8-byte Folded Spill
	sd	s5, 40(sp)                      # 8-byte Folded Spill
	sd	s6, 32(sp)                      # 8-byte Folded Spill
	sd	s7, 24(sp)                      # 8-byte Folded Spill
	sd	s8, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 96
	beqz	a1, .LBB150_7
# %bb.1:
	mv	s1, a0
	ld	a0, 0(a1)
	beqz	a0, .LBB150_7
# %bb.2:
	ld	a1, 8(a1)
	li	a2, 8
	bne	a1, a2, .LBB150_7
# %bb.3:
	lbu	a1, 1(a0)
	lbu	a2, 2(a0)
	lbu	a3, 3(a0)
	lbu	a4, 0(a0)
	slli	a1, a1, 8
	slli	a2, a2, 16
	slliw	a3, a3, 24
	or	a1, a1, a4
	or	a2, a2, a3
	or	a6, a1, a2
	srliw	a1, a6, 16
	bnez	a1, .LBB150_7
# %bb.4:
	lbu	a1, 5(a0)
	lbu	a2, 6(a0)
	lbu	a3, 7(a0)
	lbu	a0, 4(a0)
	slli	a1, a1, 8
	slli	a2, a2, 16
	slliw	a3, a3, 24
	or	a0, a1, a0
	or	a2, a2, a3
	or	s2, a0, a2
	blez	s2, .LBB150_7
# %bb.5:
	lui	a0, 256
	addi	a0, a0, 1
	bltu	s2, a0, .LBB150_9
# %bb.6:
	li	a0, -7
	j	.LBB150_8
.LBB150_7:
	li	a0, -22
.LBB150_8:
	lui	a1, 256
	ld	ra, 88(sp)                      # 8-byte Folded Reload
	ld	s0, 80(sp)                      # 8-byte Folded Reload
	ld	s1, 72(sp)                      # 8-byte Folded Reload
	ld	s2, 64(sp)                      # 8-byte Folded Reload
	ld	s3, 56(sp)                      # 8-byte Folded Reload
	ld	s4, 48(sp)                      # 8-byte Folded Reload
	ld	s5, 40(sp)                      # 8-byte Folded Reload
	ld	s6, 32(sp)                      # 8-byte Folded Reload
	ld	s7, 24(sp)                      # 8-byte Folded Reload
	ld	s8, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 96
	tail	rt_net_err_recv
.LBB150_9:
	sd	zero, 0(sp)
	sd	zero, 8(sp)
	mv	a1, sp
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB150_11
# %bb.10:
	ld	a0, 0(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 8(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB150_11:
	lui	a1, 244
	addi	a1, a1, 576
	mul	a1, a6, a1
	srli	a2, a0, 63
	addi	a2, a2, -1
	and	a1, a2, a1
	add	s4, a1, a0
	bltz	s4, .LBB150_26
# %bb.12:
	lui	s6, %hi(.L_MergedGlobals)
	addi	s6, s6, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s6)
	beqz	a1, .LBB150_17
# %bb.13:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB150_15
.LBB150_14:                             #   in Loop: Header=BB150_15 Depth=1
	#APP
	#NO_APP
.LBB150_15:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB150_14
# %bb.16:                               #   in Loop: Header=BB150_15 Depth=1
	amoswap.w.aq	a2, a0, (s6)
	bnez	a2, .LBB150_15
.LBB150_17:
	mv	a0, s2
	call	rt_alloc_core
	mv	s3, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s3, .LBB150_36
# %bb.18:
	li	a1, 1
	mv	a0, s1
	mv	a2, s4
	call	rt_net_wait_fd
	bltz	a0, .LBB150_27
# %bb.19:
	li	s7, -11
	li	s8, -4
	j	.LBB150_21
.LBB150_20:                             #   in Loop: Header=BB150_21 Depth=1
	li	a1, 1
	mv	a0, s1
	mv	a2, s4
	call	rt_net_wait_fd
	bltz	a0, .LBB150_27
.LBB150_21:                             # =>This Inner Loop Header: Depth=1
	li	a7, 207
	mv	a1, s3
	mv	a2, s2
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, s1
	#APP
	ecall
	#NO_APP
	beq	a0, s7, .LBB150_20
# %bb.22:                               #   in Loop: Header=BB150_21 Depth=1
	beq	a0, s8, .LBB150_20
# %bb.23:                               #   in Loop: Header=BB150_21 Depth=1
	bgez	a0, .LBB150_29
# %bb.24:                               #   in Loop: Header=BB150_21 Depth=1
	mv	s5, a0
	mv	a1, s2
	call	rt_net_err_recv
	beq	s5, s8, .LBB150_20
# %bb.25:                               #   in Loop: Header=BB150_21 Depth=1
	beq	s5, s7, .LBB150_20
	j	.LBB150_28
.LBB150_26:
	mv	a0, s4
.LBB150_27:
	mv	a1, s2
	call	rt_net_err_recv
.LBB150_28:
	ld	ra, 88(sp)                      # 8-byte Folded Reload
	ld	s0, 80(sp)                      # 8-byte Folded Reload
	ld	s1, 72(sp)                      # 8-byte Folded Reload
	ld	s2, 64(sp)                      # 8-byte Folded Reload
	ld	s3, 56(sp)                      # 8-byte Folded Reload
	ld	s4, 48(sp)                      # 8-byte Folded Reload
	ld	s5, 40(sp)                      # 8-byte Folded Reload
	ld	s6, 32(sp)                      # 8-byte Folded Reload
	ld	s7, 24(sp)                      # 8-byte Folded Reload
	ld	s8, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 96
	ret
.LBB150_29:
	mv	s1, a0
	li	a0, 1
	amoswap.w.aq	a1, a0, (s6)
	beqz	a1, .LBB150_34
# %bb.30:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB150_32
.LBB150_31:                             #   in Loop: Header=BB150_32 Depth=1
	#APP
	#NO_APP
.LBB150_32:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB150_31
# %bb.33:                               #   in Loop: Header=BB150_32 Depth=1
	amoswap.w.aq	a2, a0, (s6)
	bnez	a2, .LBB150_32
.LBB150_34:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB150_36
# %bb.35:
	sd	s3, 0(a0)
	sd	s1, 8(a0)
	j	.LBB150_28
.LBB150_36:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end150:
	.size	lang_rt_os_net_recv, .Lfunc_end150-lang_rt_os_net_recv
                                        # -- End function
	.p2align	2                               # -- Begin function rt_net_err_recv
	.type	rt_net_err_recv,@function
rt_net_err_recv:                        # @rt_net_err_recv
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	mv	s3, a0
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a2, a0, (s4)
	addi	s1, a1, 4
	beqz	a2, .LBB151_5
# %bb.1:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB151_3
.LBB151_2:                              #   in Loop: Header=BB151_3 Depth=1
	#APP
	#NO_APP
.LBB151_3:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB151_2
# %bb.4:                                #   in Loop: Header=BB151_3 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB151_3
.LBB151_5:
	mv	a0, s1
	call	rt_alloc_core
	mv	s2, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s2, .LBB151_16
# %bb.6:
	beqz	s1, .LBB151_9
# %bb.7:
	add	a0, s2, s1
	mv	a1, s2
.LBB151_8:                              # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a0, .LBB151_8
.LBB151_9:
	srli	a0, s3, 8
	srli	a1, s3, 16
	srli	a2, s3, 24
	sb	s3, 0(s2)
	sb	a0, 1(s2)
	sb	a1, 2(s2)
	sb	a2, 3(s2)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB151_14
# %bb.10:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB151_12
.LBB151_11:                             #   in Loop: Header=BB151_12 Depth=1
	#APP
	#NO_APP
.LBB151_12:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB151_11
# %bb.13:                               #   in Loop: Header=BB151_12 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB151_12
.LBB151_14:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB151_16
# %bb.15:
	sd	s2, 0(a0)
	sd	s1, 8(a0)
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.LBB151_16:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end151:
	.size	rt_net_err_recv, .Lfunc_end151-rt_net_err_recv
                                        # -- End function
	.globl	lang_rt_os_net_sendto           # -- Begin function lang_rt_os_net_sendto
	.p2align	2
	.type	lang_rt_os_net_sendto,@function
lang_rt_os_net_sendto:                  # @lang_rt_os_net_sendto
# %bb.0:
	addi	sp, sp, -96
	sd	ra, 88(sp)                      # 8-byte Folded Spill
	sd	s0, 80(sp)                      # 8-byte Folded Spill
	sd	s1, 72(sp)                      # 8-byte Folded Spill
	sd	s2, 64(sp)                      # 8-byte Folded Spill
	sd	s3, 56(sp)                      # 8-byte Folded Spill
	sd	s4, 48(sp)                      # 8-byte Folded Spill
	sd	s5, 40(sp)                      # 8-byte Folded Spill
	sd	s6, 32(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 96
	mv	s2, a0
	li	a0, -22
	beqz	a1, .LBB152_3
# %bb.1:
	mv	s1, a1
	ld	a1, 0(a1)
	beqz	a1, .LBB152_3
# %bb.2:
	ld	s3, 8(s1)
	li	a2, 12
	bgeu	s3, a2, .LBB152_4
.LBB152_3:
	ld	ra, 88(sp)                      # 8-byte Folded Reload
	ld	s0, 80(sp)                      # 8-byte Folded Reload
	ld	s1, 72(sp)                      # 8-byte Folded Reload
	ld	s2, 64(sp)                      # 8-byte Folded Reload
	ld	s3, 56(sp)                      # 8-byte Folded Reload
	ld	s4, 48(sp)                      # 8-byte Folded Reload
	ld	s5, 40(sp)                      # 8-byte Folded Reload
	ld	s6, 32(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 96
	ret
.LBB152_4:
	lbu	a2, 1(a1)
	lbu	a3, 2(a1)
	lbu	a4, 3(a1)
	lbu	a5, 0(a1)
	slli	a2, a2, 8
	slli	a3, a3, 16
	slliw	a4, a4, 24
	or	a2, a2, a5
	or	a3, a3, a4
	or	a6, a2, a3
	srliw	a2, a6, 16
	bnez	a2, .LBB152_3
# %bb.5:
	lbu	a2, 6(a1)
	lbu	a3, 7(a1)
	or	a2, a3, a2
	bnez	a2, .LBB152_3
# %bb.6:
	addi	s3, s3, -12
	lui	a0, 256
	bgeu	a0, s3, .LBB152_8
# %bb.7:
	li	a0, -7
	j	.LBB152_3
.LBB152_8:
	lbu	a0, 4(a1)
	lbu	a2, 5(a1)
	lbu	a3, 8(a1)
	lbu	a4, 9(a1)
	lbu	a5, 10(a1)
	lbu	a1, 11(a1)
	sb	zero, 0(sp)
	sb	zero, 1(sp)
	sb	zero, 2(sp)
	slli	a2, a2, 8
	sb	zero, 3(sp)
	or	a0, a2, a0
	sb	zero, 4(sp)
	sb	zero, 5(sp)
	sb	zero, 6(sp)
	sb	zero, 7(sp)
	sb	zero, 8(sp)
	sb	zero, 9(sp)
	sb	zero, 10(sp)
	sb	zero, 11(sp)
	sb	zero, 12(sp)
	sb	zero, 13(sp)
	sb	zero, 14(sp)
	sb	zero, 15(sp)
	li	a2, 2
	srli	a7, a0, 8
	sb	a2, 0(sp)
	sb	a7, 2(sp)
	sb	a0, 3(sp)
	sb	a1, 4(sp)
	sb	a5, 5(sp)
	sb	a4, 6(sp)
	sb	a3, 7(sp)
	sd	zero, 16(sp)
	sd	zero, 24(sp)
	addi	a1, sp, 16
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB152_10
# %bb.9:
	ld	a0, 16(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 24(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB152_10:
	lui	a1, 244
	addi	a1, a1, 576
	mul	a1, a6, a1
	srli	a2, a0, 63
	addi	a2, a2, -1
	and	a1, a2, a1
	add	s4, a1, a0
	bltz	s4, .LBB152_16
# %bb.11:
	li	a1, 4
	mv	a0, s2
	mv	a2, s4
	call	rt_net_wait_fd
	bltz	a0, .LBB152_3
# %bb.12:
	li	s5, -4
	li	s6, -11
	j	.LBB152_14
.LBB152_13:                             #   in Loop: Header=BB152_14 Depth=1
	li	a1, 4
	mv	a0, s2
	mv	a2, s4
	call	rt_net_wait_fd
	bltz	a0, .LBB152_3
.LBB152_14:                             # =>This Inner Loop Header: Depth=1
	ld	a1, 0(s1)
	lui	a3, 4
	mv	a4, sp
	li	a5, 16
	li	a7, 206
	addi	a1, a1, 12
	mv	a2, s3
	mv	a0, s2
	#APP
	ecall
	#NO_APP
	beq	a0, s5, .LBB152_13
# %bb.15:                               #   in Loop: Header=BB152_14 Depth=1
	beq	a0, s6, .LBB152_13
	j	.LBB152_3
.LBB152_16:
	mv	a0, s4
	j	.LBB152_3
.Lfunc_end152:
	.size	lang_rt_os_net_sendto, .Lfunc_end152-lang_rt_os_net_sendto
                                        # -- End function
	.globl	lang_rt_os_net_recvfrom         # -- Begin function lang_rt_os_net_recvfrom
	.p2align	2
	.type	lang_rt_os_net_recvfrom,@function
lang_rt_os_net_recvfrom:                # @lang_rt_os_net_recvfrom
# %bb.0:
	addi	sp, sp, -128
	sd	ra, 120(sp)                     # 8-byte Folded Spill
	sd	s0, 112(sp)                     # 8-byte Folded Spill
	sd	s1, 104(sp)                     # 8-byte Folded Spill
	sd	s2, 96(sp)                      # 8-byte Folded Spill
	sd	s3, 88(sp)                      # 8-byte Folded Spill
	sd	s4, 80(sp)                      # 8-byte Folded Spill
	sd	s5, 72(sp)                      # 8-byte Folded Spill
	sd	s6, 64(sp)                      # 8-byte Folded Spill
	sd	s7, 56(sp)                      # 8-byte Folded Spill
	sd	s8, 48(sp)                      # 8-byte Folded Spill
	sd	s9, 40(sp)                      # 8-byte Folded Spill
	sd	s10, 32(sp)                     # 8-byte Folded Spill
	sd	s11, 24(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 128
	beqz	a1, .LBB153_7
# %bb.1:
	mv	s1, a0
	ld	a0, 0(a1)
	beqz	a0, .LBB153_7
# %bb.2:
	ld	a1, 8(a1)
	li	a2, 8
	bne	a1, a2, .LBB153_7
# %bb.3:
	lbu	a1, 1(a0)
	lbu	a2, 2(a0)
	lbu	a3, 3(a0)
	lbu	a4, 0(a0)
	slli	a1, a1, 8
	slli	a2, a2, 16
	slliw	a3, a3, 24
	or	a1, a1, a4
	or	a2, a2, a3
	or	a6, a1, a2
	srliw	a1, a6, 16
	bnez	a1, .LBB153_7
# %bb.4:
	lbu	a1, 5(a0)
	lbu	a2, 6(a0)
	lbu	a3, 7(a0)
	lbu	a0, 4(a0)
	slli	a1, a1, 8
	slli	a2, a2, 16
	slliw	a3, a3, 24
	or	a0, a1, a0
	or	a2, a2, a3
	or	s2, a0, a2
	blez	s2, .LBB153_7
# %bb.5:
	lui	a0, 256
	addi	a0, a0, 1
	bltu	s2, a0, .LBB153_9
# %bb.6:
	li	a0, -7
	j	.LBB153_8
.LBB153_7:
	li	a0, -22
.LBB153_8:
	li	a1, 12
	ld	ra, 120(sp)                     # 8-byte Folded Reload
	ld	s0, 112(sp)                     # 8-byte Folded Reload
	ld	s1, 104(sp)                     # 8-byte Folded Reload
	ld	s2, 96(sp)                      # 8-byte Folded Reload
	ld	s3, 88(sp)                      # 8-byte Folded Reload
	ld	s4, 80(sp)                      # 8-byte Folded Reload
	ld	s5, 72(sp)                      # 8-byte Folded Reload
	ld	s6, 64(sp)                      # 8-byte Folded Reload
	ld	s7, 56(sp)                      # 8-byte Folded Reload
	ld	s8, 48(sp)                      # 8-byte Folded Reload
	ld	s9, 40(sp)                      # 8-byte Folded Reload
	ld	s10, 32(sp)                     # 8-byte Folded Reload
	ld	s11, 24(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 128
	tail	rt_net_err_hdr
.LBB153_9:
	sd	zero, 8(sp)
	sd	zero, 16(sp)
	addi	a1, sp, 8
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB153_11
# %bb.10:
	ld	a0, 8(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 16(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB153_11:
	lui	a1, 244
	addi	a1, a1, 576
	mul	a1, a6, a1
	srli	a2, a0, 63
	addi	a2, a2, -1
	and	a1, a2, a1
	add	s4, a1, a0
	bltz	s4, .LBB153_46
# %bb.12:
	lui	s7, %hi(.L_MergedGlobals)
	addi	s7, s7, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (s7)
	addi	a0, s2, 12
	beqz	a2, .LBB153_17
# %bb.13:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB153_15
.LBB153_14:                             #   in Loop: Header=BB153_15 Depth=1
	#APP
	#NO_APP
.LBB153_15:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB153_14
# %bb.16:                               #   in Loop: Header=BB153_15 Depth=1
	amoswap.w.aq	a3, a1, (s7)
	bnez	a3, .LBB153_15
.LBB153_17:
	call	rt_alloc_core
	mv	s3, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s3, .LBB153_48
# %bb.18:
	li	a1, 1
	mv	a0, s1
	mv	a2, s4
	li	s8, 1
	call	rt_net_wait_fd
	bltz	a0, .LBB153_39
# %bb.19:
	addi	s5, s3, 12
	li	s10, -11
	li	s11, -4
	lui	s9, %hi(.L_MergedGlobals)
                                        # implicit-def: $x22
	j	.LBB153_21
.LBB153_20:                             #   in Loop: Header=BB153_21 Depth=1
	li	a1, 1
	mv	a0, s1
	mv	a2, s4
	call	rt_net_wait_fd
	bltz	a0, .LBB153_39
.LBB153_21:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB153_25 Depth 2
                                        #       Child Loop BB153_27 Depth 3
                                        #     Child Loop BB153_31 Depth 2
                                        #       Child Loop BB153_33 Depth 3
	sb	zero, 8(sp)
	sb	zero, 9(sp)
	sb	zero, 10(sp)
	sb	zero, 11(sp)
	sb	zero, 12(sp)
	sb	zero, 13(sp)
	sb	zero, 14(sp)
	sb	zero, 15(sp)
	sb	zero, 16(sp)
	sb	zero, 17(sp)
	sb	zero, 18(sp)
	sb	zero, 19(sp)
	sb	zero, 20(sp)
	sb	zero, 21(sp)
	sb	zero, 22(sp)
	sb	zero, 23(sp)
	li	a0, 16
	sw	a0, 4(sp)
	addi	a4, sp, 8
	addi	a5, sp, 4
	li	a7, 207
	mv	a1, s5
	mv	a2, s2
	li	a3, 0
	mv	a0, s1
	#APP
	ecall
	#NO_APP
	beq	a0, s10, .LBB153_37
# %bb.22:                               #   in Loop: Header=BB153_21 Depth=1
	beq	a0, s11, .LBB153_37
# %bb.23:                               #   in Loop: Header=BB153_21 Depth=1
	bltz	a0, .LBB153_30
# %bb.24:                               #   in Loop: Header=BB153_21 Depth=1
	srli	a1, a0, 8
	srli	a2, a0, 16
	srli	a3, a0, 24
	sb	a0, 0(s3)
	sb	a1, 1(s3)
	sb	a2, 2(s3)
	sb	a3, 3(s3)
	lhu	a1, 10(sp)
	srli	a2, a1, 8
	sb	a2, 4(s3)
	sb	a1, 5(s3)
	sb	zero, 6(s3)
	sb	zero, 7(s3)
	lw	a1, 12(sp)
	srli	a2, a1, 8
	srli	a3, a1, 24
	srli	a4, a1, 16
	sb	a3, 8(s3)
	sb	a4, 9(s3)
	sb	a2, 10(s3)
	sb	a1, 11(s3)
.LBB153_25:                             #   Parent Loop BB153_21 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB153_27 Depth 3
	amoswap.w.aq	a1, s8, (s7)
	bnez	a1, .LBB153_27
	j	.LBB153_28
.LBB153_26:                             #   in Loop: Header=BB153_27 Depth=3
	#APP
	#NO_APP
.LBB153_27:                             #   Parent Loop BB153_21 Depth=1
                                        #     Parent Loop BB153_25 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a1, %lo(.L_MergedGlobals)(s9)
	bnez	a1, .LBB153_26
	j	.LBB153_25
.LBB153_28:                             #   in Loop: Header=BB153_21 Depth=1
	mv	s5, a0
	li	a0, 16
	call	rt_alloc_core
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(s9)
	beqz	a0, .LBB153_48
# %bb.29:                               #   in Loop: Header=BB153_21 Depth=1
	mv	s6, a0
	mv	a0, s5
	addi	a1, s5, 12
	j	.LBB153_36
.LBB153_30:                             #   in Loop: Header=BB153_21 Depth=1
	sb	zero, 0(s3)
	sb	zero, 1(s3)
	sb	zero, 2(s3)
	sb	zero, 3(s3)
	sb	zero, 4(s3)
	sb	zero, 5(s3)
	sb	zero, 6(s3)
	sb	zero, 7(s3)
	sb	zero, 8(s3)
	sb	zero, 9(s3)
	sb	zero, 10(s3)
	sb	zero, 11(s3)
	srli	a1, a0, 8
	srli	a2, a0, 16
	srli	a3, a0, 24
	sb	a0, 0(s3)
	sb	a1, 1(s3)
	sb	a2, 2(s3)
	sb	a3, 3(s3)
.LBB153_31:                             #   Parent Loop BB153_21 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB153_33 Depth 3
	amoswap.w.aq	a1, s8, (s7)
	beqz	a1, .LBB153_34
# %bb.32:                               #   in Loop: Header=BB153_31 Depth=2
	lw	a1, %lo(.L_MergedGlobals)(s9)
	beqz	a1, .LBB153_31
.LBB153_33:                             #   Parent Loop BB153_21 Depth=1
                                        #     Parent Loop BB153_31 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a1, %lo(.L_MergedGlobals)(s9)
	bnez	a1, .LBB153_33
	j	.LBB153_31
.LBB153_34:                             #   in Loop: Header=BB153_21 Depth=1
	mv	s5, a0
	li	a0, 16
	call	rt_alloc_core
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(s9)
	beqz	a0, .LBB153_48
# %bb.35:                               #   in Loop: Header=BB153_21 Depth=1
	mv	s6, a0
	li	a1, 12
	mv	a0, s5
.LBB153_36:                             #   in Loop: Header=BB153_21 Depth=1
	sd	s3, 0(s6)
	sd	a1, 8(s6)
	addi	s5, s3, 12
.LBB153_37:                             #   in Loop: Header=BB153_21 Depth=1
	beq	a0, s11, .LBB153_20
# %bb.38:                               #   in Loop: Header=BB153_21 Depth=1
	beq	a0, s10, .LBB153_20
	j	.LBB153_47
.LBB153_39:
	sb	zero, 0(s3)
	sb	zero, 1(s3)
	sb	zero, 2(s3)
	sb	zero, 3(s3)
	sb	zero, 4(s3)
	sb	zero, 5(s3)
	sb	zero, 6(s3)
	sb	zero, 7(s3)
	sb	zero, 8(s3)
	sb	zero, 9(s3)
	sb	zero, 10(s3)
	sb	zero, 11(s3)
	srli	a1, a0, 8
	srli	a2, a0, 16
	srli	a3, a0, 24
	sb	a0, 0(s3)
	sb	a1, 1(s3)
	sb	a2, 2(s3)
	sb	a3, 3(s3)
	amoswap.w.aq	a0, s8, (s7)
	beqz	a0, .LBB153_44
# %bb.40:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB153_42
.LBB153_41:                             #   in Loop: Header=BB153_42 Depth=1
	#APP
	#NO_APP
.LBB153_42:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB153_41
# %bb.43:                               #   in Loop: Header=BB153_42 Depth=1
	amoswap.w.aq	a2, a1, (s7)
	bnez	a2, .LBB153_42
.LBB153_44:
	li	a0, 16
	call	rt_alloc_core
	mv	s6, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s6, .LBB153_48
# %bb.45:
	li	a0, 12
	sd	s3, 0(s6)
	sd	a0, 8(s6)
	j	.LBB153_47
.LBB153_46:
	li	a1, 12
	mv	a0, s4
	call	rt_net_err_hdr
	mv	s6, a0
.LBB153_47:
	mv	a0, s6
	ld	ra, 120(sp)                     # 8-byte Folded Reload
	ld	s0, 112(sp)                     # 8-byte Folded Reload
	ld	s1, 104(sp)                     # 8-byte Folded Reload
	ld	s2, 96(sp)                      # 8-byte Folded Reload
	ld	s3, 88(sp)                      # 8-byte Folded Reload
	ld	s4, 80(sp)                      # 8-byte Folded Reload
	ld	s5, 72(sp)                      # 8-byte Folded Reload
	ld	s6, 64(sp)                      # 8-byte Folded Reload
	ld	s7, 56(sp)                      # 8-byte Folded Reload
	ld	s8, 48(sp)                      # 8-byte Folded Reload
	ld	s9, 40(sp)                      # 8-byte Folded Reload
	ld	s10, 32(sp)                     # 8-byte Folded Reload
	ld	s11, 24(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 128
	ret
.LBB153_48:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end153:
	.size	lang_rt_os_net_recvfrom, .Lfunc_end153-lang_rt_os_net_recvfrom
                                        # -- End function
	.p2align	2                               # -- Begin function rt_net_err_hdr
	.type	rt_net_err_hdr,@function
rt_net_err_hdr:                         # @rt_net_err_hdr
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	mv	s1, a1
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (s4)
	mv	s3, a0
	beqz	a2, .LBB154_5
# %bb.1:
	lui	a0, %hi(.L_MergedGlobals)
	j	.LBB154_3
.LBB154_2:                              #   in Loop: Header=BB154_3 Depth=1
	#APP
	#NO_APP
.LBB154_3:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB154_2
# %bb.4:                                #   in Loop: Header=BB154_3 Depth=1
	amoswap.w.aq	a2, a1, (s4)
	bnez	a2, .LBB154_3
.LBB154_5:
	mv	a0, s1
	call	rt_alloc_core
	mv	s2, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s2, .LBB154_15
# %bb.6:
	add	a0, s2, s1
	mv	a1, s2
.LBB154_7:                              # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a0, .LBB154_7
# %bb.8:
	srli	a0, s3, 8
	srli	a1, s3, 16
	srli	a2, s3, 24
	sb	s3, 0(s2)
	sb	a0, 1(s2)
	sb	a1, 2(s2)
	sb	a2, 3(s2)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB154_13
# %bb.9:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB154_11
.LBB154_10:                             #   in Loop: Header=BB154_11 Depth=1
	#APP
	#NO_APP
.LBB154_11:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB154_10
# %bb.12:                               #   in Loop: Header=BB154_11 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB154_11
.LBB154_13:
	li	a0, 16
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB154_15
# %bb.14:
	sd	s2, 0(a0)
	sd	s1, 8(a0)
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.LBB154_15:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end154:
	.size	rt_net_err_hdr, .Lfunc_end154-rt_net_err_hdr
                                        # -- End function
	.globl	lang_rt_os_net_bind6            # -- Begin function lang_rt_os_net_bind6
	.p2align	2
	.type	lang_rt_os_net_bind6,@function
lang_rt_os_net_bind6:                   # @lang_rt_os_net_bind6
# %bb.0:
	li	a2, -22
	beqz	a1, .LBB155_4
# %bb.1:
	ld	a3, 0(a1)
	beqz	a3, .LBB155_4
# %bb.2:
	ld	a1, 8(a1)
	li	a4, 20
	bne	a1, a4, .LBB155_4
# %bb.3:
	lbu	a1, 2(a3)
	lbu	a4, 3(a3)
	or	a1, a4, a1
	beqz	a1, .LBB155_5
.LBB155_4:
	mv	a0, a2
	ret
.LBB155_5:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 48
	lbu	a1, 0(a3)
	lbu	a2, 1(a3)
	sb	zero, 0(sp)
	sb	zero, 1(sp)
	sb	zero, 2(sp)
	sb	zero, 3(sp)
	sb	zero, 4(sp)
	sb	zero, 5(sp)
	sb	zero, 6(sp)
	sb	zero, 7(sp)
	sb	zero, 8(sp)
	sb	zero, 9(sp)
	sb	zero, 10(sp)
	sb	zero, 11(sp)
	sb	zero, 12(sp)
	sb	zero, 13(sp)
	sb	zero, 14(sp)
	sb	zero, 15(sp)
	sb	zero, 16(sp)
	sb	zero, 17(sp)
	sb	zero, 18(sp)
	sb	zero, 19(sp)
	sb	zero, 20(sp)
	sb	zero, 21(sp)
	sb	zero, 22(sp)
	sb	zero, 23(sp)
	sb	zero, 24(sp)
	sb	zero, 25(sp)
	sb	zero, 26(sp)
	li	a4, 10
	sb	zero, 27(sp)
	sb	a4, 0(sp)
	sb	a2, 2(sp)
	sb	a1, 3(sp)
	lbu	a1, 4(a3)
	sb	a1, 8(sp)
	lbu	a1, 5(a3)
	sb	a1, 9(sp)
	lbu	a1, 6(a3)
	sb	a1, 10(sp)
	lbu	a1, 7(a3)
	sb	a1, 11(sp)
	lbu	a1, 8(a3)
	sb	a1, 12(sp)
	lbu	a1, 9(a3)
	sb	a1, 13(sp)
	lbu	a1, 10(a3)
	sb	a1, 14(sp)
	lbu	a1, 11(a3)
	sb	a1, 15(sp)
	lbu	a1, 12(a3)
	sb	a1, 16(sp)
	lbu	a1, 13(a3)
	sb	a1, 17(sp)
	lbu	a1, 14(a3)
	sb	a1, 18(sp)
	lbu	a1, 15(a3)
	sb	a1, 19(sp)
	lbu	a1, 16(a3)
	sb	a1, 20(sp)
	lbu	a1, 17(a3)
	sb	a1, 21(sp)
	lbu	a1, 18(a3)
	sb	a1, 22(sp)
	lbu	a3, 19(a3)
	mv	a1, sp
	li	a2, 28
	li	a7, 200
	sb	a3, 23(sp)
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end155:
	.size	lang_rt_os_net_bind6, .Lfunc_end155-lang_rt_os_net_bind6
                                        # -- End function
	.globl	lang_rt_os_net_connect6         # -- Begin function lang_rt_os_net_connect6
	.p2align	2
	.type	lang_rt_os_net_connect6,@function
lang_rt_os_net_connect6:                # @lang_rt_os_net_connect6
# %bb.0:
	addi	sp, sp, -80
	sd	ra, 72(sp)                      # 8-byte Folded Spill
	sd	s0, 64(sp)                      # 8-byte Folded Spill
	sd	s1, 56(sp)                      # 8-byte Folded Spill
	sd	s2, 48(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 80
	mv	s1, a0
	li	a0, -22
	beqz	a1, .LBB156_13
# %bb.1:
	ld	a2, 0(a1)
	beqz	a2, .LBB156_13
# %bb.2:
	ld	a3, 8(a1)
	li	a4, 24
	bne	a3, a4, .LBB156_13
# %bb.3:
	lbu	a3, 1(a2)
	lbu	a4, 2(a2)
	lbu	a5, 3(a2)
	lbu	a6, 0(a2)
	slli	a3, a3, 8
	slli	a4, a4, 16
	slliw	a5, a5, 24
	or	a3, a3, a6
	or	a4, a4, a5
	or	a6, a3, a4
	srliw	a3, a6, 16
	bnez	a3, .LBB156_13
# %bb.4:
	lbu	a3, 6(a2)
	lbu	a4, 7(a2)
	or	a3, a4, a3
	bnez	a3, .LBB156_13
# %bb.5:
	mv	t2, a1
	lbu	t0, 4(a2)
	lbu	t1, 5(a2)
	sd	zero, 16(sp)
	sd	zero, 24(sp)
	addi	a1, sp, 16
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB156_7
# %bb.6:
	ld	a0, 16(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 24(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB156_7:
	mv	a2, s1
	mv	a1, t2
	lui	a3, 244
	addi	a3, a3, 576
	mul	a3, a6, a3
	srli	a4, a0, 63
	addi	a4, a4, -1
	and	a3, a4, a3
	add	a0, a3, a0
	bltz	a0, .LBB156_13
# %bb.8:
	mv	a6, a0
	li	a3, 0
	li	a4, 0
	mv	a0, a2
	li	a5, 0
	sb	zero, 16(sp)
	sb	zero, 17(sp)
	sb	zero, 18(sp)
	sb	zero, 19(sp)
	sb	zero, 20(sp)
	sb	zero, 21(sp)
	sb	zero, 22(sp)
	sb	zero, 23(sp)
	sb	zero, 24(sp)
	sb	zero, 25(sp)
	sb	zero, 26(sp)
	sb	zero, 27(sp)
	sb	zero, 28(sp)
	sb	zero, 29(sp)
	sb	zero, 30(sp)
	sb	zero, 31(sp)
	sb	zero, 32(sp)
	sb	zero, 33(sp)
	sb	zero, 34(sp)
	sb	zero, 35(sp)
	sb	zero, 36(sp)
	sb	zero, 37(sp)
	sb	zero, 38(sp)
	sb	zero, 39(sp)
	sb	zero, 40(sp)
	sb	zero, 41(sp)
	sb	zero, 42(sp)
	sb	zero, 43(sp)
	slli	t1, t1, 8
	ld	a1, 0(a1)
	or	a2, t1, t0
	li	a7, 10
	srli	t0, a2, 8
	sb	a7, 16(sp)
	sb	t0, 18(sp)
	sb	a2, 19(sp)
	lbu	a2, 8(a1)
	sb	a2, 24(sp)
	lbu	a2, 9(a1)
	sb	a2, 25(sp)
	lbu	a2, 10(a1)
	sb	a2, 26(sp)
	lbu	a2, 11(a1)
	sb	a2, 27(sp)
	lbu	a2, 12(a1)
	sb	a2, 28(sp)
	lbu	a2, 13(a1)
	sb	a2, 29(sp)
	lbu	a2, 14(a1)
	sb	a2, 30(sp)
	lbu	a2, 15(a1)
	sb	a2, 31(sp)
	lbu	a2, 16(a1)
	sb	a2, 32(sp)
	lbu	a2, 17(a1)
	sb	a2, 33(sp)
	lbu	a2, 18(a1)
	sb	a2, 34(sp)
	lbu	a2, 19(a1)
	sb	a2, 35(sp)
	lbu	a2, 20(a1)
	sb	a2, 36(sp)
	lbu	a2, 21(a1)
	sb	a2, 37(sp)
	lbu	a2, 22(a1)
	sb	a2, 38(sp)
	lbu	a7, 23(a1)
	addi	a1, sp, 16
	li	a2, 28
	sb	a7, 39(sp)
	li	a7, 203
	#APP
	ecall
	#NO_APP
	li	a1, -115
	bne	a0, a1, .LBB156_13
# %bb.9:
	li	a1, 4
	mv	a0, s1
	mv	a2, a6
	li	s2, 4
	call	rt_net_wait_fd
	bltz	a0, .LBB156_13
# %bb.10:
	sw	zero, 12(sp)
	sw	s2, 8(sp)
	li	a1, 1
	li	a2, 4
	addi	a3, sp, 12
	addi	a4, sp, 8
	li	a7, 209
	li	a5, 0
	mv	a0, s1
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB156_13
# %bb.11:
	lw	a0, 12(sp)
	beqz	a0, .LBB156_13
# %bb.12:
	neg	a0, a0
.LBB156_13:
	ld	ra, 72(sp)                      # 8-byte Folded Reload
	ld	s0, 64(sp)                      # 8-byte Folded Reload
	ld	s1, 56(sp)                      # 8-byte Folded Reload
	ld	s2, 48(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 80
	ret
.Lfunc_end156:
	.size	lang_rt_os_net_connect6, .Lfunc_end156-lang_rt_os_net_connect6
                                        # -- End function
	.globl	lang_rt_os_net_sendto6          # -- Begin function lang_rt_os_net_sendto6
	.p2align	2
	.type	lang_rt_os_net_sendto6,@function
lang_rt_os_net_sendto6:                 # @lang_rt_os_net_sendto6
# %bb.0:
	addi	sp, sp, -112
	sd	ra, 104(sp)                     # 8-byte Folded Spill
	sd	s0, 96(sp)                      # 8-byte Folded Spill
	sd	s1, 88(sp)                      # 8-byte Folded Spill
	sd	s2, 80(sp)                      # 8-byte Folded Spill
	sd	s3, 72(sp)                      # 8-byte Folded Spill
	sd	s4, 64(sp)                      # 8-byte Folded Spill
	sd	s5, 56(sp)                      # 8-byte Folded Spill
	sd	s6, 48(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 112
	mv	s2, a0
	li	a0, -22
	beqz	a1, .LBB157_3
# %bb.1:
	mv	s1, a1
	ld	a1, 0(a1)
	beqz	a1, .LBB157_3
# %bb.2:
	ld	s3, 8(s1)
	li	a2, 24
	bgeu	s3, a2, .LBB157_4
.LBB157_3:
	ld	ra, 104(sp)                     # 8-byte Folded Reload
	ld	s0, 96(sp)                      # 8-byte Folded Reload
	ld	s1, 88(sp)                      # 8-byte Folded Reload
	ld	s2, 80(sp)                      # 8-byte Folded Reload
	ld	s3, 72(sp)                      # 8-byte Folded Reload
	ld	s4, 64(sp)                      # 8-byte Folded Reload
	ld	s5, 56(sp)                      # 8-byte Folded Reload
	ld	s6, 48(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 112
	ret
.LBB157_4:
	lbu	a2, 1(a1)
	lbu	a3, 2(a1)
	lbu	a4, 3(a1)
	lbu	a5, 0(a1)
	slli	a2, a2, 8
	slli	a3, a3, 16
	slliw	a4, a4, 24
	or	a2, a2, a5
	or	a3, a3, a4
	or	a6, a2, a3
	srliw	a2, a6, 16
	bnez	a2, .LBB157_3
# %bb.5:
	lbu	a2, 6(a1)
	lbu	a3, 7(a1)
	or	a2, a3, a2
	bnez	a2, .LBB157_3
# %bb.6:
	addi	s3, s3, -24
	lui	a0, 256
	bgeu	a0, s3, .LBB157_8
# %bb.7:
	li	a0, -7
	j	.LBB157_3
.LBB157_8:
	lbu	a0, 4(a1)
	lbu	a2, 5(a1)
	sb	zero, 0(sp)
	sb	zero, 1(sp)
	sb	zero, 2(sp)
	sb	zero, 3(sp)
	sb	zero, 4(sp)
	sb	zero, 5(sp)
	sb	zero, 6(sp)
	slli	a2, a2, 8
	sb	zero, 7(sp)
	or	a0, a2, a0
	sb	zero, 8(sp)
	sb	zero, 9(sp)
	sb	zero, 10(sp)
	sb	zero, 11(sp)
	sb	zero, 12(sp)
	sb	zero, 13(sp)
	sb	zero, 14(sp)
	sb	zero, 15(sp)
	sb	zero, 16(sp)
	sb	zero, 17(sp)
	sb	zero, 18(sp)
	sb	zero, 19(sp)
	sb	zero, 20(sp)
	sb	zero, 21(sp)
	sb	zero, 22(sp)
	sb	zero, 23(sp)
	sb	zero, 24(sp)
	sb	zero, 25(sp)
	sb	zero, 26(sp)
	sb	zero, 27(sp)
	li	a2, 10
	srli	a3, a0, 8
	sb	a2, 0(sp)
	sb	a3, 2(sp)
	sb	a0, 3(sp)
	lbu	a0, 8(a1)
	sb	a0, 8(sp)
	lbu	a0, 9(a1)
	sb	a0, 9(sp)
	lbu	a0, 10(a1)
	sb	a0, 10(sp)
	lbu	a0, 11(a1)
	sb	a0, 11(sp)
	lbu	a0, 12(a1)
	sb	a0, 12(sp)
	lbu	a0, 13(a1)
	sb	a0, 13(sp)
	lbu	a0, 14(a1)
	sb	a0, 14(sp)
	lbu	a0, 15(a1)
	sb	a0, 15(sp)
	lbu	a0, 16(a1)
	sb	a0, 16(sp)
	lbu	a0, 17(a1)
	sb	a0, 17(sp)
	lbu	a0, 18(a1)
	sb	a0, 18(sp)
	lbu	a0, 19(a1)
	sb	a0, 19(sp)
	lbu	a0, 20(a1)
	sb	a0, 20(sp)
	lbu	a0, 21(a1)
	sb	a0, 21(sp)
	lbu	a0, 22(a1)
	sb	a0, 22(sp)
	lbu	a2, 23(a1)
	addi	a1, sp, 32
	li	a7, 113
	li	a0, 1
	sb	a2, 23(sp)
	sd	zero, 32(sp)
	sd	zero, 40(sp)
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB157_10
# %bb.9:
	ld	a0, 32(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 40(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB157_10:
	lui	a1, 244
	addi	a1, a1, 576
	mul	a1, a6, a1
	srli	a2, a0, 63
	addi	a2, a2, -1
	and	a1, a2, a1
	add	s4, a1, a0
	bltz	s4, .LBB157_16
# %bb.11:
	li	a1, 4
	mv	a0, s2
	mv	a2, s4
	call	rt_net_wait_fd
	bltz	a0, .LBB157_3
# %bb.12:
	li	s5, -4
	li	s6, -11
	j	.LBB157_14
.LBB157_13:                             #   in Loop: Header=BB157_14 Depth=1
	li	a1, 4
	mv	a0, s2
	mv	a2, s4
	call	rt_net_wait_fd
	bltz	a0, .LBB157_3
.LBB157_14:                             # =>This Inner Loop Header: Depth=1
	ld	a1, 0(s1)
	lui	a3, 4
	mv	a4, sp
	li	a5, 28
	li	a7, 206
	addi	a1, a1, 24
	mv	a2, s3
	mv	a0, s2
	#APP
	ecall
	#NO_APP
	beq	a0, s5, .LBB157_13
# %bb.15:                               #   in Loop: Header=BB157_14 Depth=1
	beq	a0, s6, .LBB157_13
	j	.LBB157_3
.LBB157_16:
	mv	a0, s4
	j	.LBB157_3
.Lfunc_end157:
	.size	lang_rt_os_net_sendto6, .Lfunc_end157-lang_rt_os_net_sendto6
                                        # -- End function
	.globl	lang_rt_os_net_recvfrom6        # -- Begin function lang_rt_os_net_recvfrom6
	.p2align	2
	.type	lang_rt_os_net_recvfrom6,@function
lang_rt_os_net_recvfrom6:               # @lang_rt_os_net_recvfrom6
# %bb.0:
	addi	sp, sp, -144
	sd	ra, 136(sp)                     # 8-byte Folded Spill
	sd	s0, 128(sp)                     # 8-byte Folded Spill
	sd	s1, 120(sp)                     # 8-byte Folded Spill
	sd	s2, 112(sp)                     # 8-byte Folded Spill
	sd	s3, 104(sp)                     # 8-byte Folded Spill
	sd	s4, 96(sp)                      # 8-byte Folded Spill
	sd	s5, 88(sp)                      # 8-byte Folded Spill
	sd	s6, 80(sp)                      # 8-byte Folded Spill
	sd	s7, 72(sp)                      # 8-byte Folded Spill
	sd	s8, 64(sp)                      # 8-byte Folded Spill
	sd	s9, 56(sp)                      # 8-byte Folded Spill
	sd	s10, 48(sp)                     # 8-byte Folded Spill
	sd	s11, 40(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 144
	beqz	a1, .LBB158_7
# %bb.1:
	mv	s1, a0
	ld	a0, 0(a1)
	beqz	a0, .LBB158_7
# %bb.2:
	ld	a1, 8(a1)
	li	a2, 8
	bne	a1, a2, .LBB158_7
# %bb.3:
	lbu	a1, 1(a0)
	lbu	a2, 2(a0)
	lbu	a3, 3(a0)
	lbu	a4, 0(a0)
	slli	a1, a1, 8
	slli	a2, a2, 16
	slliw	a3, a3, 24
	or	a1, a1, a4
	or	a2, a2, a3
	or	a6, a1, a2
	srliw	a1, a6, 16
	bnez	a1, .LBB158_7
# %bb.4:
	lbu	a1, 5(a0)
	lbu	a2, 6(a0)
	lbu	a3, 7(a0)
	lbu	a0, 4(a0)
	slli	a1, a1, 8
	slli	a2, a2, 16
	slliw	a3, a3, 24
	or	a0, a1, a0
	or	a2, a2, a3
	or	s2, a0, a2
	blez	s2, .LBB158_7
# %bb.5:
	lui	a0, 256
	addi	a0, a0, 1
	bltu	s2, a0, .LBB158_9
# %bb.6:
	li	a0, -7
	j	.LBB158_8
.LBB158_7:
	li	a0, -22
.LBB158_8:
	li	a1, 24
	ld	ra, 136(sp)                     # 8-byte Folded Reload
	ld	s0, 128(sp)                     # 8-byte Folded Reload
	ld	s1, 120(sp)                     # 8-byte Folded Reload
	ld	s2, 112(sp)                     # 8-byte Folded Reload
	ld	s3, 104(sp)                     # 8-byte Folded Reload
	ld	s4, 96(sp)                      # 8-byte Folded Reload
	ld	s5, 88(sp)                      # 8-byte Folded Reload
	ld	s6, 80(sp)                      # 8-byte Folded Reload
	ld	s7, 72(sp)                      # 8-byte Folded Reload
	ld	s8, 64(sp)                      # 8-byte Folded Reload
	ld	s9, 56(sp)                      # 8-byte Folded Reload
	ld	s10, 48(sp)                     # 8-byte Folded Reload
	ld	s11, 40(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 144
	tail	rt_net_err_hdr
.LBB158_9:
	sd	zero, 8(sp)
	sd	zero, 16(sp)
	addi	a1, sp, 8
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB158_11
# %bb.10:
	ld	a0, 8(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 16(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB158_11:
	lui	a1, 244
	addi	a1, a1, 576
	mul	a1, a6, a1
	srli	a2, a0, 63
	addi	a2, a2, -1
	and	a1, a2, a1
	add	s4, a1, a0
	bltz	s4, .LBB158_51
# %bb.12:
	lui	s7, %hi(.L_MergedGlobals)
	addi	s7, s7, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (s7)
	addi	a0, s2, 24
	beqz	a2, .LBB158_17
# %bb.13:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB158_15
.LBB158_14:                             #   in Loop: Header=BB158_15 Depth=1
	#APP
	#NO_APP
.LBB158_15:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB158_14
# %bb.16:                               #   in Loop: Header=BB158_15 Depth=1
	amoswap.w.aq	a3, a1, (s7)
	bnez	a3, .LBB158_15
.LBB158_17:
	call	rt_alloc_core
	mv	s3, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s3, .LBB158_53
# %bb.18:
	li	a1, 1
	mv	a0, s1
	mv	a2, s4
	li	s8, 1
	call	rt_net_wait_fd
	bltz	a0, .LBB158_44
# %bb.19:
	addi	s5, s3, 24
	li	s10, -11
	li	s11, -4
	lui	s9, %hi(.L_MergedGlobals)
                                        # implicit-def: $x22
	j	.LBB158_21
.LBB158_20:                             #   in Loop: Header=BB158_21 Depth=1
	li	a1, 1
	mv	a0, s1
	mv	a2, s4
	call	rt_net_wait_fd
	bltz	a0, .LBB158_44
.LBB158_21:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB158_34 Depth 2
                                        #       Child Loop BB158_36 Depth 3
                                        #     Child Loop BB158_26 Depth 2
                                        #       Child Loop BB158_28 Depth 3
                                        #     Child Loop BB158_30 Depth 2
                                        #       Child Loop BB158_32 Depth 3
	sb	zero, 8(sp)
	sb	zero, 9(sp)
	sb	zero, 10(sp)
	sb	zero, 11(sp)
	sb	zero, 12(sp)
	sb	zero, 13(sp)
	sb	zero, 14(sp)
	sb	zero, 15(sp)
	sb	zero, 16(sp)
	sb	zero, 17(sp)
	sb	zero, 18(sp)
	sb	zero, 19(sp)
	sb	zero, 20(sp)
	sb	zero, 21(sp)
	sb	zero, 22(sp)
	sb	zero, 23(sp)
	sb	zero, 24(sp)
	sb	zero, 25(sp)
	sb	zero, 26(sp)
	sb	zero, 27(sp)
	sb	zero, 28(sp)
	sb	zero, 29(sp)
	sb	zero, 30(sp)
	sb	zero, 31(sp)
	sb	zero, 32(sp)
	sb	zero, 33(sp)
	sb	zero, 34(sp)
	sb	zero, 35(sp)
	li	a0, 28
	sw	a0, 4(sp)
	addi	a4, sp, 8
	addi	a5, sp, 4
	li	a7, 207
	mv	a1, s5
	mv	a2, s2
	li	a3, 0
	mv	a0, s1
	#APP
	ecall
	#NO_APP
	beq	a0, s10, .LBB158_42
# %bb.22:                               #   in Loop: Header=BB158_21 Depth=1
	beq	a0, s11, .LBB158_42
# %bb.23:                               #   in Loop: Header=BB158_21 Depth=1
	bltz	a0, .LBB158_29
# %bb.24:                               #   in Loop: Header=BB158_21 Depth=1
	lhu	a1, 8(sp)
	li	a2, 10
	bne	a1, a2, .LBB158_33
# %bb.25:                               #   in Loop: Header=BB158_21 Depth=1
	srli	a1, a0, 8
	srli	a2, a0, 16
	srli	a3, a0, 24
	sb	a0, 0(s3)
	sb	a1, 1(s3)
	sb	a2, 2(s3)
	sb	a3, 3(s3)
	lhu	a1, 10(sp)
	srli	a2, a1, 8
	sb	a2, 4(s3)
	sb	a1, 5(s3)
	sb	zero, 6(s3)
	sb	zero, 7(s3)
	lbu	a1, 16(sp)
	sb	a1, 8(s3)
	lbu	a1, 17(sp)
	sb	a1, 9(s3)
	lbu	a1, 18(sp)
	sb	a1, 10(s3)
	lbu	a1, 19(sp)
	sb	a1, 11(s3)
	lbu	a1, 20(sp)
	sb	a1, 12(s3)
	lbu	a1, 21(sp)
	sb	a1, 13(s3)
	lbu	a1, 22(sp)
	sb	a1, 14(s3)
	lbu	a1, 23(sp)
	sb	a1, 15(s3)
	lbu	a1, 24(sp)
	sb	a1, 16(s3)
	lbu	a1, 25(sp)
	sb	a1, 17(s3)
	lbu	a1, 26(sp)
	sb	a1, 18(s3)
	lbu	a1, 27(sp)
	sb	a1, 19(s3)
	lbu	a1, 28(sp)
	sb	a1, 20(s3)
	lbu	a1, 29(sp)
	sb	a1, 21(s3)
	lbu	a1, 30(sp)
	sb	a1, 22(s3)
	lbu	a1, 31(sp)
	sb	a1, 23(s3)
.LBB158_26:                             #   Parent Loop BB158_21 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB158_28 Depth 3
	amoswap.w.aq	a1, s8, (s7)
	beqz	a1, .LBB158_39
# %bb.27:                               #   in Loop: Header=BB158_26 Depth=2
	lw	a1, %lo(.L_MergedGlobals)(s9)
	beqz	a1, .LBB158_26
.LBB158_28:                             #   Parent Loop BB158_21 Depth=1
                                        #     Parent Loop BB158_26 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a1, %lo(.L_MergedGlobals)(s9)
	bnez	a1, .LBB158_28
	j	.LBB158_26
.LBB158_29:                             #   in Loop: Header=BB158_21 Depth=1
	sb	zero, 0(s3)
	sb	zero, 1(s3)
	sb	zero, 2(s3)
	sb	zero, 3(s3)
	sb	zero, 4(s3)
	sb	zero, 5(s3)
	sb	zero, 6(s3)
	sb	zero, 7(s3)
	sb	zero, 8(s3)
	sb	zero, 9(s3)
	sb	zero, 10(s3)
	sb	zero, 11(s3)
	sb	zero, 12(s3)
	sb	zero, 13(s3)
	sb	zero, 14(s3)
	sb	zero, 15(s3)
	sb	zero, 16(s3)
	sb	zero, 17(s3)
	sb	zero, 18(s3)
	sb	zero, 19(s3)
	sb	zero, 20(s3)
	sb	zero, 21(s3)
	sb	zero, 22(s3)
	sb	zero, 23(s3)
	srli	a1, a0, 8
	srli	a2, a0, 16
	srli	a3, a0, 24
	sb	a0, 0(s3)
	sb	a1, 1(s3)
	sb	a2, 2(s3)
	sb	a3, 3(s3)
.LBB158_30:                             #   Parent Loop BB158_21 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB158_32 Depth 3
	amoswap.w.aq	a1, s8, (s7)
	bnez	a1, .LBB158_32
	j	.LBB158_37
.LBB158_31:                             #   in Loop: Header=BB158_32 Depth=3
	#APP
	#NO_APP
.LBB158_32:                             #   Parent Loop BB158_21 Depth=1
                                        #     Parent Loop BB158_30 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a1, %lo(.L_MergedGlobals)(s9)
	bnez	a1, .LBB158_31
	j	.LBB158_30
.LBB158_33:                             #   in Loop: Header=BB158_21 Depth=1
	sb	zero, 0(s3)
	sb	zero, 1(s3)
	sb	zero, 2(s3)
	sb	zero, 3(s3)
	sb	zero, 4(s3)
	sb	zero, 5(s3)
	sb	zero, 6(s3)
	sb	zero, 7(s3)
	sb	zero, 8(s3)
	sb	zero, 9(s3)
	sb	zero, 10(s3)
	sb	zero, 11(s3)
	sb	zero, 12(s3)
	sb	zero, 13(s3)
	sb	zero, 14(s3)
	sb	zero, 15(s3)
	sb	zero, 16(s3)
	sb	zero, 17(s3)
	sb	zero, 18(s3)
	sb	zero, 19(s3)
	sb	zero, 20(s3)
	sb	zero, 21(s3)
	sb	zero, 22(s3)
	sb	zero, 23(s3)
	li	a1, 159
	sb	a1, 0(s3)
	li	a1, -1
	sb	a1, 1(s3)
	sb	a1, 2(s3)
	sb	a1, 3(s3)
.LBB158_34:                             #   Parent Loop BB158_21 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB158_36 Depth 3
	amoswap.w.aq	a1, s8, (s7)
	beqz	a1, .LBB158_37
# %bb.35:                               #   in Loop: Header=BB158_34 Depth=2
	lw	a1, %lo(.L_MergedGlobals)(s9)
	beqz	a1, .LBB158_34
.LBB158_36:                             #   Parent Loop BB158_21 Depth=1
                                        #     Parent Loop BB158_34 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a1, %lo(.L_MergedGlobals)(s9)
	bnez	a1, .LBB158_36
	j	.LBB158_34
.LBB158_37:                             #   in Loop: Header=BB158_21 Depth=1
	mv	s5, a0
	li	a0, 16
	call	rt_alloc_core
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(s9)
	beqz	a0, .LBB158_53
# %bb.38:                               #   in Loop: Header=BB158_21 Depth=1
	mv	s6, a0
	li	a1, 24
	mv	a0, s5
	j	.LBB158_41
.LBB158_39:                             #   in Loop: Header=BB158_21 Depth=1
	mv	s5, a0
	li	a0, 16
	call	rt_alloc_core
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(s9)
	beqz	a0, .LBB158_53
# %bb.40:                               #   in Loop: Header=BB158_21 Depth=1
	mv	s6, a0
	mv	a0, s5
	addi	a1, s5, 24
.LBB158_41:                             #   in Loop: Header=BB158_21 Depth=1
	sd	s3, 0(s6)
	sd	a1, 8(s6)
	addi	s5, s3, 24
.LBB158_42:                             #   in Loop: Header=BB158_21 Depth=1
	beq	a0, s11, .LBB158_20
# %bb.43:                               #   in Loop: Header=BB158_21 Depth=1
	beq	a0, s10, .LBB158_20
	j	.LBB158_52
.LBB158_44:
	sb	zero, 0(s3)
	sb	zero, 1(s3)
	sb	zero, 2(s3)
	sb	zero, 3(s3)
	sb	zero, 4(s3)
	sb	zero, 5(s3)
	sb	zero, 6(s3)
	sb	zero, 7(s3)
	sb	zero, 8(s3)
	sb	zero, 9(s3)
	sb	zero, 10(s3)
	sb	zero, 11(s3)
	sb	zero, 12(s3)
	sb	zero, 13(s3)
	sb	zero, 14(s3)
	sb	zero, 15(s3)
	sb	zero, 16(s3)
	sb	zero, 17(s3)
	sb	zero, 18(s3)
	sb	zero, 19(s3)
	sb	zero, 20(s3)
	sb	zero, 21(s3)
	sb	zero, 22(s3)
	sb	zero, 23(s3)
	srli	a1, a0, 8
	srli	a2, a0, 16
	srli	a3, a0, 24
	sb	a0, 0(s3)
	sb	a1, 1(s3)
	sb	a2, 2(s3)
	sb	a3, 3(s3)
	amoswap.w.aq	a0, s8, (s7)
	beqz	a0, .LBB158_49
# %bb.45:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB158_47
.LBB158_46:                             #   in Loop: Header=BB158_47 Depth=1
	#APP
	#NO_APP
.LBB158_47:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB158_46
# %bb.48:                               #   in Loop: Header=BB158_47 Depth=1
	amoswap.w.aq	a2, a1, (s7)
	bnez	a2, .LBB158_47
.LBB158_49:
	li	a0, 16
	call	rt_alloc_core
	mv	s6, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s6, .LBB158_53
# %bb.50:
	li	a0, 24
	sd	s3, 0(s6)
	sd	a0, 8(s6)
	j	.LBB158_52
.LBB158_51:
	li	a1, 24
	mv	a0, s4
	call	rt_net_err_hdr
	mv	s6, a0
.LBB158_52:
	mv	a0, s6
	ld	ra, 136(sp)                     # 8-byte Folded Reload
	ld	s0, 128(sp)                     # 8-byte Folded Reload
	ld	s1, 120(sp)                     # 8-byte Folded Reload
	ld	s2, 112(sp)                     # 8-byte Folded Reload
	ld	s3, 104(sp)                     # 8-byte Folded Reload
	ld	s4, 96(sp)                      # 8-byte Folded Reload
	ld	s5, 88(sp)                      # 8-byte Folded Reload
	ld	s6, 80(sp)                      # 8-byte Folded Reload
	ld	s7, 72(sp)                      # 8-byte Folded Reload
	ld	s8, 64(sp)                      # 8-byte Folded Reload
	ld	s9, 56(sp)                      # 8-byte Folded Reload
	ld	s10, 48(sp)                     # 8-byte Folded Reload
	ld	s11, 40(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 144
	ret
.LBB158_53:
	lui	a0, %hi(rt_msg_oom)
	addi	a0, a0, %lo(rt_msg_oom)
	call	lang_rt_fatal
.Lfunc_end158:
	.size	lang_rt_os_net_recvfrom6, .Lfunc_end158-lang_rt_os_net_recvfrom6
                                        # -- End function
	.globl	lang_rt_os_net_close            # -- Begin function lang_rt_os_net_close
	.p2align	2
	.type	lang_rt_os_net_close,@function
lang_rt_os_net_close:                   # @lang_rt_os_net_close
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a7, 57
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end159:
	.size	lang_rt_os_net_close, .Lfunc_end159-lang_rt_os_net_close
                                        # -- End function
	.globl	lang_rt_os_net_local_port       # -- Begin function lang_rt_os_net_local_port
	.p2align	2
	.type	lang_rt_os_net_local_port,@function
lang_rt_os_net_local_port:              # @lang_rt_os_net_local_port
# %bb.0:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 64
	sb	zero, 16(sp)
	sb	zero, 17(sp)
	sb	zero, 18(sp)
	sb	zero, 19(sp)
	sb	zero, 20(sp)
	sb	zero, 21(sp)
	sb	zero, 22(sp)
	sb	zero, 23(sp)
	sb	zero, 24(sp)
	sb	zero, 25(sp)
	sb	zero, 26(sp)
	sb	zero, 27(sp)
	sb	zero, 28(sp)
	sb	zero, 29(sp)
	sb	zero, 30(sp)
	sb	zero, 31(sp)
	sb	zero, 32(sp)
	sb	zero, 33(sp)
	sb	zero, 34(sp)
	sb	zero, 35(sp)
	sb	zero, 36(sp)
	sb	zero, 37(sp)
	sb	zero, 38(sp)
	sb	zero, 39(sp)
	sb	zero, 40(sp)
	sb	zero, 41(sp)
	sb	zero, 42(sp)
	sb	zero, 43(sp)
	li	a1, 28
	sw	a1, 12(sp)
	addi	a1, sp, 16
	addi	a2, sp, 12
	li	a7, 204
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB160_2
# %bb.1:
	lhu	a0, 18(sp)
	srli	a1, a0, 8
	slli	a0, a0, 8
	or	a0, a0, a1
	slli	a0, a0, 48
	srli	a0, a0, 48
.LBB160_2:
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 64
	ret
.Lfunc_end160:
	.size	lang_rt_os_net_local_port, .Lfunc_end160-lang_rt_os_net_local_port
                                        # -- End function
	.p2align	2                               # -- Begin function rt_thread_body
	.type	rt_thread_body,@function
rt_thread_body:                         # @rt_thread_body
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	s1, a0
	li	a7, 178
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	li	a0, 0
	#APP
	ecall
	#NO_APP
	blez	a0, .LBB161_2
# %bb.1:
	fence	rw, w
	sw	a0, 20(s1)
.LBB161_2:
	ld	a1, 32(s1)
	addi	s2, s1, 2047
	beqz	a1, .LBB161_4
# %bb.3:
	ld	a0, 40(s1)
	jalr	a1
.LBB161_4:
	ld	a0, 97(s2)
	mv	a6, s1
	beqz	a0, .LBB161_6
# %bb.5:
	mv	a6, a0
.LBB161_6:
	lwu	t0, 233(s2)
	sw	zero, 233(s2)
	beqz	t0, .LBB161_20
# %bb.7:
	li	t1, 0
	lui	a2, 524288
	li	t2, 1
	addiw	a2, a2, -1
	li	a7, 98
	li	a4, 0
	li	a5, 0
	j	.LBB161_11
.LBB161_8:                              #   in Loop: Header=BB161_11 Depth=1
	lw	a1, 12(a0)
	beqz	a1, .LBB161_16
.LBB161_9:                              #   in Loop: Header=BB161_11 Depth=1
	fence	rw, w
	sw	zero, 8(a0)
.LBB161_10:                             #   in Loop: Header=BB161_11 Depth=1
	addi	t1, t1, 1
	beq	t1, t0, .LBB161_20
.LBB161_11:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB161_13 Depth 2
                                        #       Child Loop BB161_15 Depth 3
	slli	a0, t1, 3
	add	a0, s2, a0
	ld	a0, 105(a0)
	beqz	a0, .LBB161_10
# %bb.12:                               #   in Loop: Header=BB161_11 Depth=1
	addi	a1, a0, 8
.LBB161_13:                             #   Parent Loop BB161_11 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB161_15 Depth 3
	amoswap.w.aq	a3, t2, (a1)
	bnez	a3, .LBB161_15
	j	.LBB161_8
.LBB161_14:                             #   in Loop: Header=BB161_15 Depth=3
	#APP
	#NO_APP
.LBB161_15:                             #   Parent Loop BB161_11 Depth=1
                                        #     Parent Loop BB161_13 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a3, 8(a0)
	bnez	a3, .LBB161_14
	j	.LBB161_13
.LBB161_16:                             #   in Loop: Header=BB161_11 Depth=1
	lw	a1, 20(a0)
	beqz	a1, .LBB161_9
# %bb.17:                               #   in Loop: Header=BB161_11 Depth=1
	ld	a1, 56(a0)
	bne	a1, a6, .LBB161_9
# %bb.18:                               #   in Loop: Header=BB161_11 Depth=1
	sw	t2, 40(a0)
	lw	a1, 48(a0)
	addi	a1, a1, 1
	sw	a1, 48(a0)
	lw	a1, 24(a0)
	fence	rw, w
	sw	zero, 8(a0)
	beqz	a1, .LBB161_10
# %bb.19:                               #   in Loop: Header=BB161_11 Depth=1
	addi	a0, a0, 48
	li	a1, 1
	li	a3, 0
	#APP
	ecall
	#NO_APP
	j	.LBB161_10
.LBB161_20:
	addi	a0, s1, 24
	fence	rw, w
	li	a1, 1
	lui	a2, 524288
	sw	a1, 24(s1)
	addiw	a2, a2, -1
	li	a1, 1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a7, 93
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a0, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB161_21:                             # =>This Inner Loop Header: Depth=1
	j	.LBB161_21
.Lfunc_end161:
	.size	rt_thread_body, .Lfunc_end161-rt_thread_body
                                        # -- End function
	.globl	lang_rt_thread_spawn            # -- Begin function lang_rt_thread_spawn
	.p2align	2
	.type	lang_rt_thread_spawn,@function
lang_rt_thread_spawn:                   # @lang_rt_thread_spawn
# %bb.0:
	beqz	a0, .LBB162_8
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	call	rt_tcb_alloc
	beqz	a0, .LBB162_9
# %bb.2:
	mv	s1, a0
	lui	s3, %hi(.L_MergedGlobals)
	addi	s3, s3, %lo(.L_MergedGlobals)
	addi	s2, s3, 224
	mv	a0, s2
	mv	a1, s1
	call	rt_table_insert
	bltz	a0, .LBB162_10
# %bb.3:
	ld	a1, 64(s1)
	ld	a2, 72(s1)
	add	a1, a2, a1
	addi	a4, s1, 20
	lui	a5, 721
	addi	a5, a5, -256
	li	a2, 0
	mv	a3, s1
	mv	s4, a0
	mv	a0, a5
	mv	a5, s1
	call	rt_clone_thread
	mv	a1, s4
	bgez	a0, .LBB162_21
# %bb.4:
	li	a2, 1
.LBB162_5:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB162_7 Depth 2
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB162_7
	j	.LBB162_13
.LBB162_6:                              #   in Loop: Header=BB162_7 Depth=2
	#APP
	#NO_APP
.LBB162_7:                              #   Parent Loop BB162_5 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 224(s3)
	bnez	a3, .LBB162_6
	j	.LBB162_5
.LBB162_8:
	li	a0, -22
	ret
.LBB162_9:
	li	a1, -12
	j	.LBB162_21
.LBB162_10:
	mv	a6, a0
	ld	a0, 48(s1)
	beqz	a0, .LBB162_12
# %bb.11:
	ld	a1, 56(s1)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(s1)
.LBB162_12:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
	j	.LBB162_20
.LBB162_13:
	ld	a3, 232(s3)
	beqz	a3, .LBB162_17
# %bb.14:
	slli	a2, a1, 52
	ld	a4, 240(s3)
	srli	a5, a1, 31
	lui	a6, 255
	and	a5, a5, a6
	srli	a2, a2, 52
	or	a2, a5, a2
	bgeu	a2, a4, .LBB162_17
# %bb.15:
	slli	a4, a2, 4
	add	a3, a3, a4
	ld	a4, 0(a3)
	bne	a4, s1, .LBB162_17
# %bb.16:
	ld	a4, 8(a3)
	srli	a1, a1, 12
	xor	a1, a4, a1
	slli	a1, a1, 33
	beqz	a1, .LBB162_22
.LBB162_17:
	mv	a6, a0
	fence	rw, w
	sw	zero, 224(s3)
	ld	a0, 48(s1)
	beqz	a0, .LBB162_19
# %bb.18:
	ld	a1, 56(s1)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(s1)
.LBB162_19:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB162_20:
	mv	a1, a6
.LBB162_21:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	mv	a0, a1
	ret
.LBB162_22:
	lui	a1, 524288
	addi	a4, a4, 1
	sd	a2, 248(s3)
	addiw	a1, a1, -1
	and	a1, a4, a1
	sd	zero, 0(a3)
	sd	a1, 8(a3)
	fence	rw, w
	sw	zero, 224(s3)
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	li	a2, 1
	bne	a1, a2, .LBB162_24
# %bb.23:
	mv	s2, a0
	mv	a0, s1
	call	rt_tcb_free
	mv	a1, s2
	j	.LBB162_21
.LBB162_24:
	mv	a1, a0
	j	.LBB162_21
.Lfunc_end162:
	.size	lang_rt_thread_spawn, .Lfunc_end162-lang_rt_thread_spawn
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_tcb_alloc
.LCPI163_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.p2align	2
	.type	rt_tcb_alloc,@function
rt_tcb_alloc:                           # @rt_tcb_alloc
# %bb.0:
	mv	a6, a1
	mv	t0, a0
	lui	a1, 1
	li	a2, 3
	li	a3, 34
	li	a4, -1
	li	a7, 222
	li	a5, 0
	li	a0, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB163_6
# %bb.1:
	mv	t1, a0
	lui	a1, 129
	li	a2, 3
	li	a3, 34
	li	a4, -1
	li	a7, 222
	li	a5, 0
	li	a0, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB163_7
# %bb.2:
	mv	t2, a0
	lui	a1, 1
	li	a7, 226
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB163_8
# %bb.3:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a0, t1
	add	a1, t1, a1
	mv	a2, t1
.LBB163_4:                              # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a2)
	addi	a2, a2, 1
	bne	a2, a1, .LBB163_4
# %bb.5:
	lui	a1, %hi(.LCPI163_0)
	ld	a1, %lo(.LCPI163_0)(a1)
	li	a2, 1
	lui	a3, 129
	lui	a4, 1
	sd	a2, 0(a0)
	sd	a1, 8(a0)
	sd	t0, 32(a0)
	sd	a6, 40(a0)
	lui	a1, 128
	add	a4, t2, a4
	sd	t2, 48(a0)
	sd	a3, 56(a0)
	sd	a4, 64(a0)
	sd	a1, 72(a0)
	sw	zero, 24(a0)
	sw	zero, 16(a0)
	sw	zero, 20(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB163_6:
	li	a0, 0
	ret
.LBB163_7:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, t1
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, 0
	ret
.LBB163_8:
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, t2
	lui	a1, 129
	li	a7, 215
	#APP
	ecall
	#NO_APP
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, t1
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, 0
	ret
.Lfunc_end163:
	.size	rt_tcb_alloc, .Lfunc_end163-rt_tcb_alloc
                                        # -- End function
	.p2align	2                               # -- Begin function rt_table_insert
	.type	rt_table_insert,@function
rt_table_insert:                        # @rt_table_insert
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	mv	a6, a0
	li	a0, 1
	amoswap.w.aq	a2, a0, (a6)
	mv	t0, a1
	bnez	a2, .LBB164_2
	j	.LBB164_4
.LBB164_1:                              #   in Loop: Header=BB164_2 Depth=1
	#APP
	#NO_APP
.LBB164_2:                              # =>This Inner Loop Header: Depth=1
	lw	a1, 0(a6)
	bnez	a1, .LBB164_1
# %bb.3:                                #   in Loop: Header=BB164_2 Depth=1
	amoswap.w.aq	a1, a0, (a6)
	bnez	a1, .LBB164_2
.LBB164_4:
	ld	t1, 8(a6)
	beqz	t1, .LBB164_6
# %bb.5:
	ld	t3, 16(a6)
	ld	t4, 24(a6)
	j	.LBB164_9
.LBB164_6:
	lui	a1, 256
	li	a2, 3
	li	a3, 34
	li	a4, -1
	li	a7, 222
	li	a5, 0
	li	a0, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB164_19
# %bb.7:
	mv	t1, a0
	li	t4, 0
	lui	t3, 16
	sd	a0, 8(a6)
	sd	t3, 16(a6)
	sd	zero, 24(a6)
	j	.LBB164_9
.LBB164_8:                              #   in Loop: Header=BB164_9 Depth=1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	mv	a0, t1
	li	t4, 0
	li	a7, 215
	#APP
	ecall
	#NO_APP
	slli	t3, t3, 1
	sd	t2, 8(a6)
	sd	t3, 16(a6)
	sd	zero, 24(a6)
	mv	t1, t2
.LBB164_9:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB164_11 Depth 2
                                        #     Child Loop BB164_18 Depth 2
	beqz	t3, .LBB164_15
# %bb.10:                               #   in Loop: Header=BB164_9 Depth=1
	mv	a0, t3
.LBB164_11:                             #   Parent Loop BB164_9 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	slli	a1, t4, 4
	add	a1, t1, a1
	ld	a2, 0(a1)
	beqz	a2, .LBB164_13
# %bb.12:                               #   in Loop: Header=BB164_11 Depth=2
	addi	t4, t4, 1
	sltu	a1, t4, t3
	neg	a1, a1
	addi	a0, a0, -1
	and	t4, a1, t4
	bnez	a0, .LBB164_11
	j	.LBB164_14
.LBB164_13:                             #   in Loop: Header=BB164_9 Depth=1
	addi	a0, t4, 1
	bnez	a0, .LBB164_21
.LBB164_14:                             #   in Loop: Header=BB164_9 Depth=1
	srli	a0, t3, 20
	bnez	a0, .LBB164_19
.LBB164_15:                             #   in Loop: Header=BB164_9 Depth=1
	slli	a1, t3, 5
	li	a2, 3
	li	a3, 34
	li	a4, -1
	li	a7, 222
	li	a5, 0
	li	a0, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB164_19
# %bb.16:                               #   in Loop: Header=BB164_9 Depth=1
	mv	t2, a0
	slli	a1, t3, 4
	beqz	t3, .LBB164_8
# %bb.17:                               #   in Loop: Header=BB164_9 Depth=1
	add	a0, t1, a1
	mv	a2, t2
	mv	a3, t1
.LBB164_18:                             #   Parent Loop BB164_9 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	ld	a4, 8(a3)
	sd	a4, 8(a2)
	ld	a4, 0(a3)
	addi	a3, a3, 16
	sd	a4, 0(a2)
	addi	a2, a2, 16
	bne	a3, a0, .LBB164_18
	j	.LBB164_8
.LBB164_19:
	li	a0, -11
.LBB164_20:
	fence	rw, w
	sw	zero, 0(a6)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB164_21:
	sd	t0, 0(a1)
	ld	a1, 8(a1)
	slli	a2, t4, 52
	slli	t4, t4, 31
	li	a3, 255
	sltu	a4, a0, t3
	srli	a2, a2, 52
	slli	a3, a3, 43
	neg	a4, a4
	slli	a1, a1, 33
	and	a3, t4, a3
	srli	a1, a1, 21
	or	a2, a3, a2
	and	a4, a4, a0
	or	a0, a2, a1
	sd	a4, 24(a6)
	j	.LBB164_20
.Lfunc_end164:
	.size	rt_table_insert, .Lfunc_end164-rt_table_insert
                                        # -- End function
	.p2align	2                               # -- Begin function rt_tcb_unmap
	.type	rt_tcb_unmap,@function
rt_tcb_unmap:                           # @rt_tcb_unmap
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	beqz	a0, .LBB165_4
# %bb.1:
	ld	a5, 48(a0)
	beqz	a5, .LBB165_3
# %bb.2:
	ld	a1, 56(a0)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a6, a0
	mv	a0, a5
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, a6
	sd	zero, 48(a6)
.LBB165_3:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB165_4:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end165:
	.size	rt_tcb_unmap, .Lfunc_end165-rt_tcb_unmap
                                        # -- End function
	.p2align	2                               # -- Begin function rt_table_unlink
	.type	rt_table_unlink,@function
rt_table_unlink:                        # @rt_table_unlink
# %bb.0:
	srli	a3, a1, 51
	bnez	a3, .LBB166_5
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 1
.LBB166_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB166_4 Depth 2
	amoswap.w.aq	a4, a3, (a0)
	bnez	a4, .LBB166_4
	j	.LBB166_6
.LBB166_3:                              #   in Loop: Header=BB166_4 Depth=2
	#APP
	#NO_APP
.LBB166_4:                              #   Parent Loop BB166_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 0(a0)
	bnez	a4, .LBB166_3
	j	.LBB166_2
.LBB166_5:
	li	a0, 0
	ret
.LBB166_6:
	ld	a4, 8(a0)
	beqz	a4, .LBB166_10
# %bb.7:
	slli	a3, a1, 52
	ld	a5, 16(a0)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a3, a3, 52
	or	a3, a6, a3
	bgeu	a3, a5, .LBB166_10
# %bb.8:
	slli	a5, a3, 4
	add	a4, a4, a5
	ld	a5, 0(a4)
	bne	a5, a2, .LBB166_10
# %bb.9:
	ld	a2, 8(a4)
	srli	a1, a1, 12
	xor	a1, a2, a1
	slli	a1, a1, 33
	beqz	a1, .LBB166_12
.LBB166_10:
	li	a1, 0
.LBB166_11:
	fence	rw, w
	sw	zero, 0(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	mv	a0, a1
	ret
.LBB166_12:
	lui	a1, 524288
	addi	a2, a2, 1
	addiw	a1, a1, -1
	and	a1, a2, a1
	sd	zero, 0(a4)
	sd	a1, 8(a4)
	sd	a3, 24(a0)
	li	a1, 1
	j	.LBB166_11
.Lfunc_end166:
	.size	rt_table_unlink, .Lfunc_end166-rt_table_unlink
                                        # -- End function
	.p2align	2                               # -- Begin function rt_tcb_free
	.type	rt_tcb_free,@function
rt_tcb_free:                            # @rt_tcb_free
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	beqz	a0, .LBB167_4
# %bb.1:
	ld	a5, 48(a0)
	beqz	a5, .LBB167_3
# %bb.2:
	ld	a1, 56(a0)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a6, a0
	mv	a0, a5
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, a6
	sd	zero, 48(a6)
.LBB167_3:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB167_4:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end167:
	.size	rt_tcb_free, .Lfunc_end167-rt_tcb_free
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_thread_join_timeout
.LCPI168_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_thread_join_timeout
	.p2align	2
	.type	lang_rt_thread_join_timeout,@function
lang_rt_thread_join_timeout:            # @lang_rt_thread_join_timeout
# %bb.0:
	mv	a2, a0
	srli	a3, a0, 51
	li	a0, -22
	bnez	a3, .LBB168_11
# %bb.1:
	addi	sp, sp, -96
	sd	ra, 88(sp)                      # 8-byte Folded Spill
	sd	s0, 80(sp)                      # 8-byte Folded Spill
	sd	s1, 72(sp)                      # 8-byte Folded Spill
	sd	s2, 64(sp)                      # 8-byte Folded Spill
	sd	s3, 56(sp)                      # 8-byte Folded Spill
	sd	s4, 48(sp)                      # 8-byte Folded Spill
	sd	s5, 40(sp)                      # 8-byte Folded Spill
	sd	s6, 32(sp)                      # 8-byte Folded Spill
	sd	s7, 24(sp)                      # 8-byte Folded Spill
	sd	s8, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 96
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	addi	s5, s4, 224
	li	a3, 1
.LBB168_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB168_4 Depth 2
	amoswap.w.aq	a4, a3, (s5)
	bnez	a4, .LBB168_4
	j	.LBB168_5
.LBB168_3:                              #   in Loop: Header=BB168_4 Depth=2
	#APP
	#NO_APP
.LBB168_4:                              #   Parent Loop BB168_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 224(s4)
	bnez	a4, .LBB168_3
	j	.LBB168_2
.LBB168_5:
	ld	a3, 232(s4)
	beqz	a3, .LBB168_9
# %bb.6:
	slli	a4, a2, 52
	ld	a5, 240(s4)
	srli	a6, a2, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	s6, a6, a4
	bgeu	s6, a5, .LBB168_9
# %bb.7:
	slli	s8, s6, 4
	add	a3, a3, s8
	ld	s1, 0(a3)
	beqz	s1, .LBB168_9
# %bb.8:
	ld	a3, 8(a3)
	srli	s7, a2, 12
	xor	a2, a3, s7
	slli	a2, a2, 33
	beqz	a2, .LBB168_12
.LBB168_9:
	fence	rw, w
	sw	zero, 224(s4)
.LBB168_10:
	ld	ra, 88(sp)                      # 8-byte Folded Reload
	ld	s0, 80(sp)                      # 8-byte Folded Reload
	ld	s1, 72(sp)                      # 8-byte Folded Reload
	ld	s2, 64(sp)                      # 8-byte Folded Reload
	ld	s3, 56(sp)                      # 8-byte Folded Reload
	ld	s4, 48(sp)                      # 8-byte Folded Reload
	ld	s5, 40(sp)                      # 8-byte Folded Reload
	ld	s6, 32(sp)                      # 8-byte Folded Reload
	ld	s7, 24(sp)                      # 8-byte Folded Reload
	ld	s8, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 96
.LBB168_11:
	ret
.LBB168_12:
	li	a0, 1
	amoadd.d	zero, a0, (s1)
	fence	rw, w
	sw	zero, 224(s4)
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB168_15
# %bb.13:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a2, 8(a0)
	bnez	a2, .LBB168_15
# %bb.14:
	lui	a0, %hi(.LCPI168_0)
	ld	a2, %lo(.LCPI168_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a3, 1
	sd	a3, 0(a0)
	sd	a2, 8(a0)
.LBB168_15:
	beq	s1, a0, .LBB168_20
# %bb.16:
	bltz	a1, .LBB168_24
# %bb.17:
	mv	a6, a1
	sd	zero, 0(sp)
	sd	zero, 8(sp)
	mv	a1, sp
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB168_19
# %bb.18:
	ld	a0, 0(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 8(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB168_19:
	mv	a1, a6
	add	a0, a6, a0
	sltu	a2, a0, a6
	neg	a2, a2
	or	s2, a2, a0
	li	s3, 1
	j	.LBB168_25
.LBB168_20:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a2, 1
	li	a0, -35
	bne	a1, a2, .LBB168_10
# %bb.21:
	ld	a0, 48(s1)
	beqz	a0, .LBB168_23
# %bb.22:
	ld	a1, 56(s1)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(s1)
.LBB168_23:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, -35
	j	.LBB168_10
.LBB168_24:
	li	s3, 0
	li	s2, -1
.LBB168_25:
	lw	a0, 24(s1)
	fence	r, rw
	beqz	a0, .LBB168_44
.LBB168_26:
	lw	a0, 20(s1)
	fence	r, rw
	beqz	a0, .LBB168_33
# %bb.27:
	addi	a6, s1, 20
	slli	a0, a0, 32
	li	t0, -110
	srli	a2, a0, 32
	li	t1, -11
	li	t2, -4
	li	a7, 98
	li	a1, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB168_29
.LBB168_28:                             #   in Loop: Header=BB168_29 Depth=1
	lw	a0, 0(a6)
	fence	r, rw
	slli	a2, a0, 32
	srli	a2, a2, 32
	beqz	a0, .LBB168_33
.LBB168_29:                             # =>This Inner Loop Header: Depth=1
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	beq	a0, t0, .LBB168_28
# %bb.30:                               #   in Loop: Header=BB168_29 Depth=1
	beq	a0, t1, .LBB168_28
# %bb.31:                               #   in Loop: Header=BB168_29 Depth=1
	beq	a0, t2, .LBB168_28
# %bb.32:                               #   in Loop: Header=BB168_29 Depth=1
	bgez	a0, .LBB168_28
.LBB168_33:
	li	a0, 1
.LBB168_34:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB168_36 Depth 2
	amoswap.w.aq	a1, a0, (s5)
	bnez	a1, .LBB168_36
	j	.LBB168_37
.LBB168_35:                             #   in Loop: Header=BB168_36 Depth=2
	#APP
	#NO_APP
.LBB168_36:                             #   Parent Loop BB168_34 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a1, 224(s4)
	bnez	a1, .LBB168_35
	j	.LBB168_34
.LBB168_37:
	ld	a0, 232(s4)
	beqz	a0, .LBB168_41
# %bb.38:
	ld	a1, 240(s4)
	bgeu	s6, a1, .LBB168_41
# %bb.39:
	add	s8, a0, s8
	ld	a0, 0(s8)
	bne	a0, s1, .LBB168_41
# %bb.40:
	ld	a1, 8(s8)
	lui	a0, 524288
	addiw	a0, a0, -1
	xor	a2, a1, s7
	and	a2, a2, a0
	beqz	a2, .LBB168_69
.LBB168_41:
	fence	rw, w
	sw	zero, 224(s4)
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s1)
	li	a1, 1
	bne	a0, a1, .LBB168_43
# %bb.42:
	mv	a0, s1
	call	rt_tcb_free
.LBB168_43:
	li	a0, -22
	j	.LBB168_10
.LBB168_44:
	beqz	a1, .LBB168_48
# %bb.45:
	mv	a0, s1
	li	a1, 0
	li	a2, 0
	call	rt_wfg_enter
	beqz	a0, .LBB168_49
# %bb.46:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a2, 1
	li	a0, -35
	bne	a1, a2, .LBB168_10
# %bb.47:
	mv	a0, s1
	call	rt_tcb_free
	li	a0, -35
	j	.LBB168_10
.LBB168_48:
	li	a6, -110
	j	.LBB168_64
.LBB168_49:
	addi	a0, s1, 24
	li	a4, 1
	li	a1, 0
	mv	a2, s3
	mv	a3, s2
	call	rt_wait_word_until
	#APP
	mv	a1, tp
	#NO_APP
	mv	a6, a0
	bnez	a1, .LBB168_52
# %bb.50:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a0, 8(a1)
	bnez	a0, .LBB168_52
# %bb.51:
	lui	a0, %hi(.LCPI168_0)
	ld	a0, %lo(.LCPI168_0)(a0)
	li	a2, 1
	sd	a2, 0(a1)
	sd	a0, 8(a1)
.LBB168_52:
	addi	a0, a1, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB168_54
# %bb.53:
	mv	a1, a0
.LBB168_54:
	addi	a0, s4, 24
	li	a2, 1
.LBB168_55:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB168_57 Depth 2
	amoswap.w.aq	a3, a2, (a0)
	bnez	a3, .LBB168_57
	j	.LBB168_58
.LBB168_56:                             #   in Loop: Header=BB168_57 Depth=2
	#APP
	#NO_APP
.LBB168_57:                             #   Parent Loop BB168_55 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 24(s4)
	bnez	a3, .LBB168_56
	j	.LBB168_55
.LBB168_58:
	lui	a0, %hi(rt_wedges+28)
	addi	a0, a0, %lo(rt_wedges+28)
	li	a2, 512
	j	.LBB168_60
.LBB168_59:                             #   in Loop: Header=BB168_60 Depth=1
	addi	a2, a2, -1
	addi	a0, a0, 32
	beqz	a2, .LBB168_63
.LBB168_60:                             # =>This Inner Loop Header: Depth=1
	lw	a3, 0(a0)
	beqz	a3, .LBB168_59
# %bb.61:                               #   in Loop: Header=BB168_60 Depth=1
	ld	a3, -28(a0)
	bne	a3, a1, .LBB168_59
# %bb.62:
	sw	zero, 0(a0)
.LBB168_63:
	fence	rw, w
	sw	zero, 24(s4)
	beqz	a6, .LBB168_26
.LBB168_64:
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s1)
	li	a1, 1
	bne	a0, a1, .LBB168_68
# %bb.65:
	ld	a0, 48(s1)
	beqz	a0, .LBB168_67
# %bb.66:
	ld	a1, 56(s1)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(s1)
.LBB168_67:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB168_68:
	mv	a0, a6
	j	.LBB168_10
.LBB168_69:
	addi	a1, a1, 1
	sd	s6, 248(s4)
	and	a0, a1, a0
	sd	zero, 0(s8)
	sd	a0, 8(s8)
	fence	rw, w
	sw	zero, 224(s4)
	li	a6, -1
	amoadd.d.aqrl	a0, a6, (s1)
	li	t0, 1
	bne	a0, t0, .LBB168_73
# %bb.70:
	ld	a0, 48(s1)
	beqz	a0, .LBB168_72
# %bb.71:
	ld	a1, 56(s1)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(s1)
.LBB168_72:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB168_73:
	amoadd.d.aqrl	a0, a6, (s1)
	bne	a0, t0, .LBB168_77
# %bb.74:
	ld	a0, 48(s1)
	beqz	a0, .LBB168_76
# %bb.75:
	ld	a1, 56(s1)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(s1)
.LBB168_76:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB168_77:
	li	a0, 0
	j	.LBB168_10
.Lfunc_end168:
	.size	lang_rt_thread_join_timeout, .Lfunc_end168-lang_rt_thread_join_timeout
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_wfg_enter
.LCPI169_0:
	.quad	6071769643989598209             # 0x5443425254000001
.LCPI169_1:
	.quad	6071225355635523586             # 0x5441534b52000002
	.text
	.p2align	2
	.type	rt_wfg_enter,@function
rt_wfg_enter:                           # @rt_wfg_enter
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	#APP
	mv	a5, tp
	#NO_APP
	bnez	a5, .LBB169_3
# %bb.1:
	lui	a5, %hi(rt_main_tcb)
	addi	a5, a5, %lo(rt_main_tcb)
	ld	a3, 8(a5)
	bnez	a3, .LBB169_3
# %bb.2:
	lui	a3, %hi(.LCPI169_0)
	ld	a3, %lo(.LCPI169_0)(a3)
	li	a4, 1
	sd	a4, 0(a5)
	sd	a3, 8(a5)
.LBB169_3:
	addi	a3, a5, 2047
	ld	a3, 97(a3)
	beqz	a3, .LBB169_5
# %bb.4:
	mv	a5, a3
.LBB169_5:
	lui	a4, %hi(.L_MergedGlobals)
	addi	a4, a4, %lo(.L_MergedGlobals)
	addi	a3, a4, 24
	li	a6, 1
.LBB169_6:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB169_8 Depth 2
	amoswap.w.aq	a7, a6, (a3)
	bnez	a7, .LBB169_8
	j	.LBB169_9
.LBB169_7:                              #   in Loop: Header=BB169_8 Depth=2
	#APP
	#NO_APP
.LBB169_8:                              #   Parent Loop BB169_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a7, 24(a4)
	bnez	a7, .LBB169_7
	j	.LBB169_6
.LBB169_9:
	lui	t0, %hi(rt_wedges)
	addi	t0, t0, %lo(rt_wedges)
	addi	a3, t0, 28
	li	a6, 512
	j	.LBB169_11
.LBB169_10:                             #   in Loop: Header=BB169_11 Depth=1
	addi	a6, a6, -1
	addi	a3, a3, 32
	beqz	a6, .LBB169_14
.LBB169_11:                             # =>This Inner Loop Header: Depth=1
	lw	a7, 0(a3)
	beqz	a7, .LBB169_10
# %bb.12:                               #   in Loop: Header=BB169_11 Depth=1
	ld	a7, -28(a3)
	bne	a7, a5, .LBB169_10
# %bb.13:
	sw	zero, 0(a3)
.LBB169_14:
	addi	a6, t0, 28
	li	a3, 512
.LBB169_15:                             # =>This Inner Loop Header: Depth=1
	lw	a7, 0(a6)
	beqz	a7, .LBB169_18
# %bb.16:                               #   in Loop: Header=BB169_15 Depth=1
	addi	a3, a3, -1
	addi	a6, a6, 32
	bnez	a3, .LBB169_15
.LBB169_17:
	mv	a0, a3
	fence	rw, w
	sw	zero, 24(a4)
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB169_18:
	li	a7, 1
	addi	a3, a1, -1
	li	t1, 3
	sd	a5, -28(a6)
	sd	a0, -20(a6)
	sd	a2, -12(a6)
	sw	a1, -4(a6)
	sw	a7, 0(a6)
	bltu	a3, t1, .LBB169_22
# %bb.19:
	li	a3, 4
	beq	a1, a3, .LBB169_55
# %bb.20:
	li	a3, 5
	beq	a1, a3, .LBB169_22
# %bb.21:
	li	a7, 0
.LBB169_22:
	li	t1, 5
	li	a3, 0
	bltu	t1, a1, .LBB169_17
# %bb.23:
	slli	t1, a1, 2
	lui	t2, %hi(.LJTI169_0)
	addi	t2, t2, %lo(.LJTI169_0)
	add	t1, t2, t1
	lw	t1, 0(t1)
	jr	t1
.LBB169_24:
	ld	a0, 32(a0)
	j	.LBB169_31
.LBB169_25:
	lw	a1, 20(a0)
	fence	r, rw
	beqz	a1, .LBB169_30
# %bb.26:
	ld	a0, 56(a0)
	j	.LBB169_31
.LBB169_27:
	beqz	a2, .LBB169_55
# %bb.28:
	ld	a0, 32(a2)
	j	.LBB169_31
.LBB169_29:
	ld	a0, 16(a0)
	j	.LBB169_31
.LBB169_30:
	ld	a0, 64(a0)
.LBB169_31:
	fence	r, rw
	li	a1, 0
	li	a3, 0
	beqz	a0, .LBB169_17
.LBB169_32:
	lui	a2, %hi(.LCPI169_0)
	lui	a3, %hi(.LCPI169_1)
	ld	a2, %lo(.LCPI169_0)(a2)
	ld	t1, %lo(.LCPI169_1)(a3)
	addi	t0, t0, 16
	li	t2, 4
	li	t3, 5
	lui	t5, 1
	lui	t4, %hi(.LJTI169_1)
	addi	t4, t4, %lo(.LJTI169_1)
	addi	t5, t5, -2
.LBB169_33:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB169_39 Depth 2
	beq	a0, a5, .LBB169_54
# %bb.34:                               #   in Loop: Header=BB169_33 Depth=1
	ld	a3, 8(a0)
	beq	a3, a2, .LBB169_36
# %bb.35:                               #   in Loop: Header=BB169_33 Depth=1
	bne	a3, t1, .LBB169_37
.LBB169_36:                             #   in Loop: Header=BB169_33 Depth=1
	lw	a3, 16(a0)
	bnez	a3, .LBB169_55
.LBB169_37:                             #   in Loop: Header=BB169_33 Depth=1
	li	a3, 512
	mv	t6, t0
	j	.LBB169_39
.LBB169_38:                             #   in Loop: Header=BB169_39 Depth=2
	addi	a3, a3, -1
	addi	t6, t6, 32
	beqz	a3, .LBB169_17
.LBB169_39:                             #   Parent Loop BB169_33 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	s1, 12(t6)
	beqz	s1, .LBB169_38
# %bb.40:                               #   in Loop: Header=BB169_39 Depth=2
	ld	s1, -16(t6)
	bne	s1, a0, .LBB169_38
# %bb.41:                               #   in Loop: Header=BB169_33 Depth=1
	lw	a0, 8(t6)
	beq	a0, t2, .LBB169_53
# %bb.42:                               #   in Loop: Header=BB169_33 Depth=1
	li	a3, 0
	bltu	t3, a0, .LBB169_17
# %bb.43:                               #   in Loop: Header=BB169_33 Depth=1
	slli	a0, a0, 2
	add	a0, t4, a0
	lw	s1, 0(a0)
	ld	a0, -8(t6)
	jr	s1
.LBB169_44:                             #   in Loop: Header=BB169_33 Depth=1
	lw	a3, 20(a0)
	fence	r, rw
	beqz	a3, .LBB169_49
# %bb.45:                               #   in Loop: Header=BB169_33 Depth=1
	ld	a0, 56(a0)
	j	.LBB169_50
.LBB169_46:                             #   in Loop: Header=BB169_33 Depth=1
	ld	a0, 0(t6)
	beqz	a0, .LBB169_55
.LBB169_47:                             #   in Loop: Header=BB169_33 Depth=1
	ld	a0, 32(a0)
	j	.LBB169_50
.LBB169_48:                             #   in Loop: Header=BB169_33 Depth=1
	ld	a0, 16(a0)
	j	.LBB169_50
.LBB169_49:                             #   in Loop: Header=BB169_33 Depth=1
	ld	a0, 64(a0)
.LBB169_50:                             #   in Loop: Header=BB169_33 Depth=1
	fence	r, rw
.LBB169_51:                             #   in Loop: Header=BB169_33 Depth=1
	li	a3, 0
	bltu	t5, a1, .LBB169_17
# %bb.52:                               #   in Loop: Header=BB169_33 Depth=1
	addiw	a1, a1, 1
	bnez	a0, .LBB169_33
	j	.LBB169_17
.LBB169_53:
	beqz	a7, .LBB169_55
.LBB169_54:
	sw	zero, 0(a6)
	li	a3, 1
	j	.LBB169_17
.LBB169_55:
	li	a3, 0
	j	.LBB169_17
.Lfunc_end169:
	.size	rt_wfg_enter, .Lfunc_end169-rt_wfg_enter
	.section	.rodata,"a",@progbits
	.p2align	2, 0x0
.LJTI169_0:
	.word	.LBB169_32
	.word	.LBB169_24
	.word	.LBB169_25
	.word	.LBB169_27
	.word	.LBB169_17
	.word	.LBB169_29
.LJTI169_1:
	.word	.LBB169_51
	.word	.LBB169_47
	.word	.LBB169_44
	.word	.LBB169_46
	.word	.LBB169_17
	.word	.LBB169_48
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_wait_word_until
.LCPI170_0:
	.quad	6071769643989598209             # 0x5443425254000001
.LCPI170_1:
	.quad	6071225355635523586             # 0x5441534b52000002
.LCPI170_2:
	.quad	19342813113834067               # 0x44b82fa09b5a53
	.text
	.p2align	2
	.type	rt_wait_word_until,@function
rt_wait_word_until:                     # @rt_wait_word_until
# %bb.0:
	mv	a6, a4
	mv	t0, a3
	mv	t1, a2
	mv	t2, a1
	lui	a1, %hi(.LCPI170_0)
	ld	t5, %lo(.LCPI170_0)(a1)
	#APP
	mv	a1, tp
	#NO_APP
	mv	t3, a0
	bnez	a1, .LBB170_3
# %bb.1:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a0, 8(a1)
	bnez	a0, .LBB170_3
# %bb.2:
	li	a0, 1
	sd	a0, 0(a1)
	sd	t5, 8(a1)
.LBB170_3:
	addi	sp, sp, -128
	sd	ra, 120(sp)                     # 8-byte Folded Spill
	sd	s0, 112(sp)                     # 8-byte Folded Spill
	sd	s1, 104(sp)                     # 8-byte Folded Spill
	sd	s2, 96(sp)                      # 8-byte Folded Spill
	sd	s3, 88(sp)                      # 8-byte Folded Spill
	sd	s4, 80(sp)                      # 8-byte Folded Spill
	sd	s5, 72(sp)                      # 8-byte Folded Spill
	sd	s6, 64(sp)                      # 8-byte Folded Spill
	sd	s7, 56(sp)                      # 8-byte Folded Spill
	sd	s8, 48(sp)                      # 8-byte Folded Spill
	sd	s9, 40(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 128
	lui	s1, %hi(rt_main_tcb)
	addi	s1, s1, %lo(rt_main_tcb)
	lui	a0, 244141
	addi	t6, a1, 2047
	addi	s2, a0, -1536
	lui	a0, %hi(.LCPI170_2)
	slli	a1, t2, 32
	ld	s3, %lo(.LCPI170_2)(a0)
	lui	a0, %hi(.LCPI170_0)
	lui	a2, %hi(.LCPI170_1)
	ld	s4, %lo(.LCPI170_0)(a0)
	ld	s5, %lo(.LCPI170_1)(a2)
	srli	t4, a1, 32
	li	s6, 11
	li	s7, -110
	lui	s8, 1
	addi	s8, s8, -1919
	li	s9, 1
	j	.LBB170_5
.LBB170_4:                              #   in Loop: Header=BB170_5 Depth=1
	srl	a1, s8, a1
	andi	a1, a1, 1
	beqz	a1, .LBB170_36
.LBB170_5:                              # =>This Inner Loop Header: Depth=1
	beqz	a6, .LBB170_14
# %bb.6:                                #   in Loop: Header=BB170_5 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB170_9
# %bb.7:                                #   in Loop: Header=BB170_5 Depth=1
	ld	a1, 8(s1)
	mv	a0, s1
	bnez	a1, .LBB170_9
# %bb.8:                                #   in Loop: Header=BB170_5 Depth=1
	sd	s9, 0(s1)
	sd	t5, 8(s1)
	mv	a0, s1
.LBB170_9:                              #   in Loop: Header=BB170_5 Depth=1
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB170_11
# %bb.10:                               #   in Loop: Header=BB170_5 Depth=1
	mv	a0, a1
.LBB170_11:                             #   in Loop: Header=BB170_5 Depth=1
	ld	a1, 8(a0)
	beq	a1, s4, .LBB170_13
# %bb.12:                               #   in Loop: Header=BB170_5 Depth=1
	bne	a1, s5, .LBB170_14
.LBB170_13:                             #   in Loop: Header=BB170_5 Depth=1
	lw	a0, 16(a0)
	bnez	a0, .LBB170_45
.LBB170_14:                             #   in Loop: Header=BB170_5 Depth=1
	lw	a0, 0(t3)
	fence	r, rw
	bne	a0, t2, .LBB170_43
# %bb.15:                               #   in Loop: Header=BB170_5 Depth=1
	beqz	t1, .LBB170_19
# %bb.16:                               #   in Loop: Header=BB170_5 Depth=1
	sd	zero, 24(sp)
	sd	zero, 32(sp)
	addi	a1, sp, 24
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB170_18
# %bb.17:                               #   in Loop: Header=BB170_5 Depth=1
	ld	a0, 24(sp)
	ld	a1, 32(sp)
	mul	a0, a0, s2
	add	a0, a0, a1
.LBB170_18:                             #   in Loop: Header=BB170_5 Depth=1
	bgeu	a0, t0, .LBB170_42
.LBB170_19:                             #   in Loop: Header=BB170_5 Depth=1
	fence	rw, w
	sd	t3, 89(t6)
	fence	rw, rw
	beqz	a6, .LBB170_28
# %bb.20:                               #   in Loop: Header=BB170_5 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB170_23
# %bb.21:                               #   in Loop: Header=BB170_5 Depth=1
	ld	a1, 8(s1)
	mv	a0, s1
	bnez	a1, .LBB170_23
# %bb.22:                               #   in Loop: Header=BB170_5 Depth=1
	sd	s9, 0(s1)
	sd	t5, 8(s1)
	mv	a0, s1
.LBB170_23:                             #   in Loop: Header=BB170_5 Depth=1
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB170_25
# %bb.24:                               #   in Loop: Header=BB170_5 Depth=1
	mv	a0, a1
.LBB170_25:                             #   in Loop: Header=BB170_5 Depth=1
	ld	a1, 8(a0)
	beq	a1, s4, .LBB170_27
# %bb.26:                               #   in Loop: Header=BB170_5 Depth=1
	bne	a1, s5, .LBB170_28
.LBB170_27:                             #   in Loop: Header=BB170_5 Depth=1
	lw	a0, 16(a0)
	bnez	a0, .LBB170_46
.LBB170_28:                             #   in Loop: Header=BB170_5 Depth=1
	lw	a0, 0(t3)
	fence	r, rw
	bne	a0, t2, .LBB170_44
# %bb.29:                               #   in Loop: Header=BB170_5 Depth=1
	beqz	t1, .LBB170_34
# %bb.30:                               #   in Loop: Header=BB170_5 Depth=1
	sd	zero, 24(sp)
	sd	zero, 32(sp)
	addi	a1, sp, 24
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB170_32
# %bb.31:                               #   in Loop: Header=BB170_5 Depth=1
	ld	a0, 24(sp)
	ld	a1, 32(sp)
	mul	a0, a0, s2
	add	a0, a0, a1
.LBB170_32:                             #   in Loop: Header=BB170_5 Depth=1
	bgeu	a0, t0, .LBB170_38
# %bb.33:                               #   in Loop: Header=BB170_5 Depth=1
	sub	a0, t0, a0
	srli	a1, a0, 9
	mulhu	a1, a1, s3
	srli	a1, a1, 11
	mul	a2, a1, s2
	sub	a0, a0, a2
	addi	a3, sp, 8
	sd	a1, 8(sp)
	sd	a0, 16(sp)
	j	.LBB170_35
.LBB170_34:                             #   in Loop: Header=BB170_5 Depth=1
	li	a3, 0
.LBB170_35:                             #   in Loop: Header=BB170_5 Depth=1
	li	a7, 98
	li	a1, 0
	mv	a2, t4
	li	a4, 0
	li	a5, 0
	mv	a0, t3
	#APP
	ecall
	#NO_APP
	addi	a1, a0, 11
	fence	rw, w
	sd	zero, 89(t6)
	bgeu	s6, a1, .LBB170_4
.LBB170_36:                             #   in Loop: Header=BB170_5 Depth=1
	bne	a0, s7, .LBB170_48
# %bb.37:                               #   in Loop: Header=BB170_5 Depth=1
	bnez	t1, .LBB170_39
	j	.LBB170_5
.LBB170_38:                             #   in Loop: Header=BB170_5 Depth=1
	fence	rw, w
	sd	zero, 89(t6)
.LBB170_39:                             #   in Loop: Header=BB170_5 Depth=1
	sd	zero, 24(sp)
	sd	zero, 32(sp)
	addi	a1, sp, 24
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB170_41
# %bb.40:                               #   in Loop: Header=BB170_5 Depth=1
	ld	a0, 24(sp)
	ld	a1, 32(sp)
	mul	a0, a0, s2
	add	a0, a0, a1
.LBB170_41:                             #   in Loop: Header=BB170_5 Depth=1
	bltu	a0, t0, .LBB170_5
.LBB170_42:
	li	a0, -110
	j	.LBB170_48
.LBB170_43:
	li	a0, 0
	j	.LBB170_48
.LBB170_44:
	li	a0, 0
	j	.LBB170_47
.LBB170_45:
	li	a0, -125
	j	.LBB170_48
.LBB170_46:
	li	a0, -125
.LBB170_47:
	fence	rw, w
	sd	zero, 89(t6)
.LBB170_48:
	ld	ra, 120(sp)                     # 8-byte Folded Reload
	ld	s0, 112(sp)                     # 8-byte Folded Reload
	ld	s1, 104(sp)                     # 8-byte Folded Reload
	ld	s2, 96(sp)                      # 8-byte Folded Reload
	ld	s3, 88(sp)                      # 8-byte Folded Reload
	ld	s4, 80(sp)                      # 8-byte Folded Reload
	ld	s5, 72(sp)                      # 8-byte Folded Reload
	ld	s6, 64(sp)                      # 8-byte Folded Reload
	ld	s7, 56(sp)                      # 8-byte Folded Reload
	ld	s8, 48(sp)                      # 8-byte Folded Reload
	ld	s9, 40(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 128
	ret
.Lfunc_end170:
	.size	rt_wait_word_until, .Lfunc_end170-rt_wait_word_until
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_wfg_leave
.LCPI171_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.p2align	2
	.type	rt_wfg_leave,@function
rt_wfg_leave:                           # @rt_wfg_leave
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB171_3
# %bb.1:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB171_3
# %bb.2:
	lui	a0, %hi(.LCPI171_0)
	ld	a1, %lo(.LCPI171_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a2, 1
	sd	a2, 0(a0)
	sd	a1, 8(a0)
.LBB171_3:
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB171_5
# %bb.4:
	mv	a0, a1
.LBB171_5:
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	addi	a2, a1, 24
	li	a3, 1
.LBB171_6:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB171_8 Depth 2
	amoswap.w.aq	a4, a3, (a2)
	bnez	a4, .LBB171_8
	j	.LBB171_9
.LBB171_7:                              #   in Loop: Header=BB171_8 Depth=2
	#APP
	#NO_APP
.LBB171_8:                              #   Parent Loop BB171_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 24(a1)
	bnez	a4, .LBB171_7
	j	.LBB171_6
.LBB171_9:
	lui	a2, %hi(rt_wedges+28)
	addi	a2, a2, %lo(rt_wedges+28)
	li	a3, 512
	j	.LBB171_11
.LBB171_10:                             #   in Loop: Header=BB171_11 Depth=1
	addi	a3, a3, -1
	addi	a2, a2, 32
	beqz	a3, .LBB171_14
.LBB171_11:                             # =>This Inner Loop Header: Depth=1
	lw	a4, 0(a2)
	beqz	a4, .LBB171_10
# %bb.12:                               #   in Loop: Header=BB171_11 Depth=1
	ld	a4, -28(a2)
	bne	a4, a0, .LBB171_10
# %bb.13:
	sw	zero, 0(a2)
.LBB171_14:
	fence	rw, w
	sw	zero, 24(a1)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end171:
	.size	rt_wfg_leave, .Lfunc_end171-rt_wfg_leave
                                        # -- End function
	.globl	lang_rt_thread_join             # -- Begin function lang_rt_thread_join
	.p2align	2
	.type	lang_rt_thread_join,@function
lang_rt_thread_join:                    # @lang_rt_thread_join
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a1, -1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	lang_rt_thread_join_timeout
.Lfunc_end172:
	.size	lang_rt_thread_join, .Lfunc_end172-lang_rt_thread_join
                                        # -- End function
	.globl	lang_rt_thread_cancel           # -- Begin function lang_rt_thread_cancel
	.p2align	2
	.type	lang_rt_thread_cancel,@function
lang_rt_thread_cancel:                  # @lang_rt_thread_cancel
# %bb.0:
	mv	a1, a0
	srli	a2, a0, 51
	li	a0, -22
	bnez	a2, .LBB173_11
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a2, %hi(.L_MergedGlobals)
	addi	a2, a2, %lo(.L_MergedGlobals)
	addi	a3, a2, 224
	li	a4, 1
.LBB173_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB173_4 Depth 2
	amoswap.w.aq	a5, a4, (a3)
	bnez	a5, .LBB173_4
	j	.LBB173_5
.LBB173_3:                              #   in Loop: Header=BB173_4 Depth=2
	#APP
	#NO_APP
.LBB173_4:                              #   Parent Loop BB173_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a5, 224(a2)
	bnez	a5, .LBB173_3
	j	.LBB173_2
.LBB173_5:
	ld	a3, 232(a2)
	beqz	a3, .LBB173_9
# %bb.6:
	slli	a4, a1, 52
	ld	a5, 240(a2)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB173_9
# %bb.7:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	a6, 0(a3)
	beqz	a6, .LBB173_9
# %bb.8:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	beqz	a1, .LBB173_12
.LBB173_9:
	fence	rw, w
	sw	zero, 224(a2)
.LBB173_10:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB173_11:
	ret
.LBB173_12:
	li	a0, 1
	amoadd.d	zero, a0, (a6)
	fence	rw, w
	sw	zero, 224(a2)
	fence	rw, w
	sw	a0, 16(a6)
	fence	rw, rw
	addi	t1, a6, 2047
	lui	a0, 244
	lui	t0, 524288
	addi	t2, a0, 576
	addiw	t0, t0, -1
.LBB173_13:                             # =>This Inner Loop Header: Depth=1
	ld	a0, 89(t1)
	fence	r, rw
	beqz	a0, .LBB173_15
# %bb.14:                               #   in Loop: Header=BB173_13 Depth=1
	li	a1, 1
	li	a7, 98
	mv	a2, t0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a7, 124
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a0, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	addiw	t2, t2, -1
	bnez	t2, .LBB173_13
.LBB173_15:
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (a6)
	li	a1, 1
	bne	a0, a1, .LBB173_19
# %bb.16:
	ld	a0, 48(a6)
	beqz	a0, .LBB173_18
# %bb.17:
	ld	a1, 56(a6)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(a6)
.LBB173_18:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB173_19:
	li	a0, 0
	j	.LBB173_10
.Lfunc_end173:
	.size	lang_rt_thread_cancel, .Lfunc_end173-lang_rt_thread_cancel
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_thread_cancelled
.LCPI174_0:
	.quad	6071769643989598209             # 0x5443425254000001
.LCPI174_1:
	.quad	6071225355635523586             # 0x5441534b52000002
	.text
	.globl	lang_rt_thread_cancelled
	.p2align	2
	.type	lang_rt_thread_cancelled,@function
lang_rt_thread_cancelled:               # @lang_rt_thread_cancelled
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB174_3
# %bb.1:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB174_3
# %bb.2:
	lui	a0, %hi(.LCPI174_0)
	ld	a1, %lo(.LCPI174_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a2, 1
	sd	a2, 0(a0)
	sd	a1, 8(a0)
.LBB174_3:
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB174_5
# %bb.4:
	mv	a0, a1
.LBB174_5:
	lui	a2, %hi(.LCPI174_0)
	ld	a1, 8(a0)
	ld	a2, %lo(.LCPI174_0)(a2)
	beq	a1, a2, .LBB174_7
# %bb.6:
	lui	a2, %hi(.LCPI174_1)
	ld	a2, %lo(.LCPI174_1)(a2)
	bne	a1, a2, .LBB174_8
.LBB174_7:
	lw	a0, 16(a0)
	snez	a0, a0
	j	.LBB174_9
.LBB174_8:
	li	a0, 0
.LBB174_9:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end174:
	.size	lang_rt_thread_cancelled, .Lfunc_end174-lang_rt_thread_cancelled
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_is_cancelled
.LCPI175_0:
	.quad	6071769643989598209             # 0x5443425254000001
.LCPI175_1:
	.quad	6071225355635523586             # 0x5441534b52000002
	.text
	.p2align	2
	.type	rt_is_cancelled,@function
rt_is_cancelled:                        # @rt_is_cancelled
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB175_3
# %bb.1:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB175_3
# %bb.2:
	lui	a0, %hi(.LCPI175_0)
	ld	a1, %lo(.LCPI175_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a2, 1
	sd	a2, 0(a0)
	sd	a1, 8(a0)
.LBB175_3:
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB175_5
# %bb.4:
	mv	a0, a1
.LBB175_5:
	lui	a2, %hi(.LCPI175_0)
	ld	a1, 8(a0)
	ld	a2, %lo(.LCPI175_0)(a2)
	beq	a1, a2, .LBB175_7
# %bb.6:
	lui	a2, %hi(.LCPI175_1)
	ld	a2, %lo(.LCPI175_1)(a2)
	bne	a1, a2, .LBB175_8
.LBB175_7:
	lw	a0, 16(a0)
	snez	a0, a0
	j	.LBB175_9
.LBB175_8:
	li	a0, 0
.LBB175_9:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end175:
	.size	rt_is_cancelled, .Lfunc_end175-rt_is_cancelled
                                        # -- End function
	.globl	lang_rt_thread_yield            # -- Begin function lang_rt_thread_yield
	.p2align	2
	.type	lang_rt_thread_yield,@function
lang_rt_thread_yield:                   # @lang_rt_thread_yield
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a7, 124
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a0, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, 0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end176:
	.size	lang_rt_thread_yield, .Lfunc_end176-lang_rt_thread_yield
                                        # -- End function
	.globl	lang_rt_mutex_create            # -- Begin function lang_rt_mutex_create
	.p2align	2
	.type	lang_rt_mutex_create,@function
lang_rt_mutex_create:                   # @lang_rt_mutex_create
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s2)
	beqz	a1, .LBB177_5
# %bb.1:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB177_3
.LBB177_2:                              #   in Loop: Header=BB177_3 Depth=1
	#APP
	#NO_APP
.LBB177_3:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB177_2
# %bb.4:                                #   in Loop: Header=BB177_3 Depth=1
	amoswap.w.aq	a2, a0, (s2)
	bnez	a2, .LBB177_3
.LBB177_5:
	li	a0, 296
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB177_15
# %bb.6:
	addi	a0, s1, 296
	mv	a1, s1
.LBB177_7:                              # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a0, .LBB177_7
# %bb.8:
	li	s4, 1
	sd	s4, 0(s1)
	addi	a0, s2, 256
	mv	a1, s1
	call	rt_table_insert
	bgez	a0, .LBB177_16
# %bb.9:
	mv	s3, a0
	amoswap.w.aq	a0, s4, (s2)
	beqz	a0, .LBB177_14
# %bb.10:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB177_12
.LBB177_11:                             #   in Loop: Header=BB177_12 Depth=1
	#APP
	#NO_APP
.LBB177_12:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB177_11
# %bb.13:                               #   in Loop: Header=BB177_12 Depth=1
	amoswap.w.aq	a2, a1, (s2)
	bnez	a2, .LBB177_12
.LBB177_14:
	mv	a0, s1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a0, s3
	j	.LBB177_16
.LBB177_15:
	li	a0, -12
.LBB177_16:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end177:
	.size	lang_rt_mutex_create, .Lfunc_end177-lang_rt_mutex_create
                                        # -- End function
	.globl	lang_rt_mutex_create_typed      # -- Begin function lang_rt_mutex_create_typed
	.p2align	2
	.type	lang_rt_mutex_create_typed,@function
lang_rt_mutex_create_typed:             # @lang_rt_mutex_create_typed
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	mv	s3, a0
	li	a0, -256
	addi	a2, s3, -257
	bgeu	a2, a0, .LBB178_2
# %bb.1:
	li	a0, -22
	j	.LBB178_22
.LBB178_2:
	mv	s2, a1
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB178_7
# %bb.3:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB178_5
.LBB178_4:                              #   in Loop: Header=BB178_5 Depth=1
	#APP
	#NO_APP
.LBB178_5:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB178_4
# %bb.6:                                #   in Loop: Header=BB178_5 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB178_5
.LBB178_7:
	li	a0, 296
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB178_21
# %bb.8:
	addi	a0, s1, 296
	mv	a1, s1
.LBB178_9:                              # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a0, .LBB178_9
# %bb.10:
	li	a0, 1
	sd	a0, 0(s1)
	sw	s3, 16(s1)
	beqz	s2, .LBB178_14
# %bb.11:
	beqz	s3, .LBB178_14
# %bb.12:
	add	s3, s3, s1
	addi	a0, s1, 40
	addi	a1, s3, 40
.LBB178_13:                             # =>This Inner Loop Header: Depth=1
	lbu	a2, 0(s2)
	sb	a2, 0(a0)
	addi	a0, a0, 1
	addi	s2, s2, 1
	bne	a0, a1, .LBB178_13
.LBB178_14:
	addi	a0, s4, 256
	mv	a1, s1
	call	rt_table_insert
	bgez	a0, .LBB178_22
# %bb.15:
	mv	s2, a0
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB178_20
# %bb.16:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB178_18
.LBB178_17:                             #   in Loop: Header=BB178_18 Depth=1
	#APP
	#NO_APP
.LBB178_18:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB178_17
# %bb.19:                               #   in Loop: Header=BB178_18 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB178_18
.LBB178_20:
	mv	a0, s1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a0, s2
	j	.LBB178_22
.LBB178_21:
	li	a0, -12
.LBB178_22:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end178:
	.size	lang_rt_mutex_create_typed, .Lfunc_end178-lang_rt_mutex_create_typed
                                        # -- End function
	.globl	lang_rt_mutex_lock              # -- Begin function lang_rt_mutex_lock
	.p2align	2
	.type	lang_rt_mutex_lock,@function
lang_rt_mutex_lock:                     # @lang_rt_mutex_lock
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB179_5
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a2, s2, 256
	li	a0, 1
.LBB179_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB179_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB179_4
	j	.LBB179_6
.LBB179_3:                              #   in Loop: Header=BB179_4 Depth=2
	#APP
	#NO_APP
.LBB179_4:                              #   Parent Loop BB179_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 256(s2)
	bnez	a3, .LBB179_3
	j	.LBB179_2
.LBB179_5:
	li	a0, -22
	ret
.LBB179_6:
	ld	a3, 264(s2)
	li	a0, -22
	beqz	a3, .LBB179_17
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 272(s2)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB179_17
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	s1, 0(a3)
	beqz	s1, .LBB179_17
# %bb.9:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	bnez	a1, .LBB179_17
# %bb.10:
	li	s3, 1
	amoadd.d	zero, s3, (s1)
	fence	rw, w
	sw	zero, 256(s2)
	li	a1, -1
	li	a2, 1
	mv	a0, s1
	li	s4, -1
	call	rt_mutex_lock_core
	amoadd.d.aqrl	a1, s4, (s1)
	bne	a1, s3, .LBB179_18
# %bb.11:
	amoswap.w.aq	a1, s3, (s2)
	beqz	a1, .LBB179_16
# %bb.12:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB179_14
.LBB179_13:                             #   in Loop: Header=BB179_14 Depth=1
	#APP
	#NO_APP
.LBB179_14:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB179_13
# %bb.15:                               #   in Loop: Header=BB179_14 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB179_14
.LBB179_16:
	mv	s3, a0
	mv	a0, s1
	call	rt_free_core
	mv	a0, s3
	mv	a2, s2
.LBB179_17:
	fence	rw, w
	sw	zero, 0(a2)
.LBB179_18:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end179:
	.size	lang_rt_mutex_lock, .Lfunc_end179-lang_rt_mutex_lock
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_mutex_lock_core
.LCPI180_0:
	.quad	6071769643989598209             # 0x5443425254000001
.LCPI180_1:
	.quad	6071225355635523586             # 0x5441534b52000002
	.text
	.p2align	2
	.type	rt_mutex_lock_core,@function
rt_mutex_lock_core:                     # @rt_mutex_lock_core
# %bb.0:
	addi	sp, sp, -160
	sd	ra, 152(sp)                     # 8-byte Folded Spill
	sd	s0, 144(sp)                     # 8-byte Folded Spill
	sd	s1, 136(sp)                     # 8-byte Folded Spill
	sd	s2, 128(sp)                     # 8-byte Folded Spill
	sd	s3, 120(sp)                     # 8-byte Folded Spill
	sd	s4, 112(sp)                     # 8-byte Folded Spill
	sd	s5, 104(sp)                     # 8-byte Folded Spill
	sd	s6, 96(sp)                      # 8-byte Folded Spill
	sd	s7, 88(sp)                      # 8-byte Folded Spill
	sd	s8, 80(sp)                      # 8-byte Folded Spill
	sd	s9, 72(sp)                      # 8-byte Folded Spill
	sd	s10, 64(sp)                     # 8-byte Folded Spill
	sd	s11, 56(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 160
	mv	s2, a2
	mv	s3, a1
	mv	s1, a0
	lui	a0, 244141
	addi	a0, a0, -1536
	sd	a0, 16(sp)                      # 8-byte Folded Spill
	bltz	a1, .LBB180_4
# %bb.1:
	sd	zero, 40(sp)
	sd	zero, 48(sp)
	addi	a1, sp, 40
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB180_3
# %bb.2:
	ld	a0, 40(sp)
	ld	a1, 48(sp)
	ld	a2, 16(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB180_3:
	add	a0, s3, a0
	sltu	a1, a0, s3
	neg	a1, a1
	or	s5, a1, a0
	li	a0, 1
	sd	a0, 32(sp)                      # 8-byte Folded Spill
	j	.LBB180_5
.LBB180_4:
	sd	zero, 32(sp)                    # 8-byte Folded Spill
	li	s5, -1
.LBB180_5:
	lui	a0, %hi(.LCPI180_0)
	ld	a0, %lo(.LCPI180_0)(a0)
	sd	a0, 0(sp)                       # 8-byte Folded Spill
	#APP
	mv	s10, tp
	#NO_APP
	bnez	s10, .LBB180_8
# %bb.6:
	lui	s10, %hi(rt_main_tcb)
	addi	s10, s10, %lo(rt_main_tcb)
	ld	a0, 8(s10)
	bnez	a0, .LBB180_8
# %bb.7:
	li	a0, 1
	sd	a0, 0(s10)
	ld	a0, 0(sp)                       # 8-byte Folded Reload
	sd	a0, 8(s10)
.LBB180_8:
	addi	a0, s10, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB180_10
# %bb.9:
	mv	s10, a0
.LBB180_10:
	lui	s9, %hi(rt_main_tcb)
	addi	s9, s9, %lo(rt_main_tcb)
	lui	a0, %hi(.LCPI180_0)
	lui	a1, %hi(.LCPI180_1)
	ld	a0, %lo(.LCPI180_0)(a0)
	sd	a0, 24(sp)                      # 8-byte Folded Spill
	ld	a0, %lo(.LCPI180_1)(a1)
	sd	a0, 8(sp)                       # 8-byte Folded Spill
	addi	s11, s1, 8
	li	s6, 1
	lui	s8, %hi(.L_MergedGlobals)
	addi	s8, s8, %lo(.L_MergedGlobals)
	addi	s4, s8, 24
	j	.LBB180_12
.LBB180_11:                             #   in Loop: Header=BB180_12 Depth=1
	lw	a0, 20(s1)
	addi	a0, a0, -1
	sw	a0, 20(s1)
	fence	rw, w
	sw	zero, 8(s1)
	bnez	a6, .LBB180_59
.LBB180_12:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB180_37 Depth 2
                                        #     Child Loop BB180_40 Depth 2
                                        #       Child Loop BB180_39 Depth 3
                                        #     Child Loop BB180_43 Depth 2
                                        #     Child Loop BB180_47 Depth 2
                                        #       Child Loop BB180_49 Depth 3
	amoswap.w.aq	a0, s6, (s11)
	bnez	a0, .LBB180_37
# %bb.13:                               #   in Loop: Header=BB180_12 Depth=1
	lw	a0, 12(s1)
	bnez	a0, .LBB180_50
# %bb.14:                               #   in Loop: Header=BB180_12 Depth=1
	ld	a0, 32(s1)
	beqz	a0, .LBB180_51
# %bb.15:                               #   in Loop: Header=BB180_12 Depth=1
	li	a6, -110
	beqz	s3, .LBB180_58
# %bb.16:                               #   in Loop: Header=BB180_12 Depth=1
	beq	a0, s10, .LBB180_57
# %bb.17:                               #   in Loop: Header=BB180_12 Depth=1
	beqz	s2, .LBB180_26
# %bb.18:                               #   in Loop: Header=BB180_12 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB180_21
# %bb.19:                               #   in Loop: Header=BB180_12 Depth=1
	ld	a1, 8(s9)
	mv	a0, s9
	bnez	a1, .LBB180_21
# %bb.20:                               #   in Loop: Header=BB180_12 Depth=1
	sd	s6, 0(s9)
	ld	a0, 0(sp)                       # 8-byte Folded Reload
	sd	a0, 8(s9)
	mv	a0, s9
.LBB180_21:                             #   in Loop: Header=BB180_12 Depth=1
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB180_23
# %bb.22:                               #   in Loop: Header=BB180_12 Depth=1
	mv	a0, a1
.LBB180_23:                             #   in Loop: Header=BB180_12 Depth=1
	ld	a1, 8(a0)
	ld	a2, 24(sp)                      # 8-byte Folded Reload
	beq	a1, a2, .LBB180_25
# %bb.24:                               #   in Loop: Header=BB180_12 Depth=1
	ld	a2, 8(sp)                       # 8-byte Folded Reload
	bne	a1, a2, .LBB180_26
.LBB180_25:                             #   in Loop: Header=BB180_12 Depth=1
	lw	a0, 16(a0)
	bnez	a0, .LBB180_60
.LBB180_26:                             #   in Loop: Header=BB180_12 Depth=1
	bltz	s3, .LBB180_30
# %bb.27:                               #   in Loop: Header=BB180_12 Depth=1
	sd	zero, 40(sp)
	sd	zero, 48(sp)
	addi	a1, sp, 40
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB180_29
# %bb.28:                               #   in Loop: Header=BB180_12 Depth=1
	ld	a0, 40(sp)
	ld	a1, 48(sp)
	ld	a2, 16(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB180_29:                             #   in Loop: Header=BB180_12 Depth=1
	bgeu	a0, s5, .LBB180_58
.LBB180_30:                             #   in Loop: Header=BB180_12 Depth=1
	lw	s7, 24(s1)
	lw	a0, 20(s1)
	addi	a0, a0, 1
	sw	a0, 20(s1)
	fence	rw, w
	sw	zero, 8(s1)
	li	a1, 1
	mv	a0, s1
	li	a2, 0
	call	rt_wfg_enter
	bnez	a0, .LBB180_52
# %bb.31:                               #   in Loop: Header=BB180_12 Depth=1
	addi	a0, s1, 24
	mv	a1, s7
	ld	a2, 32(sp)                      # 8-byte Folded Reload
	mv	a3, s5
	mv	a4, s2
	call	rt_wait_word_until
	#APP
	mv	a1, tp
	#NO_APP
	mv	a6, a0
	bnez	a1, .LBB180_34
# %bb.32:                               #   in Loop: Header=BB180_12 Depth=1
	ld	a0, 8(s9)
	mv	a1, s9
	bnez	a0, .LBB180_34
# %bb.33:                               #   in Loop: Header=BB180_12 Depth=1
	sd	s6, 0(s9)
	ld	a0, 0(sp)                       # 8-byte Folded Reload
	sd	a0, 8(s9)
	mv	a1, s9
.LBB180_34:                             #   in Loop: Header=BB180_12 Depth=1
	addi	a0, a1, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB180_40
# %bb.35:                               #   in Loop: Header=BB180_12 Depth=1
	mv	a1, a0
	j	.LBB180_40
.LBB180_36:                             #   in Loop: Header=BB180_37 Depth=2
	#APP
	#NO_APP
.LBB180_37:                             #   Parent Loop BB180_12 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a0, 8(s1)
	bnez	a0, .LBB180_36
	j	.LBB180_12
.LBB180_38:                             #   in Loop: Header=BB180_40 Depth=2
	lw	a0, 24(s8)
	beqz	a0, .LBB180_40
.LBB180_39:                             #   Parent Loop BB180_12 Depth=1
                                        #     Parent Loop BB180_40 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a0, 24(s8)
	bnez	a0, .LBB180_39
.LBB180_40:                             #   Parent Loop BB180_12 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB180_39 Depth 3
	amoswap.w.aq	a0, s6, (s4)
	bnez	a0, .LBB180_38
# %bb.41:                               #   in Loop: Header=BB180_12 Depth=1
	li	a2, 512
	lui	a0, %hi(rt_wedges+28)
	addi	a0, a0, %lo(rt_wedges+28)
	j	.LBB180_43
.LBB180_42:                             #   in Loop: Header=BB180_43 Depth=2
	addi	a2, a2, -1
	addi	a0, a0, 32
	beqz	a2, .LBB180_46
.LBB180_43:                             #   Parent Loop BB180_12 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 0(a0)
	beqz	a3, .LBB180_42
# %bb.44:                               #   in Loop: Header=BB180_43 Depth=2
	ld	a3, -28(a0)
	bne	a3, a1, .LBB180_42
# %bb.45:                               #   in Loop: Header=BB180_12 Depth=1
	sw	zero, 0(a0)
.LBB180_46:                             #   in Loop: Header=BB180_12 Depth=1
	fence	rw, w
	sw	zero, 24(s8)
.LBB180_47:                             #   Parent Loop BB180_12 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB180_49 Depth 3
	amoswap.w.aq	a0, s6, (s11)
	beqz	a0, .LBB180_11
# %bb.48:                               #   in Loop: Header=BB180_47 Depth=2
	lw	a0, 8(s1)
	beqz	a0, .LBB180_47
.LBB180_49:                             #   Parent Loop BB180_12 Depth=1
                                        #     Parent Loop BB180_47 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a0, 8(s1)
	bnez	a0, .LBB180_49
	j	.LBB180_47
.LBB180_50:
	li	a6, -22
	j	.LBB180_58
.LBB180_51:
	li	a6, 0
	sd	s10, 32(s1)
	j	.LBB180_58
.LBB180_52:
	li	a0, 1
.LBB180_53:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB180_55 Depth 2
	amoswap.w.aq	a1, a0, (s11)
	beqz	a1, .LBB180_56
# %bb.54:                               #   in Loop: Header=BB180_53 Depth=1
	lw	a1, 8(s1)
	beqz	a1, .LBB180_53
.LBB180_55:                             #   Parent Loop BB180_53 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	#APP
	#NO_APP
	lw	a1, 8(s1)
	bnez	a1, .LBB180_55
	j	.LBB180_53
.LBB180_56:
	lw	a0, 20(s1)
	addi	a0, a0, -1
	sw	a0, 20(s1)
.LBB180_57:
	li	a6, -35
.LBB180_58:
	fence	rw, w
	sw	zero, 8(s1)
.LBB180_59:
	mv	a0, a6
	ld	ra, 152(sp)                     # 8-byte Folded Reload
	ld	s0, 144(sp)                     # 8-byte Folded Reload
	ld	s1, 136(sp)                     # 8-byte Folded Reload
	ld	s2, 128(sp)                     # 8-byte Folded Reload
	ld	s3, 120(sp)                     # 8-byte Folded Reload
	ld	s4, 112(sp)                     # 8-byte Folded Reload
	ld	s5, 104(sp)                     # 8-byte Folded Reload
	ld	s6, 96(sp)                      # 8-byte Folded Reload
	ld	s7, 88(sp)                      # 8-byte Folded Reload
	ld	s8, 80(sp)                      # 8-byte Folded Reload
	ld	s9, 72(sp)                      # 8-byte Folded Reload
	ld	s10, 64(sp)                     # 8-byte Folded Reload
	ld	s11, 56(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 160
	ret
.LBB180_60:
	li	a6, -125
	j	.LBB180_58
.Lfunc_end180:
	.size	rt_mutex_lock_core, .Lfunc_end180-rt_mutex_lock_core
                                        # -- End function
	.p2align	2                               # -- Begin function rt_mutex_free
	.type	rt_mutex_free,@function
rt_mutex_free:                          # @rt_mutex_free
# %bb.0:
	beqz	a0, .LBB181_7
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	li	a2, 1
	amoswap.w.aq	a3, a2, (a1)
	beqz	a3, .LBB181_6
# %bb.2:
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB181_4
.LBB181_3:                              #   in Loop: Header=BB181_4 Depth=1
	#APP
	#NO_APP
.LBB181_4:                              # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB181_3
# %bb.5:                                #   in Loop: Header=BB181_4 Depth=1
	amoswap.w.aq	a4, a2, (a1)
	bnez	a4, .LBB181_4
.LBB181_6:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB181_7:
	ret
.Lfunc_end181:
	.size	rt_mutex_free, .Lfunc_end181-rt_mutex_free
                                        # -- End function
	.globl	lang_rt_mutex_lock_timeout      # -- Begin function lang_rt_mutex_lock_timeout
	.p2align	2
	.type	lang_rt_mutex_lock_timeout,@function
lang_rt_mutex_lock_timeout:             # @lang_rt_mutex_lock_timeout
# %bb.0:
	mv	a2, a0
	srli	a0, a0, 51
	bnez	a0, .LBB182_5
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a3, s2, 256
	li	a0, 1
.LBB182_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB182_4 Depth 2
	amoswap.w.aq	a4, a0, (a3)
	bnez	a4, .LBB182_4
	j	.LBB182_6
.LBB182_3:                              #   in Loop: Header=BB182_4 Depth=2
	#APP
	#NO_APP
.LBB182_4:                              #   Parent Loop BB182_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 256(s2)
	bnez	a4, .LBB182_3
	j	.LBB182_2
.LBB182_5:
	li	a0, -22
	ret
.LBB182_6:
	ld	a4, 264(s2)
	li	a0, -22
	beqz	a4, .LBB182_17
# %bb.7:
	slli	a5, a2, 52
	ld	a6, 272(s2)
	srli	a7, a2, 31
	lui	t0, 255
	and	a7, a7, t0
	srli	a5, a5, 52
	or	a5, a7, a5
	bgeu	a5, a6, .LBB182_17
# %bb.8:
	slli	a5, a5, 4
	add	a4, a4, a5
	ld	s1, 0(a4)
	beqz	s1, .LBB182_17
# %bb.9:
	ld	a4, 8(a4)
	srli	a2, a2, 12
	xor	a2, a4, a2
	slli	a2, a2, 33
	bnez	a2, .LBB182_17
# %bb.10:
	li	s3, 1
	amoadd.d	zero, s3, (s1)
	fence	rw, w
	sw	zero, 256(s2)
	li	a2, 1
	mv	a0, s1
	call	rt_mutex_lock_core
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, s3, .LBB182_18
# %bb.11:
	amoswap.w.aq	a1, s3, (s2)
	beqz	a1, .LBB182_16
# %bb.12:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB182_14
.LBB182_13:                             #   in Loop: Header=BB182_14 Depth=1
	#APP
	#NO_APP
.LBB182_14:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB182_13
# %bb.15:                               #   in Loop: Header=BB182_14 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB182_14
.LBB182_16:
	mv	s3, a0
	mv	a0, s1
	call	rt_free_core
	mv	a0, s3
	mv	a3, s2
.LBB182_17:
	fence	rw, w
	sw	zero, 0(a3)
.LBB182_18:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end182:
	.size	lang_rt_mutex_lock_timeout, .Lfunc_end182-lang_rt_mutex_lock_timeout
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_mutex_trylock
.LCPI183_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_mutex_trylock
	.p2align	2
	.type	lang_rt_mutex_trylock,@function
lang_rt_mutex_trylock:                  # @lang_rt_mutex_trylock
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	srli	a1, a0, 51
	bnez	a1, .LBB183_20
# %bb.1:
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a1, s2, 256
	li	a2, 1
.LBB183_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB183_4 Depth 2
	amoswap.w.aq	a3, a2, (a1)
	bnez	a3, .LBB183_4
	j	.LBB183_5
.LBB183_3:                              #   in Loop: Header=BB183_4 Depth=2
	#APP
	#NO_APP
.LBB183_4:                              #   Parent Loop BB183_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 256(s2)
	bnez	a3, .LBB183_3
	j	.LBB183_2
.LBB183_5:
	ld	a2, 264(s2)
	li	s1, -22
	beqz	a2, .LBB183_41
# %bb.6:
	slli	a3, a0, 52
	ld	a5, 272(s2)
	srli	a4, a0, 31
	lui	a6, 255
	and	a4, a4, a6
	srli	a3, a3, 52
	or	a4, a4, a3
	bgeu	a4, a5, .LBB183_41
# %bb.7:
	mv	a3, a0
	slli	a4, a4, 4
	add	a2, a2, a4
	ld	a0, 0(a2)
	beqz	a0, .LBB183_41
# %bb.8:
	ld	a2, 8(a2)
	srli	a3, a3, 12
	xor	a2, a2, a3
	slli	a2, a2, 33
	bnez	a2, .LBB183_41
# %bb.9:
	li	a1, 1
	amoadd.d	zero, a1, (a0)
	fence	rw, w
	sw	zero, 256(s2)
	addi	a2, a0, 8
.LBB183_10:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB183_12 Depth 2
	amoswap.w.aq	a3, a1, (a2)
	bnez	a3, .LBB183_12
	j	.LBB183_13
.LBB183_11:                             #   in Loop: Header=BB183_12 Depth=2
	#APP
	#NO_APP
.LBB183_12:                             #   Parent Loop BB183_10 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 8(a0)
	bnez	a3, .LBB183_11
	j	.LBB183_10
.LBB183_13:
	lw	a1, 12(a0)
	beqz	a1, .LBB183_21
# %bb.14:
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	amoadd.d.aqrl	a2, a1, (a0)
	li	a1, 1
	bne	a2, a1, .LBB183_20
# %bb.15:
	amoswap.w.aq	a1, a1, (s2)
	li	s1, -22
	beqz	a1, .LBB183_40
# %bb.16:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB183_18
.LBB183_17:                             #   in Loop: Header=BB183_18 Depth=1
	#APP
	#NO_APP
.LBB183_18:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB183_17
# %bb.19:                               #   in Loop: Header=BB183_18 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB183_18
	j	.LBB183_40
.LBB183_20:
	li	s1, -22
	j	.LBB183_42
.LBB183_21:
	ld	a1, 32(a0)
	beqz	a1, .LBB183_28
# %bb.22:
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (a0)
	li	a2, 1
	bne	a1, a2, .LBB183_43
# %bb.23:
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	amoswap.w.aq	a2, a2, (a1)
	li	s1, -16
	beqz	a2, .LBB183_40
# %bb.24:
	lui	a2, %hi(.L_MergedGlobals)
	li	a3, 1
	j	.LBB183_26
.LBB183_25:                             #   in Loop: Header=BB183_26 Depth=1
	#APP
	#NO_APP
.LBB183_26:                             # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a2)
	bnez	a4, .LBB183_25
# %bb.27:                               #   in Loop: Header=BB183_26 Depth=1
	amoswap.w.aq	a4, a3, (a1)
	bnez	a4, .LBB183_26
	j	.LBB183_40
.LBB183_28:
	#APP
	mv	a1, tp
	#NO_APP
	bnez	a1, .LBB183_31
# %bb.29:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a2, 8(a1)
	bnez	a2, .LBB183_31
# %bb.30:
	lui	a1, %hi(.LCPI183_0)
	ld	a2, %lo(.LCPI183_0)(a1)
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	li	a3, 1
	sd	a3, 0(a1)
	sd	a2, 8(a1)
.LBB183_31:
	addi	a2, a1, 2047
	ld	a2, 97(a2)
	beqz	a2, .LBB183_33
# %bb.32:
	mv	a1, a2
.LBB183_33:
	sd	a1, 32(a0)
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (a0)
	li	a2, 1
	li	s1, 0
	bne	a1, a2, .LBB183_42
# %bb.34:
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	amoswap.w.aq	a2, a2, (a1)
	beqz	a2, .LBB183_39
# %bb.35:
	lui	a2, %hi(.L_MergedGlobals)
	li	a3, 1
	j	.LBB183_37
.LBB183_36:                             #   in Loop: Header=BB183_37 Depth=1
	#APP
	#NO_APP
.LBB183_37:                             # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a2)
	bnez	a4, .LBB183_36
# %bb.38:                               #   in Loop: Header=BB183_37 Depth=1
	amoswap.w.aq	a4, a3, (a1)
	bnez	a4, .LBB183_37
.LBB183_39:
	li	s1, 0
.LBB183_40:
	call	rt_free_core
	mv	a1, s2
.LBB183_41:
	fence	rw, w
	sw	zero, 0(a1)
.LBB183_42:
	mv	a0, s1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB183_43:
	li	s1, -16
	j	.LBB183_42
.Lfunc_end183:
	.size	lang_rt_mutex_trylock, .Lfunc_end183-lang_rt_mutex_trylock
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_mutex_unlock
.LCPI184_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_mutex_unlock
	.p2align	2
	.type	lang_rt_mutex_unlock,@function
lang_rt_mutex_unlock:                   # @lang_rt_mutex_unlock
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	srli	a1, a0, 51
	bnez	a1, .LBB184_5
# %bb.1:
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a1, s2, 256
	li	a2, 1
.LBB184_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB184_4 Depth 2
	amoswap.w.aq	a3, a2, (a1)
	bnez	a3, .LBB184_4
	j	.LBB184_6
.LBB184_3:                              #   in Loop: Header=BB184_4 Depth=2
	#APP
	#NO_APP
.LBB184_4:                              #   Parent Loop BB184_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 256(s2)
	bnez	a3, .LBB184_3
	j	.LBB184_2
.LBB184_5:
	li	s1, -22
	j	.LBB184_29
.LBB184_6:
	ld	a2, 264(s2)
	li	s1, -22
	beqz	a2, .LBB184_28
# %bb.7:
	slli	a3, a0, 52
	ld	a5, 272(s2)
	srli	a4, a0, 31
	lui	a6, 255
	and	a4, a4, a6
	srli	a3, a3, 52
	or	a4, a4, a3
	bgeu	a4, a5, .LBB184_28
# %bb.8:
	mv	a3, a0
	slli	a4, a4, 4
	add	a2, a2, a4
	ld	a0, 0(a2)
	beqz	a0, .LBB184_28
# %bb.9:
	ld	a2, 8(a2)
	srli	a3, a3, 12
	xor	a2, a2, a3
	slli	a2, a2, 33
	bnez	a2, .LBB184_28
# %bb.10:
	li	a1, 1
	amoadd.d	zero, a1, (a0)
	fence	rw, w
	sw	zero, 256(s2)
	#APP
	mv	a1, tp
	#NO_APP
	bnez	a1, .LBB184_13
# %bb.11:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a2, 8(a1)
	bnez	a2, .LBB184_13
# %bb.12:
	lui	a1, %hi(.LCPI184_0)
	ld	a2, %lo(.LCPI184_0)(a1)
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	li	a3, 1
	sd	a3, 0(a1)
	sd	a2, 8(a1)
.LBB184_13:
	addi	a2, a1, 2047
	ld	a2, 97(a2)
	beqz	a2, .LBB184_15
# %bb.14:
	mv	a1, a2
.LBB184_15:
	addi	a2, a0, 8
	li	a3, 1
.LBB184_16:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB184_18 Depth 2
	amoswap.w.aq	a4, a3, (a2)
	bnez	a4, .LBB184_18
	j	.LBB184_19
.LBB184_17:                             #   in Loop: Header=BB184_18 Depth=2
	#APP
	#NO_APP
.LBB184_18:                             #   Parent Loop BB184_16 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 8(a0)
	bnez	a4, .LBB184_17
	j	.LBB184_16
.LBB184_19:
	lw	a2, 12(a0)
	beqz	a2, .LBB184_30
.LBB184_20:
	fence	rw, w
	sw	zero, 8(a0)
	li	s1, -22
.LBB184_21:
	li	a1, -1
	amoadd.d.aqrl	a2, a1, (a0)
	li	a1, 1
	bne	a2, a1, .LBB184_29
# %bb.22:
	amoswap.w.aq	a1, a1, (s2)
	beqz	a1, .LBB184_27
# %bb.23:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB184_25
.LBB184_24:                             #   in Loop: Header=BB184_25 Depth=1
	#APP
	#NO_APP
.LBB184_25:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB184_24
# %bb.26:                               #   in Loop: Header=BB184_25 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB184_25
.LBB184_27:
	call	rt_free_core
	mv	a1, s2
.LBB184_28:
	fence	rw, w
	sw	zero, 0(a1)
.LBB184_29:
	mv	a0, s1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB184_30:
	ld	a2, 32(a0)
	beqz	a2, .LBB184_20
# %bb.31:
	beq	a2, a1, .LBB184_33
# %bb.32:
	fence	rw, w
	sw	zero, 8(a0)
	li	s1, -1
	j	.LBB184_21
.LBB184_33:
	sd	zero, 32(a0)
	lw	a1, 24(a0)
	addi	a1, a1, 1
	sw	a1, 24(a0)
	lw	a1, 20(a0)
	fence	rw, w
	sw	zero, 8(a0)
	beqz	a1, .LBB184_35
# %bb.34:
	addi	a5, a0, 24
	lui	a2, 524288
	li	a1, 1
	addiw	a2, a2, -1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	mv	a6, a0
	mv	a0, a5
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, a6
.LBB184_35:
	li	s1, 0
	j	.LBB184_21
.Lfunc_end184:
	.size	lang_rt_mutex_unlock, .Lfunc_end184-lang_rt_mutex_unlock
                                        # -- End function
	.globl	lang_rt_mutex_destroy           # -- Begin function lang_rt_mutex_destroy
	.p2align	2
	.type	lang_rt_mutex_destroy,@function
lang_rt_mutex_destroy:                  # @lang_rt_mutex_destroy
# %bb.0:
	mv	a2, a0
	srli	a0, a0, 51
	li	a1, -22
	bnez	a0, .LBB185_11
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	a3, %hi(.L_MergedGlobals)
	addi	a3, a3, %lo(.L_MergedGlobals)
	addi	a4, a3, 256
	li	a0, 1
.LBB185_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB185_4 Depth 2
	amoswap.w.aq	a5, a0, (a4)
	bnez	a5, .LBB185_4
	j	.LBB185_5
.LBB185_3:                              #   in Loop: Header=BB185_4 Depth=2
	#APP
	#NO_APP
.LBB185_4:                              #   Parent Loop BB185_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a5, 256(a3)
	bnez	a5, .LBB185_3
	j	.LBB185_2
.LBB185_5:
	ld	a0, 264(a3)
	beqz	a0, .LBB185_9
# %bb.6:
	slli	a5, a2, 52
	ld	a6, 272(a3)
	srli	a7, a2, 31
	lui	t0, 255
	and	a7, a7, t0
	srli	a5, a5, 52
	or	a5, a7, a5
	bgeu	a5, a6, .LBB185_9
# %bb.7:
	slli	a6, a5, 4
	add	a7, a0, a6
	ld	a0, 0(a7)
	beqz	a0, .LBB185_9
# %bb.8:
	ld	a7, 8(a7)
	srli	a2, a2, 12
	xor	a7, a7, a2
	slli	a7, a7, 33
	beqz	a7, .LBB185_12
.LBB185_9:
	fence	rw, w
	sw	zero, 256(a3)
.LBB185_10:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
.LBB185_11:
	mv	a0, a1
	ret
.LBB185_12:
	li	a7, 1
	amoadd.d	zero, a7, (a0)
	fence	rw, w
	sw	zero, 256(a3)
	addi	t0, a0, 8
.LBB185_13:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB185_15 Depth 2
	amoswap.w.aq	t1, a7, (t0)
	bnez	t1, .LBB185_15
	j	.LBB185_16
.LBB185_14:                             #   in Loop: Header=BB185_15 Depth=2
	#APP
	#NO_APP
.LBB185_15:                             #   Parent Loop BB185_13 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	t1, 8(a0)
	bnez	t1, .LBB185_14
	j	.LBB185_13
.LBB185_16:
	lw	a7, 12(a0)
	beqz	a7, .LBB185_25
# %bb.17:
	fence	rw, w
	sw	zero, 8(a0)
	li	a2, -1
	amoadd.d.aqrl	a4, a2, (a0)
	li	a2, 1
	bne	a4, a2, .LBB185_10
# %bb.18:
	amoswap.w.aq	a1, a2, (a3)
	beqz	a1, .LBB185_23
# %bb.19:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB185_21
.LBB185_20:                             #   in Loop: Header=BB185_21 Depth=1
	#APP
	#NO_APP
.LBB185_21:                             # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a1)
	bnez	a4, .LBB185_20
# %bb.22:                               #   in Loop: Header=BB185_21 Depth=1
	amoswap.w.aq	a4, a2, (a3)
	bnez	a4, .LBB185_21
.LBB185_23:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
.LBB185_24:
	li	a1, -22
	j	.LBB185_10
.LBB185_25:
	ld	a7, 32(a0)
	bnez	a7, .LBB185_27
# %bb.26:
	lw	a7, 20(a0)
	beqz	a7, .LBB185_34
.LBB185_27:
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	amoadd.d.aqrl	a4, a1, (a0)
	li	a2, 1
	li	a1, -16
	bne	a4, a2, .LBB185_10
# %bb.28:
	amoswap.w.aq	a1, a2, (a3)
	beqz	a1, .LBB185_33
# %bb.29:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB185_31
.LBB185_30:                             #   in Loop: Header=BB185_31 Depth=1
	#APP
	#NO_APP
.LBB185_31:                             # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a1)
	bnez	a4, .LBB185_30
# %bb.32:                               #   in Loop: Header=BB185_31 Depth=1
	amoswap.w.aq	a4, a2, (a3)
	bnez	a4, .LBB185_31
.LBB185_33:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	li	a1, -16
	j	.LBB185_10
.LBB185_34:
	li	a7, 1
	sw	a7, 12(a0)
	lw	t0, 24(a0)
	addi	t0, t0, 1
	sw	t0, 24(a0)
	fence	rw, w
	sw	zero, 8(a0)
.LBB185_35:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB185_37 Depth 2
	amoswap.w.aq	t0, a7, (a4)
	bnez	t0, .LBB185_37
	j	.LBB185_38
.LBB185_36:                             #   in Loop: Header=BB185_37 Depth=2
	#APP
	#NO_APP
.LBB185_37:                             #   Parent Loop BB185_35 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	t0, 256(a3)
	bnez	t0, .LBB185_36
	j	.LBB185_35
.LBB185_38:
	ld	a4, 264(a3)
	beqz	a4, .LBB185_42
# %bb.39:
	ld	a7, 272(a3)
	bgeu	a5, a7, .LBB185_42
# %bb.40:
	add	a6, a4, a6
	ld	a4, 0(a6)
	bne	a4, a0, .LBB185_42
# %bb.41:
	ld	a7, 8(a6)
	lui	a4, 524288
	addiw	a4, a4, -1
	xor	a2, a7, a2
	and	a2, a2, a4
	beqz	a2, .LBB185_44
.LBB185_42:
	fence	rw, w
	sw	zero, 256(a3)
	li	a2, -1
	amoadd.d.aqrl	a2, a2, (a0)
	li	a3, 1
	bne	a2, a3, .LBB185_10
# %bb.43:
	call	rt_mutex_free
	j	.LBB185_24
.LBB185_44:
	addi	a7, a7, 1
	sd	a5, 280(a3)
	and	a1, a7, a4
	sd	zero, 0(a6)
	sd	a1, 8(a6)
	fence	rw, w
	sw	zero, 256(a3)
	li	a1, -1
	amoadd.d.aqrl	a3, a1, (a0)
	li	a2, 1
	bne	a3, a2, .LBB185_46
# %bb.45:
	mv	s1, a0
	call	rt_mutex_free
	li	a2, 1
	li	a1, -1
	mv	a0, s1
.LBB185_46:
	amoadd.d.aqrl	a1, a1, (a0)
	bne	a1, a2, .LBB185_48
# %bb.47:
	call	rt_mutex_free
.LBB185_48:
	li	a1, 0
	j	.LBB185_10
.Lfunc_end185:
	.size	lang_rt_mutex_destroy, .Lfunc_end185-lang_rt_mutex_destroy
                                        # -- End function
	.globl	lang_rt_mutex_get               # -- Begin function lang_rt_mutex_get
	.p2align	2
	.type	lang_rt_mutex_get,@function
lang_rt_mutex_get:                      # @lang_rt_mutex_get
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_mutex_get_or_set
.Lfunc_end186:
	.size	lang_rt_mutex_get, .Lfunc_end186-lang_rt_mutex_get
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_mutex_get_or_set
.LCPI187_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.p2align	2
	.type	rt_mutex_get_or_set,@function
rt_mutex_get_or_set:                    # @rt_mutex_get_or_set
# %bb.0:
	mv	a4, a0
	srli	a0, a0, 51
	bnez	a0, .LBB187_5
# %bb.1:
	addi	sp, sp, -80
	sd	ra, 72(sp)                      # 8-byte Folded Spill
	sd	s0, 64(sp)                      # 8-byte Folded Spill
	sd	s1, 56(sp)                      # 8-byte Folded Spill
	sd	s2, 48(sp)                      # 8-byte Folded Spill
	sd	s3, 40(sp)                      # 8-byte Folded Spill
	sd	s4, 32(sp)                      # 8-byte Folded Spill
	sd	s5, 24(sp)                      # 8-byte Folded Spill
	sd	s6, 16(sp)                      # 8-byte Folded Spill
	sd	s7, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 80
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a5, s2, 256
	li	a0, 1
.LBB187_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB187_4 Depth 2
	amoswap.w.aq	a6, a0, (a5)
	bnez	a6, .LBB187_4
	j	.LBB187_6
.LBB187_3:                              #   in Loop: Header=BB187_4 Depth=2
	#APP
	#NO_APP
.LBB187_4:                              #   Parent Loop BB187_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a6, 256(s2)
	bnez	a6, .LBB187_3
	j	.LBB187_2
.LBB187_5:
	li	a0, -22
	ret
.LBB187_6:
	ld	a6, 264(s2)
	li	a0, -22
	beqz	a6, .LBB187_27
# %bb.7:
	slli	a7, a4, 52
	ld	t0, 272(s2)
	srli	t1, a4, 31
	lui	t2, 255
	and	t1, t1, t2
	srli	a7, a7, 52
	or	a7, t1, a7
	bgeu	a7, t0, .LBB187_27
# %bb.8:
	slli	a7, a7, 4
	add	a6, a6, a7
	ld	s1, 0(a6)
	beqz	s1, .LBB187_27
# %bb.9:
	ld	a6, 8(a6)
	srli	a4, a4, 12
	xor	a4, a6, a4
	slli	a4, a4, 33
	bnez	a4, .LBB187_27
# %bb.10:
	li	a0, 1
	amoadd.d	zero, a0, (s1)
	fence	rw, w
	sw	zero, 256(s2)
	beqz	a1, .LBB187_19
# %bb.11:
	lwu	a4, 16(s1)
	xor	a5, a2, a4
	snez	a4, a4
	seqz	a5, a5
	and	a4, a4, a5
	beqz	a4, .LBB187_19
# %bb.12:
	mv	s5, a3
	mv	s4, a2
	mv	s3, a1
	li	a1, -1
	li	a2, 1
	mv	a0, s1
	li	s6, -1
	li	s7, 1
	call	rt_mutex_lock_core
	beqz	a0, .LBB187_30
# %bb.13:
	amoadd.d.aqrl	a1, s6, (s1)
	bne	a1, s7, .LBB187_28
# %bb.14:
	mv	s3, a0
	li	a0, 1
	amoswap.w.aq	a1, a0, (s2)
	beqz	a1, .LBB187_26
# %bb.15:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB187_17
.LBB187_16:                             #   in Loop: Header=BB187_17 Depth=1
	#APP
	#NO_APP
.LBB187_17:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB187_16
# %bb.18:                               #   in Loop: Header=BB187_17 Depth=1
	amoswap.w.aq	a2, a0, (s2)
	bnez	a2, .LBB187_17
	j	.LBB187_26
.LBB187_19:
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, a0, .LBB187_29
# %bb.20:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB187_25
# %bb.21:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB187_23
.LBB187_22:                             #   in Loop: Header=BB187_23 Depth=1
	#APP
	#NO_APP
.LBB187_23:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB187_22
# %bb.24:                               #   in Loop: Header=BB187_23 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB187_23
.LBB187_25:
	li	s3, -22
.LBB187_26:
	mv	a0, s1
	call	rt_free_core
	mv	a5, s2
	mv	a0, s3
.LBB187_27:
	fence	rw, w
	sw	zero, 0(a5)
.LBB187_28:
	ld	ra, 72(sp)                      # 8-byte Folded Reload
	ld	s0, 64(sp)                      # 8-byte Folded Reload
	ld	s1, 56(sp)                      # 8-byte Folded Reload
	ld	s2, 48(sp)                      # 8-byte Folded Reload
	ld	s3, 40(sp)                      # 8-byte Folded Reload
	ld	s4, 32(sp)                      # 8-byte Folded Reload
	ld	s5, 24(sp)                      # 8-byte Folded Reload
	ld	s6, 16(sp)                      # 8-byte Folded Reload
	ld	s7, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 80
	ret
.LBB187_29:
	li	a0, -22
	j	.LBB187_28
.LBB187_30:
	addi	a0, s1, 40
	beqz	s5, .LBB187_33
# %bb.31:
	add	s4, s4, s1
	addi	a1, s4, 40
.LBB187_32:                             # =>This Inner Loop Header: Depth=1
	lbu	a2, 0(s3)
	sb	a2, 0(a0)
	addi	a0, a0, 1
	addi	s3, s3, 1
	bne	a0, a1, .LBB187_32
	j	.LBB187_35
.LBB187_33:
	add	s4, s3, s4
.LBB187_34:                             # =>This Inner Loop Header: Depth=1
	lbu	a1, 0(a0)
	sb	a1, 0(s3)
	addi	s3, s3, 1
	addi	a0, a0, 1
	bne	s3, s4, .LBB187_34
.LBB187_35:
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB187_38
# %bb.36:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB187_38
# %bb.37:
	lui	a0, %hi(.LCPI187_0)
	ld	a1, %lo(.LCPI187_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a2, 1
	sd	a2, 0(a0)
	sd	a1, 8(a0)
.LBB187_38:
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB187_40
# %bb.39:
	mv	a0, a1
.LBB187_40:
	addi	a1, s1, 8
	li	a2, 1
.LBB187_41:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB187_43 Depth 2
	amoswap.w.aq	a3, a2, (a1)
	bnez	a3, .LBB187_43
	j	.LBB187_44
.LBB187_42:                             #   in Loop: Header=BB187_43 Depth=2
	#APP
	#NO_APP
.LBB187_43:                             #   Parent Loop BB187_41 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 8(s1)
	bnez	a3, .LBB187_42
	j	.LBB187_41
.LBB187_44:
	lw	a1, 12(s1)
	beqz	a1, .LBB187_52
.LBB187_45:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -22
.LBB187_46:
	li	a1, -1
	amoadd.d.aqrl	a2, a1, (s1)
	li	a1, 1
	bne	a2, a1, .LBB187_28
# %bb.47:
	mv	s3, a0
	amoswap.w.aq	a0, a1, (s2)
	beqz	a0, .LBB187_26
# %bb.48:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB187_50
.LBB187_49:                             #   in Loop: Header=BB187_50 Depth=1
	#APP
	#NO_APP
.LBB187_50:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB187_49
# %bb.51:                               #   in Loop: Header=BB187_50 Depth=1
	amoswap.w.aq	a2, a1, (s2)
	bnez	a2, .LBB187_50
	j	.LBB187_26
.LBB187_52:
	ld	a1, 32(s1)
	beqz	a1, .LBB187_45
# %bb.53:
	beq	a1, a0, .LBB187_55
# %bb.54:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -1
	j	.LBB187_46
.LBB187_55:
	sd	zero, 32(s1)
	lw	a0, 24(s1)
	addi	a0, a0, 1
	sw	a0, 24(s1)
	lw	a0, 20(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	a0, .LBB187_46
# %bb.56:
	addi	a0, s1, 24
	lui	a2, 524288
	li	a1, 1
	addiw	a2, a2, -1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, 0
	j	.LBB187_46
.Lfunc_end187:
	.size	rt_mutex_get_or_set, .Lfunc_end187-rt_mutex_get_or_set
                                        # -- End function
	.globl	lang_rt_mutex_set               # -- Begin function lang_rt_mutex_set
	.p2align	2
	.type	lang_rt_mutex_set,@function
lang_rt_mutex_set:                      # @lang_rt_mutex_set
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_mutex_get_or_set
.Lfunc_end188:
	.size	lang_rt_mutex_set, .Lfunc_end188-lang_rt_mutex_set
                                        # -- End function
	.globl	lang_rt_mutex_guard_get         # -- Begin function lang_rt_mutex_guard_get
	.p2align	2
	.type	lang_rt_mutex_guard_get,@function
lang_rt_mutex_guard_get:                # @lang_rt_mutex_guard_get
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_mutex_guard
.Lfunc_end189:
	.size	lang_rt_mutex_guard_get, .Lfunc_end189-lang_rt_mutex_guard_get
                                        # -- End function
	.p2align	2                               # -- Begin function rt_mutex_guard
	.type	rt_mutex_guard,@function
rt_mutex_guard:                         # @rt_mutex_guard
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	srli	a4, a0, 51
	bnez	a4, .LBB190_25
# %bb.1:
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a4, s2, 256
	li	a5, 1
.LBB190_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB190_4 Depth 2
	amoswap.w.aq	a6, a5, (a4)
	bnez	a6, .LBB190_4
	j	.LBB190_5
.LBB190_3:                              #   in Loop: Header=BB190_4 Depth=2
	#APP
	#NO_APP
.LBB190_4:                              #   Parent Loop BB190_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a6, 256(s2)
	bnez	a6, .LBB190_3
	j	.LBB190_2
.LBB190_5:
	ld	a5, 264(s2)
	li	s1, -22
	beqz	a5, .LBB190_36
# %bb.6:
	slli	a6, a0, 52
	ld	t0, 272(s2)
	srli	a7, a0, 31
	lui	t1, 255
	and	a7, a7, t1
	srli	a6, a6, 52
	or	a7, a7, a6
	bgeu	a7, t0, .LBB190_36
# %bb.7:
	mv	a6, a0
	slli	a7, a7, 4
	add	a5, a5, a7
	ld	a0, 0(a5)
	beqz	a0, .LBB190_36
# %bb.8:
	ld	a5, 8(a5)
	srli	a6, a6, 12
	xor	a5, a5, a6
	slli	a5, a5, 33
	bnez	a5, .LBB190_36
# %bb.9:
	li	a4, 1
	amoadd.d	zero, a4, (a0)
	fence	rw, w
	sw	zero, 256(s2)
	addi	a5, a0, 8
.LBB190_10:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB190_12 Depth 2
	amoswap.w.aq	a6, a4, (a5)
	bnez	a6, .LBB190_12
	j	.LBB190_13
.LBB190_11:                             #   in Loop: Header=BB190_12 Depth=2
	#APP
	#NO_APP
.LBB190_12:                             #   Parent Loop BB190_10 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a6, 8(a0)
	bnez	a6, .LBB190_11
	j	.LBB190_10
.LBB190_13:
	beqz	a1, .LBB190_19
# %bb.14:
	lw	a4, 12(a0)
	bnez	a4, .LBB190_19
# %bb.15:
	lwu	a4, 16(a0)
	xor	a5, a2, a4
	snez	a4, a4
	seqz	a5, a5
	and	a4, a4, a5
	beqz	a4, .LBB190_19
# %bb.16:
	addi	a4, a0, 40
	beqz	a3, .LBB190_26
# %bb.17:
	add	a2, a2, a0
	addi	a2, a2, 40
.LBB190_18:                             # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(a1)
	sb	a3, 0(a4)
	addi	a4, a4, 1
	addi	a1, a1, 1
	bne	a4, a2, .LBB190_18
	j	.LBB190_28
.LBB190_19:
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (a0)
	li	a2, 1
	bne	a1, a2, .LBB190_25
# %bb.20:
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	amoswap.w.aq	a2, a2, (a1)
	li	s1, -22
	beqz	a2, .LBB190_35
# %bb.21:
	lui	a2, %hi(.L_MergedGlobals)
	li	a3, 1
	j	.LBB190_23
.LBB190_22:                             #   in Loop: Header=BB190_23 Depth=1
	#APP
	#NO_APP
.LBB190_23:                             # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a2)
	bnez	a4, .LBB190_22
# %bb.24:                               #   in Loop: Header=BB190_23 Depth=1
	amoswap.w.aq	a4, a3, (a1)
	bnez	a4, .LBB190_23
	j	.LBB190_35
.LBB190_25:
	li	s1, -22
	j	.LBB190_37
.LBB190_26:
	add	a2, a1, a2
.LBB190_27:                             # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(a4)
	sb	a3, 0(a1)
	addi	a1, a1, 1
	addi	a4, a4, 1
	bne	a1, a2, .LBB190_27
.LBB190_28:
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	amoadd.d.aqrl	a2, a1, (a0)
	li	a1, 1
	li	s1, 0
	bne	a2, a1, .LBB190_37
# %bb.29:
	amoswap.w.aq	a1, a1, (s2)
	beqz	a1, .LBB190_34
# %bb.30:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB190_32
.LBB190_31:                             #   in Loop: Header=BB190_32 Depth=1
	#APP
	#NO_APP
.LBB190_32:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB190_31
# %bb.33:                               #   in Loop: Header=BB190_32 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB190_32
.LBB190_34:
	li	s1, 0
.LBB190_35:
	call	rt_free_core
	mv	a4, s2
.LBB190_36:
	fence	rw, w
	sw	zero, 0(a4)
.LBB190_37:
	mv	a0, s1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end190:
	.size	rt_mutex_guard, .Lfunc_end190-rt_mutex_guard
                                        # -- End function
	.globl	lang_rt_mutex_guard_set         # -- Begin function lang_rt_mutex_guard_set
	.p2align	2
	.type	lang_rt_mutex_guard_set,@function
lang_rt_mutex_guard_set:                # @lang_rt_mutex_guard_set
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_mutex_guard
.Lfunc_end191:
	.size	lang_rt_mutex_guard_set, .Lfunc_end191-lang_rt_mutex_guard_set
                                        # -- End function
	.globl	lang_rt_rwlock_create           # -- Begin function lang_rt_rwlock_create
	.p2align	2
	.type	lang_rt_rwlock_create,@function
lang_rt_rwlock_create:                  # @lang_rt_rwlock_create
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s2)
	beqz	a1, .LBB192_5
# %bb.1:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB192_3
.LBB192_2:                              #   in Loop: Header=BB192_3 Depth=1
	#APP
	#NO_APP
.LBB192_3:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB192_2
# %bb.4:                                #   in Loop: Header=BB192_3 Depth=1
	amoswap.w.aq	a2, a0, (s2)
	bnez	a2, .LBB192_3
.LBB192_5:
	li	a0, 328
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB192_15
# %bb.6:
	addi	a0, s1, 328
	mv	a1, s1
.LBB192_7:                              # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a0, .LBB192_7
# %bb.8:
	li	s4, 1
	sd	s4, 0(s1)
	addi	a0, s2, 288
	mv	a1, s1
	call	rt_table_insert
	bgez	a0, .LBB192_16
# %bb.9:
	mv	s3, a0
	amoswap.w.aq	a0, s4, (s2)
	beqz	a0, .LBB192_14
# %bb.10:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB192_12
.LBB192_11:                             #   in Loop: Header=BB192_12 Depth=1
	#APP
	#NO_APP
.LBB192_12:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB192_11
# %bb.13:                               #   in Loop: Header=BB192_12 Depth=1
	amoswap.w.aq	a2, a1, (s2)
	bnez	a2, .LBB192_12
.LBB192_14:
	mv	a0, s1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a0, s3
	j	.LBB192_16
.LBB192_15:
	li	a0, -12
.LBB192_16:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end192:
	.size	lang_rt_rwlock_create, .Lfunc_end192-lang_rt_rwlock_create
                                        # -- End function
	.globl	lang_rt_rwlock_create_typed     # -- Begin function lang_rt_rwlock_create_typed
	.p2align	2
	.type	lang_rt_rwlock_create_typed,@function
lang_rt_rwlock_create_typed:            # @lang_rt_rwlock_create_typed
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	mv	s3, a0
	li	a0, -256
	addi	a2, s3, -257
	bgeu	a2, a0, .LBB193_2
# %bb.1:
	li	a0, -22
	j	.LBB193_22
.LBB193_2:
	mv	s2, a1
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB193_7
# %bb.3:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB193_5
.LBB193_4:                              #   in Loop: Header=BB193_5 Depth=1
	#APP
	#NO_APP
.LBB193_5:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB193_4
# %bb.6:                                #   in Loop: Header=BB193_5 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB193_5
.LBB193_7:
	li	a0, 328
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB193_21
# %bb.8:
	addi	a0, s1, 328
	mv	a1, s1
.LBB193_9:                              # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a0, .LBB193_9
# %bb.10:
	li	a0, 1
	sd	a0, 0(s1)
	sw	s3, 44(s1)
	beqz	s2, .LBB193_14
# %bb.11:
	beqz	s3, .LBB193_14
# %bb.12:
	add	s3, s3, s1
	addi	a0, s1, 72
	addi	a1, s3, 72
.LBB193_13:                             # =>This Inner Loop Header: Depth=1
	lbu	a2, 0(s2)
	sb	a2, 0(a0)
	addi	a0, a0, 1
	addi	s2, s2, 1
	bne	a0, a1, .LBB193_13
.LBB193_14:
	addi	a0, s4, 288
	mv	a1, s1
	call	rt_table_insert
	bgez	a0, .LBB193_22
# %bb.15:
	mv	s2, a0
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB193_20
# %bb.16:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB193_18
.LBB193_17:                             #   in Loop: Header=BB193_18 Depth=1
	#APP
	#NO_APP
.LBB193_18:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB193_17
# %bb.19:                               #   in Loop: Header=BB193_18 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB193_18
.LBB193_20:
	mv	a0, s1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a0, s2
	j	.LBB193_22
.LBB193_21:
	li	a0, -12
.LBB193_22:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end193:
	.size	lang_rt_rwlock_create_typed, .Lfunc_end193-lang_rt_rwlock_create_typed
                                        # -- End function
	.globl	lang_rt_rwlock_read_lock        # -- Begin function lang_rt_rwlock_read_lock
	.p2align	2
	.type	lang_rt_rwlock_read_lock,@function
lang_rt_rwlock_read_lock:               # @lang_rt_rwlock_read_lock
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB194_5
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a2, s2, 288
	li	a0, 1
.LBB194_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB194_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB194_4
	j	.LBB194_6
.LBB194_3:                              #   in Loop: Header=BB194_4 Depth=2
	#APP
	#NO_APP
.LBB194_4:                              #   Parent Loop BB194_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 288(s2)
	bnez	a3, .LBB194_3
	j	.LBB194_2
.LBB194_5:
	li	a0, -22
	ret
.LBB194_6:
	ld	a3, 296(s2)
	li	a0, -22
	beqz	a3, .LBB194_17
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 304(s2)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB194_17
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	s1, 0(a3)
	beqz	s1, .LBB194_17
# %bb.9:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	bnez	a1, .LBB194_17
# %bb.10:
	li	s3, 1
	amoadd.d	zero, s3, (s1)
	fence	rw, w
	sw	zero, 288(s2)
	li	a1, -1
	li	a2, 1
	mv	a0, s1
	li	a3, 0
	li	s4, -1
	call	rt_rw_read_lock_core
	amoadd.d.aqrl	a1, s4, (s1)
	bne	a1, s3, .LBB194_18
# %bb.11:
	amoswap.w.aq	a1, s3, (s2)
	beqz	a1, .LBB194_16
# %bb.12:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB194_14
.LBB194_13:                             #   in Loop: Header=BB194_14 Depth=1
	#APP
	#NO_APP
.LBB194_14:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB194_13
# %bb.15:                               #   in Loop: Header=BB194_14 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB194_14
.LBB194_16:
	mv	s3, a0
	mv	a0, s1
	call	rt_free_core
	mv	a0, s3
	mv	a2, s2
.LBB194_17:
	fence	rw, w
	sw	zero, 0(a2)
.LBB194_18:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end194:
	.size	lang_rt_rwlock_read_lock, .Lfunc_end194-lang_rt_rwlock_read_lock
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_rw_read_lock_core
.LCPI195_0:
	.quad	6071769643989598209             # 0x5443425254000001
.LCPI195_1:
	.quad	6071225355635523586             # 0x5441534b52000002
	.text
	.p2align	2
	.type	rt_rw_read_lock_core,@function
rt_rw_read_lock_core:                   # @rt_rw_read_lock_core
# %bb.0:
	addi	sp, sp, -176
	sd	ra, 168(sp)                     # 8-byte Folded Spill
	sd	s0, 160(sp)                     # 8-byte Folded Spill
	sd	s1, 152(sp)                     # 8-byte Folded Spill
	sd	s2, 144(sp)                     # 8-byte Folded Spill
	sd	s3, 136(sp)                     # 8-byte Folded Spill
	sd	s4, 128(sp)                     # 8-byte Folded Spill
	sd	s5, 120(sp)                     # 8-byte Folded Spill
	sd	s6, 112(sp)                     # 8-byte Folded Spill
	sd	s7, 104(sp)                     # 8-byte Folded Spill
	sd	s8, 96(sp)                      # 8-byte Folded Spill
	sd	s9, 88(sp)                      # 8-byte Folded Spill
	sd	s10, 80(sp)                     # 8-byte Folded Spill
	sd	s11, 72(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 176
	sd	a3, 48(sp)                      # 8-byte Folded Spill
	mv	s3, a2
	mv	s4, a1
	mv	s1, a0
	lui	a0, 244141
	addi	a0, a0, -1536
	sd	a0, 24(sp)                      # 8-byte Folded Spill
	bltz	a1, .LBB195_4
# %bb.1:
	sd	zero, 56(sp)
	sd	zero, 64(sp)
	addi	a1, sp, 56
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB195_3
# %bb.2:
	ld	a0, 56(sp)
	ld	a1, 64(sp)
	ld	a2, 24(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB195_3:
	add	a0, s4, a0
	sltu	a1, a0, s4
	neg	a1, a1
	or	s6, a1, a0
	li	a0, 1
	sd	a0, 40(sp)                      # 8-byte Folded Spill
	j	.LBB195_5
.LBB195_4:
	sd	zero, 40(sp)                    # 8-byte Folded Spill
	li	s6, -1
.LBB195_5:
	lui	a0, %hi(.LCPI195_0)
	ld	a0, %lo(.LCPI195_0)(a0)
	sd	a0, 8(sp)                       # 8-byte Folded Spill
	#APP
	mv	s11, tp
	#NO_APP
	bnez	s11, .LBB195_8
# %bb.6:
	lui	s11, %hi(rt_main_tcb)
	addi	s11, s11, %lo(rt_main_tcb)
	ld	a0, 8(s11)
	bnez	a0, .LBB195_8
# %bb.7:
	li	a0, 1
	sd	a0, 0(s11)
	ld	a0, 8(sp)                       # 8-byte Folded Reload
	sd	a0, 8(s11)
.LBB195_8:
	addi	a0, s11, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB195_10
# %bb.9:
	mv	s11, a0
.LBB195_10:
	lui	a0, %hi(.LCPI195_0)
	lui	a1, %hi(.LCPI195_1)
	ld	a0, %lo(.LCPI195_0)(a0)
	sd	a0, 32(sp)                      # 8-byte Folded Spill
	ld	a0, %lo(.LCPI195_1)(a1)
	sd	a0, 16(sp)                      # 8-byte Folded Spill
	addi	s7, s1, 48
	addi	s10, s1, 8
	li	s2, 1
	lui	s5, %hi(.L_MergedGlobals)
	addi	s5, s5, %lo(.L_MergedGlobals)
	addi	s9, s5, 24
.LBB195_11:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB195_17 Depth 2
                                        #     Child Loop BB195_43 Depth 2
                                        #       Child Loop BB195_42 Depth 3
                                        #     Child Loop BB195_46 Depth 2
                                        #     Child Loop BB195_50 Depth 2
                                        #       Child Loop BB195_52 Depth 3
	amoswap.w.aq	a0, s2, (s10)
	bnez	a0, .LBB195_17
# %bb.12:                               #   in Loop: Header=BB195_11 Depth=1
	lw	a0, 12(s1)
	bnez	a0, .LBB195_56
# %bb.13:                               #   in Loop: Header=BB195_11 Depth=1
	lw	a0, 40(s1)
	bnez	a0, .LBB195_57
# %bb.14:                               #   in Loop: Header=BB195_11 Depth=1
	lw	a0, 20(s1)
	beqz	a0, .LBB195_18
# %bb.15:                               #   in Loop: Header=BB195_11 Depth=1
	ld	a0, 48(sp)                      # 8-byte Folded Reload
	beqz	a0, .LBB195_21
	j	.LBB195_63
.LBB195_16:                             #   in Loop: Header=BB195_17 Depth=2
	#APP
	#NO_APP
.LBB195_17:                             #   Parent Loop BB195_11 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a0, 8(s1)
	bnez	a0, .LBB195_16
	j	.LBB195_11
.LBB195_18:                             #   in Loop: Header=BB195_11 Depth=1
	lw	a0, 32(s1)
	beqz	a0, .LBB195_73
# %bb.19:                               #   in Loop: Header=BB195_11 Depth=1
	ld	a0, 48(sp)                      # 8-byte Folded Reload
	bnez	a0, .LBB195_63
# %bb.20:                               #   in Loop: Header=BB195_11 Depth=1
	lw	a0, 36(s1)
	bnez	a0, .LBB195_73
.LBB195_21:                             #   in Loop: Header=BB195_11 Depth=1
	beqz	s4, .LBB195_55
# %bb.22:                               #   in Loop: Header=BB195_11 Depth=1
	beqz	s3, .LBB195_31
# %bb.23:                               #   in Loop: Header=BB195_11 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB195_26
# %bb.24:                               #   in Loop: Header=BB195_11 Depth=1
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB195_26
# %bb.25:                               #   in Loop: Header=BB195_11 Depth=1
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	sd	s2, 0(a1)
	ld	a0, 8(sp)                       # 8-byte Folded Reload
	sd	a0, 8(a1)
	mv	a0, a1
.LBB195_26:                             #   in Loop: Header=BB195_11 Depth=1
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB195_28
# %bb.27:                               #   in Loop: Header=BB195_11 Depth=1
	mv	a0, a1
.LBB195_28:                             #   in Loop: Header=BB195_11 Depth=1
	ld	a1, 8(a0)
	ld	a2, 32(sp)                      # 8-byte Folded Reload
	beq	a1, a2, .LBB195_30
# %bb.29:                               #   in Loop: Header=BB195_11 Depth=1
	ld	a2, 16(sp)                      # 8-byte Folded Reload
	bne	a1, a2, .LBB195_31
.LBB195_30:                             #   in Loop: Header=BB195_11 Depth=1
	lw	a0, 16(a0)
	bnez	a0, .LBB195_78
.LBB195_31:                             #   in Loop: Header=BB195_11 Depth=1
	bltz	s4, .LBB195_35
# %bb.32:                               #   in Loop: Header=BB195_11 Depth=1
	sd	zero, 56(sp)
	sd	zero, 64(sp)
	addi	a1, sp, 56
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB195_34
# %bb.33:                               #   in Loop: Header=BB195_11 Depth=1
	ld	a0, 56(sp)
	ld	a1, 64(sp)
	ld	a2, 24(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB195_34:                             #   in Loop: Header=BB195_11 Depth=1
	bgeu	a0, s6, .LBB195_55
.LBB195_35:                             #   in Loop: Header=BB195_11 Depth=1
	lw	s8, 48(s1)
	lw	a0, 24(s1)
	lw	a1, 28(s1)
	addi	a1, a1, 1
	addi	a0, a0, 1
	sw	a0, 24(s1)
	sw	a1, 28(s1)
	fence	rw, w
	sw	zero, 8(s1)
	li	a1, 2
	mv	a0, s1
	li	a2, 0
	call	rt_wfg_enter
	bnez	a0, .LBB195_64
# %bb.36:                               #   in Loop: Header=BB195_11 Depth=1
	mv	a0, s7
	mv	a1, s8
	ld	a2, 40(sp)                      # 8-byte Folded Reload
	mv	a3, s6
	mv	a4, s3
	call	rt_wait_word_until
	#APP
	mv	a1, tp
	#NO_APP
	bnez	a1, .LBB195_39
# %bb.37:                               #   in Loop: Header=BB195_11 Depth=1
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a2, 8(a1)
	bnez	a2, .LBB195_39
# %bb.38:                               #   in Loop: Header=BB195_11 Depth=1
	lui	a2, %hi(rt_main_tcb)
	addi	a2, a2, %lo(rt_main_tcb)
	sd	s2, 0(a2)
	ld	a1, 8(sp)                       # 8-byte Folded Reload
	sd	a1, 8(a2)
	mv	a1, a2
.LBB195_39:                             #   in Loop: Header=BB195_11 Depth=1
	addi	a2, a1, 2047
	ld	a2, 97(a2)
	beqz	a2, .LBB195_43
# %bb.40:                               #   in Loop: Header=BB195_11 Depth=1
	mv	a1, a2
	j	.LBB195_43
.LBB195_41:                             #   in Loop: Header=BB195_42 Depth=3
	#APP
	#NO_APP
.LBB195_42:                             #   Parent Loop BB195_11 Depth=1
                                        #     Parent Loop BB195_43 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a2, 24(s5)
	bnez	a2, .LBB195_41
.LBB195_43:                             #   Parent Loop BB195_11 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB195_42 Depth 3
	amoswap.w.aq	a2, s2, (s9)
	bnez	a2, .LBB195_42
# %bb.44:                               #   in Loop: Header=BB195_11 Depth=1
	li	a3, 512
	lui	a2, %hi(rt_wedges+28)
	addi	a2, a2, %lo(rt_wedges+28)
	j	.LBB195_46
.LBB195_45:                             #   in Loop: Header=BB195_46 Depth=2
	addi	a3, a3, -1
	addi	a2, a2, 32
	beqz	a3, .LBB195_49
.LBB195_46:                             #   Parent Loop BB195_11 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 0(a2)
	beqz	a4, .LBB195_45
# %bb.47:                               #   in Loop: Header=BB195_46 Depth=2
	ld	a4, -28(a2)
	bne	a4, a1, .LBB195_45
# %bb.48:                               #   in Loop: Header=BB195_11 Depth=1
	sw	zero, 0(a2)
.LBB195_49:                             #   in Loop: Header=BB195_11 Depth=1
	fence	rw, w
	sw	zero, 24(s5)
.LBB195_50:                             #   Parent Loop BB195_11 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB195_52 Depth 3
	amoswap.w.aq	a1, s2, (s10)
	bnez	a1, .LBB195_52
	j	.LBB195_53
.LBB195_51:                             #   in Loop: Header=BB195_52 Depth=3
	#APP
	#NO_APP
.LBB195_52:                             #   Parent Loop BB195_11 Depth=1
                                        #     Parent Loop BB195_50 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a1, 8(s1)
	bnez	a1, .LBB195_51
	j	.LBB195_50
.LBB195_53:                             #   in Loop: Header=BB195_11 Depth=1
	lw	a1, 24(s1)
	lw	a2, 28(s1)
	addi	a2, a2, -1
	addiw	a1, a1, -1
	sw	a1, 24(s1)
	sw	a2, 28(s1)
	bnez	a0, .LBB195_69
# %bb.54:                               #   in Loop: Header=BB195_11 Depth=1
	fence	rw, w
	sw	zero, 8(s1)
	j	.LBB195_11
.LBB195_55:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -110
	j	.LBB195_79
.LBB195_56:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -22
	j	.LBB195_79
.LBB195_57:
	li	a0, 1
	slli	a0, a0, 32
	sd	a0, 16(s1)
	sw	zero, 36(s1)
	sw	zero, 40(s1)
	sd	s11, 56(s1)
	sd	zero, 64(s1)
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB195_60
# %bb.58:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB195_60
# %bb.59:
	li	a1, 1
	sd	a1, 0(a0)
	ld	a1, 8(sp)                       # 8-byte Folded Reload
	sd	a1, 8(a0)
.LBB195_60:
	addi	a1, a0, 2047
	lw	a2, 233(a1)
	li	a3, 15
	bltu	a3, a2, .LBB195_62
# %bb.61:
	slli	a3, a2, 3
	add	a0, a0, a3
	addi	a2, a2, 1
	addi	a0, a0, 2047
	sw	a2, 233(a1)
	sd	s1, 105(a0)
.LBB195_62:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -130
	j	.LBB195_79
.LBB195_63:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -16
	j	.LBB195_79
.LBB195_64:
	li	a0, 1
.LBB195_65:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB195_67 Depth 2
	amoswap.w.aq	a1, a0, (s10)
	bnez	a1, .LBB195_67
	j	.LBB195_68
.LBB195_66:                             #   in Loop: Header=BB195_67 Depth=2
	#APP
	#NO_APP
.LBB195_67:                             #   Parent Loop BB195_65 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a1, 8(s1)
	bnez	a1, .LBB195_66
	j	.LBB195_65
.LBB195_68:
	lw	a0, 24(s1)
	lw	a1, 28(s1)
	addi	a0, a0, -1
	addi	a1, a1, -1
	sw	a0, 24(s1)
	sw	a1, 28(s1)
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -35
	j	.LBB195_79
.LBB195_69:
	lw	a2, 36(s1)
	beqz	a2, .LBB195_71
# %bb.70:
	addi	a2, a2, -1
	sw	a2, 36(s1)
.LBB195_71:
	lw	a2, 48(s1)
	addi	a2, a2, 1
	sw	a2, 48(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	a1, .LBB195_79
# %bb.72:
	lui	a2, 524288
	li	a1, 1
	li	a7, 98
	addiw	a2, a2, -1
	li	a3, 0
	li	a4, 0
	mv	a6, a0
	mv	a0, s7
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, a6
	j	.LBB195_79
.LBB195_73:
	lw	a1, 16(s1)
	lw	a0, 36(s1)
	addi	a1, a1, 1
	sw	a1, 16(s1)
	beqz	a0, .LBB195_75
# %bb.74:
	addi	a0, a0, -1
	sw	a0, 36(s1)
.LBB195_75:
	ld	a0, 64(s1)
	bnez	a0, .LBB195_77
# %bb.76:
	sd	s11, 64(s1)
.LBB195_77:
	li	a0, 0
	fence	rw, w
	sw	zero, 8(s1)
	j	.LBB195_79
.LBB195_78:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -125
.LBB195_79:
	ld	ra, 168(sp)                     # 8-byte Folded Reload
	ld	s0, 160(sp)                     # 8-byte Folded Reload
	ld	s1, 152(sp)                     # 8-byte Folded Reload
	ld	s2, 144(sp)                     # 8-byte Folded Reload
	ld	s3, 136(sp)                     # 8-byte Folded Reload
	ld	s4, 128(sp)                     # 8-byte Folded Reload
	ld	s5, 120(sp)                     # 8-byte Folded Reload
	ld	s6, 112(sp)                     # 8-byte Folded Reload
	ld	s7, 104(sp)                     # 8-byte Folded Reload
	ld	s8, 96(sp)                      # 8-byte Folded Reload
	ld	s9, 88(sp)                      # 8-byte Folded Reload
	ld	s10, 80(sp)                     # 8-byte Folded Reload
	ld	s11, 72(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 176
	ret
.Lfunc_end195:
	.size	rt_rw_read_lock_core, .Lfunc_end195-rt_rw_read_lock_core
                                        # -- End function
	.p2align	2                               # -- Begin function rt_rwlock_free
	.type	rt_rwlock_free,@function
rt_rwlock_free:                         # @rt_rwlock_free
# %bb.0:
	beqz	a0, .LBB196_7
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	li	a2, 1
	amoswap.w.aq	a3, a2, (a1)
	beqz	a3, .LBB196_6
# %bb.2:
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB196_4
.LBB196_3:                              #   in Loop: Header=BB196_4 Depth=1
	#APP
	#NO_APP
.LBB196_4:                              # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB196_3
# %bb.5:                                #   in Loop: Header=BB196_4 Depth=1
	amoswap.w.aq	a4, a2, (a1)
	bnez	a4, .LBB196_4
.LBB196_6:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB196_7:
	ret
.Lfunc_end196:
	.size	rt_rwlock_free, .Lfunc_end196-rt_rwlock_free
                                        # -- End function
	.globl	lang_rt_rwlock_read_lock_timeout # -- Begin function lang_rt_rwlock_read_lock_timeout
	.p2align	2
	.type	lang_rt_rwlock_read_lock_timeout,@function
lang_rt_rwlock_read_lock_timeout:       # @lang_rt_rwlock_read_lock_timeout
# %bb.0:
	mv	a2, a0
	srli	a0, a0, 51
	bnez	a0, .LBB197_5
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a3, s2, 288
	li	a0, 1
.LBB197_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB197_4 Depth 2
	amoswap.w.aq	a4, a0, (a3)
	bnez	a4, .LBB197_4
	j	.LBB197_6
.LBB197_3:                              #   in Loop: Header=BB197_4 Depth=2
	#APP
	#NO_APP
.LBB197_4:                              #   Parent Loop BB197_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 288(s2)
	bnez	a4, .LBB197_3
	j	.LBB197_2
.LBB197_5:
	li	a0, -22
	ret
.LBB197_6:
	ld	a4, 296(s2)
	li	a0, -22
	beqz	a4, .LBB197_17
# %bb.7:
	slli	a5, a2, 52
	ld	a6, 304(s2)
	srli	a7, a2, 31
	lui	t0, 255
	and	a7, a7, t0
	srli	a5, a5, 52
	or	a5, a7, a5
	bgeu	a5, a6, .LBB197_17
# %bb.8:
	slli	a5, a5, 4
	add	a4, a4, a5
	ld	s1, 0(a4)
	beqz	s1, .LBB197_17
# %bb.9:
	ld	a4, 8(a4)
	srli	a2, a2, 12
	xor	a2, a4, a2
	slli	a2, a2, 33
	bnez	a2, .LBB197_17
# %bb.10:
	li	s3, 1
	amoadd.d	zero, s3, (s1)
	fence	rw, w
	sw	zero, 288(s2)
	li	a2, 1
	mv	a0, s1
	li	a3, 0
	call	rt_rw_read_lock_core
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, s3, .LBB197_18
# %bb.11:
	amoswap.w.aq	a1, s3, (s2)
	beqz	a1, .LBB197_16
# %bb.12:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB197_14
.LBB197_13:                             #   in Loop: Header=BB197_14 Depth=1
	#APP
	#NO_APP
.LBB197_14:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB197_13
# %bb.15:                               #   in Loop: Header=BB197_14 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB197_14
.LBB197_16:
	mv	s3, a0
	mv	a0, s1
	call	rt_free_core
	mv	a0, s3
	mv	a3, s2
.LBB197_17:
	fence	rw, w
	sw	zero, 0(a3)
.LBB197_18:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end197:
	.size	lang_rt_rwlock_read_lock_timeout, .Lfunc_end197-lang_rt_rwlock_read_lock_timeout
                                        # -- End function
	.globl	lang_rt_rwlock_read_trylock     # -- Begin function lang_rt_rwlock_read_trylock
	.p2align	2
	.type	lang_rt_rwlock_read_trylock,@function
lang_rt_rwlock_read_trylock:            # @lang_rt_rwlock_read_trylock
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB198_5
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a2, s2, 288
	li	a0, 1
.LBB198_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB198_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB198_4
	j	.LBB198_6
.LBB198_3:                              #   in Loop: Header=BB198_4 Depth=2
	#APP
	#NO_APP
.LBB198_4:                              #   Parent Loop BB198_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 288(s2)
	bnez	a3, .LBB198_3
	j	.LBB198_2
.LBB198_5:
	li	a0, -22
	ret
.LBB198_6:
	ld	a3, 296(s2)
	li	a0, -22
	beqz	a3, .LBB198_17
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 304(s2)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB198_17
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	s1, 0(a3)
	beqz	s1, .LBB198_17
# %bb.9:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	bnez	a1, .LBB198_17
# %bb.10:
	li	s3, 1
	amoadd.d	zero, s3, (s1)
	fence	rw, w
	sw	zero, 288(s2)
	li	a3, 1
	mv	a0, s1
	li	a2, 0
	call	rt_rw_read_lock_core
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, s3, .LBB198_18
# %bb.11:
	amoswap.w.aq	a1, s3, (s2)
	beqz	a1, .LBB198_16
# %bb.12:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB198_14
.LBB198_13:                             #   in Loop: Header=BB198_14 Depth=1
	#APP
	#NO_APP
.LBB198_14:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB198_13
# %bb.15:                               #   in Loop: Header=BB198_14 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB198_14
.LBB198_16:
	mv	s3, a0
	mv	a0, s1
	call	rt_free_core
	mv	a0, s3
	mv	a2, s2
.LBB198_17:
	fence	rw, w
	sw	zero, 0(a2)
.LBB198_18:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end198:
	.size	lang_rt_rwlock_read_trylock, .Lfunc_end198-lang_rt_rwlock_read_trylock
                                        # -- End function
	.globl	lang_rt_rwlock_read_unlock      # -- Begin function lang_rt_rwlock_read_unlock
	.p2align	2
	.type	lang_rt_rwlock_read_unlock,@function
lang_rt_rwlock_read_unlock:             # @lang_rt_rwlock_read_unlock
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	srli	a1, a0, 51
	bnez	a1, .LBB199_5
# %bb.1:
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a1, s2, 288
	li	a2, 1
.LBB199_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB199_4 Depth 2
	amoswap.w.aq	a3, a2, (a1)
	bnez	a3, .LBB199_4
	j	.LBB199_6
.LBB199_3:                              #   in Loop: Header=BB199_4 Depth=2
	#APP
	#NO_APP
.LBB199_4:                              #   Parent Loop BB199_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 288(s2)
	bnez	a3, .LBB199_3
	j	.LBB199_2
.LBB199_5:
	li	s1, -22
	j	.LBB199_24
.LBB199_6:
	ld	a2, 296(s2)
	li	s1, -22
	beqz	a2, .LBB199_23
# %bb.7:
	slli	a3, a0, 52
	ld	a5, 304(s2)
	srli	a4, a0, 31
	lui	a6, 255
	and	a4, a4, a6
	srli	a3, a3, 52
	or	a4, a4, a3
	bgeu	a4, a5, .LBB199_23
# %bb.8:
	mv	a3, a0
	slli	a4, a4, 4
	add	a2, a2, a4
	ld	a0, 0(a2)
	beqz	a0, .LBB199_23
# %bb.9:
	ld	a2, 8(a2)
	srli	a3, a3, 12
	xor	a2, a2, a3
	slli	a2, a2, 33
	bnez	a2, .LBB199_23
# %bb.10:
	li	a1, 1
	amoadd.d	zero, a1, (a0)
	fence	rw, w
	sw	zero, 288(s2)
	addi	a2, a0, 8
.LBB199_11:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB199_13 Depth 2
	amoswap.w.aq	a3, a1, (a2)
	bnez	a3, .LBB199_13
	j	.LBB199_14
.LBB199_12:                             #   in Loop: Header=BB199_13 Depth=2
	#APP
	#NO_APP
.LBB199_13:                             #   Parent Loop BB199_11 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 8(a0)
	bnez	a3, .LBB199_12
	j	.LBB199_11
.LBB199_14:
	lw	a1, 12(a0)
	beqz	a1, .LBB199_25
.LBB199_15:
	fence	rw, w
	sw	zero, 8(a0)
	li	s1, -22
.LBB199_16:
	li	a1, -1
	amoadd.d.aqrl	a2, a1, (a0)
	li	a1, 1
	bne	a2, a1, .LBB199_24
# %bb.17:
	amoswap.w.aq	a1, a1, (s2)
	beqz	a1, .LBB199_22
# %bb.18:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB199_20
.LBB199_19:                             #   in Loop: Header=BB199_20 Depth=1
	#APP
	#NO_APP
.LBB199_20:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB199_19
# %bb.21:                               #   in Loop: Header=BB199_20 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB199_20
.LBB199_22:
	call	rt_free_core
	mv	a1, s2
.LBB199_23:
	fence	rw, w
	sw	zero, 0(a1)
.LBB199_24:
	mv	a0, s1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB199_25:
	lw	a1, 16(a0)
	beqz	a1, .LBB199_15
# %bb.26:
	addiw	a1, a1, -1
	sw	a1, 16(a0)
	beqz	a1, .LBB199_28
# %bb.27:
	li	s1, 0
	fence	rw, w
	sw	zero, 8(a0)
	j	.LBB199_16
.LBB199_28:
	sd	zero, 64(a0)
	lw	a1, 48(a0)
	addi	a1, a1, 1
	sw	a1, 48(a0)
	lw	a1, 24(a0)
	fence	rw, w
	sw	zero, 8(a0)
	beqz	a1, .LBB199_30
# %bb.29:
	addi	a5, a0, 48
	lui	a2, 524288
	li	a1, 1
	addiw	a2, a2, -1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	mv	a6, a0
	mv	a0, a5
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, a6
.LBB199_30:
	li	s1, 0
	j	.LBB199_16
.Lfunc_end199:
	.size	lang_rt_rwlock_read_unlock, .Lfunc_end199-lang_rt_rwlock_read_unlock
                                        # -- End function
	.globl	lang_rt_rwlock_write_lock       # -- Begin function lang_rt_rwlock_write_lock
	.p2align	2
	.type	lang_rt_rwlock_write_lock,@function
lang_rt_rwlock_write_lock:              # @lang_rt_rwlock_write_lock
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB200_5
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a2, s2, 288
	li	a0, 1
.LBB200_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB200_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB200_4
	j	.LBB200_6
.LBB200_3:                              #   in Loop: Header=BB200_4 Depth=2
	#APP
	#NO_APP
.LBB200_4:                              #   Parent Loop BB200_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 288(s2)
	bnez	a3, .LBB200_3
	j	.LBB200_2
.LBB200_5:
	li	a0, -22
	ret
.LBB200_6:
	ld	a3, 296(s2)
	li	a0, -22
	beqz	a3, .LBB200_17
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 304(s2)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB200_17
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	s1, 0(a3)
	beqz	s1, .LBB200_17
# %bb.9:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	bnez	a1, .LBB200_17
# %bb.10:
	li	s3, 1
	amoadd.d	zero, s3, (s1)
	fence	rw, w
	sw	zero, 288(s2)
	li	a1, -1
	li	a2, 1
	mv	a0, s1
	li	a3, 0
	li	s4, -1
	call	rt_rw_write_lock_core
	amoadd.d.aqrl	a1, s4, (s1)
	bne	a1, s3, .LBB200_18
# %bb.11:
	amoswap.w.aq	a1, s3, (s2)
	beqz	a1, .LBB200_16
# %bb.12:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB200_14
.LBB200_13:                             #   in Loop: Header=BB200_14 Depth=1
	#APP
	#NO_APP
.LBB200_14:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB200_13
# %bb.15:                               #   in Loop: Header=BB200_14 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB200_14
.LBB200_16:
	mv	s3, a0
	mv	a0, s1
	call	rt_free_core
	mv	a0, s3
	mv	a2, s2
.LBB200_17:
	fence	rw, w
	sw	zero, 0(a2)
.LBB200_18:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end200:
	.size	lang_rt_rwlock_write_lock, .Lfunc_end200-lang_rt_rwlock_write_lock
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_rw_write_lock_core
.LCPI201_0:
	.quad	6071769643989598209             # 0x5443425254000001
.LCPI201_1:
	.quad	6071225355635523586             # 0x5441534b52000002
	.text
	.p2align	2
	.type	rt_rw_write_lock_core,@function
rt_rw_write_lock_core:                  # @rt_rw_write_lock_core
# %bb.0:
	addi	sp, sp, -176
	sd	ra, 168(sp)                     # 8-byte Folded Spill
	sd	s0, 160(sp)                     # 8-byte Folded Spill
	sd	s1, 152(sp)                     # 8-byte Folded Spill
	sd	s2, 144(sp)                     # 8-byte Folded Spill
	sd	s3, 136(sp)                     # 8-byte Folded Spill
	sd	s4, 128(sp)                     # 8-byte Folded Spill
	sd	s5, 120(sp)                     # 8-byte Folded Spill
	sd	s6, 112(sp)                     # 8-byte Folded Spill
	sd	s7, 104(sp)                     # 8-byte Folded Spill
	sd	s8, 96(sp)                      # 8-byte Folded Spill
	sd	s9, 88(sp)                      # 8-byte Folded Spill
	sd	s10, 80(sp)                     # 8-byte Folded Spill
	sd	s11, 72(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 176
	sd	a3, 48(sp)                      # 8-byte Folded Spill
	mv	s3, a2
	mv	s4, a1
	mv	s1, a0
	lui	a0, 244141
	addi	a0, a0, -1536
	sd	a0, 32(sp)                      # 8-byte Folded Spill
	bltz	a1, .LBB201_4
# %bb.1:
	sd	zero, 56(sp)
	sd	zero, 64(sp)
	addi	a1, sp, 56
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB201_3
# %bb.2:
	ld	a0, 56(sp)
	ld	a1, 64(sp)
	ld	a2, 32(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB201_3:
	add	a0, s4, a0
	sltu	a1, a0, s4
	neg	a1, a1
	or	s7, a1, a0
	li	s6, 1
	j	.LBB201_5
.LBB201_4:
	li	s6, 0
	li	s7, -1
.LBB201_5:
	lui	a0, %hi(.LCPI201_0)
	ld	a0, %lo(.LCPI201_0)(a0)
	sd	a0, 16(sp)                      # 8-byte Folded Spill
	#APP
	mv	a1, tp
	#NO_APP
	bnez	a1, .LBB201_8
# %bb.6:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a0, 8(a1)
	bnez	a0, .LBB201_8
# %bb.7:
	li	a0, 1
	sd	a0, 0(a1)
	ld	a0, 16(sp)                      # 8-byte Folded Reload
	sd	a0, 8(a1)
.LBB201_8:
	addi	a0, a1, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB201_10
# %bb.9:
	mv	a1, a0
.LBB201_10:
	sd	a1, 8(sp)                       # 8-byte Folded Spill
	lui	s9, %hi(rt_main_tcb)
	addi	s9, s9, %lo(rt_main_tcb)
	lui	a0, %hi(.LCPI201_0)
	lui	a1, %hi(.LCPI201_1)
	ld	a0, %lo(.LCPI201_0)(a0)
	sd	a0, 40(sp)                      # 8-byte Folded Spill
	ld	a0, %lo(.LCPI201_1)(a1)
	sd	a0, 24(sp)                      # 8-byte Folded Spill
	addi	a0, s1, 48
	sd	a0, 0(sp)                       # 8-byte Folded Spill
	addi	s10, s1, 8
	li	s11, 1
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	s5, s2, 24
.LBB201_11:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB201_38 Depth 2
                                        #     Child Loop BB201_41 Depth 2
                                        #       Child Loop BB201_40 Depth 3
                                        #     Child Loop BB201_44 Depth 2
                                        #     Child Loop BB201_48 Depth 2
                                        #       Child Loop BB201_50 Depth 3
	amoswap.w.aq	a0, s11, (s10)
	bnez	a0, .LBB201_38
# %bb.12:                               #   in Loop: Header=BB201_11 Depth=1
	lw	a0, 12(s1)
	bnez	a0, .LBB201_62
# %bb.13:                               #   in Loop: Header=BB201_11 Depth=1
	lw	a0, 40(s1)
	bnez	a0, .LBB201_63
# %bb.14:                               #   in Loop: Header=BB201_11 Depth=1
	lw	a0, 16(s1)
	bnez	a0, .LBB201_16
# %bb.15:                               #   in Loop: Header=BB201_11 Depth=1
	lw	a0, 20(s1)
	beqz	a0, .LBB201_53
.LBB201_16:                             #   in Loop: Header=BB201_11 Depth=1
	ld	a0, 48(sp)                      # 8-byte Folded Reload
	bnez	a0, .LBB201_77
.LBB201_17:                             #   in Loop: Header=BB201_11 Depth=1
	beqz	s4, .LBB201_61
# %bb.18:                               #   in Loop: Header=BB201_11 Depth=1
	beqz	s3, .LBB201_27
# %bb.19:                               #   in Loop: Header=BB201_11 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB201_22
# %bb.20:                               #   in Loop: Header=BB201_11 Depth=1
	ld	a1, 8(s9)
	mv	a0, s9
	bnez	a1, .LBB201_22
# %bb.21:                               #   in Loop: Header=BB201_11 Depth=1
	sd	s11, 0(s9)
	ld	a0, 16(sp)                      # 8-byte Folded Reload
	sd	a0, 8(s9)
	mv	a0, s9
.LBB201_22:                             #   in Loop: Header=BB201_11 Depth=1
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB201_24
# %bb.23:                               #   in Loop: Header=BB201_11 Depth=1
	mv	a0, a1
.LBB201_24:                             #   in Loop: Header=BB201_11 Depth=1
	ld	a1, 8(a0)
	ld	a2, 40(sp)                      # 8-byte Folded Reload
	beq	a1, a2, .LBB201_26
# %bb.25:                               #   in Loop: Header=BB201_11 Depth=1
	ld	a2, 24(sp)                      # 8-byte Folded Reload
	bne	a1, a2, .LBB201_27
.LBB201_26:                             #   in Loop: Header=BB201_11 Depth=1
	lw	a0, 16(a0)
	bnez	a0, .LBB201_78
.LBB201_27:                             #   in Loop: Header=BB201_11 Depth=1
	bltz	s4, .LBB201_31
# %bb.28:                               #   in Loop: Header=BB201_11 Depth=1
	sd	zero, 56(sp)
	sd	zero, 64(sp)
	addi	a1, sp, 56
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB201_30
# %bb.29:                               #   in Loop: Header=BB201_11 Depth=1
	ld	a0, 56(sp)
	ld	a1, 64(sp)
	ld	a2, 32(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB201_30:                             #   in Loop: Header=BB201_11 Depth=1
	bgeu	a0, s7, .LBB201_61
.LBB201_31:                             #   in Loop: Header=BB201_11 Depth=1
	lw	s8, 48(s1)
	lw	a0, 24(s1)
	lw	a1, 32(s1)
	addi	a1, a1, 1
	addi	a0, a0, 1
	sw	a0, 24(s1)
	sw	a1, 32(s1)
	fence	rw, w
	sw	zero, 8(s1)
	li	a1, 2
	mv	a0, s1
	li	a2, 0
	call	rt_wfg_enter
	bnez	a0, .LBB201_69
# %bb.32:                               #   in Loop: Header=BB201_11 Depth=1
	addi	a0, s1, 48
	mv	a1, s8
	mv	a2, s6
	mv	a3, s7
	mv	a4, s3
	call	rt_wait_word_until
	#APP
	mv	a1, tp
	#NO_APP
	bnez	a1, .LBB201_35
# %bb.33:                               #   in Loop: Header=BB201_11 Depth=1
	ld	a2, 8(s9)
	mv	a1, s9
	bnez	a2, .LBB201_35
# %bb.34:                               #   in Loop: Header=BB201_11 Depth=1
	sd	s11, 0(s9)
	ld	a1, 16(sp)                      # 8-byte Folded Reload
	sd	a1, 8(s9)
	mv	a1, s9
.LBB201_35:                             #   in Loop: Header=BB201_11 Depth=1
	addi	a2, a1, 2047
	ld	a2, 97(a2)
	beqz	a2, .LBB201_41
# %bb.36:                               #   in Loop: Header=BB201_11 Depth=1
	mv	a1, a2
	j	.LBB201_41
.LBB201_37:                             #   in Loop: Header=BB201_38 Depth=2
	#APP
	#NO_APP
.LBB201_38:                             #   Parent Loop BB201_11 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a0, 8(s1)
	bnez	a0, .LBB201_37
	j	.LBB201_11
.LBB201_39:                             #   in Loop: Header=BB201_40 Depth=3
	#APP
	#NO_APP
.LBB201_40:                             #   Parent Loop BB201_11 Depth=1
                                        #     Parent Loop BB201_41 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a2, 24(s2)
	bnez	a2, .LBB201_39
.LBB201_41:                             #   Parent Loop BB201_11 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB201_40 Depth 3
	amoswap.w.aq	a2, s11, (s5)
	bnez	a2, .LBB201_40
# %bb.42:                               #   in Loop: Header=BB201_11 Depth=1
	li	a3, 512
	lui	a2, %hi(rt_wedges+28)
	addi	a2, a2, %lo(rt_wedges+28)
	j	.LBB201_44
.LBB201_43:                             #   in Loop: Header=BB201_44 Depth=2
	addi	a3, a3, -1
	addi	a2, a2, 32
	beqz	a3, .LBB201_47
.LBB201_44:                             #   Parent Loop BB201_11 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 0(a2)
	beqz	a4, .LBB201_43
# %bb.45:                               #   in Loop: Header=BB201_44 Depth=2
	ld	a4, -28(a2)
	bne	a4, a1, .LBB201_43
# %bb.46:                               #   in Loop: Header=BB201_11 Depth=1
	sw	zero, 0(a2)
.LBB201_47:                             #   in Loop: Header=BB201_11 Depth=1
	fence	rw, w
	sw	zero, 24(s2)
.LBB201_48:                             #   Parent Loop BB201_11 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB201_50 Depth 3
	amoswap.w.aq	a1, s11, (s10)
	bnez	a1, .LBB201_50
	j	.LBB201_51
.LBB201_49:                             #   in Loop: Header=BB201_50 Depth=3
	#APP
	#NO_APP
.LBB201_50:                             #   Parent Loop BB201_11 Depth=1
                                        #     Parent Loop BB201_48 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a1, 8(s1)
	bnez	a1, .LBB201_49
	j	.LBB201_48
.LBB201_51:                             #   in Loop: Header=BB201_11 Depth=1
	lw	a1, 24(s1)
	lw	a2, 32(s1)
	addi	a2, a2, -1
	addiw	a1, a1, -1
	sw	a1, 24(s1)
	sw	a2, 32(s1)
	bnez	a0, .LBB201_75
# %bb.52:                               #   in Loop: Header=BB201_11 Depth=1
	fence	rw, w
	sw	zero, 8(s1)
	j	.LBB201_11
.LBB201_53:                             #   in Loop: Header=BB201_11 Depth=1
	ld	a0, 48(sp)                      # 8-byte Folded Reload
	bnez	a0, .LBB201_55
# %bb.54:                               #   in Loop: Header=BB201_11 Depth=1
	lw	a0, 36(s1)
	bnez	a0, .LBB201_17
.LBB201_55:
	li	a0, 1
	sw	a0, 20(s1)
	ld	a0, 8(sp)                       # 8-byte Folded Reload
	sd	a0, 56(s1)
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB201_58
# %bb.56:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB201_58
# %bb.57:
	li	a1, 1
	sd	a1, 0(a0)
	ld	a1, 16(sp)                      # 8-byte Folded Reload
	sd	a1, 8(a0)
.LBB201_58:
	addi	a1, a0, 2047
	lw	a2, 233(a1)
	li	a3, 15
	bltu	a3, a2, .LBB201_60
# %bb.59:
	slli	a3, a2, 3
	add	a0, a0, a3
	addi	a2, a2, 1
	addi	a0, a0, 2047
	sw	a2, 233(a1)
	sd	s1, 105(a0)
.LBB201_60:
	li	a0, 0
	fence	rw, w
	sw	zero, 8(s1)
	j	.LBB201_79
.LBB201_61:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -110
	j	.LBB201_79
.LBB201_62:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -22
	j	.LBB201_79
.LBB201_63:
	li	a0, 1
	slli	a0, a0, 32
	sd	a0, 16(s1)
	sw	zero, 36(s1)
	sw	zero, 40(s1)
	ld	a0, 8(sp)                       # 8-byte Folded Reload
	sd	a0, 56(s1)
	sd	zero, 64(s1)
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB201_66
# %bb.64:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB201_66
# %bb.65:
	li	a1, 1
	sd	a1, 0(a0)
	ld	a1, 16(sp)                      # 8-byte Folded Reload
	sd	a1, 8(a0)
.LBB201_66:
	addi	a1, a0, 2047
	lw	a2, 233(a1)
	li	a3, 15
	bltu	a3, a2, .LBB201_68
# %bb.67:
	slli	a3, a2, 3
	add	a0, a0, a3
	addi	a2, a2, 1
	addi	a0, a0, 2047
	sw	a2, 233(a1)
	sd	s1, 105(a0)
.LBB201_68:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -130
	j	.LBB201_79
.LBB201_69:
	li	a0, 1
.LBB201_70:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB201_72 Depth 2
	amoswap.w.aq	a1, a0, (s10)
	beqz	a1, .LBB201_73
# %bb.71:                               #   in Loop: Header=BB201_70 Depth=1
	lw	a1, 8(s1)
	beqz	a1, .LBB201_70
.LBB201_72:                             #   Parent Loop BB201_70 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	#APP
	#NO_APP
	lw	a1, 8(s1)
	bnez	a1, .LBB201_72
	j	.LBB201_70
.LBB201_73:
	lw	a0, 24(s1)
	lw	a1, 32(s1)
	addi	a1, a1, -1
	addiw	a2, a0, -1
	sw	a2, 24(s1)
	sw	a1, 32(s1)
	lw	a0, 48(s1)
	addi	a0, a0, 1
	sw	a0, 48(s1)
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -35
	beqz	a2, .LBB201_79
# %bb.74:
	lui	a2, 524288
	li	a1, 1
	li	a7, 98
	addiw	a2, a2, -1
	li	a3, 0
	li	a4, 0
	ld	a0, 0(sp)                       # 8-byte Folded Reload
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, -35
	j	.LBB201_79
.LBB201_75:
	lw	a2, 48(s1)
	addi	a2, a2, 1
	sw	a2, 48(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	a1, .LBB201_79
# %bb.76:
	lui	a2, 524288
	li	a1, 1
	li	a7, 98
	addiw	a2, a2, -1
	li	a3, 0
	li	a4, 0
	mv	a6, a0
	ld	a0, 0(sp)                       # 8-byte Folded Reload
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, a6
	j	.LBB201_79
.LBB201_77:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -16
	j	.LBB201_79
.LBB201_78:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -125
.LBB201_79:
	ld	ra, 168(sp)                     # 8-byte Folded Reload
	ld	s0, 160(sp)                     # 8-byte Folded Reload
	ld	s1, 152(sp)                     # 8-byte Folded Reload
	ld	s2, 144(sp)                     # 8-byte Folded Reload
	ld	s3, 136(sp)                     # 8-byte Folded Reload
	ld	s4, 128(sp)                     # 8-byte Folded Reload
	ld	s5, 120(sp)                     # 8-byte Folded Reload
	ld	s6, 112(sp)                     # 8-byte Folded Reload
	ld	s7, 104(sp)                     # 8-byte Folded Reload
	ld	s8, 96(sp)                      # 8-byte Folded Reload
	ld	s9, 88(sp)                      # 8-byte Folded Reload
	ld	s10, 80(sp)                     # 8-byte Folded Reload
	ld	s11, 72(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 176
	ret
.Lfunc_end201:
	.size	rt_rw_write_lock_core, .Lfunc_end201-rt_rw_write_lock_core
                                        # -- End function
	.globl	lang_rt_rwlock_write_lock_timeout # -- Begin function lang_rt_rwlock_write_lock_timeout
	.p2align	2
	.type	lang_rt_rwlock_write_lock_timeout,@function
lang_rt_rwlock_write_lock_timeout:      # @lang_rt_rwlock_write_lock_timeout
# %bb.0:
	mv	a2, a0
	srli	a0, a0, 51
	bnez	a0, .LBB202_5
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a3, s2, 288
	li	a0, 1
.LBB202_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB202_4 Depth 2
	amoswap.w.aq	a4, a0, (a3)
	bnez	a4, .LBB202_4
	j	.LBB202_6
.LBB202_3:                              #   in Loop: Header=BB202_4 Depth=2
	#APP
	#NO_APP
.LBB202_4:                              #   Parent Loop BB202_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 288(s2)
	bnez	a4, .LBB202_3
	j	.LBB202_2
.LBB202_5:
	li	a0, -22
	ret
.LBB202_6:
	ld	a4, 296(s2)
	li	a0, -22
	beqz	a4, .LBB202_17
# %bb.7:
	slli	a5, a2, 52
	ld	a6, 304(s2)
	srli	a7, a2, 31
	lui	t0, 255
	and	a7, a7, t0
	srli	a5, a5, 52
	or	a5, a7, a5
	bgeu	a5, a6, .LBB202_17
# %bb.8:
	slli	a5, a5, 4
	add	a4, a4, a5
	ld	s1, 0(a4)
	beqz	s1, .LBB202_17
# %bb.9:
	ld	a4, 8(a4)
	srli	a2, a2, 12
	xor	a2, a4, a2
	slli	a2, a2, 33
	bnez	a2, .LBB202_17
# %bb.10:
	li	s3, 1
	amoadd.d	zero, s3, (s1)
	fence	rw, w
	sw	zero, 288(s2)
	li	a2, 1
	mv	a0, s1
	li	a3, 0
	call	rt_rw_write_lock_core
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, s3, .LBB202_18
# %bb.11:
	amoswap.w.aq	a1, s3, (s2)
	beqz	a1, .LBB202_16
# %bb.12:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB202_14
.LBB202_13:                             #   in Loop: Header=BB202_14 Depth=1
	#APP
	#NO_APP
.LBB202_14:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB202_13
# %bb.15:                               #   in Loop: Header=BB202_14 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB202_14
.LBB202_16:
	mv	s3, a0
	mv	a0, s1
	call	rt_free_core
	mv	a0, s3
	mv	a3, s2
.LBB202_17:
	fence	rw, w
	sw	zero, 0(a3)
.LBB202_18:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end202:
	.size	lang_rt_rwlock_write_lock_timeout, .Lfunc_end202-lang_rt_rwlock_write_lock_timeout
                                        # -- End function
	.globl	lang_rt_rwlock_write_trylock    # -- Begin function lang_rt_rwlock_write_trylock
	.p2align	2
	.type	lang_rt_rwlock_write_trylock,@function
lang_rt_rwlock_write_trylock:           # @lang_rt_rwlock_write_trylock
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB203_5
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a2, s2, 288
	li	a0, 1
.LBB203_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB203_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB203_4
	j	.LBB203_6
.LBB203_3:                              #   in Loop: Header=BB203_4 Depth=2
	#APP
	#NO_APP
.LBB203_4:                              #   Parent Loop BB203_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 288(s2)
	bnez	a3, .LBB203_3
	j	.LBB203_2
.LBB203_5:
	li	a0, -22
	ret
.LBB203_6:
	ld	a3, 296(s2)
	li	a0, -22
	beqz	a3, .LBB203_17
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 304(s2)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB203_17
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	s1, 0(a3)
	beqz	s1, .LBB203_17
# %bb.9:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	bnez	a1, .LBB203_17
# %bb.10:
	li	s3, 1
	amoadd.d	zero, s3, (s1)
	fence	rw, w
	sw	zero, 288(s2)
	li	a3, 1
	mv	a0, s1
	li	a2, 0
	call	rt_rw_write_lock_core
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, s3, .LBB203_18
# %bb.11:
	amoswap.w.aq	a1, s3, (s2)
	beqz	a1, .LBB203_16
# %bb.12:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB203_14
.LBB203_13:                             #   in Loop: Header=BB203_14 Depth=1
	#APP
	#NO_APP
.LBB203_14:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB203_13
# %bb.15:                               #   in Loop: Header=BB203_14 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB203_14
.LBB203_16:
	mv	s3, a0
	mv	a0, s1
	call	rt_free_core
	mv	a0, s3
	mv	a2, s2
.LBB203_17:
	fence	rw, w
	sw	zero, 0(a2)
.LBB203_18:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end203:
	.size	lang_rt_rwlock_write_trylock, .Lfunc_end203-lang_rt_rwlock_write_trylock
                                        # -- End function
	.globl	lang_rt_rwlock_write_unlock     # -- Begin function lang_rt_rwlock_write_unlock
	.p2align	2
	.type	lang_rt_rwlock_write_unlock,@function
lang_rt_rwlock_write_unlock:            # @lang_rt_rwlock_write_unlock
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB204_5
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a2, s2, 288
	li	a0, 1
.LBB204_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB204_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB204_4
	j	.LBB204_6
.LBB204_3:                              #   in Loop: Header=BB204_4 Depth=2
	#APP
	#NO_APP
.LBB204_4:                              #   Parent Loop BB204_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 288(s2)
	bnez	a3, .LBB204_3
	j	.LBB204_2
.LBB204_5:
	li	a0, -22
	ret
.LBB204_6:
	ld	a3, 296(s2)
	li	a0, -22
	beqz	a3, .LBB204_17
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 304(s2)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB204_17
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	s1, 0(a3)
	beqz	s1, .LBB204_17
# %bb.9:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	bnez	a1, .LBB204_17
# %bb.10:
	li	s3, 1
	amoadd.d	zero, s3, (s1)
	fence	rw, w
	sw	zero, 288(s2)
	mv	a0, s1
	call	rt_rw_write_unlock_obj
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, s3, .LBB204_18
# %bb.11:
	amoswap.w.aq	a1, s3, (s2)
	beqz	a1, .LBB204_16
# %bb.12:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB204_14
.LBB204_13:                             #   in Loop: Header=BB204_14 Depth=1
	#APP
	#NO_APP
.LBB204_14:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB204_13
# %bb.15:                               #   in Loop: Header=BB204_14 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB204_14
.LBB204_16:
	mv	s3, a0
	mv	a0, s1
	call	rt_free_core
	mv	a0, s3
	mv	a2, s2
.LBB204_17:
	fence	rw, w
	sw	zero, 0(a2)
.LBB204_18:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end204:
	.size	lang_rt_rwlock_write_unlock, .Lfunc_end204-lang_rt_rwlock_write_unlock
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_rw_write_unlock_obj
.LCPI205_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.p2align	2
	.type	rt_rw_write_unlock_obj,@function
rt_rw_write_unlock_obj:                 # @rt_rw_write_unlock_obj
# %bb.0:
	#APP
	mv	a1, tp
	#NO_APP
	bnez	a1, .LBB205_3
# %bb.1:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a2, 8(a1)
	bnez	a2, .LBB205_3
# %bb.2:
	lui	a1, %hi(.LCPI205_0)
	ld	a2, %lo(.LCPI205_0)(a1)
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	li	a3, 1
	sd	a3, 0(a1)
	sd	a2, 8(a1)
.LBB205_3:
	addi	a2, a1, 2047
	ld	a2, 97(a2)
	beqz	a2, .LBB205_5
# %bb.4:
	mv	a1, a2
.LBB205_5:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	addi	a2, a0, 8
	li	a3, 1
.LBB205_6:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB205_8 Depth 2
	amoswap.w.aq	a4, a3, (a2)
	bnez	a4, .LBB205_8
	j	.LBB205_9
.LBB205_7:                              #   in Loop: Header=BB205_8 Depth=2
	#APP
	#NO_APP
.LBB205_8:                              #   Parent Loop BB205_6 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 8(a0)
	bnez	a4, .LBB205_7
	j	.LBB205_6
.LBB205_9:
	lw	a2, 12(a0)
	beqz	a2, .LBB205_12
.LBB205_10:
	fence	rw, w
	sw	zero, 8(a0)
	li	a0, -22
.LBB205_11:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB205_12:
	lw	a2, 20(a0)
	beqz	a2, .LBB205_10
# %bb.13:
	ld	a2, 56(a0)
	bne	a2, a1, .LBB205_10
# %bb.14:
	sw	zero, 20(a0)
	sw	zero, 40(a0)
	sd	zero, 56(a0)
	#APP
	mv	a1, tp
	#NO_APP
	bnez	a1, .LBB205_17
# %bb.15:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a2, 8(a1)
	bnez	a2, .LBB205_17
# %bb.16:
	lui	a1, %hi(.LCPI205_0)
	ld	a2, %lo(.LCPI205_0)(a1)
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	li	a3, 1
	sd	a3, 0(a1)
	sd	a2, 8(a1)
.LBB205_17:
	addi	a1, a1, 2047
	addi	a1, a1, 105
	lwu	a3, 128(a1)
	beqz	a3, .LBB205_22
# %bb.18:
	mv	a2, a1
	mv	a4, a3
.LBB205_19:                             # =>This Inner Loop Header: Depth=1
	ld	a5, 0(a2)
	beq	a5, a0, .LBB205_21
# %bb.20:                               #   in Loop: Header=BB205_19 Depth=1
	addi	a4, a4, -1
	addi	a2, a2, 8
	bnez	a4, .LBB205_19
	j	.LBB205_22
.LBB205_21:
	addi	a3, a3, -1
	slli	a4, a3, 32
	srli	a4, a4, 29
	add	a4, a1, a4
	ld	a4, 0(a4)
	sd	a4, 0(a2)
	sw	a3, 128(a1)
.LBB205_22:
	lw	a1, 28(a0)
	sw	a1, 36(a0)
	lw	a1, 48(a0)
	addi	a1, a1, 1
	sw	a1, 48(a0)
	lw	a1, 24(a0)
	fence	rw, w
	sw	zero, 8(a0)
	beqz	a1, .LBB205_24
# %bb.23:
	addi	a0, a0, 48
	lui	a2, 524288
	li	a1, 1
	addiw	a2, a2, -1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB205_24:
	li	a0, 0
	j	.LBB205_11
.Lfunc_end205:
	.size	rt_rw_write_unlock_obj, .Lfunc_end205-rt_rw_write_unlock_obj
                                        # -- End function
	.globl	lang_rt_rwlock_destroy          # -- Begin function lang_rt_rwlock_destroy
	.p2align	2
	.type	lang_rt_rwlock_destroy,@function
lang_rt_rwlock_destroy:                 # @lang_rt_rwlock_destroy
# %bb.0:
	mv	a2, a0
	srli	a0, a0, 51
	li	a1, -22
	bnez	a0, .LBB206_11
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	a4, %hi(.L_MergedGlobals)
	addi	a4, a4, %lo(.L_MergedGlobals)
	addi	a3, a4, 288
	li	a0, 1
.LBB206_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB206_4 Depth 2
	amoswap.w.aq	a5, a0, (a3)
	bnez	a5, .LBB206_4
	j	.LBB206_5
.LBB206_3:                              #   in Loop: Header=BB206_4 Depth=2
	#APP
	#NO_APP
.LBB206_4:                              #   Parent Loop BB206_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a5, 288(a4)
	bnez	a5, .LBB206_3
	j	.LBB206_2
.LBB206_5:
	ld	a0, 296(a4)
	beqz	a0, .LBB206_9
# %bb.6:
	slli	a5, a2, 52
	ld	a6, 304(a4)
	srli	a7, a2, 31
	lui	t0, 255
	and	a7, a7, t0
	srli	a5, a5, 52
	or	a5, a7, a5
	bgeu	a5, a6, .LBB206_9
# %bb.7:
	slli	a5, a5, 4
	add	a5, a0, a5
	ld	a0, 0(a5)
	beqz	a0, .LBB206_9
# %bb.8:
	ld	a5, 8(a5)
	srli	a6, a2, 12
	xor	a5, a5, a6
	slli	a5, a5, 33
	beqz	a5, .LBB206_12
.LBB206_9:
	fence	rw, w
	sw	zero, 288(a4)
.LBB206_10:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
.LBB206_11:
	mv	a0, a1
	ret
.LBB206_12:
	li	a5, 1
	amoadd.d	zero, a5, (a0)
	fence	rw, w
	sw	zero, 288(a4)
	addi	a6, a0, 8
.LBB206_13:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB206_15 Depth 2
	amoswap.w.aq	a7, a5, (a6)
	bnez	a7, .LBB206_15
	j	.LBB206_16
.LBB206_14:                             #   in Loop: Header=BB206_15 Depth=2
	#APP
	#NO_APP
.LBB206_15:                             #   Parent Loop BB206_13 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a7, 8(a0)
	bnez	a7, .LBB206_14
	j	.LBB206_13
.LBB206_16:
	lw	a5, 12(a0)
	beqz	a5, .LBB206_25
# %bb.17:
	fence	rw, w
	sw	zero, 8(a0)
	li	a2, -1
	amoadd.d.aqrl	a3, a2, (a0)
	li	a2, 1
	bne	a3, a2, .LBB206_10
# %bb.18:
	amoswap.w.aq	a1, a2, (a4)
	beqz	a1, .LBB206_23
# %bb.19:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB206_21
.LBB206_20:                             #   in Loop: Header=BB206_21 Depth=1
	#APP
	#NO_APP
.LBB206_21:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB206_20
# %bb.22:                               #   in Loop: Header=BB206_21 Depth=1
	amoswap.w.aq	a3, a2, (a4)
	bnez	a3, .LBB206_21
.LBB206_23:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
.LBB206_24:
	li	a1, -22
	j	.LBB206_10
.LBB206_25:
	lw	a1, 16(a0)
	bnez	a1, .LBB206_30
# %bb.26:
	lw	a1, 20(a0)
	bnez	a1, .LBB206_30
# %bb.27:
	lw	a1, 24(a0)
	bnez	a1, .LBB206_30
# %bb.28:
	lw	a1, 28(a0)
	bnez	a1, .LBB206_30
# %bb.29:
	lw	a1, 32(a0)
	beqz	a1, .LBB206_37
.LBB206_30:
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	amoadd.d.aqrl	a3, a1, (a0)
	li	a2, 1
	li	a1, -16
	bne	a3, a2, .LBB206_10
# %bb.31:
	amoswap.w.aq	a1, a2, (a4)
	beqz	a1, .LBB206_36
# %bb.32:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB206_34
.LBB206_33:                             #   in Loop: Header=BB206_34 Depth=1
	#APP
	#NO_APP
.LBB206_34:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB206_33
# %bb.35:                               #   in Loop: Header=BB206_34 Depth=1
	amoswap.w.aq	a3, a2, (a4)
	bnez	a3, .LBB206_34
.LBB206_36:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	li	a1, -16
	j	.LBB206_10
.LBB206_37:
	li	s3, 1
	sw	s3, 12(a0)
	lw	a1, 48(a0)
	addi	a1, a1, 1
	sw	a1, 48(a0)
	fence	rw, w
	sw	zero, 8(a0)
	mv	s2, a0
	mv	a0, a3
	mv	a1, a2
	mv	a2, s2
	call	rt_table_unlink
	li	a1, -1
	mv	s1, s2
	amoadd.d.aqrl	a1, a1, (s2)
	beqz	a0, .LBB206_42
# %bb.38:
	bne	a1, s3, .LBB206_40
# %bb.39:
	mv	a0, s1
	call	rt_rwlock_free
.LBB206_40:
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	li	a2, 1
	bne	a1, a2, .LBB206_44
# %bb.41:
	mv	a0, s1
	call	rt_rwlock_free
	li	a1, 0
	j	.LBB206_10
.LBB206_42:
	bne	a1, s3, .LBB206_24
# %bb.43:
	mv	a0, s1
	call	rt_rwlock_free
	j	.LBB206_24
.LBB206_44:
	li	a1, 0
	j	.LBB206_10
.Lfunc_end206:
	.size	lang_rt_rwlock_destroy, .Lfunc_end206-lang_rt_rwlock_destroy
                                        # -- End function
	.globl	lang_rt_rwlock_get              # -- Begin function lang_rt_rwlock_get
	.p2align	2
	.type	lang_rt_rwlock_get,@function
lang_rt_rwlock_get:                     # @lang_rt_rwlock_get
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_rw_get_or_set
.Lfunc_end207:
	.size	lang_rt_rwlock_get, .Lfunc_end207-lang_rt_rwlock_get
                                        # -- End function
	.p2align	2                               # -- Begin function rt_rw_get_or_set
	.type	rt_rw_get_or_set,@function
rt_rw_get_or_set:                       # @rt_rw_get_or_set
# %bb.0:
	mv	a4, a0
	srli	a0, a0, 51
	bnez	a0, .LBB208_5
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a5, s2, 288
	li	a0, 1
.LBB208_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB208_4 Depth 2
	amoswap.w.aq	a6, a0, (a5)
	bnez	a6, .LBB208_4
	j	.LBB208_6
.LBB208_3:                              #   in Loop: Header=BB208_4 Depth=2
	#APP
	#NO_APP
.LBB208_4:                              #   Parent Loop BB208_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a6, 288(s2)
	bnez	a6, .LBB208_3
	j	.LBB208_2
.LBB208_5:
	li	a0, -22
	ret
.LBB208_6:
	ld	a6, 296(s2)
	li	a0, -22
	beqz	a6, .LBB208_25
# %bb.7:
	slli	a7, a4, 52
	ld	t0, 304(s2)
	srli	t1, a4, 31
	lui	t2, 255
	and	t1, t1, t2
	srli	a7, a7, 52
	or	a7, t1, a7
	bgeu	a7, t0, .LBB208_25
# %bb.8:
	slli	a7, a7, 4
	add	a6, a6, a7
	ld	s1, 0(a6)
	beqz	s1, .LBB208_25
# %bb.9:
	ld	a6, 8(a6)
	srli	a4, a4, 12
	xor	a4, a6, a4
	slli	a4, a4, 33
	bnez	a4, .LBB208_25
# %bb.10:
	li	a0, 1
	amoadd.d	zero, a0, (s1)
	fence	rw, w
	sw	zero, 288(s2)
	beqz	a1, .LBB208_17
# %bb.11:
	lwu	a4, 44(s1)
	xor	a5, a2, a4
	snez	a4, a4
	seqz	a5, a5
	and	a4, a4, a5
	beqz	a4, .LBB208_17
# %bb.12:
	mv	s4, a2
	mv	s3, a1
	li	a1, -1
	li	a2, 1
	mv	a0, s1
	beqz	a3, .LBB208_28
# %bb.13:
	li	a3, 0
	call	rt_rw_write_lock_core
	bnez	a0, .LBB208_29
# %bb.14:
	addi	a0, s1, 72
	add	s4, a0, s4
.LBB208_15:                             # =>This Inner Loop Header: Depth=1
	lbu	a1, 0(s3)
	sb	a1, 0(a0)
	addi	a0, a0, 1
	addi	s3, s3, 1
	bne	a0, s4, .LBB208_15
# %bb.16:
	mv	a0, s1
	call	rt_rw_write_unlock_obj
	j	.LBB208_43
.LBB208_17:
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, a0, .LBB208_27
# %bb.18:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB208_23
# %bb.19:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB208_21
.LBB208_20:                             #   in Loop: Header=BB208_21 Depth=1
	#APP
	#NO_APP
.LBB208_21:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB208_20
# %bb.22:                               #   in Loop: Header=BB208_21 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB208_21
.LBB208_23:
	li	s3, -22
.LBB208_24:
	mv	a0, s1
	call	rt_free_core
	mv	a5, s2
	mv	a0, s3
.LBB208_25:
	fence	rw, w
	sw	zero, 0(a5)
.LBB208_26:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.LBB208_27:
	li	a0, -22
	j	.LBB208_26
.LBB208_28:
	call	rt_rw_read_lock_core
	beqz	a0, .LBB208_35
.LBB208_29:
	li	a1, -1
	amoadd.d.aqrl	a2, a1, (s1)
	li	a1, 1
	bne	a2, a1, .LBB208_26
# %bb.30:
	mv	s3, a0
	amoswap.w.aq	a0, a1, (s2)
	beqz	a0, .LBB208_24
# %bb.31:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB208_33
.LBB208_32:                             #   in Loop: Header=BB208_33 Depth=1
	#APP
	#NO_APP
.LBB208_33:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB208_32
# %bb.34:                               #   in Loop: Header=BB208_33 Depth=1
	amoswap.w.aq	a2, a1, (s2)
	bnez	a2, .LBB208_33
	j	.LBB208_24
.LBB208_35:
	addi	a0, s1, 72
	add	s4, s3, s4
.LBB208_36:                             # =>This Inner Loop Header: Depth=1
	lbu	a1, 0(a0)
	sb	a1, 0(s3)
	addi	s3, s3, 1
	addi	a0, a0, 1
	bne	s3, s4, .LBB208_36
# %bb.37:
	addi	a0, s1, 8
	li	a1, 1
.LBB208_38:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB208_40 Depth 2
	amoswap.w.aq	a2, a1, (a0)
	bnez	a2, .LBB208_40
	j	.LBB208_41
.LBB208_39:                             #   in Loop: Header=BB208_40 Depth=2
	#APP
	#NO_APP
.LBB208_40:                             #   Parent Loop BB208_38 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a2, 8(s1)
	bnez	a2, .LBB208_39
	j	.LBB208_38
.LBB208_41:
	lw	a0, 12(s1)
	beqz	a0, .LBB208_49
.LBB208_42:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -22
.LBB208_43:
	li	a1, -1
	amoadd.d.aqrl	a2, a1, (s1)
	li	a1, 1
	bne	a2, a1, .LBB208_26
# %bb.44:
	mv	s3, a0
	amoswap.w.aq	a0, a1, (s2)
	beqz	a0, .LBB208_24
# %bb.45:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB208_47
.LBB208_46:                             #   in Loop: Header=BB208_47 Depth=1
	#APP
	#NO_APP
.LBB208_47:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB208_46
# %bb.48:                               #   in Loop: Header=BB208_47 Depth=1
	amoswap.w.aq	a2, a1, (s2)
	bnez	a2, .LBB208_47
	j	.LBB208_24
.LBB208_49:
	lw	a0, 16(s1)
	beqz	a0, .LBB208_42
# %bb.50:
	addiw	a0, a0, -1
	sw	a0, 16(s1)
	beqz	a0, .LBB208_52
# %bb.51:
	li	a0, 0
	fence	rw, w
	sw	zero, 8(s1)
	j	.LBB208_43
.LBB208_52:
	sd	zero, 64(s1)
	lw	a0, 48(s1)
	addi	a0, a0, 1
	sw	a0, 48(s1)
	lw	a0, 24(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	a0, .LBB208_43
# %bb.53:
	addi	a0, s1, 48
	lui	a2, 524288
	li	a1, 1
	addiw	a2, a2, -1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, 0
	j	.LBB208_43
.Lfunc_end208:
	.size	rt_rw_get_or_set, .Lfunc_end208-rt_rw_get_or_set
                                        # -- End function
	.globl	lang_rt_rwlock_set              # -- Begin function lang_rt_rwlock_set
	.p2align	2
	.type	lang_rt_rwlock_set,@function
lang_rt_rwlock_set:                     # @lang_rt_rwlock_set
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_rw_get_or_set
.Lfunc_end209:
	.size	lang_rt_rwlock_set, .Lfunc_end209-lang_rt_rwlock_set
                                        # -- End function
	.globl	lang_rt_rwlock_guard_get        # -- Begin function lang_rt_rwlock_guard_get
	.p2align	2
	.type	lang_rt_rwlock_guard_get,@function
lang_rt_rwlock_guard_get:               # @lang_rt_rwlock_guard_get
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_rw_guard
.Lfunc_end210:
	.size	lang_rt_rwlock_guard_get, .Lfunc_end210-lang_rt_rwlock_guard_get
                                        # -- End function
	.p2align	2                               # -- Begin function rt_rw_guard
	.type	rt_rw_guard,@function
rt_rw_guard:                            # @rt_rw_guard
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	srli	a4, a0, 51
	bnez	a4, .LBB211_25
# %bb.1:
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a4, s2, 288
	li	a5, 1
.LBB211_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB211_4 Depth 2
	amoswap.w.aq	a6, a5, (a4)
	bnez	a6, .LBB211_4
	j	.LBB211_5
.LBB211_3:                              #   in Loop: Header=BB211_4 Depth=2
	#APP
	#NO_APP
.LBB211_4:                              #   Parent Loop BB211_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a6, 288(s2)
	bnez	a6, .LBB211_3
	j	.LBB211_2
.LBB211_5:
	ld	a5, 296(s2)
	li	s1, -22
	beqz	a5, .LBB211_36
# %bb.6:
	slli	a6, a0, 52
	ld	t0, 304(s2)
	srli	a7, a0, 31
	lui	t1, 255
	and	a7, a7, t1
	srli	a6, a6, 52
	or	a7, a7, a6
	bgeu	a7, t0, .LBB211_36
# %bb.7:
	mv	a6, a0
	slli	a7, a7, 4
	add	a5, a5, a7
	ld	a0, 0(a5)
	beqz	a0, .LBB211_36
# %bb.8:
	ld	a5, 8(a5)
	srli	a6, a6, 12
	xor	a5, a5, a6
	slli	a5, a5, 33
	bnez	a5, .LBB211_36
# %bb.9:
	li	a4, 1
	amoadd.d	zero, a4, (a0)
	fence	rw, w
	sw	zero, 288(s2)
	addi	a5, a0, 8
.LBB211_10:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB211_12 Depth 2
	amoswap.w.aq	a6, a4, (a5)
	bnez	a6, .LBB211_12
	j	.LBB211_13
.LBB211_11:                             #   in Loop: Header=BB211_12 Depth=2
	#APP
	#NO_APP
.LBB211_12:                             #   Parent Loop BB211_10 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a6, 8(a0)
	bnez	a6, .LBB211_11
	j	.LBB211_10
.LBB211_13:
	beqz	a1, .LBB211_19
# %bb.14:
	lw	a4, 12(a0)
	bnez	a4, .LBB211_19
# %bb.15:
	lwu	a4, 44(a0)
	xor	a5, a2, a4
	snez	a4, a4
	seqz	a5, a5
	and	a4, a4, a5
	beqz	a4, .LBB211_19
# %bb.16:
	addi	a4, a0, 72
	beqz	a3, .LBB211_26
# %bb.17:
	add	a2, a2, a0
	addi	a2, a2, 72
.LBB211_18:                             # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(a1)
	sb	a3, 0(a4)
	addi	a4, a4, 1
	addi	a1, a1, 1
	bne	a4, a2, .LBB211_18
	j	.LBB211_28
.LBB211_19:
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (a0)
	li	a2, 1
	bne	a1, a2, .LBB211_25
# %bb.20:
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	amoswap.w.aq	a2, a2, (a1)
	li	s1, -22
	beqz	a2, .LBB211_35
# %bb.21:
	lui	a2, %hi(.L_MergedGlobals)
	li	a3, 1
	j	.LBB211_23
.LBB211_22:                             #   in Loop: Header=BB211_23 Depth=1
	#APP
	#NO_APP
.LBB211_23:                             # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a2)
	bnez	a4, .LBB211_22
# %bb.24:                               #   in Loop: Header=BB211_23 Depth=1
	amoswap.w.aq	a4, a3, (a1)
	bnez	a4, .LBB211_23
	j	.LBB211_35
.LBB211_25:
	li	s1, -22
	j	.LBB211_37
.LBB211_26:
	add	a2, a1, a2
.LBB211_27:                             # =>This Inner Loop Header: Depth=1
	lbu	a3, 0(a4)
	sb	a3, 0(a1)
	addi	a1, a1, 1
	addi	a4, a4, 1
	bne	a1, a2, .LBB211_27
.LBB211_28:
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	amoadd.d.aqrl	a2, a1, (a0)
	li	a1, 1
	li	s1, 0
	bne	a2, a1, .LBB211_37
# %bb.29:
	amoswap.w.aq	a1, a1, (s2)
	beqz	a1, .LBB211_34
# %bb.30:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB211_32
.LBB211_31:                             #   in Loop: Header=BB211_32 Depth=1
	#APP
	#NO_APP
.LBB211_32:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB211_31
# %bb.33:                               #   in Loop: Header=BB211_32 Depth=1
	amoswap.w.aq	a3, a2, (s2)
	bnez	a3, .LBB211_32
.LBB211_34:
	li	s1, 0
.LBB211_35:
	call	rt_free_core
	mv	a4, s2
.LBB211_36:
	fence	rw, w
	sw	zero, 0(a4)
.LBB211_37:
	mv	a0, s1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end211:
	.size	rt_rw_guard, .Lfunc_end211-rt_rw_guard
                                        # -- End function
	.globl	lang_rt_rwlock_guard_set        # -- Begin function lang_rt_rwlock_guard_set
	.p2align	2
	.type	lang_rt_rwlock_guard_set,@function
lang_rt_rwlock_guard_set:               # @lang_rt_rwlock_guard_set
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a3, 1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_rw_guard
.Lfunc_end212:
	.size	lang_rt_rwlock_guard_set, .Lfunc_end212-lang_rt_rwlock_guard_set
                                        # -- End function
	.globl	lang_rt_cond_create             # -- Begin function lang_rt_cond_create
	.p2align	2
	.type	lang_rt_cond_create,@function
lang_rt_cond_create:                    # @lang_rt_cond_create
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s2)
	beqz	a1, .LBB213_5
# %bb.1:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB213_3
.LBB213_2:                              #   in Loop: Header=BB213_3 Depth=1
	#APP
	#NO_APP
.LBB213_3:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB213_2
# %bb.4:                                #   in Loop: Header=BB213_3 Depth=1
	amoswap.w.aq	a2, a0, (s2)
	bnez	a2, .LBB213_3
.LBB213_5:
	li	a0, 24
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB213_13
# %bb.6:
	sb	zero, 0(s1)
	sb	zero, 1(s1)
	sb	zero, 2(s1)
	sb	zero, 3(s1)
	sb	zero, 4(s1)
	sb	zero, 5(s1)
	sb	zero, 6(s1)
	sb	zero, 7(s1)
	sb	zero, 8(s1)
	sb	zero, 9(s1)
	sb	zero, 10(s1)
	sb	zero, 11(s1)
	sb	zero, 12(s1)
	sb	zero, 13(s1)
	sb	zero, 14(s1)
	sb	zero, 15(s1)
	sb	zero, 16(s1)
	sb	zero, 17(s1)
	sb	zero, 18(s1)
	sb	zero, 19(s1)
	sb	zero, 20(s1)
	sb	zero, 21(s1)
	sb	zero, 22(s1)
	li	s4, 1
	sb	zero, 23(s1)
	sd	s4, 0(s1)
	addi	a0, s2, 320
	mv	a1, s1
	call	rt_table_insert
	bgez	a0, .LBB213_14
# %bb.7:
	mv	s3, a0
	amoswap.w.aq	a0, s4, (s2)
	beqz	a0, .LBB213_12
# %bb.8:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB213_10
.LBB213_9:                              #   in Loop: Header=BB213_10 Depth=1
	#APP
	#NO_APP
.LBB213_10:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB213_9
# %bb.11:                               #   in Loop: Header=BB213_10 Depth=1
	amoswap.w.aq	a2, a1, (s2)
	bnez	a2, .LBB213_10
.LBB213_12:
	mv	a0, s1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a0, s3
	j	.LBB213_14
.LBB213_13:
	li	a0, -12
.LBB213_14:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end213:
	.size	lang_rt_cond_create, .Lfunc_end213-lang_rt_cond_create
                                        # -- End function
	.globl	lang_rt_cond_wait               # -- Begin function lang_rt_cond_wait
	.p2align	2
	.type	lang_rt_cond_wait,@function
lang_rt_cond_wait:                      # @lang_rt_cond_wait
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a2, -1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_cond_wait_common
.Lfunc_end214:
	.size	lang_rt_cond_wait, .Lfunc_end214-lang_rt_cond_wait
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_cond_wait_common
.LCPI215_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.p2align	2
	.type	rt_cond_wait_common,@function
rt_cond_wait_common:                    # @rt_cond_wait_common
# %bb.0:
	mv	a3, a0
	srli	a0, a0, 51
	li	a4, -22
	bnez	a0, .LBB215_11
# %bb.1:
	addi	sp, sp, -80
	sd	ra, 72(sp)                      # 8-byte Folded Spill
	sd	s0, 64(sp)                      # 8-byte Folded Spill
	sd	s1, 56(sp)                      # 8-byte Folded Spill
	sd	s2, 48(sp)                      # 8-byte Folded Spill
	sd	s3, 40(sp)                      # 8-byte Folded Spill
	sd	s4, 32(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 80
	lui	s1, %hi(.L_MergedGlobals)
	addi	s1, s1, %lo(.L_MergedGlobals)
	addi	a0, s1, 320
	li	a5, 1
.LBB215_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB215_4 Depth 2
	amoswap.w.aq	a6, a5, (a0)
	bnez	a6, .LBB215_4
	j	.LBB215_5
.LBB215_3:                              #   in Loop: Header=BB215_4 Depth=2
	#APP
	#NO_APP
.LBB215_4:                              #   Parent Loop BB215_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a6, 320(s1)
	bnez	a6, .LBB215_3
	j	.LBB215_2
.LBB215_5:
	ld	a0, 328(s1)
	beqz	a0, .LBB215_9
# %bb.6:
	lui	a6, 1
	ld	a7, 336(s1)
	addi	a6, a6, -1
	srli	a5, a3, 31
	lui	t0, 255
	and	a5, a5, t0
	and	t0, a3, a6
	or	a5, a5, t0
	bgeu	a5, a7, .LBB215_9
# %bb.7:
	slli	a5, a5, 4
	add	a5, a0, a5
	ld	a0, 0(a5)
	beqz	a0, .LBB215_9
# %bb.8:
	ld	a5, 8(a5)
	srli	a3, a3, 12
	xor	a3, a5, a3
	slli	a3, a3, 33
	beqz	a3, .LBB215_12
.LBB215_9:
	fence	rw, w
	sw	zero, 320(s1)
.LBB215_10:
	ld	ra, 72(sp)                      # 8-byte Folded Reload
	ld	s0, 64(sp)                      # 8-byte Folded Reload
	ld	s1, 56(sp)                      # 8-byte Folded Reload
	ld	s2, 48(sp)                      # 8-byte Folded Reload
	ld	s3, 40(sp)                      # 8-byte Folded Reload
	ld	s4, 32(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 80
.LBB215_11:
	mv	a0, a4
	ret
.LBB215_12:
	li	a5, 1
	amoadd.d	zero, a5, (a0)
	srli	a3, a1, 51
	fence	rw, w
	sw	zero, 320(s1)
	bnez	a3, .LBB215_23
# %bb.13:
	addi	a3, s1, 256
	amoswap.w.aq	a7, a5, (a3)
	beqz	a7, .LBB215_18
# %bb.14:
	li	a7, 1
	j	.LBB215_16
.LBB215_15:                             #   in Loop: Header=BB215_16 Depth=1
	#APP
	#NO_APP
.LBB215_16:                             # =>This Inner Loop Header: Depth=1
	lw	t0, 256(s1)
	bnez	t0, .LBB215_15
# %bb.17:                               #   in Loop: Header=BB215_16 Depth=1
	amoswap.w.aq	t0, a7, (a3)
	bnez	t0, .LBB215_16
.LBB215_18:
	ld	a3, 264(s1)
	beqz	a3, .LBB215_22
# %bb.19:
	ld	a7, 272(s1)
	srli	t0, a1, 31
	lui	t1, 255
	and	t0, t0, t1
	and	a6, a1, a6
	or	a6, t0, a6
	bgeu	a6, a7, .LBB215_22
# %bb.20:
	slli	a6, a6, 4
	add	a6, a3, a6
	ld	a3, 0(a6)
	beqz	a3, .LBB215_22
# %bb.21:
	ld	a6, 8(a6)
	lui	a7, 524288
	srli	a1, a1, 12
	addiw	a7, a7, -1
	xor	a1, a6, a1
	and	a1, a1, a7
	beqz	a1, .LBB215_30
.LBB215_22:
	fence	rw, w
	sw	zero, 256(s1)
.LBB215_23:
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (a0)
	bne	a1, a5, .LBB215_10
# %bb.24:
	li	a1, 1
	amoswap.w.aq	a2, a1, (s1)
	beqz	a2, .LBB215_29
# %bb.25:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB215_27
.LBB215_26:                             #   in Loop: Header=BB215_27 Depth=1
	#APP
	#NO_APP
.LBB215_27:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB215_26
# %bb.28:                               #   in Loop: Header=BB215_27 Depth=1
	amoswap.w.aq	a3, a1, (s1)
	bnez	a3, .LBB215_27
.LBB215_29:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	li	a4, -22
	j	.LBB215_10
.LBB215_30:
	li	a5, 1
	amoadd.d	zero, a5, (a3)
	fence	rw, w
	sw	zero, 256(s1)
	addi	a1, a0, 8
.LBB215_31:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB215_33 Depth 2
	amoswap.w.aq	a6, a5, (a1)
	bnez	a6, .LBB215_33
	j	.LBB215_34
.LBB215_32:                             #   in Loop: Header=BB215_33 Depth=2
	#APP
	#NO_APP
.LBB215_33:                             #   Parent Loop BB215_31 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a6, 8(a0)
	bnez	a6, .LBB215_32
	j	.LBB215_31
.LBB215_34:
	lw	a5, 12(a0)
	beqz	a5, .LBB215_48
# %bb.35:
	fence	rw, w
	sw	zero, 8(a0)
	li	s2, -1
	amoadd.d.aqrl	a1, s2, (a3)
	li	s3, 1
	bne	a1, s3, .LBB215_42
# %bb.36:
	mv	s4, a0
	amoswap.w.aq	a0, s3, (s1)
	beqz	a0, .LBB215_41
# %bb.37:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB215_39
.LBB215_38:                             #   in Loop: Header=BB215_39 Depth=1
	#APP
	#NO_APP
.LBB215_39:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB215_38
# %bb.40:                               #   in Loop: Header=BB215_39 Depth=1
	amoswap.w.aq	a2, a1, (s1)
	bnez	a2, .LBB215_39
.LBB215_41:
	mv	a0, a3
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a0, s4
	li	a4, -22
.LBB215_42:
	amoadd.d.aqrl	a1, s2, (a0)
	bne	a1, s3, .LBB215_10
# %bb.43:
	li	a1, 1
	amoswap.w.aq	a2, a1, (s1)
	beqz	a2, .LBB215_29
# %bb.44:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB215_46
.LBB215_45:                             #   in Loop: Header=BB215_46 Depth=1
	#APP
	#NO_APP
.LBB215_46:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB215_45
# %bb.47:                               #   in Loop: Header=BB215_46 Depth=1
	amoswap.w.aq	a3, a1, (s1)
	bnez	a3, .LBB215_46
	j	.LBB215_29
.LBB215_48:
	lw	a5, 20(a0)
	lw	a4, 16(a0)
	addi	a4, a4, 1
	sw	a4, 16(a0)
	fence	rw, w
	sw	zero, 8(a0)
	#APP
	mv	a6, tp
	#NO_APP
	bnez	a6, .LBB215_51
# %bb.49:
	lui	a6, %hi(rt_main_tcb)
	addi	a6, a6, %lo(rt_main_tcb)
	ld	a4, 8(a6)
	bnez	a4, .LBB215_51
# %bb.50:
	lui	a4, %hi(.LCPI215_0)
	ld	a4, %lo(.LCPI215_0)(a4)
	li	a7, 1
	sd	a7, 0(a6)
	sd	a4, 8(a6)
.LBB215_51:
	addi	a4, a6, 2047
	ld	a4, 97(a4)
	beqz	a4, .LBB215_53
# %bb.52:
	mv	a6, a4
.LBB215_53:
	addi	a4, a3, 8
	li	a7, 1
.LBB215_54:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB215_56 Depth 2
	amoswap.w.aq	t0, a7, (a4)
	bnez	t0, .LBB215_56
	j	.LBB215_57
.LBB215_55:                             #   in Loop: Header=BB215_56 Depth=2
	#APP
	#NO_APP
.LBB215_56:                             #   Parent Loop BB215_54 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	t0, 8(a3)
	bnez	t0, .LBB215_55
	j	.LBB215_54
.LBB215_57:
	lw	a7, 12(a3)
	li	a4, -22
	beqz	a7, .LBB215_76
.LBB215_58:
	fence	rw, w
	sw	zero, 8(a3)
	li	a2, 1
.LBB215_59:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB215_61 Depth 2
	amoswap.w.aq	a5, a2, (a1)
	bnez	a5, .LBB215_61
	j	.LBB215_62
.LBB215_60:                             #   in Loop: Header=BB215_61 Depth=2
	#APP
	#NO_APP
.LBB215_61:                             #   Parent Loop BB215_59 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a5, 8(a0)
	bnez	a5, .LBB215_60
	j	.LBB215_59
.LBB215_62:
	lw	a1, 16(a0)
	addi	a1, a1, -1
	sw	a1, 16(a0)
	fence	rw, w
	sw	zero, 8(a0)
	li	s2, -1
	amoadd.d.aqrl	a1, s2, (a3)
	bne	a1, a2, .LBB215_69
# %bb.63:
	mv	s3, a4
	mv	s4, a0
	li	a0, 1
	amoswap.w.aq	a1, a0, (s1)
	beqz	a1, .LBB215_68
# %bb.64:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB215_66
.LBB215_65:                             #   in Loop: Header=BB215_66 Depth=1
	#APP
	#NO_APP
.LBB215_66:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB215_65
# %bb.67:                               #   in Loop: Header=BB215_66 Depth=1
	amoswap.w.aq	a2, a0, (s1)
	bnez	a2, .LBB215_66
.LBB215_68:
	mv	a0, a3
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a0, s4
	mv	a4, s3
.LBB215_69:
	amoadd.d.aqrl	a2, s2, (a0)
	li	a1, 1
	bne	a2, a1, .LBB215_10
# %bb.70:
	mv	s2, a4
	amoswap.w.aq	a1, a1, (s1)
	beqz	a1, .LBB215_75
# %bb.71:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB215_73
.LBB215_72:                             #   in Loop: Header=BB215_73 Depth=1
	#APP
	#NO_APP
.LBB215_73:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB215_72
# %bb.74:                               #   in Loop: Header=BB215_73 Depth=1
	amoswap.w.aq	a3, a2, (s1)
	bnez	a3, .LBB215_73
.LBB215_75:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a4, s2
	j	.LBB215_10
.LBB215_76:
	ld	a7, 32(a3)
	beqz	a7, .LBB215_58
# %bb.77:
	beq	a7, a6, .LBB215_79
# %bb.78:
	li	a4, -1
	j	.LBB215_58
.LBB215_79:
	sd	a1, 8(sp)                       # 8-byte Folded Spill
	sd	a5, 0(sp)                       # 8-byte Folded Spill
	mv	a6, a2
	mv	s1, a0
	sd	zero, 32(a3)
	lw	a0, 24(a3)
	addi	a0, a0, 1
	sw	a0, 24(a3)
	lw	a0, 20(a3)
	fence	rw, w
	mv	s2, a3
	sw	zero, 8(a3)
	beqz	a0, .LBB215_81
# %bb.80:
	addi	a0, s2, 24
	lui	a2, 524288
	li	a1, 1
	addiw	a2, a2, -1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB215_81:
	bltz	a6, .LBB215_85
# %bb.82:
	sd	zero, 16(sp)
	sd	zero, 24(sp)
	addi	a1, sp, 16
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB215_84
# %bb.83:
	ld	a0, 16(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 24(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB215_84:
	add	a0, a6, a0
	sltu	a1, a0, a6
	neg	a1, a1
	or	s3, a1, a0
	li	s4, 1
	j	.LBB215_86
.LBB215_85:
	li	s4, 0
	li	s3, -1
.LBB215_86:
	li	a1, 3
	mv	a0, s1
	mv	a2, s2
	call	rt_wfg_enter
	beqz	a0, .LBB215_95
# %bb.87:
	li	a0, 1
	ld	a2, 8(sp)                       # 8-byte Folded Reload
	amoswap.w.aq	a3, a0, (a2)
	mv	a1, s1
	bnez	a3, .LBB215_89
	j	.LBB215_91
.LBB215_88:                             #   in Loop: Header=BB215_89 Depth=1
	#APP
	#NO_APP
.LBB215_89:                             # =>This Inner Loop Header: Depth=1
	lw	a3, 8(a1)
	bnez	a3, .LBB215_88
# %bb.90:                               #   in Loop: Header=BB215_89 Depth=1
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB215_89
.LBB215_91:
	lw	a2, 16(a1)
	addi	a2, a2, -1
	sw	a2, 16(a1)
	fence	rw, w
	sw	zero, 8(a1)
	li	s3, -1
	amoadd.d.aqrl	a1, s3, (s2)
	bne	a1, a0, .LBB215_93
# %bb.92:
	mv	a0, s2
	call	rt_mutex_free
.LBB215_93:
	amoadd.d.aqrl	a0, s3, (s1)
	li	a1, 1
	bne	a0, a1, .LBB215_119
# %bb.94:
	mv	a0, s1
	call	rt_cond_free
	li	a4, -35
	j	.LBB215_10
.LBB215_95:
	addi	a0, s1, 20
	li	a4, 1
	ld	a1, 0(sp)                       # 8-byte Folded Reload
	mv	a2, s4
	mv	a3, s3
	call	rt_wait_word_until
	#APP
	mv	a1, tp
	#NO_APP
	sd	a0, 0(sp)                       # 8-byte Folded Spill
	bnez	a1, .LBB215_98
# %bb.96:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a0, 8(a1)
	bnez	a0, .LBB215_98
# %bb.97:
	lui	a0, %hi(.LCPI215_0)
	ld	a0, %lo(.LCPI215_0)(a0)
	li	a2, 1
	sd	a2, 0(a1)
	sd	a0, 8(a1)
.LBB215_98:
	addi	a0, a1, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB215_100
# %bb.99:
	mv	a1, a0
.LBB215_100:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	addi	a2, a0, 24
	li	a3, 1
.LBB215_101:                            # =>This Loop Header: Depth=1
                                        #     Child Loop BB215_103 Depth 2
	amoswap.w.aq	a4, a3, (a2)
	bnez	a4, .LBB215_103
	j	.LBB215_104
.LBB215_102:                            #   in Loop: Header=BB215_103 Depth=2
	#APP
	#NO_APP
.LBB215_103:                            #   Parent Loop BB215_101 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 24(a0)
	bnez	a4, .LBB215_102
	j	.LBB215_101
.LBB215_104:
	lui	a0, %hi(rt_wedges+28)
	addi	a0, a0, %lo(rt_wedges+28)
	li	a2, 512
	j	.LBB215_106
.LBB215_105:                            #   in Loop: Header=BB215_106 Depth=1
	addi	a2, a2, -1
	addi	a0, a0, 32
	beqz	a2, .LBB215_109
.LBB215_106:                            # =>This Inner Loop Header: Depth=1
	lw	a3, 0(a0)
	beqz	a3, .LBB215_105
# %bb.107:                              #   in Loop: Header=BB215_106 Depth=1
	ld	a3, -28(a0)
	bne	a3, a1, .LBB215_105
# %bb.108:
	sw	zero, 0(a0)
.LBB215_109:
	fence	rw, w
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	sw	zero, 24(a0)
	li	a1, 1
	ld	a2, 8(sp)                       # 8-byte Folded Reload
	amoswap.w.aq	a3, a1, (a2)
	mv	a0, s1
	bnez	a3, .LBB215_111
	j	.LBB215_113
.LBB215_110:                            #   in Loop: Header=BB215_111 Depth=1
	#APP
	#NO_APP
.LBB215_111:                            # =>This Inner Loop Header: Depth=1
	lw	a3, 8(a0)
	bnez	a3, .LBB215_110
# %bb.112:                              #   in Loop: Header=BB215_111 Depth=1
	amoswap.w.aq	a3, a1, (a2)
	bnez	a3, .LBB215_111
.LBB215_113:
	lw	a1, 16(a0)
	addi	a1, a1, -1
	sw	a1, 16(a0)
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	mv	a0, s2
	li	a2, 0
	li	s3, -1
	call	rt_mutex_lock_core
	beqz	a0, .LBB215_115
# %bb.114:
	sd	a0, 0(sp)                       # 8-byte Folded Spill
.LBB215_115:
	amoadd.d.aqrl	a0, s3, (s2)
	li	s3, 1
	bne	a0, s3, .LBB215_117
# %bb.116:
	mv	a0, s2
	call	rt_mutex_free
.LBB215_117:
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s1)
	bne	a0, s3, .LBB215_120
# %bb.118:
	mv	a0, s1
	call	rt_cond_free
	ld	a4, 0(sp)                       # 8-byte Folded Reload
	j	.LBB215_10
.LBB215_119:
	li	a4, -35
	j	.LBB215_10
.LBB215_120:
	ld	a4, 0(sp)                       # 8-byte Folded Reload
	j	.LBB215_10
.Lfunc_end215:
	.size	rt_cond_wait_common, .Lfunc_end215-rt_cond_wait_common
                                        # -- End function
	.globl	lang_rt_cond_wait_timeout       # -- Begin function lang_rt_cond_wait_timeout
	.p2align	2
	.type	lang_rt_cond_wait_timeout,@function
lang_rt_cond_wait_timeout:              # @lang_rt_cond_wait_timeout
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_cond_wait_common
.Lfunc_end216:
	.size	lang_rt_cond_wait_timeout, .Lfunc_end216-lang_rt_cond_wait_timeout
                                        # -- End function
	.globl	lang_rt_cond_signal             # -- Begin function lang_rt_cond_signal
	.p2align	2
	.type	lang_rt_cond_signal,@function
lang_rt_cond_signal:                    # @lang_rt_cond_signal
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB217_5
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	s1, %hi(.L_MergedGlobals)
	addi	s1, s1, %lo(.L_MergedGlobals)
	addi	a2, s1, 320
	li	a0, 1
.LBB217_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB217_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB217_4
	j	.LBB217_6
.LBB217_3:                              #   in Loop: Header=BB217_4 Depth=2
	#APP
	#NO_APP
.LBB217_4:                              #   Parent Loop BB217_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 320(s1)
	bnez	a3, .LBB217_3
	j	.LBB217_2
.LBB217_5:
	li	a0, -22
	ret
.LBB217_6:
	ld	a3, 328(s1)
	li	a0, -22
	beqz	a3, .LBB217_30
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 336(s1)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB217_30
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	a6, 0(a3)
	beqz	a6, .LBB217_30
# %bb.9:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	bnez	a1, .LBB217_30
# %bb.10:
	li	a0, 1
	amoadd.d	zero, a0, (a6)
	fence	rw, w
	sw	zero, 320(s1)
	addi	a1, a6, 8
.LBB217_11:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB217_13 Depth 2
	amoswap.w.aq	a2, a0, (a1)
	bnez	a2, .LBB217_13
	j	.LBB217_14
.LBB217_12:                             #   in Loop: Header=BB217_13 Depth=2
	#APP
	#NO_APP
.LBB217_13:                             #   Parent Loop BB217_11 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a2, 8(a6)
	bnez	a2, .LBB217_12
	j	.LBB217_11
.LBB217_14:
	lw	a0, 12(a6)
	beqz	a0, .LBB217_22
# %bb.15:
	fence	rw, w
	sw	zero, 8(a6)
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (a6)
	li	a0, 1
	bne	a1, a0, .LBB217_32
# %bb.16:
	amoswap.w.aq	a0, a0, (s1)
	beqz	a0, .LBB217_21
# %bb.17:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB217_19
.LBB217_18:                             #   in Loop: Header=BB217_19 Depth=1
	#APP
	#NO_APP
.LBB217_19:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB217_18
# %bb.20:                               #   in Loop: Header=BB217_19 Depth=1
	amoswap.w.aq	a2, a1, (s1)
	bnez	a2, .LBB217_19
.LBB217_21:
	li	s2, -22
	j	.LBB217_29
.LBB217_22:
	li	a3, 0
	li	a4, 0
	li	a5, 0
	lw	a2, 20(a6)
	addi	a0, a6, 20
	li	a1, 1
	addi	a7, a2, 1
	li	a2, 1
	sw	a7, 20(a6)
	fence	rw, w
	sw	zero, 8(a6)
	li	a7, 98
	#APP
	ecall
	#NO_APP
	li	a0, -1
	amoadd.d.aqrl	a2, a0, (a6)
	li	a1, 1
	li	a0, 0
	bne	a2, a1, .LBB217_31
# %bb.23:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	amoswap.w.aq	a1, a1, (a0)
	beqz	a1, .LBB217_28
# %bb.24:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB217_26
.LBB217_25:                             #   in Loop: Header=BB217_26 Depth=1
	#APP
	#NO_APP
.LBB217_26:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB217_25
# %bb.27:                               #   in Loop: Header=BB217_26 Depth=1
	amoswap.w.aq	a3, a2, (a0)
	bnez	a3, .LBB217_26
.LBB217_28:
	li	s2, 0
.LBB217_29:
	mv	a0, a6
	call	rt_free_core
	mv	a2, s1
	mv	a0, s2
.LBB217_30:
	fence	rw, w
	sw	zero, 0(a2)
.LBB217_31:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB217_32:
	li	a0, -22
	j	.LBB217_31
.Lfunc_end217:
	.size	lang_rt_cond_signal, .Lfunc_end217-lang_rt_cond_signal
                                        # -- End function
	.p2align	2                               # -- Begin function rt_cond_free
	.type	rt_cond_free,@function
rt_cond_free:                           # @rt_cond_free
# %bb.0:
	beqz	a0, .LBB218_7
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	li	a2, 1
	amoswap.w.aq	a3, a2, (a1)
	beqz	a3, .LBB218_6
# %bb.2:
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB218_4
.LBB218_3:                              #   in Loop: Header=BB218_4 Depth=1
	#APP
	#NO_APP
.LBB218_4:                              # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB218_3
# %bb.5:                                #   in Loop: Header=BB218_4 Depth=1
	amoswap.w.aq	a4, a2, (a1)
	bnez	a4, .LBB218_4
.LBB218_6:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB218_7:
	ret
.Lfunc_end218:
	.size	rt_cond_free, .Lfunc_end218-rt_cond_free
                                        # -- End function
	.globl	lang_rt_cond_broadcast          # -- Begin function lang_rt_cond_broadcast
	.p2align	2
	.type	lang_rt_cond_broadcast,@function
lang_rt_cond_broadcast:                 # @lang_rt_cond_broadcast
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB219_5
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	s1, %hi(.L_MergedGlobals)
	addi	s1, s1, %lo(.L_MergedGlobals)
	addi	a2, s1, 320
	li	a0, 1
.LBB219_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB219_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB219_4
	j	.LBB219_6
.LBB219_3:                              #   in Loop: Header=BB219_4 Depth=2
	#APP
	#NO_APP
.LBB219_4:                              #   Parent Loop BB219_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 320(s1)
	bnez	a3, .LBB219_3
	j	.LBB219_2
.LBB219_5:
	li	a0, -22
	ret
.LBB219_6:
	ld	a3, 328(s1)
	li	a0, -22
	beqz	a3, .LBB219_30
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 336(s1)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB219_30
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	a6, 0(a3)
	beqz	a6, .LBB219_30
# %bb.9:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	bnez	a1, .LBB219_30
# %bb.10:
	li	a0, 1
	amoadd.d	zero, a0, (a6)
	fence	rw, w
	sw	zero, 320(s1)
	addi	a1, a6, 8
.LBB219_11:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB219_13 Depth 2
	amoswap.w.aq	a2, a0, (a1)
	bnez	a2, .LBB219_13
	j	.LBB219_14
.LBB219_12:                             #   in Loop: Header=BB219_13 Depth=2
	#APP
	#NO_APP
.LBB219_13:                             #   Parent Loop BB219_11 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a2, 8(a6)
	bnez	a2, .LBB219_12
	j	.LBB219_11
.LBB219_14:
	lw	a0, 12(a6)
	beqz	a0, .LBB219_22
# %bb.15:
	fence	rw, w
	sw	zero, 8(a6)
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (a6)
	li	a0, 1
	bne	a1, a0, .LBB219_32
# %bb.16:
	amoswap.w.aq	a0, a0, (s1)
	beqz	a0, .LBB219_21
# %bb.17:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB219_19
.LBB219_18:                             #   in Loop: Header=BB219_19 Depth=1
	#APP
	#NO_APP
.LBB219_19:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB219_18
# %bb.20:                               #   in Loop: Header=BB219_19 Depth=1
	amoswap.w.aq	a2, a1, (s1)
	bnez	a2, .LBB219_19
.LBB219_21:
	li	s2, -22
	j	.LBB219_29
.LBB219_22:
	li	a3, 0
	li	a4, 0
	li	a5, 0
	lw	a7, 20(a6)
	addi	a0, a6, 20
	lui	a2, 524288
	li	a1, 1
	addiw	a2, a2, -1
	addi	a7, a7, 1
	sw	a7, 20(a6)
	fence	rw, w
	sw	zero, 8(a6)
	li	a7, 98
	#APP
	ecall
	#NO_APP
	li	a0, -1
	amoadd.d.aqrl	a2, a0, (a6)
	li	a1, 1
	li	a0, 0
	bne	a2, a1, .LBB219_31
# %bb.23:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	amoswap.w.aq	a1, a1, (a0)
	beqz	a1, .LBB219_28
# %bb.24:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB219_26
.LBB219_25:                             #   in Loop: Header=BB219_26 Depth=1
	#APP
	#NO_APP
.LBB219_26:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB219_25
# %bb.27:                               #   in Loop: Header=BB219_26 Depth=1
	amoswap.w.aq	a3, a2, (a0)
	bnez	a3, .LBB219_26
.LBB219_28:
	li	s2, 0
.LBB219_29:
	mv	a0, a6
	call	rt_free_core
	mv	a2, s1
	mv	a0, s2
.LBB219_30:
	fence	rw, w
	sw	zero, 0(a2)
.LBB219_31:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB219_32:
	li	a0, -22
	j	.LBB219_31
.Lfunc_end219:
	.size	lang_rt_cond_broadcast, .Lfunc_end219-lang_rt_cond_broadcast
                                        # -- End function
	.globl	lang_rt_cond_destroy            # -- Begin function lang_rt_cond_destroy
	.p2align	2
	.type	lang_rt_cond_destroy,@function
lang_rt_cond_destroy:                   # @lang_rt_cond_destroy
# %bb.0:
	mv	a2, a0
	srli	a0, a0, 51
	li	a1, -22
	bnez	a0, .LBB220_11
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	a6, %hi(.L_MergedGlobals)
	addi	a6, a6, %lo(.L_MergedGlobals)
	addi	t0, a6, 320
	li	a0, 1
.LBB220_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB220_4 Depth 2
	amoswap.w.aq	a3, a0, (t0)
	bnez	a3, .LBB220_4
	j	.LBB220_5
.LBB220_3:                              #   in Loop: Header=BB220_4 Depth=2
	#APP
	#NO_APP
.LBB220_4:                              #   Parent Loop BB220_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 320(a6)
	bnez	a3, .LBB220_3
	j	.LBB220_2
.LBB220_5:
	ld	a0, 328(a6)
	beqz	a0, .LBB220_9
# %bb.6:
	slli	a3, a2, 52
	ld	a4, 336(a6)
	srli	a5, a2, 31
	lui	a7, 255
	and	a5, a5, a7
	srli	a3, a3, 52
	or	t1, a5, a3
	bgeu	t1, a4, .LBB220_9
# %bb.7:
	slli	t3, t1, 4
	add	a3, a0, t3
	ld	a0, 0(a3)
	beqz	a0, .LBB220_9
# %bb.8:
	ld	a3, 8(a3)
	srli	t2, a2, 12
	xor	a2, a3, t2
	slli	a2, a2, 33
	beqz	a2, .LBB220_12
.LBB220_9:
	fence	rw, w
	sw	zero, 320(a6)
.LBB220_10:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
.LBB220_11:
	mv	a0, a1
	ret
.LBB220_12:
	li	a2, 1
	amoadd.d	zero, a2, (a0)
	fence	rw, w
	sw	zero, 320(a6)
	addi	a3, a0, 8
.LBB220_13:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB220_15 Depth 2
	amoswap.w.aq	a4, a2, (a3)
	bnez	a4, .LBB220_15
	j	.LBB220_16
.LBB220_14:                             #   in Loop: Header=BB220_15 Depth=2
	#APP
	#NO_APP
.LBB220_15:                             #   Parent Loop BB220_13 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 8(a0)
	bnez	a4, .LBB220_14
	j	.LBB220_13
.LBB220_16:
	lw	a2, 12(a0)
	beqz	a2, .LBB220_25
# %bb.17:
	fence	rw, w
	sw	zero, 8(a0)
	li	a2, -1
	amoadd.d.aqrl	a3, a2, (a0)
	li	a2, 1
	bne	a3, a2, .LBB220_10
# %bb.18:
	amoswap.w.aq	a1, a2, (a6)
	beqz	a1, .LBB220_23
# %bb.19:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB220_21
.LBB220_20:                             #   in Loop: Header=BB220_21 Depth=1
	#APP
	#NO_APP
.LBB220_21:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB220_20
# %bb.22:                               #   in Loop: Header=BB220_21 Depth=1
	amoswap.w.aq	a3, a2, (a6)
	bnez	a3, .LBB220_21
.LBB220_23:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
.LBB220_24:
	li	a1, -22
	j	.LBB220_10
.LBB220_25:
	lw	a1, 16(a0)
	beqz	a1, .LBB220_33
# %bb.26:
	fence	rw, w
	sw	zero, 8(a0)
	li	a1, -1
	amoadd.d.aqrl	a3, a1, (a0)
	li	a2, 1
	li	a1, -16
	bne	a3, a2, .LBB220_10
# %bb.27:
	amoswap.w.aq	a1, a2, (a6)
	beqz	a1, .LBB220_32
# %bb.28:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB220_30
.LBB220_29:                             #   in Loop: Header=BB220_30 Depth=1
	#APP
	#NO_APP
.LBB220_30:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB220_29
# %bb.31:                               #   in Loop: Header=BB220_30 Depth=1
	amoswap.w.aq	a3, a2, (a6)
	bnez	a3, .LBB220_30
.LBB220_32:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	li	a1, -16
	j	.LBB220_10
.LBB220_33:
	li	t4, 1
	sw	t4, 12(a0)
	lw	a2, 20(a0)
	addi	a5, a0, 20
	lui	a3, 524288
	li	a1, 1
	li	a7, 98
	addi	a4, a2, 1
	addiw	a2, a3, -1
	sw	a4, 20(a0)
	fence	rw, w
	mv	s1, a0
	sw	zero, 8(a0)
	li	a3, 0
	li	a4, 0
	mv	a0, a5
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB220_34:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB220_36 Depth 2
	amoswap.w.aq	a0, t4, (t0)
	bnez	a0, .LBB220_36
	j	.LBB220_37
.LBB220_35:                             #   in Loop: Header=BB220_36 Depth=2
	#APP
	#NO_APP
.LBB220_36:                             #   Parent Loop BB220_34 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a0, 320(a6)
	bnez	a0, .LBB220_35
	j	.LBB220_34
.LBB220_37:
	ld	a1, 328(a6)
	mv	a0, s1
	beqz	a1, .LBB220_41
# %bb.38:
	ld	a2, 336(a6)
	bgeu	t1, a2, .LBB220_41
# %bb.39:
	add	t3, a1, t3
	ld	a1, 0(t3)
	bne	a1, a0, .LBB220_41
# %bb.40:
	ld	a2, 8(t3)
	lui	a1, 524288
	addiw	a1, a1, -1
	xor	a3, a2, t2
	and	a3, a3, a1
	beqz	a3, .LBB220_43
.LBB220_41:
	fence	rw, w
	sw	zero, 320(a6)
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (a0)
	li	a2, 1
	bne	a1, a2, .LBB220_24
# %bb.42:
	call	rt_cond_free
	j	.LBB220_24
.LBB220_43:
	addi	a2, a2, 1
	sd	t1, 344(a6)
	and	a1, a2, a1
	sd	zero, 0(t3)
	sd	a1, 8(t3)
	fence	rw, w
	sw	zero, 320(a6)
	li	s2, -1
	amoadd.d.aqrl	a1, s2, (a0)
	li	s3, 1
	bne	a1, s3, .LBB220_45
# %bb.44:
	mv	a0, s1
	call	rt_cond_free
	mv	a0, s1
.LBB220_45:
	amoadd.d.aqrl	a1, s2, (a0)
	bne	a1, s3, .LBB220_47
# %bb.46:
	call	rt_cond_free
.LBB220_47:
	li	a1, 0
	j	.LBB220_10
.Lfunc_end220:
	.size	lang_rt_cond_destroy, .Lfunc_end220-lang_rt_cond_destroy
                                        # -- End function
	.globl	lang_rt_once_create             # -- Begin function lang_rt_once_create
	.p2align	2
	.type	lang_rt_once_create,@function
lang_rt_once_create:                    # @lang_rt_once_create
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s2)
	beqz	a1, .LBB221_5
# %bb.1:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB221_3
.LBB221_2:                              #   in Loop: Header=BB221_3 Depth=1
	#APP
	#NO_APP
.LBB221_3:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB221_2
# %bb.4:                                #   in Loop: Header=BB221_3 Depth=1
	amoswap.w.aq	a2, a0, (s2)
	bnez	a2, .LBB221_3
.LBB221_5:
	li	a0, 24
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB221_13
# %bb.6:
	sb	zero, 0(s1)
	sb	zero, 1(s1)
	sb	zero, 2(s1)
	sb	zero, 3(s1)
	sb	zero, 4(s1)
	sb	zero, 5(s1)
	sb	zero, 6(s1)
	sb	zero, 7(s1)
	sb	zero, 8(s1)
	sb	zero, 9(s1)
	sb	zero, 10(s1)
	sb	zero, 11(s1)
	sb	zero, 12(s1)
	sb	zero, 13(s1)
	sb	zero, 14(s1)
	sb	zero, 15(s1)
	sb	zero, 16(s1)
	sb	zero, 17(s1)
	sb	zero, 18(s1)
	sb	zero, 19(s1)
	sb	zero, 20(s1)
	sb	zero, 21(s1)
	sb	zero, 22(s1)
	li	s4, 1
	sb	zero, 23(s1)
	sd	s4, 0(s1)
	addi	a0, s2, 352
	mv	a1, s1
	call	rt_table_insert
	bgez	a0, .LBB221_14
# %bb.7:
	mv	s3, a0
	amoswap.w.aq	a0, s4, (s2)
	beqz	a0, .LBB221_12
# %bb.8:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB221_10
.LBB221_9:                              #   in Loop: Header=BB221_10 Depth=1
	#APP
	#NO_APP
.LBB221_10:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB221_9
# %bb.11:                               #   in Loop: Header=BB221_10 Depth=1
	amoswap.w.aq	a2, a1, (s2)
	bnez	a2, .LBB221_10
.LBB221_12:
	mv	a0, s1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a0, s3
	j	.LBB221_14
.LBB221_13:
	li	a0, -12
.LBB221_14:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end221:
	.size	lang_rt_once_create, .Lfunc_end221-lang_rt_once_create
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_once_call
.LCPI222_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_once_call
	.p2align	2
	.type	lang_rt_once_call,@function
lang_rt_once_call:                      # @lang_rt_once_call
# %bb.0:
	mv	a3, a0
	srli	a0, a0, 51
	bnez	a0, .LBB222_5
# %bb.1:
	addi	sp, sp, -112
	sd	ra, 104(sp)                     # 8-byte Folded Spill
	sd	s0, 96(sp)                      # 8-byte Folded Spill
	sd	s1, 88(sp)                      # 8-byte Folded Spill
	sd	s2, 80(sp)                      # 8-byte Folded Spill
	sd	s3, 72(sp)                      # 8-byte Folded Spill
	sd	s4, 64(sp)                      # 8-byte Folded Spill
	sd	s5, 56(sp)                      # 8-byte Folded Spill
	sd	s6, 48(sp)                      # 8-byte Folded Spill
	sd	s7, 40(sp)                      # 8-byte Folded Spill
	sd	s8, 32(sp)                      # 8-byte Folded Spill
	sd	s9, 24(sp)                      # 8-byte Folded Spill
	sd	s10, 16(sp)                     # 8-byte Folded Spill
	sd	s11, 8(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 112
	lui	s3, %hi(.L_MergedGlobals)
	addi	s3, s3, %lo(.L_MergedGlobals)
	addi	a4, s3, 352
	li	a0, 1
.LBB222_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB222_4 Depth 2
	amoswap.w.aq	a5, a0, (a4)
	bnez	a5, .LBB222_4
	j	.LBB222_6
.LBB222_3:                              #   in Loop: Header=BB222_4 Depth=2
	#APP
	#NO_APP
.LBB222_4:                              #   Parent Loop BB222_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a5, 352(s3)
	bnez	a5, .LBB222_3
	j	.LBB222_2
.LBB222_5:
	li	a0, -22
	ret
.LBB222_6:
	ld	a5, 360(s3)
	li	a0, -22
	beqz	a5, .LBB222_96
# %bb.7:
	slli	a6, a3, 52
	ld	a7, 368(s3)
	srli	t0, a3, 31
	lui	t1, 255
	and	t0, t0, t1
	srli	a6, a6, 52
	or	a6, t0, a6
	bgeu	a6, a7, .LBB222_96
# %bb.8:
	slli	a6, a6, 4
	add	a5, a5, a6
	ld	s1, 0(a5)
	beqz	s1, .LBB222_96
# %bb.9:
	ld	a5, 8(a5)
	srli	a3, a3, 12
	xor	a3, a5, a3
	slli	a3, a3, 33
	bnez	a3, .LBB222_96
# %bb.10:
	li	a0, 1
	amoadd.d	zero, a0, (s1)
	fence	rw, w
	sw	zero, 352(s3)
	beqz	a1, .LBB222_38
# %bb.11:
	#APP
	mv	s4, tp
	#NO_APP
	bnez	s4, .LBB222_14
# %bb.12:
	lui	s4, %hi(rt_main_tcb)
	addi	s4, s4, %lo(rt_main_tcb)
	ld	a0, 8(s4)
	bnez	a0, .LBB222_14
# %bb.13:
	lui	a0, %hi(.LCPI222_0)
	ld	a0, %lo(.LCPI222_0)(a0)
	li	a3, 1
	sd	a3, 0(s4)
	sd	a0, 8(s4)
.LBB222_14:
	addi	a0, s4, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB222_16
# %bb.15:
	mv	s4, a0
.LBB222_16:
	lui	a0, %hi(.LCPI222_0)
	ld	s5, %lo(.LCPI222_0)(a0)
	lui	s6, %hi(rt_main_tcb)
	addi	s6, s6, %lo(rt_main_tcb)
	addi	s2, s1, 8
	li	s7, 1
	addi	s8, s3, 24
	lui	s9, %hi(rt_wedges+28)
	addi	s9, s9, %lo(rt_wedges+28)
	j	.LBB222_19
.LBB222_17:                             #   in Loop: Header=BB222_19 Depth=1
	sw	zero, 0(a4)
.LBB222_18:                             #   in Loop: Header=BB222_19 Depth=1
	fence	rw, w
	sw	zero, 24(s3)
	bnez	a0, .LBB222_88
.LBB222_19:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB222_33 Depth 2
                                        #       Child Loop BB222_32 Depth 3
                                        #     Child Loop BB222_36 Depth 2
                                        #     Child Loop BB222_98 Depth 2
	lw	a0, 0(s2)
	fence	r, rw
	bgtz	a0, .LBB222_22
# %bb.20:                               #   in Loop: Header=BB222_19 Depth=1
	bnez	a0, .LBB222_52
# %bb.21:                               #   in Loop: Header=BB222_19 Depth=1
.LBB222_98:                             #   Parent Loop BB222_19 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lr.w.aq	a0, (s2)
	bnez	a0, .LBB222_19
# %bb.99:                               #   in Loop: Header=BB222_98 Depth=2
	sc.w.rl	a3, s7, (s2)
	bnez	a3, .LBB222_98
# %bb.100:                              #   in Loop: Header=BB222_19 Depth=1
	bnez	a0, .LBB222_19
	j	.LBB222_72
.LBB222_22:                             #   in Loop: Header=BB222_19 Depth=1
	bne	a0, s7, .LBB222_45
# %bb.23:                               #   in Loop: Header=BB222_19 Depth=1
	ld	a0, 16(s1)
	fence	r, rw
	beq	a0, s4, .LBB222_66
# %bb.24:                               #   in Loop: Header=BB222_19 Depth=1
	mv	s10, a1
	mv	s11, a2
	li	a1, 5
	mv	a0, s1
	li	a2, 0
	call	rt_wfg_enter
	bnez	a0, .LBB222_80
# %bb.25:                               #   in Loop: Header=BB222_19 Depth=1
	li	a1, 1
	li	a4, 1
	mv	a0, s2
	li	a2, 0
	li	a3, 0
	call	rt_wait_word_until
	#APP
	mv	a3, tp
	#NO_APP
	beqz	a3, .LBB222_27
# %bb.26:                               #   in Loop: Header=BB222_19 Depth=1
	mv	a2, s11
	mv	a1, s10
	j	.LBB222_29
.LBB222_27:                             #   in Loop: Header=BB222_19 Depth=1
	ld	a4, 8(s6)
	mv	a3, s6
	mv	a2, s11
	mv	a1, s10
	bnez	a4, .LBB222_29
# %bb.28:                               #   in Loop: Header=BB222_19 Depth=1
	sd	s7, 0(s6)
	sd	s5, 8(s6)
	mv	a3, s6
.LBB222_29:                             #   in Loop: Header=BB222_19 Depth=1
	addi	a4, a3, 2047
	ld	a4, 97(a4)
	beqz	a4, .LBB222_33
# %bb.30:                               #   in Loop: Header=BB222_19 Depth=1
	mv	a3, a4
	j	.LBB222_33
.LBB222_31:                             #   in Loop: Header=BB222_32 Depth=3
	#APP
	#NO_APP
.LBB222_32:                             #   Parent Loop BB222_19 Depth=1
                                        #     Parent Loop BB222_33 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a4, 24(s3)
	bnez	a4, .LBB222_31
.LBB222_33:                             #   Parent Loop BB222_19 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB222_32 Depth 3
	amoswap.w.aq	a4, s7, (s8)
	bnez	a4, .LBB222_32
# %bb.34:                               #   in Loop: Header=BB222_19 Depth=1
	li	a5, 512
	mv	a4, s9
	j	.LBB222_36
.LBB222_35:                             #   in Loop: Header=BB222_36 Depth=2
	addi	a5, a5, -1
	addi	a4, a4, 32
	beqz	a5, .LBB222_18
.LBB222_36:                             #   Parent Loop BB222_19 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a6, 0(a4)
	beqz	a6, .LBB222_35
# %bb.37:                               #   in Loop: Header=BB222_36 Depth=2
	ld	a6, -28(a4)
	bne	a6, a3, .LBB222_35
	j	.LBB222_17
.LBB222_38:
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, a0, .LBB222_65
# %bb.39:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	a1, 1
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB222_44
# %bb.40:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB222_42
.LBB222_41:                             #   in Loop: Header=BB222_42 Depth=1
	#APP
	#NO_APP
.LBB222_42:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB222_41
# %bb.43:                               #   in Loop: Header=BB222_42 Depth=1
	amoswap.w.aq	a3, a1, (a0)
	bnez	a3, .LBB222_42
.LBB222_44:
	li	s2, -22
	j	.LBB222_95
.LBB222_45:
	li	a1, 2
	bne	a0, a1, .LBB222_59
# %bb.46:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a0, 1
	bne	a1, a0, .LBB222_79
# %bb.47:
	amoswap.w.aq	a0, a0, (s3)
	beqz	a0, .LBB222_78
# %bb.48:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB222_50
.LBB222_49:                             #   in Loop: Header=BB222_50 Depth=1
	#APP
	#NO_APP
.LBB222_50:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB222_49
# %bb.51:                               #   in Loop: Header=BB222_50 Depth=1
	amoswap.w.aq	a2, a1, (s3)
	bnez	a2, .LBB222_50
	j	.LBB222_78
.LBB222_52:
	lui	a1, 524288
	bne	a0, a1, .LBB222_59
# %bb.53:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a0, 1
	bne	a1, a0, .LBB222_65
# %bb.54:
	amoswap.w.aq	a0, a0, (s3)
	beqz	a0, .LBB222_44
# %bb.55:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB222_57
.LBB222_56:                             #   in Loop: Header=BB222_57 Depth=1
	#APP
	#NO_APP
.LBB222_57:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB222_56
# %bb.58:                               #   in Loop: Header=BB222_57 Depth=1
	amoswap.w.aq	a2, a1, (s3)
	bnez	a2, .LBB222_57
	j	.LBB222_44
.LBB222_59:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a0, 1
	bne	a1, a0, .LBB222_65
# %bb.60:
	amoswap.w.aq	a0, a0, (s3)
	beqz	a0, .LBB222_44
# %bb.61:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB222_63
.LBB222_62:                             #   in Loop: Header=BB222_63 Depth=1
	#APP
	#NO_APP
.LBB222_63:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB222_62
# %bb.64:                               #   in Loop: Header=BB222_63 Depth=1
	amoswap.w.aq	a2, a1, (s3)
	bnez	a2, .LBB222_63
	j	.LBB222_44
.LBB222_65:
	li	a0, -22
	j	.LBB222_97
.LBB222_66:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a0, 1
	bne	a1, a0, .LBB222_87
# %bb.67:
	amoswap.w.aq	a0, a0, (s3)
	beqz	a0, .LBB222_86
# %bb.68:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB222_70
.LBB222_69:                             #   in Loop: Header=BB222_70 Depth=1
	#APP
	#NO_APP
.LBB222_70:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB222_69
# %bb.71:                               #   in Loop: Header=BB222_70 Depth=1
	amoswap.w.aq	a2, a1, (s3)
	bnez	a2, .LBB222_70
	j	.LBB222_86
.LBB222_72:
	fence	rw, w
	sd	s4, 16(s1)
	mv	a0, a2
	jalr	a1
	li	a3, 0
	li	a4, 0
	mv	a0, s2
	li	a5, 0
	fence	rw, w
	sd	zero, 16(s1)
	fence	rw, w
	li	a1, 2
	sw	a1, 8(s1)
	lui	a2, 524288
	addiw	a2, a2, -1
	li	a1, 1
	li	a7, 98
	#APP
	ecall
	#NO_APP
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a0, 1
	bne	a1, a0, .LBB222_79
# %bb.73:
	amoswap.w.aq	a0, a0, (s3)
	beqz	a0, .LBB222_78
# %bb.74:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB222_76
.LBB222_75:                             #   in Loop: Header=BB222_76 Depth=1
	#APP
	#NO_APP
.LBB222_76:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB222_75
# %bb.77:                               #   in Loop: Header=BB222_76 Depth=1
	amoswap.w.aq	a2, a1, (s3)
	bnez	a2, .LBB222_76
.LBB222_78:
	li	s2, 0
	j	.LBB222_95
.LBB222_79:
	li	a0, 0
	j	.LBB222_97
.LBB222_80:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a0, 1
	bne	a1, a0, .LBB222_87
# %bb.81:
	amoswap.w.aq	a0, a0, (s3)
	beqz	a0, .LBB222_86
# %bb.82:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB222_84
.LBB222_83:                             #   in Loop: Header=BB222_84 Depth=1
	#APP
	#NO_APP
.LBB222_84:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB222_83
# %bb.85:                               #   in Loop: Header=BB222_84 Depth=1
	amoswap.w.aq	a2, a1, (s3)
	bnez	a2, .LBB222_84
.LBB222_86:
	li	s2, -35
	j	.LBB222_95
.LBB222_87:
	li	a0, -35
	j	.LBB222_97
.LBB222_88:
	li	a1, -1
	amoadd.d.aqrl	a2, a1, (s1)
	li	a1, 1
	bne	a2, a1, .LBB222_97
# %bb.89:
	amoswap.w.aq	a1, a1, (s3)
	beqz	a1, .LBB222_94
# %bb.90:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB222_92
.LBB222_91:                             #   in Loop: Header=BB222_92 Depth=1
	#APP
	#NO_APP
.LBB222_92:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB222_91
# %bb.93:                               #   in Loop: Header=BB222_92 Depth=1
	amoswap.w.aq	a3, a2, (s3)
	bnez	a3, .LBB222_92
.LBB222_94:
	mv	s2, a0
.LBB222_95:
	mv	a0, s1
	call	rt_free_core
	mv	a4, s3
	mv	a0, s2
.LBB222_96:
	fence	rw, w
	sw	zero, 0(a4)
.LBB222_97:
	ld	ra, 104(sp)                     # 8-byte Folded Reload
	ld	s0, 96(sp)                      # 8-byte Folded Reload
	ld	s1, 88(sp)                      # 8-byte Folded Reload
	ld	s2, 80(sp)                      # 8-byte Folded Reload
	ld	s3, 72(sp)                      # 8-byte Folded Reload
	ld	s4, 64(sp)                      # 8-byte Folded Reload
	ld	s5, 56(sp)                      # 8-byte Folded Reload
	ld	s6, 48(sp)                      # 8-byte Folded Reload
	ld	s7, 40(sp)                      # 8-byte Folded Reload
	ld	s8, 32(sp)                      # 8-byte Folded Reload
	ld	s9, 24(sp)                      # 8-byte Folded Reload
	ld	s10, 16(sp)                     # 8-byte Folded Reload
	ld	s11, 8(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 112
	ret
.Lfunc_end222:
	.size	lang_rt_once_call, .Lfunc_end222-lang_rt_once_call
                                        # -- End function
	.globl	lang_rt_once_destroy            # -- Begin function lang_rt_once_destroy
	.p2align	2
	.type	lang_rt_once_destroy,@function
lang_rt_once_destroy:                   # @lang_rt_once_destroy
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB223_5
# %bb.1:
	addi	sp, sp, -128
	sd	ra, 120(sp)                     # 8-byte Folded Spill
	sd	s0, 112(sp)                     # 8-byte Folded Spill
	sd	s1, 104(sp)                     # 8-byte Folded Spill
	sd	s2, 96(sp)                      # 8-byte Folded Spill
	sd	s3, 88(sp)                      # 8-byte Folded Spill
	sd	s4, 80(sp)                      # 8-byte Folded Spill
	sd	s5, 72(sp)                      # 8-byte Folded Spill
	sd	s6, 64(sp)                      # 8-byte Folded Spill
	sd	s7, 56(sp)                      # 8-byte Folded Spill
	sd	s8, 48(sp)                      # 8-byte Folded Spill
	sd	s9, 40(sp)                      # 8-byte Folded Spill
	sd	s10, 32(sp)                     # 8-byte Folded Spill
	sd	s11, 24(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 128
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	addi	a2, s4, 352
	li	a0, 1
.LBB223_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB223_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB223_4
	j	.LBB223_6
.LBB223_3:                              #   in Loop: Header=BB223_4 Depth=2
	#APP
	#NO_APP
.LBB223_4:                              #   Parent Loop BB223_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 352(s4)
	bnez	a3, .LBB223_3
	j	.LBB223_2
.LBB223_5:
	li	a0, -22
	ret
.LBB223_6:
	ld	a3, 360(s4)
	li	a0, -22
	beqz	a3, .LBB223_10
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 368(s4)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	s5, a6, a4
	bgeu	s5, a5, .LBB223_10
# %bb.8:
	slli	s6, s5, 4
	add	a3, a3, s6
	ld	s1, 0(a3)
	beqz	s1, .LBB223_10
# %bb.9:
	ld	a3, 8(a3)
	srli	a4, a1, 12
	xor	a1, a3, a4
	slli	a1, a1, 33
	beqz	a1, .LBB223_12
.LBB223_10:
	fence	rw, w
	sw	zero, 0(a2)
.LBB223_11:
	ld	ra, 120(sp)                     # 8-byte Folded Reload
	ld	s0, 112(sp)                     # 8-byte Folded Reload
	ld	s1, 104(sp)                     # 8-byte Folded Reload
	ld	s2, 96(sp)                      # 8-byte Folded Reload
	ld	s3, 88(sp)                      # 8-byte Folded Reload
	ld	s4, 80(sp)                      # 8-byte Folded Reload
	ld	s5, 72(sp)                      # 8-byte Folded Reload
	ld	s6, 64(sp)                      # 8-byte Folded Reload
	ld	s7, 56(sp)                      # 8-byte Folded Reload
	ld	s8, 48(sp)                      # 8-byte Folded Reload
	ld	s9, 40(sp)                      # 8-byte Folded Reload
	ld	s10, 32(sp)                     # 8-byte Folded Reload
	ld	s11, 24(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 128
	ret
.LBB223_12:
	sd	a4, 8(sp)                       # 8-byte Folded Spill
	li	s8, 1
	amoadd.d	zero, s8, (s1)
	lui	s2, 524288
	addiw	a6, s2, -1
	fence	rw, w
	sw	zero, 352(s4)
	addi	s3, s1, 8
	addi	s10, s4, 352
	li	t0, -1
	lui	s11, %hi(.L_MergedGlobals)
                                        # implicit-def: $x10
	sd	a6, 16(sp)                      # 8-byte Folded Spill
	j	.LBB223_15
.LBB223_13:                             #   in Loop: Header=BB223_15 Depth=1
	li	a0, -22
.LBB223_14:                             #   in Loop: Header=BB223_15 Depth=1
	xor	a1, s9, s7
	seqz	a1, a1
	bnez	a1, .LBB223_11
.LBB223_15:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB223_61 Depth 2
                                        #     Child Loop BB223_19 Depth 2
                                        #       Child Loop BB223_21 Depth 3
                                        #     Child Loop BB223_29 Depth 2
                                        #     Child Loop BB223_34 Depth 2
                                        #       Child Loop BB223_36 Depth 3
                                        #     Child Loop BB223_39 Depth 2
                                        #       Child Loop BB223_41 Depth 3
	lw	s7, 0(s3)
	fence	r, rw
	beq	s7, s8, .LBB223_44
# %bb.16:                               #   in Loop: Header=BB223_15 Depth=1
	andi	a1, s7, -3
	bnez	a1, .LBB223_51
# %bb.17:                               #   in Loop: Header=BB223_15 Depth=1
.LBB223_61:                             #   Parent Loop BB223_15 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lr.w.aq	s9, (s3)
	bne	s9, s7, .LBB223_14
# %bb.62:                               #   in Loop: Header=BB223_61 Depth=2
	sc.w.rl	a1, s2, (s3)
	bnez	a1, .LBB223_61
# %bb.63:                               #   in Loop: Header=BB223_15 Depth=1
# %bb.18:                               #   in Loop: Header=BB223_15 Depth=1
	li	a1, 1
	li	a7, 98
	mv	a2, a6
	li	a3, 0
	li	a4, 0
	mv	a0, s3
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB223_19:                             #   Parent Loop BB223_15 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB223_21 Depth 3
	amoswap.w.aq	a0, s8, (s10)
	bnez	a0, .LBB223_21
	j	.LBB223_22
.LBB223_20:                             #   in Loop: Header=BB223_21 Depth=3
	#APP
	#NO_APP
.LBB223_21:                             #   Parent Loop BB223_15 Depth=1
                                        #     Parent Loop BB223_19 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a0, 352(s4)
	bnez	a0, .LBB223_20
	j	.LBB223_19
.LBB223_22:                             #   in Loop: Header=BB223_15 Depth=1
	ld	a0, 360(s4)
	beqz	a0, .LBB223_26
# %bb.23:                               #   in Loop: Header=BB223_15 Depth=1
	ld	a1, 368(s4)
	bgeu	s5, a1, .LBB223_26
# %bb.24:                               #   in Loop: Header=BB223_15 Depth=1
	add	a0, a0, s6
	ld	a1, 0(a0)
	bne	a1, s1, .LBB223_26
# %bb.25:                               #   in Loop: Header=BB223_15 Depth=1
	ld	a1, 8(a0)
	ld	a2, 8(sp)                       # 8-byte Folded Reload
	xor	a2, a1, a2
	and	a2, a2, a6
	beqz	a2, .LBB223_33
.LBB223_26:                             #   in Loop: Header=BB223_15 Depth=1
	fence	rw, w
	sw	zero, 352(s4)
	amoadd.d.aqrl	a0, t0, (s1)
	bne	a0, s8, .LBB223_13
# %bb.27:                               #   in Loop: Header=BB223_15 Depth=1
	amoswap.w.aq	a0, s8, (s4)
	bnez	a0, .LBB223_29
	j	.LBB223_31
.LBB223_28:                             #   in Loop: Header=BB223_29 Depth=2
	#APP
	#NO_APP
.LBB223_29:                             #   Parent Loop BB223_15 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a0, %lo(.L_MergedGlobals)(s11)
	bnez	a0, .LBB223_28
# %bb.30:                               #   in Loop: Header=BB223_29 Depth=2
	amoswap.w.aq	a0, s8, (s4)
	bnez	a0, .LBB223_29
.LBB223_31:                             #   in Loop: Header=BB223_15 Depth=1
	li	s2, -22
.LBB223_32:                             #   in Loop: Header=BB223_15 Depth=1
	mv	a0, s1
	call	rt_free_core
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(s11)
	mv	a0, s2
	lui	s2, 524288
	ld	a6, 16(sp)                      # 8-byte Folded Reload
	li	t0, -1
	j	.LBB223_14
.LBB223_33:                             #   in Loop: Header=BB223_15 Depth=1
	addi	a1, a1, 1
	sd	s5, 376(s4)
	and	a1, a1, a6
	sd	zero, 0(a0)
	sd	a1, 8(a0)
	fence	rw, w
	sw	zero, 352(s4)
	amoadd.d.aqrl	a0, t0, (s1)
	bne	a0, s8, .LBB223_38
.LBB223_34:                             #   Parent Loop BB223_15 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB223_36 Depth 3
	amoswap.w.aq	a0, s8, (s4)
	beqz	a0, .LBB223_37
# %bb.35:                               #   in Loop: Header=BB223_34 Depth=2
	lw	a0, %lo(.L_MergedGlobals)(s11)
	beqz	a0, .LBB223_34
.LBB223_36:                             #   Parent Loop BB223_15 Depth=1
                                        #     Parent Loop BB223_34 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a0, %lo(.L_MergedGlobals)(s11)
	bnez	a0, .LBB223_36
	j	.LBB223_34
.LBB223_37:                             #   in Loop: Header=BB223_15 Depth=1
	mv	a0, s1
	call	rt_free_core
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(s11)
	ld	a6, 16(sp)                      # 8-byte Folded Reload
	li	t0, -1
.LBB223_38:                             #   in Loop: Header=BB223_15 Depth=1
	amoadd.d.aqrl	a0, t0, (s1)
	bne	a0, s8, .LBB223_42
.LBB223_39:                             #   Parent Loop BB223_15 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB223_41 Depth 3
	amoswap.w.aq	a0, s8, (s4)
	beqz	a0, .LBB223_43
# %bb.40:                               #   in Loop: Header=BB223_39 Depth=2
	lw	a0, %lo(.L_MergedGlobals)(s11)
	beqz	a0, .LBB223_39
.LBB223_41:                             #   Parent Loop BB223_15 Depth=1
                                        #     Parent Loop BB223_39 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a0, %lo(.L_MergedGlobals)(s11)
	bnez	a0, .LBB223_41
	j	.LBB223_39
.LBB223_42:                             #   in Loop: Header=BB223_15 Depth=1
	li	a0, 0
	j	.LBB223_14
.LBB223_43:                             #   in Loop: Header=BB223_15 Depth=1
	li	s2, 0
	j	.LBB223_32
.LBB223_44:
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s1)
	li	a1, 1
	bne	a0, a1, .LBB223_59
# %bb.45:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	amoswap.w.aq	a1, a1, (a0)
	beqz	a1, .LBB223_50
# %bb.46:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB223_48
.LBB223_47:                             #   in Loop: Header=BB223_48 Depth=1
	#APP
	#NO_APP
.LBB223_48:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB223_47
# %bb.49:                               #   in Loop: Header=BB223_48 Depth=1
	amoswap.w.aq	a3, a2, (a0)
	bnez	a3, .LBB223_48
.LBB223_50:
	li	s2, -16
	j	.LBB223_58
.LBB223_51:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a0, 1
	bne	a1, a0, .LBB223_60
# %bb.52:
	amoswap.w.aq	a0, a0, (s4)
	beqz	a0, .LBB223_57
# %bb.53:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB223_55
.LBB223_54:                             #   in Loop: Header=BB223_55 Depth=1
	#APP
	#NO_APP
.LBB223_55:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB223_54
# %bb.56:                               #   in Loop: Header=BB223_55 Depth=1
	amoswap.w.aq	a2, a1, (s4)
	bnez	a2, .LBB223_55
.LBB223_57:
	li	s2, -22
.LBB223_58:
	mv	a0, s1
	call	rt_free_core
	mv	a2, s4
	mv	a0, s2
	j	.LBB223_10
.LBB223_59:
	li	a0, -16
	j	.LBB223_11
.LBB223_60:
	li	a0, -22
	j	.LBB223_11
.Lfunc_end223:
	.size	lang_rt_once_destroy, .Lfunc_end223-lang_rt_once_destroy
                                        # -- End function
	.globl	lang_rt_chan_create             # -- Begin function lang_rt_chan_create
	.p2align	2
	.type	lang_rt_chan_create,@function
lang_rt_chan_create:                    # @lang_rt_chan_create
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a1, 0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_chan_create_common
.Lfunc_end224:
	.size	lang_rt_chan_create, .Lfunc_end224-lang_rt_chan_create
                                        # -- End function
	.p2align	2                               # -- Begin function rt_chan_create_common
	.type	rt_chan_create_common,@function
rt_chan_create_common:                  # @rt_chan_create_common
# %bb.0:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	sd	s4, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	mv	s2, a0
	srli	a0, a0, 31
	beqz	a0, .LBB225_2
# %bb.1:
	li	a0, -22
	j	.LBB225_35
.LBB225_2:
	mv	s3, a1
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB225_7
# %bb.3:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB225_5
.LBB225_4:                              #   in Loop: Header=BB225_5 Depth=1
	#APP
	#NO_APP
.LBB225_5:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB225_4
# %bb.6:                                #   in Loop: Header=BB225_5 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB225_5
.LBB225_7:
	li	a0, 96
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB225_27
# %bb.8:
	addi	a0, s1, 96
	mv	a1, s1
.LBB225_9:                              # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a0, .LBB225_9
# %bb.10:
	seqz	a0, s2
	li	a1, 1
	add	a0, s2, a0
	sd	a1, 0(s1)
	sd	s2, 16(s1)
	sd	s3, 24(s1)
	sd	a0, 56(s1)
	amoswap.w.aq	a2, a1, (s4)
	slli	a3, a0, 3
	slli	a0, a0, 4
	add	a0, a0, a3
	beqz	a2, .LBB225_15
# %bb.11:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB225_13
.LBB225_12:                             #   in Loop: Header=BB225_13 Depth=1
	#APP
	#NO_APP
.LBB225_13:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB225_12
# %bb.14:                               #   in Loop: Header=BB225_13 Depth=1
	amoswap.w.aq	a3, a1, (s4)
	bnez	a3, .LBB225_13
.LBB225_15:
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	beqz	a0, .LBB225_28
# %bb.16:
	mv	s2, a0
	sd	a0, 64(s1)
	addi	a0, s4, 384
	mv	a1, s1
	call	rt_table_insert
	bgez	a0, .LBB225_35
# %bb.17:
	li	s3, 1
	amoswap.w.aq	a2, s3, (s4)
	mv	a1, s2
	beqz	a2, .LBB225_22
# %bb.18:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB225_20
.LBB225_19:                             #   in Loop: Header=BB225_20 Depth=1
	#APP
	#NO_APP
.LBB225_20:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB225_19
# %bb.21:                               #   in Loop: Header=BB225_20 Depth=1
	amoswap.w.aq	a3, s3, (s4)
	bnez	a3, .LBB225_20
.LBB225_22:
	mv	s2, a0
	mv	a0, a1
	call	rt_free_core
	fence	rw, w
	sw	zero, 0(s4)
	amoswap.w.aq	a0, s3, (s4)
	beqz	a0, .LBB225_34
# %bb.23:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB225_25
.LBB225_24:                             #   in Loop: Header=BB225_25 Depth=1
	#APP
	#NO_APP
.LBB225_25:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB225_24
# %bb.26:                               #   in Loop: Header=BB225_25 Depth=1
	amoswap.w.aq	a2, a1, (s4)
	bnez	a2, .LBB225_25
	j	.LBB225_34
.LBB225_27:
	li	a0, -12
	j	.LBB225_35
.LBB225_28:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB225_33
# %bb.29:
	li	s2, -12
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB225_31
.LBB225_30:                             #   in Loop: Header=BB225_31 Depth=1
	#APP
	#NO_APP
.LBB225_31:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB225_30
# %bb.32:                               #   in Loop: Header=BB225_31 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB225_31
	j	.LBB225_34
.LBB225_33:
	li	s2, -12
.LBB225_34:
	mv	a0, s1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a0, s2
.LBB225_35:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	ld	s4, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
	ret
.Lfunc_end225:
	.size	rt_chan_create_common, .Lfunc_end225-rt_chan_create_common
                                        # -- End function
	.globl	lang_rt_chan_create_typed       # -- Begin function lang_rt_chan_create_typed
	.p2align	2
	.type	lang_rt_chan_create_typed,@function
lang_rt_chan_create_typed:              # @lang_rt_chan_create_typed
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	or	a2, a1, a0
	srli	a2, a2, 31
	seqz	a3, a1
	snez	a2, a2
	or	a2, a3, a2
	beqz	a2, .LBB226_2
# %bb.1:
	li	a0, -22
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB226_2:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_chan_create_common
.Lfunc_end226:
	.size	lang_rt_chan_create_typed, .Lfunc_end226-lang_rt_chan_create_typed
                                        # -- End function
	.globl	lang_rt_chan_elem_size          # -- Begin function lang_rt_chan_elem_size
	.p2align	2
	.type	lang_rt_chan_elem_size,@function
lang_rt_chan_elem_size:                 # @lang_rt_chan_elem_size
# %bb.0:
	mv	a1, a0
	srli	a2, a0, 51
	li	a0, -22
	bnez	a2, .LBB227_11
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	a3, %hi(.L_MergedGlobals)
	addi	a3, a3, %lo(.L_MergedGlobals)
	addi	a2, a3, 384
	li	a4, 1
.LBB227_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB227_4 Depth 2
	amoswap.w.aq	a5, a4, (a2)
	bnez	a5, .LBB227_4
	j	.LBB227_5
.LBB227_3:                              #   in Loop: Header=BB227_4 Depth=2
	#APP
	#NO_APP
.LBB227_4:                              #   Parent Loop BB227_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a5, 384(a3)
	bnez	a5, .LBB227_3
	j	.LBB227_2
.LBB227_5:
	ld	a2, 392(a3)
	beqz	a2, .LBB227_9
# %bb.6:
	slli	a4, a1, 52
	ld	a5, 400(a3)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB227_9
# %bb.7:
	slli	a4, a4, 4
	add	a4, a2, a4
	ld	a2, 0(a4)
	beqz	a2, .LBB227_9
# %bb.8:
	ld	a4, 8(a4)
	srli	a1, a1, 12
	xor	a1, a4, a1
	slli	a1, a1, 33
	beqz	a1, .LBB227_12
.LBB227_9:
	fence	rw, w
	sw	zero, 384(a3)
.LBB227_10:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
.LBB227_11:
	ret
.LBB227_12:
	li	a1, 1
	amoadd.d	zero, a1, (a2)
	fence	rw, w
	sw	zero, 384(a3)
	li	a3, -1
	ld	a0, 24(a2)
	amoadd.d.aqrl	a3, a3, (a2)
	bne	a3, a1, .LBB227_10
# %bb.13:
	mv	s1, a0
	mv	a0, a2
	call	rt_chan_free
	mv	a0, s1
	j	.LBB227_10
.Lfunc_end227:
	.size	lang_rt_chan_elem_size, .Lfunc_end227-lang_rt_chan_elem_size
                                        # -- End function
	.p2align	2                               # -- Begin function rt_chan_free
	.type	rt_chan_free,@function
rt_chan_free:                           # @rt_chan_free
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	ld	a1, 64(a0)
	lui	s1, %hi(.L_MergedGlobals)
	addi	s1, s1, %lo(.L_MergedGlobals)
	beqz	a1, .LBB228_8
# %bb.1:
	li	a2, 1
	amoswap.w.aq	a3, a2, (s1)
	beqz	a3, .LBB228_7
# %bb.2:
	mv	s2, a0
	lui	a0, %hi(.L_MergedGlobals)
	j	.LBB228_4
.LBB228_3:                              #   in Loop: Header=BB228_4 Depth=1
	#APP
	#NO_APP
.LBB228_4:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a0)
	bnez	a3, .LBB228_3
# %bb.5:                                #   in Loop: Header=BB228_4 Depth=1
	amoswap.w.aq	a3, a2, (s1)
	bnez	a3, .LBB228_4
# %bb.6:
	mv	a0, a1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	mv	a0, s2
	bnez	s2, .LBB228_8
	j	.LBB228_14
.LBB228_7:
	mv	s2, a0
	mv	a0, a1
	call	rt_free_core
	mv	a0, s2
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
.LBB228_8:
	li	a1, 1
	amoswap.w.aq	a2, a1, (s1)
	beqz	a2, .LBB228_13
# %bb.9:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB228_11
.LBB228_10:                             #   in Loop: Header=BB228_11 Depth=1
	#APP
	#NO_APP
.LBB228_11:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB228_10
# %bb.12:                               #   in Loop: Header=BB228_11 Depth=1
	amoswap.w.aq	a3, a1, (s1)
	bnez	a3, .LBB228_11
.LBB228_13:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
.LBB228_14:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end228:
	.size	rt_chan_free, .Lfunc_end228-rt_chan_free
                                        # -- End function
	.globl	lang_rt_chan_send               # -- Begin function lang_rt_chan_send
	.p2align	2
	.type	lang_rt_chan_send,@function
lang_rt_chan_send:                      # @lang_rt_chan_send
# %bb.0:
	mv	a3, a0
	srli	a4, a0, 51
	li	a0, -22
	bnez	a4, .LBB229_11
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	a4, %hi(.L_MergedGlobals)
	addi	a4, a4, %lo(.L_MergedGlobals)
	addi	a5, a4, 384
	li	a6, 1
.LBB229_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB229_4 Depth 2
	amoswap.w.aq	a7, a6, (a5)
	bnez	a7, .LBB229_4
	j	.LBB229_5
.LBB229_3:                              #   in Loop: Header=BB229_4 Depth=2
	#APP
	#NO_APP
.LBB229_4:                              #   Parent Loop BB229_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a7, 384(a4)
	bnez	a7, .LBB229_3
	j	.LBB229_2
.LBB229_5:
	ld	a5, 392(a4)
	beqz	a5, .LBB229_9
# %bb.6:
	slli	a6, a3, 52
	ld	a7, 400(a4)
	srli	t0, a3, 31
	lui	t1, 255
	and	t0, t0, t1
	srli	a6, a6, 52
	or	a6, t0, a6
	bgeu	a6, a7, .LBB229_9
# %bb.7:
	slli	a6, a6, 4
	add	a5, a5, a6
	ld	s1, 0(a5)
	beqz	s1, .LBB229_9
# %bb.8:
	ld	a5, 8(a5)
	srli	a3, a3, 12
	xor	a3, a5, a3
	slli	a3, a3, 33
	beqz	a3, .LBB229_12
.LBB229_9:
	fence	rw, w
	sw	zero, 384(a4)
.LBB229_10:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
.LBB229_11:
	ret
.LBB229_12:
	li	s2, 1
	amoadd.d	zero, s2, (s1)
	fence	rw, w
	sw	zero, 384(a4)
	li	a3, -1
	mv	a0, s1
	li	a4, 0
	li	s3, -1
	call	rt_chan_send_core
	amoadd.d.aqrl	a1, s3, (s1)
	bne	a1, s2, .LBB229_10
# %bb.13:
	mv	s2, a0
	mv	a0, s1
	call	rt_chan_free
	mv	a0, s2
	j	.LBB229_10
.Lfunc_end229:
	.size	lang_rt_chan_send, .Lfunc_end229-lang_rt_chan_send
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_chan_send_core
.LCPI230_0:
	.quad	6071769643989598209             # 0x5443425254000001
.LCPI230_1:
	.quad	6071225355635523586             # 0x5441534b52000002
	.text
	.p2align	2
	.type	rt_chan_send_core,@function
rt_chan_send_core:                      # @rt_chan_send_core
# %bb.0:
	addi	sp, sp, -192
	sd	ra, 184(sp)                     # 8-byte Folded Spill
	sd	s0, 176(sp)                     # 8-byte Folded Spill
	sd	s1, 168(sp)                     # 8-byte Folded Spill
	sd	s2, 160(sp)                     # 8-byte Folded Spill
	sd	s3, 152(sp)                     # 8-byte Folded Spill
	sd	s4, 144(sp)                     # 8-byte Folded Spill
	sd	s5, 136(sp)                     # 8-byte Folded Spill
	sd	s6, 128(sp)                     # 8-byte Folded Spill
	sd	s7, 120(sp)                     # 8-byte Folded Spill
	sd	s8, 112(sp)                     # 8-byte Folded Spill
	sd	s9, 104(sp)                     # 8-byte Folded Spill
	sd	s10, 96(sp)                     # 8-byte Folded Spill
	sd	s11, 88(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 192
	mv	s1, a0
	mv	s4, a2
	ld	a0, 24(a0)
	xor	a2, a2, a0
	snez	a0, a0
	snez	a2, a2
	and	a0, a0, a2
	bnez	a0, .LBB230_3
# %bb.1:
	snez	a0, s4
	seqz	a2, a1
	and	a0, a2, a0
	beqz	a0, .LBB230_4
# %bb.2:
	li	s7, -14
	j	.LBB230_9
.LBB230_3:
	li	s7, -22
	j	.LBB230_9
.LBB230_4:
	mv	s8, a4
	mv	s3, a3
	addi	s11, s1, 8
	li	a0, 1
.LBB230_5:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB230_7 Depth 2
	amoswap.w.aq	a2, a0, (s11)
	bnez	a2, .LBB230_7
	j	.LBB230_8
.LBB230_6:                              #   in Loop: Header=BB230_7 Depth=2
	#APP
	#NO_APP
.LBB230_7:                              #   Parent Loop BB230_5 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a2, 8(s1)
	bnez	a2, .LBB230_6
	j	.LBB230_5
.LBB230_8:
	lw	a0, 12(s1)
	fence	rw, w
	sw	zero, 8(s1)
	li	s7, -32
	beqz	a0, .LBB230_10
.LBB230_9:
	mv	a0, s7
	ld	ra, 184(sp)                     # 8-byte Folded Reload
	ld	s0, 176(sp)                     # 8-byte Folded Reload
	ld	s1, 168(sp)                     # 8-byte Folded Reload
	ld	s2, 160(sp)                     # 8-byte Folded Reload
	ld	s3, 152(sp)                     # 8-byte Folded Reload
	ld	s4, 144(sp)                     # 8-byte Folded Reload
	ld	s5, 136(sp)                     # 8-byte Folded Reload
	ld	s6, 128(sp)                     # 8-byte Folded Reload
	ld	s7, 120(sp)                     # 8-byte Folded Reload
	ld	s8, 112(sp)                     # 8-byte Folded Reload
	ld	s9, 104(sp)                     # 8-byte Folded Reload
	ld	s10, 96(sp)                     # 8-byte Folded Reload
	ld	s11, 88(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 192
	ret
.LBB230_10:
	mv	s2, a1
	lui	s5, %hi(.L_MergedGlobals)
	addi	s5, s5, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s5)
	beqz	a1, .LBB230_15
# %bb.11:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB230_13
.LBB230_12:                             #   in Loop: Header=BB230_13 Depth=1
	#APP
	#NO_APP
.LBB230_13:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB230_12
# %bb.14:                               #   in Loop: Header=BB230_13 Depth=1
	amoswap.w.aq	a2, a0, (s5)
	bnez	a2, .LBB230_13
.LBB230_15:
	mv	a0, s4
	call	rt_alloc_core
	lui	a1, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a1)
	sd	a0, 56(sp)                      # 8-byte Folded Spill
	beqz	a0, .LBB230_85
# %bb.16:
	beqz	s4, .LBB230_19
# %bb.17:
	ld	a1, 56(sp)                      # 8-byte Folded Reload
	add	a0, a1, s4
.LBB230_18:                             # =>This Inner Loop Header: Depth=1
	lbu	a2, 0(s2)
	sb	a2, 0(a1)
	addi	a1, a1, 1
	addi	s2, s2, 1
	bne	a1, a0, .LBB230_18
.LBB230_19:
	lui	a0, 244141
	addi	a0, a0, -1536
	sd	a0, 32(sp)                      # 8-byte Folded Spill
	bltz	s3, .LBB230_86
# %bb.20:
	sd	zero, 72(sp)
	sd	zero, 80(sp)
	addi	a1, sp, 72
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB230_22
# %bb.21:
	ld	a0, 72(sp)
	ld	a1, 80(sp)
	ld	a2, 32(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB230_22:
	add	a0, s3, a0
	sltu	a1, a0, s3
	neg	a1, a1
	or	a0, a1, a0
	sd	a0, 64(sp)                      # 8-byte Folded Spill
	li	a0, 1
	sd	a0, 48(sp)                      # 8-byte Folded Spill
	ld	a0, 16(s1)
	beqz	a0, .LBB230_87
.LBB230_23:
	lui	a0, %hi(.LCPI230_0)
	addi	a1, s1, 88
	sd	a1, 8(sp)                       # 8-byte Folded Spill
	lui	a1, %hi(.LCPI230_1)
	ld	a0, %lo(.LCPI230_0)(a0)
	sd	a0, 40(sp)                      # 8-byte Folded Spill
	li	s9, 1
	ld	a0, %lo(.LCPI230_1)(a1)
	sd	a0, 24(sp)                      # 8-byte Folded Spill
	addi	s6, s5, 24
	slli	a0, s9, 32
	addi	a0, a0, 4
	sd	a0, 16(sp)                      # 8-byte Folded Spill
	lui	s2, %hi(.L_MergedGlobals)
                                        # implicit-def: $x23
	j	.LBB230_26
.LBB230_24:                             #   in Loop: Header=BB230_26 Depth=1
	ld	a0, 56(sp)                      # 8-byte Folded Reload
	call	rt_free_core
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(s2)
	mv	s7, s10
.LBB230_25:                             #   in Loop: Header=BB230_26 Depth=1
	bnez	s10, .LBB230_9
.LBB230_26:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB230_46 Depth 2
                                        #     Child Loop BB230_54 Depth 2
                                        #       Child Loop BB230_53 Depth 3
                                        #     Child Loop BB230_57 Depth 2
                                        #     Child Loop BB230_61 Depth 2
                                        #     Child Loop BB230_71 Depth 2
                                        #       Child Loop BB230_70 Depth 3
                                        #     Child Loop BB230_74 Depth 2
                                        #     Child Loop BB230_80 Depth 2
                                        #       Child Loop BB230_79 Depth 3
                                        #     Child Loop BB230_82 Depth 2
                                        #       Child Loop BB230_84 Depth 3
	amoswap.w.aq	a0, s9, (s11)
	bnez	a0, .LBB230_46
# %bb.27:                               #   in Loop: Header=BB230_26 Depth=1
	lw	a0, 12(s1)
	bnez	a0, .LBB230_153
# %bb.28:                               #   in Loop: Header=BB230_26 Depth=1
	ld	a1, 16(s1)
	ld	a0, 32(s1)
	bltu	a0, a1, .LBB230_155
# %bb.29:                               #   in Loop: Header=BB230_26 Depth=1
	bnez	s8, .LBB230_157
# %bb.30:                               #   in Loop: Header=BB230_26 Depth=1
	beqz	s3, .LBB230_154
# %bb.31:                               #   in Loop: Header=BB230_26 Depth=1
	bltz	s3, .LBB230_35
# %bb.32:                               #   in Loop: Header=BB230_26 Depth=1
	sd	zero, 72(sp)
	sd	zero, 80(sp)
	addi	a1, sp, 72
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB230_34
# %bb.33:                               #   in Loop: Header=BB230_26 Depth=1
	ld	a0, 72(sp)
	ld	a1, 80(sp)
	ld	a2, 32(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB230_34:                             #   in Loop: Header=BB230_26 Depth=1
	ld	a1, 64(sp)                      # 8-byte Folded Reload
	bgeu	a0, a1, .LBB230_154
.LBB230_35:                             #   in Loop: Header=BB230_26 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB230_38
# %bb.36:                               #   in Loop: Header=BB230_26 Depth=1
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB230_38
# %bb.37:                               #   in Loop: Header=BB230_26 Depth=1
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	sd	s9, 0(a1)
	ld	a0, 40(sp)                      # 8-byte Folded Reload
	sd	a0, 8(a1)
	mv	a0, a1
.LBB230_38:                             #   in Loop: Header=BB230_26 Depth=1
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB230_40
# %bb.39:                               #   in Loop: Header=BB230_26 Depth=1
	mv	a0, a1
.LBB230_40:                             #   in Loop: Header=BB230_26 Depth=1
	ld	a1, 8(a0)
	ld	a2, 40(sp)                      # 8-byte Folded Reload
	beq	a1, a2, .LBB230_42
# %bb.41:                               #   in Loop: Header=BB230_26 Depth=1
	ld	a2, 24(sp)                      # 8-byte Folded Reload
	bne	a1, a2, .LBB230_43
.LBB230_42:                             #   in Loop: Header=BB230_26 Depth=1
	lw	a0, 16(a0)
	bnez	a0, .LBB230_158
.LBB230_43:                             #   in Loop: Header=BB230_26 Depth=1
	lw	a1, 88(s1)
	lw	a0, 76(s1)
	addi	a0, a0, 1
	sw	a0, 76(s1)
	fence	rw, w
	sw	zero, 8(s1)
	bltz	s3, .LBB230_47
# %bb.44:                               #   in Loop: Header=BB230_26 Depth=1
	li	a4, 1
	addi	a0, s1, 88
	ld	a2, 48(sp)                      # 8-byte Folded Reload
	ld	a3, 64(sp)                      # 8-byte Folded Reload
	call	rt_wait_word_until
	mv	s10, a0
	j	.LBB230_80
.LBB230_45:                             #   in Loop: Header=BB230_46 Depth=2
	#APP
	#NO_APP
.LBB230_46:                             #   Parent Loop BB230_26 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a0, 8(s1)
	bnez	a0, .LBB230_45
	j	.LBB230_26
.LBB230_47:                             #   in Loop: Header=BB230_26 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB230_50
# %bb.48:                               #   in Loop: Header=BB230_26 Depth=1
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a2, 8(a0)
	bnez	a2, .LBB230_50
# %bb.49:                               #   in Loop: Header=BB230_26 Depth=1
	lui	a2, %hi(rt_main_tcb)
	addi	a2, a2, %lo(rt_main_tcb)
	sd	s9, 0(a2)
	ld	a0, 40(sp)                      # 8-byte Folded Reload
	sd	a0, 8(a2)
	mv	a0, a2
.LBB230_50:                             #   in Loop: Header=BB230_26 Depth=1
	addi	a2, a0, 2047
	ld	a2, 97(a2)
	beqz	a2, .LBB230_54
# %bb.51:                               #   in Loop: Header=BB230_26 Depth=1
	mv	a0, a2
	j	.LBB230_54
.LBB230_52:                             #   in Loop: Header=BB230_54 Depth=2
	lw	a2, 24(s5)
	beqz	a2, .LBB230_54
.LBB230_53:                             #   Parent Loop BB230_26 Depth=1
                                        #     Parent Loop BB230_54 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a2, 24(s5)
	bnez	a2, .LBB230_53
.LBB230_54:                             #   Parent Loop BB230_26 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB230_53 Depth 3
	amoswap.w.aq	a2, s9, (s6)
	bnez	a2, .LBB230_52
# %bb.55:                               #   in Loop: Header=BB230_26 Depth=1
	li	a3, 512
	lui	a2, %hi(rt_wedges+28)
	addi	a2, a2, %lo(rt_wedges+28)
	j	.LBB230_57
.LBB230_56:                             #   in Loop: Header=BB230_57 Depth=2
	addi	a3, a3, -1
	addi	a2, a2, 32
	beqz	a3, .LBB230_60
.LBB230_57:                             #   Parent Loop BB230_26 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 0(a2)
	beqz	a4, .LBB230_56
# %bb.58:                               #   in Loop: Header=BB230_57 Depth=2
	ld	a4, -28(a2)
	bne	a4, a0, .LBB230_56
# %bb.59:                               #   in Loop: Header=BB230_26 Depth=1
	sw	zero, 0(a2)
.LBB230_60:                             #   in Loop: Header=BB230_26 Depth=1
	li	a3, 512
	lui	a2, %hi(rt_wedges+28)
	addi	a2, a2, %lo(rt_wedges+28)
.LBB230_61:                             #   Parent Loop BB230_26 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 0(a2)
	beqz	a4, .LBB230_63
# %bb.62:                               #   in Loop: Header=BB230_61 Depth=2
	addi	a3, a3, -1
	addi	a2, a2, 32
	bnez	a3, .LBB230_61
	j	.LBB230_64
.LBB230_63:                             #   in Loop: Header=BB230_26 Depth=1
	sd	a0, -28(a2)
	sd	s1, -20(a2)
	sd	zero, -12(a2)
	ld	a0, 16(sp)                      # 8-byte Folded Reload
	sd	a0, -4(a2)
.LBB230_64:                             #   in Loop: Header=BB230_26 Depth=1
	fence	rw, w
	sw	zero, 24(s5)
	li	a4, 1
	addi	a0, s1, 88
	ld	a2, 48(sp)                      # 8-byte Folded Reload
	ld	a3, 64(sp)                      # 8-byte Folded Reload
	call	rt_wait_word_until
	#APP
	mv	a1, tp
	#NO_APP
	mv	s10, a0
	bnez	a1, .LBB230_67
# %bb.65:                               #   in Loop: Header=BB230_26 Depth=1
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a0, 8(a1)
	bnez	a0, .LBB230_67
# %bb.66:                               #   in Loop: Header=BB230_26 Depth=1
	sd	s9, 0(a1)
	ld	a0, 40(sp)                      # 8-byte Folded Reload
	sd	a0, 8(a1)
.LBB230_67:                             #   in Loop: Header=BB230_26 Depth=1
	addi	a0, a1, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB230_71
# %bb.68:                               #   in Loop: Header=BB230_26 Depth=1
	mv	a1, a0
	j	.LBB230_71
.LBB230_69:                             #   in Loop: Header=BB230_71 Depth=2
	lw	a0, 24(s5)
	beqz	a0, .LBB230_71
.LBB230_70:                             #   Parent Loop BB230_26 Depth=1
                                        #     Parent Loop BB230_71 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a0, 24(s5)
	bnez	a0, .LBB230_70
.LBB230_71:                             #   Parent Loop BB230_26 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB230_70 Depth 3
	amoswap.w.aq	a0, s9, (s6)
	bnez	a0, .LBB230_69
# %bb.72:                               #   in Loop: Header=BB230_26 Depth=1
	li	a2, 512
	lui	a0, %hi(rt_wedges+28)
	addi	a0, a0, %lo(rt_wedges+28)
	j	.LBB230_74
.LBB230_73:                             #   in Loop: Header=BB230_74 Depth=2
	addi	a2, a2, -1
	addi	a0, a0, 32
	beqz	a2, .LBB230_77
.LBB230_74:                             #   Parent Loop BB230_26 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 0(a0)
	beqz	a3, .LBB230_73
# %bb.75:                               #   in Loop: Header=BB230_74 Depth=2
	ld	a3, -28(a0)
	bne	a3, a1, .LBB230_73
# %bb.76:                               #   in Loop: Header=BB230_26 Depth=1
	sw	zero, 0(a0)
.LBB230_77:                             #   in Loop: Header=BB230_26 Depth=1
	fence	rw, w
	sw	zero, 24(s5)
	j	.LBB230_80
.LBB230_78:                             #   in Loop: Header=BB230_79 Depth=3
	#APP
	#NO_APP
.LBB230_79:                             #   Parent Loop BB230_26 Depth=1
                                        #     Parent Loop BB230_80 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a0, 8(s1)
	bnez	a0, .LBB230_78
.LBB230_80:                             #   Parent Loop BB230_26 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB230_79 Depth 3
	amoswap.w.aq	a0, s9, (s11)
	bnez	a0, .LBB230_79
# %bb.81:                               #   in Loop: Header=BB230_26 Depth=1
	lw	a0, 76(s1)
	addi	a0, a0, -1
	sw	a0, 76(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	s10, .LBB230_25
.LBB230_82:                             #   Parent Loop BB230_26 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB230_84 Depth 3
	amoswap.w.aq	a0, s9, (s5)
	beqz	a0, .LBB230_24
# %bb.83:                               #   in Loop: Header=BB230_82 Depth=2
	lw	a0, %lo(.L_MergedGlobals)(s2)
	beqz	a0, .LBB230_82
.LBB230_84:                             #   Parent Loop BB230_26 Depth=1
                                        #     Parent Loop BB230_82 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a0, %lo(.L_MergedGlobals)(s2)
	bnez	a0, .LBB230_84
	j	.LBB230_82
.LBB230_85:
	li	s7, -12
	j	.LBB230_9
.LBB230_86:
	sd	zero, 48(sp)                    # 8-byte Folded Spill
	li	a0, -1
	sd	a0, 64(sp)                      # 8-byte Folded Spill
	ld	a0, 16(s1)
	bnez	a0, .LBB230_23
.LBB230_87:
	snez	a0, s8
	seqz	a1, s3
	or	a0, a1, a0
	beqz	a0, .LBB230_92
# %bb.88:
	li	a0, 1
.LBB230_89:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB230_91 Depth 2
	amoswap.w.aq	a1, a0, (s11)
	bnez	a1, .LBB230_91
	j	.LBB230_152
.LBB230_90:                             #   in Loop: Header=BB230_91 Depth=2
	#APP
	#NO_APP
.LBB230_91:                             #   Parent Loop BB230_89 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a1, 8(s1)
	bnez	a1, .LBB230_90
	j	.LBB230_89
.LBB230_92:
	lui	a0, %hi(.LCPI230_0)
	lui	a1, %hi(.LCPI230_1)
	ld	s2, %lo(.LCPI230_0)(a0)
	li	s6, 1
	ld	a0, %lo(.LCPI230_1)(a1)
	sd	a0, 40(sp)                      # 8-byte Folded Spill
	addi	s10, s5, 24
	slli	a0, s6, 32
	addi	a0, a0, 4
	sd	a0, 24(sp)                      # 8-byte Folded Spill
	lui	s8, %hi(.L_MergedGlobals)
                                        # implicit-def: $x23
	j	.LBB230_95
.LBB230_93:                             #   in Loop: Header=BB230_95 Depth=1
	ld	a0, 56(sp)                      # 8-byte Folded Reload
	call	rt_free_core
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(s8)
	mv	s7, s9
.LBB230_94:                             #   in Loop: Header=BB230_95 Depth=1
	bnez	s9, .LBB230_9
.LBB230_95:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB230_97 Depth 2
                                        #     Child Loop BB230_121 Depth 2
                                        #       Child Loop BB230_120 Depth 3
                                        #     Child Loop BB230_124 Depth 2
                                        #     Child Loop BB230_128 Depth 2
                                        #     Child Loop BB230_138 Depth 2
                                        #       Child Loop BB230_137 Depth 3
                                        #     Child Loop BB230_141 Depth 2
                                        #     Child Loop BB230_147 Depth 2
                                        #       Child Loop BB230_146 Depth 3
                                        #     Child Loop BB230_149 Depth 2
                                        #       Child Loop BB230_151 Depth 3
	amoswap.w.aq	a0, s6, (s11)
	beqz	a0, .LBB230_98
# %bb.96:                               #   in Loop: Header=BB230_95 Depth=1
	lw	a0, 8(s1)
	beqz	a0, .LBB230_95
.LBB230_97:                             #   Parent Loop BB230_95 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	#APP
	#NO_APP
	lw	a0, 8(s1)
	bnez	a0, .LBB230_97
	j	.LBB230_95
.LBB230_98:                             #   in Loop: Header=BB230_95 Depth=1
	lw	a0, 12(s1)
	bnez	a0, .LBB230_153
# %bb.99:                               #   in Loop: Header=BB230_95 Depth=1
	ld	a0, 32(s1)
	beqz	a0, .LBB230_162
# %bb.100:                              #   in Loop: Header=BB230_95 Depth=1
	bltz	s3, .LBB230_104
# %bb.101:                              #   in Loop: Header=BB230_95 Depth=1
	sd	zero, 72(sp)
	sd	zero, 80(sp)
	addi	a1, sp, 72
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB230_103
# %bb.102:                              #   in Loop: Header=BB230_95 Depth=1
	ld	a0, 72(sp)
	ld	a1, 80(sp)
	ld	a2, 32(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB230_103:                            #   in Loop: Header=BB230_95 Depth=1
	ld	a1, 64(sp)                      # 8-byte Folded Reload
	bgeu	a0, a1, .LBB230_154
.LBB230_104:                            #   in Loop: Header=BB230_95 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB230_107
# %bb.105:                              #   in Loop: Header=BB230_95 Depth=1
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB230_107
# %bb.106:                              #   in Loop: Header=BB230_95 Depth=1
	sd	s6, 0(a0)
	sd	s2, 8(a0)
.LBB230_107:                            #   in Loop: Header=BB230_95 Depth=1
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB230_109
# %bb.108:                              #   in Loop: Header=BB230_95 Depth=1
	mv	a0, a1
.LBB230_109:                            #   in Loop: Header=BB230_95 Depth=1
	ld	a1, 8(a0)
	beq	a1, s2, .LBB230_111
# %bb.110:                              #   in Loop: Header=BB230_95 Depth=1
	ld	a2, 40(sp)                      # 8-byte Folded Reload
	bne	a1, a2, .LBB230_112
.LBB230_111:                            #   in Loop: Header=BB230_95 Depth=1
	lw	a0, 16(a0)
	bnez	a0, .LBB230_158
.LBB230_112:                            #   in Loop: Header=BB230_95 Depth=1
	lw	a1, 88(s1)
	lw	a0, 76(s1)
	addi	a0, a0, 1
	sw	a0, 76(s1)
	fence	rw, w
	sw	zero, 8(s1)
	bltz	s3, .LBB230_114
# %bb.113:                              #   in Loop: Header=BB230_95 Depth=1
	li	a4, 1
	addi	a0, s1, 88
	ld	a2, 48(sp)                      # 8-byte Folded Reload
	ld	a3, 64(sp)                      # 8-byte Folded Reload
	call	rt_wait_word_until
	mv	s9, a0
	j	.LBB230_147
.LBB230_114:                            #   in Loop: Header=BB230_95 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB230_117
# %bb.115:                              #   in Loop: Header=BB230_95 Depth=1
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a2, 8(a0)
	bnez	a2, .LBB230_117
# %bb.116:                              #   in Loop: Header=BB230_95 Depth=1
	sd	s6, 0(a0)
	sd	s2, 8(a0)
.LBB230_117:                            #   in Loop: Header=BB230_95 Depth=1
	addi	a2, a0, 2047
	ld	a2, 97(a2)
	beqz	a2, .LBB230_121
# %bb.118:                              #   in Loop: Header=BB230_95 Depth=1
	mv	a0, a2
	j	.LBB230_121
.LBB230_119:                            #   in Loop: Header=BB230_121 Depth=2
	lw	a2, 24(s5)
	beqz	a2, .LBB230_121
.LBB230_120:                            #   Parent Loop BB230_95 Depth=1
                                        #     Parent Loop BB230_121 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a2, 24(s5)
	bnez	a2, .LBB230_120
.LBB230_121:                            #   Parent Loop BB230_95 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB230_120 Depth 3
	amoswap.w.aq	a2, s6, (s10)
	bnez	a2, .LBB230_119
# %bb.122:                              #   in Loop: Header=BB230_95 Depth=1
	li	a3, 512
	lui	a2, %hi(rt_wedges+28)
	addi	a2, a2, %lo(rt_wedges+28)
	j	.LBB230_124
.LBB230_123:                            #   in Loop: Header=BB230_124 Depth=2
	addi	a3, a3, -1
	addi	a2, a2, 32
	beqz	a3, .LBB230_127
.LBB230_124:                            #   Parent Loop BB230_95 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 0(a2)
	beqz	a4, .LBB230_123
# %bb.125:                              #   in Loop: Header=BB230_124 Depth=2
	ld	a4, -28(a2)
	bne	a4, a0, .LBB230_123
# %bb.126:                              #   in Loop: Header=BB230_95 Depth=1
	sw	zero, 0(a2)
.LBB230_127:                            #   in Loop: Header=BB230_95 Depth=1
	li	a3, 512
	lui	a2, %hi(rt_wedges+28)
	addi	a2, a2, %lo(rt_wedges+28)
.LBB230_128:                            #   Parent Loop BB230_95 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 0(a2)
	beqz	a4, .LBB230_130
# %bb.129:                              #   in Loop: Header=BB230_128 Depth=2
	addi	a3, a3, -1
	addi	a2, a2, 32
	bnez	a3, .LBB230_128
	j	.LBB230_131
.LBB230_130:                            #   in Loop: Header=BB230_95 Depth=1
	sd	a0, -28(a2)
	sd	s1, -20(a2)
	sd	zero, -12(a2)
	ld	a0, 24(sp)                      # 8-byte Folded Reload
	sd	a0, -4(a2)
.LBB230_131:                            #   in Loop: Header=BB230_95 Depth=1
	fence	rw, w
	sw	zero, 24(s5)
	li	a4, 1
	addi	a0, s1, 88
	ld	a2, 48(sp)                      # 8-byte Folded Reload
	ld	a3, 64(sp)                      # 8-byte Folded Reload
	call	rt_wait_word_until
	#APP
	mv	a1, tp
	#NO_APP
	mv	s9, a0
	bnez	a1, .LBB230_134
# %bb.132:                              #   in Loop: Header=BB230_95 Depth=1
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a0, 8(a1)
	bnez	a0, .LBB230_134
# %bb.133:                              #   in Loop: Header=BB230_95 Depth=1
	sd	s6, 0(a1)
	sd	s2, 8(a1)
.LBB230_134:                            #   in Loop: Header=BB230_95 Depth=1
	addi	a0, a1, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB230_138
# %bb.135:                              #   in Loop: Header=BB230_95 Depth=1
	mv	a1, a0
	j	.LBB230_138
.LBB230_136:                            #   in Loop: Header=BB230_138 Depth=2
	lw	a0, 24(s5)
	beqz	a0, .LBB230_138
.LBB230_137:                            #   Parent Loop BB230_95 Depth=1
                                        #     Parent Loop BB230_138 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a0, 24(s5)
	bnez	a0, .LBB230_137
.LBB230_138:                            #   Parent Loop BB230_95 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB230_137 Depth 3
	amoswap.w.aq	a0, s6, (s10)
	bnez	a0, .LBB230_136
# %bb.139:                              #   in Loop: Header=BB230_95 Depth=1
	li	a2, 512
	lui	a0, %hi(rt_wedges+28)
	addi	a0, a0, %lo(rt_wedges+28)
	j	.LBB230_141
.LBB230_140:                            #   in Loop: Header=BB230_141 Depth=2
	addi	a2, a2, -1
	addi	a0, a0, 32
	beqz	a2, .LBB230_144
.LBB230_141:                            #   Parent Loop BB230_95 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 0(a0)
	beqz	a3, .LBB230_140
# %bb.142:                              #   in Loop: Header=BB230_141 Depth=2
	ld	a3, -28(a0)
	bne	a3, a1, .LBB230_140
# %bb.143:                              #   in Loop: Header=BB230_95 Depth=1
	sw	zero, 0(a0)
.LBB230_144:                            #   in Loop: Header=BB230_95 Depth=1
	fence	rw, w
	sw	zero, 24(s5)
	j	.LBB230_147
.LBB230_145:                            #   in Loop: Header=BB230_146 Depth=3
	#APP
	#NO_APP
.LBB230_146:                            #   Parent Loop BB230_95 Depth=1
                                        #     Parent Loop BB230_147 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a0, 8(s1)
	bnez	a0, .LBB230_145
.LBB230_147:                            #   Parent Loop BB230_95 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB230_146 Depth 3
	amoswap.w.aq	a0, s6, (s11)
	bnez	a0, .LBB230_146
# %bb.148:                              #   in Loop: Header=BB230_95 Depth=1
	lw	a0, 76(s1)
	addi	a0, a0, -1
	sw	a0, 76(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	s9, .LBB230_94
.LBB230_149:                            #   Parent Loop BB230_95 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB230_151 Depth 3
	amoswap.w.aq	a0, s6, (s5)
	beqz	a0, .LBB230_93
# %bb.150:                              #   in Loop: Header=BB230_149 Depth=2
	lw	a0, %lo(.L_MergedGlobals)(s8)
	beqz	a0, .LBB230_149
.LBB230_151:                            #   Parent Loop BB230_95 Depth=1
                                        #     Parent Loop BB230_149 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a0, %lo(.L_MergedGlobals)(s8)
	bnez	a0, .LBB230_151
	j	.LBB230_149
.LBB230_152:
	lw	a0, 12(s1)
	beqz	a0, .LBB230_159
.LBB230_153:
	fence	rw, w
	sw	zero, 8(s1)
	ld	a0, 56(sp)                      # 8-byte Folded Reload
	call	lang_rt_free
	li	s7, -32
	j	.LBB230_9
.LBB230_154:
	fence	rw, w
	sw	zero, 8(s1)
	ld	a0, 56(sp)                      # 8-byte Folded Reload
	call	lang_rt_free
	li	s7, -110
	j	.LBB230_9
.LBB230_155:
	ld	a1, 48(s1)
	ld	a2, 64(s1)
	slli	a3, a1, 3
	slli	a4, a1, 4
	add	a3, a4, a3
	add	a2, a2, a3
	ld	a3, 56(sp)                      # 8-byte Folded Reload
	sd	a3, 0(a2)
	sd	s4, 8(a2)
	sd	zero, 16(a2)
	ld	a2, 56(s1)
	addi	a1, a1, 1
	sltu	a2, a1, a2
	neg	a2, a2
	and	a1, a2, a1
	addi	a0, a0, 1
	sd	a0, 32(s1)
	sd	a1, 48(s1)
	lw	a0, 88(s1)
	addi	a0, a0, 1
	sw	a0, 88(s1)
	lw	a0, 72(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	a0, .LBB230_182
# %bb.156:
	lui	a2, 524288
	li	a1, 1
	li	a7, 98
	addiw	a2, a2, -1
	li	a3, 0
	li	a4, 0
	ld	a0, 8(sp)                       # 8-byte Folded Reload
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	s7, 0
	j	.LBB230_9
.LBB230_157:
	fence	rw, w
	sw	zero, 8(s1)
	ld	a0, 56(sp)                      # 8-byte Folded Reload
	call	lang_rt_free
	li	s7, -11
	j	.LBB230_9
.LBB230_158:
	fence	rw, w
	sw	zero, 8(s1)
	ld	a0, 56(sp)                      # 8-byte Folded Reload
	call	lang_rt_free
	li	s7, -125
	j	.LBB230_9
.LBB230_159:
	ld	a0, 32(s1)
	beqz	a0, .LBB230_184
.LBB230_160:
	fence	rw, w
	sw	zero, 8(s1)
	ld	a0, 56(sp)                      # 8-byte Folded Reload
	call	lang_rt_free
	bnez	s8, .LBB230_183
# %bb.161:
	li	s7, -110
	j	.LBB230_9
.LBB230_162:
	ld	a0, 64(s1)
	li	s2, 1
	ld	a1, 56(sp)                      # 8-byte Folded Reload
	sd	a1, 0(a0)
	sd	s4, 8(a0)
	sd	a1, 16(a0)
	sd	s2, 32(s1)
	sw	s2, 80(s1)
	lw	a0, 88(s1)
	addi	a0, a0, 1
	sw	a0, 88(s1)
	lw	a0, 72(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	a0, .LBB230_164
# %bb.163:
	lui	a2, 524288
	li	a1, 1
	li	a7, 98
	addiw	a2, a2, -1
	li	a3, 0
	li	a4, 0
	addi	a0, s1, 88
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB230_164:                            # =>This Loop Header: Depth=1
                                        #     Child Loop BB230_166 Depth 2
                                        #     Child Loop BB230_179 Depth 2
                                        #       Child Loop BB230_178 Depth 3
	amoswap.w.aq	a0, s2, (s11)
	bnez	a0, .LBB230_166
	j	.LBB230_168
.LBB230_165:                            #   in Loop: Header=BB230_166 Depth=2
	#APP
	#NO_APP
.LBB230_166:                            #   Parent Loop BB230_164 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a0, 8(s1)
	bnez	a0, .LBB230_165
# %bb.167:                              #   in Loop: Header=BB230_166 Depth=2
	li	a0, 1
	amoswap.w.aq	a0, a0, (s11)
	bnez	a0, .LBB230_166
.LBB230_168:                            #   in Loop: Header=BB230_164 Depth=1
	ld	a0, 32(s1)
	beqz	a0, .LBB230_186
# %bb.169:                              #   in Loop: Header=BB230_164 Depth=1
	ld	a0, 64(s1)
	ld	a0, 16(a0)
	ld	a1, 56(sp)                      # 8-byte Folded Reload
	bne	a0, a1, .LBB230_186
# %bb.170:                              #   in Loop: Header=BB230_164 Depth=1
	lw	a0, 12(s1)
	bnez	a0, .LBB230_187
# %bb.171:                              #   in Loop: Header=BB230_164 Depth=1
	bltz	s3, .LBB230_173
# %bb.172:                              #   in Loop: Header=BB230_164 Depth=1
	call	rt_monotonic_raw
	ld	a1, 64(sp)                      # 8-byte Folded Reload
	bgeu	a0, a1, .LBB230_189
.LBB230_173:                            #   in Loop: Header=BB230_164 Depth=1
	call	rt_is_cancelled
	bnez	a0, .LBB230_188
# %bb.174:                              #   in Loop: Header=BB230_164 Depth=1
	lw	s4, 88(s1)
	lw	a0, 76(s1)
	addi	a0, a0, 1
	sw	a0, 76(s1)
	fence	rw, w
	sw	zero, 8(s1)
	bltz	s3, .LBB230_176
# %bb.175:                              #   in Loop: Header=BB230_164 Depth=1
	li	a4, 1
	addi	a0, s1, 88
	mv	a1, s4
	ld	a2, 48(sp)                      # 8-byte Folded Reload
	ld	a3, 64(sp)                      # 8-byte Folded Reload
	call	rt_wait_word_until
	mv	s4, a0
	j	.LBB230_179
.LBB230_176:                            #   in Loop: Header=BB230_164 Depth=1
	li	a1, 4
	mv	a0, s1
	li	a2, 0
	call	rt_wfg_enter
	li	a4, 1
	addi	a0, s1, 88
	mv	a1, s4
	ld	a2, 48(sp)                      # 8-byte Folded Reload
	ld	a3, 64(sp)                      # 8-byte Folded Reload
	call	rt_wait_word_until
	mv	s4, a0
	call	rt_wfg_leave
	j	.LBB230_179
.LBB230_177:                            #   in Loop: Header=BB230_178 Depth=3
	#APP
	#NO_APP
.LBB230_178:                            #   Parent Loop BB230_164 Depth=1
                                        #     Parent Loop BB230_179 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a0, 8(s1)
	bnez	a0, .LBB230_177
.LBB230_179:                            #   Parent Loop BB230_164 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB230_178 Depth 3
	li	a0, 1
	amoswap.w.aq	a0, a0, (s11)
	bnez	a0, .LBB230_178
# %bb.180:                              #   in Loop: Header=BB230_164 Depth=1
	lw	a0, 76(s1)
	addi	a0, a0, -1
	sw	a0, 76(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	s4, .LBB230_164
# %bb.181:
	mv	a0, s1
	ld	a1, 56(sp)                      # 8-byte Folded Reload
	call	rt_chan_c0_retract
	seqz	a0, a0
	addi	a0, a0, -1
	and	s7, a0, s4
	j	.LBB230_9
.LBB230_182:
	li	s7, 0
	j	.LBB230_9
.LBB230_183:
	li	s7, -11
	j	.LBB230_9
.LBB230_184:
	lw	a0, 72(s1)
	beqz	a0, .LBB230_160
# %bb.185:
	ld	a0, 64(s1)
	li	a1, 1
	ld	a2, 56(sp)                      # 8-byte Folded Reload
	sd	a2, 0(a0)
	sd	s4, 8(a0)
	sd	a2, 16(a0)
	sd	a1, 32(s1)
	sw	zero, 80(s1)
	lw	a2, 88(s1)
	addi	a0, s1, 88
	lui	a3, 524288
	li	a1, 1
	li	a7, 98
	addi	a4, a2, 1
	addiw	a2, a3, -1
	sw	a4, 88(s1)
	fence	rw, w
	sw	zero, 8(s1)
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	s7, 0
	j	.LBB230_9
.LBB230_186:
	li	s7, 0
	fence	rw, w
	sw	zero, 8(s1)
	j	.LBB230_9
.LBB230_187:
	fence	rw, w
	sw	zero, 8(s1)
	mv	a0, s1
	ld	a1, 56(sp)                      # 8-byte Folded Reload
	call	rt_chan_c0_retract
	seqz	a0, a0
	addi	a0, a0, -1
	andi	s7, a0, -32
	j	.LBB230_9
.LBB230_188:
	fence	rw, w
	sw	zero, 8(s1)
	mv	a0, s1
	ld	a1, 56(sp)                      # 8-byte Folded Reload
	call	rt_chan_c0_retract
	seqz	a0, a0
	addi	a0, a0, -1
	andi	s7, a0, -125
	j	.LBB230_9
.LBB230_189:
	fence	rw, w
	sw	zero, 8(s1)
	mv	a0, s1
	ld	a1, 56(sp)                      # 8-byte Folded Reload
	call	rt_chan_c0_retract
	seqz	a0, a0
	addi	a0, a0, -1
	andi	s7, a0, -110
	j	.LBB230_9
.Lfunc_end230:
	.size	rt_chan_send_core, .Lfunc_end230-rt_chan_send_core
                                        # -- End function
	.globl	lang_rt_chan_recv               # -- Begin function lang_rt_chan_recv
	.p2align	2
	.type	lang_rt_chan_recv,@function
lang_rt_chan_recv:                      # @lang_rt_chan_recv
# %bb.0:
	mv	a3, a0
	srli	a4, a0, 51
	li	a0, -22
	bnez	a4, .LBB231_11
# %bb.1:
	addi	sp, sp, -48
	sd	ra, 40(sp)                      # 8-byte Folded Spill
	sd	s0, 32(sp)                      # 8-byte Folded Spill
	sd	s1, 24(sp)                      # 8-byte Folded Spill
	sd	s2, 16(sp)                      # 8-byte Folded Spill
	sd	s3, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 48
	lui	a4, %hi(.L_MergedGlobals)
	addi	a4, a4, %lo(.L_MergedGlobals)
	addi	a5, a4, 384
	li	a6, 1
.LBB231_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB231_4 Depth 2
	amoswap.w.aq	a7, a6, (a5)
	bnez	a7, .LBB231_4
	j	.LBB231_5
.LBB231_3:                              #   in Loop: Header=BB231_4 Depth=2
	#APP
	#NO_APP
.LBB231_4:                              #   Parent Loop BB231_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a7, 384(a4)
	bnez	a7, .LBB231_3
	j	.LBB231_2
.LBB231_5:
	ld	a5, 392(a4)
	beqz	a5, .LBB231_9
# %bb.6:
	slli	a6, a3, 52
	ld	a7, 400(a4)
	srli	t0, a3, 31
	lui	t1, 255
	and	t0, t0, t1
	srli	a6, a6, 52
	or	a6, t0, a6
	bgeu	a6, a7, .LBB231_9
# %bb.7:
	slli	a6, a6, 4
	add	a5, a5, a6
	ld	s1, 0(a5)
	beqz	s1, .LBB231_9
# %bb.8:
	ld	a5, 8(a5)
	srli	a3, a3, 12
	xor	a3, a5, a3
	slli	a3, a3, 33
	beqz	a3, .LBB231_12
.LBB231_9:
	fence	rw, w
	sw	zero, 384(a4)
.LBB231_10:
	ld	ra, 40(sp)                      # 8-byte Folded Reload
	ld	s0, 32(sp)                      # 8-byte Folded Reload
	ld	s1, 24(sp)                      # 8-byte Folded Reload
	ld	s2, 16(sp)                      # 8-byte Folded Reload
	ld	s3, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 48
.LBB231_11:
	ret
.LBB231_12:
	li	s2, 1
	amoadd.d	zero, s2, (s1)
	fence	rw, w
	sw	zero, 384(a4)
	li	a3, -1
	mv	a0, s1
	li	a4, 0
	li	s3, -1
	call	rt_chan_recv_core
	amoadd.d.aqrl	a1, s3, (s1)
	bne	a1, s2, .LBB231_10
# %bb.13:
	mv	s2, a0
	mv	a0, s1
	call	rt_chan_free
	mv	a0, s2
	j	.LBB231_10
.Lfunc_end231:
	.size	lang_rt_chan_recv, .Lfunc_end231-lang_rt_chan_recv
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_chan_recv_core
.LCPI232_0:
	.quad	6071769643989598209             # 0x5443425254000001
.LCPI232_1:
	.quad	6071225355635523586             # 0x5441534b52000002
	.text
	.p2align	2
	.type	rt_chan_recv_core,@function
rt_chan_recv_core:                      # @rt_chan_recv_core
# %bb.0:
	addi	sp, sp, -160
	sd	ra, 152(sp)                     # 8-byte Folded Spill
	sd	s0, 144(sp)                     # 8-byte Folded Spill
	sd	s1, 136(sp)                     # 8-byte Folded Spill
	sd	s2, 128(sp)                     # 8-byte Folded Spill
	sd	s3, 120(sp)                     # 8-byte Folded Spill
	sd	s4, 112(sp)                     # 8-byte Folded Spill
	sd	s5, 104(sp)                     # 8-byte Folded Spill
	sd	s6, 96(sp)                      # 8-byte Folded Spill
	sd	s7, 88(sp)                      # 8-byte Folded Spill
	sd	s8, 80(sp)                      # 8-byte Folded Spill
	sd	s9, 72(sp)                      # 8-byte Folded Spill
	sd	s10, 64(sp)                     # 8-byte Folded Spill
	sd	s11, 56(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 160
	mv	s1, a0
	mv	s2, a1
	ld	a0, 24(a0)
	xor	a1, a2, a0
	snez	a0, a0
	snez	a1, a1
	and	a1, a0, a1
	li	a0, -22
	bnez	a1, .LBB232_84
# %bb.1:
	mv	s4, a2
	snez	a0, a2
	seqz	a1, s2
	and	a0, a1, a0
	beqz	a0, .LBB232_3
# %bb.2:
	li	a0, -14
	j	.LBB232_84
.LBB232_3:
	mv	s5, a4
	mv	s6, a3
	lui	a0, 244141
	addi	a0, a0, -1536
	sd	a0, 16(sp)                      # 8-byte Folded Spill
	bltz	a3, .LBB232_7
# %bb.4:
	sd	zero, 40(sp)
	sd	zero, 48(sp)
	addi	a1, sp, 40
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB232_6
# %bb.5:
	ld	a0, 40(sp)
	ld	a1, 48(sp)
	ld	a2, 16(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB232_6:
	add	a0, s6, a0
	sltu	a1, a0, s6
	neg	a1, a1
	or	s8, a1, a0
	li	a0, 1
	sd	a0, 32(sp)                      # 8-byte Folded Spill
	j	.LBB232_8
.LBB232_7:
	sd	zero, 32(sp)                    # 8-byte Folded Spill
	li	s8, -1
.LBB232_8:
	lui	a0, %hi(.LCPI232_0)
	addi	a1, s1, 88
	sd	a1, 0(sp)                       # 8-byte Folded Spill
	addi	s10, s1, 8
	ld	s11, %lo(.LCPI232_0)(a0)
	lui	a0, %hi(.LCPI232_1)
	li	s9, 1
	ld	a0, %lo(.LCPI232_1)(a0)
	sd	a0, 24(sp)                      # 8-byte Folded Spill
	lui	s7, %hi(.L_MergedGlobals)
	addi	s7, s7, %lo(.L_MergedGlobals)
	addi	s3, s7, 24
	slli	a0, s9, 32
	addi	a0, a0, 4
	sd	a0, 8(sp)                       # 8-byte Folded Spill
.LBB232_9:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB232_11 Depth 2
                                        #     Child Loop BB232_37 Depth 2
                                        #       Child Loop BB232_36 Depth 3
                                        #     Child Loop BB232_40 Depth 2
                                        #     Child Loop BB232_44 Depth 2
                                        #     Child Loop BB232_54 Depth 2
                                        #       Child Loop BB232_53 Depth 3
                                        #     Child Loop BB232_57 Depth 2
                                        #     Child Loop BB232_63 Depth 2
                                        #       Child Loop BB232_62 Depth 3
	amoswap.w.aq	a0, s9, (s10)
	beqz	a0, .LBB232_12
# %bb.10:                               #   in Loop: Header=BB232_9 Depth=1
	lw	a0, 8(s1)
	beqz	a0, .LBB232_9
.LBB232_11:                             #   Parent Loop BB232_9 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	#APP
	#NO_APP
	lw	a0, 8(s1)
	bnez	a0, .LBB232_11
	j	.LBB232_9
.LBB232_12:                             #   in Loop: Header=BB232_9 Depth=1
	ld	a2, 32(s1)
	bnez	a2, .LBB232_66
# %bb.13:                               #   in Loop: Header=BB232_9 Depth=1
	lw	a0, 12(s1)
	bnez	a0, .LBB232_83
# %bb.14:                               #   in Loop: Header=BB232_9 Depth=1
	bnez	s5, .LBB232_79
# %bb.15:                               #   in Loop: Header=BB232_9 Depth=1
	beqz	s6, .LBB232_65
# %bb.16:                               #   in Loop: Header=BB232_9 Depth=1
	bltz	s6, .LBB232_20
# %bb.17:                               #   in Loop: Header=BB232_9 Depth=1
	sd	zero, 40(sp)
	sd	zero, 48(sp)
	addi	a1, sp, 40
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB232_19
# %bb.18:                               #   in Loop: Header=BB232_9 Depth=1
	ld	a0, 40(sp)
	ld	a1, 48(sp)
	ld	a2, 16(sp)                      # 8-byte Folded Reload
	mul	a0, a0, a2
	add	a0, a0, a1
.LBB232_19:                             #   in Loop: Header=BB232_9 Depth=1
	bgeu	a0, s8, .LBB232_65
.LBB232_20:                             #   in Loop: Header=BB232_9 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB232_23
# %bb.21:                               #   in Loop: Header=BB232_9 Depth=1
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB232_23
# %bb.22:                               #   in Loop: Header=BB232_9 Depth=1
	sd	s9, 0(a0)
	sd	s11, 8(a0)
.LBB232_23:                             #   in Loop: Header=BB232_9 Depth=1
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB232_25
# %bb.24:                               #   in Loop: Header=BB232_9 Depth=1
	mv	a0, a1
.LBB232_25:                             #   in Loop: Header=BB232_9 Depth=1
	ld	a1, 8(a0)
	beq	a1, s11, .LBB232_27
# %bb.26:                               #   in Loop: Header=BB232_9 Depth=1
	ld	a2, 24(sp)                      # 8-byte Folded Reload
	bne	a1, a2, .LBB232_28
.LBB232_27:                             #   in Loop: Header=BB232_9 Depth=1
	lw	a0, 16(a0)
	bnez	a0, .LBB232_80
.LBB232_28:                             #   in Loop: Header=BB232_9 Depth=1
	lw	a1, 88(s1)
	lw	a0, 72(s1)
	addi	a0, a0, 1
	sw	a0, 72(s1)
	fence	rw, w
	sw	zero, 8(s1)
	bltz	s6, .LBB232_30
# %bb.29:                               #   in Loop: Header=BB232_9 Depth=1
	li	a4, 1
	addi	a0, s1, 88
	ld	a2, 32(sp)                      # 8-byte Folded Reload
	mv	a3, s8
	call	rt_wait_word_until
	j	.LBB232_63
.LBB232_30:                             #   in Loop: Header=BB232_9 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB232_33
# %bb.31:                               #   in Loop: Header=BB232_9 Depth=1
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a2, 8(a0)
	bnez	a2, .LBB232_33
# %bb.32:                               #   in Loop: Header=BB232_9 Depth=1
	sd	s9, 0(a0)
	sd	s11, 8(a0)
.LBB232_33:                             #   in Loop: Header=BB232_9 Depth=1
	addi	a2, a0, 2047
	ld	a2, 97(a2)
	beqz	a2, .LBB232_37
# %bb.34:                               #   in Loop: Header=BB232_9 Depth=1
	mv	a0, a2
	j	.LBB232_37
.LBB232_35:                             #   in Loop: Header=BB232_37 Depth=2
	lw	a2, 24(s7)
	beqz	a2, .LBB232_37
.LBB232_36:                             #   Parent Loop BB232_9 Depth=1
                                        #     Parent Loop BB232_37 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a2, 24(s7)
	bnez	a2, .LBB232_36
.LBB232_37:                             #   Parent Loop BB232_9 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB232_36 Depth 3
	amoswap.w.aq	a2, s9, (s3)
	bnez	a2, .LBB232_35
# %bb.38:                               #   in Loop: Header=BB232_9 Depth=1
	li	a3, 512
	lui	a2, %hi(rt_wedges+28)
	addi	a2, a2, %lo(rt_wedges+28)
	j	.LBB232_40
.LBB232_39:                             #   in Loop: Header=BB232_40 Depth=2
	addi	a3, a3, -1
	addi	a2, a2, 32
	beqz	a3, .LBB232_43
.LBB232_40:                             #   Parent Loop BB232_9 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 0(a2)
	beqz	a4, .LBB232_39
# %bb.41:                               #   in Loop: Header=BB232_40 Depth=2
	ld	a4, -28(a2)
	bne	a4, a0, .LBB232_39
# %bb.42:                               #   in Loop: Header=BB232_9 Depth=1
	sw	zero, 0(a2)
.LBB232_43:                             #   in Loop: Header=BB232_9 Depth=1
	li	a3, 512
	lui	a2, %hi(rt_wedges+28)
	addi	a2, a2, %lo(rt_wedges+28)
.LBB232_44:                             #   Parent Loop BB232_9 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 0(a2)
	beqz	a4, .LBB232_46
# %bb.45:                               #   in Loop: Header=BB232_44 Depth=2
	addi	a3, a3, -1
	addi	a2, a2, 32
	bnez	a3, .LBB232_44
	j	.LBB232_47
.LBB232_46:                             #   in Loop: Header=BB232_9 Depth=1
	sd	a0, -28(a2)
	sd	s1, -20(a2)
	sd	zero, -12(a2)
	ld	a0, 8(sp)                       # 8-byte Folded Reload
	sd	a0, -4(a2)
.LBB232_47:                             #   in Loop: Header=BB232_9 Depth=1
	fence	rw, w
	sw	zero, 24(s7)
	li	a4, 1
	addi	a0, s1, 88
	ld	a2, 32(sp)                      # 8-byte Folded Reload
	mv	a3, s8
	call	rt_wait_word_until
	#APP
	mv	a1, tp
	#NO_APP
	bnez	a1, .LBB232_50
# %bb.48:                               #   in Loop: Header=BB232_9 Depth=1
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a2, 8(a1)
	bnez	a2, .LBB232_50
# %bb.49:                               #   in Loop: Header=BB232_9 Depth=1
	sd	s9, 0(a1)
	sd	s11, 8(a1)
.LBB232_50:                             #   in Loop: Header=BB232_9 Depth=1
	addi	a2, a1, 2047
	ld	a2, 97(a2)
	beqz	a2, .LBB232_54
# %bb.51:                               #   in Loop: Header=BB232_9 Depth=1
	mv	a1, a2
	j	.LBB232_54
.LBB232_52:                             #   in Loop: Header=BB232_54 Depth=2
	lw	a2, 24(s7)
	beqz	a2, .LBB232_54
.LBB232_53:                             #   Parent Loop BB232_9 Depth=1
                                        #     Parent Loop BB232_54 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a2, 24(s7)
	bnez	a2, .LBB232_53
.LBB232_54:                             #   Parent Loop BB232_9 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB232_53 Depth 3
	amoswap.w.aq	a2, s9, (s3)
	bnez	a2, .LBB232_52
# %bb.55:                               #   in Loop: Header=BB232_9 Depth=1
	li	a3, 512
	lui	a2, %hi(rt_wedges+28)
	addi	a2, a2, %lo(rt_wedges+28)
	j	.LBB232_57
.LBB232_56:                             #   in Loop: Header=BB232_57 Depth=2
	addi	a3, a3, -1
	addi	a2, a2, 32
	beqz	a3, .LBB232_60
.LBB232_57:                             #   Parent Loop BB232_9 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 0(a2)
	beqz	a4, .LBB232_56
# %bb.58:                               #   in Loop: Header=BB232_57 Depth=2
	ld	a4, -28(a2)
	bne	a4, a1, .LBB232_56
# %bb.59:                               #   in Loop: Header=BB232_9 Depth=1
	sw	zero, 0(a2)
.LBB232_60:                             #   in Loop: Header=BB232_9 Depth=1
	fence	rw, w
	sw	zero, 24(s7)
	j	.LBB232_63
.LBB232_61:                             #   in Loop: Header=BB232_63 Depth=2
	lw	a1, 8(s1)
	beqz	a1, .LBB232_63
.LBB232_62:                             #   Parent Loop BB232_9 Depth=1
                                        #     Parent Loop BB232_63 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	#APP
	#NO_APP
	lw	a1, 8(s1)
	bnez	a1, .LBB232_62
.LBB232_63:                             #   Parent Loop BB232_9 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB232_62 Depth 3
	amoswap.w.aq	a1, s9, (s10)
	bnez	a1, .LBB232_61
# %bb.64:                               #   in Loop: Header=BB232_9 Depth=1
	lw	a1, 72(s1)
	addi	a1, a1, -1
	sw	a1, 72(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	a0, .LBB232_9
	j	.LBB232_84
.LBB232_65:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -110
	j	.LBB232_84
.LBB232_66:
	ld	a1, 16(s1)
	beqz	a1, .LBB232_81
.LBB232_67:
	ld	a4, 40(s1)
	ld	a0, 24(s1)
	ld	a3, 64(s1)
	slli	a5, a4, 3
	slli	a6, a4, 4
	add	a5, a6, a5
	add	a3, a3, a5
	bnez	a0, .LBB232_69
# %bb.68:
	ld	a0, 8(a3)
	bne	a0, s4, .LBB232_86
.LBB232_69:
	ld	a0, 0(a3)
	beqz	s4, .LBB232_73
# %bb.70:
	add	s4, s2, s4
	mv	a1, a0
.LBB232_71:                             # =>This Inner Loop Header: Depth=1
	lbu	a2, 0(a1)
	sb	a2, 0(s2)
	addi	s2, s2, 1
	addi	a1, a1, 1
	bne	s2, s4, .LBB232_71
# %bb.72:
	ld	a1, 16(s1)
	ld	a2, 32(s1)
	ld	a4, 40(s1)
.LBB232_73:
	sd	zero, 0(a3)
	sd	zero, 8(a3)
	sd	zero, 16(a3)
	ld	a3, 56(s1)
	addi	a4, a4, 1
	sltu	a3, a4, a3
	neg	a3, a3
	and	a3, a3, a4
	addi	a2, a2, -1
	sd	a2, 32(s1)
	sd	a3, 40(s1)
	bnez	a1, .LBB232_75
# %bb.74:
	sw	zero, 80(s1)
.LBB232_75:
	lw	a1, 88(s1)
	addi	a1, a1, 1
	sw	a1, 88(s1)
	lw	s2, 76(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	a0, .LBB232_77
# %bb.76:
	call	lang_rt_free
.LBB232_77:
	beqz	s2, .LBB232_85
# %bb.78:
	lui	a2, 524288
	li	a1, 1
	li	a7, 98
	addiw	a2, a2, -1
	li	a3, 0
	li	a4, 0
	ld	a0, 0(sp)                       # 8-byte Folded Reload
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, 0
	j	.LBB232_84
.LBB232_79:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -11
	j	.LBB232_84
.LBB232_80:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -125
	j	.LBB232_84
.LBB232_81:
	lw	a0, 12(s1)
	beqz	a0, .LBB232_67
# %bb.82:
	lw	a0, 80(s1)
	beqz	a0, .LBB232_67
.LBB232_83:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -61
.LBB232_84:
	ld	ra, 152(sp)                     # 8-byte Folded Reload
	ld	s0, 144(sp)                     # 8-byte Folded Reload
	ld	s1, 136(sp)                     # 8-byte Folded Reload
	ld	s2, 128(sp)                     # 8-byte Folded Reload
	ld	s3, 120(sp)                     # 8-byte Folded Reload
	ld	s4, 112(sp)                     # 8-byte Folded Reload
	ld	s5, 104(sp)                     # 8-byte Folded Reload
	ld	s6, 96(sp)                      # 8-byte Folded Reload
	ld	s7, 88(sp)                      # 8-byte Folded Reload
	ld	s8, 80(sp)                      # 8-byte Folded Reload
	ld	s9, 72(sp)                      # 8-byte Folded Reload
	ld	s10, 64(sp)                     # 8-byte Folded Reload
	ld	s11, 56(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 160
	ret
.LBB232_85:
	li	a0, 0
	j	.LBB232_84
.LBB232_86:
	fence	rw, w
	sw	zero, 8(s1)
	li	a0, -22
	j	.LBB232_84
.Lfunc_end232:
	.size	rt_chan_recv_core, .Lfunc_end232-rt_chan_recv_core
                                        # -- End function
	.globl	lang_rt_chan_send_timeout       # -- Begin function lang_rt_chan_send_timeout
	.p2align	2
	.type	lang_rt_chan_send_timeout,@function
lang_rt_chan_send_timeout:              # @lang_rt_chan_send_timeout
# %bb.0:
	mv	a4, a0
	srli	a5, a0, 51
	li	a0, -22
	bnez	a5, .LBB233_11
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	a5, %hi(.L_MergedGlobals)
	addi	a5, a5, %lo(.L_MergedGlobals)
	addi	a6, a5, 384
	li	a7, 1
.LBB233_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB233_4 Depth 2
	amoswap.w.aq	t0, a7, (a6)
	bnez	t0, .LBB233_4
	j	.LBB233_5
.LBB233_3:                              #   in Loop: Header=BB233_4 Depth=2
	#APP
	#NO_APP
.LBB233_4:                              #   Parent Loop BB233_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	t0, 384(a5)
	bnez	t0, .LBB233_3
	j	.LBB233_2
.LBB233_5:
	ld	a6, 392(a5)
	beqz	a6, .LBB233_9
# %bb.6:
	slli	a7, a4, 52
	ld	t0, 400(a5)
	srli	t1, a4, 31
	lui	t2, 255
	and	t1, t1, t2
	srli	a7, a7, 52
	or	a7, t1, a7
	bgeu	a7, t0, .LBB233_9
# %bb.7:
	slli	a7, a7, 4
	add	a6, a6, a7
	ld	s1, 0(a6)
	beqz	s1, .LBB233_9
# %bb.8:
	ld	a6, 8(a6)
	srli	a4, a4, 12
	xor	a4, a6, a4
	slli	a4, a4, 33
	beqz	a4, .LBB233_12
.LBB233_9:
	fence	rw, w
	sw	zero, 384(a5)
.LBB233_10:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
.LBB233_11:
	ret
.LBB233_12:
	li	s2, 1
	amoadd.d	zero, s2, (s1)
	fence	rw, w
	sw	zero, 384(a5)
	mv	a0, s1
	call	rt_chan_send_core
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, s2, .LBB233_10
# %bb.13:
	mv	s2, a0
	mv	a0, s1
	call	rt_chan_free
	mv	a0, s2
	j	.LBB233_10
.Lfunc_end233:
	.size	lang_rt_chan_send_timeout, .Lfunc_end233-lang_rt_chan_send_timeout
                                        # -- End function
	.globl	lang_rt_chan_recv_timeout       # -- Begin function lang_rt_chan_recv_timeout
	.p2align	2
	.type	lang_rt_chan_recv_timeout,@function
lang_rt_chan_recv_timeout:              # @lang_rt_chan_recv_timeout
# %bb.0:
	mv	a4, a0
	srli	a5, a0, 51
	li	a0, -22
	bnez	a5, .LBB234_11
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	a5, %hi(.L_MergedGlobals)
	addi	a5, a5, %lo(.L_MergedGlobals)
	addi	a6, a5, 384
	li	a7, 1
.LBB234_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB234_4 Depth 2
	amoswap.w.aq	t0, a7, (a6)
	bnez	t0, .LBB234_4
	j	.LBB234_5
.LBB234_3:                              #   in Loop: Header=BB234_4 Depth=2
	#APP
	#NO_APP
.LBB234_4:                              #   Parent Loop BB234_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	t0, 384(a5)
	bnez	t0, .LBB234_3
	j	.LBB234_2
.LBB234_5:
	ld	a6, 392(a5)
	beqz	a6, .LBB234_9
# %bb.6:
	slli	a7, a4, 52
	ld	t0, 400(a5)
	srli	t1, a4, 31
	lui	t2, 255
	and	t1, t1, t2
	srli	a7, a7, 52
	or	a7, t1, a7
	bgeu	a7, t0, .LBB234_9
# %bb.7:
	slli	a7, a7, 4
	add	a6, a6, a7
	ld	s1, 0(a6)
	beqz	s1, .LBB234_9
# %bb.8:
	ld	a6, 8(a6)
	srli	a4, a4, 12
	xor	a4, a6, a4
	slli	a4, a4, 33
	beqz	a4, .LBB234_12
.LBB234_9:
	fence	rw, w
	sw	zero, 384(a5)
.LBB234_10:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
.LBB234_11:
	ret
.LBB234_12:
	li	s2, 1
	amoadd.d	zero, s2, (s1)
	fence	rw, w
	sw	zero, 384(a5)
	mv	a0, s1
	call	rt_chan_recv_core
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, s2, .LBB234_10
# %bb.13:
	mv	s2, a0
	mv	a0, s1
	call	rt_chan_free
	mv	a0, s2
	j	.LBB234_10
.Lfunc_end234:
	.size	lang_rt_chan_recv_timeout, .Lfunc_end234-lang_rt_chan_recv_timeout
                                        # -- End function
	.globl	lang_rt_chan_try_send           # -- Begin function lang_rt_chan_try_send
	.p2align	2
	.type	lang_rt_chan_try_send,@function
lang_rt_chan_try_send:                  # @lang_rt_chan_try_send
# %bb.0:
	mv	a3, a0
	srli	a4, a0, 51
	li	a0, -22
	bnez	a4, .LBB235_11
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	a4, %hi(.L_MergedGlobals)
	addi	a4, a4, %lo(.L_MergedGlobals)
	addi	a5, a4, 384
	li	a6, 1
.LBB235_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB235_4 Depth 2
	amoswap.w.aq	a7, a6, (a5)
	bnez	a7, .LBB235_4
	j	.LBB235_5
.LBB235_3:                              #   in Loop: Header=BB235_4 Depth=2
	#APP
	#NO_APP
.LBB235_4:                              #   Parent Loop BB235_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a7, 384(a4)
	bnez	a7, .LBB235_3
	j	.LBB235_2
.LBB235_5:
	ld	a5, 392(a4)
	beqz	a5, .LBB235_9
# %bb.6:
	slli	a6, a3, 52
	ld	a7, 400(a4)
	srli	t0, a3, 31
	lui	t1, 255
	and	t0, t0, t1
	srli	a6, a6, 52
	or	a6, t0, a6
	bgeu	a6, a7, .LBB235_9
# %bb.7:
	slli	a6, a6, 4
	add	a5, a5, a6
	ld	s1, 0(a5)
	beqz	s1, .LBB235_9
# %bb.8:
	ld	a5, 8(a5)
	srli	a3, a3, 12
	xor	a3, a5, a3
	slli	a3, a3, 33
	beqz	a3, .LBB235_12
.LBB235_9:
	fence	rw, w
	sw	zero, 384(a4)
.LBB235_10:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
.LBB235_11:
	ret
.LBB235_12:
	li	s2, 1
	amoadd.d	zero, s2, (s1)
	fence	rw, w
	sw	zero, 384(a4)
	li	a4, 1
	mv	a0, s1
	call	rt_chan_send_core
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, s2, .LBB235_10
# %bb.13:
	mv	s2, a0
	mv	a0, s1
	call	rt_chan_free
	mv	a0, s2
	j	.LBB235_10
.Lfunc_end235:
	.size	lang_rt_chan_try_send, .Lfunc_end235-lang_rt_chan_try_send
                                        # -- End function
	.globl	lang_rt_chan_try_recv           # -- Begin function lang_rt_chan_try_recv
	.p2align	2
	.type	lang_rt_chan_try_recv,@function
lang_rt_chan_try_recv:                  # @lang_rt_chan_try_recv
# %bb.0:
	mv	a3, a0
	srli	a4, a0, 51
	li	a0, -22
	bnez	a4, .LBB236_11
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	a4, %hi(.L_MergedGlobals)
	addi	a4, a4, %lo(.L_MergedGlobals)
	addi	a5, a4, 384
	li	a6, 1
.LBB236_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB236_4 Depth 2
	amoswap.w.aq	a7, a6, (a5)
	bnez	a7, .LBB236_4
	j	.LBB236_5
.LBB236_3:                              #   in Loop: Header=BB236_4 Depth=2
	#APP
	#NO_APP
.LBB236_4:                              #   Parent Loop BB236_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a7, 384(a4)
	bnez	a7, .LBB236_3
	j	.LBB236_2
.LBB236_5:
	ld	a5, 392(a4)
	beqz	a5, .LBB236_9
# %bb.6:
	slli	a6, a3, 52
	ld	a7, 400(a4)
	srli	t0, a3, 31
	lui	t1, 255
	and	t0, t0, t1
	srli	a6, a6, 52
	or	a6, t0, a6
	bgeu	a6, a7, .LBB236_9
# %bb.7:
	slli	a6, a6, 4
	add	a5, a5, a6
	ld	s1, 0(a5)
	beqz	s1, .LBB236_9
# %bb.8:
	ld	a5, 8(a5)
	srli	a3, a3, 12
	xor	a3, a5, a3
	slli	a3, a3, 33
	beqz	a3, .LBB236_12
.LBB236_9:
	fence	rw, w
	sw	zero, 384(a4)
.LBB236_10:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
.LBB236_11:
	ret
.LBB236_12:
	li	s2, 1
	amoadd.d	zero, s2, (s1)
	fence	rw, w
	sw	zero, 384(a4)
	li	a4, 1
	mv	a0, s1
	call	rt_chan_recv_core
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s1)
	bne	a1, s2, .LBB236_10
# %bb.13:
	mv	s2, a0
	mv	a0, s1
	call	rt_chan_free
	mv	a0, s2
	j	.LBB236_10
.Lfunc_end236:
	.size	lang_rt_chan_try_recv, .Lfunc_end236-lang_rt_chan_try_recv
                                        # -- End function
	.globl	lang_rt_chan_close              # -- Begin function lang_rt_chan_close
	.p2align	2
	.type	lang_rt_chan_close,@function
lang_rt_chan_close:                     # @lang_rt_chan_close
# %bb.0:
	mv	a1, a0
	srli	a2, a0, 51
	li	a0, -22
	bnez	a2, .LBB237_11
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a2, %hi(.L_MergedGlobals)
	addi	a2, a2, %lo(.L_MergedGlobals)
	addi	a3, a2, 384
	li	a4, 1
.LBB237_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB237_4 Depth 2
	amoswap.w.aq	a5, a4, (a3)
	bnez	a5, .LBB237_4
	j	.LBB237_5
.LBB237_3:                              #   in Loop: Header=BB237_4 Depth=2
	#APP
	#NO_APP
.LBB237_4:                              #   Parent Loop BB237_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a5, 384(a2)
	bnez	a5, .LBB237_3
	j	.LBB237_2
.LBB237_5:
	ld	a3, 392(a2)
	beqz	a3, .LBB237_9
# %bb.6:
	slli	a4, a1, 52
	ld	a5, 400(a2)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB237_9
# %bb.7:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	a6, 0(a3)
	beqz	a6, .LBB237_9
# %bb.8:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	beqz	a1, .LBB237_12
.LBB237_9:
	fence	rw, w
	sw	zero, 384(a2)
.LBB237_10:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB237_11:
	ret
.LBB237_12:
	li	a0, 1
	amoadd.d	zero, a0, (a6)
	fence	rw, w
	sw	zero, 384(a2)
	addi	a1, a6, 8
.LBB237_13:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB237_15 Depth 2
	amoswap.w.aq	a2, a0, (a1)
	bnez	a2, .LBB237_15
	j	.LBB237_16
.LBB237_14:                             #   in Loop: Header=BB237_15 Depth=2
	#APP
	#NO_APP
.LBB237_15:                             #   Parent Loop BB237_13 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a2, 8(a6)
	bnez	a2, .LBB237_14
	j	.LBB237_13
.LBB237_16:
	lw	a0, 12(a6)
	beqz	a0, .LBB237_18
# %bb.17:
	fence	rw, w
	sw	zero, 8(a6)
	j	.LBB237_20
.LBB237_18:
	li	a0, 1
	sw	a0, 12(a6)
	lw	a0, 88(a6)
	addi	a0, a0, 1
	sw	a0, 88(a6)
	lw	a0, 76(a6)
	lw	a1, 72(a6)
	negw	a0, a0
	fence	rw, w
	sw	zero, 8(a6)
	beq	a1, a0, .LBB237_20
# %bb.19:
	addi	a0, a6, 88
	lui	a2, 524288
	li	a1, 1
	addiw	a2, a2, -1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB237_20:
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (a6)
	li	a1, 1
	bne	a0, a1, .LBB237_22
# %bb.21:
	mv	a0, a6
	call	rt_chan_free
.LBB237_22:
	li	a0, 0
	j	.LBB237_10
.Lfunc_end237:
	.size	lang_rt_chan_close, .Lfunc_end237-lang_rt_chan_close
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_chan_destroy
.LCPI238_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_chan_destroy
	.p2align	2
	.type	lang_rt_chan_destroy,@function
lang_rt_chan_destroy:                   # @lang_rt_chan_destroy
# %bb.0:
	addi	sp, sp, -96
	sd	ra, 88(sp)                      # 8-byte Folded Spill
	sd	s0, 80(sp)                      # 8-byte Folded Spill
	sd	s1, 72(sp)                      # 8-byte Folded Spill
	sd	s2, 64(sp)                      # 8-byte Folded Spill
	sd	s3, 56(sp)                      # 8-byte Folded Spill
	sd	s4, 48(sp)                      # 8-byte Folded Spill
	sd	s5, 40(sp)                      # 8-byte Folded Spill
	sd	s6, 32(sp)                      # 8-byte Folded Spill
	sd	s7, 24(sp)                      # 8-byte Folded Spill
	sd	s8, 16(sp)                      # 8-byte Folded Spill
	sd	s9, 8(sp)                       # 8-byte Folded Spill
	sd	s10, 0(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 96
	srli	a1, a0, 51
	li	s1, -22
	bnez	a1, .LBB238_10
# %bb.1:
	lui	s3, %hi(.L_MergedGlobals)
	addi	s3, s3, %lo(.L_MergedGlobals)
	addi	s4, s3, 384
	li	a1, 1
.LBB238_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB238_4 Depth 2
	amoswap.w.aq	a2, a1, (s4)
	bnez	a2, .LBB238_4
	j	.LBB238_5
.LBB238_3:                              #   in Loop: Header=BB238_4 Depth=2
	#APP
	#NO_APP
.LBB238_4:                              #   Parent Loop BB238_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a2, 384(s3)
	bnez	a2, .LBB238_3
	j	.LBB238_2
.LBB238_5:
	ld	a1, 392(s3)
	beqz	a1, .LBB238_9
# %bb.6:
	slli	a2, a0, 52
	ld	a3, 400(s3)
	srli	a4, a0, 31
	lui	a5, 255
	and	a4, a4, a5
	srli	a2, a2, 52
	or	s5, a4, a2
	bgeu	s5, a3, .LBB238_9
# %bb.7:
	slli	s6, s5, 4
	add	a1, a1, s6
	ld	s2, 0(a1)
	beqz	s2, .LBB238_9
# %bb.8:
	ld	a1, 8(a1)
	srli	s7, a0, 12
	xor	a0, a1, s7
	slli	a0, a0, 33
	beqz	a0, .LBB238_11
.LBB238_9:
	fence	rw, w
	sw	zero, 384(s3)
.LBB238_10:
	mv	a0, s1
	ld	ra, 88(sp)                      # 8-byte Folded Reload
	ld	s0, 80(sp)                      # 8-byte Folded Reload
	ld	s1, 72(sp)                      # 8-byte Folded Reload
	ld	s2, 64(sp)                      # 8-byte Folded Reload
	ld	s3, 56(sp)                      # 8-byte Folded Reload
	ld	s4, 48(sp)                      # 8-byte Folded Reload
	ld	s5, 40(sp)                      # 8-byte Folded Reload
	ld	s6, 32(sp)                      # 8-byte Folded Reload
	ld	s7, 24(sp)                      # 8-byte Folded Reload
	ld	s8, 16(sp)                      # 8-byte Folded Reload
	ld	s9, 8(sp)                       # 8-byte Folded Reload
	ld	s10, 0(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 96
	ret
.LBB238_11:
	li	t0, 1
	amoadd.d	zero, t0, (s2)
	lui	s8, 524288
	addiw	s8, s8, -1
	fence	rw, w
	sw	zero, 384(s3)
	lui	a0, %hi(.LCPI238_0)
	addi	a6, s2, 88
	ld	t1, %lo(.LCPI238_0)(a0)
	addi	t2, s2, 8
	lui	t3, %hi(rt_main_tcb)
	addi	t3, t3, %lo(rt_main_tcb)
	li	t4, 11
	lui	a0, 1
	li	t5, -110
	addi	t6, a0, -1919
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB238_13
.LBB238_12:                             #   in Loop: Header=BB238_13 Depth=1
	fence	rw, w
	sd	zero, 89(s10)
.LBB238_13:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB238_15 Depth 2
                                        #     Child Loop BB238_27 Depth 2
	amoswap.w.aq	a0, t0, (t2)
	beqz	a0, .LBB238_16
# %bb.14:                               #   in Loop: Header=BB238_13 Depth=1
	lw	a0, 8(s2)
	beqz	a0, .LBB238_13
.LBB238_15:                             #   Parent Loop BB238_13 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	#APP
	#NO_APP
	lw	a0, 8(s2)
	bnez	a0, .LBB238_15
	j	.LBB238_13
.LBB238_16:                             #   in Loop: Header=BB238_13 Depth=1
	lw	a0, 12(s2)
	beqz	a0, .LBB238_30
# %bb.17:                               #   in Loop: Header=BB238_13 Depth=1
	ld	a0, 16(s2)
	ld	a1, 32(s2)
	bnez	a0, .LBB238_31
# %bb.18:                               #   in Loop: Header=BB238_13 Depth=1
	beqz	a1, .LBB238_39
# %bb.19:                               #   in Loop: Header=BB238_13 Depth=1
	lw	a0, 80(s2)
	beqz	a0, .LBB238_32
# %bb.20:                               #   in Loop: Header=BB238_13 Depth=1
	lwu	a2, 88(s2)
	fence	rw, w
	sw	zero, 8(s2)
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB238_23
# %bb.21:                               #   in Loop: Header=BB238_13 Depth=1
	ld	a1, 8(t3)
	mv	a0, t3
	bnez	a1, .LBB238_23
# %bb.22:                               #   in Loop: Header=BB238_13 Depth=1
	sd	t0, 0(t3)
	sd	t1, 8(t3)
	mv	a0, t3
.LBB238_23:                             #   in Loop: Header=BB238_13 Depth=1
	lw	a1, 0(a6)
	sext.w	s9, a2
	fence	r, rw
	bne	a1, s9, .LBB238_13
# %bb.24:                               #   in Loop: Header=BB238_13 Depth=1
	addi	s10, a0, 2047
	j	.LBB238_27
.LBB238_25:                             #   in Loop: Header=BB238_27 Depth=2
	srl	a1, t6, a1
	andi	a1, a1, 1
	beqz	a1, .LBB238_29
.LBB238_26:                             #   in Loop: Header=BB238_27 Depth=2
	lw	a0, 0(a6)
	fence	r, rw
	bne	a0, s9, .LBB238_13
.LBB238_27:                             #   Parent Loop BB238_13 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	fence	rw, w
	sd	a6, 89(s10)
	fence	rw, rw
	lw	a0, 0(a6)
	fence	r, rw
	bne	a0, s9, .LBB238_12
# %bb.28:                               #   in Loop: Header=BB238_27 Depth=2
	li	a1, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	addi	a1, a0, 11
	fence	rw, w
	sd	zero, 89(s10)
	bgeu	t4, a1, .LBB238_25
.LBB238_29:                             #   in Loop: Header=BB238_27 Depth=2
	beq	a0, t5, .LBB238_26
	j	.LBB238_13
.LBB238_30:
	fence	rw, w
	sw	zero, 8(s2)
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s2)
	li	a1, 1
	li	s1, -16
	bne	a0, a1, .LBB238_10
	j	.LBB238_48
.LBB238_31:
	beqz	a1, .LBB238_39
.LBB238_32:
	li	s9, 1
	lui	s10, %hi(.L_MergedGlobals)
	j	.LBB238_34
.LBB238_33:                             #   in Loop: Header=BB238_34 Depth=1
	beqz	a1, .LBB238_39
.LBB238_34:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB238_37 Depth 2
                                        #       Child Loop BB238_36 Depth 3
	ld	a0, 40(s2)
	ld	a2, 64(s2)
	ld	a3, 56(s2)
	slli	a4, a0, 3
	slli	a5, a0, 4
	add	a4, a5, a4
	add	a2, a2, a4
	addi	a4, a0, 1
	ld	a0, 0(a2)
	sltu	a3, a4, a3
	sd	zero, 0(a2)
	sd	zero, 8(a2)
	sd	zero, 16(a2)
	neg	a2, a3
	and	a2, a2, a4
	addi	a1, a1, -1
	sd	a1, 32(s2)
	sd	a2, 40(s2)
	bnez	a0, .LBB238_37
	j	.LBB238_33
.LBB238_35:                             #   in Loop: Header=BB238_36 Depth=3
	#APP
	#NO_APP
.LBB238_36:                             #   Parent Loop BB238_34 Depth=1
                                        #     Parent Loop BB238_37 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a1, %lo(.L_MergedGlobals)(s10)
	bnez	a1, .LBB238_35
.LBB238_37:                             #   Parent Loop BB238_34 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB238_36 Depth 3
	amoswap.w.aq	a1, s9, (s3)
	bnez	a1, .LBB238_36
# %bb.38:                               #   in Loop: Header=BB238_34 Depth=1
	call	rt_free_core
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(s10)
	ld	a1, 32(s2)
	j	.LBB238_33
.LBB238_39:
	fence	rw, w
	sw	zero, 8(s2)
	li	a0, 1
.LBB238_40:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB238_42 Depth 2
	amoswap.w.aq	a1, a0, (s4)
	bnez	a1, .LBB238_42
	j	.LBB238_43
.LBB238_41:                             #   in Loop: Header=BB238_42 Depth=2
	#APP
	#NO_APP
.LBB238_42:                             #   Parent Loop BB238_40 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a1, 384(s3)
	bnez	a1, .LBB238_41
	j	.LBB238_40
.LBB238_43:
	ld	a0, 392(s3)
	beqz	a0, .LBB238_47
# %bb.44:
	ld	a1, 400(s3)
	bgeu	s5, a1, .LBB238_47
# %bb.45:
	add	s6, a0, s6
	ld	a0, 0(s6)
	bne	a0, s2, .LBB238_47
# %bb.46:
	ld	a0, 8(s6)
	xor	a1, a0, s7
	and	a1, a1, s8
	beqz	a1, .LBB238_49
.LBB238_47:
	fence	rw, w
	sw	zero, 384(s3)
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s2)
	li	a1, 1
	bne	a0, a1, .LBB238_10
.LBB238_48:
	mv	a0, s2
	call	rt_chan_free
	j	.LBB238_10
.LBB238_49:
	addi	a0, a0, 1
	sd	s5, 408(s3)
	and	a0, a0, s8
	sd	zero, 0(s6)
	sd	a0, 8(s6)
	fence	rw, w
	sw	zero, 384(s3)
	li	s1, -1
	amoadd.d.aqrl	a0, s1, (s2)
	li	s3, 1
	bne	a0, s3, .LBB238_51
# %bb.50:
	mv	a0, s2
	call	rt_chan_free
.LBB238_51:
	amoadd.d.aqrl	a0, s1, (s2)
	bne	a0, s3, .LBB238_53
# %bb.52:
	mv	a0, s2
	call	rt_chan_free
.LBB238_53:
	li	s1, 0
	j	.LBB238_10
.Lfunc_end238:
	.size	lang_rt_chan_destroy, .Lfunc_end238-lang_rt_chan_destroy
                                        # -- End function
	.globl	lang_rt_task_spawn              # -- Begin function lang_rt_task_spawn
	.p2align	2
	.type	lang_rt_task_spawn,@function
lang_rt_task_spawn:                     # @lang_rt_task_spawn
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a2, 0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_task_spawn_common
.Lfunc_end239:
	.size	lang_rt_task_spawn, .Lfunc_end239-lang_rt_task_spawn
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_task_spawn_common
.LCPI240_0:
	.quad	6071225355635523586             # 0x5441534b52000002
	.text
	.p2align	2
	.type	rt_task_spawn_common,@function
rt_task_spawn_common:                   # @rt_task_spawn_common
# %bb.0:
	addi	sp, sp, -80
	sd	ra, 72(sp)                      # 8-byte Folded Spill
	sd	s0, 64(sp)                      # 8-byte Folded Spill
	sd	s1, 56(sp)                      # 8-byte Folded Spill
	sd	s2, 48(sp)                      # 8-byte Folded Spill
	sd	s3, 40(sp)                      # 8-byte Folded Spill
	sd	s4, 32(sp)                      # 8-byte Folded Spill
	sd	s5, 24(sp)                      # 8-byte Folded Spill
	sd	s6, 16(sp)                      # 8-byte Folded Spill
	sd	s7, 8(sp)                       # 8-byte Folded Spill
	sd	s8, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 80
	seqz	a3, a0
	srli	a4, a2, 63
	or	a3, a3, a4
	beqz	a3, .LBB240_2
# %bb.1:
	li	s3, -22
	j	.LBB240_45
.LBB240_2:
	lui	s6, %hi(.L_MergedGlobals)
	addi	s6, s6, %lo(.L_MergedGlobals)
	addi	s7, s6, 4
	li	a3, 1
	amoswap.w.aq	a4, a3, (s7)
	beqz	a4, .LBB240_7
# %bb.3:
	lui	a4, %hi(.L_MergedGlobals)
	j	.LBB240_5
.LBB240_4:                              #   in Loop: Header=BB240_5 Depth=1
	#APP
	#NO_APP
.LBB240_5:                              # =>This Inner Loop Header: Depth=1
	lw	a5, %lo(.L_MergedGlobals+4)(a4)
	bnez	a5, .LBB240_4
# %bb.6:                                #   in Loop: Header=BB240_5 Depth=1
	amoswap.w.aq	a5, a3, (s7)
	bnez	a5, .LBB240_5
.LBB240_7:
	lw	a3, 12(s6)
	li	s3, -16
	bnez	a3, .LBB240_44
# %bb.8:
	lw	a3, 16(s6)
	bnez	a3, .LBB240_44
# %bb.9:
	lw	a3, 8(s6)
	beqz	a3, .LBB240_11
# %bb.10:
	ld	a3, 136(s6)
	ld	a4, 160(s6)
	addi	a4, a4, 1
	addi	a3, a3, 1
	j	.LBB240_12
.LBB240_11:
	li	a3, 1
	sw	a3, 8(s6)
	sw	zero, 12(s6)
	sw	zero, 16(s6)
	sd	zero, 144(s6)
	sd	zero, 152(s6)
	sd	zero, 168(s6)
	lw	a4, 20(s6)
	addi	a4, a4, 1
	sw	a4, 20(s6)
	li	a4, 1
.LBB240_12:
	sd	a3, 136(s6)
	sd	a4, 160(s6)
	beqz	a2, .LBB240_14
# %bb.13:
	ld	a3, 152(s6)
	addi	a3, a3, 1
	sd	a3, 152(s6)
.LBB240_14:
	mv	s2, a1
	mv	s3, a0
	mv	s8, a2
	lw	a0, 20(s6)
	addi	a0, a0, 1
	sw	a0, 20(s6)
	fence	rw, w
	sw	zero, 4(s6)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s6)
	beqz	a1, .LBB240_19
# %bb.15:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB240_17
.LBB240_16:                             #   in Loop: Header=BB240_17 Depth=1
	#APP
	#NO_APP
.LBB240_17:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB240_16
# %bb.18:                               #   in Loop: Header=BB240_17 Depth=1
	amoswap.w.aq	a2, a0, (s6)
	bnez	a2, .LBB240_17
.LBB240_19:
	li	a0, 64
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB240_28
# %bb.20:
	addi	a0, s1, 64
	mv	a1, s1
.LBB240_21:                             # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a0, .LBB240_21
# %bb.22:
	lui	a0, %hi(.LCPI240_0)
	ld	a0, %lo(.LCPI240_0)(a0)
	li	s5, 1
	sd	s5, 0(s1)
	sd	a0, 8(s1)
	sd	s8, 32(s1)
	sd	s3, 40(s1)
	sd	s2, 48(s1)
	lui	a0, %hi(rt_task_entry_trampoline)
	addi	a0, a0, %lo(rt_task_entry_trampoline)
	mv	a1, s1
	call	rt_tcb_alloc
	beqz	a0, .LBB240_33
# %bb.23:
	mv	s4, a0
	addi	a0, a0, 2047
	sd	s1, 97(a0)
	sd	s4, 56(s1)
	addi	s5, s6, 416
	mv	a0, s5
	mv	a1, s1
	call	rt_table_insert
	mv	s3, a0
	bltz	a0, .LBB240_46
# %bb.24:
	ld	a1, 64(s4)
	ld	a0, 72(s4)
	add	a1, a0, a1
	addi	a4, s4, 20
	lui	a0, 721
	addi	a0, a0, -256
	li	a2, 0
	mv	a3, s4
	mv	a5, s4
	call	rt_clone_thread
	bgez	a0, .LBB240_45
# %bb.25:
	mv	s2, a0
	mv	a0, s5
	mv	a1, s3
	mv	a2, s1
	call	rt_table_unlink
	beqz	a0, .LBB240_56
# %bb.26:
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s1)
	li	a1, 1
	bne	a0, a1, .LBB240_57
# %bb.27:
	mv	a0, s1
	call	rt_task_free
	j	.LBB240_57
.LBB240_28:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s7)
	beqz	a1, .LBB240_38
# %bb.29:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB240_31
.LBB240_30:                             #   in Loop: Header=BB240_31 Depth=1
	#APP
	#NO_APP
.LBB240_31:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals+4)(a1)
	bnez	a2, .LBB240_30
# %bb.32:                               #   in Loop: Header=BB240_31 Depth=1
	amoswap.w.aq	a2, a0, (s7)
	bnez	a2, .LBB240_31
	j	.LBB240_38
.LBB240_33:
	mv	a0, s1
	call	lang_rt_free
	amoswap.w.aq	a0, s5, (s7)
	beqz	a0, .LBB240_38
# %bb.34:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB240_36
.LBB240_35:                             #   in Loop: Header=BB240_36 Depth=1
	#APP
	#NO_APP
.LBB240_36:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals+4)(a0)
	bnez	a2, .LBB240_35
# %bb.37:                               #   in Loop: Header=BB240_36 Depth=1
	amoswap.w.aq	a2, a1, (s7)
	bnez	a2, .LBB240_36
.LBB240_38:
	ld	a0, 160(s6)
	beqz	a0, .LBB240_40
# %bb.39:
	addi	a0, a0, -1
	sd	a0, 160(s6)
.LBB240_40:
	ld	a0, 136(s6)
	beqz	a0, .LBB240_42
# %bb.41:
	addi	a0, a0, -1
	sd	a0, 136(s6)
.LBB240_42:
	ld	a0, 152(s6)
	snez	a1, s8
	snez	a2, a0
	and	a1, a1, a2
	li	s3, -12
	beqz	a1, .LBB240_44
.LBB240_43:
	addi	a0, a0, -1
	sd	a0, 152(s6)
.LBB240_44:
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals+4)(a0)
.LBB240_45:
	mv	a0, s3
	ld	ra, 72(sp)                      # 8-byte Folded Reload
	ld	s0, 64(sp)                      # 8-byte Folded Reload
	ld	s1, 56(sp)                      # 8-byte Folded Reload
	ld	s2, 48(sp)                      # 8-byte Folded Reload
	ld	s3, 40(sp)                      # 8-byte Folded Reload
	ld	s4, 32(sp)                      # 8-byte Folded Reload
	ld	s5, 24(sp)                      # 8-byte Folded Reload
	ld	s6, 16(sp)                      # 8-byte Folded Reload
	ld	s7, 8(sp)                       # 8-byte Folded Reload
	ld	s8, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 80
	ret
.LBB240_46:
	mv	a0, s4
	call	rt_tcb_unmap
	mv	a0, s1
	call	lang_rt_free
	li	a0, 1
	amoswap.w.aq	a1, a0, (s7)
	beqz	a1, .LBB240_51
# %bb.47:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB240_49
.LBB240_48:                             #   in Loop: Header=BB240_49 Depth=1
	#APP
	#NO_APP
.LBB240_49:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals+4)(a1)
	bnez	a2, .LBB240_48
# %bb.50:                               #   in Loop: Header=BB240_49 Depth=1
	amoswap.w.aq	a2, a0, (s7)
	bnez	a2, .LBB240_49
.LBB240_51:
	ld	a0, 160(s6)
	beqz	a0, .LBB240_53
# %bb.52:
	addi	a0, a0, -1
	sd	a0, 160(s6)
.LBB240_53:
	ld	a0, 136(s6)
	beqz	a0, .LBB240_55
# %bb.54:
	addi	a0, a0, -1
	sd	a0, 136(s6)
.LBB240_55:
	ld	a0, 152(s6)
	snez	a1, s8
	snez	a2, a0
	and	a1, a1, a2
	bnez	a1, .LBB240_43
	j	.LBB240_44
.LBB240_56:
	mv	a0, s4
	call	rt_tcb_unmap
	mv	a0, s1
	call	lang_rt_free
.LBB240_57:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s7)
	beqz	a1, .LBB240_62
# %bb.58:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB240_60
.LBB240_59:                             #   in Loop: Header=BB240_60 Depth=1
	#APP
	#NO_APP
.LBB240_60:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals+4)(a1)
	bnez	a2, .LBB240_59
# %bb.61:                               #   in Loop: Header=BB240_60 Depth=1
	amoswap.w.aq	a2, a0, (s7)
	bnez	a2, .LBB240_60
.LBB240_62:
	ld	a0, 160(s6)
	beqz	a0, .LBB240_64
# %bb.63:
	addi	a0, a0, -1
	sd	a0, 160(s6)
.LBB240_64:
	ld	a0, 136(s6)
	beqz	a0, .LBB240_66
# %bb.65:
	addi	a0, a0, -1
	sd	a0, 136(s6)
.LBB240_66:
	ld	a0, 152(s6)
	snez	a1, s8
	snez	a2, a0
	and	a1, a1, a2
	mv	s3, s2
	bnez	a1, .LBB240_43
	j	.LBB240_44
.Lfunc_end240:
	.size	rt_task_spawn_common, .Lfunc_end240-rt_task_spawn_common
                                        # -- End function
	.globl	lang_rt_task_spawn_delayed      # -- Begin function lang_rt_task_spawn_delayed
	.p2align	2
	.type	lang_rt_task_spawn_delayed,@function
lang_rt_task_spawn_delayed:             # @lang_rt_task_spawn_delayed
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_task_spawn_common
.Lfunc_end241:
	.size	lang_rt_task_spawn_delayed, .Lfunc_end241-lang_rt_task_spawn_delayed
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_task_join_timeout
.LCPI242_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_task_join_timeout
	.p2align	2
	.type	lang_rt_task_join_timeout,@function
lang_rt_task_join_timeout:              # @lang_rt_task_join_timeout
# %bb.0:
	mv	a2, a0
	srli	a3, a0, 51
	li	a0, -22
	bnez	a3, .LBB242_11
# %bb.1:
	addi	sp, sp, -96
	sd	ra, 88(sp)                      # 8-byte Folded Spill
	sd	s0, 80(sp)                      # 8-byte Folded Spill
	sd	s1, 72(sp)                      # 8-byte Folded Spill
	sd	s2, 64(sp)                      # 8-byte Folded Spill
	sd	s3, 56(sp)                      # 8-byte Folded Spill
	sd	s4, 48(sp)                      # 8-byte Folded Spill
	sd	s5, 40(sp)                      # 8-byte Folded Spill
	sd	s6, 32(sp)                      # 8-byte Folded Spill
	sd	s7, 24(sp)                      # 8-byte Folded Spill
	sd	s8, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 96
	lui	s4, %hi(.L_MergedGlobals)
	addi	s4, s4, %lo(.L_MergedGlobals)
	addi	s5, s4, 416
	li	a3, 1
.LBB242_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB242_4 Depth 2
	amoswap.w.aq	a4, a3, (s5)
	bnez	a4, .LBB242_4
	j	.LBB242_5
.LBB242_3:                              #   in Loop: Header=BB242_4 Depth=2
	#APP
	#NO_APP
.LBB242_4:                              #   Parent Loop BB242_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 416(s4)
	bnez	a4, .LBB242_3
	j	.LBB242_2
.LBB242_5:
	ld	a3, 424(s4)
	beqz	a3, .LBB242_9
# %bb.6:
	slli	a4, a2, 52
	ld	a5, 432(s4)
	srli	a6, a2, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	s6, a6, a4
	bgeu	s6, a5, .LBB242_9
# %bb.7:
	slli	s8, s6, 4
	add	a3, a3, s8
	ld	s1, 0(a3)
	beqz	s1, .LBB242_9
# %bb.8:
	ld	a3, 8(a3)
	srli	s7, a2, 12
	xor	a2, a3, s7
	slli	a2, a2, 33
	beqz	a2, .LBB242_12
.LBB242_9:
	fence	rw, w
	sw	zero, 416(s4)
.LBB242_10:
	ld	ra, 88(sp)                      # 8-byte Folded Reload
	ld	s0, 80(sp)                      # 8-byte Folded Reload
	ld	s1, 72(sp)                      # 8-byte Folded Reload
	ld	s2, 64(sp)                      # 8-byte Folded Reload
	ld	s3, 56(sp)                      # 8-byte Folded Reload
	ld	s4, 48(sp)                      # 8-byte Folded Reload
	ld	s5, 40(sp)                      # 8-byte Folded Reload
	ld	s6, 32(sp)                      # 8-byte Folded Reload
	ld	s7, 24(sp)                      # 8-byte Folded Reload
	ld	s8, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 96
.LBB242_11:
	ret
.LBB242_12:
	li	a0, 1
	amoadd.d	zero, a0, (s1)
	fence	rw, w
	sw	zero, 416(s4)
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB242_15
# %bb.13:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a2, 8(a0)
	bnez	a2, .LBB242_15
# %bb.14:
	lui	a0, %hi(.LCPI242_0)
	ld	a2, %lo(.LCPI242_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a3, 1
	sd	a3, 0(a0)
	sd	a2, 8(a0)
.LBB242_15:
	addi	a0, a0, 2047
	ld	a0, 97(a0)
	beq	a0, s1, .LBB242_20
# %bb.16:
	bltz	a1, .LBB242_32
# %bb.17:
	mv	a6, a1
	sd	zero, 0(sp)
	sd	zero, 8(sp)
	mv	a1, sp
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB242_19
# %bb.18:
	ld	a0, 0(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 8(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB242_19:
	mv	a1, a6
	add	a0, a6, a0
	sltu	a2, a0, a6
	neg	a2, a2
	or	s2, a2, a0
	li	s3, 1
	j	.LBB242_33
.LBB242_20:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a2, 1
	li	a0, -35
	bne	a1, a2, .LBB242_10
# %bb.21:
	ld	a6, 56(s1)
	beqz	a6, .LBB242_25
# %bb.22:
	ld	a0, 48(a6)
	beqz	a0, .LBB242_24
# %bb.23:
	ld	a1, 56(a6)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(a6)
.LBB242_24:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 56(s1)
.LBB242_25:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB242_30
# %bb.26:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB242_28
.LBB242_27:                             #   in Loop: Header=BB242_28 Depth=1
	#APP
	#NO_APP
.LBB242_28:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB242_27
# %bb.29:                               #   in Loop: Header=BB242_28 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB242_28
.LBB242_30:
	mv	a0, s1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
.LBB242_31:
	li	a0, -35
	j	.LBB242_10
.LBB242_32:
	li	s3, 0
	li	s2, -1
.LBB242_33:
	lw	a0, 20(s1)
	fence	r, rw
	beqz	a0, .LBB242_52
.LBB242_34:
	ld	a6, 56(s1)
	beqz	a6, .LBB242_42
# %bb.35:
	lw	a0, 20(a6)
	fence	r, rw
	beqz	a0, .LBB242_42
# %bb.36:
	addi	a6, a6, 20
	slli	a0, a0, 32
	li	t0, -110
	srli	a2, a0, 32
	li	t1, -11
	li	t2, -4
	li	a7, 98
	li	a1, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB242_38
.LBB242_37:                             #   in Loop: Header=BB242_38 Depth=1
	lw	a0, 0(a6)
	fence	r, rw
	slli	a2, a0, 32
	srli	a2, a2, 32
	beqz	a0, .LBB242_42
.LBB242_38:                             # =>This Inner Loop Header: Depth=1
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	beq	a0, t0, .LBB242_37
# %bb.39:                               #   in Loop: Header=BB242_38 Depth=1
	beq	a0, t1, .LBB242_37
# %bb.40:                               #   in Loop: Header=BB242_38 Depth=1
	beq	a0, t2, .LBB242_37
# %bb.41:                               #   in Loop: Header=BB242_38 Depth=1
	bgez	a0, .LBB242_37
.LBB242_42:
	li	a0, 1
.LBB242_43:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB242_45 Depth 2
	amoswap.w.aq	a1, a0, (s5)
	bnez	a1, .LBB242_45
	j	.LBB242_46
.LBB242_44:                             #   in Loop: Header=BB242_45 Depth=2
	#APP
	#NO_APP
.LBB242_45:                             #   Parent Loop BB242_43 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a1, 416(s4)
	bnez	a1, .LBB242_44
	j	.LBB242_43
.LBB242_46:
	ld	a0, 424(s4)
	beqz	a0, .LBB242_50
# %bb.47:
	ld	a1, 432(s4)
	bgeu	s6, a1, .LBB242_50
# %bb.48:
	add	s8, a0, s8
	ld	a0, 0(s8)
	bne	a0, s1, .LBB242_50
# %bb.49:
	ld	a1, 8(s8)
	lui	a0, 524288
	addiw	a0, a0, -1
	xor	a2, a1, s7
	and	a2, a2, a0
	beqz	a2, .LBB242_86
.LBB242_50:
	fence	rw, w
	sw	zero, 416(s4)
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s1)
	li	a1, 1
	bne	a0, a1, .LBB242_56
# %bb.51:
	mv	a0, s1
	call	rt_task_free
	li	a0, -22
	j	.LBB242_10
.LBB242_52:
	beqz	a1, .LBB242_57
# %bb.53:
	mv	a0, s1
	li	a1, 0
	li	a2, 0
	call	rt_wfg_enter
	beqz	a0, .LBB242_58
# %bb.54:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a2, 1
	li	a0, -35
	bne	a1, a2, .LBB242_10
# %bb.55:
	mv	a0, s1
	call	rt_task_free
	j	.LBB242_31
.LBB242_56:
	li	a0, -22
	j	.LBB242_10
.LBB242_57:
	li	s2, -110
	j	.LBB242_73
.LBB242_58:
	addi	a0, s1, 20
	li	a4, 1
	li	a1, 0
	mv	a2, s3
	mv	a3, s2
	call	rt_wait_word_until
	#APP
	mv	a1, tp
	#NO_APP
	mv	s2, a0
	bnez	a1, .LBB242_61
# %bb.59:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a0, 8(a1)
	bnez	a0, .LBB242_61
# %bb.60:
	lui	a0, %hi(.LCPI242_0)
	ld	a0, %lo(.LCPI242_0)(a0)
	li	a2, 1
	sd	a2, 0(a1)
	sd	a0, 8(a1)
.LBB242_61:
	addi	a0, a1, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB242_63
# %bb.62:
	mv	a1, a0
.LBB242_63:
	addi	a0, s4, 24
	li	a2, 1
.LBB242_64:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB242_66 Depth 2
	amoswap.w.aq	a3, a2, (a0)
	bnez	a3, .LBB242_66
	j	.LBB242_67
.LBB242_65:                             #   in Loop: Header=BB242_66 Depth=2
	#APP
	#NO_APP
.LBB242_66:                             #   Parent Loop BB242_64 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 24(s4)
	bnez	a3, .LBB242_65
	j	.LBB242_64
.LBB242_67:
	lui	a0, %hi(rt_wedges+28)
	addi	a0, a0, %lo(rt_wedges+28)
	li	a2, 512
	j	.LBB242_69
.LBB242_68:                             #   in Loop: Header=BB242_69 Depth=1
	addi	a2, a2, -1
	addi	a0, a0, 32
	beqz	a2, .LBB242_72
.LBB242_69:                             # =>This Inner Loop Header: Depth=1
	lw	a3, 0(a0)
	beqz	a3, .LBB242_68
# %bb.70:                               #   in Loop: Header=BB242_69 Depth=1
	ld	a3, -28(a0)
	bne	a3, a1, .LBB242_68
# %bb.71:
	sw	zero, 0(a0)
.LBB242_72:
	fence	rw, w
	sw	zero, 24(s4)
	beqz	s2, .LBB242_34
.LBB242_73:
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s1)
	li	a1, 1
	bne	a0, a1, .LBB242_85
# %bb.74:
	ld	a6, 56(s1)
	beqz	a6, .LBB242_78
# %bb.75:
	ld	a0, 48(a6)
	beqz	a0, .LBB242_77
# %bb.76:
	ld	a1, 56(a6)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(a6)
.LBB242_77:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 56(s1)
.LBB242_78:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB242_83
# %bb.79:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB242_81
.LBB242_80:                             #   in Loop: Header=BB242_81 Depth=1
	#APP
	#NO_APP
.LBB242_81:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB242_80
# %bb.82:                               #   in Loop: Header=BB242_81 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB242_81
.LBB242_83:
	mv	a0, s1
	call	rt_free_core
	fence	rw, w
	lui	a0, %hi(.L_MergedGlobals)
.LBB242_84:
	sw	zero, %lo(.L_MergedGlobals)(a0)
.LBB242_85:
	mv	a0, s2
	j	.LBB242_10
.LBB242_86:
	addi	a1, a1, 1
	sd	s6, 440(s4)
	and	a0, a1, a0
	sd	zero, 0(s8)
	sd	a0, 8(s8)
	fence	rw, w
	sw	zero, 416(s4)
	li	s2, -1
	lw	a0, 24(s1)
	amoadd.d.aqrl	a1, s2, (s1)
	seqz	s5, a0
	li	s3, 1
	addi	s5, s5, -1
	bne	a1, s3, .LBB242_97
# %bb.87:
	ld	a6, 56(s1)
	beqz	a6, .LBB242_91
# %bb.88:
	ld	a0, 48(a6)
	beqz	a0, .LBB242_90
# %bb.89:
	ld	a1, 56(a6)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(a6)
.LBB242_90:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 56(s1)
.LBB242_91:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB242_96
# %bb.92:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB242_94
.LBB242_93:                             #   in Loop: Header=BB242_94 Depth=1
	#APP
	#NO_APP
.LBB242_94:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB242_93
# %bb.95:                               #   in Loop: Header=BB242_94 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB242_94
.LBB242_96:
	mv	a0, s1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
.LBB242_97:
	amoadd.d.aqrl	a1, s2, (s1)
	andi	a0, s5, -125
	bne	a1, s3, .LBB242_10
# %bb.98:
	ld	a6, 56(s1)
	mv	s2, a0
	beqz	a6, .LBB242_102
# %bb.99:
	ld	a0, 48(a6)
	beqz	a0, .LBB242_101
# %bb.100:
	ld	a1, 56(a6)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(a6)
.LBB242_101:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 56(s1)
.LBB242_102:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s4)
	beqz	a1, .LBB242_107
# %bb.103:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB242_105
.LBB242_104:                            #   in Loop: Header=BB242_105 Depth=1
	#APP
	#NO_APP
.LBB242_105:                            # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB242_104
# %bb.106:                              #   in Loop: Header=BB242_105 Depth=1
	amoswap.w.aq	a2, a0, (s4)
	bnez	a2, .LBB242_105
.LBB242_107:
	mv	a0, s1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	j	.LBB242_84
.Lfunc_end242:
	.size	lang_rt_task_join_timeout, .Lfunc_end242-lang_rt_task_join_timeout
                                        # -- End function
	.p2align	2                               # -- Begin function rt_task_free
	.type	rt_task_free,@function
rt_task_free:                           # @rt_task_free
# %bb.0:
	ld	a6, 56(a0)
	beqz	a6, .LBB243_4
# %bb.1:
	mv	t0, a0
	ld	a0, 48(a6)
	beqz	a0, .LBB243_3
# %bb.2:
	ld	a1, 56(a6)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(a6)
.LBB243_3:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, t0
	sd	zero, 56(t0)
.LBB243_4:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	li	a2, 1
	amoswap.w.aq	a3, a2, (a1)
	beqz	a3, .LBB243_9
# %bb.5:
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB243_7
.LBB243_6:                              #   in Loop: Header=BB243_7 Depth=1
	#APP
	#NO_APP
.LBB243_7:                              # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB243_6
# %bb.8:                                #   in Loop: Header=BB243_7 Depth=1
	amoswap.w.aq	a4, a2, (a1)
	bnez	a4, .LBB243_7
.LBB243_9:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end243:
	.size	rt_task_free, .Lfunc_end243-rt_task_free
                                        # -- End function
	.globl	lang_rt_task_join               # -- Begin function lang_rt_task_join
	.p2align	2
	.type	lang_rt_task_join,@function
lang_rt_task_join:                      # @lang_rt_task_join
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a1, -1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	lang_rt_task_join_timeout
.Lfunc_end244:
	.size	lang_rt_task_join, .Lfunc_end244-lang_rt_task_join
                                        # -- End function
	.globl	lang_rt_task_cancel             # -- Begin function lang_rt_task_cancel
	.p2align	2
	.type	lang_rt_task_cancel,@function
lang_rt_task_cancel:                    # @lang_rt_task_cancel
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB245_5
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	s1, %hi(.L_MergedGlobals)
	addi	s1, s1, %lo(.L_MergedGlobals)
	addi	a2, s1, 416
	li	a0, 1
.LBB245_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB245_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB245_4
	j	.LBB245_6
.LBB245_3:                              #   in Loop: Header=BB245_4 Depth=2
	#APP
	#NO_APP
.LBB245_4:                              #   Parent Loop BB245_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 416(s1)
	bnez	a3, .LBB245_3
	j	.LBB245_2
.LBB245_5:
	li	a0, -22
	ret
.LBB245_6:
	ld	a3, 424(s1)
	li	a0, -22
	beqz	a3, .LBB245_25
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 432(s1)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB245_25
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	a6, 0(a3)
	beqz	a6, .LBB245_25
# %bb.9:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	bnez	a1, .LBB245_25
# %bb.10:
	li	t1, 1
	amoadd.d	zero, t1, (a6)
	fence	rw, w
	sw	zero, 416(s1)
	fence	rw, w
	sw	t1, 16(a6)
	fence	rw, rw
	ld	a0, 56(a6)
	beqz	a0, .LBB245_14
# %bb.11:
	addi	t2, a0, 2047
	lui	a0, 244
	lui	t0, 524288
	addi	t3, a0, 576
	addiw	t0, t0, -1
.LBB245_12:                             # =>This Inner Loop Header: Depth=1
	ld	a0, 89(t2)
	fence	r, rw
	beqz	a0, .LBB245_14
# %bb.13:                               #   in Loop: Header=BB245_12 Depth=1
	li	a1, 1
	li	a7, 98
	mv	a2, t0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a7, 124
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a0, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	addiw	t3, t3, -1
	bnez	t3, .LBB245_12
.LBB245_14:
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (a6)
	bne	a0, t1, .LBB245_27
# %bb.15:
	ld	t0, 56(a6)
	beqz	t0, .LBB245_19
# %bb.16:
	ld	a0, 48(t0)
	beqz	a0, .LBB245_18
# %bb.17:
	ld	a1, 56(t0)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(t0)
.LBB245_18:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, t0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 56(a6)
.LBB245_19:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s1)
	beqz	a1, .LBB245_24
# %bb.20:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB245_22
.LBB245_21:                             #   in Loop: Header=BB245_22 Depth=1
	#APP
	#NO_APP
.LBB245_22:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB245_21
# %bb.23:                               #   in Loop: Header=BB245_22 Depth=1
	amoswap.w.aq	a2, a0, (s1)
	bnez	a2, .LBB245_22
.LBB245_24:
	mv	a0, a6
	call	rt_free_core
	li	a0, 0
	mv	a2, s1
.LBB245_25:
	fence	rw, w
	sw	zero, 0(a2)
.LBB245_26:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB245_27:
	li	a0, 0
	j	.LBB245_26
.Lfunc_end245:
	.size	lang_rt_task_cancel, .Lfunc_end245-lang_rt_task_cancel
                                        # -- End function
	.globl	lang_rt_task_yield              # -- Begin function lang_rt_task_yield
	.p2align	2
	.type	lang_rt_task_yield,@function
lang_rt_task_yield:                     # @lang_rt_task_yield
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a7, 124
	li	a1, 0
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a0, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, 0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end246:
	.size	lang_rt_task_yield, .Lfunc_end246-lang_rt_task_yield
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_task_cancelled
.LCPI247_0:
	.quad	6071769643989598209             # 0x5443425254000001
.LCPI247_1:
	.quad	6071225355635523586             # 0x5441534b52000002
	.text
	.globl	lang_rt_task_cancelled
	.p2align	2
	.type	lang_rt_task_cancelled,@function
lang_rt_task_cancelled:                 # @lang_rt_task_cancelled
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB247_3
# %bb.1:
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	ld	a1, 8(a0)
	bnez	a1, .LBB247_3
# %bb.2:
	lui	a0, %hi(.LCPI247_0)
	ld	a1, %lo(.LCPI247_0)(a0)
	lui	a0, %hi(rt_main_tcb)
	addi	a0, a0, %lo(rt_main_tcb)
	li	a2, 1
	sd	a2, 0(a0)
	sd	a1, 8(a0)
.LBB247_3:
	addi	a1, a0, 2047
	ld	a1, 97(a1)
	beqz	a1, .LBB247_5
# %bb.4:
	mv	a0, a1
.LBB247_5:
	lui	a2, %hi(.LCPI247_0)
	ld	a1, 8(a0)
	ld	a2, %lo(.LCPI247_0)(a2)
	beq	a1, a2, .LBB247_7
# %bb.6:
	lui	a2, %hi(.LCPI247_1)
	ld	a2, %lo(.LCPI247_1)(a2)
	bne	a1, a2, .LBB247_8
.LBB247_7:
	lw	a0, 16(a0)
	snez	a0, a0
	j	.LBB247_9
.LBB247_8:
	li	a0, 0
.LBB247_9:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end247:
	.size	lang_rt_task_cancelled, .Lfunc_end247-lang_rt_task_cancelled
                                        # -- End function
	.globl	lang_rt_task_scheduler_init     # -- Begin function lang_rt_task_scheduler_init
	.p2align	2
	.type	lang_rt_task_scheduler_init,@function
lang_rt_task_scheduler_init:            # @lang_rt_task_scheduler_init
# %bb.0:
	bnez	a0, .LBB248_2
# %bb.1:
	li	a0, 4
.LBB248_2:
	addi	a1, a0, -65
	li	a2, -64
	bgeu	a1, a2, .LBB248_4
# %bb.3:
	li	a0, -22
	ret
.LBB248_4:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	addi	a2, a1, 4
	li	a3, 1
	amoswap.w.aq	a4, a3, (a2)
	beqz	a4, .LBB248_9
# %bb.5:
	lui	a4, %hi(.L_MergedGlobals)
	j	.LBB248_7
.LBB248_6:                              #   in Loop: Header=BB248_7 Depth=1
	#APP
	#NO_APP
.LBB248_7:                              # =>This Inner Loop Header: Depth=1
	lw	a5, %lo(.L_MergedGlobals+4)(a4)
	bnez	a5, .LBB248_6
# %bb.8:                                #   in Loop: Header=BB248_7 Depth=1
	amoswap.w.aq	a5, a3, (a2)
	bnez	a5, .LBB248_7
.LBB248_9:
	lw	a2, 8(a1)
	bnez	a2, .LBB248_12
# %bb.10:
	lw	a2, 12(a1)
	bnez	a2, .LBB248_12
# %bb.11:
	lw	a2, 16(a1)
	beqz	a2, .LBB248_14
.LBB248_12:
	fence	rw, w
	lui	a0, %hi(.L_MergedGlobals)
	sw	zero, %lo(.L_MergedGlobals+4)(a0)
	li	a0, -16
.LBB248_13:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.LBB248_14:
	sd	a0, 128(a1)
	lw	a0, 8(a1)
	bnez	a0, .LBB248_16
# %bb.15:
	li	a0, 1
	sw	a0, 8(a1)
	sw	zero, 12(a1)
	sw	zero, 16(a1)
	sd	zero, 136(a1)
	sd	zero, 144(a1)
	sd	zero, 152(a1)
	sd	zero, 160(a1)
	sd	zero, 168(a1)
	lw	a0, 20(a1)
	addi	a0, a0, 1
	sw	a0, 20(a1)
.LBB248_16:
	fence	rw, w
	sw	zero, 4(a1)
	addi	a0, a1, 28
	li	a1, 1
	amoadd.w.aqrl	zero, a1, (a0)
	lui	a2, 524288
	addiw	a2, a2, -1
	li	a1, 1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	a0, 0
	j	.LBB248_13
.Lfunc_end248:
	.size	lang_rt_task_scheduler_init, .Lfunc_end248-lang_rt_task_scheduler_init
                                        # -- End function
	.globl	lang_rt_task_scheduler_workers  # -- Begin function lang_rt_task_scheduler_workers
	.p2align	2
	.type	lang_rt_task_scheduler_workers,@function
lang_rt_task_scheduler_workers:         # @lang_rt_task_scheduler_workers
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a0, %hi(.L_MergedGlobals+128)
	ld	a0, %lo(.L_MergedGlobals+128)(a0)
	bnez	a0, .LBB249_2
# %bb.1:
	li	a0, 4
.LBB249_2:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end249:
	.size	lang_rt_task_scheduler_workers, .Lfunc_end249-lang_rt_task_scheduler_workers
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function lang_rt_task_scheduler_shutdown
.LCPI250_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.globl	lang_rt_task_scheduler_shutdown
	.p2align	2
	.type	lang_rt_task_scheduler_shutdown,@function
lang_rt_task_scheduler_shutdown:        # @lang_rt_task_scheduler_shutdown
# %bb.0:
	addi	sp, sp, -144
	sd	ra, 136(sp)                     # 8-byte Folded Spill
	sd	s0, 128(sp)                     # 8-byte Folded Spill
	sd	s1, 120(sp)                     # 8-byte Folded Spill
	sd	s2, 112(sp)                     # 8-byte Folded Spill
	sd	s3, 104(sp)                     # 8-byte Folded Spill
	sd	s4, 96(sp)                      # 8-byte Folded Spill
	sd	s5, 88(sp)                      # 8-byte Folded Spill
	sd	s6, 80(sp)                      # 8-byte Folded Spill
	sd	s7, 72(sp)                      # 8-byte Folded Spill
	sd	s8, 64(sp)                      # 8-byte Folded Spill
	sd	s9, 56(sp)                      # 8-byte Folded Spill
	sd	s10, 48(sp)                     # 8-byte Folded Spill
	sd	s11, 40(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 144
	#APP
	mv	a1, tp
	#NO_APP
	mv	s1, a0
	bnez	a1, .LBB250_3
# %bb.1:
	lui	a1, %hi(rt_main_tcb)
	addi	a1, a1, %lo(rt_main_tcb)
	ld	a0, 8(a1)
	bnez	a0, .LBB250_3
# %bb.2:
	lui	a0, %hi(.LCPI250_0)
	ld	a0, %lo(.LCPI250_0)(a0)
	li	a2, 1
	sd	a2, 0(a1)
	sd	a0, 8(a1)
.LBB250_3:
	addi	a0, a1, 2047
	ld	a0, 97(a0)
	beqz	a0, .LBB250_5
# %bb.4:
	li	s7, -35
	j	.LBB250_40
.LBB250_5:
	bltz	s1, .LBB250_9
# %bb.6:
	sd	zero, 24(sp)
	sd	zero, 32(sp)
	addi	a1, sp, 24
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB250_8
# %bb.7:
	ld	a0, 24(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 32(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB250_8:
	add	a0, s1, a0
	sltu	a1, a0, s1
	neg	a1, a1
	or	s3, a1, a0
	li	s2, 1
	j	.LBB250_10
.LBB250_9:
	li	s2, 0
	li	s3, -1
.LBB250_10:
	lui	s8, %hi(.L_MergedGlobals)
	addi	s8, s8, %lo(.L_MergedGlobals)
	addi	s9, s8, 4
	li	a0, 1
	amoswap.w.aq	a1, a0, (s9)
	beqz	a1, .LBB250_15
# %bb.11:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB250_13
.LBB250_12:                             #   in Loop: Header=BB250_13 Depth=1
	#APP
	#NO_APP
.LBB250_13:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals+4)(a1)
	bnez	a2, .LBB250_12
# %bb.14:                               #   in Loop: Header=BB250_13 Depth=1
	amoswap.w.aq	a2, a0, (s9)
	bnez	a2, .LBB250_13
.LBB250_15:
	lw	a0, 8(s8)
	bnez	a0, .LBB250_17
# %bb.16:
	lw	a0, 12(s8)
	beqz	a0, .LBB250_38
.LBB250_17:
	lw	a0, 16(s8)
	beqz	a0, .LBB250_19
# %bb.18:
	fence	rw, w
	lui	a0, %hi(.L_MergedGlobals)
	sw	zero, %lo(.L_MergedGlobals+4)(a0)
	li	s7, -16
	j	.LBB250_40
.LBB250_19:
	lui	a0, 244141
	li	s10, 1
	sw	s10, 12(s8)
	sw	s10, 16(s8)
	addi	s11, a0, -1536
	lw	zero, 20(s8)
	fence	rw, w
	sw	zero, 4(s8)
	addi	s5, s8, 20
	li	s6, -110
	addi	a0, s8, 28
	sd	a0, 8(sp)                       # 8-byte Folded Spill
	lui	a0, 524288
	addiw	a0, a0, -1
	sd	a0, 16(sp)                      # 8-byte Folded Spill
	lui	s4, %hi(.L_MergedGlobals)
                                        # implicit-def: $x23
	j	.LBB250_23
.LBB250_20:                             #   in Loop: Header=BB250_23 Depth=1
	ld	a1, 136(s8)
	beqz	a1, .LBB250_36
# %bb.21:                               #   in Loop: Header=BB250_23 Depth=1
	sw	zero, 12(s8)
	sw	zero, 16(s8)
	fence	rw, w
	sw	zero, 4(s8)
	li	s7, -110
.LBB250_22:                             #   in Loop: Header=BB250_23 Depth=1
	beq	a0, s6, .LBB250_40
.LBB250_23:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB250_35 Depth 2
                                        #     Child Loop BB250_31 Depth 2
                                        #       Child Loop BB250_33 Depth 3
	amoswap.w.aq	a0, s10, (s9)
	bnez	a0, .LBB250_35
# %bb.24:                               #   in Loop: Header=BB250_23 Depth=1
	ld	a0, 136(s8)
	beqz	a0, .LBB250_39
# %bb.25:                               #   in Loop: Header=BB250_23 Depth=1
	beqz	s1, .LBB250_37
# %bb.26:                               #   in Loop: Header=BB250_23 Depth=1
	bltz	s1, .LBB250_30
# %bb.27:                               #   in Loop: Header=BB250_23 Depth=1
	sd	zero, 24(sp)
	sd	zero, 32(sp)
	addi	a1, sp, 24
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB250_29
# %bb.28:                               #   in Loop: Header=BB250_23 Depth=1
	ld	a0, 24(sp)
	ld	a1, 32(sp)
	mul	a0, a0, s11
	add	a0, a0, a1
.LBB250_29:                             #   in Loop: Header=BB250_23 Depth=1
	bgeu	a0, s3, .LBB250_37
.LBB250_30:                             #   in Loop: Header=BB250_23 Depth=1
	lw	a1, 20(s8)
	fence	rw, w
	sw	zero, 4(s8)
	mv	a0, s5
	mv	a2, s2
	mv	a3, s3
	li	a4, 0
	call	rt_wait_word_until
	bne	a0, s6, .LBB250_22
.LBB250_31:                             #   Parent Loop BB250_23 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB250_33 Depth 3
	amoswap.w.aq	a1, s10, (s9)
	bnez	a1, .LBB250_33
	j	.LBB250_20
.LBB250_32:                             #   in Loop: Header=BB250_33 Depth=3
	#APP
	#NO_APP
.LBB250_33:                             #   Parent Loop BB250_23 Depth=1
                                        #     Parent Loop BB250_31 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a1, %lo(.L_MergedGlobals+4)(s4)
	bnez	a1, .LBB250_32
	j	.LBB250_31
.LBB250_34:                             #   in Loop: Header=BB250_35 Depth=2
	#APP
	#NO_APP
.LBB250_35:                             #   Parent Loop BB250_23 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a0, %lo(.L_MergedGlobals+4)(s4)
	bnez	a0, .LBB250_34
	j	.LBB250_23
.LBB250_36:                             #   in Loop: Header=BB250_23 Depth=1
	sw	zero, 8(s8)
	sw	zero, 12(s8)
	sw	zero, 16(s8)
	lw	a1, 20(s8)
	addi	a1, a1, 1
	sw	a1, 20(s8)
	fence	rw, w
	sw	zero, 4(s8)
	addi	a5, s8, 28
	amoadd.w.aqrl	zero, s10, (a5)
	li	a1, 1
	li	a7, 98
	ld	a2, 16(sp)                      # 8-byte Folded Reload
	li	a3, 0
	li	a4, 0
	mv	a6, a0
	mv	a0, a5
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, a6
	li	s7, 0
	j	.LBB250_22
.LBB250_37:
	sw	zero, 12(s8)
	sw	zero, 16(s8)
	fence	rw, w
	sw	zero, 4(s8)
	li	s7, -110
	j	.LBB250_40
.LBB250_38:
	li	s7, 0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals+4)(a0)
	j	.LBB250_40
.LBB250_39:
	sw	zero, 8(s8)
	sw	zero, 12(s8)
	sw	zero, 16(s8)
	sd	zero, 144(s8)
	sd	zero, 152(s8)
	lw	a0, 20(s8)
	addi	a0, a0, 1
	sw	a0, 20(s8)
	fence	rw, w
	sw	zero, 4(s8)
	li	a1, 1
	ld	a0, 8(sp)                       # 8-byte Folded Reload
	amoadd.w.aqrl	zero, a1, (a0)
	lui	a2, 524288
	addiw	a2, a2, -1
	li	a1, 1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	li	s7, 0
.LBB250_40:
	mv	a0, s7
	ld	ra, 136(sp)                     # 8-byte Folded Reload
	ld	s0, 128(sp)                     # 8-byte Folded Reload
	ld	s1, 120(sp)                     # 8-byte Folded Reload
	ld	s2, 112(sp)                     # 8-byte Folded Reload
	ld	s3, 104(sp)                     # 8-byte Folded Reload
	ld	s4, 96(sp)                      # 8-byte Folded Reload
	ld	s5, 88(sp)                      # 8-byte Folded Reload
	ld	s6, 80(sp)                      # 8-byte Folded Reload
	ld	s7, 72(sp)                      # 8-byte Folded Reload
	ld	s8, 64(sp)                      # 8-byte Folded Reload
	ld	s9, 56(sp)                      # 8-byte Folded Reload
	ld	s10, 48(sp)                     # 8-byte Folded Reload
	ld	s11, 40(sp)                     # 8-byte Folded Reload
	addi	sp, sp, 144
	ret
.Lfunc_end250:
	.size	lang_rt_task_scheduler_shutdown, .Lfunc_end250-lang_rt_task_scheduler_shutdown
                                        # -- End function
	.globl	lang_rt_task_scheduler_stats    # -- Begin function lang_rt_task_scheduler_stats
	.p2align	2
	.type	lang_rt_task_scheduler_stats,@function
lang_rt_task_scheduler_stats:           # @lang_rt_task_scheduler_stats
# %bb.0:
	seqz	a2, a0
	sltiu	a1, a1, 96
	or	a1, a2, a1
	beqz	a1, .LBB251_2
# %bb.1:
	li	a0, -22
	ret
.LBB251_2:
	lui	a2, %hi(.L_MergedGlobals)
	addi	a2, a2, %lo(.L_MergedGlobals)
	addi	a1, a2, 4
	li	a3, 1
	amoswap.w.aq	a4, a3, (a1)
	beqz	a4, .LBB251_8
# %bb.3:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a4, %hi(.L_MergedGlobals)
	j	.LBB251_5
.LBB251_4:                              #   in Loop: Header=BB251_5 Depth=1
	#APP
	#NO_APP
.LBB251_5:                              # =>This Inner Loop Header: Depth=1
	lw	a5, %lo(.L_MergedGlobals+4)(a4)
	bnez	a5, .LBB251_4
# %bb.6:                                #   in Loop: Header=BB251_5 Depth=1
	amoswap.w.aq	a5, a3, (a1)
	bnez	a5, .LBB251_5
# %bb.7:
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB251_8:
	ld	a3, 128(a2)
	bnez	a3, .LBB251_10
# %bb.9:
	li	a3, 4
.LBB251_10:
	lw	a4, 8(a2)
	ld	a5, 144(a2)
	ld	a6, 152(a2)
	ld	a7, 160(a2)
	ld	t0, 168(a2)
	seqz	a4, a4
	fence	rw, w
	addi	a4, a4, -1
	sw	zero, 4(a2)
	and	a4, a4, a3
	sd	a3, 0(a0)
	sd	a4, 8(a0)
	sd	zero, 16(a0)
	sd	a5, 24(a0)
	sd	a6, 32(a0)
	sd	a7, 40(a0)
	sd	t0, 48(a0)
	sd	zero, 56(a0)
	sd	zero, 64(a0)
	sd	zero, 72(a0)
	ld	a2, 176(a2)
	sd	a2, 80(a0)
	sd	zero, 88(a0)
	li	a0, 0
	ret
.Lfunc_end251:
	.size	lang_rt_task_scheduler_stats, .Lfunc_end251-lang_rt_task_scheduler_stats
                                        # -- End function
	.globl	lang_rt_timer_create            # -- Begin function lang_rt_timer_create
	.p2align	2
	.type	lang_rt_timer_create,@function
lang_rt_timer_create:                   # @lang_rt_timer_create
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a2, 0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_timer_create_common
.Lfunc_end252:
	.size	lang_rt_timer_create, .Lfunc_end252-lang_rt_timer_create
                                        # -- End function
	.p2align	2                               # -- Begin function rt_timer_create_common
	.type	rt_timer_create_common,@function
rt_timer_create_common:                 # @rt_timer_create_common
# %bb.0:
	beqz	a0, .LBB253_16
# %bb.1:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	sd	s1, 40(sp)                      # 8-byte Folded Spill
	sd	s2, 32(sp)                      # 8-byte Folded Spill
	sd	s3, 24(sp)                      # 8-byte Folded Spill
	sd	s4, 16(sp)                      # 8-byte Folded Spill
	sd	s5, 8(sp)                       # 8-byte Folded Spill
	sd	s6, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 64
	mv	s2, a2
	mv	s3, a0
	mv	s4, a1
	lui	s5, %hi(.L_MergedGlobals)
	addi	s5, s5, %lo(.L_MergedGlobals)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s5)
	beqz	a1, .LBB253_6
# %bb.2:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB253_4
.LBB253_3:                              #   in Loop: Header=BB253_4 Depth=1
	#APP
	#NO_APP
.LBB253_4:                              # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB253_3
# %bb.5:                                #   in Loop: Header=BB253_4 Depth=1
	amoswap.w.aq	a2, a0, (s5)
	bnez	a2, .LBB253_4
.LBB253_6:
	li	a0, 80
	call	rt_alloc_core
	mv	s1, a0
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	beqz	s1, .LBB253_17
# %bb.7:
	addi	a0, s1, 80
	mv	a1, s1
.LBB253_8:                              # =>This Inner Loop Header: Depth=1
	sb	zero, 0(a1)
	addi	a1, a1, 1
	bne	a1, a0, .LBB253_8
# %bb.9:
	li	s6, 1
	sd	s6, 0(s1)
	sd	s3, 40(s1)
	sd	s4, 48(s1)
	sd	s2, 56(s1)
	sw	zero, 12(s1)
	addi	a0, s5, 448
	mv	a1, s1
	call	rt_table_insert
	bltz	a0, .LBB253_18
# %bb.10:
	addi	a1, s5, 32
	amoswap.w.aq	a2, s6, (a1)
	beqz	a2, .LBB253_15
# %bb.11:
	li	a2, 1
	j	.LBB253_13
.LBB253_12:                             #   in Loop: Header=BB253_13 Depth=1
	#APP
	#NO_APP
.LBB253_13:                             # =>This Inner Loop Header: Depth=1
	lw	a3, 32(s5)
	bnez	a3, .LBB253_12
# %bb.14:                               #   in Loop: Header=BB253_13 Depth=1
	amoswap.w.aq	a3, a2, (a1)
	bnez	a3, .LBB253_13
.LBB253_15:
	ld	a2, 208(s5)
	sd	a2, 72(s1)
	sd	s1, 208(s5)
	mv	s5, a1
	j	.LBB253_24
.LBB253_16:
	li	a0, -22
	ret
.LBB253_17:
	li	a0, -12
	j	.LBB253_25
.LBB253_18:
	amoswap.w.aq	a1, s6, (s5)
	beqz	a1, .LBB253_23
# %bb.19:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB253_21
.LBB253_20:                             #   in Loop: Header=BB253_21 Depth=1
	#APP
	#NO_APP
.LBB253_21:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB253_20
# %bb.22:                               #   in Loop: Header=BB253_21 Depth=1
	amoswap.w.aq	a3, a2, (s5)
	bnez	a3, .LBB253_21
.LBB253_23:
	mv	s2, a0
	mv	a0, s1
	call	rt_free_core
	mv	a0, s2
.LBB253_24:
	fence	rw, w
	sw	zero, 0(s5)
.LBB253_25:
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	ld	s1, 40(sp)                      # 8-byte Folded Reload
	ld	s2, 32(sp)                      # 8-byte Folded Reload
	ld	s3, 24(sp)                      # 8-byte Folded Reload
	ld	s4, 16(sp)                      # 8-byte Folded Reload
	ld	s5, 8(sp)                       # 8-byte Folded Reload
	ld	s6, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 64
	ret
.Lfunc_end253:
	.size	rt_timer_create_common, .Lfunc_end253-rt_timer_create_common
                                        # -- End function
	.globl	lang_rt_timer_create_owned      # -- Begin function lang_rt_timer_create_owned
	.p2align	2
	.type	lang_rt_timer_create_owned,@function
lang_rt_timer_create_owned:             # @lang_rt_timer_create_owned
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_timer_create_common
.Lfunc_end254:
	.size	lang_rt_timer_create_owned, .Lfunc_end254-lang_rt_timer_create_owned
                                        # -- End function
	.globl	lang_rt_timer_arm               # -- Begin function lang_rt_timer_arm
	.p2align	2
	.type	lang_rt_timer_arm,@function
lang_rt_timer_arm:                      # @lang_rt_timer_arm
# %bb.0:
	mv	a3, a0
	srli	a0, a0, 51
	srli	a2, a1, 63
	snez	a0, a0
	or	a2, a0, a2
	li	a0, -22
	bnez	a2, .LBB255_11
# %bb.1:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	sd	s1, 40(sp)                      # 8-byte Folded Spill
	sd	s2, 32(sp)                      # 8-byte Folded Spill
	sd	s3, 24(sp)                      # 8-byte Folded Spill
	sd	s4, 16(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 64
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	a2, s2, 448
	li	a4, 1
.LBB255_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB255_4 Depth 2
	amoswap.w.aq	a5, a4, (a2)
	bnez	a5, .LBB255_4
	j	.LBB255_5
.LBB255_3:                              #   in Loop: Header=BB255_4 Depth=2
	#APP
	#NO_APP
.LBB255_4:                              #   Parent Loop BB255_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a5, 448(s2)
	bnez	a5, .LBB255_3
	j	.LBB255_2
.LBB255_5:
	ld	a2, 456(s2)
	beqz	a2, .LBB255_9
# %bb.6:
	slli	a4, a3, 52
	ld	a5, 464(s2)
	srli	a6, a3, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB255_9
# %bb.7:
	slli	a4, a4, 4
	add	a4, a2, a4
	ld	a2, 0(a4)
	beqz	a2, .LBB255_9
# %bb.8:
	ld	a4, 8(a4)
	srli	a3, a3, 12
	xor	a3, a4, a3
	slli	a3, a3, 33
	beqz	a3, .LBB255_12
.LBB255_9:
	fence	rw, w
	sw	zero, 448(s2)
.LBB255_10:
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	ld	s1, 40(sp)                      # 8-byte Folded Reload
	ld	s2, 32(sp)                      # 8-byte Folded Reload
	ld	s3, 24(sp)                      # 8-byte Folded Reload
	ld	s4, 16(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 64
.LBB255_11:
	ret
.LBB255_12:
	li	a0, 1
	amoadd.d	zero, a0, (a2)
	fence	rw, w
	sw	zero, 448(s2)
	addi	a3, s2, 4
	amoswap.w.aq	a4, a0, (a3)
	beqz	a4, .LBB255_17
# %bb.13:
	lui	a4, %hi(.L_MergedGlobals)
	j	.LBB255_15
.LBB255_14:                             #   in Loop: Header=BB255_15 Depth=1
	#APP
	#NO_APP
.LBB255_15:                             # =>This Inner Loop Header: Depth=1
	lw	a5, %lo(.L_MergedGlobals+4)(a4)
	bnez	a5, .LBB255_14
# %bb.16:                               #   in Loop: Header=BB255_15 Depth=1
	amoswap.w.aq	a5, a0, (a3)
	bnez	a5, .LBB255_15
.LBB255_17:
	lw	a0, 12(s2)
	bnez	a0, .LBB255_19
# %bb.18:
	lw	a0, 16(s2)
	beqz	a0, .LBB255_27
.LBB255_19:
	fence	rw, w
	lui	a0, %hi(.L_MergedGlobals)
	sw	zero, %lo(.L_MergedGlobals+4)(a0)
	li	a0, -1
	amoadd.d.aqrl	a3, a0, (a2)
	li	a1, 1
	li	a0, -16
	bne	a3, a1, .LBB255_10
# %bb.20:
	amoswap.w.aq	a0, a1, (s2)
	beqz	a0, .LBB255_25
# %bb.21:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB255_23
.LBB255_22:                             #   in Loop: Header=BB255_23 Depth=1
	#APP
	#NO_APP
.LBB255_23:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a0)
	bnez	a3, .LBB255_22
# %bb.24:                               #   in Loop: Header=BB255_23 Depth=1
	amoswap.w.aq	a3, a1, (s2)
	bnez	a3, .LBB255_23
.LBB255_25:
	mv	a0, a2
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
.LBB255_26:
	li	a0, -16
	j	.LBB255_10
.LBB255_27:
	lw	a0, 8(s2)
	bnez	a0, .LBB255_29
# %bb.28:
	li	a0, 1
	sw	a0, 8(s2)
	sw	zero, 12(s2)
	sw	zero, 16(s2)
	sd	zero, 136(s2)
	sd	zero, 144(s2)
	sd	zero, 152(s2)
	sd	zero, 160(s2)
	sd	zero, 168(s2)
	lw	a0, 20(s2)
	addi	a0, a0, 1
	sw	a0, 20(s2)
.LBB255_29:
	fence	rw, w
	sw	zero, 4(s2)
	ld	a0, 216(s2)
	mv	s3, a2
	bnez	a0, .LBB255_36
# %bb.30:
	addi	a0, s2, 36
	li	a2, 1
.LBB255_31:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB255_33 Depth 2
	amoswap.w.aq	a3, a2, (a0)
	bnez	a3, .LBB255_33
	j	.LBB255_34
.LBB255_32:                             #   in Loop: Header=BB255_33 Depth=2
	#APP
	#NO_APP
.LBB255_33:                             #   Parent Loop BB255_31 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 36(s2)
	bnez	a3, .LBB255_32
	j	.LBB255_31
.LBB255_34:
	ld	a0, 216(s2)
	beqz	a0, .LBB255_51
# %bb.35:
	fence	rw, w
	sw	zero, 36(s2)
.LBB255_36:
	mv	a6, a1
	sd	zero, 0(sp)
	sd	zero, 8(sp)
	mv	a1, sp
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB255_45
# %bb.37:
	ld	a0, 0(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 8(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
	mv	a1, s3
	bltz	a0, .LBB255_46
# %bb.38:
	addi	a2, a1, 8
	li	a3, 1
.LBB255_39:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB255_41 Depth 2
	amoswap.w.aq	a4, a3, (a2)
	bnez	a4, .LBB255_41
	j	.LBB255_42
.LBB255_40:                             #   in Loop: Header=BB255_41 Depth=2
	#APP
	#NO_APP
.LBB255_41:                             #   Parent Loop BB255_39 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 8(a1)
	bnez	a4, .LBB255_40
	j	.LBB255_39
.LBB255_42:
	lw	a2, 12(a1)
	li	a3, 2
	bne	a2, a3, .LBB255_48
# %bb.43:
	fence	rw, w
	sw	zero, 8(a1)
	li	a0, -1
	amoadd.d.aqrl	a2, a0, (a1)
	li	a3, 1
	li	a0, -16
	bne	a2, a3, .LBB255_10
# %bb.44:
	mv	a0, a1
	call	rt_timer_free
	j	.LBB255_26
.LBB255_45:
	mv	a1, s3
.LBB255_46:
	li	a2, -1
	amoadd.d.aqrl	a2, a2, (a1)
	li	a3, 1
	bne	a2, a3, .LBB255_10
.LBB255_47:
	mv	s1, a0
	mv	a0, a1
	call	rt_timer_free
	mv	a0, s1
	j	.LBB255_10
.LBB255_48:
	lw	a2, 12(a1)
	li	a3, 3
	bne	a2, a3, .LBB255_54
# %bb.49:
	fence	rw, w
	sw	zero, 8(a1)
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (a1)
	li	a2, 1
	bne	a0, a2, .LBB255_59
# %bb.50:
	mv	a0, a1
	call	rt_timer_free
	li	a0, -22
	j	.LBB255_10
.LBB255_51:
	mv	s4, a1
	lui	a0, %hi(rt_timer_mgr_entry)
	addi	a0, a0, %lo(rt_timer_mgr_entry)
	li	a1, 0
	call	rt_tcb_alloc
	beqz	a0, .LBB255_58
# %bb.52:
	mv	s1, a0
	ld	a1, 64(a0)
	ld	a0, 72(a0)
	add	a1, a0, a1
	addi	a4, s1, 20
	lui	a0, 721
	addi	a0, a0, -256
	li	a2, 0
	mv	a3, s1
	mv	a5, s1
	call	rt_clone_thread
	bltz	a0, .LBB255_60
# %bb.53:
	sd	s1, 216(s2)
	fence	rw, w
	sw	zero, 36(s2)
	addi	a0, s2, 28
	li	a1, 1
	amoadd.w.aqrl	zero, a1, (a0)
	lui	a2, 524288
	addiw	a2, a2, -1
	li	a1, 1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a1, s4
	j	.LBB255_36
.LBB255_54:
	lw	a2, 12(a1)
	add	a6, a0, a6
	bnez	a2, .LBB255_56
# %bb.55:
	li	a0, 1
	sw	a0, 12(a1)
	addi	a2, s2, 176
	amoadd.d	zero, a0, (a2)
.LBB255_56:
	li	a3, 0
	li	a4, 0
	li	a5, 0
	ld	a2, 32(a1)
	addi	a0, s2, 28
	li	t0, 1
	lui	a7, 524288
	addi	a2, a2, 1
	sd	a6, 24(a1)
	sd	a2, 32(a1)
	fence	rw, w
	sw	zero, 8(a1)
	addiw	a2, a7, -1
	amoadd.w.aqrl	zero, t0, (a0)
	li	a1, 1
	li	a7, 98
	#APP
	ecall
	#NO_APP
	li	a0, -1
	amoadd.d.aqrl	a2, a0, (s3)
	li	a0, 0
	bne	a2, t0, .LBB255_10
# %bb.57:
	mv	a0, s3
	call	rt_timer_free
	li	a0, 0
	j	.LBB255_10
.LBB255_58:
	li	a0, -12
	j	.LBB255_63
.LBB255_59:
	li	a0, -22
	j	.LBB255_10
.LBB255_60:
	mv	a6, a0
	ld	a0, 48(s1)
	beqz	a0, .LBB255_62
# %bb.61:
	ld	a1, 56(s1)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(s1)
.LBB255_62:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a0, a6
.LBB255_63:
	fence	rw, w
	sw	zero, 36(s2)
	li	a2, -1
	amoadd.d.aqrl	a2, a2, (s3)
	li	a3, 1
	bne	a2, a3, .LBB255_10
# %bb.64:
	mv	a1, s3
	j	.LBB255_47
.Lfunc_end255:
	.size	lang_rt_timer_arm, .Lfunc_end255-lang_rt_timer_arm
                                        # -- End function
	.p2align	2                               # -- Begin function rt_timer_free
	.type	rt_timer_free,@function
rt_timer_free:                          # @rt_timer_free
# %bb.0:
	beqz	a0, .LBB256_7
# %bb.1:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	a1, %hi(.L_MergedGlobals)
	addi	a1, a1, %lo(.L_MergedGlobals)
	li	a2, 1
	amoswap.w.aq	a3, a2, (a1)
	beqz	a3, .LBB256_6
# %bb.2:
	lui	a3, %hi(.L_MergedGlobals)
	j	.LBB256_4
.LBB256_3:                              #   in Loop: Header=BB256_4 Depth=1
	#APP
	#NO_APP
.LBB256_4:                              # =>This Inner Loop Header: Depth=1
	lw	a4, %lo(.L_MergedGlobals)(a3)
	bnez	a4, .LBB256_3
# %bb.5:                                #   in Loop: Header=BB256_4 Depth=1
	amoswap.w.aq	a4, a2, (a1)
	bnez	a4, .LBB256_4
.LBB256_6:
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
.LBB256_7:
	ret
.Lfunc_end256:
	.size	rt_timer_free, .Lfunc_end256-rt_timer_free
                                        # -- End function
	.globl	lang_rt_timer_cancel            # -- Begin function lang_rt_timer_cancel
	.p2align	2
	.type	lang_rt_timer_cancel,@function
lang_rt_timer_cancel:                   # @lang_rt_timer_cancel
# %bb.0:
	mv	a1, a0
	srli	a0, a0, 51
	bnez	a0, .LBB257_5
# %bb.1:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	sd	s2, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	lui	s1, %hi(.L_MergedGlobals)
	addi	s1, s1, %lo(.L_MergedGlobals)
	addi	a2, s1, 448
	li	a0, 1
.LBB257_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB257_4 Depth 2
	amoswap.w.aq	a3, a0, (a2)
	bnez	a3, .LBB257_4
	j	.LBB257_6
.LBB257_3:                              #   in Loop: Header=BB257_4 Depth=2
	#APP
	#NO_APP
.LBB257_4:                              #   Parent Loop BB257_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 448(s1)
	bnez	a3, .LBB257_3
	j	.LBB257_2
.LBB257_5:
	li	a0, -22
	ret
.LBB257_6:
	ld	a3, 456(s1)
	li	a0, -22
	beqz	a3, .LBB257_41
# %bb.7:
	slli	a4, a1, 52
	ld	a5, 464(s1)
	srli	a6, a1, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB257_41
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	a6, 0(a3)
	beqz	a6, .LBB257_41
# %bb.9:
	ld	a3, 8(a3)
	srli	a1, a1, 12
	xor	a1, a3, a1
	slli	a1, a1, 33
	bnez	a1, .LBB257_41
# %bb.10:
	li	a0, 1
	amoadd.d	zero, a0, (a6)
	fence	rw, w
	sw	zero, 448(s1)
	addi	a1, a6, 8
.LBB257_11:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB257_13 Depth 2
	amoswap.w.aq	a2, a0, (a1)
	bnez	a2, .LBB257_13
	j	.LBB257_14
.LBB257_12:                             #   in Loop: Header=BB257_13 Depth=2
	#APP
	#NO_APP
.LBB257_13:                             #   Parent Loop BB257_11 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a2, 8(a6)
	bnez	a2, .LBB257_12
	j	.LBB257_11
.LBB257_14:
	lw	a1, 12(a6)
	beq	a1, a0, .LBB257_31
# %bb.15:
	li	a0, 3
	beq	a1, a0, .LBB257_24
# %bb.16:
	li	a0, 2
	bne	a1, a0, .LBB257_32
# %bb.17:
	fence	rw, w
	sw	zero, 8(a6)
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (a6)
	li	a0, 1
	bne	a1, a0, .LBB257_45
# %bb.18:
	amoswap.w.aq	a0, a0, (s1)
	beqz	a0, .LBB257_23
# %bb.19:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB257_21
.LBB257_20:                             #   in Loop: Header=BB257_21 Depth=1
	#APP
	#NO_APP
.LBB257_21:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB257_20
# %bb.22:                               #   in Loop: Header=BB257_21 Depth=1
	amoswap.w.aq	a2, a1, (s1)
	bnez	a2, .LBB257_21
.LBB257_23:
	li	s2, -16
	j	.LBB257_40
.LBB257_24:
	fence	rw, w
	sw	zero, 8(a6)
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (a6)
	li	a0, 1
	bne	a1, a0, .LBB257_44
# %bb.25:
	amoswap.w.aq	a0, a0, (s1)
	beqz	a0, .LBB257_30
# %bb.26:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB257_28
.LBB257_27:                             #   in Loop: Header=BB257_28 Depth=1
	#APP
	#NO_APP
.LBB257_28:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB257_27
# %bb.29:                               #   in Loop: Header=BB257_28 Depth=1
	amoswap.w.aq	a2, a1, (s1)
	bnez	a2, .LBB257_28
.LBB257_30:
	li	s2, -22
	j	.LBB257_40
.LBB257_31:
	li	a3, 0
	li	a4, 0
	li	a5, 0
	sw	zero, 12(a6)
	lui	t0, %hi(.L_MergedGlobals)
	addi	t0, t0, %lo(.L_MergedGlobals)
	addi	a0, t0, 176
	li	a1, -1
	amoadd.d	zero, a1, (a0)
	ld	a7, 32(a6)
	addi	a0, a6, 12
	lui	a2, 524288
	li	t1, 1
	li	a1, 1
	addiw	a2, a2, -1
	addi	a7, a7, 1
	sd	a7, 32(a6)
	fence	rw, w
	sw	zero, 8(a6)
	li	a7, 98
	#APP
	ecall
	#NO_APP
	addi	a0, t0, 28
	amoadd.w.aqrl	zero, t1, (a0)
	li	a1, 1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	j	.LBB257_33
.LBB257_32:
	fence	rw, w
	sw	zero, 8(a6)
.LBB257_33:
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (a6)
	li	a1, 1
	bne	a0, a1, .LBB257_43
# %bb.34:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	amoswap.w.aq	a1, a1, (a0)
	beqz	a1, .LBB257_39
# %bb.35:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB257_37
.LBB257_36:                             #   in Loop: Header=BB257_37 Depth=1
	#APP
	#NO_APP
.LBB257_37:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB257_36
# %bb.38:                               #   in Loop: Header=BB257_37 Depth=1
	amoswap.w.aq	a3, a2, (a0)
	bnez	a3, .LBB257_37
.LBB257_39:
	li	s2, 0
.LBB257_40:
	mv	a0, a6
	call	rt_free_core
	mv	a2, s1
	mv	a0, s2
.LBB257_41:
	fence	rw, w
	sw	zero, 0(a2)
.LBB257_42:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	ld	s2, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.LBB257_43:
	li	a0, 0
	j	.LBB257_42
.LBB257_44:
	li	a0, -22
	j	.LBB257_42
.LBB257_45:
	li	a0, -16
	j	.LBB257_42
.Lfunc_end257:
	.size	lang_rt_timer_cancel, .Lfunc_end257-lang_rt_timer_cancel
                                        # -- End function
	.globl	lang_rt_timer_destroy           # -- Begin function lang_rt_timer_destroy
	.p2align	2
	.type	lang_rt_timer_destroy,@function
lang_rt_timer_destroy:                  # @lang_rt_timer_destroy
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a1, 0
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_timer_destroy_common
.Lfunc_end258:
	.size	lang_rt_timer_destroy, .Lfunc_end258-lang_rt_timer_destroy
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_timer_destroy_common
.LCPI259_0:
	.quad	6071769643989598209             # 0x5443425254000001
	.text
	.p2align	2
	.type	rt_timer_destroy_common,@function
rt_timer_destroy_common:                # @rt_timer_destroy_common
# %bb.0:
	addi	sp, sp, -96
	sd	ra, 88(sp)                      # 8-byte Folded Spill
	sd	s0, 80(sp)                      # 8-byte Folded Spill
	sd	s1, 72(sp)                      # 8-byte Folded Spill
	sd	s2, 64(sp)                      # 8-byte Folded Spill
	sd	s3, 56(sp)                      # 8-byte Folded Spill
	sd	s4, 48(sp)                      # 8-byte Folded Spill
	sd	s5, 40(sp)                      # 8-byte Folded Spill
	sd	s6, 32(sp)                      # 8-byte Folded Spill
	sd	s7, 24(sp)                      # 8-byte Folded Spill
	sd	s8, 16(sp)                      # 8-byte Folded Spill
	sd	s9, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 96
	srli	a2, a0, 51
	li	s1, -22
	bnez	a2, .LBB259_10
# %bb.1:
	lui	s3, %hi(.L_MergedGlobals)
	addi	s3, s3, %lo(.L_MergedGlobals)
	addi	t0, s3, 448
	li	a2, 1
.LBB259_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB259_4 Depth 2
	amoswap.w.aq	a3, a2, (t0)
	beqz	a3, .LBB259_5
# %bb.3:                                #   in Loop: Header=BB259_2 Depth=1
	lw	a3, 448(s3)
	beqz	a3, .LBB259_2
.LBB259_4:                              #   Parent Loop BB259_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	#APP
	#NO_APP
	lw	a3, 448(s3)
	bnez	a3, .LBB259_4
	j	.LBB259_2
.LBB259_5:
	ld	a2, 456(s3)
	beqz	a2, .LBB259_9
# %bb.6:
	slli	a3, a0, 52
	ld	a4, 464(s3)
	srli	a5, a0, 31
	lui	a6, 255
	and	a5, a5, a6
	srli	a3, a3, 52
	or	t1, a5, a3
	bgeu	t1, a4, .LBB259_9
# %bb.7:
	slli	t3, t1, 4
	add	a2, a2, t3
	ld	s2, 0(a2)
	beqz	s2, .LBB259_9
# %bb.8:
	ld	a2, 8(a2)
	srli	t2, a0, 12
	xor	a0, a2, t2
	slli	a0, a0, 33
	beqz	a0, .LBB259_11
.LBB259_9:
	fence	rw, w
	sw	zero, 448(s3)
.LBB259_10:
	mv	a0, s1
	ld	ra, 88(sp)                      # 8-byte Folded Reload
	ld	s0, 80(sp)                      # 8-byte Folded Reload
	ld	s1, 72(sp)                      # 8-byte Folded Reload
	ld	s2, 64(sp)                      # 8-byte Folded Reload
	ld	s3, 56(sp)                      # 8-byte Folded Reload
	ld	s4, 48(sp)                      # 8-byte Folded Reload
	ld	s5, 40(sp)                      # 8-byte Folded Reload
	ld	s6, 32(sp)                      # 8-byte Folded Reload
	ld	s7, 24(sp)                      # 8-byte Folded Reload
	ld	s8, 16(sp)                      # 8-byte Folded Reload
	ld	s9, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 96
	ret
.LBB259_11:
	li	t5, 1
	amoadd.d	zero, t5, (s2)
	fence	rw, w
	sw	zero, 448(s3)
	addi	t4, s2, 8
	beqz	a1, .LBB259_30
# %bb.12:
	lui	a0, %hi(.LCPI259_0)
	addi	a6, s2, 12
	ld	t6, %lo(.LCPI259_0)(a0)
	li	s4, 2
	lui	s5, %hi(rt_main_tcb)
	addi	s5, s5, %lo(rt_main_tcb)
	li	s6, 11
	lui	a0, 1
	li	s7, -110
	addi	s8, a0, -1919
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB259_14
.LBB259_13:                             #   in Loop: Header=BB259_14 Depth=1
	fence	rw, w
	sd	zero, 89(s9)
.LBB259_14:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB259_23 Depth 2
                                        #     Child Loop BB259_26 Depth 2
	amoswap.w.aq	a0, t5, (t4)
	bnez	a0, .LBB259_23
# %bb.15:                               #   in Loop: Header=BB259_14 Depth=1
	lw	a2, 0(a6)
	beqz	a2, .LBB259_29
# %bb.16:                               #   in Loop: Header=BB259_14 Depth=1
	fence	rw, w
	sw	zero, 8(s2)
	bltu	s4, a2, .LBB259_49
# %bb.17:                               #   in Loop: Header=BB259_14 Depth=1
	#APP
	mv	a0, tp
	#NO_APP
	bnez	a0, .LBB259_20
# %bb.18:                               #   in Loop: Header=BB259_14 Depth=1
	ld	a1, 8(s5)
	mv	a0, s5
	bnez	a1, .LBB259_20
# %bb.19:                               #   in Loop: Header=BB259_14 Depth=1
	sd	t5, 0(s5)
	sd	t6, 8(s5)
	mv	a0, s5
.LBB259_20:                             #   in Loop: Header=BB259_14 Depth=1
	lw	a1, 0(a6)
	fence	r, rw
	bne	a1, a2, .LBB259_14
# %bb.21:                               #   in Loop: Header=BB259_14 Depth=1
	addi	s9, a0, 2047
	j	.LBB259_26
.LBB259_22:                             #   in Loop: Header=BB259_23 Depth=2
	#APP
	#NO_APP
.LBB259_23:                             #   Parent Loop BB259_14 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a0, 8(s2)
	bnez	a0, .LBB259_22
	j	.LBB259_14
.LBB259_24:                             #   in Loop: Header=BB259_26 Depth=2
	srl	a1, s8, a1
	andi	a1, a1, 1
	beqz	a1, .LBB259_28
.LBB259_25:                             #   in Loop: Header=BB259_26 Depth=2
	lw	a0, 0(a6)
	fence	r, rw
	bne	a0, a2, .LBB259_14
.LBB259_26:                             #   Parent Loop BB259_14 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	fence	rw, w
	sd	a6, 89(s9)
	fence	rw, rw
	lw	a0, 0(a6)
	fence	r, rw
	bne	a0, a2, .LBB259_13
# %bb.27:                               #   in Loop: Header=BB259_26 Depth=2
	li	a1, 0
	mv	a0, a6
	#APP
	ecall
	#NO_APP
	addi	a1, a0, 11
	fence	rw, w
	sd	zero, 89(s9)
	bgeu	s6, a1, .LBB259_24
.LBB259_28:                             #   in Loop: Header=BB259_26 Depth=2
	beq	a0, s7, .LBB259_25
	j	.LBB259_14
.LBB259_29:
	fence	rw, w
	sw	zero, 8(s2)
.LBB259_30:
	amoswap.w.aq	a0, t5, (t4)
	beqz	a0, .LBB259_35
# %bb.31:
	li	a0, 1
	j	.LBB259_33
.LBB259_32:                             #   in Loop: Header=BB259_33 Depth=1
	#APP
	#NO_APP
.LBB259_33:                             # =>This Inner Loop Header: Depth=1
	lw	a1, 8(s2)
	bnez	a1, .LBB259_32
# %bb.34:                               #   in Loop: Header=BB259_33 Depth=1
	amoswap.w.aq	a1, a0, (t4)
	bnez	a1, .LBB259_33
.LBB259_35:
	lw	a1, 12(s2)
	addiw	a2, a1, -1
	li	a0, 1
	bltu	a0, a2, .LBB259_42
# %bb.36:
	fence	rw, w
	sw	zero, 8(s2)
	li	a1, -1
	amoadd.d.aqrl	a1, a1, (s2)
	li	s1, -16
	bne	a1, a0, .LBB259_10
# %bb.37:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s3)
	beqz	a1, .LBB259_55
# %bb.38:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB259_40
.LBB259_39:                             #   in Loop: Header=BB259_40 Depth=1
	#APP
	#NO_APP
.LBB259_40:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB259_39
# %bb.41:                               #   in Loop: Header=BB259_40 Depth=1
	amoswap.w.aq	a2, a0, (s3)
	bnez	a2, .LBB259_40
	j	.LBB259_55
.LBB259_42:
	li	a0, 3
	bne	a1, a0, .LBB259_57
# %bb.43:
	fence	rw, w
	sw	zero, 8(s2)
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s2)
	li	a0, 1
	bne	a1, a0, .LBB259_10
# %bb.44:
	amoswap.w.aq	a0, a0, (s3)
	beqz	a0, .LBB259_55
# %bb.45:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB259_47
.LBB259_46:                             #   in Loop: Header=BB259_47 Depth=1
	#APP
	#NO_APP
.LBB259_47:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB259_46
# %bb.48:                               #   in Loop: Header=BB259_47 Depth=1
	amoswap.w.aq	a2, a1, (s3)
	bnez	a2, .LBB259_47
	j	.LBB259_55
.LBB259_49:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s2)
	li	a0, 1
	bne	a1, a0, .LBB259_10
# %bb.50:
	amoswap.w.aq	a0, a0, (s3)
	beqz	a0, .LBB259_55
# %bb.51:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB259_53
.LBB259_52:                             #   in Loop: Header=BB259_53 Depth=1
	#APP
	#NO_APP
.LBB259_53:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB259_52
# %bb.54:                               #   in Loop: Header=BB259_53 Depth=1
	amoswap.w.aq	a2, a1, (s3)
	bnez	a2, .LBB259_53
.LBB259_55:
	mv	a0, s2
	call	rt_free_core
.LBB259_56:
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	j	.LBB259_10
.LBB259_57:
	sw	a0, 12(s2)
	ld	a0, 32(s2)
	addi	a0, a0, 1
	sd	a0, 32(s2)
	fence	rw, w
	sw	zero, 8(s2)
	addi	a0, s3, 32
	li	a1, 1
.LBB259_58:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB259_60 Depth 2
	amoswap.w.aq	a2, a1, (a0)
	beqz	a2, .LBB259_61
# %bb.59:                               #   in Loop: Header=BB259_58 Depth=1
	lw	a2, 32(s3)
	beqz	a2, .LBB259_58
.LBB259_60:                             #   Parent Loop BB259_58 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	#APP
	#NO_APP
	lw	a2, 32(s3)
	bnez	a2, .LBB259_60
	j	.LBB259_58
.LBB259_61:
	ld	a0, 208(s3)
	beqz	a0, .LBB259_68
# %bb.62:
	beq	a0, s2, .LBB259_66
.LBB259_63:                             # =>This Inner Loop Header: Depth=1
	mv	a1, a0
	ld	a0, 72(a0)
	beqz	a0, .LBB259_68
# %bb.64:                               #   in Loop: Header=BB259_63 Depth=1
	bne	a0, s2, .LBB259_63
# %bb.65:
	addi	a0, a1, 72
	j	.LBB259_67
.LBB259_66:
	addi	a0, s3, 208
.LBB259_67:
	ld	a1, 72(s2)
	sd	a1, 0(a0)
	sd	zero, 72(s2)
.LBB259_68:
	fence	rw, w
	sw	zero, 32(s3)
	addi	a0, s3, 28
	li	a6, 1
	lui	a2, 524288
	amoadd.w.aqrl	zero, a6, (a0)
	addiw	a2, a2, -1
	li	a1, 1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB259_69:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB259_71 Depth 2
	amoswap.w.aq	a0, a6, (t0)
	beqz	a0, .LBB259_72
# %bb.70:                               #   in Loop: Header=BB259_69 Depth=1
	lw	a0, 448(s3)
	beqz	a0, .LBB259_69
.LBB259_71:                             #   Parent Loop BB259_69 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	#APP
	#NO_APP
	lw	a0, 448(s3)
	bnez	a0, .LBB259_71
	j	.LBB259_69
.LBB259_72:
	ld	a0, 456(s3)
	beqz	a0, .LBB259_76
# %bb.73:
	ld	a1, 464(s3)
	bgeu	t1, a1, .LBB259_76
# %bb.74:
	add	t3, a0, t3
	ld	a0, 0(t3)
	bne	a0, s2, .LBB259_76
# %bb.75:
	ld	a1, 8(t3)
	lui	a0, 524288
	addiw	a0, a0, -1
	xor	a2, a1, t2
	and	a2, a2, a0
	beqz	a2, .LBB259_78
.LBB259_76:
	fence	rw, w
	sw	zero, 448(s3)
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s2)
	li	a1, 1
	bne	a0, a1, .LBB259_10
# %bb.77:
	mv	a0, s2
	call	rt_timer_free
	j	.LBB259_10
.LBB259_78:
	addi	a1, a1, 1
	sd	t1, 472(s3)
	and	a0, a1, a0
	sd	zero, 0(t3)
	sd	a0, 8(t3)
	fence	rw, w
	sw	zero, 448(s3)
	ld	a1, 56(s2)
	beqz	a1, .LBB259_80
# %bb.79:
	ld	a0, 48(s2)
	jalr	a1
.LBB259_80:
	mv	a0, s2
	call	rt_timer_reap_helper
	li	s1, -1
	amoadd.d.aqrl	a0, s1, (s2)
	li	s4, 1
	bne	a0, s4, .LBB259_87
# %bb.81:
	amoswap.w.aq	a0, s4, (s3)
	beqz	a0, .LBB259_86
# %bb.82:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB259_84
.LBB259_83:                             #   in Loop: Header=BB259_84 Depth=1
	#APP
	#NO_APP
.LBB259_84:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB259_83
# %bb.85:                               #   in Loop: Header=BB259_84 Depth=1
	amoswap.w.aq	a2, a1, (s3)
	bnez	a2, .LBB259_84
.LBB259_86:
	mv	a0, s2
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
.LBB259_87:
	amoadd.d.aqrl	a0, s1, (s2)
	bne	a0, s4, .LBB259_94
# %bb.88:
	li	a0, 1
	amoswap.w.aq	a1, a0, (s3)
	beqz	a1, .LBB259_93
# %bb.89:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB259_91
.LBB259_90:                             #   in Loop: Header=BB259_91 Depth=1
	#APP
	#NO_APP
.LBB259_91:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a1)
	bnez	a2, .LBB259_90
# %bb.92:                               #   in Loop: Header=BB259_91 Depth=1
	amoswap.w.aq	a2, a0, (s3)
	bnez	a2, .LBB259_91
.LBB259_93:
	mv	a0, s2
	call	rt_free_core
	li	s1, 0
	j	.LBB259_56
.LBB259_94:
	li	s1, 0
	j	.LBB259_10
.Lfunc_end259:
	.size	rt_timer_destroy_common, .Lfunc_end259-rt_timer_destroy_common
                                        # -- End function
	.globl	lang_rt_timer_close             # -- Begin function lang_rt_timer_close
	.p2align	2
	.type	lang_rt_timer_close,@function
lang_rt_timer_close:                    # @lang_rt_timer_close
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a1, 1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	rt_timer_destroy_common
.Lfunc_end260:
	.size	lang_rt_timer_close, .Lfunc_end260-lang_rt_timer_close
                                        # -- End function
	.globl	lang_rt_timer_join_timeout      # -- Begin function lang_rt_timer_join_timeout
	.p2align	2
	.type	lang_rt_timer_join_timeout,@function
lang_rt_timer_join_timeout:             # @lang_rt_timer_join_timeout
# %bb.0:
	mv	a2, a0
	srli	a0, a0, 51
	bnez	a0, .LBB261_5
# %bb.1:
	addi	sp, sp, -112
	sd	ra, 104(sp)                     # 8-byte Folded Spill
	sd	s0, 96(sp)                      # 8-byte Folded Spill
	sd	s1, 88(sp)                      # 8-byte Folded Spill
	sd	s2, 80(sp)                      # 8-byte Folded Spill
	sd	s3, 72(sp)                      # 8-byte Folded Spill
	sd	s4, 64(sp)                      # 8-byte Folded Spill
	sd	s5, 56(sp)                      # 8-byte Folded Spill
	sd	s6, 48(sp)                      # 8-byte Folded Spill
	sd	s7, 40(sp)                      # 8-byte Folded Spill
	sd	s8, 32(sp)                      # 8-byte Folded Spill
	sd	s9, 24(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 112
	mv	s2, a1
	lui	s6, %hi(.L_MergedGlobals)
	addi	s6, s6, %lo(.L_MergedGlobals)
	addi	a1, s6, 448
	li	a0, 1
.LBB261_2:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB261_4 Depth 2
	amoswap.w.aq	a3, a0, (a1)
	bnez	a3, .LBB261_4
	j	.LBB261_6
.LBB261_3:                              #   in Loop: Header=BB261_4 Depth=2
	#APP
	#NO_APP
.LBB261_4:                              #   Parent Loop BB261_2 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 448(s6)
	bnez	a3, .LBB261_3
	j	.LBB261_2
.LBB261_5:
	li	a0, -22
	ret
.LBB261_6:
	ld	a3, 456(s6)
	li	a0, -22
	beqz	a3, .LBB261_67
# %bb.7:
	slli	a4, a2, 52
	ld	a5, 464(s6)
	srli	a6, a2, 31
	lui	a7, 255
	and	a6, a6, a7
	srli	a4, a4, 52
	or	a4, a6, a4
	bgeu	a4, a5, .LBB261_67
# %bb.8:
	slli	a4, a4, 4
	add	a3, a3, a4
	ld	s1, 0(a3)
	beqz	s1, .LBB261_67
# %bb.9:
	ld	a3, 8(a3)
	srli	a2, a2, 12
	xor	a2, a3, a2
	slli	a2, a2, 33
	bnez	a2, .LBB261_67
# %bb.10:
	li	s7, 1
	amoadd.d	zero, s7, (s1)
	fence	rw, w
	sw	zero, 448(s6)
	bltz	s2, .LBB261_14
# %bb.11:
	sd	zero, 8(sp)
	sd	zero, 16(sp)
	addi	a1, sp, 8
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB261_13
# %bb.12:
	ld	a0, 8(sp)
	lui	a1, 244141
	addi	a1, a1, -1536
	ld	a2, 16(sp)
	mul	a0, a0, a1
	add	a0, a0, a2
.LBB261_13:
	add	a0, s2, a0
	sltu	a1, a0, s2
	neg	a1, a1
	or	s4, a1, a0
	li	s3, 1
	j	.LBB261_15
.LBB261_14:
	li	s3, 0
	li	s4, -1
.LBB261_15:
	addi	s5, s1, 12
	addi	s8, s1, 8
	li	s9, 3
.LBB261_16:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB261_18 Depth 2
	amoswap.w.aq	a0, s7, (s8)
	beqz	a0, .LBB261_19
# %bb.17:                               #   in Loop: Header=BB261_16 Depth=1
	lw	a0, 8(s1)
	beqz	a0, .LBB261_16
.LBB261_18:                             #   Parent Loop BB261_16 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	#APP
	#NO_APP
	lw	a0, 8(s1)
	bnez	a0, .LBB261_18
	j	.LBB261_16
.LBB261_19:                             #   in Loop: Header=BB261_16 Depth=1
	lw	a1, 12(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beq	a1, s9, .LBB261_28
# %bb.20:                               #   in Loop: Header=BB261_16 Depth=1
	beqz	a1, .LBB261_35
# %bb.21:                               #   in Loop: Header=BB261_16 Depth=1
	beqz	s2, .LBB261_41
# %bb.22:                               #   in Loop: Header=BB261_16 Depth=1
	li	a4, 1
	mv	a0, s5
	mv	a2, s3
	mv	a3, s4
	call	rt_wait_word_until
	beqz	a0, .LBB261_16
# %bb.23:
	li	a1, -110
	bne	a0, a1, .LBB261_50
# %bb.24:
	li	a0, 1
.LBB261_25:                             # =>This Loop Header: Depth=1
                                        #     Child Loop BB261_27 Depth 2
	amoswap.w.aq	a1, a0, (s8)
	beqz	a1, .LBB261_48
# %bb.26:                               #   in Loop: Header=BB261_25 Depth=1
	lw	a1, 8(s1)
	beqz	a1, .LBB261_25
.LBB261_27:                             #   Parent Loop BB261_25 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	#APP
	#NO_APP
	lw	a1, 8(s1)
	bnez	a1, .LBB261_27
	j	.LBB261_25
.LBB261_28:
	li	a0, -1
	amoadd.d.aqrl	a0, a0, (s1)
	li	a1, 1
	bne	a0, a1, .LBB261_57
# %bb.29:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	amoswap.w.aq	a1, a1, (a0)
	beqz	a1, .LBB261_34
# %bb.30:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB261_32
.LBB261_31:                             #   in Loop: Header=BB261_32 Depth=1
	#APP
	#NO_APP
.LBB261_32:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB261_31
# %bb.33:                               #   in Loop: Header=BB261_32 Depth=1
	amoswap.w.aq	a3, a2, (a0)
	bnez	a3, .LBB261_32
.LBB261_34:
	li	s2, -22
	j	.LBB261_66
.LBB261_35:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a0, 1
	bne	a1, a0, .LBB261_69
# %bb.36:
	amoswap.w.aq	a0, a0, (s6)
	beqz	a0, .LBB261_65
# %bb.37:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB261_39
.LBB261_38:                             #   in Loop: Header=BB261_39 Depth=1
	#APP
	#NO_APP
.LBB261_39:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB261_38
# %bb.40:                               #   in Loop: Header=BB261_39 Depth=1
	amoswap.w.aq	a2, a1, (s6)
	bnez	a2, .LBB261_39
	j	.LBB261_65
.LBB261_41:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a0, 1
	bne	a1, a0, .LBB261_58
# %bb.42:
	amoswap.w.aq	a0, a0, (s6)
	beqz	a0, .LBB261_47
# %bb.43:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB261_45
.LBB261_44:                             #   in Loop: Header=BB261_45 Depth=1
	#APP
	#NO_APP
.LBB261_45:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB261_44
# %bb.46:                               #   in Loop: Header=BB261_45 Depth=1
	amoswap.w.aq	a2, a1, (s6)
	bnez	a2, .LBB261_45
.LBB261_47:
	li	s2, -110
	j	.LBB261_66
.LBB261_48:
	lw	a0, 12(s1)
	fence	rw, w
	sw	zero, 8(s1)
	beqz	a0, .LBB261_59
# %bb.49:
	li	a0, -110
.LBB261_50:
	li	a1, -1
	amoadd.d.aqrl	a2, a1, (s1)
	li	a1, 1
	bne	a2, a1, .LBB261_68
# %bb.51:
	amoswap.w.aq	a1, a1, (s6)
	beqz	a1, .LBB261_56
# %bb.52:
	lui	a1, %hi(.L_MergedGlobals)
	li	a2, 1
	j	.LBB261_54
.LBB261_53:                             #   in Loop: Header=BB261_54 Depth=1
	#APP
	#NO_APP
.LBB261_54:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a1)
	bnez	a3, .LBB261_53
# %bb.55:                               #   in Loop: Header=BB261_54 Depth=1
	amoswap.w.aq	a3, a2, (s6)
	bnez	a3, .LBB261_54
.LBB261_56:
	mv	s2, a0
	j	.LBB261_66
.LBB261_57:
	li	a0, -22
	j	.LBB261_68
.LBB261_58:
	li	a0, -110
	j	.LBB261_68
.LBB261_59:
	li	a0, -1
	amoadd.d.aqrl	a1, a0, (s1)
	li	a0, 1
	bne	a1, a0, .LBB261_69
# %bb.60:
	amoswap.w.aq	a0, a0, (s6)
	beqz	a0, .LBB261_65
# %bb.61:
	lui	a0, %hi(.L_MergedGlobals)
	li	a1, 1
	j	.LBB261_63
.LBB261_62:                             #   in Loop: Header=BB261_63 Depth=1
	#APP
	#NO_APP
.LBB261_63:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals)(a0)
	bnez	a2, .LBB261_62
# %bb.64:                               #   in Loop: Header=BB261_63 Depth=1
	amoswap.w.aq	a2, a1, (s6)
	bnez	a2, .LBB261_63
.LBB261_65:
	li	s2, 0
.LBB261_66:
	mv	a0, s1
	call	rt_free_core
	mv	a1, s6
	mv	a0, s2
.LBB261_67:
	fence	rw, w
	sw	zero, 0(a1)
.LBB261_68:
	ld	ra, 104(sp)                     # 8-byte Folded Reload
	ld	s0, 96(sp)                      # 8-byte Folded Reload
	ld	s1, 88(sp)                      # 8-byte Folded Reload
	ld	s2, 80(sp)                      # 8-byte Folded Reload
	ld	s3, 72(sp)                      # 8-byte Folded Reload
	ld	s4, 64(sp)                      # 8-byte Folded Reload
	ld	s5, 56(sp)                      # 8-byte Folded Reload
	ld	s6, 48(sp)                      # 8-byte Folded Reload
	ld	s7, 40(sp)                      # 8-byte Folded Reload
	ld	s8, 32(sp)                      # 8-byte Folded Reload
	ld	s9, 24(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 112
	ret
.LBB261_69:
	li	a0, 0
	j	.LBB261_68
.Lfunc_end261:
	.size	lang_rt_timer_join_timeout, .Lfunc_end261-lang_rt_timer_join_timeout
                                        # -- End function
	.globl	lang_rt_timer_join              # -- Begin function lang_rt_timer_join
	.p2align	2
	.type	lang_rt_timer_join,@function
lang_rt_timer_join:                     # @lang_rt_timer_join
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	li	a1, -1
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	tail	lang_rt_timer_join_timeout
.Lfunc_end262:
	.size	lang_rt_timer_join, .Lfunc_end262-lang_rt_timer_join
                                        # -- End function
	.p2align	2                               # -- Begin function rt_chan_c0_retract
	.type	rt_chan_c0_retract,@function
rt_chan_c0_retract:                     # @rt_chan_c0_retract
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	li	a2, 1
	addi	a3, a0, 8
.LBB263_1:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB263_3 Depth 2
	amoswap.w.aq	a4, a2, (a3)
	bnez	a4, .LBB263_3
	j	.LBB263_4
.LBB263_2:                              #   in Loop: Header=BB263_3 Depth=2
	#APP
	#NO_APP
.LBB263_3:                              #   Parent Loop BB263_1 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a4, 8(a0)
	bnez	a4, .LBB263_2
	j	.LBB263_1
.LBB263_4:
	ld	a2, 32(a0)
	beqz	a2, .LBB263_14
# %bb.5:
	ld	a2, 64(a0)
	ld	a3, 16(a2)
	bne	a3, a1, .LBB263_14
# %bb.6:
	sd	zero, 0(a2)
	sd	zero, 8(a2)
	sd	zero, 16(a2)
	sd	zero, 32(a0)
	sw	zero, 80(a0)
	lw	a2, 88(a0)
	addi	a2, a2, 1
	sw	a2, 88(a0)
	lw	a2, 76(a0)
	lw	a3, 72(a0)
	negw	a2, a2
	fence	rw, w
	sw	zero, 8(a0)
	beq	a3, a2, .LBB263_8
# %bb.7:
	addi	a0, a0, 88
	lui	a2, 524288
	mv	a6, a1
	li	a1, 1
	addiw	a2, a2, -1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	mv	a1, a6
.LBB263_8:
	lui	a0, %hi(.L_MergedGlobals)
	addi	a0, a0, %lo(.L_MergedGlobals)
	li	s1, 1
	amoswap.w.aq	a2, s1, (a0)
	beqz	a2, .LBB263_13
# %bb.9:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB263_11
.LBB263_10:                             #   in Loop: Header=BB263_11 Depth=1
	#APP
	#NO_APP
.LBB263_11:                             # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals)(a2)
	bnez	a3, .LBB263_10
# %bb.12:                               #   in Loop: Header=BB263_11 Depth=1
	amoswap.w.aq	a3, s1, (a0)
	bnez	a3, .LBB263_11
.LBB263_13:
	mv	a0, a1
	call	rt_free_core
	lui	a0, %hi(.L_MergedGlobals)
	fence	rw, w
	sw	zero, %lo(.L_MergedGlobals)(a0)
	j	.LBB263_15
.LBB263_14:
	li	s1, 0
	fence	rw, w
	sw	zero, 8(a0)
.LBB263_15:
	mv	a0, s1
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end263:
	.size	rt_chan_c0_retract, .Lfunc_end263-rt_chan_c0_retract
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_task_entry_trampoline
.LCPI264_0:
	.quad	19342813113834067               # 0x44b82fa09b5a53
	.text
	.p2align	2
	.type	rt_task_entry_trampoline,@function
rt_task_entry_trampoline:               # @rt_task_entry_trampoline
# %bb.0:
	addi	sp, sp, -64
	sd	ra, 56(sp)                      # 8-byte Folded Spill
	sd	s0, 48(sp)                      # 8-byte Folded Spill
	sd	s1, 40(sp)                      # 8-byte Folded Spill
	sd	s2, 32(sp)                      # 8-byte Folded Spill
	sd	s3, 24(sp)                      # 8-byte Folded Spill
	addi	s0, sp, 64
	mv	s1, a0
	ld	a6, 32(a0)
	blez	a6, .LBB264_5
# %bb.1:
	sd	zero, 8(sp)
	sd	zero, 16(sp)
	addi	a1, sp, 8
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB264_5
# %bb.2:
	ld	a1, 8(sp)
	lui	a0, 244141
	addi	a0, a0, -1536
	ld	a2, 16(sp)
	mul	a1, a1, a0
	add	a1, a1, a2
	bltz	a1, .LBB264_5
# %bb.3:
	lui	a2, %hi(.LCPI264_0)
	ld	a2, %lo(.LCPI264_0)(a2)
	add	a1, a1, a6
	srli	a3, a1, 9
	mulhu	a2, a3, a2
	srli	a6, a2, 11
	mul	a0, a6, a0
	sub	t0, a1, a0
	li	t1, -4
	li	a1, 1
	li	a7, 115
	li	a3, 0
	li	a4, 0
	li	a5, 0
.LBB264_4:                              # =>This Inner Loop Header: Depth=1
	sd	a6, 8(sp)
	sd	t0, 16(sp)
	addi	a2, sp, 8
	li	a0, 1
	#APP
	ecall
	#NO_APP
	beq	a0, t1, .LBB264_4
.LBB264_5:
	lui	s2, %hi(.L_MergedGlobals)
	addi	s2, s2, %lo(.L_MergedGlobals)
	addi	s3, s2, 4
	li	a1, 1
	ld	a0, 32(s1)
	amoswap.w.aq	a2, a1, (s3)
	beqz	a2, .LBB264_10
# %bb.6:
	lui	a2, %hi(.L_MergedGlobals)
	j	.LBB264_8
.LBB264_7:                              #   in Loop: Header=BB264_8 Depth=1
	#APP
	#NO_APP
.LBB264_8:                              # =>This Inner Loop Header: Depth=1
	lw	a3, %lo(.L_MergedGlobals+4)(a2)
	bnez	a3, .LBB264_7
# %bb.9:                                #   in Loop: Header=BB264_8 Depth=1
	amoswap.w.aq	a3, a1, (s3)
	bnez	a3, .LBB264_8
.LBB264_10:
	ld	a1, 152(s2)
	sgtz	a0, a0
	snez	a2, a1
	and	a0, a0, a2
	beqz	a0, .LBB264_12
# %bb.11:
	addi	a1, a1, -1
	sd	a1, 152(s2)
.LBB264_12:
	ld	a0, 144(s2)
	addi	a0, a0, 1
	sd	a0, 144(s2)
	lw	a0, 20(s2)
	addi	a0, a0, 1
	sw	a0, 20(s2)
	fence	rw, w
	sw	zero, 4(s2)
	ld	a1, 40(s1)
	ld	a0, 48(s1)
	jalr	a1
	lw	a0, 16(s1)
	fence	r, rw
	snez	a0, a0
	sw	a0, 24(s1)
	li	a0, 1
	amoswap.w.aq	a1, a0, (s3)
	beqz	a1, .LBB264_17
# %bb.13:
	lui	a1, %hi(.L_MergedGlobals)
	j	.LBB264_15
.LBB264_14:                             #   in Loop: Header=BB264_15 Depth=1
	#APP
	#NO_APP
.LBB264_15:                             # =>This Inner Loop Header: Depth=1
	lw	a2, %lo(.L_MergedGlobals+4)(a1)
	bnez	a2, .LBB264_14
# %bb.16:                               #   in Loop: Header=BB264_15 Depth=1
	amoswap.w.aq	a2, a0, (s3)
	bnez	a2, .LBB264_15
.LBB264_17:
	ld	a0, 144(s2)
	beqz	a0, .LBB264_19
# %bb.18:
	addi	a0, a0, -1
	sd	a0, 144(s2)
.LBB264_19:
	ld	a1, 168(s2)
	ld	a0, 136(s2)
	addi	a1, a1, 1
	sd	a1, 168(s2)
	beqz	a0, .LBB264_21
# %bb.20:
	addi	a0, a0, -1
	sd	a0, 136(s2)
.LBB264_21:
	li	a3, 0
	li	a4, 0
	li	a5, 0
	lw	a1, 20(s2)
	addi	a0, s2, 20
	lui	a2, 524288
	li	a6, 1
	addi	a1, a1, 1
	addiw	a2, a2, -1
	sw	a1, 20(s2)
	fence	rw, w
	sw	zero, 4(s2)
	li	a1, 1
	li	a7, 98
	#APP
	ecall
	#NO_APP
	addi	a0, s1, 20
	fence	rw, w
	sw	a6, 20(s1)
	li	a1, 1
	li	a7, 98
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	ld	ra, 56(sp)                      # 8-byte Folded Reload
	ld	s0, 48(sp)                      # 8-byte Folded Reload
	ld	s1, 40(sp)                      # 8-byte Folded Reload
	ld	s2, 32(sp)                      # 8-byte Folded Reload
	ld	s3, 24(sp)                      # 8-byte Folded Reload
	addi	sp, sp, 64
	ret
.Lfunc_end264:
	.size	rt_task_entry_trampoline, .Lfunc_end264-rt_task_entry_trampoline
                                        # -- End function
	.section	.rodata.cst8,"aM",@progbits,8
	.p2align	3, 0x0                          # -- Begin function rt_timer_mgr_entry
.LCPI265_0:
	.quad	19342813113834067               # 0x44b82fa09b5a53
	.text
	.p2align	2
	.type	rt_timer_mgr_entry,@function
rt_timer_mgr_entry:                     # @rt_timer_mgr_entry
# %bb.0:
	addi	sp, sp, -160
	sd	ra, 152(sp)                     # 8-byte Folded Spill
	sd	s0, 144(sp)                     # 8-byte Folded Spill
	sd	s1, 136(sp)                     # 8-byte Folded Spill
	sd	s2, 128(sp)                     # 8-byte Folded Spill
	sd	s3, 120(sp)                     # 8-byte Folded Spill
	sd	s4, 112(sp)                     # 8-byte Folded Spill
	sd	s5, 104(sp)                     # 8-byte Folded Spill
	sd	s6, 96(sp)                      # 8-byte Folded Spill
	sd	s7, 88(sp)                      # 8-byte Folded Spill
	sd	s8, 80(sp)                      # 8-byte Folded Spill
	sd	s9, 72(sp)                      # 8-byte Folded Spill
	sd	s10, 64(sp)                     # 8-byte Folded Spill
	sd	s11, 56(sp)                     # 8-byte Folded Spill
	addi	s0, sp, 160
	lui	a0, 244141
	lui	s7, %hi(.L_MergedGlobals)
	addi	s7, s7, %lo(.L_MergedGlobals)
	addi	s8, a0, -1536
	addi	s1, s7, 28
	li	s9, 1
	addi	s10, s7, 32
	li	s11, 2
	lui	a0, %hi(.LCPI265_0)
	addi	s3, s7, 176
	ld	a0, %lo(.LCPI265_0)(a0)
	sd	a0, 0(sp)                       # 8-byte Folded Spill
	li	s2, -1
	lui	a0, 524288
	lui	a1, 721
	addiw	a0, a0, -1
	sd	a0, 8(sp)                       # 8-byte Folded Spill
	addi	a0, a1, -256
	sd	a0, 16(sp)                      # 8-byte Folded Spill
	j	.LBB265_3
.LBB265_1:                              #   in Loop: Header=BB265_3 Depth=1
	li	a3, 0
.LBB265_2:                              #   in Loop: Header=BB265_3 Depth=1
	li	a7, 98
	li	a1, 0
	mv	a2, a6
	li	a4, 0
	mv	a0, s1
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB265_3:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB265_8 Depth 2
                                        #       Child Loop BB265_7 Depth 3
                                        #     Child Loop BB265_12 Depth 2
                                        #       Child Loop BB265_13 Depth 3
                                        #         Child Loop BB265_15 Depth 4
                                        #     Child Loop BB265_24 Depth 2
                                        #       Child Loop BB265_26 Depth 3
                                        #     Child Loop BB265_30 Depth 2
                                        #       Child Loop BB265_32 Depth 3
                                        #     Child Loop BB265_46 Depth 2
                                        #       Child Loop BB265_48 Depth 3
	lwu	a6, 28(s7)
	fence	r, rw
	lw	a0, 8(s7)
	fence	r, rw
	beqz	a0, .LBB265_1
# %bb.4:                                #   in Loop: Header=BB265_3 Depth=1
	sd	zero, 40(sp)
	sd	zero, 48(sp)
	addi	a1, sp, 40
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB265_8
# %bb.5:                                #   in Loop: Header=BB265_3 Depth=1
	ld	a0, 40(sp)
	ld	a1, 48(sp)
	mul	a0, a0, s8
	add	a0, a0, a1
	j	.LBB265_8
.LBB265_6:                              #   in Loop: Header=BB265_7 Depth=3
	#APP
	#NO_APP
.LBB265_7:                              #   Parent Loop BB265_3 Depth=1
                                        #     Parent Loop BB265_8 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a1, 32(s7)
	bnez	a1, .LBB265_6
.LBB265_8:                              #   Parent Loop BB265_3 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB265_7 Depth 3
	amoswap.w.aq	a1, s9, (s10)
	bnez	a1, .LBB265_7
# %bb.9:                                #   in Loop: Header=BB265_3 Depth=1
	ld	a1, 208(s7)
	beqz	a1, .LBB265_27
# %bb.10:                               #   in Loop: Header=BB265_3 Depth=1
	li	a2, 0
	li	t0, 0
	li	s5, 0
	j	.LBB265_12
.LBB265_11:                             #   in Loop: Header=BB265_12 Depth=2
	fence	rw, w
	sw	zero, 8(a1)
	ld	a1, 72(a1)
	beqz	a1, .LBB265_21
.LBB265_12:                             #   Parent Loop BB265_3 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB265_13 Depth 3
                                        #         Child Loop BB265_15 Depth 4
	addi	a3, a1, 8
.LBB265_13:                             #   Parent Loop BB265_3 Depth=1
                                        #     Parent Loop BB265_12 Depth=2
                                        # =>    This Loop Header: Depth=3
                                        #         Child Loop BB265_15 Depth 4
	amoswap.w.aq	a4, s9, (a3)
	bnez	a4, .LBB265_15
	j	.LBB265_16
.LBB265_14:                             #   in Loop: Header=BB265_15 Depth=4
	#APP
	#NO_APP
.LBB265_15:                             #   Parent Loop BB265_3 Depth=1
                                        #     Parent Loop BB265_12 Depth=2
                                        #       Parent Loop BB265_13 Depth=3
                                        # =>      This Inner Loop Header: Depth=4
	lw	a4, 8(a1)
	bnez	a4, .LBB265_14
	j	.LBB265_13
.LBB265_16:                             #   in Loop: Header=BB265_12 Depth=2
	lw	a3, 12(a1)
	bne	a3, s9, .LBB265_11
# %bb.17:                               #   in Loop: Header=BB265_12 Depth=2
	ld	a3, 24(a1)
	snez	a2, a2
	addi	a2, a2, -1
	or	a2, a2, t0
	mv	t0, a3
	bltu	a3, a2, .LBB265_19
# %bb.18:                               #   in Loop: Header=BB265_12 Depth=2
	mv	t0, a2
.LBB265_19:                             #   in Loop: Header=BB265_12 Depth=2
	sltu	a2, a0, a3
	snez	a3, s5
	or	a3, a3, a2
	li	a2, 1
	bnez	a3, .LBB265_11
# %bb.20:                               #   in Loop: Header=BB265_12 Depth=2
	sw	s11, 12(a1)
	amoadd.d	zero, s2, (s3)
	ld	a3, 32(a1)
	addi	a3, a3, 1
	sd	a3, 32(a1)
	mv	s5, a1
	j	.LBB265_11
.LBB265_21:                             #   in Loop: Header=BB265_3 Depth=1
	fence	rw, w
	sw	zero, 32(s7)
	beqz	s5, .LBB265_33
# %bb.22:                               #   in Loop: Header=BB265_3 Depth=1
	mv	a0, s5
	call	rt_timer_reap_helper
	lui	a0, %hi(rt_timer_helper_entry)
	addi	a0, a0, %lo(rt_timer_helper_entry)
	mv	a1, s5
	call	rt_tcb_alloc
	beqz	a0, .LBB265_43
# %bb.23:                               #   in Loop: Header=BB265_3 Depth=1
	mv	s6, a0
	addi	s4, s7, 40
.LBB265_24:                             #   Parent Loop BB265_3 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB265_26 Depth 3
	amoswap.w.aq	a0, s9, (s4)
	bnez	a0, .LBB265_26
	j	.LBB265_28
.LBB265_25:                             #   in Loop: Header=BB265_26 Depth=3
	#APP
	#NO_APP
.LBB265_26:                             #   Parent Loop BB265_3 Depth=1
                                        #     Parent Loop BB265_24 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a0, 40(s7)
	bnez	a0, .LBB265_25
	j	.LBB265_24
.LBB265_27:                             #   in Loop: Header=BB265_3 Depth=1
	li	a3, 0
	fence	rw, w
	sw	zero, 32(s7)
	j	.LBB265_2
.LBB265_28:                             #   in Loop: Header=BB265_3 Depth=1
	sd	s6, 64(s5)
	fence	rw, w
	sw	zero, 40(s7)
	ld	a1, 64(s6)
	ld	a0, 72(s6)
	add	a1, a0, a1
	addi	a4, s6, 20
	ld	a0, 16(sp)                      # 8-byte Folded Reload
	li	a2, 0
	mv	a3, s6
	mv	a5, s6
	call	rt_clone_thread
	bgez	a0, .LBB265_3
# %bb.29:                               #   in Loop: Header=BB265_3 Depth=1
	mv	a6, a0
.LBB265_30:                             #   Parent Loop BB265_3 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB265_32 Depth 3
	amoswap.w.aq	a0, s9, (s4)
	bnez	a0, .LBB265_32
	j	.LBB265_38
.LBB265_31:                             #   in Loop: Header=BB265_32 Depth=3
	#APP
	#NO_APP
.LBB265_32:                             #   Parent Loop BB265_3 Depth=1
                                        #     Parent Loop BB265_30 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a0, 40(s7)
	bnez	a0, .LBB265_31
	j	.LBB265_30
.LBB265_33:                             #   in Loop: Header=BB265_3 Depth=1
	beqz	a2, .LBB265_1
# %bb.34:                               #   in Loop: Header=BB265_3 Depth=1
	sd	zero, 40(sp)
	sd	zero, 48(sp)
	addi	a1, sp, 40
	li	a7, 113
	li	a0, 1
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	bltz	a0, .LBB265_36
# %bb.35:                               #   in Loop: Header=BB265_3 Depth=1
	ld	a0, 40(sp)
	ld	a1, 48(sp)
	mul	a0, a0, s8
	add	a0, a0, a1
.LBB265_36:                             #   in Loop: Header=BB265_3 Depth=1
	bgeu	a0, t0, .LBB265_3
# %bb.37:                               #   in Loop: Header=BB265_3 Depth=1
	sub	a0, t0, a0
	srli	a1, a0, 9
	ld	a2, 0(sp)                       # 8-byte Folded Reload
	mulhu	a1, a1, a2
	srli	a1, a1, 11
	mul	a2, a1, s8
	sub	a0, a0, a2
	addi	a3, sp, 24
	sd	a1, 24(sp)
	sd	a0, 32(sp)
	j	.LBB265_2
.LBB265_38:                             #   in Loop: Header=BB265_3 Depth=1
	ld	a0, 64(s5)
	bne	a0, s6, .LBB265_40
# %bb.39:                               #   in Loop: Header=BB265_3 Depth=1
	sd	zero, 64(s5)
.LBB265_40:                             #   in Loop: Header=BB265_3 Depth=1
	fence	rw, w
	sw	zero, 40(s7)
	ld	a0, 48(s6)
	beqz	a0, .LBB265_42
# %bb.41:                               #   in Loop: Header=BB265_3 Depth=1
	ld	a1, 56(s6)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(s6)
.LBB265_42:                             #   in Loop: Header=BB265_3 Depth=1
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, s6
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sext.w	a6, a6
	beqz	a6, .LBB265_3
.LBB265_43:                             #   in Loop: Header=BB265_3 Depth=1
	ld	a1, 40(s5)
	beqz	a1, .LBB265_45
# %bb.44:                               #   in Loop: Header=BB265_3 Depth=1
	ld	a0, 48(s5)
	jalr	a1
.LBB265_45:                             #   in Loop: Header=BB265_3 Depth=1
	addi	a0, s5, 8
.LBB265_46:                             #   Parent Loop BB265_3 Depth=1
                                        # =>  This Loop Header: Depth=2
                                        #       Child Loop BB265_48 Depth 3
	amoswap.w.aq	a1, s9, (a0)
	bnez	a1, .LBB265_48
	j	.LBB265_49
.LBB265_47:                             #   in Loop: Header=BB265_48 Depth=3
	#APP
	#NO_APP
.LBB265_48:                             #   Parent Loop BB265_3 Depth=1
                                        #     Parent Loop BB265_46 Depth=2
                                        # =>    This Inner Loop Header: Depth=3
	lw	a1, 8(s5)
	bnez	a1, .LBB265_47
	j	.LBB265_46
.LBB265_49:                             #   in Loop: Header=BB265_3 Depth=1
	lw	a0, 12(s5)
	bne	a0, s11, .LBB265_51
# %bb.50:                               #   in Loop: Header=BB265_3 Depth=1
	sw	zero, 12(s5)
	ld	a2, 32(s5)
	addi	a0, s5, 12
	li	a1, 1
	addi	a2, a2, 1
	li	a7, 98
	sd	a2, 32(s5)
	fence	rw, w
	sw	zero, 8(s5)
	ld	a2, 8(sp)                       # 8-byte Folded Reload
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	j	.LBB265_3
.LBB265_51:                             #   in Loop: Header=BB265_3 Depth=1
	fence	rw, w
	sw	zero, 8(s5)
	j	.LBB265_3
.Lfunc_end265:
	.size	rt_timer_mgr_entry, .Lfunc_end265-rt_timer_mgr_entry
                                        # -- End function
	.p2align	2                               # -- Begin function rt_timer_reap_helper
	.type	rt_timer_reap_helper,@function
rt_timer_reap_helper:                   # @rt_timer_reap_helper
# %bb.0:
	addi	sp, sp, -16
	sd	ra, 8(sp)                       # 8-byte Folded Spill
	sd	s0, 0(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 16
	lui	t1, %hi(.L_MergedGlobals)
	addi	t1, t1, %lo(.L_MergedGlobals)
	addi	a1, t1, 40
	li	a2, 1
.LBB266_1:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB266_3 Depth 2
	amoswap.w.aq	a3, a2, (a1)
	bnez	a3, .LBB266_3
	j	.LBB266_4
.LBB266_2:                              #   in Loop: Header=BB266_3 Depth=2
	#APP
	#NO_APP
.LBB266_3:                              #   Parent Loop BB266_1 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a3, 40(t1)
	bnez	a3, .LBB266_2
	j	.LBB266_1
.LBB266_4:
	ld	a6, 64(a0)
	sd	zero, 64(a0)
	beqz	a6, .LBB266_15
# %bb.5:
	lw	a0, 20(a6)
	fence	r, rw
	beqz	a0, .LBB266_12
# %bb.6:
	addi	t0, a6, 20
	slli	a0, a0, 32
	li	t2, -110
	srli	a2, a0, 32
	li	t3, -11
	li	t4, -4
	li	a7, 98
	li	a1, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	j	.LBB266_8
.LBB266_7:                              #   in Loop: Header=BB266_8 Depth=1
	lw	a0, 0(t0)
	fence	r, rw
	slli	a2, a0, 32
	srli	a2, a2, 32
	beqz	a0, .LBB266_12
.LBB266_8:                              # =>This Inner Loop Header: Depth=1
	mv	a0, t0
	#APP
	ecall
	#NO_APP
	beq	a0, t2, .LBB266_7
# %bb.9:                                #   in Loop: Header=BB266_8 Depth=1
	beq	a0, t3, .LBB266_7
# %bb.10:                               #   in Loop: Header=BB266_8 Depth=1
	beq	a0, t4, .LBB266_7
# %bb.11:                               #   in Loop: Header=BB266_8 Depth=1
	bgez	a0, .LBB266_7
.LBB266_12:
	ld	a0, 48(a6)
	beqz	a0, .LBB266_14
# %bb.13:
	ld	a1, 56(a6)
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	sd	zero, 48(a6)
.LBB266_14:
	lui	a1, 1
	li	a7, 215
	li	a2, 0
	li	a3, 0
	li	a4, 0
	mv	a0, a6
	li	a5, 0
	#APP
	ecall
	#NO_APP
.LBB266_15:
	fence	rw, w
	sw	zero, 40(t1)
	ld	ra, 8(sp)                       # 8-byte Folded Reload
	ld	s0, 0(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 16
	ret
.Lfunc_end266:
	.size	rt_timer_reap_helper, .Lfunc_end266-rt_timer_reap_helper
                                        # -- End function
	.p2align	2                               # -- Begin function rt_timer_helper_entry
	.type	rt_timer_helper_entry,@function
rt_timer_helper_entry:                  # @rt_timer_helper_entry
# %bb.0:
	addi	sp, sp, -32
	sd	ra, 24(sp)                      # 8-byte Folded Spill
	sd	s0, 16(sp)                      # 8-byte Folded Spill
	sd	s1, 8(sp)                       # 8-byte Folded Spill
	addi	s0, sp, 32
	mv	s1, a0
	ld	a1, 40(a0)
	beqz	a1, .LBB267_2
# %bb.1:
	ld	a0, 48(s1)
	jalr	a1
.LBB267_2:
	addi	a0, s1, 8
	li	a1, 1
.LBB267_3:                              # =>This Loop Header: Depth=1
                                        #     Child Loop BB267_5 Depth 2
	amoswap.w.aq	a2, a1, (a0)
	bnez	a2, .LBB267_5
	j	.LBB267_6
.LBB267_4:                              #   in Loop: Header=BB267_5 Depth=2
	#APP
	#NO_APP
.LBB267_5:                              #   Parent Loop BB267_3 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lw	a2, 8(s1)
	bnez	a2, .LBB267_4
	j	.LBB267_3
.LBB267_6:
	lw	a0, 12(s1)
	li	a1, 2
	bne	a0, a1, .LBB267_8
# %bb.7:
	sw	zero, 12(s1)
	ld	a2, 32(s1)
	addi	a0, s1, 12
	lui	a3, 524288
	li	a1, 1
	li	a7, 98
	addi	a4, a2, 1
	addiw	a2, a3, -1
	sd	a4, 32(s1)
	fence	rw, w
	sw	zero, 8(s1)
	li	a3, 0
	li	a4, 0
	li	a5, 0
	#APP
	ecall
	#NO_APP
	j	.LBB267_9
.LBB267_8:
	fence	rw, w
	sw	zero, 8(s1)
.LBB267_9:
	ld	ra, 24(sp)                      # 8-byte Folded Reload
	ld	s0, 16(sp)                      # 8-byte Folded Reload
	ld	s1, 8(sp)                       # 8-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end267:
	.size	rt_timer_helper_entry, .Lfunc_end267-rt_timer_helper_entry
                                        # -- End function
	.type	.L.str,@object                  # @.str
	.section	.rodata.str1.1,"aMS",@progbits,1
.L.str:
	.asciz	"true"
	.size	.L.str, 5

	.type	.L.str.1,@object                # @.str.1
.L.str.1:
	.asciz	"false"
	.size	.L.str.1, 6

	.type	.L.str.2,@object                # @.str.2
.L.str.2:
	.asciz	"lang: runtime error ["
	.size	.L.str.2, 22

	.type	.L.str.3,@object                # @.str.3
.L.str.3:
	.asciz	"]: "
	.size	.L.str.3, 4

	.type	.L.str.4,@object                # @.str.4
.L.str.4:
	.asciz	"\n"
	.size	.L.str.4, 2

	.type	.L.str.5,@object                # @.str.5
.L.str.5:
	.asciz	"lang: runtime error: "
	.size	.L.str.5, 22

	.type	rt_msg_assert,@object           # @rt_msg_assert
	.section	.rodata,"a",@progbits
rt_msg_assert:
	.asciz	"assertion failed"
	.size	rt_msg_assert, 17

	.type	.L.str.6,@object                # @.str.6
	.section	.rodata.str1.1,"aMS",@progbits,1
.L.str.6:
	.asciz	"R0001"
	.size	.L.str.6, 6

	.type	rt_msg_bounds,@object           # @rt_msg_bounds
	.section	.rodata,"a",@progbits
rt_msg_bounds:
	.asciz	"index out of bounds"
	.size	rt_msg_bounds, 20

	.type	.L.str.7,@object                # @.str.7
	.section	.rodata.str1.1,"aMS",@progbits,1
.L.str.7:
	.asciz	"R0002"
	.size	.L.str.7, 6

	.type	rt_msg_overflow,@object         # @rt_msg_overflow
	.section	.rodata,"a",@progbits
rt_msg_overflow:
	.asciz	"integer overflow"
	.size	rt_msg_overflow, 17

	.type	.L.str.8,@object                # @.str.8
	.section	.rodata.str1.1,"aMS",@progbits,1
.L.str.8:
	.asciz	"R0003"
	.size	.L.str.8, 6

	.type	rt_msg_divzero,@object          # @rt_msg_divzero
	.section	.rodata,"a",@progbits
rt_msg_divzero:
	.asciz	"divide by zero"
	.size	rt_msg_divzero, 15

	.type	rt_msg_strlarge,@object         # @rt_msg_strlarge
rt_msg_strlarge:
	.asciz	"string too large"
	.size	rt_msg_strlarge, 17

	.type	rt_msg_oom,@object              # @rt_msg_oom
rt_msg_oom:
	.asciz	"out of memory"
	.size	rt_msg_oom, 14

	.type	rt_heap_chunk_base,@object      # @rt_heap_chunk_base
	.local	rt_heap_chunk_base
	.comm	rt_heap_chunk_base,32768,8
	.type	rt_heap_chunk_len,@object       # @rt_heap_chunk_len
	.local	rt_heap_chunk_len
	.comm	rt_heap_chunk_len,32768,8
	.type	.L.str.9,@object                # @.str.9
	.section	.rodata.str1.1,"aMS",@progbits,1
.L.str.9:
	.asciz	"  at "
	.size	.L.str.9, 6

	.type	.L.str.10,@object               # @.str.10
.L.str.10:
	.asciz	"::"
	.size	.L.str.10, 3

	.type	.L.str.11,@object               # @.str.11
.L.str.11:
	.asciz	"?"
	.size	.L.str.11, 2

	.type	.L.str.12,@object               # @.str.12
.L.str.12:
	.asciz	" ("
	.size	.L.str.12, 3

	.type	.L.str.13,@object               # @.str.13
.L.str.13:
	.asciz	":"
	.size	.L.str.13, 2

	.type	.L.str.14,@object               # @.str.14
.L.str.14:
	.asciz	")\n"
	.size	.L.str.14, 3

	.type	.L.str.15,@object               # @.str.15
.L.str.15:
	.asciz	"  at 0x"
	.size	.L.str.15, 8

	.type	.L.str.16,@object               # @.str.16
.L.str.16:
	.asciz	"/proc/self/cmdline"
	.size	.L.str.16, 19

	.type	.L.str.17,@object               # @.str.17
.L.str.17:
	.asciz	"/proc/self/environ"
	.size	.L.str.17, 19

	.type	rt_main_tcb,@object             # @rt_main_tcb
	.local	rt_main_tcb
	.comm	rt_main_tcb,2288,8
	.type	rt_free_small,@object           # @rt_free_small
	.local	rt_free_small
	.comm	rt_free_small,2048,8
	.type	rt_wedges,@object               # @rt_wedges
	.local	rt_wedges
	.comm	rt_wedges,16384,8
	.type	.Lswitch.table.rt_os_stat_emit,@object # @switch.table.rt_os_stat_emit
	.section	.rodata,"a",@progbits
.Lswitch.table.rt_os_stat_emit:
	.ascii	"\004\006\000\002\000\007\000\001\000\003\000\005"
	.size	.Lswitch.table.rt_os_stat_emit, 12

	.type	.L_MergedGlobals,@object        # @_MergedGlobals
	.local	.L_MergedGlobals
	.comm	.L_MergedGlobals,480,8
rt_heap_lock = .L_MergedGlobals
	.size	rt_heap_lock, 4
rt_sched_lock = .L_MergedGlobals+4
	.size	rt_sched_lock, 4
rt_sched_started = .L_MergedGlobals+8
	.size	rt_sched_started, 4
rt_sched_stopping = .L_MergedGlobals+12
	.size	rt_sched_stopping, 4
rt_sched_shutdown_in_progress = .L_MergedGlobals+16
	.size	rt_sched_shutdown_in_progress, 4
rt_sched_state_word = .L_MergedGlobals+20
	.size	rt_sched_state_word, 4
rt_wfg_lock = .L_MergedGlobals+24
	.size	rt_wfg_lock, 4
rt_timer_wake_word = .L_MergedGlobals+28
	.size	rt_timer_wake_word, 4
rt_timer_list_lock = .L_MergedGlobals+32
	.size	rt_timer_list_lock, 4
rt_timer_mgr_lock = .L_MergedGlobals+36
	.size	rt_timer_mgr_lock, 4
rt_timer_helper_lock = .L_MergedGlobals+40
	.size	rt_timer_helper_lock, 4
rt_heap_chunk_bytes = .L_MergedGlobals+48
	.size	rt_heap_chunk_bytes, 8
rt_heap_live_bytes = .L_MergedGlobals+56
	.size	rt_heap_live_bytes, 8
rt_heap_peak_live_bytes = .L_MergedGlobals+64
	.size	rt_heap_peak_live_bytes, 8
rt_heap_alloc_count = .L_MergedGlobals+72
	.size	rt_heap_alloc_count, 8
rt_heap_free_count = .L_MergedGlobals+80
	.size	rt_heap_free_count, 8
rt_heap_realloc_count = .L_MergedGlobals+88
	.size	rt_heap_realloc_count, 8
rt_heap_coalesce_count = .L_MergedGlobals+96
	.size	rt_heap_coalesce_count, 8
rt_heap_double_free_count = .L_MergedGlobals+104
	.size	rt_heap_double_free_count, 8
rt_heap_chunk_count = .L_MergedGlobals+112
	.size	rt_heap_chunk_count, 8
rt_heap_alloc_bytes_counter = .L_MergedGlobals+120
	.size	rt_heap_alloc_bytes_counter, 8
rt_sched_configured = .L_MergedGlobals+128
	.size	rt_sched_configured, 8
rt_sched_pending = .L_MergedGlobals+136
	.size	rt_sched_pending, 8
rt_sched_active = .L_MergedGlobals+144
	.size	rt_sched_active, 8
rt_sched_delayed = .L_MergedGlobals+152
	.size	rt_sched_delayed, 8
rt_sched_submitted = .L_MergedGlobals+160
	.size	rt_sched_submitted, 8
rt_sched_completed = .L_MergedGlobals+168
	.size	rt_sched_completed, 8
rt_timer_armed_count = .L_MergedGlobals+176
	.size	rt_timer_armed_count, 8
rt_free_head = .L_MergedGlobals+184
	.size	rt_free_head, 8
rt_heap_cur = .L_MergedGlobals+192
	.size	rt_heap_cur, 8
rt_heap_end = .L_MergedGlobals+200
	.size	rt_heap_end, 8
rt_timer_list = .L_MergedGlobals+208
	.size	rt_timer_list, 8
rt_timer_mgr_tcb = .L_MergedGlobals+216
	.size	rt_timer_mgr_tcb, 8
rt_thread_table = .L_MergedGlobals+224
	.size	rt_thread_table, 32
rt_mutex_table = .L_MergedGlobals+256
	.size	rt_mutex_table, 32
rt_rwlock_table = .L_MergedGlobals+288
	.size	rt_rwlock_table, 32
rt_cond_table = .L_MergedGlobals+320
	.size	rt_cond_table, 32
rt_once_table = .L_MergedGlobals+352
	.size	rt_once_table, 32
rt_chan_table = .L_MergedGlobals+384
	.size	rt_chan_table, 32
rt_task_table = .L_MergedGlobals+416
	.size	rt_task_table, 32
rt_timer_table = .L_MergedGlobals+448
	.size	rt_timer_table, 32
	.section	".note.GNU-stack","",@progbits
	.addrsig
	.addrsig_sym rt_thread_body
	.addrsig_sym rt_task_entry_trampoline
	.addrsig_sym rt_timer_mgr_entry
	.addrsig_sym rt_timer_helper_entry
	.addrsig_sym rt_msg_assert
	.addrsig_sym rt_msg_bounds
	.addrsig_sym rt_msg_overflow
	.addrsig_sym rt_msg_divzero
	.addrsig_sym rt_msg_strlarge
	.addrsig_sym rt_msg_oom
	.addrsig_sym rt_main_tcb
	.addrsig_sym .L_MergedGlobals

/* --------------------------------------------------------------------- */
/* RISC-V raw clone trampoline (internal, local symbol).                  */
/* --------------------------------------------------------------------- */
.text
.p2align 2
.type rt_clone_thread,@function
.local rt_clone_thread
rt_clone_thread:
    addi sp, sp, -16
    sd ra, 8(sp)
    sd s1, 0(sp)
    mv s1, a5
    li a7, 220
    ecall
    beqz a0, .Lrt_clone_child
    ld ra, 8(sp)
    ld s1, 0(sp)
    addi sp, sp, 16
    ret
.Lrt_clone_child:
    mv tp, s1
    mv a0, s1
    call rt_thread_body
    li a7, 93
    li a0, 0
    ecall
1:  j 1b
.size rt_clone_thread, .-rt_clone_thread

.section .note.GNU-stack,"",@progbits
