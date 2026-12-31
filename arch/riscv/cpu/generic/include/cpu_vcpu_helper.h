/**
 * Copyright (c) 2019 Anup Patel.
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
 * @brief VCPU 辅助函数接口
 *
 * @details 提供 VCPU 运行环境配置、寄存器转储等辅助操作，
 *          供 RISC-V 架构代码和调试命令使用。
 */
#ifndef _CPU_VCPU_HELPER_H__
#define _CPU_VCPU_HELPER_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 更新 stateen 配置
 *
 * @param vcpu 目标虚拟 CPU
 * @param nested_virt 是否处于嵌套虚拟化模式
 */
void cpu_vcpu_stateen_update(vmm_vcpu_t *vcpu, bool nested_virt);

/**
 * @brief 更新环境配置（envcfg）
 *
 * @param vcpu 目标虚拟 CPU
 * @param nested_virt 是否处于嵌套虚拟化模式
 */
void cpu_vcpu_envcfg_update(vmm_vcpu_t *vcpu, bool nested_virt);

/**
 * @brief 更新中断委托配置
 *
 * @param vcpu 目标虚拟 CPU
 * @param nested_virt 是否处于嵌套虚拟化模式
 */
void cpu_vcpu_irq_deleg_update(vmm_vcpu_t *vcpu, bool nested_virt);

/**
 * @brief 更新 G 阶段页表配置
 *
 * @param vcpu 目标虚拟 CPU
 * @param nested_virt 是否处于嵌套虚拟化模式
 */
void cpu_vcpu_gstage_update(vmm_vcpu_t *vcpu, bool nested_virt);

/**
 * @brief 输出通用寄存器内容
 *
 * @param cdev 用于输出的字符设备
 * @param regs 要输出的寄存器集合
 */
void cpu_vcpu_dump_general_regs(vmm_char_device_t *cdev, arch_regs_t *regs);

/**
 * @brief 输出 VCPU 私有寄存器内容
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_dump_private_regs(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu);

/**
 * @brief 输出异常相关寄存器内容
 *
 * @param cdev 用于输出的字符设备
 * @param scause 触发异常的 cause 值
 * @param stval 触发异常的 trap value
 * @param htval 嵌套虚拟化下的 trap value
 * @param htinst 嵌套虚拟化下的 trap 指令
 */
void cpu_vcpu_dump_exception_regs(vmm_char_device_t *cdev, uint64_t scause, uint64_t stval, uint64_t htval, uint64_t htinst);

#endif
