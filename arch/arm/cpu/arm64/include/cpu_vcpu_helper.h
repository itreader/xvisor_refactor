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
 * @file cpu_vcpu_helper.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief header of VCPU helper functions
 */
#ifndef _CPU_VCPU_HELPER_H__
#define _CPU_VCPU_HELPER_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 终止虚拟 CPU 的运行
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 *
 * @details 仅当 VCPU 尚未处于 HALTED 状态时执行：先转储其用户寄存器便于
 *          定位问题，再将 VCPU 置为停止状态。
 */
void cpu_vcpu_halt(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/**
 * @brief 更新 AArch32 模式 VCPU 指定处理器模式下的 SPSR
 *
 * @param vcpu 目标虚拟 CPU
 * @param mode CPSR 处理器模式（CPSR_MODE_xxx）
 * @param new_spsr 要写入的新 SPSR 值
 *
 * @details 按 mode 选出对应的银行化 SPSR，同时写入硬件寄存器和 VCPU 私有的
 *          系统寄存器上下文；未列出的模式不做任何处理。
 */
void cpu_vcpu_spsr32_update(vmm_vcpu_t *vcpu, uint32_t mode, uint32_t new_spsr);

/**
 * @brief 读取 AArch32 模式 VCPU 指定处理器模式下的通用寄存器
 *
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param mode CPSR 处理器模式（CPSR_MODE_xxx）
 * @param reg AArch32 寄存器编号（0 - 15，13 为 SP、14 为 LR、15 为 PC）
 * @return 寄存器的当前值；编号或模式不合法时返回 0
 *
 * @details r0 - r7 与模式无关；r8 - r12 仅在 FIQ 模式下访问银行化副本；
 *          r13、r14 按 mode 映射到对应模式的银行化 SP 与 LR。
 */
uint32_t cpu_vcpu_regmode32_read(arch_regs_t *regs, uint32_t mode, uint32_t reg);

/**
 * @brief 写入 AArch32 模式 VCPU 指定处理器模式下的通用寄存器
 *
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param mode CPSR 处理器模式（CPSR_MODE_xxx）
 * @param reg AArch32 寄存器编号（0 - 15，13 为 SP、14 为 LR、15 为 PC）
 * @param val 要写入的寄存器值
 *
 * @details 寄存器选择规则与 cpu_vcpu_regmode32_read() 一致。注意：当前实现中
 *          编号 14 的模式分支缺少 break，写入 r14 时 val 会依次落入其后的
 *          所有银行化 LR 分支；编号或模式不合法时不做任何写入。
 */
void cpu_vcpu_regmode32_write(arch_regs_t *regs, uint32_t mode, uint32_t reg, uint32_t val);

/**
 * @brief 读取 VCPU 的 64 位通用寄存器
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param reg_num 寄存器编号（0 - 30，30 为 LR）
 * @return 寄存器值；编号超出范围时返回 0；AArch32 模式下高 32 位恒为 0
 *
 * @note 0 <= reg_num <= 30
 * @note AArch32 模式下返回值的 bits[63:32] 恒为零
 * @details 硬件辅助仿真 ARM 指令时使用，不考虑银行化寄存器。
 */
uint64_t cpu_vcpu_reg64_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg_num);

/**
 * @brief 写入 VCPU 的 64 位通用寄存器
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param reg_num 寄存器编号（0 - 30，30 为 LR）
 * @param reg_val 要写入的寄存器值；AArch32 模式下 bits[63:32] 被忽略
 *
 * @note 0 <= reg_num <= 30
 * @note AArch32 模式下寄存器值的 bits[63:32] 被忽略
 * @details 硬件辅助仿真 ARM 指令时使用；编号超出范围时不做任何写入。
 */
void cpu_vcpu_reg64_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg_num, uint64_t reg_val);

/**
 * @brief 按 VCPU 当前执行模式读取通用寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param reg_num 寄存器编号（AArch64 为 0 - 30；AArch32 仅低 4 位有效）
 * @return 读取到的寄存器值
 *
 * @note AArch32 模式下 0 <= reg_num <= 15
 * @note AArch64 模式下 0 <= reg_num <= 30
 * @details 由 pstate 的 PSR_MODE32 位判定模式：AArch32 下交给
 *          cpu_vcpu_regmode32_read()，否则交给 cpu_vcpu_reg64_read()。
 *          软件仿真 ARM 指令时使用。
 */
uint64_t cpu_vcpu_reg_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg_num);

/**
 * @brief 按 VCPU 当前执行模式写入通用寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param reg_num 寄存器编号（AArch64 为 0 - 30；AArch32 仅低 4 位有效）
 * @param reg_val 要写入的寄存器值
 *
 * @note AArch32 模式下 0 <= reg_num <= 15
 * @note AArch64 模式下 0 <= reg_num <= 30
 * @details 模式判定方式与 cpu_vcpu_reg_read() 相同：AArch32 下调用
 *          cpu_vcpu_regmode32_write()，否则调用 cpu_vcpu_reg64_write()。
 *          软件仿真 ARM 指令时使用。
 */
void cpu_vcpu_reg_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg_num, uint64_t reg_val);

/**
 * @brief 输出 VCPU 的通用寄存器到默认控制台
 *
 * @param regs 要转储的架构寄存器集合
 *
 * @details 先输出 SP、LR、PC 与 PSTATE（仅低 32 位），再每行两个地输出
 *          X0 - X29 共 CPU_GPR_COUNT 个通用寄存器。
 */
void cpu_vcpu_dump_user_reg(arch_regs_t *regs);

#endif
