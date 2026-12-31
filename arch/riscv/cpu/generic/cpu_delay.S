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
 * @file cpu_delay.S
 * @author Anup Patel (anup@brainfault.org)
 * @brief 延时函数的底层汇编实现
 *
 * @details 分别实现基于循环计数的忙等待延时，以及把循环计数
 *          换算为机器周期数的辅助函数。
 */

#include <riscv_asm.h>

	/**
	 * @brief 执行指定次数的空循环
	 *
	 * @param a0 循环次数，每次减 1，减到 0 时返回
	 */
	.globl arch_delay_loop
arch_delay_loop:
	addi	a0, a0, -1
	bgtz	a0, arch_delay_loop
	ret

	/**
	 * @brief 将延时循环计数换算为机器周期数
	 *
	 * @param a0 延时循环计数
	 * @return a0 返回换算后的机器周期数（循环计数 × 2）
	 */
	.globl arch_delay_loop_cycles
arch_delay_loop_cycles:
	addi	sp, sp, -(__SIZEOF_POINTER__)
	REG_S	a1, (sp)
	li	a1, 2
	mul	a0, a0, a1
	REG_L	a1, (sp)
	addi	sp, sp, __SIZEOF_POINTER__
	ret
