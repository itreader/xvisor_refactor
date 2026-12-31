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
 * @brief 挂起指定 VCPU
 *
 * @param vcpu 待挂起的 VCPU
 * @param regs 触发挂起时的客户机寄存器上下文，仅用于转储
 *
 * @details VCPU 尚未处于挂起状态时，先打印并转储用户寄存器，再调用
 *          vmm_manager_vcpu_halt() 将其挂起。
 */
void cpu_vcpu_halt(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/**
 * @brief 按处理器模式读取 VCPU 的 banked 通用寄存器
 *
 * @param vcpu 目标 VCPU，用于访问其私有 banked 上下文
 * @param regs 通用寄存器上下文，提供 R0-R12、USER/SYSTEM 模式的 LR 与 PC
 * @param mode 目标 CPSR 模式（USER/SYSTEM/FIQ/IRQ/SUPERVISOR/ABORT/UNDEFINED）
 * @param reg_num 寄存器编号：13 为 SP、14 为 LR、15 为 PC，其余为 R0-R12
 * @return 读取到的寄存器值；模式与编号组合未被覆盖时返回 0
 *
 * @details FIQ 等模式的 R8-R14 与 SP 通过 mrs 指令读硬件寄存器并同步刷新
 *          私有 banked 副本；仅适用于当前正在运行的 VCPU。
 */
uint32_t cpu_vcpu_regmode_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t mode, uint32_t reg_num);

/**
 * @brief 按处理器模式写入 VCPU 的 banked 通用寄存器
 *
 * @param vcpu 目标 VCPU，用于更新其私有 banked 上下文
 * @param regs 通用寄存器上下文，接收 R0-R12、USER/SYSTEM 模式的 LR 与 PC
 * @param mode 目标 CPSR 模式（USER/SYSTEM/FIQ/IRQ/SUPERVISOR/ABORT/UNDEFINED）
 * @param reg_num 寄存器编号：13 为 SP、14 为 LR、15 为 PC，其余为 R0-R12
 * @param reg_val 写入的寄存器值
 *
 * @details 与 cpu_vcpu_regmode_read() 对称，通过 msr 指令写硬件寄存器并同步
 *          更新私有 banked 副本；模式或编号未匹配时不做任何操作。
 */
void cpu_vcpu_regmode_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t mode, uint32_t reg_num, uint32_t reg_val);

/**
 * @brief 按当前 CPSR 模式读取 VCPU 通用寄存器
 *
 * @param vcpu 目标 VCPU
 * @param regs 通用寄存器上下文，其 cpsr 字段决定读取模式
 * @param reg_num 寄存器编号（见 cpu_vcpu_regmode_read()）
 * @return 读取到的寄存器值；编号或模式不匹配时返回 0
 *
 * @details 从 regs->cpsr 提取模式位后转调 cpu_vcpu_regmode_read()。
 */
uint32_t cpu_vcpu_reg_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg_num);

/**
 * @brief 按当前 CPSR 模式写入 VCPU 通用寄存器
 *
 * @param vcpu 目标 VCPU
 * @param regs 通用寄存器上下文，其 cpsr 字段决定写入模式
 * @param reg_num 寄存器编号（见 cpu_vcpu_regmode_write()）
 * @param reg_val 写入的寄存器值
 *
 * @details 从 regs->cpsr 提取模式位后转调 cpu_vcpu_regmode_write()。
 */
void cpu_vcpu_reg_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg_num, uint32_t reg_val);

/**
 * @brief 读取指定异常模式的 SPSR
 *
 * @param vcpu 目标 VCPU，必须为当前调度的 VCPU，否则触发 vmm_panic
 * @param mode 目标 CPSR 模式（ABORT/UNDEFINED/SUPERVISOR/IRQ/FIQ）
 * @return 对应模式的 SPSR 值；模式不匹配时返回 0
 *
 * @details 通过 mrs 指令读取硬件 SPSR_xxx，并同步刷新到私有 banked 副本。
 */
uint32_t cpu_vcpu_spsr_retrieve(vmm_vcpu_t *vcpu, uint32_t mode);

/**
 * @brief 更新指定异常模式的 SPSR
 *
 * @param vcpu 目标 VCPU，须为非空的 Normal VCPU 且为当前调度的 VCPU
 * @param mode 目标 CPSR 模式（ABORT/UNDEFINED/SUPERVISOR/IRQ/FIQ）
 * @param new_spsr 写入的新 SPSR 值
 * @return 成功返回 VMM_OK；vcpu 为空或非 Normal VCPU 返回 VMM_ERR_FAIL
 *
 * @details 通过 msr 指令写入硬件 SPSR_xxx，并同步更新私有 banked 副本。
 */
int cpu_vcpu_spsr_update(vmm_vcpu_t *vcpu, uint32_t mode, uint32_t new_spsr);

/**
 * @brief 转储 VCPU 核心与通用寄存器到默认控制台
 *
 * @param regs 待转储的寄存器上下文（SP/LR/PC/CPSR 与 R0-R14）
 *
 * @details 以 cdev 为 NULL 调用内部转储实现 __cpu_vcpu_dump_user_reg()。
 */
void cpu_vcpu_dump_user_reg(arch_regs_t *regs);

#endif
