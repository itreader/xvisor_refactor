/**
 * Copyright (c) 2018 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file cpu_entry.S
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V 的启动、复位与异常入口
 *
 * @details 包含主/从 CPU 启动流程、RISC-V 镜像头、初始页表建立、
 *          异常与虚拟化异常入口，以及通用寄存器的保存/恢复宏。
 */

#include <riscv_asm.h>
#include <riscv_csr.h>

#define RISCV_IMAGE_MAGIC	"RISCV\0\0\0"	/* 镜像魔数（第一段） */
#define RISCV_IMAGE_MAGIC2	"RSC\x05"	/* 镜像魔数（第二段） */

#define RISCV_IMAGE_FLAG_BE_SHIFT	0	/* 字节序标志位偏移 */
#define RISCV_IMAGE_FLAG_BE_MASK	0x1	/* 字节序标志位掩码 */

#define RISCV_IMAGE_FLAG_LE		0	/* 小端序 */
#define RISCV_IMAGE_FLAG_BE		1	/* 大端序 */

#ifdef CONFIG_CPU_BIG_ENDIAN
#error conversion of header fields to LE not yet implemented
#else
#define __HEAD_FLAG_BE			RISCV_IMAGE_FLAG_LE
#endif

#define __HEAD_FLAG(field)		(__HEAD_FLAG_##field << \
					RISCV_IMAGE_FLAG_##field##_SHIFT)

#define __HEAD_FLAGS			(__HEAD_FLAG(BE))

#define RISCV_HEADER_VERSION_MAJOR	0	/* 镜像头主版本号 */
#define RISCV_HEADER_VERSION_MINOR	2	/* 镜像头次版本号 */

#define RISCV_HEADER_VERSION (RISCV_HEADER_VERSION_MAJOR << 16 | \
			      RISCV_HEADER_VERSION_MINOR)

	/*
	 * @brief 启动入口说明
	 *
	 * _start：主 CPU 启动代码
	 * _start_secondary：从 CPU 启动代码
	 * _start_secondary_nopen：不等待 pen 标志的从 CPU 启动代码
	 *
	 * 注意：Xvisor 可能被引导程序加载到内存中的任意位置，
	 *       _start 保证 Xvisor 从编译时指定的基地址开始执行。
	 */
	.section .entry, "ax", %progbits
	.globl _start
	.globl _start_secondary
	.globl _start_secondary_nopen
_start:
	/*
	 * Linux 引导加载程序期望的镜像头。镜像头数据结构定义在
	 * asm/image.h 中。修改该头部时必须同步修改结构体以及所有
	 * 依赖此格式的引导加载程序！
	 */
	/* 跳转到内核真正的入口 */
	j _start_real
	/* 保留字段 */
	.word 0
	.balign 8
#ifdef CONFIG_64BIT
	/* 镜像加载偏移：从 RAM 起始处偏移 2MB */
	.dword 0x200000
#else
	/* 镜像加载偏移：从 RAM 起始处偏移 4MB */
	.dword 0x400000
#endif
	/* 内核镜像的有效大小 */
	.dword _code_end - _code_start
	.dword __HEAD_FLAGS
	.word RISCV_HEADER_VERSION
	.word 0
	.dword 0
	.ascii RISCV_IMAGE_MAGIC
	.balign 4
	.ascii RISCV_IMAGE_MAGIC2
	.word 0

_start_real:
	/* 屏蔽所有中断 */
	csrw CSR_SIE, zero

	/*
	 * 关闭 FPU，以便检测内核态对浮点寄存器的非法使用。
	 */
	li t0, SSTATUS_FS
	csrc CSR_SSTATUS, t0
	/*
	 * 关闭 RVV，以便检测内核态对向量指令的非法使用。
	 */
	li t0, SSTATUS_VS
	csrc CSR_SSTATUS, t0

#ifdef CONFIG_SMP
	/* 通过原子累加选出唯一一个 HART 执行主启动流程 */
	la a3, _start_lottery
	li a2, 1
	amoadd.w a3, a2, (a3)
	bnez a3, _start_secondary
#endif

	/* 保存 HART ID 与设备树（DTB）基地址 */
	la	a6, _bootcpu_reg0
	REG_S	a0, (a6)
	la	a6, _bootcpu_reg1
	REG_S	a1, (a6)

	/* 保存加载地址：
	 * a2 -> 加载起始地址
	 * a3 -> 加载结束地址
	 * a4 -> 执行起始地址
	 * a5 -> 执行结束地址
	 */
	la	a2, _start
	la	a6, __exec_start
	REG_L	a4, (a6)
	la	a6, __exec_end
	REG_L	a5, (a6)
	sub	a6, a5, a4
	add	a3, a2, a6
	la	a6, _load_start
	REG_S	a2, (a6)
	la	a6, _load_end
	REG_S	a3, (a6)

	/* 清零 BSS 段 */
	la	a6, __bss_start
	REG_L	a0, (a6)
	sub	a0, a0, a4
	add	a0, a0, a2
	la	a6, __bss_end
	REG_L	a1, (a6)
	sub	a1, a1, a4
	add	a1, a1, a2
_bss_zero:
	REG_S	zero, (a0)
	add	a0, a0, __SIZEOF_POINTER__
	blt	a0, a1, _bss_zero

	/* 建立临时栈 */
	la	a6, __hvc_stack_end
	REG_L	a0, (a6)
	sub	a0, a0, a4
	add	sp, a0, a2

	/* 建立初始页表 */
	la	a6, _load_start
	REG_L	a0, (a6)
	la	a6, _load_end
	REG_L	a1, (a6)
	la	a6, __exec_start
	REG_L	a2, (a6)
	la	a6, _bootcpu_reg1
	REG_L	a3, (a6)
	call	_setup_initial_page_table

	j	_start_secondary_nopen

#ifdef CONFIG_SMP
	.align	3
_start_lottery:
	RISCV_PTR	0
	.align	3
__start_secondary_smp_id:
	RISCV_PTR	start_secondary_smp_id
	.align	3
__start_secondary_pen_release:
	RISCV_PTR	start_secondary_pen_release

	/*
	 * 从 CPU 启动代码
	 * a0 = HART ID
	 */
_start_secondary:
	/*
	 * 这里为平台提供“等待区”（holding pen）：在所有从核初始化
	 * 就绪之前，将其他核保持在此循环中等待。
	 */

	/* 计算 start_secondary_pen_release 的加载地址 */
	la	a2, _start
	la	a6, __exec_start
	REG_L	a4, (a6)
	la	a6, __start_secondary_pen_release
	REG_L	a6, (a6)
	sub	a6, a6, a4
	add	a6, a6, a2

_start_secondary_wait:
	/* FIXME: 此处应使用 WFI 以降低功耗。 */
	REG_L	a7, (a6)
	nop
	nop
	nop
	nop
	bne	a7, a0, _start_secondary_wait
#endif

	/*
	 * 注意：从这里开始，主 CPU 与从 CPU 的启动流程相同。
	 */
_start_secondary_nopen:
	/* 开启 MMU 后，将陷阱向量设置为正确的地址 */
	la	a6, __exec_start
	REG_L	a4, (a6)
	la	a6, _load_start
	REG_L	a2, (a6)
	la	a6, _start_secondary_nopen_mmu_on
	sub	a6, a6, a2
	add	a6, a6, a4
	csrw	CSR_STVEC, a6

	/* 开启 MMU */
	la	a0, stage1_page_table_root
	srl	a0, a0, 12 /* 右移页大小对应的位数 */
	la	a1, riscv_stage1_mode
	REG_L	a1, (a1)
	sll	a1, a1, SATP_MODE_SHIFT
	or	a0, a0, a1
	sfence.vma
	csrw	CSR_SATP, a0

	/* 正常情况下不应执行到这里，否则一直自旋 */
	j	_start_hang

	/* MMU 已开启 */
	.align 2
_start_secondary_nopen_mmu_on:

	/* 跳转到最终的执行地址 */
	la	a6, __cpu_init
	REG_L	a0, (a6)
	jalr	a0

	.align 2
_start_hang:
	wfi
	j	_start_hang

	.align 3
__exec_start:
	RISCV_PTR _code_start	/* 代码段执行起始地址 */
__exec_end:
	RISCV_PTR _code_end	/* 代码段执行结束地址 */
__bss_start:
	RISCV_PTR _bss_start	/* BSS 段起始地址 */
__bss_end:
	RISCV_PTR _bss_end	/* BSS 段结束地址 */
__cpu_init:
	RISCV_PTR _cpu_init	/* 架构初始化函数地址 */

	/*
	 * 引导加载程序传入的启动寄存器 0
	 */
	.globl _bootcpu_reg0
_bootcpu_reg0:
	RISCV_PTR 0x0

	/*
	 * 引导加载程序传入的启动寄存器 1
	 */
	.globl _boot_reg1
_bootcpu_reg1:
	RISCV_PTR 0x0

	/*
	 * 镜像加载起始地址存储单元
	 */
	.globl _load_start
_load_start:
	RISCV_PTR 0x0

	/*
	 * 镜像加载结束地址存储单元
	 */
	.globl _load_end
_load_end:
	RISCV_PTR 0x0

	/*
	 * 异常处理栈结束地址
	 */
__hvc_stack_end:
	RISCV_PTR _hvc_stack_end

	.align 3
	.globl _cpu_init
_cpu_init:
	/* 重新设置异常处理入口 */
	la	a6, _start_hang
	csrw	CSR_STVEC, a6

	/* 建立 scratch 暂存区 */
	la	a6, __hvc_stack_end
	REG_L	a5, (a6)
#ifdef CONFIG_SMP
	li	a4, CONFIG_IRQ_STACK_SIZE
	la	a6, __start_secondary_smp_id
	REG_L	a0, (a6)
	REG_L	a0, (a0)
	mul	a4, a4, a0
#else
	li	a4, 0
#endif
	sub	a5, a5, a4
	li	a3, RISCV_SCRATCH_SIZE
	sub	a5, a5, a3
	csrw	CSR_SSCRATCH, a5

	/* 建立虚拟化异常栈 */
	csrr	tp, CSR_SSCRATCH
	REG_S	tp, RISCV_SCRATCH_EXCE_STACK_OFFSET(tp)
	add	sp, tp, zero

#ifdef CONFIG_SMP
	/* 为当前处理器设置 SMP ID */
	la	a6, __start_secondary_smp_id
	REG_L	a0, (a6)
	REG_L	a0, (a0)
	call	proc_setup_smp_id
#endif

	/* 跳转到 C 代码 */
	call	cpu_init

	/* 挂起 */
	j	_start_hang

	ret

	/**
	 * @brief 保存除 SP、S0 之外的所有通用寄存器以及 SEPC/SSTATUS
	 *
	 * @details 先交换 TP 与 SSCRATCH，取得 scratch 暂存区指针；
	 *          将原 SP 暂存后切换到异常栈，再保存全部寄存器。
	 *          返回时由 RESTORE_ALL 恢复。
	 */
.macro SAVE_ALL
	/* 交换 TP 与 SSCRATCH */
	csrrw	tp, CSR_SSCRATCH, tp

	/* 将原始 SP 保存到 scratch 暂存区 */
	REG_S	sp, RISCV_SCRATCH_TMP0_OFFSET(tp)

	/* 切换到异常栈 */
	REG_L	sp, RISCV_SCRATCH_EXCE_STACK_OFFSET(tp)
	addi	sp, sp, -(RISCV_ARCH_REGS_SIZE)

	/* 保存 S0 */
	REG_S	s0, RISCV_ARCH_REGS_OFFSET(s0)(sp)

	/* 从 scratch 暂存区取回原始 SP 并保存 */
	REG_L	s0, RISCV_SCRATCH_TMP0_OFFSET(tp)
	REG_S	s0, RISCV_ARCH_REGS_OFFSET(sp)(sp)

	/* 再次交换 TP 与 SSCRATCH */
	csrrw	tp, CSR_SSCRATCH, tp

	/* 保存除 SP 和 S0 之外的所有通用寄存器 */
	REG_S	zero, RISCV_ARCH_REGS_OFFSET(zero)(sp)
	REG_S	ra, RISCV_ARCH_REGS_OFFSET(ra)(sp)
	REG_S	gp, RISCV_ARCH_REGS_OFFSET(gp)(sp)
	REG_S	tp, RISCV_ARCH_REGS_OFFSET(tp)(sp)
	REG_S	t0, RISCV_ARCH_REGS_OFFSET(t0)(sp)
	REG_S	t1, RISCV_ARCH_REGS_OFFSET(t1)(sp)
	REG_S	t2, RISCV_ARCH_REGS_OFFSET(t2)(sp)
	REG_S	s1, RISCV_ARCH_REGS_OFFSET(s1)(sp)
	REG_S	a0, RISCV_ARCH_REGS_OFFSET(a0)(sp)
	REG_S	a1, RISCV_ARCH_REGS_OFFSET(a1)(sp)
	REG_S	a2, RISCV_ARCH_REGS_OFFSET(a2)(sp)
	REG_S	a3, RISCV_ARCH_REGS_OFFSET(a3)(sp)
	REG_S	a4, RISCV_ARCH_REGS_OFFSET(a4)(sp)
	REG_S	a5, RISCV_ARCH_REGS_OFFSET(a5)(sp)
	REG_S	a6, RISCV_ARCH_REGS_OFFSET(a6)(sp)
	REG_S	a7, RISCV_ARCH_REGS_OFFSET(a7)(sp)
	REG_S	s2, RISCV_ARCH_REGS_OFFSET(s2)(sp)
	REG_S	s3, RISCV_ARCH_REGS_OFFSET(s3)(sp)
	REG_S	s4, RISCV_ARCH_REGS_OFFSET(s4)(sp)
	REG_S	s5, RISCV_ARCH_REGS_OFFSET(s5)(sp)
	REG_S	s6, RISCV_ARCH_REGS_OFFSET(s6)(sp)
	REG_S	s7, RISCV_ARCH_REGS_OFFSET(s7)(sp)
	REG_S	s8, RISCV_ARCH_REGS_OFFSET(s8)(sp)
	REG_S	s9, RISCV_ARCH_REGS_OFFSET(s9)(sp)
	REG_S	s10, RISCV_ARCH_REGS_OFFSET(s10)(sp)
	REG_S	s11, RISCV_ARCH_REGS_OFFSET(s11)(sp)
	REG_S	t3, RISCV_ARCH_REGS_OFFSET(t3)(sp)
	REG_S	t4, RISCV_ARCH_REGS_OFFSET(t4)(sp)
	REG_S	t5, RISCV_ARCH_REGS_OFFSET(t5)(sp)
	REG_S	t6, RISCV_ARCH_REGS_OFFSET(t6)(sp)

	/* 保存 SEPC 与 SSTATUS 控制状态寄存器 */
	csrr	s0, CSR_SEPC
	REG_S	s0, RISCV_ARCH_REGS_OFFSET(sepc)(sp)
	csrr	s1, CSR_SSTATUS
	REG_S	s1, RISCV_ARCH_REGS_OFFSET(sstatus)(sp)
.endm

	/**
	 * @brief 保存 HSTATUS 到寄存器帧
	 */
.macro SAVE_HSTATUS
	csrr	s2, CSR_HSTATUS
	REG_S	s2, RISCV_ARCH_REGS_OFFSET(hstatus)(sp)
.endm

	/**
	 * @brief 调用 C 异常处理函数
	 *
	 * @details 记录异常发生时的 SP，并以寄存器帧指针作为
	 *          do_handle_exception() 的参数。
	 */
.macro HANDLE_EXCEPTION
	/* 保存异常发生时的 SP */
	add	s3, sp, RISCV_ARCH_REGS_SIZE
	REG_S	s3, RISCV_ARCH_REGS_OFFSET(sp_exec)(sp)

	/* 调用 C 异常处理函数 */
	add	a0, sp, zero
	call	do_handle_exception
.endm

	/**
	 * @brief 从寄存器帧恢复 HSTATUS
	 */
.macro RESTORE_HSTATUS
	/* 恢复 HSTATUS */
	REG_L	s4, RISCV_ARCH_REGS_OFFSET(hstatus)(sp)
	csrw	CSR_HSTATUS, s4
.endm

	/**
	 * @brief 恢复所有通用寄存器、SEPC 与 SSTATUS
	 *
	 * @details 先将异常栈指针写回 scratch 暂存区，再恢复
	 *          SEPC/SSTATUS 和全部通用寄存器，最后恢复 SP。
	 */
.macro RESTORE_ALL
	/* 将异常 SP 恢复到 scratch 暂存区 */
	REG_L	s0, RISCV_ARCH_REGS_OFFSET(sp_exec)(sp)
	csrr	s1, CSR_SSCRATCH
	REG_S	s0, RISCV_SCRATCH_EXCE_STACK_OFFSET(s1)

	/* 恢复 SEPC 与 SSTATUS */
	REG_L	s2, RISCV_ARCH_REGS_OFFSET(sepc)(sp)
	csrw	CSR_SEPC, s2
	REG_L	s3, RISCV_ARCH_REGS_OFFSET(sstatus)(sp)
	csrw	CSR_SSTATUS, s3

	/* 恢复除 SP 之外的所有通用寄存器 */
	REG_L	ra, RISCV_ARCH_REGS_OFFSET(ra)(sp)
	REG_L	gp, RISCV_ARCH_REGS_OFFSET(gp)(sp)
	REG_L	tp, RISCV_ARCH_REGS_OFFSET(tp)(sp)
	REG_L	t0, RISCV_ARCH_REGS_OFFSET(t0)(sp)
	REG_L	t1, RISCV_ARCH_REGS_OFFSET(t1)(sp)
	REG_L	t2, RISCV_ARCH_REGS_OFFSET(t2)(sp)
	REG_L	s0, RISCV_ARCH_REGS_OFFSET(s0)(sp)
	REG_L	s1, RISCV_ARCH_REGS_OFFSET(s1)(sp)
	REG_L	a0, RISCV_ARCH_REGS_OFFSET(a0)(sp)
	REG_L	a1, RISCV_ARCH_REGS_OFFSET(a1)(sp)
	REG_L	a2, RISCV_ARCH_REGS_OFFSET(a2)(sp)
	REG_L	a3, RISCV_ARCH_REGS_OFFSET(a3)(sp)
	REG_L	a4, RISCV_ARCH_REGS_OFFSET(a4)(sp)
	REG_L	a5, RISCV_ARCH_REGS_OFFSET(a5)(sp)
	REG_L	a6, RISCV_ARCH_REGS_OFFSET(a6)(sp)
	REG_L	a7, RISCV_ARCH_REGS_OFFSET(a7)(sp)
	REG_L	s2, RISCV_ARCH_REGS_OFFSET(s2)(sp)
	REG_L	s3, RISCV_ARCH_REGS_OFFSET(s3)(sp)
	REG_L	s4, RISCV_ARCH_REGS_OFFSET(s4)(sp)
	REG_L	s5, RISCV_ARCH_REGS_OFFSET(s5)(sp)
	REG_L	s6, RISCV_ARCH_REGS_OFFSET(s6)(sp)
	REG_L	s7, RISCV_ARCH_REGS_OFFSET(s7)(sp)
	REG_L	s8, RISCV_ARCH_REGS_OFFSET(s8)(sp)
	REG_L	s9, RISCV_ARCH_REGS_OFFSET(s9)(sp)
	REG_L	s10, RISCV_ARCH_REGS_OFFSET(s10)(sp)
	REG_L	s11, RISCV_ARCH_REGS_OFFSET(s11)(sp)
	REG_L	t3, RISCV_ARCH_REGS_OFFSET(t3)(sp)
	REG_L	t4, RISCV_ARCH_REGS_OFFSET(t4)(sp)
	REG_L	t5, RISCV_ARCH_REGS_OFFSET(t5)(sp)
	REG_L	t6, RISCV_ARCH_REGS_OFFSET(t6)(sp)

	/* 恢复 SP */
	REG_L	sp, RISCV_ARCH_REGS_OFFSET(sp)(sp)
.endm

	/* 异常处理入口 */
	.align 3
	.global _handle_exception
_handle_exception:
	SAVE_ALL

	HANDLE_EXCEPTION

	RESTORE_ALL

	sret

	.align 3
	.global _handle_hyp_exception
_handle_hyp_exception:
	SAVE_ALL

	SAVE_HSTATUS

	HANDLE_EXCEPTION

	RESTORE_HSTATUS

	RESTORE_ALL

	sret
