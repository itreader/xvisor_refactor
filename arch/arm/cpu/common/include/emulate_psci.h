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
 * @file emulate_psci.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM PSCI emulation APIs
 */

#ifndef __EMULATE_ARM_PSCI_H__
#define __EMULATE_ARM_PSCI_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 模拟客户机 VCPU 发起的 PSCI 调用
 *
 * @param vcpu 发起 PSCI 调用的虚拟 CPU
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param is_smc 调用是否来自 SMC 指令（当前未使用）
 * @return 分发成功返回被调处理函数的结果；vcpu 或 regs 为空、
 *         PSCI 版本不受支持时返回 VMM_ERR_INVALID
 */
int emulate_psci_call(vmm_vcpu_t *vcpu, arch_regs_t *regs, bool is_smc);

#endif /* __EMULATE_ARM_PSCI_H__ */
