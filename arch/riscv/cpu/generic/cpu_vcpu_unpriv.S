/**
 * Copyright (c) 2019 Western Digital Corporation or its affiliates.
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
 * @file cpu_vcpu_unpriv.S
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief RISC-V 非特权内存访问的底层实现
 *
 * @details 使用 HLV/HSV 系列指令在客户机地址空间中读取指令或数据。
 *          访问前临时替换 STVEC 指向本文件的陷阱处理器，访问失败时
 *          把 sepc/scause/stval/htval/htinst 记录到 VCPU 陷阱帧中。
 */

#include <cpu_vcpu_trap.h>
#include <riscv_asm.h>
#include <riscv_encoding.h>

	/**
	 * @brief 记录陷阱信息并跳过触发陷阱的指令
	 *
	 * @param __insn_len 触发陷阱指令的长度（2 或 4 字节）
	 * @param __ttmp 临时寄存器
	 * @param __taddr 指向 VCPU 陷阱帧的寄存器
	 *
	 * @details 保存 SEPC、SCAUSE、STVAL、HTVAL、HTINST 到陷阱帧，
	 *          将 SEPC 前移指令长度后执行 sret 返回。
	 */
.macro TRAP_HANDLER __insn_len __ttmp, __taddr
	csrr	\__ttmp, CSR_SEPC
	REG_S	\__ttmp, RISCV_VCPU_TRAP_SEPC(\__taddr)
	addi	\__ttmp, \__ttmp, \__insn_len
	csrw	CSR_SEPC, \__ttmp
	csrr	\__ttmp, CSR_SCAUSE
	REG_S	\__ttmp, RISCV_VCPU_TRAP_SCAUSE(\__taddr)
	csrr	\__ttmp, CSR_STVAL
	REG_S	\__ttmp, RISCV_VCPU_TRAP_STVAL(\__taddr)
	csrr	\__ttmp, CSR_HTVAL
	REG_S	\__ttmp, RISCV_VCPU_TRAP_HTVAL(\__taddr)
	csrr	\__ttmp, CSR_HTINST
	REG_S	\__ttmp, RISCV_VCPU_TRAP_HTINST(\__taddr)
	sret
.endm

	/**
	 * @brief 安装临时陷阱处理器
	 *
	 * @param __insn_len 触发陷阱指令的长度
	 * @param __stvec 用于保存原 STVEC 的寄存器
	 * @param __ttmp 临时寄存器
	 * @param __taddr 指向 VCPU 陷阱帧的寄存器
	 */
.macro SETUP_TRAP __insn_len, __stvec, __ttmp, __taddr
	/* 切换到临时异常处理器 */
	la	\__stvec, 998f
	csrrw	\__stvec, CSR_STVEC, \__stvec
	j	999f

	/* 临时异常处理器 */
	.align 2
998:
	TRAP_HANDLER \__insn_len, \__ttmp, \__taddr
999:
.endm

	/**
	 * @brief 恢复原来的陷阱处理器
	 *
	 * @param __stvec 保存原 STVEC 的寄存器
	 */
.macro RESTORE_TRAP __stvec
	/* 恢复异常处理器 */
	csrw	CSR_STVEC, \__stvec
.endm

	/**
	 * @brief 建立非特权访问环境
	 *
	 * @param __insn_len 访问指令的长度
	 * @param __stvec 用于保存原 STVEC 的寄存器
	 * @param __ttmp 临时寄存器
	 * @param __taddr 指向 VCPU 陷阱帧的寄存器
	 */
.macro SETUP_UNPRIV __insn_len, __stvec, __ttmp, __taddr
	/* 设置陷阱处理器 */
	SETUP_TRAP \__insn_len, \__stvec, \__ttmp, \__taddr
.endm

	/**
	 * @brief 清理非特权访问环境
	 *
	 * @param __stvec 保存原 STVEC 的寄存器
	 */
.macro CLEANUP_UNPRIV __stvec
	/* 恢复陷阱处理器 */
	RESTORE_TRAP \__stvec
.endm

	/**
	 * @brief 非特权访问的通用陷阱处理入口
	 */
	.align 3
	.global __cpu_vcpu_unpriv_trap_handler
__cpu_vcpu_unpriv_trap_handler:
	TRAP_HANDLER 4, t0, t1

	/**
	 * @brief 从客户机内存读取一条指令
	 *
	 * @param a0 客户机虚拟地址；返回读取到的指令
	 * @param a1 指向 VCPU 陷阱帧的指针
	 * @return a0 返回指令内容（16 位或 32 位）
	 *
	 * @details 先读取半字并检查低两位判断指令长度；若为 32 位
	 *          指令，再读取高半字并拼接。仅使用 t2-t6 临时寄存器。
	 */
	.align 3
	.global __cpu_vcpu_unpriv_read_insn
__cpu_vcpu_unpriv_read_insn:
	/* 建立非特权访问环境 */
	SETUP_UNPRIV 4, t0, t1, a1

	/*
	 * 读取指令（仅可使用 t2、t3、t4、t5、t6 寄存器）
	 */
	add	t5, a0, zero
	hlvx.hu a0, (t5)
	andi	t6, a0, 3
	addi	t6, t6, -3
	bne	t6, zero, 2f
	addi	t5, t5, 2
	hlvx.hu t6, (t5)
	sll	t6, t6, 16
	add	a0, a0, t6
2:

	/* 清理非特权访问环境 */
	CLEANUP_UNPRIV t0

	/* 返回 C 代码 */
	ret

	/**
	 * @brief 从客户机内存读取一个机器字
	 *
	 * @param a0 客户机虚拟地址；返回读取到的数据
	 * @param a1 指向 VCPU 陷阱帧的指针
	 * @return a0 返回读取到的数据
	 *
	 * @details 64 位平台使用 HLV.D，32 位平台使用 HLV.W。
	 */
	.align 3
	.global __cpu_vcpu_unpriv_read_ulong
__cpu_vcpu_unpriv_read_ulong:
	/* 建立非特权访问环境 */
	SETUP_UNPRIV 2, t0, t1, a1

	/*
	 * 读取数据（仅可使用 t2、t3、t4、t5、t6 寄存器）
	 */
#ifdef CONFIG_64BIT
	hlv.d a0, (a0)
#else
	hlv.w a0, (a0)
#endif

	/* 清理非特权访问环境 */
	CLEANUP_UNPRIV t0

	/* 返回 C 代码 */
	ret
