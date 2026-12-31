/**
 * Copyright (c) 2012 Anup Patel.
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
 * @brief ARMv7a（VE，含 HYP 扩展）的启动、复位与异常入口
 *
 * @details 包含主/从 CPU 启动流程、位置无关的代码自重定位、HYP 模式下的
 *          MAIR/HTCR/HTTBR/VTCR 等控制寄存器初始化、数据拷贝例程 _copy，
 *          以及 ARMv7 异常向量表与保存/恢复寄存器现场的汇编宏。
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
	/* r4 -> 加载起始地址
	 * r5 -> 加载结束地址
	 * r6 -> 执行起始地址
	 * r7 -> 执行结束地址
	 */
	add	r4, pc, #-0x8
	ldr	r6, __exec_start
	ldr	r7, __exec_end
	sub	r3, r7, r6
	add	r5, r4, r3

	/* 保存启动寄存器 0（即 r0） */
	ldr	r3, __boot_reg0
	sub	r3, r3, r6
	add	r3, r3, r4
	str	r0, [r3]

	/* 保存启动寄存器 1（即 r1） */
	ldr	r3, __boot_reg1
	sub	r3, r3, r6
	add	r3, r3, r4
	str	r1, [r3]

	/* 保存启动寄存器 2（即 r2） */
	ldr	r3, __boot_reg2
	sub	r3, r3, r6
	add	r3, r3, r4
	str	r2, [r3]

	/* 确认当前处于 HYP（Hypervisor）模式 */
	mrs	r0, cpsr_all
	and	r0, r0, #(CPSR_MODE_MASK)
	cmp	r0, #(CPSR_MODE_HYPERVISOR)
	blne	_start_hang

	/* 按加载地址写回加载起始与结束地址 */
	ldr	r0, __load_start
	sub	r0, r0, r6
	add	r0, r0, r4
	str	r4, [r0]
	ldr	r0, __load_end
	sub	r0, r0, r6
	add	r0, r0, r4
	str	r5, [r0]

	/* 执行起始地址未按 4KB 对齐则挂死 */
	mov	r0, r6
	bfc	r0, #0, #12
	cmp	r0, r6
	blt	_start_hang

	/* 执行结束地址未按 4KB 对齐则挂死 */
	mov	r0, r7
	bfc	r0, #0, #12
	cmp	r0, r7
	blt	_start_hang

	/* 清零 BSS 段 */
	mov	r0, #0
	ldr	r1, __bss_start
	sub	r1, r1, r6
	add	r1, r1, r4
	ldr	r2, __bss_end
	sub	r2, r2, r6
	add	r2, r2, r4
_bss_zero:
	str	r0, [r1], #4
	cmp	r1, r2
	blt	_bss_zero

align_4k_boundary:
	/* 加载起始地址未按 4KB 对齐时，把整体代码搬移到 4KB 边界 */
	mov	r0, r4
	bfc	r0, #0, #12
	cmp	r0, r4
	beq	_start_mmu_init
_start_relocate:
	/* 先把 _copy 例程搬到加载结束地址之后 */
	ldr	r0, __copy_start
	ldr	r1, __copy_end
	sub	r2, r1, r0
	sub	r0, r0, r6
	add	r0, r0, r4
	mov	r1, r5
	bl	_copy
	/* 用刚搬移好的 _copy 把整段代码搬到 4KB 对齐地址 */
	mov	r0, r4
	mov	r1, r5
	sub	r2, r5, r4
	mov	r1, r4
	bfc	r1, #0, #12
	bl	_start_nextpc1
_start_nextpc1:
	add	lr, lr, #16
	sub	lr, lr, r4
	add	lr, lr, r1
	bx	r5
	/* Update load start and load end
	 * r4 -> 新的加载起始地址
	 * r5 -> 新的加载结束地址
	 */
	mov	r0, r4
	bfc	r0, #0, #12
	sub	r1, r4, r0
	sub	r4, r4, r1
	sub	r5, r5, r1
	ldr	r0, __load_start
	sub	r0, r0, r6
	add	r0, r0, r4
	str	r4, [r0]
	ldr	r0, __load_end
	sub	r0, r0, r6
	add	r0, r0, r4
	str	r5, [r0]

	/*
	 * _start_mmu_init：用 C 代码和临时栈建立初始翻译表（TTBL）
	 */
_start_mmu_init:
	/* 按加载地址设置临时栈 */
	ldr	sp, __hvc_stack_end
	sub	sp, sp, r6
	add	sp, sp, r4
	/* AAPCS：保证 SP 严格按 64 位对齐 */
	sub	sp, sp, #8
	bic	sp, sp, #7
	/* 准备页表建立例程的入参：加载起止、执行起始与启动寄存器 2 */
	mov	r0, r4
	mov	r1, r5
	mov	r2, r6
	ldr     r3, __boot_reg2
	sub     r3, r3, r6
	add     r3, r3, r4
	ldr     r3, [r3]
	bl	_setup_initial_ttbl
	/* 把 HTTBR 值改写为按加载地址重定位后的页表基址 */
	ldr	r0, __httbr_set
	sub	r0, r0, r6
	add	r0, r0, r4
	str	r0, __httbr_set
	b	_start_secondary_nopen

#ifdef CONFIG_SMP
	.align	3
__start_secondary_smp_id:
	.word	start_secondary_smp_id
	.align	3
__start_secondary_pen_release:
	.word	start_secondary_pen_release

	/*
	 * 从 CPU 启动代码
	 */
_start_secondary:
	/*
	 * 这里为平台提供“等待区”（holding pen）：在主机准备就绪之前，
	 * 把所有从核保持在此循环中等待。
	 */
	mrc     p15, 0, r0, c0, c0, 5
	ldr     r1, =MPIDR_HWID_BITMASK
	and	r0, r0, r1

	/* 计算 secondary_holding_pen_release 的加载地址 */
	ldr	r1, __start_secondary_pen_release
	ldr	r2, __exec_start
	ldr	r3, _load_start
	sub	r1, r1, r2
	add	r1, r1, r3
	sev
pen:	wfe
	ldr	r4, [r1]
	cmp	r4, r0
	bne	pen
#endif

	/*
	 * 注意：从这里开始，主 CPU 与从 CPU 的启动流程相同。
	 */
_start_secondary_nopen:
	/* 确认当前处于 HYP（Hypervisor）模式 */
	mrs	r0, cpsr_all
	and	r0, r0, #(CPSR_MODE_MASK)
	cmp	r0, #(CPSR_MODE_HYPERVISOR)
	blne	_start_hang
	/* 设置 HYP 模式的 MAIR0 与 MAIR1 */
	ldr	r0, __hmair0_set
	mcr     p15, 4, r0, c10, c2, 0
	ldr	r0, __hmair1_set
	mcr     p15, 4, r0, c10, c2, 1
	/* 设置 HYP 模式翻译控制寄存器 HTCR（先清除位域再置位） */
	ldr	r1, __htcr_set
	ldr	r2, __htcr_clear
	mrc     p15, 4, r3, c2, c0, 2
	and	r3, r3, r2
	orr	r3, r3, r1
	mcr     p15, 4, r3, c2, c0, 2
	/* 设置 HYP 模式翻译基址寄存器 HTTBR（高半部分固定为 0） */
	ldr	r0, __httbr_set
	mov	r1, #0x0
	mcrr     p15, 4, r0, r1, c2
	/* 设置 HYP 模式 Stage-2 翻译控制寄存器 VTCR */
	ldr	r1, __vtcr_set
	ldr	r2, __vtcr_clear
	mrc     p15, 4, r3, c2, c1, 2
	and	r3, r3, r2
	orr	r3, r3, r1
	mcr     p15, 4, r3, c2, c1, 2
	/* 设置初始异常向量基址 HVBAR */
	ldr	r1, __init_vect
	mcr     p15, 4, r1, c12, c0, 0
	/* 设置 HYP 模式系统控制寄存器（proc_setup 返回待写入的值） */
	bl	proc_setup
	dsb
	isb
	mcr     p15, 4, r0, c1, c0, 0
	dsb
	isb
	/* 正常情况下不应执行到这里，否则一直自旋 */
_start_hang:
	b	.

/*
 * HYP 模式 HMAIR0 取值：HMAIR0(val, idx) 把属性值 val 放到属性索引 idx 对应
 * 的字节位置。此处四项传入的属性值均为 0x00，故本字段实际等于 0，
 * 即属性索引 0-3 全部编码为 0x00（Device nGnRnE）。
 */
__hmair0_set:
	.word (HMAIR0(0x00, AINDEX_DEVICE_nGnRnE) | \
	       HMAIR0(0x00, AINDEX_DEVICE_nGnRE) | \
	       HMAIR0(0x00, AINDEX_DEVICE_nGRE) | \
	       HMAIR0(0x00, AINDEX_DEVICE_GRE))
/* HYP 模式 HMAIR1 取值：属性索引 4/5/6 分别为普通写通(0xbb)、写回(0xff)、不可缓存(0x44) */
__hmair1_set:
	.word (HMAIR1(0xbb, AINDEX_NORMAL_WT) | \
	       HMAIR1(0xff, AINDEX_NORMAL_WB) | \
	       HMAIR1(0x44, AINDEX_NORMAL_NC))
/* HTCR 需要先清零的位域：T0SZ、ORGN0、IRGN0、SH0 */
__htcr_clear:
	.word ~(HTCR_T0SZ_MASK | \
		HTCR_ORGN0_MASK | \
		HTCR_IRGN0_MASK | \
		HTCR_SH0_MASK)
/* HTCR 需要置位的位域：外部共享、写回/写分配缓存策略 */
__htcr_set:
	.word ((0x1 << HTCR_ORGN0_SHIFT) | \
	       (0x1 << HTCR_IRGN0_SHIFT) | \
	       (0x3 << HTCR_SH0_SHIFT))
/* HTTBR 的 Stage-1 页表根地址（启动期会被改写为其加载地址） */
__httbr_set:
	.word stage1_page_table_root
/* VTCR 需要先清零的位域：T0SZ、S、SL0、ORGN0、IRGN0、SH0 */
__vtcr_clear:
	.word ~(VTCR_T0SZ_MASK | \
		VTCR_S_MASK | \
		VTCR_SL0_MASK | \
		VTCR_ORGN0_MASK | \
		VTCR_IRGN0_MASK | \
		VTCR_SH0_MASK)
/* VTCR 需要置位的位域：39 位 IPA 地址空间、Stage-2 翻译从 Level1 开始 */
__vtcr_set:
	.word ((VTCR_T0SZ_VAL(39)) | \
	       (VTCR_S_VAL(39)) | \
	       (VTCR_SL0_L1) | \
	       (0x1 << VTCR_ORGN0_SHIFT) | \
	       (0x1 << VTCR_IRGN0_SHIFT) | \
	       (0x3 << VTCR_SH0_SHIFT))

/*
 * 下表每项给出“符号 -> 其加载地址存储单元”，供位置无关的启动代码
 * 先用执行地址换算出加载地址后再读写真实存储单元。
 */
__boot_reg0:
	.word _boot_reg0
__boot_reg1:
	.word _boot_reg1
__boot_reg2:
	.word _boot_reg2
__exec_start:
	.word _code_start /* VMM 代码段执行起始地址 */
__exec_end:
	.word _code_end /* VMM 代码段执行结束地址 */
__load_start:
	.word _load_start /* 加载起始地址存储单元 */
__load_end:
	.word _load_end /* 加载结束地址存储单元 */
__bss_start:
	.word _bss_start /* BSS 段起始地址 */
__bss_end:
	.word _bss_end /* BSS 段结束地址 */
__copy_start:
	.word _copy /* 数据拷贝例程起始地址 */
__copy_end:
	.word _copy_end /* 数据拷贝例程结束地址 */

	/*
	 * 引导程序传入的启动寄存器 0
	 */
	.globl _boot_reg0
_boot_reg0:
	.word 0x0

	/*
	 * 引导程序传入的启动寄存器 1
	 */
	.globl _boot_reg1
_boot_reg1:
	.word 0x0

	/*
	 * 引导程序传入的启动寄存器 2
	 */
	.globl _boot_reg2
_boot_reg2:
	.word 0x0

	/*
	 * 镜像加载起始地址存储单元
	 */
	.globl _load_start
_load_start:
	.word 0x0

	/*
	 * 镜像加载结束地址存储单元
	 */
	.globl _load_end
_load_end:
	.word 0x0

	/**
	 * @brief 将数据从源地址拷贝到目的地址
	 *
	 * @param r0 源地址
	 * @param r1 目的地址
	 * @param r2 待拷贝的字节数
	 * @return r0 返回请求拷贝的字节数（原始 r2 值）
	 *
	 * @details 剩余长度不小于 16 字节时用 ldmia/stmia 一次搬 4 个字，
	 *          否则一次搬 1 个字，直到剩余长度减到 0；因此调用方应保证
	 *          长度与地址均为 4 字节对齐，不会做尾部零散字节处理。
	 *          启动阶段的自重定位依赖本例程，故先把它搬到加载结束
	 *          地址之后再使用。
	 */
	.section .entry, "ax", %progbits
	.globl _copy
_copy:
	mov	r3, r2
_copy_loop:
	cmp	r3, #0
	beq	_copy_done
	cmp	r3, #16
	bge	_copy_chunk
_copy_word:
	ldmia	r0!, {r8}
	stmia	r1!, {r8}
	sub	r3, r3, #4
	b	_copy_loop
_copy_chunk:
	ldmia	r0!, {r8 - r11}
	stmia	r1!, {r8 - r11}
	sub	r3, r3, #16
	b	_copy_loop
_copy_done:
	mov	r0, r2
	bx	lr
_copy_end:

	/*
	 * 异常向量表
	 */

	/*
	 * 初始向量表：HVBAR 在 MMU 开启前指向此处，8 个表项一律跳转到
	 * _reset，保证早期异常也能回到复位流程。
	 */
	.section .entry, "ax", %progbits
	.balign	256
	.globl _init_vect
_init_vect:
	ldr	pc, __init_reset
	ldr	pc, __init_reset
	ldr	pc, __init_reset
	ldr	pc, __init_reset
	ldr	pc, __init_reset
	ldr	pc, __init_reset
	ldr	pc, __init_reset
	ldr	pc, __init_reset
__init_vect:
	.word _init_vect
__init_reset:
	.word _reset

	/*
	 * 正式异常向量表（ARMv7 经典 8 项布局）：每项是一条从紧随其后的
	 * 字表取地址并赋给 pc 的指令，表项依次为复位、未定义指令、软中断、
	 * 预取中止、数据中止、HYP 陷阱、IRQ、FIQ。
	 */
	.section .entry, "ax", %progbits
	.balign	256
	.globl _start_vect
_start_vect:
	ldr	pc, __reset
	ldr	pc, __undefined_instruction
	ldr	pc, __software_interrupt
	ldr	pc, __prefetch_abort
	ldr	pc, __data_abort
	ldr	pc, __hypervisor_trap
	ldr	pc, __irq
	ldr	pc, __fiq
__reset:
	.word _reset
__undefined_instruction:
	.word _undef_inst
__software_interrupt:
	.word _soft_irq
__prefetch_abort:
	.word _prefetch_abort
__data_abort:
	.word _data_abort
__hypervisor_trap:
	.word _hyp_trap
__irq:
	.word _irq
__fiq:
	.word _fiq
	.global _end_vect
_end_vect:
	b	.

	/*
	 * 异常处理栈结束地址
	 */
__hvc_stack_end:
	.word _hvc_stack_end

	/*
	 * HYP 模式初始设置：
	 * set 为需要置位的 HCR 默认位；clear 为 ~(0x0) 即全 1 掩码，
	 * 因此读取回的 HCR 全部保留，只做“或”操作。
	 */
__hcr_initial_set:
	.word HCR_DEFAULT_BITS
__hcr_initial_clear:
	.word ~(0x0)

	/*
	 * 复位异常处理入口
	 * 在启动 Xvisor 之前复位硬件状态。
	 */
	.globl _reset
_reset:
#ifdef CONFIG_SMP
	/* 为当前处理器设置 SMP ID */
	ldr	r1, __start_secondary_smp_id
	ldr	r0, [r1]
	bl	proc_setup_smp_id
#endif
	/* 清空 lr */
	mov 	lr, #0
	/* 清空用于临时工作的寄存器 */
	mov	r0, #0
	mov	r1, #0
	mov	r2, #0
	/* 屏蔽 IRQ 与 FIQ */
	mrs	r0, cpsr_all
	orr	r0, r0, #(CPSR_IRQ_DISABLED | CPSR_FIQ_DISABLED)
	msr	cpsr_cxsf, r0
	/* 设置 HYP 模式栈；SMP 下按 SMP ID 从栈末端切出各自的异常栈 */
	ldr	sp, __hvc_stack_end
#ifdef CONFIG_SMP
	bl	arch_smp_id
	mov	r1, #CONFIG_IRQ_STACK_SIZE
	mul	r1, r1, r0
	sub	sp, sp, r1
#endif
	/* AAPCS：保证 SP 严格按 64 位对齐 */
	sub	sp, sp, #8
	bic	sp, sp, #7
	/* HYP 模式初始配置：合并 HCR 默认位 */
	ldr	r1, __hcr_initial_set
	ldr	r2, __hcr_initial_clear
	mrc     p15, 4, r0, c1, c1, 0
	and	r0, r0, r2
	orr	r0, r0, r1
	mcr     p15, 4, r0, c1, c1, 0
	/* 调用 CPU 初始化函数 */
	b	cpu_init
	/* 正常情况下不应执行到这里，否则一直自旋 */
	b	.

	/*
	 * 异常处理入口使用的辅助宏
	 */
	/**
	 * @brief 定义一个按 32 字节对齐的异常处理入口标号
	 *
	 * @param irqname 入口标号名（供向量表字表引用）
	 */
.macro EXCEPTION_HANDLER irqname
	.align 5
\irqname:
.endm

	/**
	 * @brief 把寄存器现场压入当前栈
	 *
	 * @details 依次保存 SP/LR、R0-R12，然后读取 SPSR 与 ELR_HYP 并压栈，
	 *          形成 C 处理函数可用的寄存器帧；帧基址即当前 SP。
	 */
/* Push registers on stack */
.macro PUSH_REGS
	push	{sp, lr}
	push	{r0-r12}
	mrs	r0, spsr_all
	mrs	r1, elr_hyp
	push	{r0, r1}
.endm

	/**
	 * @brief 以栈帧指针为参数调用 C 异常处理函数
	 *
	 * @param cfunc C 处理函数标号，形如 do_xxx(void *regs)
	 *
	 * @details r0 传入寄存器帧基址（当前 SP）。
	 */
/* Call C function to handle exception */
.macro CALL_EXCEPTION_CFUNC cfunc
	mov	r0, sp
	bl	\cfunc
.endm

	/**
	 * @brief 从栈恢复 SPSR/ELR 与通用寄存器现场，并以 eret 返回
	 *
	 * @details 与 PUSH_REGS 相反：先弹出 SPSR/ELR 写回 spsr_all 与
	 *          elr_hyp，再用 ldm 从帧基址一次性还原 R0-R14（含 SP 与 LR），
	 *          最后执行 eret 退出异常。
	 */
/* Pull registers from stack */
.macro PULL_REGS
	pop	{r0, r1}
	msr	spsr_all, r0
	msr	elr_hyp, r1
	ldm	sp, {r0-r14}
	eret
.endm

	/*
	 * 未定义指令异常处理入口
	 * 说明：在 HYP 模式下执行非法指令时会进入本异常
	 */
EXCEPTION_HANDLER _undef_inst
	PUSH_REGS
	CALL_EXCEPTION_CFUNC do_undef_inst
	PULL_REGS

	/*
	 * 软件中断异常处理入口
	 * 说明：在 HYP 模式下执行 hvc 或 svc 指令时会进入本异常
	 */
EXCEPTION_HANDLER _soft_irq
	PUSH_REGS
	CALL_EXCEPTION_CFUNC do_soft_irq
	PULL_REGS

	/*
	 * 预取中止异常处理入口
	 * 说明：在 HYP 模式下从非法地址取指时会进入本异常
	 */
EXCEPTION_HANDLER _prefetch_abort
	PUSH_REGS
	CALL_EXCEPTION_CFUNC do_prefetch_abort
	PULL_REGS

	/*
	 * 数据中止异常处理入口
	 * 说明：在 HYP 模式下访问非法地址时会进入本异常
	 */
EXCEPTION_HANDLER _data_abort
	PUSH_REGS
	CALL_EXCEPTION_CFUNC do_data_abort
	PULL_REGS

	/*
	 * HYP 陷阱异常处理入口
	 * 说明：只有需要为客户机提供服务（陷阱到 HYP 模式）时才会进入本异常
	 */
EXCEPTION_HANDLER _hyp_trap
	PUSH_REGS
	CALL_EXCEPTION_CFUNC do_hyp_trap
	PULL_REGS

	/*
	 * IRQ 异常处理入口
	 * 说明：只有物理 IRQ 被路由到 HYP 模式时才会进入本异常
	 */
EXCEPTION_HANDLER _irq
	PUSH_REGS
	CALL_EXCEPTION_CFUNC do_irq
	PULL_REGS

	/*
	 * FIQ 异常处理入口
	 * 说明：只有物理 FIQ 被路由到 HYP 模式时才会进入本异常
	 */
EXCEPTION_HANDLER _fiq
	PUSH_REGS
	CALL_EXCEPTION_CFUNC do_fiq
	PULL_REGS

