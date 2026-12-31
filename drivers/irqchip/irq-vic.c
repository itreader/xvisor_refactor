/**
 * Copyright (c) 2012 Jean-Christophe Dubois.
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
 * @file irq-vic.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief PL190 Vectored Interrupt Controller source
 *
 * The source has been largely adapted from Linux
 * drivers/irqchip/irq-vic.c
 *
 * The original code is licensed under the GPL.
 *
 *  linux/arch/arm/common/vic.c
 *
 *  Copyright (C) 1999 - 2003 ARM Limited
 *  Copyright (C) 2000 Deep Blue Solutions Ltd
 */

#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#define VIC_NR_IRQS             32
#define VIC_IRQ_STATUS          0x00
#define VIC_FIQ_STATUS          0x04
#define VIC_RAW_STATUS          0x08
#define VIC_INT_SELECT          0x0c /* 1 = FIQ, 0 = IRQ */
#define VIC_INT_ENABLE          0x10 /* 1 = enable, 0 = disable */
#define VIC_INT_ENABLE_CLEAR    0x14
#define VIC_INT_SOFT            0x18
#define VIC_INT_SOFT_CLEAR      0x1c
#define VIC_PROTECT             0x20
#define VIC_PL190_VECT_ADDR     0x30  /* PL190 only */
#define VIC_PL190_DEF_VECT_ADDR 0x34  /* PL190 only */

#define VIC_VECT_ADDR0          0x100 /* 0 to 15 (0..31 PL192) */
#define VIC_VECT_CNTL0          0x200 /* 0 to 15 (0..31 PL192) */
#define VIC_ITCR                0x300 /* VIC test control register */

#define VIC_VECT_CNTL_ENABLE    (1 << 5)

#define VIC_PL192_VECT_ADDR     0xF00

struct vic_chip_data {
    vmm_device_tree_node_t     *node;
    virtual_addr_t              base;
    struct vmm_host_irq_domain *domain;
};

#ifndef VIC_MAX_NR
#define VIC_MAX_NR 1
#endif

static struct vic_chip_data vic_data[VIC_MAX_NR];

/**
 * @brief 取得该中断所属 VIC 实例的寄存器基址
 *
 * @details 通过中断描述符取回探测时保存的 chip_data，再转成 void *
 *          以便做指针偏移运算。调用前必须已用
 *          vmm_host_irq_set_chip_data 绑定实例数据。
 *
 * @param[in] d 主机中断描述符
 *
 * @return 该中断所属控制器的虚拟基址
 */
static inline void *vic_base(vmm_host_irq_t *d)
{
    struct vic_chip_data *v = vmm_host_irq_get_chip_data(d);

    return (void *)v->base;
}

/**
 * @brief 读取 VIC 状态寄存器并返回当前待处理的主机中断号
 *
 * @details 只处理 vic_data[0]（VIC_MAX_NR 默认为 1 个实例），读
 *          VIC_IRQ_STATUS 后从 0 号位向上扫描最低的置位，将其硬件号
 *          经 IRQ 域换算为主机中断号。状态为 0 时直接返回 UINT_MAX。
 *
 * @param[in] cpu_nr 平台给出的 CPU 中断号（本实现未使用）
 * @param[in] prev_irq 上一次处理的中断号（本实现未使用）
 *
 * @return 待处理的主机中断号；无挂起中断时返回 UINT_MAX
 */
static uint32_t vic_active_irq(uint32_t cpu_nr, uint32_t prev_irq)
{
    uint32_t              hw_irq_num, int_status, ret = UINT_MAX;
    struct vic_chip_data *v = &vic_data[0];

    int_status              = vmm_readl((void *)v->base + VIC_IRQ_STATUS);

    if (!int_status) {
        goto done;
    }

    for (hw_irq_num = 0; hw_irq_num < VIC_NR_IRQS; hw_irq_num++) {
        if (!((int_status >> hw_irq_num) & 0x1)) {
            continue;
        }

        ret = vmm_host_irq_domain_find_mapping(v->domain, hw_irq_num);
        goto done;
    }

done:
    return ret;
}

/**
 * @brief 屏蔽单个 VIC 中断
 *
 * @details 向 VIC_INT_ENABLE_CLEAR 写入该中断对应的位，硬件会清除
 *          使能位。写 1 生效、写 0 无效，因此无需读改写。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num 与 chip_data
 */
static void vic_mask_irq(vmm_host_irq_t *d)
{
    vmm_writel(1 << d->hw_irq_num, vic_base(d) + VIC_INT_ENABLE_CLEAR);
}

/**
 * @brief 使能单个 VIC 中断
 *
 * @details 向 VIC_INT_ENABLE 写入该中断对应的位以置位使能。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num 与 chip_data
 */
static void vic_unmask_irq(vmm_host_irq_t *d)
{
    vmm_writel(1 << d->hw_irq_num, vic_base(d) + VIC_INT_ENABLE);
}

/**
 * @brief VIC 中断应答
 *
 * @details 先清除使能位以屏蔽该中断，再清软件触发挂起位（防止本次
 *          中断来自 VIC_INT_SOFT），最后重新置位使能，使电平中断在
 *          处理过程中保持可再次到来。这一顺序保证应答不会丢失中断。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num 与 chip_data
 */
static void vic_ack_irq(vmm_host_irq_t *d)
{
    vmm_writel(1 << d->hw_irq_num, vic_base(d) + VIC_INT_ENABLE_CLEAR);
    /* moreover, clear the soft-triggered, in case it was the reason */
    vmm_writel(1 << d->hw_irq_num, vic_base(d) + VIC_INT_SOFT_CLEAR);

    vmm_writel(1 << d->hw_irq_num, vic_base(d) + VIC_INT_ENABLE);
}

static vmm_host_irq_chip_t vic_chip = {
    .name       = "VIC",
    .irq_ack    = vic_ack_irq,
    .irq_mask   = vic_mask_irq,
    .irq_unmask = vic_unmask_irq,
};

/**
 * @brief 将 VIC 置于全部中断关闭的初始状态
 *
 * @details 依次把所有中断配置为 IRQ（清 VIC_INT_SELECT）、关闭使能、
 *          清除全部使能位、关闭测试模式，并清除所有软件触发挂起位。
 *
 * @param[in] base VIC 寄存器虚拟基址
 */
static void vic_disable(void *base)
{
    vmm_writel(0, base + VIC_INT_SELECT);
    vmm_writel(0, base + VIC_INT_ENABLE);
    vmm_writel(~0, base + VIC_INT_ENABLE_CLEAR);
    vmm_writel(0, base + VIC_ITCR);
    vmm_writel(~0, base + VIC_INT_SOFT_CLEAR);
}

/**
 * @brief 清除 VIC 中已锁存的向量地址状态
 *
 * @details 先向 VIC_PL190_VECT_ADDR 写 0，随后循环 19 次“读-回写”
 *          该寄存器；PL190 规定这种访问序列用于丢弃已锁存的向量地址，
 *          从而清掉上电或复位前遗留的中断状态。
 *
 * @param[in] base VIC 寄存器虚拟基址
 */
static void vic_clear_interrupts(void *base)
{
    uint32_t i;

    vmm_writel(0, base + VIC_PL190_VECT_ADDR);

    for (i = 0; i < 19; i++) {
        uint32_t value;

        value = vmm_readl(base + VIC_PL190_VECT_ADDR);
        vmm_writel(value, base + VIC_PL190_VECT_ADDR);
    }
}

/**
 * @brief 配置 VIC 的向量控制寄存器
 *
 * @details 为 0..15 号向量槽写入 VIC_VECT_CNTL_ENABLE 与槽号，使能
 *          向量化中断；再把默认向量地址设为 32（即无有效向量的中断
 *          走默认处理入口）。
 *
 * @param[in] base VIC 寄存器虚拟基址
 */
static void vic_init2(void *base)
{
    int i;

    for (i = 0; i < 16; i++) {
        void *reg = base + VIC_VECT_CNTL0 + (i * 4);
        vmm_writel(VIC_VECT_CNTL_ENABLE | i, reg);
    }

    vmm_writel(32, base + VIC_PL190_DEF_VECT_ADDR);
}

static struct vmm_host_irq_domain_ops vic_ops = {
    .xlate = vmm_host_irq_domain_xlate_onecell,
};

/**
 * @brief 由设备树节点初始化一个 VIC 实例
 *
 * @details 固定使用 vic_data[0]（VIC_MAX_NR 默认 1）。读取可选的
 *          "irq_start" 作为域起始号，创建 32 路中断域并映射寄存器；
 *          然后为 32 个硬件中断建立映射，绑定 vic_chip、实例数据与
 *          电平中断处理方式；最后关闭全部中断、清除残留状态、配置
 *          向量控制寄存器并注册 active IRQ 回调。
 *
 * @param[in] node 设备树中 "arm,versatile-vic" 节点
 * @param[in] parent 父节点（本实现未使用，保留以兼容调用形式）
 *
 * @return VMM_OK 表示成功；域创建失败返回 VMM_ERR_FAIL，寄存器映射
 *         失败时返回该错误码并回滚已创建的域
 */
static int __init vic_device_tree_init(vmm_device_tree_node_t *node, vmm_device_tree_node_t *parent)
{
    int                   hirq, rc;
    uint32_t              hw_irq_num, irq_start = 0;
    struct vic_chip_data *v = &vic_data[0];

    v->node                 = node;

    if (vmm_device_tree_read_u32(node, "irq_start", &irq_start)) {
        irq_start = 0;
    }

    v->domain = vmm_host_irq_domain_add(node, (int)irq_start, VIC_NR_IRQS, &vic_ops, NULL);

    if (!v->domain) {
        return VMM_ERR_FAIL;
    }

    rc = vmm_device_tree_request_regmap(node, &v->base, 0, "Versatile VIC");

    if (rc) {
        vmm_host_irq_domain_remove(v->domain);
        return rc;
    }

    for (hw_irq_num = 0; hw_irq_num < VIC_NR_IRQS; hw_irq_num++) {
        hirq = vmm_host_irq_domain_create_mapping(v->domain, hw_irq_num);
        BUG_ON(hirq < 0);
        vmm_host_irq_set_chip(hirq, &vic_chip);
        vmm_host_irq_set_chip_data(hirq, v);
        vmm_host_irq_set_handler(hirq, vmm_handle_level_irq);
    }

    /* Disable all interrupts initially. */
    vic_disable((void *)v->base);

    /* Make sure we clear all existing interrupts */
    vic_clear_interrupts((void *)v->base);

    vic_init2((void *)v->base);

    vmm_host_irq_set_active_callback(vic_active_irq);

    return VMM_OK;
}

/**
 * @brief VIC 设备树探测入口
 *
 * @details 以 parent 为 NULL 转调 vic_device_tree_init，完成单个
 *          VIC 实例的注册。
 *
 * @param[in] node 设备树中 "arm,versatile-vic" 节点
 *
 * @return 同 vic_device_tree_init 的返回值
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static int __init vic_init(vmm_device_tree_node_t *node)
{
    return vic_device_tree_init(node, NULL);
}

VMM_HOST_IRQ_INIT_DECLARE(vvic, "arm,versatile-vic", vic_init);
