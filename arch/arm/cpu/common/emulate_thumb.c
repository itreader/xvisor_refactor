/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file emulate_thumb.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief source code to emulate Thumb instructions
 */

#include <arch_cpu.h>
#include <arch_regs.h>
#include <cpu_vcpu_helper.h>
#include <emulate_thumb.h>
#include <vmm_error.h>
#include <vmm_scheduler.h>
#include <vmm_vcpu_irq.h>

/**
 * @brief 模拟 Thumb 指令（FIXME: 尚未实现）
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param inst 待模拟的 Thumb 指令编码
 * @return vcpu 为空或不是普通 VCPU 时返回 VMM_ERR_FAIL；
 *         否则挂起该 VCPU 后返回 VMM_OK
 *
 * @details Thumb 模式模拟尚未支持，遇到 Thumb 指令时直接调用
 *          cpu_vcpu_halt 挂起该虚拟 CPU。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
int emulate_thumb_inst(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t inst)
{
    /* Sanity check */
    if (!vcpu) {
        return VMM_ERR_FAIL;
    }

    if (!vcpu->is_normal) {
        return VMM_ERR_FAIL;
    }

    /* Thumb mode emulation not supported so halt the VCPU */
    cpu_vcpu_halt(vcpu, regs);

    return VMM_OK;
}
