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
 * @file cpu_vcpu_vfp.h
 * @author Anup Patel (anup@brainfault.org)
 * @author Sting Cheng (sting.cheng@gmail.com)
 * @brief Header file for VCPU VFP emulation
 */
#ifndef _CPU_VCPU_VFP_H__
#define _CPU_VCPU_VFP_H__

#include <vmm_char_device.h>
#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 保存虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 目标虚拟 CPU，其 arm_priv_vfp 私有区承接寄存器内容
 *
 * @details 虚拟 CPU 不具备 ARM_FEATURE_VFP3 特性时直接返回，不做任何操作。
 */
void cpu_vcpu_vfp_save(vmm_vcpu_t *vcpu);

/**
 * @brief 恢复虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 目标虚拟 CPU，其 arm_priv_vfp 私有区提供待恢复的寄存器内容
 *
 * @details 虚拟 CPU 不具备 ARM_FEATURE_VFP3 特性时直接返回，不做任何操作。
 */
void cpu_vcpu_vfp_restore(vmm_vcpu_t *vcpu);

/**
 * @brief 处理虚拟 CPU 的 VFP 陷入
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il ESR 的 IL 位（尚未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL
 *
 * @details VFP 陷入模拟尚未实现，参数均未被使用。
 */
int cpu_vcpu_vfp_trap(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 打印虚拟 CPU 的 VFP 上下文
 *
 * @param cdev 接收输出的字符设备
 * @param vcpu 目标虚拟 CPU
 *
 * @details 依次输出 VFP 特性寄存器（MVFR0/1/2）、系统寄存器（FPCR/FPSR/
 *          FPEXC32_EL2）以及 D0-D63 数据寄存器；虚拟 CPU 不具备
 *          ARM_FEATURE_VFP3 特性时不输出任何内容。
 */
void cpu_vcpu_vfp_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu);

/**
 * @brief 初始化虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 目标虚拟 CPU
 * @return 总是返回 VMM_OK
 *
 * @details 先清零 VFP 上下文；宿主不支持 FPU 或虚拟 CPU 无 VFPv3 特性时，
 *          清除该虚拟 CPU 的 MVFR/VFP/VFP3/VFP4 特性，使其访问 VFP 寄存器
 *          时得到未定义指令异常；否则通过 CPTR_EL2 放开 VFP 访问，并把宿主的
 *          MVFR0/1/2 直接呈现给客户机。
 */
int cpu_vcpu_vfp_init(vmm_vcpu_t *vcpu);

/**
 * @brief 反初始化虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 目标虚拟 CPU（尚未使用）
 * @return 总是返回 VMM_OK
 */
int cpu_vcpu_vfp_deinit(vmm_vcpu_t *vcpu);

#endif /* _CPU_VCPU_VFP_H__ */
