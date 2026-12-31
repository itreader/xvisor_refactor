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
 * @brief PSCI 仿真所需的 ARM32-VE CPU 相关内联函数
 *
 * @details 向通用 PSCI 仿真层（arch/arm/cpu/common/emulate_psci.c）提供
 *          PSCI 版本查询、执行态（32 位/大端/Thumb）判断与切换、
 *          寄存器读写以及 MPIDR 读取等接口。
 */

#ifndef __CPU_EMULATE_PSCI_H__
#define __CPU_EMULATE_PSCI_H__

#include <cpu_defines.h>
#include <cpu_vcpu_helper.h>
#include <vmm_types.h>

/**
 * @brief 获取客户机协商的 PSCI 版本
 *
 * @param vcpu 发起 PSCI 调用的 VCPU
 * @return 客户机私有数据中的 psci_version（1 表示 PSCI v0.1，
 *         2 表示 PSCI v0.2，具体取值由设备树 psci_version 决定）
 */
static inline uint32_t emulate_psci_version(vmm_vcpu_t *vcpu)
{
    return arm_guest_private(vcpu->guest)->psci_version;
}

/**
 * @brief 判断 VCPU 当前是否运行在 32 位执行态
 *
 * @param vcpu 目标 VCPU（当前未使用）
 * @param regs 通用寄存器上下文（当前未使用）
 * @return 恒为 TRUE
 *
 * @details ARM32-VE 只有 AArch32 执行态，故始终返回真。
 */
static inline bool emulate_psci_is_32bit(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    return TRUE;
}

/**
 * @brief 将 VCPU 设置为 Thumb 态
 *
 * @param vcpu 目标 VCPU（当前未使用）
 * @param regs 通用寄存器上下文；置其 CPSR 的 T 位
 */
static inline void emulate_psci_set_thumb(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    regs->cpsr |= CPSR_THUMB_ENABLED;
}

/**
 * @brief 判断 VCPU 当前是否为大端模式
 *
 * @param vcpu 目标 VCPU（当前未使用）
 * @param regs 通用寄存器上下文；读取其 CPSR 的 BE 位
 * @return 大端返回 TRUE，小端返回 FALSE
 */
static inline bool emulate_psci_is_be(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    return (regs->cpsr & CPSR_BE_ENABLED) ? TRUE : FALSE;
}

/**
 * @brief 将 VCPU 设置为大端模式
 *
 * @param vcpu 目标 VCPU（当前未使用）
 * @param regs 通用寄存器上下文；置其 CPSR 的 BE 位
 */
static inline void emulate_psci_set_be(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    regs->cpsr |= CPSR_BE_ENABLED;
}

/**
 * @brief 读取 PSCI 调用参数所在的 VCPU 寄存器
 *
 * @param vcpu 发起 PSCI 调用的 VCPU
 * @param regs 源 VCPU 的通用寄存器上下文（其 CPSR 决定读取模式）
 * @param reg 寄存器编号（0~14 对应 r0~r14，15 对应 PC）
 * @return 寄存器值零扩展后的 64 位结果；编号非法时为 0
 */
static inline uint64_t emulate_psci_get_reg(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg)
{
    return (uint64_t)cpu_vcpu_reg_read(vcpu, regs, reg);
}

/**
 * @brief 写入 VCPU 寄存器（用于回填 PSCI 调用返回值）
 *
 * @param vcpu 目标 VCPU
 * @param regs 目标 VCPU 的通用寄存器上下文
 * @param reg 寄存器编号（0~14 对应 r0~r14，15 对应 PC）
 * @param val 待写入的值；写入 32 位寄存器时截断为低 32 位
 */
static inline void emulate_psci_set_reg(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg, uint64_t val)
{
    cpu_vcpu_reg_write(vcpu, regs, reg, (uint32_t)val);
}

/**
 * @brief 设置 VCPU 的 PC
 *
 * @param vcpu 目标 VCPU（当前未使用）
 * @param regs 目标 VCPU 的通用寄存器上下文
 * @param val 目标 PC 值；截断为低 32 位后写入 regs->pc
 */
static inline void emulate_psci_set_pc(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t val)
{
    regs->pc = (uint32_t)val;
}

/**
 * @brief 获取 VCPU 的 MPIDR 值
 *
 * @param vcpu 目标 VCPU
 * @return CP15 c0_mpidr 的值（零扩展为 64 位），用于按亲和性匹配 VCPU
 */
static inline uint64_t emulate_psci_get_mpidr(vmm_vcpu_t *vcpu)
{
    return arm_private(vcpu)->cp15.c0_mpidr;
}

#endif /* __CPU_EMULATE_PSCI_H__ */
