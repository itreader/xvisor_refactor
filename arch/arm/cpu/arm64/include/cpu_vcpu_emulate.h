/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @file cpu_vcpu_emulate.h
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief Inferace for hardware assisted instruction emulation
 */
#ifndef _CPU_VCPU_EMULATE_H__
#define _CPU_VCPU_EMULATE_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 模拟 WFI/WFE 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 恒返回 VMM_OK
 */
int cpu_vcpu_emulate_wfi_wfe(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch32 客户机的 MCR/MRC CP15 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 模拟成功返回 VMM_OK，协处理器寄存器未被建模返回 VMM_ERR_FAIL
 */
int cpu_vcpu_emulate_mcr_mrc_cp15(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch32 客户机的 MCRR/MRRC CP15 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il ESR 的 IL 位（尚未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL（模拟尚未实现）
 */
int cpu_vcpu_emulate_mcrr_mrrc_cp15(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch32 客户机的 MCR/MRC CP14 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 模拟成功返回 VMM_OK，协处理器寄存器未被建模返回 VMM_ERR_FAIL
 */
int cpu_vcpu_emulate_mcr_mrc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch32 客户机的 LDC/STC CP14 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il ESR 的 IL 位（尚未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL（模拟尚未实现）
 */
int cpu_vcpu_emulate_ldc_stc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Advanced SIMD 与浮点寄存器访问陷入
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 条件不成立时跳过指令并返回 VMM_OK，否则返回 cpu_vcpu_vfp_trap() 的返回值
 */
int cpu_vcpu_emulate_simd_fp_regs(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch32 客户机的 FPU 执行状态异常陷入
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段，携带 FPEXC 的异常位
 * @return 条件不成立时跳过指令并返回 VMM_OK，否则返回 cpu_vcpu_vfp_trap() 的返回值
 */
int cpu_vcpu_emulate_fpexec_a32(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch64 客户机的 FPU 执行状态异常陷入
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，Aarch64 指令固定 4 字节，恒为 1
 * @param iss ESR 的指令具体综合征（ISS）字段，携带 FPEXC 的异常位
 * @return 条件不成立时跳过指令并返回 VMM_OK，否则返回 cpu_vcpu_vfp_trap() 的返回值
 */
int cpu_vcpu_emulate_fpexec_a64(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch32 客户机读取 FP 状态寄存器的 MRC/VMRS CP10 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 条件不成立时跳过指令并返回 VMM_OK，否则返回 cpu_vcpu_vfp_trap() 的返回值
 */
int cpu_vcpu_emulate_vmrs(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch32 客户机的 MCRR/MRRC CP14 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il ESR 的 IL 位（尚未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL（模拟尚未实现）
 */
int cpu_vcpu_emulate_mcrr_mrrc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch32 客户机的 HVC 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（本函数未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（本函数未使用）
 * @return 恒返回 VMM_OK
 */
int cpu_vcpu_emulate_hvc32(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch64 客户机的 HVC 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（本函数未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（本函数未使用）
 * @return 恒返回 VMM_OK
 */
int cpu_vcpu_emulate_hvc64(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch32 客户机的 SMC 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（本函数未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（本函数未使用）
 * @return 恒返回 VMM_OK
 */
int cpu_vcpu_emulate_smc32(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch64 客户机的 SMC 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（本函数未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（本函数未使用）
 * @return 恒返回 VMM_OK
 */
int cpu_vcpu_emulate_smc64(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Aarch64 客户机的 MSR/MRS 系统寄存器访问
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（本函数未使用，Aarch64 指令固定 4 字节）
 * @param iss ESR 的指令具体综合征（ISS）字段，含系统寄存器编码、方向位与 Rt 编号
 * @return 模拟成功返回 VMM_OK，目标系统寄存器未被建模返回 VMM_ERR_NOTAVAIL
 */
int cpu_vcpu_emulate_msr_mrs_system(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟客户机 load 指令的访存陷入
 *
 * @param vcpu 触发数据异常的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段，含访问宽度与目标寄存器
 * @param ipa 触发异常的客户机物理地址
 * @return 成功返回 VMM_OK，访问宽度不支持或设备模拟失败返回对应错误码
 */
int cpu_vcpu_emulate_load(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, physical_addr_t ipa);

/**
 * @brief 模拟客户机 store 指令的访存陷入
 *
 * @param vcpu 触发数据异常的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段，含访问宽度与源寄存器
 * @param ipa 触发异常的客户机物理地址
 * @return 成功返回 VMM_OK，访问宽度不支持或设备模拟失败返回对应错误码
 */
int cpu_vcpu_emulate_store(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, physical_addr_t ipa);

#endif
