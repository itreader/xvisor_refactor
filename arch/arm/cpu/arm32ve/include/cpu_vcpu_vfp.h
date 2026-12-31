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
 * @brief Header file for VCPU cp10 and cp11 emulation
 */
#ifndef _CPU_VCPU_VFP_H__
#define _CPU_VCPU_VFP_H__

#include <vmm_char_device.h>
#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 保存虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 待保存浮点上下文的虚拟 CPU
 *
 * @details 虚拟 CPU 不具备 VFPv3 特性时直接返回；否则若其 HCPTR 中的
 *          CP10/CP11 陷入位当前是关闭的（说明上次陷入已放开陷入并恢复了浮点
 *          上下文，硬件里可能留有未保存的浮点结果），调用低层
 *          cpu_vcpu_vfp_regs_save() 把浮点寄存器保存到该虚拟 CPU 私有区。
 *          此处不重新打开陷入位，放开/关闭陷入由 cpu_vcpu_vfp_restore() 与
 *          cpu_vcpu_vfp_trap() 负责。最后清除 FPEXC.EN 强制关闭 FPU，
 *          因为 Hypervisor 自身不使用浮点单元。
 */
void cpu_vcpu_vfp_save(vmm_vcpu_t *vcpu);

/**
 * @brief 恢复虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 待恢复浮点上下文的虚拟 CPU
 *
 * @details 与保存流程相反：在 HCPTR 中重新置位 TASE 与 TCP11/TCP10，
 *          确保虚拟 CPU 再次访问 VFP/ASIMD 时陷入到 Hypervisor，随后
 *          置位 FPEXC.EN 强制使能 FPU（不使能则不会产生 VFP 陷入）。
 *          此处不直接恢复浮点寄存器，寄存器内容由陷入处理
 *          cpu_vcpu_vfp_trap() 按需恢复。
 */
void cpu_vcpu_vfp_restore(vmm_vcpu_t *vcpu);

/**
 * @brief 处理虚拟 CPU 的 VFP/ASIMD 陷入
 *
 * @param vcpu 触发陷入的虚拟 CPU
 * @param regs 陷入时的架构寄存器集合，无 VFPv3 特性时用于注入未定义指令异常
 * @param il 陷入指令长度（HSR 的 IL 位），当前实现未使用
 * @param iss 陷入指令的具体综合征（HSR 的 ISS 字段），当前实现未使用
 * @param is_asimd 陷入是否来自 Advanced SIMD 访问，当前实现未使用（调用者均传 FALSE）
 *
 * @return 固定返回 VMM_OK（注入未定义指令异常同样按已处理返回 VMM_OK）
 *
 * @details 虚拟 CPU 不具备 VFPv3 特性时，向其注入未定义指令异常；否则清除
 *          HCPTR 中的 TASE 与 TCP11/TCP10 陷入位并写回硬件，再调用低层
 *          cpu_vcpu_vfp_regs_restore() 恢复浮点上下文，让虚拟 CPU 重新执行
 *          该条浮点指令。
 */
int cpu_vcpu_vfp_trap(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, bool is_asimd);

/**
 * @brief 打印虚拟 CPU 的 VFP 上下文
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 待打印浮点上下文的虚拟 CPU
 *
 * @details 虚拟 CPU 不具备 VFPv3 特性时直接返回；否则依次打印 VFP 标识寄存器
 *          （FPSID/MVFR0/MVFR1）、系统寄存器（FPEXC/FPSCR/FPINST/FPINST2）
 *          以及 32 个 64 位数据寄存器 D0-D31（每行两个）。
 */
void cpu_vcpu_vfp_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu);

/**
 * @brief 初始化虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 待初始化浮点上下文的虚拟 CPU
 *
 * @return 固定返回 VMM_OK（宿主或虚拟 CPU 不支持 VFP 时清零特性标志后仍返回 VMM_OK）
 *
 * @details 先清零 VFP 上下文；若宿主硬件无 FPU（软件浮点），或宿主浮点架构
 *          版本（FPSID.Architecture）不超过 1、或虚拟 CPU 无 VFPv3 特性，
 *          则清除该虚拟 CPU 的 MVFR/VFP/VFPv3/VFP4 特性标志，使其访问浮点
 *          寄存器时始终得到未定义指令异常；否则把宿主的 FPSID、MVFR0、MVFR1
 *          原样填入上下文，使客户机看到与宿主一致的浮点能力。
 */
int cpu_vcpu_vfp_init(vmm_vcpu_t *vcpu);

/**
 * @brief 反初始化虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 待去初始化浮点上下文的虚拟 CPU
 *
 * @return 固定返回 VMM_OK
 *
 * @details VFP 上下文内嵌在虚拟 CPU 私有区中，无需释放资源，当前无实际工作。
 */
int cpu_vcpu_vfp_deinit(vmm_vcpu_t *vcpu);

#endif /* _CPU_VCPU_VFP_H */
