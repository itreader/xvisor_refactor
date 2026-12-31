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
 * @file cpu_vcpu_inject.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Header file of VCPU exception injection
 */
#ifndef _CPU_VCPU_INJECT_H__
#define _CPU_VCPU_INJECT_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/* Function to inject undef exception to a VCPU */
/**
 * @brief 向虚拟 CPU 注入未定义指令（undefined）异常
 *
 * @param vcpu 目标虚拟 CPU（必须是当前调度的 VCPU）
 * @param regs 该虚拟 CPU 的寄存器组
 *
 * @return 成功返回 VMM_OK；vcpu 或 regs 为空时返回 VMM_ERR_FAIL
 *
 * @details 切换到Undefined 模式、关闭 IRQ，按 SCTLR 更新 CPSR，
 *          设置 SPSR/LR/PC 指向异常向量。
 */
int cpu_vcpu_inject_undef(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/* Function to inject prefetch abort exception to a VCPU */
/**
 * @brief 向虚拟 CPU 注入取指异常（prefetch abort）
 *
 * @param vcpu 目标虚拟 CPU（必须是当前调度的 VCPU）
 * @param regs 该虚拟 CPU 的寄存器组（其 PC 作为故障地址写入 IFAR）
 *
 * @return 成功返回 VMM_OK；vcpu 或 regs 为空时返回 VMM_ERR_FAIL
 */
int cpu_vcpu_inject_pabt(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/* Function to inject data abort exception to a VCPU */
/**
 * @brief 向虚拟 CPU 注入数据异常（data abort）
 *
 * @param vcpu 目标虚拟 CPU（必须是当前调度的 VCPU）
 * @param regs 该虚拟 CPU 的寄存器组
 * @param addr 故障数据虚拟地址，写入 DFAR
 *
 * @return 成功返回 VMM_OK；vcpu 或 regs 为空时返回 VMM_ERR_FAIL
 */
int cpu_vcpu_inject_dabt(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr);

#endif /* _CPU_VCPU_INJECT_H__ */
