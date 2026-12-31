/**
 * Copyright (c) 2011 Himanshu Chauhan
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
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief source code for handling vcpu interrupts
 */

#include <arch_cpu.h>
#include <arch_guest_helper.h>
#include <cpu_vm.h>
#include <vmm_error.h>
#include <vmm_vcpu_irq.h>

/**
 * @brief 获取虚拟 CPU 支持的中断数量
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @return 固定返回 256，对应 x86 的 256 个中断向量
 */
uint32_t arch_vcpu_irq_count(vmm_vcpu_t *vcpu)
{
    return 256;
}

/**
 * @brief 获取指定虚拟中断的优先级
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @param irq_no 虚拟中断号（当前未使用）
 * @return 固定返回 1，表示所有虚拟中断优先级相同
 */
uint32_t arch_vcpu_irq_priority(vmm_vcpu_t *vcpu, uint32_t irq_no)
{
    /* all at same priority */
    return 1;
}

/*
 * NOTE:
 *
 * arch_vcpu_irq_XXassert has to be called by the last PIC in the
 * chain. For example, if software has configured 8259 along with
 * LAPIC, this function should be finally called by LAPIC. All other
 * PICs should become slave of LAPIC.
 */
/**
 * @brief 断言（请求注入）虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU
 * @param irq_no 待注入的虚拟中断号
 * @param reason 中断触发原因（当前未使用）
 * @return 恒返回 VMM_OK
 *
 * @details 通过 mark_guest_interrupt_pending() 在虚拟 CPU 硬件上下文的
 *          VMCB 中置起 VINTR，向客户机通知有中断待处理。
 */
int arch_vcpu_irq_assert(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    struct x86_vcpu_priv *vcpu_private = NULL;
    vcpu_private                       = x86_vcpu_private(vcpu);

    mark_guest_interrupt_pending(vcpu_private->hw_context, irq_no);

    return VMM_OK;
}

/**
 * @brief 判断是否允许同时执行多个虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @param regs 虚拟 CPU 的架构寄存器（当前未使用）
 * @return 恒返回 FALSE，一次只执行一个虚拟中断
 */
bool arch_vcpu_irq_can_execute_multiple(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    return FALSE;
}

/**
 * @brief 执行（注入）指定的虚拟 CPU 中断
 *
 * @param[in] vcpu 虚拟 CPU（当前未使用）
 * @param[in] regs 虚拟 CPU 的架构寄存器（当前未使用）
 * @param[in] irq_no 虚拟中断号（当前未使用）
 * @param[in] reason 中断触发原因（当前未使用）
 *
 * @return 恒返回 VMM_OK
 *
 * @details 实现为空（源码原有 FIXME 标记），未向客户机执行任何注入动作。
 */
int arch_vcpu_irq_execute(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t irq_no, uint64_t reason)
{
    return VMM_OK;
}

/**
 * @brief 强制清除指定的虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @param irq_no 虚拟中断号（当前未使用）
 * @param reason 中断触发原因（当前未使用）
 * @return 恒返回 VMM_OK（本函数未实现任何操作）
 */
int arch_vcpu_irq_clear(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    /* We don't implement this. */
    return VMM_OK;
}

/**
 * @brief 撤销（解除请求）指定的虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU，取其私有数据中的挂起中断记录
 * @param irq_no 待撤销的虚拟中断号
 * @param reason 中断触发原因（当前未使用）
 * @return 撤销成功返回 VMM_OK；irq_no 与当前挂起中断号不一致时
 *         打印告警并返回 VMM_ERR_FAIL
 *
 * @details 在虚拟 CPU 私有锁保护下校验 int_pending 是否为 irq_no，
 *          一致则将 int_pending 重新写回 irq_no。
 */
int arch_vcpu_irq_deassert(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    struct x86_vcpu_priv *vcpu_private = NULL;
    irq_flags_t           flags;
    vcpu_private = x86_vcpu_private(vcpu);

    vmm_spin_lock_irq_save_lite(&vcpu_private->lock, flags);

    if (vcpu_private->int_pending != irq_no) {
        vmm_printf(
            "%s: WARNING!!! IRQ %d on vcpu %s not active to deassert! Currently active: %d\n", __func__, irq_no, vcpu->name,
            vcpu_private->int_pending);
        vmm_spin_unlock_irq_restore_lite(&vcpu_private->lock, flags);
        return VMM_ERR_FAIL;
    }

    x86_vcpu_private(vcpu)->int_pending = irq_no;
    vmm_spin_unlock_irq_restore_lite(&vcpu_private->lock, flags);

    return VMM_OK;
}

/**
 * @brief 判断虚拟 CPU 是否有挂起的虚拟中断
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @return 恒返回 false，未实现挂起状态查询
 */
bool arch_vcpu_irq_pending(vmm_vcpu_t *vcpu)
{
    return false;
}
