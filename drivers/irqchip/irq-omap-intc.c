/**
 * Copyright (c) 2011 Pranav Sawargaonkar.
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
 * @file irq-omap-intc.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @author Pranav Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief OMAP2+ interrupt controller driver
 *
 * The source has been largely adapted from Linux
 * drivers/irqchip/irq-omap-intc.c
 *
 * The original code is licensed under the GPL.
 *
 * linux/arch/arm/mach-omap2/irq.c
 *
 * Interrupt handler for OMAP2 boards.
 *
 * Copyright (C) 2005 Nokia Corporation
 * Author: Paul Mundt <paul.mundt@nokia.com>
 *
 * This file is subject to the terms and conditions of the GNU General Public
 * License. See the file "COPYING" in the main directory of this archive
 * for more details.
 */

#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_stdio.h>

/** OMAP3/OMAP343X INTC IRQ Count */
#define INTC_OMAP3_NR_IRQS               96

#define INTC_BITS_PER_REG                32

#define INTC_REVISION                    0x00000000
#define INTC_REVISION_REV_S              0
#define INTC_REVISION_REV_M              0x000000FF

#define INTC_SYSCONFIG                   0x00000010
#define INTC_SYSCONFIG_SOFTRST_S         1
#define INTC_SYSCONFIG_SOFTRST_M         0x00000002
#define INTC_SYSCONFIG_AUTOIDLE_S        0
#define INTC_SYSCONFIG_AUTOIDLE_M        0x00000001

#define INTC_SYSSTATUS                   0x00000014
#define INTC_SYSSTATUS_RESETDONE_S       0
#define INTC_SYSSTATUS_RESETDONE_M       0x00000001

#define INTC_SIR_IRQ                     0x00000040
#define INTC_SIR_IRQ_SPURIOUSFLAG_S      7
#define INTC_SIR_IRQ_SPURIOUSFLAG_M      0xFFFFFF80
#define INTC_SIR_IRQ_ACTIVEIRQ_S         0
#define INTC_SIR_IRQ_ACTIVEIRQ_M         0x0000007F

#define INTC_SIR_FIQ                     0x00000044
#define INTC_SIR_FIQ_SPURIOUSFLAG_S      7
#define INTC_SIR_FIQ_SPURIOUSFLAG_M      0xFFFFFF80
#define INTC_SIR_FIQ_ACTIVEIRQ_S         0
#define INTC_SIR_FIQ_ACTIVEIRQ_M         0x0000007F

#define INTC_CONTROL                     0x00000048
#define INTC_CONTROL_NEWFIQAGR_S         1
#define INTC_CONTROL_NEWFIQAGR_M         0x00000002
#define INTC_CONTROL_NEWIRQAGR_S         0
#define INTC_CONTROL_NEWIRQAGR_M         0x00000001

#define INTC_PROTECTION                  0x0000004C
#define INTC_PROTECTION_PROTECTION_S     0
#define INTC_PROTECTION_PROTECTION_M     0x00000001

#define INTC_IDLE                        0x00000050
#define INTC_IDLE_TURBO_S                1
#define INTC_IDLE_TURBO_M                0x00000002
#define INTC_IDLE_FUNCIDLE_S             0
#define INTC_IDLE_FUNCIDLE_M             0x00000001

#define INTC_IRQ_PRIORITY                0x00000060
#define INTC_IRQ_PRIORITY_SPURIOUSFLAG_S 6
#define INTC_IRQ_PRIORITY_SPURIOUSFLAG_M 0xFFFFFFC0
#define INTC_IRQ_PRIORITY_ACTIVEIRQ_S    0
#define INTC_IRQ_PRIORITY_IRQPRIORITY_M  0x0000003F

#define INTC_FIQ_PRIORITY                0x00000064
#define INTC_FIQ_PRIORITY_SPURIOUSFLAG_S 6
#define INTC_FIQ_PRIORITY_SPURIOUSFLAG_M 0xFFFFFFC0
#define INTC_FIQ_PRIORITY_ACTIVEIRQ_S    0
#define INTC_FIQ_PRIORITY_IRQPRIORITY_M  0x0000003F

#define INTC_THRESHOLD                   0x00000068
#define INTC_THRESHOLD_PRIOTHRESHOLD_S   0
#define INTC_THRESHOLD_PRIOTHRESHOLD_M   0x000000FF

#define INTC_ITR(n)                      (0x00000080 + (0x20 * (n)))

#define INTC_MIR(n)                      (0x00000084 + (0x20 * (n)))

#define INTC_MIR_CLEAR(n)                (0x00000088 + (0x20 * (n)))

#define INTC_MIR_SET(n)                  (0x0000008C + (0x20 * (n)))

#define INTC_ISR_SET(n)                  (0x00000090 + (0x20 * (n)))

#define INTC_ISR_CLEAR(n)                (0x00000094 + (0x20 * (n)))

#define INTC_PENDING_IRQ(n)              (0x00000098 + (0x20 * (n)))

#define INTC_PENDING_FIQ(n)              (0x0000009C + (0x20 * (n)))

#define INTC_ILR(m)                      (0x00000100 + (0x04 * (m)))
#define INTC_ILR_PRIORITY_S              2
#define INTC_ILR_PRIORITY_M              0x000000FC
#define INTC_ILR_FIQNIRQ_S               1
#define INTC_ILR_FIQNIRQ_M               0x00000001

struct omap_intc {
    struct vmm_host_irq_domain *domain;
    void                       *base;
    virtual_addr_t              base_va;
    uint32_t                    nr_irqs;
};

static struct omap_intc intc;

#define intc_write(reg, val) vmm_writel((val), (void *)(intc.base + (reg)))
#define intc_read(reg)       vmm_readl((void *)(intc.base + (reg)))

/**
 * @brief 由 SIR 寄存器取得 OMAP INTC 当前活动中断
 *
 * @details 仅处理两种 ARMv7-A 外部中断类型：普通 IRQ 读 INTC_SIR_IRQ，
 *          FIQ 读 INTC_SIR_FIQ。若寄存器中虚假中断标志位被置位，或
 *          解码出的中断号不小于控制器支持的中断数，则视为无效并返回
 *          UINT_MAX；否则经 IRQ 域换算为主机中断号。
 *
 * @param[in] cpu_irq CPU 外部中断类型（IRQ 或 FIQ）
 * @param[in] prev_irq 上一次处理的中断号（本实现未使用）
 *
 * @return 主机中断号；虚假中断、越界或类型未知时返回 UINT_MAX
 */
static uint32_t intc_active_irq(uint32_t cpu_irq, uint32_t prev_irq)
{
    uint32_t hw_irq_num, ret = UINT_MAX;

    if (cpu_irq == CPU_EXTERNAL_IRQ) { /* armv7a IRQ */
        hw_irq_num = intc_read(INTC_SIR_IRQ);

        /* Spurious IRQ ? */
        if (hw_irq_num & INTC_SIR_IRQ_SPURIOUSFLAG_M) {
            goto done;
        }

        hw_irq_num = (hw_irq_num & INTC_SIR_IRQ_ACTIVEIRQ_M);

        if (intc.nr_irqs <= hw_irq_num) {
            goto done;
        }

        ret = vmm_host_irq_domain_find_mapping(intc.domain, hw_irq_num);
    } else if (cpu_irq == CPU_EXTERNAL_FIQ) { /* armv7a FIQ */
        hw_irq_num = intc_read(INTC_SIR_FIQ);

        /* Spurious FIQ ? */
        if (hw_irq_num & INTC_SIR_FIQ_SPURIOUSFLAG_M) {
            goto done;
        }

        hw_irq_num = (hw_irq_num & INTC_SIR_FIQ_ACTIVEIRQ_M);

        if (intc.nr_irqs <= hw_irq_num) {
            goto done;
        }

        ret = vmm_host_irq_domain_find_mapping(intc.domain, hw_irq_num);
    }

done:
    return ret;
}

/**
 * @brief 屏蔽单个 OMAP INTC 中断
 *
 * @details 每个 MIR 寄存器管理 32 个中断，用中断号除以 32 选择寄存器，
 *          用中断号对 32 取模得到位号，写 1 到该位即屏蔽。
 *
 * @param[in] irq 主机中断描述符，使用 hw_irq_num
 */
static void intc_mask(vmm_host_irq_t *irq)
{
    intc_write(INTC_MIR((irq->hw_irq_num / INTC_BITS_PER_REG)), 0x1 << (irq->hw_irq_num & (INTC_BITS_PER_REG - 1)));
}

/**
 * @brief 使能单个 OMAP INTC 中断
 *
 * @details 与屏蔽对称：向 INTC_MIR_CLEAR 对应寄存器写入该中断位，
 *          清除屏蔽。
 *
 * @param[in] irq 主机中断描述符，使用 hw_irq_num
 */
static void intc_unmask(vmm_host_irq_t *irq)
{
    intc_write(INTC_MIR_CLEAR((irq->hw_irq_num / INTC_BITS_PER_REG)), 0x1 << (irq->hw_irq_num & (INTC_BITS_PER_REG - 1)));
}

/**
 * @brief 通知 OMAP INTC 中断处理结束
 *
 * @details 向 INTC_CONTROL 写入 NEWIRQAGR 位，允许控制器向 CPU 再次
 *          上报新的 IRQ。控制器没有针对单个中断的 EOI，因此忽略 irq。
 *
 * @param[in] irq 主机中断描述符（本实现未使用）
 */
static void intc_eoi(vmm_host_irq_t *irq)
{
    intc_write(INTC_CONTROL, INTC_CONTROL_NEWIRQAGR_M);
}

static vmm_host_irq_chip_t intc_chip = {
    .name       = "INTC",
    .irq_mask   = intc_mask,
    .irq_unmask = intc_unmask,
    .irq_eoi    = intc_eoi,
};

static struct vmm_host_irq_domain_ops intc_ops = {
    .xlate = vmm_host_irq_domain_xlate_onecell,
};

/**
 * @brief 初始化 OMAP3 中断控制器
 *
 * @details 读取可选 "irq_start" 作为域起始号，按 nr_irqs 创建中断域
 *          并映射寄存器；随后置 SOFTRST 位软复位控制器，忙等
 *          SYSSTATUS 的 RESETDONE 位，再开启 autoidle。最后为该范围
 *          内每个中断建立映射，统一绑定 intc_chip 与 fast-EOI 处理
 *          方式，并注册 active IRQ 回调。
 *
 * @param[in] node 设备树节点
 * @param[in] nr_irqs 控制器支持的中断数量
 *
 * @return VMM_OK 表示成功；域创建失败返回 VMM_ERR_FAIL，寄存器映射
 *         失败返回该错误码并回滚已创建的域
 *
 * @note 等待复位完成的循环没有超时，硬件异常时会一直自旋。
 */
static int __init intc_init(vmm_device_tree_node_t *node, uint32_t nr_irqs)
{
    int      hirq, rc;
    uint32_t i, irq_start = 0;

    if (vmm_device_tree_read_u32(node, "irq_start", &irq_start)) {
        irq_start = 0;
    }

    intc.domain = vmm_host_irq_domain_add(node, (int)irq_start, nr_irqs, &intc_ops, NULL);

    if (!intc.domain) {
        return VMM_ERR_FAIL;
    }

    rc = vmm_device_tree_request_regmap(node, &intc.base_va, 0, "omap-intc");

    if (rc) {
        vmm_host_irq_domain_remove(intc.domain);
        return rc;
    }

    intc.base    = (void *)intc.base_va;
    intc.nr_irqs = nr_irqs;

    i            = intc_read(INTC_SYSCONFIG);
    i |= INTC_SYSCONFIG_SOFTRST_M; /* soft reset */
    intc_write(INTC_SYSCONFIG, i);

    /* Wait for reset to complete */
    while (!(intc_read(INTC_SYSSTATUS) & INTC_SYSSTATUS_RESETDONE_M)) {
    }

    /* Enable autoidle */
    intc_write(INTC_SYSCONFIG, INTC_SYSCONFIG_AUTOIDLE_M);

    /* Setup the Host IRQ subsystem. */
    for (i = 0; i < intc.nr_irqs; i++) {
        hirq = vmm_host_irq_domain_create_mapping(intc.domain, i);
        BUG_ON(hirq < 0);
        vmm_host_irq_set_chip(hirq, &intc_chip);
        vmm_host_irq_set_handler(hirq, vmm_handle_fast_eoi);
    }

    /* Set active IRQ callback */
    vmm_host_irq_set_active_callback(intc_active_irq);

    return VMM_OK;
}

/**
 * @brief OMAP3 中断控制器设备树探测入口
 *
 * @details 以 INTC_OMAP3_NR_IRQS（96）作为中断数量调用 intc_init。
 *
 * @param[in] node "ti,omap3-intc" 节点
 *
 * @return 同 intc_init 的返回值
 */
static int __init intc_init_dt(vmm_device_tree_node_t *node)
{
    return intc_init(node, INTC_OMAP3_NR_IRQS);
}

VMM_HOST_IRQ_INIT_DECLARE(ointc, "ti,omap3-intc", intc_init_dt);
