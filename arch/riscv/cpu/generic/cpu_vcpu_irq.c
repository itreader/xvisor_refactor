/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file cpu_vcpu_irq.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 虚拟 CPU 中断处理相关实现
 *
 * @details 通过 HVIP、HIP、HIE 等控制状态寄存器（CSR）管理虚拟 CPU
 *          的虚拟中断：注入和清除中断时更新 HVIP，并刷新软件缓存的
 *          hvip 值；所有虚拟中断使用相同优先级。
 */

#include <arch_vcpu.h>
#include <riscv_csr.h>
#include <vmm_error.h>
#include <vmm_stdio.h>
#include <vmm_vcpu_irq.h>

/**
 * @brief 获取虚拟 CPU 支持的中断数量
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @return 虚拟中断数量，等于长整型的位数 ARCH_BITS_PER_LONG
 */
uint32_t arch_vcpu_irq_count(vmm_vcpu_t *vcpu)
{
    return ARCH_BITS_PER_LONG;
}

/**
 * @brief 获取指定虚拟中断的优先级
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @param irq_no 虚拟中断号（当前未使用）
 * @return 固定返回 2，表示所有虚拟中断优先级相同
 */
uint32_t arch_vcpu_irq_priority(vmm_vcpu_t *vcpu, uint32_t irq_no)
{
    /* 所有虚拟 CPU 中断使用相同优先级 */
    return 2;
}

/**
 * @brief 断言（请求注入）虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @param irq_no 虚拟中断号（当前未使用）
 * @param reason 中断触发原因（当前未使用）
 * @return 恒返回 VMM_OK
 *
 * @details 实际的中断注入在 arch_vcpu_irq_execute() 中通过 HVIP 完成，
 *          此处无需额外操作。
 */
int arch_vcpu_irq_assert(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    /* 此处无需执行任何操作。 */
    return VMM_OK;
}

/**
 * @brief 判断是否允许同时执行多个虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @param regs 虚拟 CPU 的架构寄存器（当前未使用）
 * @return 恒返回 TRUE，允许一次处理多个虚拟中断
 */
bool arch_vcpu_irq_can_execute_multiple(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    return TRUE;
}

/**
 * @brief 执行（注入）指定的虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU
 * @param regs 虚拟 CPU 的架构寄存器（当前未使用）
 * @param irq_no 虚拟中断号
 * @param reason 中断触发原因（当前未使用）
 * @return 成功返回 VMM_OK，中断号越界返回 VMM_ERR_INVALID
 */
int arch_vcpu_irq_execute(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t irq_no, uint64_t reason)
{
    uint64_t irq_mask;

    if (irq_no >= ARCH_BITS_PER_LONG) {
        return VMM_ERR_INVALID;
    }

    irq_mask = 1UL << irq_no;

    csr_set(CSR_HVIP, irq_mask);
    riscv_private(vcpu)->hvip = csr_read(CSR_HVIP);

    return VMM_OK;
}

/**
 * @brief 强制清除指定的虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU
 * @param irq_no 虚拟中断号
 * @param reason 中断触发原因（当前未使用）
 * @return 成功返回 VMM_OK，中断号越界返回 VMM_ERR_INVALID
 */
int arch_vcpu_irq_clear(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    uint64_t irq_mask;

    if (irq_no >= ARCH_BITS_PER_LONG) {
        return VMM_ERR_INVALID;
    }

    irq_mask = 1UL << irq_no;

    csr_clear(CSR_HVIP, irq_mask);
    riscv_private(vcpu)->hvip = csr_read(CSR_HVIP);

    return VMM_OK;
}

/**
 * @brief 取消断言虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @param irq_no 虚拟中断号（当前未使用）
 * @param reason 中断触发原因（当前未使用）
 * @return 恒返回 VMM_OK
 *
 * @details 中断的清除由 arch_vcpu_irq_clear() 完成，此处无需额外操作。
 */
int arch_vcpu_irq_deassert(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    /* 此处无需执行任何操作。 */
    return VMM_OK;
}

/**
 * @brief 检查虚拟 CPU 是否存在待处理的中断
 *
 * @param vcpu 虚拟 CPU
 * @return 存在待处理中断返回 TRUE，否则返回 FALSE
 *
 * @details 刷新软件缓存的 hip 和 hie，再对两者做按位与判断。
 */
bool arch_vcpu_irq_pending(vmm_vcpu_t *vcpu)
{
    riscv_private(vcpu)->hip = csr_read(CSR_HIP);
    riscv_private(vcpu)->hie = csr_read(CSR_HIE);
    return (riscv_private(vcpu)->hip & riscv_private(vcpu)->hie) ? TRUE : FALSE;
}
