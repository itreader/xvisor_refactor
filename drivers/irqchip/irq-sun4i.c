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
 * @file irq-sun4i.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Allwinner Sun4i interrupt controller
 *
 * The source has been largely adapted from Linux
 * drivers/irqchip/irq-sun4i.c
 *
 * The original code is licensed under the GPL.
 *
 * Allwinner A1X SoCs IRQ chip driver.
 *
 * Copyright (C) 2012 Maxime Ripard
 *
 * Maxime Ripard <maxime.ripard@free-electrons.com>
 *
 * Based on code from
 * Allwinner Technology Co., Ltd. <www.allwinnertech.com>
 * Benn Huang <benn@allwinnertech.com>
 *
 * This file is licensed under the terms of the GNU General Public
 * License version 2.  This program is licensed "as is" without any
 * warranty of any kind, whether express or implied.
 */

#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

/* Max number of irqs */
#define AW_NR_BANKS             3
#define AW_IRQS_PER_BANK        32
#define AW_NR_IRQS              (AW_NR_BANKS * AW_IRQS_PER_BANK)

/* Interrupt controller registers */
#define AW_INT_VECTOR_REG       (0x00)
#define AW_INT_BASE_ADR_REG     (0x04)
#define AW_INT_PROTECTION_REG   (0x08)
#define AW_INT_NMI_CTRL_REG     (0x0c)
#define AW_INT_IRQ_PENDING_REG0 (0x10)
#define AW_INT_IRQ_PENDING_REG1 (0x14)
#define AW_INT_IRQ_PENDING_REG2 (0x18)
#define AW_INT_FIQ_PENDING_REG0 (0x20)
#define AW_INT_FIQ_PENDING_REG1 (0x24)
#define AW_INT_FIQ_PENDING_REG2 (0x28)
#define AW_INT_SELECT_REG0      (0x30)
#define AW_INT_SELECT_REG1      (0x34)
#define AW_INT_SELECT_REG2      (0x38)
#define AW_INT_ENABLE_REG0      (0x40)
#define AW_INT_ENABLE_REG1      (0x44)
#define AW_INT_ENABLE_REG2      (0x48)
#define AW_INT_MASK_REG0        (0x50)
#define AW_INT_MASK_REG1        (0x54)
#define AW_INT_MASK_REG2        (0x58)
#define AW_INT_RESP_REG0        (0x60)
#define AW_INT_RESP_REG1        (0x64)
#define AW_INT_RESP_REG2        (0x68)
#define AW_INT_FASTFORCE_REG0   (0x70)
#define AW_INT_FASTFORCE_REG1   (0x74)
#define AW_INT_FASTFORCE_REG2   (0x78)
#define AW_INT_SRCPRIO_REG0     (0x80)
#define AW_INT_SRCPRIO_REG1     (0x84)
#define AW_INT_SRCPRIO_REG2     (0x88)
#define AW_INT_SRCPRIO_REG3     (0x8c)
#define AW_INT_SRCPRIO_REG4     (0x90)

/* Non-maskable interrupt number */
#define AW_INT_IRQNO_ENMI       0

struct aw_vic {
    struct vmm_host_irq_domain *domain;
    virtual_addr_t              base;
    void                       *protection;
    void                       *nmi_ctrl;
    void                       *irq_pend0;
    void                       *irq_pend1;
    void                       *irq_pend2;
    void                       *fiq_pend0;
    void                       *fiq_pend1;
    void                       *fiq_pend2;
    void                       *enable0;
    void                       *enable1;
    void                       *enable2;
    void                       *mask0;
    void                       *mask1;
    void                       *mask2;
};

static struct aw_vic awvic;

/**
 * @brief Allwinner INTC 中断应答
 *
 * @details 由硬件中断号确定所属 bank（0/1/2）与 bank 内位号，然后对该
 *          bank 关闭使能位、置位屏蔽位并回写挂起寄存器清除该中断。
 *          中断号超出 96（0..95）时不做任何操作。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 */
static void aw_irq_ack(vmm_host_irq_t *d)
{
    uint32_t mask = 1 << (d->hw_irq_num & 0x1f);

    if (d->hw_irq_num < 32) {
        vmm_writel(vmm_readl(awvic.enable0) & ~mask, awvic.enable0);
        vmm_writel(vmm_readl(awvic.mask0) | mask, awvic.mask0);
        vmm_writel(vmm_readl(awvic.irq_pend0) | mask, awvic.irq_pend0);
    } else if (d->hw_irq_num < 64) {
        vmm_writel(vmm_readl(awvic.enable1) & ~mask, awvic.enable1);
        vmm_writel(vmm_readl(awvic.mask1) | mask, awvic.mask1);
        vmm_writel(vmm_readl(awvic.irq_pend1) | mask, awvic.irq_pend1);
    } else if (d->hw_irq_num < 96) {
        vmm_writel(vmm_readl(awvic.enable2) & ~mask, awvic.enable2);
        vmm_writel(vmm_readl(awvic.mask2) | mask, awvic.mask2);
        vmm_writel(vmm_readl(awvic.irq_pend2) | mask, awvic.irq_pend2);
    }
}

/**
 * @brief 屏蔽一路 Allwinner INTC 中断
 *
 * @details 该控制器同时提供 enable 与 mask 两套寄存器，二者语义相反：
 *          清除 enable 中的位并把 mask 中对应位置 1，才真正禁止中断。
 *          中断号超出 96 时不做操作。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 */
static void aw_irq_mask(vmm_host_irq_t *d)
{
    uint32_t mask = 1 << (d->hw_irq_num & 0x1f);

    if (d->hw_irq_num < 32) {
        vmm_writel(vmm_readl(awvic.enable0) & ~mask, awvic.enable0);
        vmm_writel(vmm_readl(awvic.mask0) | mask, awvic.mask0);
    } else if (d->hw_irq_num < 64) {
        vmm_writel(vmm_readl(awvic.enable1) & ~mask, awvic.enable1);
        vmm_writel(vmm_readl(awvic.mask1) | mask, awvic.mask1);
    } else if (d->hw_irq_num < 96) {
        vmm_writel(vmm_readl(awvic.enable2) & ~mask, awvic.enable2);
        vmm_writel(vmm_readl(awvic.mask2) | mask, awvic.mask2);
    }
}

/**
 * @brief 使能一路 Allwinner INTC 中断
 *
 * @details 置位 enable 中对应位并清除 mask 中对应位。若使能的是 0 号
 *          中断（AW_INT_IRQNO_ENMI，外部 NMI 源），还必须回写挂起
 *          寄存器清除其挂起位，否则会立刻再次触发。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 */
static void aw_irq_unmask(vmm_host_irq_t *d)
{
    uint32_t mask = 1 << (d->hw_irq_num & 0x1f);

    if (d->hw_irq_num < 32) {
        vmm_writel(vmm_readl(awvic.enable0) | mask, awvic.enable0);
        vmm_writel(vmm_readl(awvic.mask0) & ~mask, awvic.mask0);

        /* must clear pending bit when NMI is enabled */
        if (d->hw_irq_num == AW_INT_IRQNO_ENMI) {
            vmm_writel(mask, awvic.irq_pend0);
        }
    } else if (d->hw_irq_num < 64) {
        vmm_writel(vmm_readl(awvic.enable1) | mask, awvic.enable1);
        vmm_writel(vmm_readl(awvic.mask1) & ~mask, awvic.mask1);
    } else if (d->hw_irq_num < 96) {
        vmm_writel(vmm_readl(awvic.enable2) | mask, awvic.enable2);
        vmm_writel(vmm_readl(awvic.mask2) & ~mask, awvic.mask2);
    }
}

static vmm_host_irq_chip_t aw_vic_chip = {
    .name       = "AW_INTC",
    .irq_ack    = aw_irq_ack,
    .irq_mask   = aw_irq_mask,
    .irq_unmask = aw_irq_unmask,
};

/**
 * @brief 扫描挂起寄存器得到当前应处理的中断
 *
 * @details 依次读取 bank0..2 的 IRQ 挂起寄存器，取第一个非零者；先用
 *          4 位一组跳过全零的 nibble，再用 1 位步进定位最低置位，从而
 *          得到 bank 内偏移，加上 bank 基号后换算为主机中断号。这种
 *          分级扫描比逐位判断更快。
 *
 * @param[in] cpu_irq_no 平台给出的 CPU 中断号（本实现未使用）
 * @param[in] prev_irq 上一次处理的中断号（本实现未使用）
 *
 * @return 主机中断号；三个 bank 均无挂起中断时返回 UINT_MAX
 */
static uint32_t aw_intc_irq_active(uint32_t cpu_irq_no, uint32_t prev_irq)
{
    register uint32_t i, s;

    /* Find pending irq */
    for (i = 0; i < 3; i++) {
        s = vmm_readl(awvic.irq_pend0 + (i * 4));

        if (!s) {
            continue;
        }

        i = i * 32;

        while (!(s & 0xF)) {
            i += 4;
            s >>= 4;
        }

        while (!(s & 0x1)) {
            i += 1;
            s >>= 1;
        }

        return vmm_host_irq_domain_find_mapping(awvic.domain, i);
    }

    /* Did not find any pending irq
     * so return invalid irq number
     */
    return UINT_MAX;
}

/**
 * @brief 解析 Allwinner INTC 的两单元中断描述
 *
 * @details 要求 intsize 为 2，第一单元为 bank 号（0..2），第二单元为
 *          bank 内位号（0..31）；越界通过 WARN_ON 记录并返回
 *          VMM_ERR_INVALID。成功后按 bank*32+bit 得到硬件中断号，类型
 *          置为 VMM_IRQ_TYPE_NONE。
 *
 * @param[in] d 目标 IRQ 域（未使用）
 * @param[in] ctrlr 中断控制器节点（未使用）
 * @param[in] intspec 中断描述数组
 * @param[in] intsize 描述单元个数
 * @param[out] out_hw_irq 计算出的硬件中断号
 * @param[out] out_type 中断触发类型
 *
 * @return 0 表示成功，VMM_ERR_INVALID 表示描述非法
 */
static int aw_intc_xlate(
    struct vmm_host_irq_domain *d, vmm_device_tree_node_t *ctrlr, const uint32_t *intspec, uint32_t intsize, uint64_t *out_hw_irq, uint32_t *out_type)
{
    if (WARN_ON(intsize != 2)) {
        return VMM_ERR_INVALID;
    }

    if (WARN_ON(intspec[0] >= AW_NR_BANKS)) {
        return VMM_ERR_INVALID;
    }

    if (WARN_ON(intspec[1] >= AW_IRQS_PER_BANK)) {
        return VMM_ERR_INVALID;
    }

    *out_hw_irq = intspec[0] * AW_IRQS_PER_BANK + intspec[1];
    *out_type   = VMM_IRQ_TYPE_NONE;

    return 0;
}

static struct vmm_host_irq_domain_ops aw_intc_ops = {
    .xlate = aw_intc_xlate,
};

/**
 * @brief 初始化 Allwinner Sun4i 中断控制器
 *
 * @details 读取可选 "irq_start" 作为域起始号，创建 96 路中断域并映射
 *          寄存器，预先算出各 bank 的使能/屏蔽/挂起寄存器地址。随后
 *          关闭全部中断、屏蔽全部中断、清除 IRQ 与 FIQ 挂起位、开启
 *          保护模式并把外部中断源类型配置为 0。最后为 96 个中断建立
 *          映射，统一绑定 aw_vic_chip 与电平中断处理，并注册 active
 *          IRQ 回调。
 *
 * @param[in] node "allwinner,sun4i-ic" 节点
 *
 * @return VMM_OK 表示成功；域创建失败返回 VMM_ERR_FAIL，寄存器映射
 *         失败返回该错误码并回滚已创建的域
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static int __init aw_intc_device_tree_init(vmm_device_tree_node_t *node)
{
    int      hirq, rc;
    uint32_t hw_irq_num, irq_start = 0;
    void    *base;

    if (vmm_device_tree_read_u32(node, "irq_start", &irq_start)) {
        irq_start = 0;
    }

    /* Create irq_domain */
    awvic.domain = vmm_host_irq_domain_add(node, (int)irq_start, AW_NR_IRQS, &aw_intc_ops, NULL);

    if (!awvic.domain) {
        return VMM_ERR_FAIL;
    }

    /* Map registers */
    rc = vmm_device_tree_request_regmap(node, &awvic.base, 0, "Allwinner INTC");

    if (rc) {
        vmm_host_irq_domain_remove(awvic.domain);
        return rc;
    }

    base             = (void *)awvic.base;

    /* Precompute register addresses */
    awvic.protection = base + AW_INT_PROTECTION_REG;
    awvic.nmi_ctrl   = base + AW_INT_NMI_CTRL_REG;
    awvic.irq_pend0  = base + AW_INT_IRQ_PENDING_REG0;
    awvic.irq_pend1  = base + AW_INT_IRQ_PENDING_REG1;
    awvic.irq_pend2  = base + AW_INT_IRQ_PENDING_REG2;
    awvic.fiq_pend0  = base + AW_INT_FIQ_PENDING_REG0;
    awvic.fiq_pend1  = base + AW_INT_FIQ_PENDING_REG1;
    awvic.fiq_pend2  = base + AW_INT_FIQ_PENDING_REG2;
    awvic.enable0    = base + AW_INT_ENABLE_REG0;
    awvic.enable1    = base + AW_INT_ENABLE_REG1;
    awvic.enable2    = base + AW_INT_ENABLE_REG2;
    awvic.mask0      = base + AW_INT_MASK_REG0;
    awvic.mask1      = base + AW_INT_MASK_REG1;
    awvic.mask2      = base + AW_INT_MASK_REG2;

    /* Disable & clear all interrupts */
    vmm_writel(0, awvic.enable0);
    vmm_writel(0, awvic.enable1);
    vmm_writel(0, awvic.enable2);
    vmm_writel(0xffffffff, awvic.mask0);
    vmm_writel(0xffffffff, awvic.mask1);
    vmm_writel(0xffffffff, awvic.mask2);

    /* Clear all pending interrupts */
    vmm_writel(0xffffffff, awvic.irq_pend0);
    vmm_writel(0xffffffff, awvic.irq_pend1);
    vmm_writel(0xffffffff, awvic.irq_pend2);
    vmm_writel(0xffffffff, awvic.fiq_pend0);
    vmm_writel(0xffffffff, awvic.fiq_pend1);
    vmm_writel(0xffffffff, awvic.fiq_pend2);

    /* Enable protection mode */
    vmm_writel(0x01, awvic.protection);

    /* Config the external interrupt source type */
    vmm_writel(0x00, awvic.nmi_ctrl);

    /* Setup irq_domain and irqchip */
    for (hw_irq_num = 0; hw_irq_num < AW_NR_IRQS; hw_irq_num++) {
        hirq = vmm_host_irq_domain_create_mapping(awvic.domain, hw_irq_num);
        BUG_ON(hirq < 0);
        vmm_host_irq_set_chip(hirq, &aw_vic_chip);
        vmm_host_irq_set_handler(hirq, vmm_handle_level_irq);
    }

    /* Set active irq callback */
    vmm_host_irq_set_active_callback(aw_intc_irq_active);

    return VMM_OK;
}

VMM_HOST_IRQ_INIT_DECLARE(sunxiintc, "allwinner,sun4i-ic", aw_intc_device_tree_init);
