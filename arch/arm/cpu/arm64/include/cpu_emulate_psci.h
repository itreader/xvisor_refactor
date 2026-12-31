/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file cpu_emulate_psci.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief CPU specific functions for PSCI Emulation
 */

#ifndef __CPU_EMULATE_PSCI_H__
#define __CPU_EMULATE_PSCI_H__

#include <cpu_defines.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_helper.h>
#include <vmm_types.h>

/**
 * @brief 获取客户机协商的 PSCI 版本
 *
 * @param vcpu 发起 PSCI 调用的虚拟 CPU
 * @return 客户机私有数据中的 psci_version（1 表示 PSCI v0.1，其余按 v0.2 处理）
 */
static inline uint32_t emulate_psci_version(vmm_vcpu_t *vcpu)
{
    return arm_guest_private(vcpu->guest)->psci_version;
}

/**
 * @brief 判断虚拟 CPU 当前是否运行在 AArch32 模式
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @param regs 虚拟 CPU 的寄存器上下文，提供 pstate
 * @return pstate 的 PSR_MODE32 位置位时返回 TRUE，否则返回 FALSE
 */
static inline bool emulate_psci_is_32bit(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    return (regs->pstate & PSR_MODE32) ? TRUE : FALSE;
}

/**
 * @brief 将虚拟 CPU 的目标状态置为 Thumb 态
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @param regs 虚拟 CPU 的寄存器上下文，在其 pstate 上置 CPSR_THUMB_ENABLED 位
 *
 * @details 用于处理 PSCI CPU_ON 携带 Thumb2 入口地址的场景。
 */
static inline void emulate_psci_set_thumb(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    regs->pstate |= CPSR_THUMB_ENABLED;
}

/**
 * @brief 判断虚拟 CPU 当前是否使用大端字节序
 *
 * @param vcpu 目标虚拟 CPU（AArch64 分支通过硬件寄存器判断，未使用该参数）
 * @param regs 虚拟 CPU 的寄存器上下文，提供 pstate
 * @return AArch32 模式下取 pstate 的 CPSR_BE_ENABLED 位；AArch64 模式下取
 *         当前 SCTLR_EL1 的 EE 位；为大端时返回 TRUE，否则返回 FALSE
 *
 * @details 用于把发起方（source VCPU）的字节序传播给被上电的目标 VCPU。
 *          注意 AArch64 分支读取的是硬件 SCTLR_EL1，而 emulate_psci_set_be()
 *          写入的是 vcpu 私有上下文中的 sysregs.sctlr_el1，两者并不对应。
 */
static inline bool emulate_psci_is_be(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    if (regs->pstate & PSR_MODE32) {
        return (regs->pstate & CPSR_BE_ENABLED) ? TRUE : FALSE;
    }

    return (mrs(sctlr_el1) & SCTLR_EE_MASK) ? TRUE : FALSE;
}

/**
 * @brief 将虚拟 CPU 的目标状态置为大端字节序
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 的寄存器上下文
 *
 * @details AArch32 模式下在 pstate 上置 CPSR_BE_ENABLED 位后直接返回；
 *          AArch64 模式下改为在 vcpu 私有上下文的 sysregs.sctlr_el1 上置 EE 位。
 */
static inline void emulate_psci_set_be(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    if (regs->pstate & PSR_MODE32) {
        regs->pstate |= CPSR_BE_ENABLED;
        return;
    }

    arm_private(vcpu)->sysregs.sctlr_el1 |= SCTLR_EE_MASK;
}

/**
 * @brief 读取 PSCI 参数所用的通用寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param reg 寄存器编号（按当前执行模式解释）
 * @return 寄存器值（由 cpu_vcpu_reg_read() 的结果扩展为 64 位）
 */
static inline uint64_t emulate_psci_get_reg(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg)
{
    return (uint64_t)cpu_vcpu_reg_read(vcpu, regs, reg);
}

/**
 * @brief 写入 PSCI 返回值所用的通用寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param reg 寄存器编号（按当前执行模式解释）
 * @param val 要写入的 64 位值（AArch32 模式下由高 32 位被舍弃的方式写入）
 */
static inline void emulate_psci_set_reg(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg, uint64_t val)
{
    cpu_vcpu_reg_write(vcpu, regs, reg, (uint64_t)val);
}

/**
 * @brief 设置虚拟 CPU 的入口 PC
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @param regs 虚拟 CPU 的寄存器上下文，其 pc 字段被覆写
 * @param val 新的 PC 值（截断为 64 位）
 */
static inline void emulate_psci_set_pc(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t val)
{
    regs->pc = (uint64_t)val;
}

/**
 * @brief 读取虚拟 CPU 的 MPIDR 亲和度标识
 *
 * @param vcpu 目标虚拟 CPU
 * @return 其私有上下文中的 mpidr_el1 值
 */
static inline uint64_t emulate_psci_get_mpidr(vmm_vcpu_t *vcpu)
{
    return arm_private(vcpu)->sysregs.mpidr_el1;
}

#endif /* __CPU_EMULATE_PSCI_H__ */
