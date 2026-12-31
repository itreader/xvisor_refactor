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
 * @file cpu_proc.S
 * @author Anup Patel (anup@brainfault.org)
 * @brief CPU 相关的底层特殊函数
 *
 * @details 提供 SMP ID 的读取/设置，以及孤立的 VCPU 抢占处理入口。
 *          SMP ID 保存在每 CPU 的 scratch 暂存区中。
 */

#include <riscv_asm.h>

#ifdef CONFIG_SMP
	/**
	 * @brief 获取当前处理器的 SMP ID
	 *
	 * @return a0 返回当前处理器的 SMP ID
	 *
	 * @details 通过 sscratch 取得 scratch 暂存区，再读取其中的
	 *          SMP ID 字段；tp 寄存器会被临时保存和恢复。
	 */
	.globl arch_smp_id
arch_smp_id:
	addi	sp, sp, -(__SIZEOF_POINTER__)
	REG_S	tp, (sp)
	csrr	tp, sscratch
	REG_L	a0, RISCV_SCRATCH_SMP_ID_OFFSET(tp)
	REG_L	tp, (sp)
	addi	sp, sp, __SIZEOF_POINTER__
	ret

	/**
	 * @brief 设置当前处理器的 SMP ID
	 *
	 * @param a0 要写入的 SMP ID
	 */
	.globl proc_setup_smp_id
proc_setup_smp_id:
	csrr	tp, sscratch
	REG_S	a0, RISCV_SCRATCH_SMP_ID_OFFSET(tp)
	ret
#endif

	/**
	 * @brief 处理孤立的 VCPU 抢占
	 *
	 * @details 向地址 0 写入 0，故意触发异常，用于暴露
	 *          非法或孤立的抢占路径。
	 */
	.globl arch_vcpu_preempt_orphan
arch_vcpu_preempt_orphan:
	REG_S	zero, (zero)
	ret
