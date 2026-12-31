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
 * @file cpu_vcpu_irq.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 虚拟 CPU 中断处理相关实现
 *
 * @details ARM32VE 的虚拟中断分为两类：外部 IRQ/FIQ 通过 HCR 的 VI/VF
 *          位注入（若存在 VGIC 则改由 VGIC 管理），未定义指令、预取 abort、
 *          数据 abort 等异常在 arch_vcpu_irq_execute() 中通过注入例程合成。
 */

#include <arch_vcpu.h>
#include <cpu_defines.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_inject.h>
#include <vmm_error.h>
#include <vmm_scheduler.h>
#include <vmm_vcpu_irq.h>

/**
 * @brief 获取虚拟 CPU 支持的中断数量
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @return 虚拟中断数量 CPU_IRQ_NR
 */
uint32_t arch_vcpu_irq_count(vmm_vcpu_t *vcpu)
{
    return CPU_IRQ_NR;
}

/**
 * @brief 获取指定虚拟中断的优先级
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @param irq_no 虚拟中断号
 * @return 数值越小优先级越高：复位中断为 0，未定义指令中断为 1，
 *         软中断、取指/数据 abort、Hyp 陷阱、外部 IRQ/FIQ 为 2，
 *         其余中断为默认值 3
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
 * @brief 断言（请求注入）虚拟 CPU 的外部中断
 *
 * @param vcpu 虚拟 CPU
 * @param irq_no 虚拟中断号，仅 CPU_EXTERNAL_IRQ 与 CPU_EXTERNAL_FIQ 有效
 * @param reason 中断触发原因（当前未使用）
 * @return 恒返回 VMM_OK
 *
 * @details 在 hcr_lock 保护下修改软件缓存的 HCR：IRQ 置位 VI、FIQ 置位 VF；
 *          若该 vCPU 正在本 CPU 上运行则同步写回硬件 HCR。存在 VGIC 时外部
 *          IRQ/FIQ 交由 VGIC 处理，此处直接返回。
 * @note 调用方须保证 vcpu 及其 arm_private 数据有效；VI/VF 位由
 *       arch_vcpu_irq_deassert() 负责清零。
 */
int arch_vcpu_irq_assert(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    uint32_t    hcr;
    bool        update_hcr;
    irq_flags_t flags;

    /* Skip IRQ & FIQ if VGIC available */
    if (arm_vgic_avail(vcpu) && ((irq_no == CPU_EXTERNAL_IRQ) || (irq_no == CPU_EXTERNAL_FIQ))) {
        return VMM_OK;
    }

    vmm_spin_lock_irq_save_lite(&arm_private(vcpu)->hcr_lock, flags);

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

        if (vmm_scheduler_current_vcpu() == vcpu) {
            write_hcr(hcr);
        }
    }

    vmm_spin_unlock_irq_restore_lite(&arm_private(vcpu)->hcr_lock, flags);

    return VMM_OK;
}

/**
 * @brief 判断是否允许同时执行多个虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @param regs 虚拟 CPU 的架构寄存器（当前未使用）
 * @return 恒返回 FALSE，ARM32VE 一次只注入一个虚拟中断
 */
bool arch_vcpu_irq_can_execute_multiple(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    return FALSE;
}

/**
 * @brief 执行（注入）指定的虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU
 * @param regs 虚拟 CPU 的架构寄存器，注入异常时用于构造客户机异常现场
 * @param irq_no 虚拟中断号
 * @param reason 中断触发原因；数据 abort 时作为出错虚拟地址（强转为
 *               virtual_addr_t），其他中断不使用
 * @return 注入例程的返回值；未实现注入的中断及外部中断场景返回 VMM_OK
 *
 * @details 存在 VGIC 时外部 IRQ/FIQ 仅刷新 VGIC 挂起状态后返回；否则按
 *          中断号调用未定义指令、预取 abort、数据 abort 的注入例程，最后
 *          在 hcr_lock 保护下把软件缓存的 HCR 写回硬件。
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

    /* Update HCR in HW */
    vmm_spin_lock_irq_save_lite(&arm_private(vcpu)->hcr_lock, flags);

    write_hcr(arm_private(vcpu)->hcr);

    vmm_spin_unlock_irq_restore_lite(&arm_private(vcpu)->hcr_lock, flags);

    return rc;
}

/**
 * @brief 强制清除指定的虚拟 CPU 中断
 *
 * @param vcpu 虚拟 CPU（当前未使用）
 * @param irq_no 虚拟中断号（当前未使用）
 * @param reason 中断触发原因（当前未使用）
 * @return 恒返回 VMM_OK
 *
 * @details ARM32VE 未实现该操作：HCR 的 VI/VF 位会在客户机响应中断后由
 *          硬件自动清除，异常注入本身也不需要额外清除步骤。
 */
int arch_vcpu_irq_clear(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    /* We don't implement this. */
    return VMM_OK;
}

/**
 * @brief 取消断言虚拟 CPU 的外部中断
 *
 * @param vcpu 虚拟 CPU
 * @param irq_no 虚拟中断号，仅 CPU_EXTERNAL_IRQ 与 CPU_EXTERNAL_FIQ 有效
 * @param reason 中断触发原因（当前未使用）
 * @return 恒返回 VMM_OK
 *
 * @details 在 hcr_lock 保护下修改软件缓存的 HCR：IRQ 清位 VI、FIQ 清位 VF；
 *          若该 vCPU 正在本 CPU 上运行则同步写回硬件 HCR。存在 VGIC 时外部
 *          IRQ/FIQ 由 VGIC 管理，此处直接返回。
 */
int arch_vcpu_irq_deassert(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    uint32_t    hcr;
    bool        update_hcr;
    irq_flags_t flags;

    /* Skip IRQ & FIQ if VGIC available */
    if (arm_vgic_avail(vcpu) && ((irq_no == CPU_EXTERNAL_IRQ) || (irq_no == CPU_EXTERNAL_FIQ))) {
        return VMM_OK;
    }

    vmm_spin_lock_irq_save_lite(&arm_private(vcpu)->hcr_lock, flags);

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

        if (vmm_scheduler_current_vcpu() == vcpu) {
            write_hcr(hcr);
        }
    }

    vmm_spin_unlock_irq_restore_lite(&arm_private(vcpu)->hcr_lock, flags);

    return VMM_OK;
}

/**
 * @brief 检查虚拟 CPU 是否存在待处理的中断
 *
 * @param vcpu 虚拟 CPU
 * @return 存在待处理的虚拟中断返回 TRUE，否则返回 FALSE
 *
 * @details 仅查询 VGIC 的中断挂起状态；通过 HCR VI/VF 位注入的外部中断
 *          由硬件在客户机进入中断时自行响应，不在此判断范围内。
 */
bool arch_vcpu_irq_pending(vmm_vcpu_t *vcpu)
{
    return arm_vgic_irq_pending(vcpu);
}
