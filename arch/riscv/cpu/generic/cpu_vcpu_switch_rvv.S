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
 * @file cpu_vcpu_switch_rvv.S
 * @author Jaromir Mikusik
 * @brief RISC-V 向量扩展（RVV）VCPU 上下文的底层保存/恢复函数
 * @details
 * 本文件实现向量寄存器组及向量控制状态寄存器（vtype、vl、vxrm、vxsat、
 * vstart、vcsr）的保存与恢复。
 *
 * 向量寄存器组采用按 vlenb 动态计算的缓冲区，每个寄存器组
 * （v0-v7、v8-v15、v16-v23、v24-v31）各占 vlenb 字节，使用
 * vs8r.v/vl8r.v 整组存取，避免逐寄存器操作带来的开销。
 *
 * 保存/恢复前会临时置位 SSTATUS.VS 域，确保向量单元处于可用状态；
 * 操作结束后恢复原始 SSTATUS 值。
 *
 * @note 本文件属于 MISRA-C:2012 的合规性偏差项：
 *       - 规则 1.2：内联汇编与汇编实现，MISRA 未覆盖；
 *       - 规则 2.7：汇编函数参数未显式使用（事实上的 ABI 参数）。
 */

#include <riscv_asm.h>
#include <riscv_encoding.h>
#include <arch_regs.h>


	.align 3
	.global __cpu_vcpu_rvv_save
/**
 * @brief 保存当前 VCPU 的向量上下文
 * @param a0 指向 VCPU 向量上下文结构体的指针（arch_regs 中的向量保存区）
 * @return 无
 * @details
 * 依次保存 vtype、vl、vxrm、vxsat、vstart、vcsr，随后跳过只读的
 * vlenb 字段并解引用后续指针字段，得到动态分配的向量寄存器缓冲区，
 * 最后按 vlenb 跨度依次保存 v0-v7、v8-v15、v16-v23、v24-v31。
 *
 * @note 执行前通过置位 SSTATUS.VS 使能向量单元，退出前恢复原值。
 */
__cpu_vcpu_rvv_save:
	csrr t6, CSR_SSTATUS
	li t1, SSTATUS_VS
	csrs CSR_SSTATUS, t1

    addi t1, a0, 0
    csrr t2, vtype
    REG_S t2, (t1)

    addi t1, t1, SZREG
    csrr t2, vl
    REG_S t2, (t1)

    addi t1, t1, SZREG
    csrr t2, vxrm
    REG_S t2, (t1)

    addi t1, t1, SZREG
    csrr t2, vxsat
    REG_S t2, (t1)

    addi t1, t1, SZREG
    csrr t2, vstart
    REG_S t2, (t1)

    addi t1, t1, SZREG
    csrr t2, vcsr
    REG_S t2, (t1)

    /* 跳过 vlenb：该字段只读，在 cpu_vcpu_rvv_init 中初始化一次后不再变化。
     * 再前进一个指针宽度并解引用，取得动态分配的向量寄存器缓冲区地址。
     */

    addi t1, t1, SZREG
    addi t1, t1, SZREG
    REG_L t1, (t1)

    csrr t3, vlenb
    slli t2, t3, 3
    vs8r.v  v0, (t1)
    add t1, t1, t2
    vs8r.v  v8, (t1)
    add t1, t1, t2
    vs8r.v  v16, (t1)
    add t1, t1, t2
    vs8r.v  v24, (t1)

	csrw CSR_SSTATUS, t6
    ret

	.align 3
	.global __cpu_vcpu_rvv_restore
/**
 * @brief 恢复指定 VCPU 的向量上下文
 * @param a0 指向 VCPU 向量上下文结构体的指针（arch_regs 中的向量保存区）
 * @return 无
 * @details
 * 先读取保存的 vtype 与 vl 并通过 vsetvl 一次性恢复（两者为只读 CSR，
 * 只能借助 vset*vl* 指令修改），随后恢复 vxrm、vxsat、vstart、vcsr，
 * 最后按 vlenb 跨度依次恢复 v0-v7、v8-v15、v16-v23、v24-v31。
 *
 * @note 执行前通过置位 SSTATUS.VS 使能向量单元，退出前恢复原值。
 */
__cpu_vcpu_rvv_restore:
	csrr t6, CSR_SSTATUS
	li t1, SSTATUS_VS
	csrs CSR_SSTATUS, t1

    addi t1, a0, 0
    /* vl 与 vtype 为只读 CSR，只能通过 vset*vl* 指令写入，
     * 因此同时装载 vtype 与 vl 后一并设置。
     */
    REG_L t2, (t1)
    addi t1, t1, SZREG
    REG_L t3, (t1)
    vsetvl zero, t3, t2

    addi t1, t1, SZREG
    REG_L t2, (t1)
    csrw vxrm, t2

    addi t1, t1, SZREG
    REG_L t2, (t1)
    csrw vxsat, t2

    addi t1, t1, SZREG
    REG_L t2, (t1)
    csrw vstart, t2

    addi t1, t1, SZREG
    REG_L t2, (t1)
    csrw vcsr, t2

    /* 跳过 vlenb：该字段只读，在 cpu_vcpu_rvv_init 中初始化一次后不再变化。
     * 再前进一个指针宽度并解引用，取得动态分配的向量寄存器缓冲区地址。
     */

    addi t1, t1, SZREG
    addi t1, t1, SZREG
    REG_L t1, (t1)

    csrr t3, vlenb
    slli t2, t3, 3
    vl8r.v  v0, (t1)
    add t1, t1, t2
    vl8r.v  v8, (t1)
    add t1, t1, t2
    vl8r.v  v16, (t1)
    add t1, t1, t2
    vl8r.v  v24, (t1)

	csrw CSR_SSTATUS, t6
    ret

