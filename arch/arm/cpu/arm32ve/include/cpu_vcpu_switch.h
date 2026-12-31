/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file cpu_vcpu_switch.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Header file for low-level VCPU context switching functions
 */
#ifndef _CPU_VCPU_SWITCH_H__
#define _CPU_VCPU_SWITCH_H__

#include <arch_regs.h>

/**
 * @brief 保存虚拟 CPU 的各模式银行寄存器
 *
 * @param[out] bnk 银行寄存器上下文（struct arm_priv_banked），用于接收读出的寄存器值
 *
 * @details 低层汇编实现：在 HYP 模式下用 MRS 依次读取 USR/SVC/ABT/UND/IRQ
 *          各模式的 SP、LR、SPSR，以及 FIQ 模式的银行通用寄存器、SP、LR、
 *          SPSR，并按结构体偏移写入 bnk。
 */
void cpu_vcpu_banked_regs_save(struct arm_priv_banked *bnk);

/**
 * @brief 恢复虚拟 CPU 的各模式银行寄存器
 *
 * @param[in] bnk 银行寄存器上下文（struct arm_priv_banked），提供待写回的寄存器值
 *
 * @details 低层汇编实现：与 cpu_vcpu_banked_regs_save() 相反，从 bnk 读出
 *          各模式寄存器值后用 MSR 写回对应银行寄存器。
 */
void cpu_vcpu_banked_regs_restore(struct arm_priv_banked *bnk);

/**
 * @brief 保存虚拟 CPU 的 CP15 系统寄存器
 *
 * @param[out] cp15 CP15 寄存器上下文（struct arm_priv_cp15），用于接收读出的寄存器值
 *
 * @details 低层汇编实现：用 MRC/MRRC 从当前硬件读取 CP15 寄存器
 *          （系统控制、翻译表基址、域访问控制、故障状态、故障地址、
 *          PRRR/NMRR、向量表基址、contextidr 与 TLS 等）写入 cp15。
 */
void cpu_vcpu_cp15_regs_save(struct arm_priv_cp15 *cp15);

/**
 * @brief 恢复虚拟 CPU 的 CP15 系统寄存器
 *
 * @param[in] cp15 CP15 寄存器上下文（struct arm_priv_cp15），提供待写回的寄存器值
 *
 * @details 低层汇编实现：用 MCR/MCRR 把 cp15 中保存的寄存器值写回硬件，
 *          恢复顺序与 cpu_vcpu_cp15_regs_save() 一致。
 */
void cpu_vcpu_cp15_regs_restore(struct arm_priv_cp15 *cp15);

/**
 * @brief 保存虚拟 CPU 的 VFP 寄存器
 *
 * @param[out] vfp VFP 寄存器上下文（struct arm_priv_vfp），用于接收读出的寄存器值
 *
 * @details 低层汇编实现：先保存 FPEXC，再临时置位 FPEXC.EN 强制使能 FPU，
 *          依次保存 FPSCR、FPINST、FPINST2（后两者按 FPEXC 的 EX/FP2V 标志
 *          决定是否保存）以及 D0-D15；若 MVFR0 显示支持 32 个 64 位寄存器，
 *          还会额外保存 D16-D31。返回前把 FPU 恢复为原来的关闭状态。
 */
void cpu_vcpu_vfp_regs_save(struct arm_priv_vfp *vfp);

/**
 * @brief 恢复虚拟 CPU 的 VFP 寄存器
 *
 * @param[in] vfp VFP 寄存器上下文（struct arm_priv_vfp），提供待写回的寄存器值
 *
 * @details 低层汇编实现：先按保存的 FPEXC 临时使能 FPU，用 LDC/LDCL 恢复
 *          D0-D15（支持时再恢复 D16-D31），随后写回 FPINST、FPINST2、
 *          FPSCR，最后用保存的 FPEXC 原值恢复 FPEXC。
 */
void cpu_vcpu_vfp_regs_restore(struct arm_priv_vfp *vfp);

#endif /* _CPU_VCPU_SWITCH_H */
