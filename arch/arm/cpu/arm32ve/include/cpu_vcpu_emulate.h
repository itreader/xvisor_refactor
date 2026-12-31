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
 * @file cpu_vcpu_emulate.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Inferace for hardware assisted instruction emulation
 */
#ifndef _CPU_VCPU_EMULATE_H__
#define _CPU_VCPU_EMULATE_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 模拟 WFI/WFE 指令
 *
 * WFE 陷入时仅让出调度器，否则让虚拟 CPU 等待中断（默认超时）。
 *
 * @param vcpu 虚拟 CPU 句柄
 * @param regs 虚拟 CPU 寄存器组
 * @param il 指令长度编码（HSR.IL，非 0 表示 32 位指令，前进 PC 4 字节）
 * @param iss 指令综合信息（含条件域与 WFE 标志）
 * @return 固定返回 VMM_OK
 */
int cpu_vcpu_emulate_wfi_wfe(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 MCR/MRC CP15 指令
 *
 * 按 iss 中的 opc1/opc2/CRn/CRm/Rt 域区分读写方向并访问 CP15 寄存器。
 *
 * @param vcpu 虚拟 CPU 句柄
 * @param regs 虚拟 CPU 寄存器组
 * @param il 指令长度编码（HSR.IL，非 0 表示 32 位指令）
 * @param iss 指令综合信息（含条件域与 CP15 操作数编码）
 * @return 成功返回 VMM_OK；CP15 读写操作被拒绝时返回 VMM_ERR_FAIL
 */
int cpu_vcpu_emulate_mcr_mrc_cp15(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 MCRR/MRRC CP15 指令
 *
 * @param vcpu 虚拟 CPU 句柄（当前未实现，未使用）
 * @param regs 虚拟 CPU 寄存器组（当前未实现，未使用）
 * @param il 指令长度编码（当前未实现，未使用）
 * @param iss 指令综合信息（当前未实现，未使用）
 * @return 当前未实现，固定返回 VMM_ERR_FAIL
 */
int cpu_vcpu_emulate_mcrr_mrrc_cp15(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 MCR/MRC CP14 指令
 *
 * 按 iss 中的操作数编码访问 CP14 寄存器。
 *
 * @param vcpu 虚拟 CPU 句柄
 * @param regs 虚拟 CPU 寄存器组
 * @param il 指令长度编码（HSR.IL，非 0 表示 32 位指令）
 * @param iss 指令综合信息（含条件域与 CP14 操作数编码）
 * @return 成功返回 VMM_OK；CP14 读写操作被拒绝时返回 VMM_ERR_FAIL
 */
int cpu_vcpu_emulate_mcr_mrc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 LDC/STC CP14 指令
 *
 * @param vcpu 虚拟 CPU 句柄（当前未实现，未使用）
 * @param regs 虚拟 CPU 寄存器组（当前未实现，未使用）
 * @param il 指令长度编码（当前未实现，未使用）
 * @param iss 指令综合信息（当前未实现，未使用）
 * @return 当前未实现，固定返回 VMM_ERR_FAIL
 */
int cpu_vcpu_emulate_ldc_stc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 CP0 至 CP13 协处理器指令
 *
 * @param vcpu 虚拟 CPU 句柄
 * @param regs 虚拟 CPU 寄存器组
 * @param il 指令长度编码（HSR.IL，非 0 表示 32 位指令）
 * @param iss 指令综合信息（含条件域与操作数编码）
 * @return 成功返回 VMM_OK；无法处理的协处理器访问返回错误码
 */
int cpu_vcpu_emulate_cp0_cp13(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 MRC（即 VMRS）访问 CP10 指令
 *
 * 向 FPSCR 写标志位时直接模拟，其余情况转交 VFP 陷入处理。
 *
 * @param vcpu 虚拟 CPU 句柄
 * @param regs 虚拟 CPU 寄存器组
 * @param il 指令长度编码（HSR.IL，非 0 表示 32 位指令）
 * @param iss 指令综合信息（含条件域与操作数编码）
 * @return 模拟成功返回 VMM_OK；否则返回 VFP 陷入处理结果
 */
int cpu_vcpu_emulate_vmrs(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 Jazelle 指令
 *
 * @param vcpu 虚拟 CPU 句柄（当前未实现，未使用）
 * @param regs 虚拟 CPU 寄存器组（当前未实现，未使用）
 * @param il 指令长度编码（当前未实现，未使用）
 * @param iss 指令综合信息（当前未实现，未使用）
 * @return 当前未实现，固定返回 VMM_ERR_FAIL
 */
int cpu_vcpu_emulate_jazelle(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 BXJ 指令
 *
 * @param vcpu 虚拟 CPU 句柄（当前未实现，未使用）
 * @param regs 虚拟 CPU 寄存器组（当前未实现，未使用）
 * @param il 指令长度编码（当前未实现，未使用）
 * @param iss 指令综合信息（当前未实现，未使用）
 * @return 当前未实现，固定返回 VMM_ERR_FAIL
 */
int cpu_vcpu_emulate_bxj(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 MRRC 访问 CP14 指令
 *
 * @param vcpu 虚拟 CPU 句柄（当前未实现，未使用）
 * @param regs 虚拟 CPU 寄存器组（当前未实现，未使用）
 * @param il 指令长度编码（当前未实现，未使用）
 * @param iss 指令综合信息（当前未实现，未使用）
 * @return 当前未实现，固定返回 VMM_ERR_FAIL
 */
int cpu_vcpu_emulate_mrrc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 HVC 指令（即处理 Hypervisor 调用）
 *
 * @param vcpu 虚拟 CPU 句柄
 * @param regs 虚拟 CPU 寄存器组
 * @param il 指令长度编码（HSR.IL，非 0 表示 32 位指令）
 * @param iss 指令综合信息
 * @return 返回 PSCI 调用处理结果；非 PSCI 调用时返回相应错误码
 */
int cpu_vcpu_emulate_hvc(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟 SMC 指令（即处理 System Monitor Call）
 *
 * @param vcpu 虚拟 CPU 句柄
 * @param regs 虚拟 CPU 寄存器组
 * @param il 指令长度编码（HSR.IL，非 0 表示 32 位指令）
 * @param iss 指令综合信息
 * @return 返回 PSCI 调用处理结果；非 PSCI 调用时返回相应错误码
 */
int cpu_vcpu_emulate_smc(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss);

/**
 * @brief 模拟硬件辅助的 Load 指令（数据装载中止）
 *
 * 按 iss 中的 sas/sse/srt 域从 ipa 指向的模拟设备读取数据并写回目标寄存器。
 *
 * @param vcpu 虚拟 CPU 句柄
 * @param regs 虚拟 CPU 寄存器组
 * @param il 指令长度编码（HSR.IL，非 0 表示 32 位指令）
 * @param iss 指令综合信息（含访问尺寸 sas、符号扩展 sse、目标寄存器 srt）
 * @param ipa 中止发生处的中间物理地址
 * @return 成功返回 VMM_OK；设备模拟读失败或尺寸非法时返回错误码
 */
int cpu_vcpu_emulate_load(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, physical_addr_t ipa);

/**
 * @brief 模拟硬件辅助的 Store 指令（数据存储中止）
 *
 * 按 iss 中的 sas/sse/srt 域读取源寄存器并写入 ipa 指向的模拟设备。
 *
 * @param vcpu 虚拟 CPU 句柄
 * @param regs 虚拟 CPU 寄存器组
 * @param il 指令长度编码（HSR.IL，非 0 表示 32 位指令）
 * @param iss 指令综合信息（含访问尺寸 sas、符号扩展 sse、源寄存器 srt）
 * @param ipa 中止发生处的中间物理地址
 * @return 成功返回 VMM_OK；设备模拟写失败或尺寸非法时返回错误码
 */
int cpu_vcpu_emulate_store(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, physical_addr_t ipa);

#endif
