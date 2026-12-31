/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief ARMv8（AArch64）的启动、复位与异常入口
 *
 * @details 包含主/从 CPU 启动流程、位置无关的代码自重定位、EL2 阶段
 *          页表与控制寄存器的初始化、数据拷贝例程 _copy，以及 EL2
 *          异常向量表和保存/恢复寄存器现场的汇编宏。
 */

#include <cpu_defines.h>
#include <mmu_lpae.h>

	/*
	 * _start：主 CPU 启动代码
	 * _start_secondary：从 CPU 启动代码
	 * _start_secondary_nopen：不等待 holding pen 的从 CPU 启动代码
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
	 * x4 -> 加载起始地址
	 * x5 -> 加载结束地址
	 * x6 -> 执行起始地址
	 * x7 -> 执行结束地址
	 */
	adr	x4, .		/* x4 <- 当前 pc */
	ldr	x6, __exec_start
	ldr	x7, __exec_end
	sub	x3, x7, x6
	add	x5, x4, x3

	/* 保存启动寄存器 0（即 x0，通常为 DTB 地址） */
	ldr	x3, __boot_reg0
	sub	x3, x3, x6
	add	x3, x3, x4
	str	x0, [x3]

	/* 按加载地址写回加载起始与结束地址 */
	ldr	x0, __load_start
	sub	x0, x0, x6
	add	x0, x0, x4
	str	x4, [x0]
	ldr	x0, __load_end
	sub	x0, x0, x6
	add	x0, x0, x4
	str	x5, [x0]

	/* 执行起始地址未按 4KB 对齐则挂死 */
	movn	x3, #0xfff
	mov	x0, x6
	ands	x0, x0, x3
	cmp	x0, x6
	blt	_start_hang

	/* 执行结束地址未按 4KB 对齐则挂死 */
	mov	x0, x7
	ands	x0, x0, x3
	cmp	x0, x7
	blt	_start_hang

	/* 确认当前处于 EL2（Hypervisor）模式 */
	mrs	x0, currentEL
	cmp	w0, #PSR_MODE64_EL2t
	bne	_start_hang

	/*
	 * 设置 Hypervisor 系统控制寄存器
	 * （至少要清掉 A 位，否则 _copy 例程无法正常工作）
	 */
	ldr	x2, __hsctlr_clear
	mrs    	x3, sctlr_el2
	and	x3, x3, x2
	msr     sctlr_el2, x3
	dsb	sy
	isb

	/* 清零 BSS 段 */
	ldr	x1, __bss_start
	sub	x1, x1, x6
	add	x1, x1, x4
	ldr	x2, __bss_end
	sub	x2, x2, x6
	add	x2, x2, x4
_bss_zero:
	str	xzr, [x1], #8
	cmp	x1, x2
	blt	_bss_zero

align_4k_boundary:
	/* 加载起始地址未按 4KB 对齐时，把整体代码搬移到 4KB 边界 */
	mov	x0, x4
	movn	x3, #0xfff
	ands	x0, x0, x3
	cmp	x0, x4
	b.eq	_start_mmu_init

_start_relocate:
	/* 先把 _copy 例程搬移到加载结束地址之后 */
	ldr	x0, __copy_start
	ldr	x1, __copy_end
	sub	x2, x1, x0
	sub	x0, x0, x6
	add	x0, x0, x4
	mov	x1, x0
	mov	x0, x5
	bl	_copy
	/*
	 * 用刚搬移好的 _copy 把整段代码搬到 4KB 对齐地址
	 */
	mov	x1, x4
	mov	x0, x5
	sub	x2, x5, x4
	mov	x0, x4
	movn	x3, #0xfff
	ands	x0, x0, x3
	bl	_start_nextpc1
_start_nextpc1:
	add	x30, x30, #16
	sub	x30, x30, x4
	add	x30, x30, x0
	br	x5
	/*
	 * 更新加载起始/结束地址
	 * x4 -> 新的加载起始地址
	 * x5 -> 新的加载结束地址
	 */
	mov	x0, x4
	movn	x3, #0xfff
	ands	x0, x0, x3
	sub	x1, x4, x0
	sub	x4, x4, x1
	sub	x5, x5, x1
	ldr	x0, __load_start
	sub	x0, x0, x6
	add	x0, x0, x4
	str	x4, [x0]
	ldr	x0, __load_end
	sub	x0, x0, x6
	add	x0, x0, x4
	str	x5, [x0]

_start_mmu_init:
	/* 按加载地址设置栈指针 SP */
	ldr	x0, __hvc_stack_end
	mov	sp, x0
	sub	sp, sp, x6
	add	sp, sp, x4

	/* 用被调用者保存寄存器暂存 x4 .. x7 */
	mov	x21, x4
	mov	x22, x5
	mov	x23, x6
	mov	x24, x7

	/* 准备参数并调用 _setup_initial_ttbl 建立初始页表 */
	mov	x0, x4
	mov	x1, x5
	mov	x2, x6
	ldr     x3, __boot_reg0
	sub     x3, x3, x6
	add     x3, x3, x4
	ldr     x3, [x3]

	bl	_setup_initial_ttbl

	/* 从被调用者保存寄存器恢复 x4 .. x7 */
	mov	x4, x21
	mov	x5, x22
	mov	x6, x23
	mov	x7, x24

	/* 把页表基址更新为按加载地址重定位后的值 */
	ldr	x1, __ttbr_set_addr
	sub	x1, x1, x6
	add	x1, x1, x4
	ldr	x0, [x1]
	sub	x0, x0, x6
	add	x0, x0, x4
	str	x0, [x1]

	b	_start_secondary_nopen

#ifdef CONFIG_SMP
	.align	3
__start_secondary_smp_id:
	.dword	start_secondary_smp_id
	.align	3
__start_secondary_pen_release:
	.dword	.
	.dword	start_secondary_pen_release

	/*
	 * 从 CPU 启动代码
	 */
_start_secondary:
	/*
	 * 这里为平台提供“等待区”（holding pen）：在主机准备就绪之前，
	 * 把所有从核保持在此循环中等待。
	 */
	mrs	x0, mpidr_el1
	ldr     x1, =MPIDR_HWID_BITMASK
	and	x0, x0, x1

	/* 计算 secondary_holding_pen_release 的加载地址 */
	adr	x1, __start_secondary_pen_release
	ldp	x2, x3, [x1]
	sub	x1, x1, x2
	add	x3, x3, x1
	sevl
pen:	wfe
	ldr	x4, [x3]
	cmp	x4, x0
	bne	pen
#endif

	/*
	 * 注意：从这里开始，主 CPU 与从 CPU 的启动流程相同。
	 */
_start_secondary_nopen:
	/* 屏蔽 IRQ 与 FIQ */
	msr	daifset, #3

	/* 确认当前处于 EL2（Hypervisor）模式 */
	mrs	x0, currentEL
	cmp	w0, #PSR_MODE64_EL2t
	bne	_start_hang

	/* 设置 Hypervisor 的 MAIR0 与 MAIR1 */
	ldr	x0, __mair_set
	msr	mair_el2, x0

	/* 设置 Hypervisor 翻译控制寄存器 */
	ldr	x0, __tcr_set
	msr     tcr_el2, x0

	/* 设置 Hypervisor 翻译基址寄存器 */
	ldr	x0, __ttbr_set
	msr	ttbr0_el2, x0

	/* 设置 Hypervisor 的 Stage-2 翻译控制寄存器 */
	ldr	x0, __vtcr_set
	msr     vtcr_el2, x0

	/* 设置 HCR */
	ldr	x0, __hcr_set
	msr	hcr_el2, x0

	/* 设置初始向量表（各表项均为跳转自身，便于调试） */
	ldr	x0, __init_vectors
	msr    	vbar_el2, x0

	/* 设置 Hypervisor 系统控制寄存器（此处开启 MMU 与缓存） */
	bl	proc_setup
	msr     sctlr_el2, x0
	dsb	sy
	isb

	/* 正常情况下不应执行到这里，否则一直自旋 */
_start_hang:
	b	.

	.align 3
	.globl __mair_set
	.globl __tcr_set
/*
 * MAIR_EL2 取值：为每个地址索引 AttrIdx 定义内存类型，
 * 最低 8 位对应 AttrIdx0，向高位依次递增。
 */
__mair_set:
	.dword (MAIR(0x00, AINDEX_DEVICE_nGnRnE) | \
		MAIR(0x04, AINDEX_DEVICE_nGnRE) | \
		MAIR(0x08, AINDEX_DEVICE_nGRE) | \
		MAIR(0x0c, AINDEX_DEVICE_GRE) | \
		MAIR(0xbb, AINDEX_NORMAL_WT) | \
		MAIR(0xff, AINDEX_NORMAL_WB) | \
		MAIR(0x44, AINDEX_NORMAL_NC))
/*
 * TCR_EL2 取值：TTBR0 覆盖 39 位地址空间，物理地址 40 位，
 * 粒度 4KB、外部共享、写回/读写分配缓存策略。
 */
__tcr_set:
	.dword (TCR_T0SZ_VAL(39) | \
		TCR_PS_40BITS | \
		(0x0 << TCR_TG0_SHIFT) | \
		(0x3 << TCR_SH0_SHIFT) | \
		(0x1 << TCR_ORGN0_SHIFT) | \
		(0x1 << TCR_IRGN0_SHIFT))
/* VTCR_EL2 取值：Stage-2 翻译从 Level1 开始，39 位 IPA、40 位物理地址 */
__vtcr_set:
	.dword (VTCR_SL0_L1 | \
		VTCR_T0SZ_VAL(39) | \
		VTCR_PS_40BITS | \
		(0x0 << VTCR_TG0_SHIFT) | \
		(0x3 << VTCR_SH0_SHIFT) | \
		(0x1 << VTCR_ORGN0_SHIFT) | \
		(0x1 << VTCR_IRGN0_SHIFT))
/* HCR_EL2 取值：虚拟化控制的默认位组合 */
__hcr_set:
	.dword HCR_DEFAULT_BITS
/* SCTLR_EL2 需要保留的位掩码（此处仅清除地址对齐检查位 A） */
__hsctlr_clear:
	.dword ~(SCTLR_A_MASK)
__exec_start:
	.dword _code_start /* VMM程序的开始位置，程序包括：代码/数据/堆栈/对齐 */
__exec_end:
	.dword _code_end /* VMM程序的结束位置，程序包括：代码/数据/堆栈/对齐 */
__load_start:
	.dword _load_start /* 加载起始地址存储单元 */
__load_end:
	.dword _load_end /* 加载结束地址存储单元 */
__bss_start:
	.dword _bss_start /* BSS 段起始地址 */
__bss_end:
	.dword _bss_end /* BSS 段结束地址 */
__copy_start:
	.dword _copy /* 数据拷贝例程起始地址 */
__copy_end:
	.dword _copy_end /* 数据拷贝例程结束地址 */
__ttbr_set_addr:
	.dword __ttbr_set /* TTBR 存储单元自身地址（供启动期重定位） */
__ttbr_set:
	.dword stage1_page_table_root /* Stage-1 页表根地址 */
__init_vectors:
	.dword init_vectors /* 初始异常向量表地址 */
__boot_reg0:
	.dword _boot_reg0 /* 启动寄存器 0 的存储单元地址 */

	/*
	 * 引导程序传入的启动寄存器 0
	 */
	.globl _boot_reg0
_boot_reg0:
	.dword 0x0

	/*
	 * 镜像加载起始地址存储单元
	 */
	.globl _load_start
_load_start:
	.dword 0x0

	/*
	 * 镜像加载结束地址存储单元
	 */
	.globl _load_end
_load_end:
	.dword 0x0

	/*
	 * 异常处理栈结束地址
	 */
__hvc_stack_end:
	.dword _hvc_stack_end

	/**
	 * @brief 将数据从源地址拷贝到目的地址（对齐由硬件处理）
	 *
	 * @param x0 目的地址
	 * @param x1 源地址
	 * @param x2 待拷贝的字节数
	 * @return x0 返回已拷贝的字节数
	 *
	 * @details 依次按 8/4/2/1 字节为单位递减剩余长度进行拷贝，
	 *          不足一个字时逐级降级处理；启动阶段的自重定位依赖本例程，
	 *          因此它会被搬到加载结束地址之后先行使用。
	 */
	.section .entry, "ax", %progbits
	.globl _copy
_copy:
	mov	x4, x2
	subs	x2, x2, #8
	b.mi	2f
1:	ldr	x3, [x1], #8
	subs	x2, x2, #8
	str	x3, [x0], #8
	b.pl	1b
2:	adds	x2, x2, #4
	b.mi	3f
	ldr	w3, [x1], #4
	sub	x2, x2, #4
	str	w3, [x0], #4
3:	adds	x2, x2, #2
	b.mi	4f
	ldrh	w3, [x1], #2
	sub	x2, x2, #2
	strh	w3, [x0], #2
4:	adds	x2, x2, #1
	b.mi	5f
	ldrb	w3, [x1]
	strb	w3, [x0]
5:	mov	x0, x4
	ret
_copy_end:

	.align 3
	.globl _cpu_init
/*
 * _cpu_init：开启 MMU 之后的 EL2 早期初始化入口
 *
 * 该入口由页表建立完成后跳入，负责设置 SMP ID、按 CPU 划分异常栈，
 * 最后跳转到 C 语言 cpu_init()。
 */
_cpu_init:
#ifdef CONFIG_SMP
	/* 为当前处理器设置 SMP ID */
	ldr	x1, __start_secondary_smp_id
	ldr	x0, [x1]
	bl      proc_setup_smp_id
#endif

	/* 设置 Hypervisor 栈；SMP 下按 SMP ID 从栈末端切出各自的异常栈 */
	ldr	x2, __hvc_stack_end
#ifdef CONFIG_SMP
	mov	x1, #CONFIG_IRQ_STACK_SIZE
	bl	arch_smp_id
	mul	x1, x1, x0
	sub	x2, x2, x1
#endif
	mov	sp, x2

	bl	cpu_init

	/**
	 * @brief 定义一个按 64 字节对齐的异常处理入口标号
	 *
	 * @param irqname 入口标号名（供向量表 ventry 引用）
	 */
.macro EXCEPTION_HANDLER irqname
	.align 6
\irqname:
.endm

	/**
	 * @brief 把通用寄存器与 ELR/SPSR 现场压入当前栈
	 *
	 * @details 先按 ARM_ARCH_REGS_SIZE 开栈帧，用 stp 成对保存 x0-x29，
	 *          再把 LR 和异常前的 SP（x29 = sp + 帧大小）保存到 LR/SP 槽，
	 *          最后读取 ELR_EL2、SPSR_EL2 保存到 PC/PSTATE 槽。
	 *          宏执行后可用的寄存器：
	 *          x22 - 异常发生时的 ELR（即客户机 PC）
	 *          x23 - 异常发生时的 SPSR（即客户机 PSTATE）
	 *          异常前的 SP 保存在栈帧的 SP 槽中（本宏不再单独保存 x21）。
	 */
.macro	PUSH_REGS
	sub	sp, sp, #ARM_ARCH_REGS_SIZE
	stp	x28, x29, [sp, #ARM_ARCH_REGS_GPR28]	/* save GPR0-GPR29 */
	stp	x26, x27, [sp, #ARM_ARCH_REGS_GPR26]
	stp	x24, x25, [sp, #ARM_ARCH_REGS_GPR24]
	stp	x22, x23, [sp, #ARM_ARCH_REGS_GPR22]
	stp	x20, x21, [sp, #ARM_ARCH_REGS_GPR20]
	stp	x18, x19, [sp, #ARM_ARCH_REGS_GPR18]
	stp	x16, x17, [sp, #ARM_ARCH_REGS_GPR16]
	stp	x14, x15, [sp, #ARM_ARCH_REGS_GPR14]
	stp	x12, x13, [sp, #ARM_ARCH_REGS_GPR12]
	stp	x10, x11, [sp, #ARM_ARCH_REGS_GPR10]
	stp	x8, x9, [sp, #ARM_ARCH_REGS_GPR8]
	stp	x6, x7, [sp, #ARM_ARCH_REGS_GPR6]
	stp	x4, x5, [sp, #ARM_ARCH_REGS_GPR4]
	stp	x2, x3, [sp, #ARM_ARCH_REGS_GPR2]
	stp	x0, x1, [sp, #ARM_ARCH_REGS_GPR0]
	add	x29, sp, #ARM_ARCH_REGS_SIZE		/* save LR, SP */
	stp	x30, x29, [sp, #ARM_ARCH_REGS_LR]
	mrs	x22, elr_el2				/* save ELR, SPSR */
	mrs	x23, spsr_el2
	stp	x22, x23, [sp, #ARM_ARCH_REGS_PC]
	/*
	 * 本宏执行后仍然有用的寄存器：
	 *
	 * x22 - 异常发生时的 ELR（客户机 PC）
	 * x23 - 异常发生时的 SPSR（客户机 PSTATE）
	 */
.endm

	/**
	 * @brief 以栈帧指针为参数调用 C 异常处理函数
	 *
	 * @param cfunc C 处理函数标号，形如 do_sync(void *regs, uint64_t type)
	 *
	 * @details x0 传入寄存器帧基址（当前 SP），x1 由调用者在宏之前设置。
	 */
/* Call C function to handle exception */
.macro CALL_EXCEPTION_CFUNC cfunc
	mov	x0, sp
	bl	\cfunc
.endm

	/**
	 * @brief 从当前栈恢复通用寄存器与 ELR/SPSR，并以 eret 返回
	 *
	 * @details 与 PUSH_REGS 相反：先把栈中的 ELR/SPSR 写回 ELR_EL2 与
	 *          SPSR_EL2，再恢复 LR 和异常前的 SP，逐个 ldp 还原 x0-x29，
	 *          最后执行 eret 退出异常。
	 */
/* Pull registers from stack */
.macro	PULL_REGS
	ldp	x22, x23, [sp, #ARM_ARCH_REGS_PC]	/* load ELR, SPSR */
	msr	elr_el2, x22
	msr	spsr_el2, x23
	ldp	x30, x28, [sp, #ARM_ARCH_REGS_LR]	/* load LR, SP */
	mov	x29, sp
	mov	sp, x28
	ldp	x0, x1, [x29, #ARM_ARCH_REGS_GPR0]	/* load GPR0-GPR29 */
	ldp	x2, x3, [x29, #ARM_ARCH_REGS_GPR2]
	ldp	x4, x5, [x29, #ARM_ARCH_REGS_GPR4]
	ldp	x6, x7, [x29, #ARM_ARCH_REGS_GPR6]
	ldp	x8, x9, [x29, #ARM_ARCH_REGS_GPR8]
	ldp	x10, x11, [x29, #ARM_ARCH_REGS_GPR10]
	ldp	x12, x13, [x29, #ARM_ARCH_REGS_GPR12]
	ldp	x14, x15, [x29, #ARM_ARCH_REGS_GPR14]
	ldp	x16, x17, [x29, #ARM_ARCH_REGS_GPR16]
	ldp	x18, x19, [x29, #ARM_ARCH_REGS_GPR18]
	ldp	x20, x21, [x29, #ARM_ARCH_REGS_GPR20]
	ldp	x22, x23, [x29, #ARM_ARCH_REGS_GPR22]
	ldp	x24, x25, [x29, #ARM_ARCH_REGS_GPR24]
	ldp	x26, x27, [x29, #ARM_ARCH_REGS_GPR26]
	ldp	x28, x29, [x29, #ARM_ARCH_REGS_GPR28]
	eret
.endm

/*
 * Exception vectors.
 */
	/**
	 * @brief 生成一个异常向量表项
	 *
	 * @param label 该表项跳转到的处理入口标号
	 *
	 * @details 每项按 128 字节对齐（ARMv8 向量表规定每个表项占 0x80），
	 *          内容是一条跳转到 label 的指令。
	 */
.macro	ventry	label
	.align	7
	b	\label
.endm

	/*
	 * 初始异常向量表：MMU 开启前使用，16 个表项按
	 * EL1t / EL1h / 64 位 EL0 / 32 位 EL0 四组各 4 项（同步、IRQ、
	 * FIQ、SError）排列，全部指向 hyp_init_entry 以便调试时能落到
	 * _cpu_init。
	 */
	.align	11
	.globl init_vectors
init_vectors:
	ventry	hyp_init_entry		/* Synchronous EL1t */
	ventry	hyp_init_entry		/* IRQ EL1t */
	ventry	hyp_init_entry		/* FIQ EL1t */
	ventry	hyp_init_entry		/* Error EL1t */

	ventry	hyp_init_entry		/* Synchronous EL1h */
	ventry	hyp_init_entry		/* IRQ EL1h */
	ventry	hyp_init_entry		/* FIQ EL1h */
	ventry	hyp_init_entry		/* Error EL1h */

	ventry	hyp_init_entry		/* Synchronous 64-bit EL0 */
	ventry	hyp_init_entry		/* IRQ 64-bit EL0 */
	ventry	hyp_init_entry		/* FIQ 64-bit EL0 */
	ventry	hyp_init_entry		/* Error 64-bit EL0 */

	ventry	hyp_init_entry		/* Synchronous 32-bit EL0 */
	ventry	hyp_init_entry		/* IRQ 32-bit EL0 */
	ventry	hyp_init_entry		/* FIQ 32-bit EL0 */
	ventry	hyp_init_entry		/* Error 32-bit EL0 */

	/*
	 * 初始向量入口：跳转到 _cpu_init，便于在 MMU 开启前发生异常时
	 * 仍能定位到早期初始化流程。
	 */
EXCEPTION_HANDLER hyp_init_entry
	b	_cpu_init

	/*
	 * 正式异常向量表（VBAR_EL2 指向此处）：
	 * EL1t 组使用 SP0，属非法模式，一律走 do_bad_mode；
	 * EL1h 组是 Hypervisor 自身的同步/IRQ 入口；
	 * 64 位与 32 位 EL0 两组分别是客户机 AArch64/AArch32 的异常入口。
	 */
	.align	11
	.globl vectors;
vectors:
	ventry	hyp_sync_invalid	/* Synchronous EL1t */
	ventry	hyp_irq_invalid		/* IRQ EL1t */
	ventry	hyp_fiq_invalid		/* FIQ EL1t */
	ventry	hyp_error_invalid	/* Error EL1t */

	ventry	hyp_sync		/* Synchronous EL1h */
	ventry	hyp_irq			/* IRQ EL1h */
	ventry	hyp_fiq_invalid		/* FIQ EL1h */
	ventry	hyp_error_invalid	/* Error EL1h */

	ventry	guest_sync_a64		/* Synchronous 64-bit EL0 */
	ventry	guest_irq_a64		/* IRQ 64-bit EL0 */
	ventry	guest_fiq_a64		/* FIQ 64-bit EL0 */
	ventry	guest_error_a64		/* Error 64-bit EL0 */

	ventry	guest_sync_a32		/* Synchronous 32-bit EL0 */
	ventry	guest_irq_a32		/* IRQ 32-bit EL0 */
	ventry	guest_fiq_a32		/* FIQ 32-bit EL0 */
	ventry	guest_error_a32		/* Error 32-bit EL0 */

EXCEPTION_HANDLER hyp_sync_invalid
	PUSH_REGS
	mov	x1, EXC_HYP_SYNC_SP0
	CALL_EXCEPTION_CFUNC do_bad_mode
	PULL_REGS

EXCEPTION_HANDLER hyp_irq_invalid
	PUSH_REGS
	mov	x1, EXC_HYP_IRQ_SP0
	CALL_EXCEPTION_CFUNC do_bad_mode
	PULL_REGS

EXCEPTION_HANDLER hyp_fiq_invalid
	PUSH_REGS
	mov	x1, EXC_HYP_FIQ_SP0
	CALL_EXCEPTION_CFUNC do_bad_mode
	PULL_REGS

EXCEPTION_HANDLER hyp_error_invalid
	PUSH_REGS
	mov	x1, EXC_HYP_SERROR_SP0
	CALL_EXCEPTION_CFUNC do_bad_mode
	PULL_REGS

EXCEPTION_HANDLER hyp_sync
	PUSH_REGS
	mov	x1, EXC_HYP_SYNC_SPx
	CALL_EXCEPTION_CFUNC do_sync
	PULL_REGS

EXCEPTION_HANDLER hyp_irq
	PUSH_REGS
	mov	x1, EXC_HYP_IRQ_SPx
	CALL_EXCEPTION_CFUNC do_irq
	PULL_REGS

EXCEPTION_HANDLER hyp_fiq
	PUSH_REGS
	mov	x1, EXC_HYP_FIQ_SPx
	CALL_EXCEPTION_CFUNC do_bad_mode
	PULL_REGS

EXCEPTION_HANDLER hyp_error
	PUSH_REGS
	mov	x1, EXC_HYP_SERROR_SPx
	CALL_EXCEPTION_CFUNC do_bad_mode
	PULL_REGS

EXCEPTION_HANDLER guest_sync_a64
	PUSH_REGS
	mov	x1, EXC_GUEST_SYNC_A64
	CALL_EXCEPTION_CFUNC do_sync
	PULL_REGS

EXCEPTION_HANDLER guest_irq_a64
	PUSH_REGS
	mov	x1, EXC_GUEST_IRQ_A64
	CALL_EXCEPTION_CFUNC do_irq
	PULL_REGS

EXCEPTION_HANDLER guest_fiq_a64
	PUSH_REGS
	mov	x1, EXC_GUEST_FIQ_A64
	CALL_EXCEPTION_CFUNC do_bad_mode
	PULL_REGS

EXCEPTION_HANDLER guest_error_a64
	PUSH_REGS
	mov	x1, EXC_GUEST_SERROR_A64
	CALL_EXCEPTION_CFUNC do_bad_mode
	PULL_REGS

EXCEPTION_HANDLER guest_sync_a32
	PUSH_REGS
	mov	x1, EXC_GUEST_SYNC_A32
	CALL_EXCEPTION_CFUNC do_sync
	PULL_REGS

EXCEPTION_HANDLER guest_irq_a32
	PUSH_REGS
	mov	x1, EXC_GUEST_IRQ_A32
	CALL_EXCEPTION_CFUNC do_irq
	PULL_REGS

EXCEPTION_HANDLER guest_fiq_a32
	PUSH_REGS
	mov	x1, EXC_GUEST_FIQ_A32
	CALL_EXCEPTION_CFUNC do_bad_mode
	PULL_REGS

EXCEPTION_HANDLER guest_error_a32
	PUSH_REGS
	mov	x1, EXC_GUEST_SERROR_A32
	CALL_EXCEPTION_CFUNC do_bad_mode
	PULL_REGS

