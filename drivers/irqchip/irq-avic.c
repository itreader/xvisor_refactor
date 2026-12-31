/**
 * Copyright (c) 2013 Jean-Christophe Dubois.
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
 * @file irq-avic.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief source file for AVIC interrupt controller support.
 *
 * Based on linux/arch/arm/mach-imx/avic.c
 *
 * Copyright 2004-2007 Freescale Semiconductor, Inc. All Rights Reserved.
 * Copyright 2008 Juergen Beisert, kernel@pengutronix.de
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 * MA  02110-1301, USA.
 */

#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_stdio.h>

#define AVIC_INTCNTL       0x00                   /* int control reg */
#define AVIC_NIMASK        0x04                   /* int mask reg */
#define AVIC_INTENNUM      0x08                   /* int enable number reg */
#define AVIC_INTDISNUM     0x0C                   /* int disable number reg */
#define AVIC_INTENABLEH    0x10                   /* int enable reg high */
#define AVIC_INTENABLEL    0x14                   /* int enable reg low */
#define AVIC_INTTYPEH      0x18                   /* int type reg high */
#define AVIC_INTTYPEL      0x1C                   /* int type reg low */
#define AVIC_NIPRIORITY(x) (0x20 + 4 * (7 - (x))) /* int priority */
#define AVIC_NIVECSR       0x40                   /* norm int vector/status */
#define AVIC_FIVECSR       0x44                   /* fast int vector/status */
#define AVIC_INTSRCH       0x48                   /* int source reg high */
#define AVIC_INTSRCL       0x4C                   /* int source reg low */
#define AVIC_INTFRCH       0x50                   /* int force reg high */
#define AVIC_INTFRCL       0x54                   /* int force reg low */
#define AVIC_NIPNDH        0x58                   /* norm int pending high */
#define AVIC_NIPNDL        0x5C                   /* norm int pending low */
#define AVIC_FIPNDH        0x60                   /* fast int pending high */
#define AVIC_FIPNDL        0x64                   /* fast int pending low */

#define AVIC_NUM_IRQS      64

struct avic_ctrl {
    struct vmm_host_irq_domain *domain;
    void                       *base;
    virtual_addr_t              base_va;
};

static struct avic_ctrl avic;

/**
 * @brief 查找 32 位状态寄存器中最低位的待处理中断
 *
 * @details 从 0 号位向上扫描，返回第一个置位的位置；调用者保证
 *          status 非 0。若传入 0，则返回 0，与“0 号中断待处理”
 *          无法区分，因此该函数只应在非零状态下调用。
 *
 * @param[in] status 中断挂起状态位图
 *
 * @return 置位的最低位数（0..31）
 */
static uint32_t avic_pending_int(uint32_t status)
{
    uint32_t ret;

    for (ret = 0; ret < 32; ret++) {
        if ((status >> ret) & 1) {
            return ret;
        }
    }

    /* This should not happen */
    return 0;
}

/**
 * @brief 读取 AVIC 挂起寄存器并返回当前应处理的主机中断号
 *
 * @details 先读高 32 位挂起寄存器 AVIC_NIPNDH，非零则中断号为
 *          32 加其最低置位；否则读低 32 位 AVIC_NIPNDL。得到硬件
 *          中断号后通过 IRQ 域换算为主机中断号。硬件中断号的高低
 *          顺序体现了 AVIC 的优先级约定。
 *
 * @param[in] cpu_irq_no 平台给出的 CPU 中断号（本实现未使用）
 * @param[in] prev_irq 上一次处理的中断号（本实现未使用）
 *
 * @return 待处理的主机中断号；无挂起中断时返回 UINT_MAX
 */
static uint32_t avic_active_irq(uint32_t cpu_irq_no, uint32_t prev_irq)
{
    uint32_t ret = UINT_MAX, hw_irq_num, status;

    if ((status = vmm_readl(avic.base + AVIC_NIPNDH))) {
        hw_irq_num = 32 + avic_pending_int(status);
        ret        = vmm_host_irq_domain_find_mapping(avic.domain, hw_irq_num);
    } else if ((status = vmm_readl(avic.base + AVIC_NIPNDL))) {
        hw_irq_num = avic_pending_int(status);
        ret        = vmm_host_irq_domain_find_mapping(avic.domain, hw_irq_num);
    }

    return ret;
}

/**
 * @brief 屏蔽单个 AVIC 中断
 *
 * @details 将该中断的硬件号写入 AVIC_INTDISNUM 寄存器，由硬件清除
 *          对应的使能位。
 *
 * @param[in] irq 主机中断描述符，使用其中的 hw_irq_num 字段
 */
static void avic_mask_irq(vmm_host_irq_t *irq)
{
    vmm_writel(irq->hw_irq_num, avic.base + AVIC_INTDISNUM);
}

/**
 * @brief 使能单个 AVIC 中断
 *
 * @details 将该中断的硬件号写入 AVIC_INTENNUM 寄存器，由硬件置位
 *          对应的使能位。
 *
 * @param[in] irq 主机中断描述符，使用其中的 hw_irq_num 字段
 */
static void avic_unmask_irq(vmm_host_irq_t *irq)
{
    vmm_writel(irq->hw_irq_num, avic.base + AVIC_INTENNUM);
}

static vmm_host_irq_chip_t avic_chip = {
    .name       = "AVIC",
    .irq_mask   = avic_mask_irq,
    .irq_unmask = avic_unmask_irq,
};

static struct vmm_host_irq_domain_ops avic_ops = {
    .xlate = vmm_host_irq_domain_xlate_onecell,
};

/**
 * @brief 探测并初始化 Freescale AVIC 中断控制器
 *
 * @details 读取可选的 "irq_start" 属性作为域起始号（缺省 0），创建
 *          64 路中断域并映射寄存器；随后把控制器置为复位状态：关闭
 *          全部中断、全部配置为 IRQ 而非 FIQ、8 个优先级全部清 0。
 *          最后为 64 个硬件中断建立映射，统一使用 avic_chip 与
 *          vmm_handle_fast_eoi 处理方式，并设置 active IRQ 回调。
 *
 * @param[in] node 设备树中 "freescale,avic" 节点
 *
 * @return VMM_OK 表示成功；域创建失败返回 VMM_ERR_FAIL，寄存器映射
 *         失败时返回该错误码并回滚已创建的域
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static int __init avic_init(vmm_device_tree_node_t *node)
{
    int      hirq, rc;
    uint32_t i, irq_start = 0;

    if (vmm_device_tree_read_u32(node, "irq_start", &irq_start)) {
        irq_start = 0;
    }

    /* Create domain */
    avic.domain = vmm_host_irq_domain_add(node, (int)irq_start, AVIC_NUM_IRQS, &avic_ops, NULL);

    if (!avic.domain) {
        return VMM_ERR_FAIL;
    }

    /* Map AVIC registers */
    rc = vmm_device_tree_request_regmap(node, &avic.base_va, 0, "AVIC");
    WARN(rc, "unable to map avic registers\n");

    if (rc) {
        vmm_host_irq_domain_remove(avic.domain);
        return rc;
    }

    avic.base = (void *)avic.base_va;

    /* put the AVIC into the reset value with
     * all interrupts disabled
     */
    vmm_writel(0, avic.base + AVIC_INTCNTL);
    vmm_writel(0x1f, avic.base + AVIC_NIMASK);

    /* disable all interrupts */
    vmm_writel(0, avic.base + AVIC_INTENABLEH);
    vmm_writel(0, avic.base + AVIC_INTENABLEL);

    /* all IRQ no FIQ */
    vmm_writel(0, avic.base + AVIC_INTTYPEH);
    vmm_writel(0, avic.base + AVIC_INTTYPEL);

    /* Set default priority value (0) for all IRQ's */
    for (i = 0; i < 8; i++) {
        vmm_writel(0, avic.base + AVIC_NIPRIORITY(i));
    }

    /* Setup domain and chip */
    for (i = 0; i < AVIC_NUM_IRQS; i++) {
        hirq = vmm_host_irq_domain_create_mapping(avic.domain, i);
        BUG_ON(hirq < 0);
        vmm_host_irq_set_chip(hirq, &avic_chip);
        vmm_host_irq_set_handler(hirq, vmm_handle_fast_eoi);
    }

    /* Set active irq callback */
    vmm_host_irq_set_active_callback(avic_active_irq);

    return VMM_OK;
}

VMM_HOST_IRQ_INIT_DECLARE(favic, "freescale,avic", avic_init);
