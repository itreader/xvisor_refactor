/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief source code for handling vcpu interrupts
 */

#include <arch_vcpu.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_inject.h>
#include <vmm_error.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_vcpu_irq.h>

/**
 * @brief 获取架构支持的虚拟中断总数
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @return 虚拟中断个数，恒为 CPU_IRQ_NR
 */
uint32_t arch_vcpu_irq_count(vmm_vcpu_t *vcpu)
{
    return CPU_IRQ_NR;
}

/**
 * @brief 获取指定虚拟中断的执行优先级
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @param irq_no 虚拟中断编号
 * @return 优先级数值，越小越优先：复位中断为 0，未定义指令中断为 1，
 *         软中断/取指异常/数据异常/Hyp 陷入/外部 IRQ/FIQ 为 2，其余为 3
 */
uint32_t arch_vcpu_irq_priority(vmm_vcpu_t *vcpu, uint32_t irq_no)
{
    uint32_t ret = 3;

    switch (irq_no) {
        case CPU_RESET_IRQ:
            ret = 0;
            break;

        case CPU_UNDEF_INST_IRQ:
            ret = 1;
            break;

        case CPU_SOFT_IRQ:
            ret = 2;
            break;

        case CPU_PREFETCH_ABORT_IRQ:
            ret = 2;
            break;

        case CPU_DATA_ABORT_IRQ:
            ret = 2;
            break;

        case CPU_HYP_TRAP_IRQ:
            ret = 2;
            break;

        case CPU_EXTERNAL_IRQ:
            ret = 2;
            break;

        case CPU_EXTERNAL_FIQ:
            ret = 2;
            break;

        default:
            break;
    };

    return ret;
}

/**
 * @brief 置起（assert）指定虚拟中断
 *
 * @param vcpu 目标虚拟 CPU
 * @param irq_no 虚拟中断编号，仅外部 IRQ/FIQ 会被处理
 * @param reason 中断原因附加信息（当前未使用）
 * @return 恒返回 VMM_OK
 *
 * @details VGIC 可用时外部 IRQ/FIQ 直接跳过；否则在 HCR 锁保护下对
 *          外部 IRQ 置 VI 位、对外部 FIQ 置 VF 位，并在 vcpu 正运行于
 *          当前物理 CPU 时同步写入 HCR_EL2。VI/VF 位在去置起时清除。
 */
int arch_vcpu_irq_assert(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    uint64_t    hcr;
    bool        update_hcr;
    irq_flags_t flags;

    /* Skip IRQ & FIQ if VGIC available */
    if (arm_vgic_avail(vcpu) && ((irq_no == CPU_EXTERNAL_IRQ) || (irq_no == CPU_EXTERNAL_FIQ))) {
        return VMM_OK;
    }

    vmm_spin_lock_irq_save(&arm_private(vcpu)->hcr_lock, flags);

    hcr        = arm_private(vcpu)->hcr;
    update_hcr = FALSE;

    switch (irq_no) {
        case CPU_EXTERNAL_IRQ:
            hcr |= HCR_VI_MASK;
            /* VI bit will be cleared on deassertion */
            update_hcr = TRUE;
            break;

        case CPU_EXTERNAL_FIQ:
            hcr |= HCR_VF_MASK;
            /* VF bit will be cleared on deassertion */
            update_hcr = TRUE;
            break;

        default:
            break;
    };

    if (update_hcr) {
        arm_private(vcpu)->hcr = hcr;

        if (vcpu == vmm_scheduler_current_vcpu()) {
            msr(hcr_el2, hcr);
        }
    }

    vmm_spin_unlock_irq_restore(&arm_private(vcpu)->hcr_lock, flags);

    return VMM_OK;
}

/**
 * @brief 查询是否支持一次执行多个虚拟中断
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @param regs 客户机寄存器上下文（当前未使用）
 * @return 恒为 FALSE，ARM64 架构一次只执行一个挂起的中断
 */
bool arch_vcpu_irq_can_execute_multiple(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    return FALSE;
}

/**
 * @brief 向客户机注入并执行指定虚拟中断
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 注入异常时使用的客户机寄存器上下文
 * @param irq_no 虚拟中断编号
 * @param reason 中断原因附加信息（数据异常时作为访客侧异常地址传入）
 * @return 成功返回 VMM_OK；注入例程失败时返回其错误码；
 *         VGIC 可用且为外部 IRQ/FIQ 时直接返回 VMM_OK
 *
 * @details 未定义指令、取指异常与数据异常只能在普通上下文中仿真：
 *          分别调用 cpu_vcpu_inject_undef/pabt/dabt。随后在 HCR 锁保护
 *          下将 vcpu 的 HCR 值写回 HCR_EL2。
 */
int arch_vcpu_irq_execute(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t irq_no, uint64_t reason)
{
    int         rc;
    irq_flags_t flags;

    /* Skip IRQ & FIQ if VGIC available */
    if (arm_vgic_avail(vcpu) && ((irq_no == CPU_EXTERNAL_IRQ) || (irq_no == CPU_EXTERNAL_FIQ))) {
        arm_vgic_irq_pending(vcpu);
        return VMM_OK;
    }

    /* Undefined, Data abort, and Prefetch abort
     * can only be emulated in normal context.
     */
    switch (irq_no) {
        case CPU_UNDEF_INST_IRQ:
            rc = cpu_vcpu_inject_undef(vcpu, regs);
            break;

        case CPU_PREFETCH_ABORT_IRQ:
            rc = cpu_vcpu_inject_pabt(vcpu, regs);
            break;

        case CPU_DATA_ABORT_IRQ:
            rc = cpu_vcpu_inject_dabt(vcpu, regs, (virtual_addr_t)reason);
            break;

        default:
            rc = VMM_OK;
            break;
    };

    vmm_spin_lock_irq_save(&arm_private(vcpu)->hcr_lock, flags);

    msr(hcr_el2, arm_private(vcpu)->hcr);

    vmm_spin_unlock_irq_restore(&arm_private(vcpu)->hcr_lock, flags);

    return rc;
}

/**
 * @brief 清除指定虚拟中断的挂起状态
 *
 * @param vcpu 目标虚拟 CPU（未使用）
 * @param irq_no 虚拟中断编号（未使用）
 * @param reason 中断原因附加信息（未使用）
 * @return 恒返回 VMM_OK
 *
 * @details ARM64 未实现该操作，直接返回成功。
 */
int arch_vcpu_irq_clear(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    /* We don't implement this. */
    return VMM_OK;
}

/**
 * @brief 去置起（deassert）指定虚拟中断
 *
 * @param vcpu 目标虚拟 CPU
 * @param irq_no 虚拟中断编号，仅外部 IRQ/FIQ 会被处理
 * @param reason 中断原因附加信息（当前未使用）
 * @return 恒返回 VMM_OK
 *
 * @details VGIC 可用时外部 IRQ/FIQ 直接跳过；否则在 HCR 锁保护下对
 *          外部 IRQ 清除 VI 位、对外部 FIQ 清除 VF 位，并在 vcpu 正
 *          运行于当前物理 CPU 时同步写入 HCR_EL2。
 */
int arch_vcpu_irq_deassert(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    uint64_t    hcr;
    bool        update_hcr;
    irq_flags_t flags;

    /* Skip IRQ & FIQ if VGIC available */
    if (arm_vgic_avail(vcpu) && ((irq_no == CPU_EXTERNAL_IRQ) || (irq_no == CPU_EXTERNAL_FIQ))) {
        return VMM_OK;
    }

    vmm_spin_lock_irq_save(&arm_private(vcpu)->hcr_lock, flags);

    hcr        = arm_private(vcpu)->hcr;
    update_hcr = FALSE;

    switch (irq_no) {
        case CPU_EXTERNAL_IRQ:
            hcr &= ~HCR_VI_MASK;
            update_hcr = TRUE;
            break;

        case CPU_EXTERNAL_FIQ:
            hcr &= ~HCR_VF_MASK;
            update_hcr = TRUE;
            break;

        default:
            break;
    };

    if (update_hcr) {
        arm_private(vcpu)->hcr = hcr;

        if (vcpu == vmm_scheduler_current_vcpu()) {
            msr(hcr_el2, hcr);
        }
    }

    vmm_spin_unlock_irq_restore(&arm_private(vcpu)->hcr_lock, flags);

    return VMM_OK;
}

/**
 * @brief 查询虚拟 CPU 是否仍有挂起的中断
 *
 * @param vcpu 目标虚拟 CPU
 * @return VGIC 中存在挂起中断时返回 TRUE，否则返回 FALSE
 */
bool arch_vcpu_irq_pending(vmm_vcpu_t *vcpu)
{
    return arm_vgic_irq_pending(vcpu);
}
