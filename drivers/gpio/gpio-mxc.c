/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * MXC GPIO support. (c) 2008 Daniel Mack <daniel@caiaq.de>
 * Copyright 2008 Juergen Beisert, kernel@pengutronix.de
 *
 * Based on code from Freescale,
 * Copyright (C) 2004-2010 Freescale Semiconductor, Inc. All Rights Reserved.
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
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 *
 * @file gpio-mxc.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief MXC GPIO support
 */

#include <asm-generic/bug.h>
#include <linux/err.h>
#include <linux/gpio.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irq_domain.h>
#include <linux/irqchip/chained_irq.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

enum mxc_gpio_hwtype {
    IMX1_GPIO,  /* runs on i.mx1 */
    IMX21_GPIO, /* runs on i.mx21 and i.mx27 */
    IMX31_GPIO, /* runs on i.mx31 */
    IMX35_GPIO, /* runs on all other i.mx */
};

/* device type dependent stuff */
struct mxc_gpio_hwdata {
    unsigned dr_reg;
    unsigned gdir_reg;
    unsigned psr_reg;
    unsigned icr1_reg;
    unsigned icr2_reg;
    unsigned imr_reg;
    unsigned isr_reg;
    int      edge_sel_reg;
    unsigned low_level;
    unsigned high_level;
    unsigned rise_edge;
    unsigned fall_edge;
};

struct mxc_gpio_port {
    list_head_t                 node;
    void __iomem               *base;
    uint32_t                    irq;
    uint32_t                    irq_high;
    struct vmm_host_irq_domain *domain;
    struct gpio_chip            gc;
    uint32_t                    both_edges;
};

static struct mxc_gpio_hwdata imx1_imx21_gpio_hwdata = {
    .dr_reg       = 0x1c,
    .gdir_reg     = 0x00,
    .psr_reg      = 0x24,
    .icr1_reg     = 0x28,
    .icr2_reg     = 0x2c,
    .imr_reg      = 0x30,
    .isr_reg      = 0x34,
    .edge_sel_reg = -EINVAL,
    .low_level    = 0x03,
    .high_level   = 0x02,
    .rise_edge    = 0x00,
    .fall_edge    = 0x01,
};

static struct mxc_gpio_hwdata imx31_gpio_hwdata = {
    .dr_reg       = 0x00,
    .gdir_reg     = 0x04,
    .psr_reg      = 0x08,
    .icr1_reg     = 0x0c,
    .icr2_reg     = 0x10,
    .imr_reg      = 0x14,
    .isr_reg      = 0x18,
    .edge_sel_reg = -EINVAL,
    .low_level    = 0x00,
    .high_level   = 0x01,
    .rise_edge    = 0x02,
    .fall_edge    = 0x03,
};

static struct mxc_gpio_hwdata imx35_gpio_hwdata = {
    .dr_reg       = 0x00,
    .gdir_reg     = 0x04,
    .psr_reg      = 0x08,
    .icr1_reg     = 0x0c,
    .icr2_reg     = 0x10,
    .imr_reg      = 0x14,
    .isr_reg      = 0x18,
    .edge_sel_reg = 0x1c,
    .low_level    = 0x00,
    .high_level   = 0x01,
    .rise_edge    = 0x02,
    .fall_edge    = 0x03,
};

static enum mxc_gpio_hwtype    mxc_gpio_hwtype;
static struct mxc_gpio_hwdata *mxc_gpio_hwdata;

#define GPIO_DR             (mxc_gpio_hwdata->dr_reg)
#define GPIO_GDIR           (mxc_gpio_hwdata->gdir_reg)
#define GPIO_PSR            (mxc_gpio_hwdata->psr_reg)
#define GPIO_ICR1           (mxc_gpio_hwdata->icr1_reg)
#define GPIO_ICR2           (mxc_gpio_hwdata->icr2_reg)
#define GPIO_IMR            (mxc_gpio_hwdata->imr_reg)
#define GPIO_ISR            (mxc_gpio_hwdata->isr_reg)
#define GPIO_EDGE_SEL       (mxc_gpio_hwdata->edge_sel_reg)

#define GPIO_INT_LOW_LEV    (mxc_gpio_hwdata->low_level)
#define GPIO_INT_HIGH_LEV   (mxc_gpio_hwdata->high_level)
#define GPIO_INT_RISE_EDGE  (mxc_gpio_hwdata->rise_edge)
#define GPIO_INT_FALL_EDGE  (mxc_gpio_hwdata->fall_edge)
#define GPIO_INT_BOTH_EDGES 0x4

static struct platform_device_id mxc_gpio_devtype[] = {
    {
     .name        = "imx1-gpio",
     .driver_data = IMX1_GPIO,
     },
    {
     .name        = "imx21-gpio",
     .driver_data = IMX21_GPIO,
     },
    {
     .name        = "imx31-gpio",
     .driver_data = IMX31_GPIO,
     },
    {
     .name        = "imx35-gpio",
     .driver_data = IMX35_GPIO,
     },
    {
     /* sentinel */
    }
};

static const struct vmm_device_tree_nodeid mxc_gpio_device_tree_ids[] = {
    {
     .compatible = "fsl,imx1-gpio",
     .data       = &mxc_gpio_devtype[IMX1_GPIO],
     },
    {
     .compatible = "fsl,imx21-gpio",
     .data       = &mxc_gpio_devtype[IMX21_GPIO],
     },
    {
     .compatible = "fsl,imx31-gpio",
     .data       = &mxc_gpio_devtype[IMX31_GPIO],
     },
    {
     .compatible = "fsl,imx35-gpio",
     .data       = &mxc_gpio_devtype[IMX35_GPIO],
     },
    {/* sentinel */}
};

/*
 * MX2 has one interrupt *for all* gpio ports. The list is used
 * to save the references to all ports, so that mx2_gpio_irq_handler
 * can walk through all interrupt status registers.
 */
static LIST_HEAD(mxc_gpio_ports);

/**
 * @brief 设置 i.MX GPIO 中断的触发类型
 *
 * @details 由中断号反查端口与芯片内偏移，先清除该位的“双边沿跟踪”标记，再把
 *      IRQ_TYPE_* 翻译成控制器编码：上升/下降沿、低/高电平直接映射；双沿在
 *      硬件支持 EDGE_SEL 时用 GPIO_INT_BOTH_EDGES，否则读取当前电平并设置
 *      相反电平触发，同时在 both_edges 中登记该位以便中断处理时翻转。支持
 *      EDGE_SEL 时写该寄存器，非双沿模式再按偏移写 ICR1（低 16 位）或 ICR2
 *      （高 16 位）的 2 位字段，最后写 1 到 ISR 清除挂起状态。
 *
 * @param[in] d 目标中断。
 * @param[in] type IRQ_TYPE_* 触发类型。
 *
 * @return 0 表示设置成功；遇到不支持的类型返回 -EINVAL。
 */

static int gpio_set_irq_type(vmm_host_irq_t *d, uint32_t type)
{
    struct mxc_gpio_port *port = vmm_host_irq_get_chip_data(d);
    uint32_t              bit, val;
    uint32_t              gpio_idx = vmm_host_irq_domain_to_hw_irq(port->domain, d->num);
    uint32_t              gpio     = port->gc.base + gpio_idx;
    int                   edge;
    void __iomem         *reg = port->base;

    port->both_edges &= ~(1 << gpio_idx);

    switch (type) {
        case IRQ_TYPE_EDGE_RISING:
            edge = GPIO_INT_RISE_EDGE;
            break;

        case IRQ_TYPE_EDGE_FALLING:
            edge = GPIO_INT_FALL_EDGE;
            break;

        case IRQ_TYPE_EDGE_BOTH:
            if (GPIO_EDGE_SEL >= 0) {
                edge = GPIO_INT_BOTH_EDGES;
            } else {
                val = __gpio_get_value(gpio);

                if (val) {
                    edge = GPIO_INT_LOW_LEV;
                    pr_debug("mxc: set GPIO %d to low trigger\n", gpio);
                } else {
                    edge = GPIO_INT_HIGH_LEV;
                    pr_debug("mxc: set GPIO %d to high trigger\n", gpio);
                }

                port->both_edges |= 1 << gpio_idx;
            }

            break;

        case IRQ_TYPE_LEVEL_LOW:
            edge = GPIO_INT_LOW_LEV;
            break;

        case IRQ_TYPE_LEVEL_HIGH:
            edge = GPIO_INT_HIGH_LEV;
            break;

        default:
            return -EINVAL;
    }

    if (GPIO_EDGE_SEL >= 0) {
        val = readl(port->base + GPIO_EDGE_SEL);

        if (edge == GPIO_INT_BOTH_EDGES) {
            writel(val | (1 << gpio_idx), port->base + GPIO_EDGE_SEL);
        } else {
            writel(val & ~(1 << gpio_idx), port->base + GPIO_EDGE_SEL);
        }
    }

    if (edge != GPIO_INT_BOTH_EDGES) {
        reg += GPIO_ICR1 + ((gpio_idx & 0x10) >> 2); /* lower or upper register */
        bit = gpio_idx & 0xf;
        val = readl(reg) & ~(0x3 << (bit << 1));
        writel(val | (edge << (bit << 1)), reg);
    }

    writel(1 << gpio_idx, port->base + GPIO_ISR);

    return 0;
}

/**
 * @brief 翻转双边沿触发引脚的电平触发极性
 *
 * @details 读取该引脚在 ICR1/ICR2 中的 2 位触发编码：高电平触发改为低电平、
 *      低电平触发改为高电平后写回。这种“软件双边沿”用于硬件不支持 EDGE_SEL
 *      的控制器。遇到其他编码说明配置异常，打印错误并放弃修改。
 *
 * @param[in] port 目标 GPIO 端口。
 * @param[in] gpio 端口内引脚偏移（0..31），不是全局 GPIO 编号。
 */

void __noinline mxc_flip_edge(struct mxc_gpio_port *port, uint32_t gpio)
{
    void __iomem *reg = port->base;
    uint32_t      bit, val;
    int           edge;

    reg += GPIO_ICR1 + ((gpio & 0x10) >> 2); /* lower or upper register */
    bit  = gpio & 0xf;
    val  = readl(reg);
    edge = (val >> (bit << 1)) & 3;
    val &= ~(0x3 << (bit << 1));

    if (edge == GPIO_INT_HIGH_LEV) {
        edge = GPIO_INT_LOW_LEV;
        pr_debug("mxc: switch GPIO %d to low trigger\n", gpio);
    } else if (edge == GPIO_INT_LOW_LEV) {
        edge = GPIO_INT_HIGH_LEV;
        pr_debug("mxc: switch GPIO %d to high trigger\n", gpio);
    } else {
        pr_err("mxc: invalid configuration for GPIO %d: %x\n", gpio, edge);
        return;
    }

    writel(val | (edge << (bit << 1)), reg);
}

/**
 * @brief 处理一个端口 32 位状态寄存器中的全部中断
 *
 * @details 循环取 irq_stat 中最高置位（fls - 1）作为偏移：若该位登记为双边沿
 *      则先 mxc_flip_edge() 翻转极性；随后在端口中断域中查映射，取出中断描述
 *      并交给 vmm_handle_level_irq()（会完成 mask/ack/eoi 流程），最后清除该
 *      位继续处理下一位。
 *
 * @param[in] port 目标 GPIO 端口。
 * @param[in] irq_stat 待处理的状态位图，函数内部会逐位清除。
 */
static void mxc_gpio_irq_handler(struct mxc_gpio_port *port, uint32_t irq_stat)
{
    uint32_t        irq_num = 0;
    uint32_t        cpu     = vmm_smp_processor_id();
    vmm_host_irq_t *irq;

    while (irq_stat != 0) {
        int irqoffset = fls(irq_stat) - 1;

        if (port->both_edges & (1 << irqoffset)) {
            mxc_flip_edge(port, irqoffset);
        }

        irq_num = vmm_host_irq_domain_find_mapping(port->domain, irqoffset);
        irq     = vmm_host_irq_get(irq_num);
        vmm_handle_level_irq(irq, cpu, port);
        irq_stat &= ~(1 << irqoffset);
    }
}

/**
 * @brief i.MX1/i.MX3 每端口独立中断的处理函数
 *
 * @details 取中断描述与芯片后进入链式中断上下文，读取 ISR 与 IMR 相与得到
 *      有效状态位，交给 mxc_gpio_irq_handler() 逐个处理，再退出链式上下文。
 *      固定返回已处理。
 *
 * @param[in] irq 端口中断号。
 * @param[in] data 注册时传入的 struct mxc_gpio_port 指针。
 *
 * @return 恒为 VMM_IRQ_HANDLED。
 */
static vmm_irq_return_t mx3_gpio_irq_handler(int irq, void *data)
{
    uint32_t              irq_stat;
    vmm_host_irq_t       *desc = NULL;
    struct mxc_gpio_port *port = data;
    vmm_host_irq_chip_t  *chip = NULL;

    desc                       = vmm_host_irq_get(irq);
    chip                       = vmm_host_irq_get_chip(desc);

    vmm_chained_irq_enter(chip, desc);

    irq_stat = readl(port->base + GPIO_ISR) & readl(port->base + GPIO_IMR);
    mxc_gpio_irq_handler(port, irq_stat);

    vmm_chained_irq_exit(chip, desc);
    return VMM_IRQ_HANDLED;
}

/**
 * @brief i.MX21/i.MX27 全端口共享中断的处理函数
 *
 * @details 进入链式中断上下文后遍历 mxc_gpio_ports 上的所有端口（共享中断无
 *      法从号判断来源），跳过 IMR 为 0 的端口，对 ISR & IMR 非零的端口调用
 *      mxc_gpio_irq_handler()，最后退出链式上下文。
 *
 * @param[in] irq 共享中断号。
 * @param[in] data 注册时传入的 struct mxc_gpio_port 指针，本函数实际不使用。
 *
 * @return 恒为 VMM_IRQ_HANDLED。
 */
static vmm_irq_return_t mx2_gpio_irq_handler(int irq, void *data)
{
    uint32_t              irq_msk, irq_stat;
    vmm_host_irq_t       *desc = NULL;
    struct mxc_gpio_port *port = NULL;
    vmm_host_irq_chip_t  *chip = NULL;

    desc                       = vmm_host_irq_get(irq);
    chip                       = vmm_host_irq_get_chip(desc);
    port                       = vmm_host_irq_get_chip_data(desc);
    vmm_chained_irq_enter(chip, desc);

    /* walk through all interrupt status registers */
    list_for_each_entry(port, &mxc_gpio_ports, node)
    {
        irq_msk = readl(port->base + GPIO_IMR);

        if (!irq_msk) {
            continue;
        }

        irq_stat = readl(port->base + GPIO_ISR) & irq_msk;

        if (irq_stat) {
            mxc_gpio_irq_handler(port, irq_stat);
        }
    }
    vmm_chained_irq_exit(chip, desc);
    return VMM_IRQ_HANDLED;
}

/**
 * @brief GPIO 中断芯片加锁占位函数
 *
 * @details 当前实现是空操作（仅自赋值以消除未使用参数告警），没有任何加锁
 *      语义。
 *
 * @param[in] gc 目标中断芯片，未使用。
 *
 * @note 属代码现状，本批仅登记不改：该锁为空实现，irq_gc_ack_set_bit() 与
 *      irq_gc_mask_*() 的读改写没有任何并发保护。
 */
static void irq_gc_lock(vmm_host_irq_chip_t *gc)
{
    gc = gc;
}

/**
 * @brief GPIO 中断芯片解锁占位函数
 *
 * @details 与 irq_gc_lock() 对应的空实现，不做任何解锁动作。
 *
 * @param[in] gc 目标中断芯片，未使用。
 *
 * @note 属代码现状，本批仅登记不改：解锁同样是空操作，与空实现的加锁配对。
 */
static void irq_gc_unlock(vmm_host_irq_chip_t *gc)
{
    gc = gc;
}

/**
 * @brief GPIO 中断芯片锁初始化占位函数
 *
 * @details 空实现，既不初始化锁对象也不校验参数，仅为保持与中断芯片初始化
 *      流程的接口一致。
 *
 * @param[in] gc 目标中断芯片，未使用。
 */

static void irq_gc_init_lock(vmm_host_irq_chip_t *gc)
{
    gc = gc;
}

/**
 * @brief 通过向 ISR 写 1 应答指定 GPIO 中断
 *
 * @details 由中断号反查端口与端口内偏移，在 irq_gc_lock()（当前为空实现）
 *      保护下向 ISR 写入 1 << 偏移，清除该引脚的挂起状态。
 *
 * @param[in] d 目标中断。
 */
void irq_gc_ack_set_bit(vmm_host_irq_t *d)
{
    vmm_host_irq_chip_t  *gc        = vmm_host_irq_get_chip(d);
    struct mxc_gpio_port *port      = vmm_host_irq_get_chip_data(d);
    int                   irqoffset = vmm_host_irq_domain_to_hw_irq(port->domain, d->num);

    irq_gc_lock(gc);
    writel(1 << irqoffset, port->base + GPIO_ISR);
    irq_gc_unlock(gc);
}

/**
 * @brief 通过清除 IMR 对应位屏蔽一个 GPIO 中断
 *
 * @details 读出 IMR，清除该引脚对应的位后再写回，从而屏蔽该引脚中断；读改写
 *      过程由 irq_gc_lock() 保护（当前该锁为空实现）。
 *
 * @param[in] d 目标中断。
 */
void irq_gc_mask_clr_bit(vmm_host_irq_t *d)
{
    vmm_host_irq_chip_t  *gc        = vmm_host_irq_get_chip(d);
    struct mxc_gpio_port *port      = vmm_host_irq_get_chip_data(d);
    int                   irqoffset = vmm_host_irq_domain_to_hw_irq(port->domain, d->num);
    uint32_t              mask      = 0;

    irq_gc_lock(gc);
    mask = readl(port->base + GPIO_IMR) & ~(1 << irqoffset);
    writel(mask, port->base + GPIO_IMR);
    irq_gc_unlock(gc);
}

/**
 * @brief 通过置位 IMR 对应位解除一个 GPIO 中断的屏蔽
 *
 * @details 读出 IMR，置位该引脚对应的位后写回。本函数被装配为中断芯片的
 *      irq_unmask 回调，命名中的 mask 指操作掩码寄存器而非屏蔽动作。
 *
 * @param[in] d 目标中断。
 *
 * @note 属代码现状，本批仅登记不改：参数类型写成本代码树中不存在的
 *      struct irq_data，与 irq_unmask 回调要求的 vmm_host_irq_t * 不一致。
 */
void irq_gc_mask_set_bit(struct irq_data *d)
{
    vmm_host_irq_chip_t  *gc        = vmm_host_irq_get_chip(d);
    struct mxc_gpio_port *port      = vmm_host_irq_get_chip_data(d);
    int                   irqoffset = vmm_host_irq_domain_to_hw_irq(port->domain, d->num);
    uint32_t              mask      = 0;

    irq_gc_lock(gc);
    mask = readl(port->base + GPIO_IMR) | (1 << irqoffset);
    writel(mask, port->base + GPIO_IMR);
    irq_gc_unlock(gc);
}

/**
 * @brief 为一个 GPIO 端口建立通用中断芯片与中断域映射
 *
 * @details 分配中断芯片并挂上 ack（写 ISR）、mask（清 IMR 位）、unmask（置
 *      IMR 位）、set_type（gpio_set_irq_type）回调；以设备节点为 fwnode 建立
 *      大小为 size 的中断域，然后为域内每个硬件号创建映射，并把芯片与端口
 *      私有数据写入每个中断。
 *
 * @param[in,out] port 目标端口，成功后被写入 domain。
 * @param[in] name 中断芯片名。
 * @param[in] size 中断数量，调用者固定传 32。
 * @param[in] dev 端口设备，提供设备树节点。
 *
 * @return VMM_OK 表示建立成功；内存不足返回 -ENOMEM；中断域创建失败返回
 *      VMM_ERR_NOTAVAIL；映射创建失败返回 -ENODEV。
 *
 * @note 属代码现状，本批仅登记不改：中断域创建失败的分支直接返回，没有释放
 *      刚分配的 gc；映射失败时也只释放 gc，已创建的映射与中断域未回收。
 */

static int __init mxc_gpio_init_gc(struct mxc_gpio_port *port, const char *name, int size, vmm_device_t *dev)
{
    vmm_host_irq_chip_t *gc;
    int                  irq = 0;
    int                  i   = 0;

    if (NULL == (gc = vmm_zalloc(sizeof(vmm_host_irq_chip_t)))) {
        pr_err("mxc: Failed to allocate IRQ chip\n");
        return -ENOMEM;
    }

    irq_gc_init_lock(gc);

    gc->irq_ack      = irq_gc_ack_set_bit;
    gc->irq_mask     = irq_gc_mask_clr_bit;
    gc->irq_unmask   = irq_gc_mask_set_bit;
    gc->irq_set_type = gpio_set_irq_type;
    gc->name         = name;

    port->domain     = vmm_host_irq_domain_add(dev->of_node, -1, size, &irq_domain_ops, port);

    if (!port->domain) {
        return VMM_ERR_NOTAVAIL;
    }

    for (i = 0; i < size; ++i) {
        irq = vmm_host_irq_domain_create_mapping(port->domain, i);

        if (irq < 0) {
            pr_err("mxc: Failed to map extended IRQs\n");
            vmm_free(gc);
            return -ENODEV;
        }

        vmm_host_irq_set_chip(irq, gc);
        vmm_host_irq_set_chip_data(irq, port);
    }

    return VMM_OK;
}

/**
 * @brief 根据设备树匹配项确定 SoC 的 GPIO 寄存器布局
 *
 * @details 从匹配项的 data 取出 platform_device_id，其 driver_data 即
 *      mxc_gpio_hwtype。首次调用时按类型选择 i.MX35、i.MX31 或
 *      i.MX1/i.MX21 的寄存器偏移表；已初始化过则用 BUG_ON 断言各端口类型
 *      一致后直接返回（同一 SoC 上所有 GPIO 端口必须同型）。
 *
 * @param[in] dev 设备树匹配项，data 指向 platform_device_id。
 *
 * @note IMX1_GPIO 的枚举值为 0，因此 i.MX1 上 mxc_gpio_hwtype 始终保持 0，
 *      “已初始化”判断对该型号永远不成立，类型一致性断言也就不会触发。
 */

static void mxc_gpio_get_hw(const struct vmm_device_tree_nodeid *dev)
{
#if 0
    const struct vmm_device_tree_nodeid *nodeid =
        of_match_device(mxc_gpio_device_tree_ids, &pdev->dev);
#endif
    const struct platform_device_id *pdev = dev->data;
    enum mxc_gpio_hwtype             hwtype;

    hwtype = pdev->driver_data;

    if (mxc_gpio_hwtype) {
        /*
         * The driver works with a reasonable presupposition,
         * that is all gpio ports must be the same type when
         * running on one soc.
         */
        BUG_ON(mxc_gpio_hwtype != hwtype);
        return;
    }

    if (hwtype == IMX35_GPIO) {
        mxc_gpio_hwdata = &imx35_gpio_hwdata;
    } else if (hwtype == IMX31_GPIO) {
        mxc_gpio_hwdata = &imx31_gpio_hwdata;
    } else {
        mxc_gpio_hwdata = &imx1_imx21_gpio_hwdata;
    }

    mxc_gpio_hwtype = hwtype;
}

/**
 * @brief 把 GPIO 偏移翻译为对应的虚拟中断号
 *
 * @details 由 gpio_chip 反推出所属端口，再在端口中断域中查找 offset 对应的
 *      映射。
 *
 * @param[in] gc 目标 GPIO 芯片。
 * @param[in] offset 芯片内引脚偏移。
 *
 * @return 已映射的中断号；未映射时返回 0。
 */

static int mxc_gpio_to_irq(struct gpio_chip *gc, unsigned offset)
{
    struct mxc_gpio_port *port = container_of(gc, struct mxc_gpio_port, gc);

    return vmm_host_irq_domain_find_mapping(port->domain, offset);
}

#define PORT_NAME_LEN 12

/**
 * @brief i.MX GPIO 控制器的探测与注册
 *
 * @details 匹配设备树项取得硬件类型，分配端口结构并映射寄存器；解析第 1、0
 *      个中断（高 16 位与低 16 位），主中断缺失即失败；按 "gpio" 别名取端口
 *      号生成 "gpio_mxcN" 名称，关闭全部中断并清状态。i.MX21 注册一个共享
 *      中断处理函数；其他型号按有无高位中断分别注册 0-15/0-31 与 16-31 的
 *      处理函数。随后 bgpio_init() 以 4 字节寄存器宽度建立位操作接口，设置
 *      to_irq 回调与 base=(端口号-1)*32，注册 gpiochip，再建立中断芯片并把
 *      端口加入全局链表。
 *
 * @param[in] dev 平台设备，需带设备树节点。
 *
 * @return VMM_OK 表示注册成功；无匹配项返回 -ENODEV；其余为各步骤的错误码，
 *      失败路径会注销中断、移除 gpiochip、解除寄存器映射并释放端口。
 *
 * @note 属代码现状，本批仅登记不改：错误路径用 vmm_host_irq_unregister() 注销
 *      高位中断时传入的是 dev，而注册时传入的是 port，注销数据不匹配。
 */

static int mxc_gpio_probe(vmm_device_t *dev)
{
    struct device_node                  *np = dev->of_node;
    struct mxc_gpio_port                *port;
    int                                  err      = VMM_OK;
    int                                  port_num = 0;
    char                                *name     = NULL;
    char                                *irq_name = NULL;
    const struct vmm_device_tree_nodeid *devid;

    devid = vmm_platform_match_nodeid(dev);

    if (!devid) {
        return -ENODEV;
    }

    mxc_gpio_get_hw(devid);

    port = devm_kzalloc(dev, sizeof(*port), GFP_KERNEL);

    if (!port) {
        return -ENOMEM;
    }

    err = vmm_device_tree_request_regmap(np, (virtual_addr_t *)&port->base, 0, "MXC GPIO");

    if (VMM_OK != err) {
        dev_err(dev, "fail to map registers from the device tree\n");
        goto out_regmap;
    }

    port->irq_high = vmm_device_tree_irq_parse_map(np, 1);
    port->irq      = vmm_device_tree_irq_parse_map(np, 0);

    if (!port->irq) {
        err = VMM_ERR_NODEV;
        goto out_irq_get;
    }

    name     = vmm_malloc(PORT_NAME_LEN);
    port_num = vmm_device_tree_alias_get_id(dev->of_node, "gpio");
    snprintf(name, PORT_NAME_LEN, "gpio_mxc%d", port_num);

    /* disable the interrupt and clear the status */
    writel(0, port->base + GPIO_IMR);
    writel(~0, port->base + GPIO_ISR);

    if (mxc_gpio_hwtype == IMX21_GPIO) {
        irq_name = vmm_malloc(PORT_NAME_LEN);
        strncpy(irq_name, name, PORT_NAME_LEN);
        /*
         * Setup one handler for all GPIO interrupts. Actually setting
         * the handler is needed only once, but doing it for every port
         * is more robust and easier.
         */
        err = vmm_host_irq_register(port->irq, irq_name, mx2_gpio_irq_handler, port);

        if (VMM_OK != err) {
            goto out_irq_reg;
        }
    } else {
        /* setup one handler for each entry */
        irq_name = vmm_malloc(PORT_NAME_LEN + 5);

        if (port->irq_high > 0) {
            /* only pin 0-15 on first interrupt */
            snprintf(irq_name, PORT_NAME_LEN + 5, "gpio_mxc%d 0-15", port_num);
        } else {
            /* pin 0-31 on uniq interrupt */
            snprintf(irq_name, PORT_NAME_LEN + 5, "gpio_mxc%d 0-31", port_num);
        }

        err = vmm_host_irq_register(port->irq, irq_name, mx3_gpio_irq_handler, port);

        if (VMM_OK != err) {
            goto out_irq_reg;
        }

        if (port->irq_high > 0) {
            /* setup handler for GPIO 16 to 31 */
            irq_name = vmm_malloc(PORT_NAME_LEN + 6);
            snprintf(irq_name, PORT_NAME_LEN + 6, "gpio_mxc%d 16-31", port_num);
            err = vmm_host_irq_register(port->irq_high, irq_name, mx3_gpio_irq_handler, port);

            if (VMM_OK != err) {
                goto out_irq_reg_high;
            }
        }
    }

    err = bgpio_init(&port->gc, dev, 4, port->base + GPIO_PSR, port->base + GPIO_DR, NULL, port->base + GPIO_GDIR, NULL, 0);

    if (err) {
        goto out_bgpio;
    }

    port->gc.to_irq = mxc_gpio_to_irq;
    port->gc.base   = (port_num - 1) * 32;

    err             = gpiochip_add(&port->gc);

    if (err) {
        goto out_bgpio;
    }

    /* gpio-mxc can be a generic irq chip */
    err = mxc_gpio_init_gc(port, name, 32, dev);

    if (err) {
        goto out_gpiochip_remove;
    }

    list_add_tail(&port->node, &mxc_gpio_ports);
    dev_info(dev, "%s registered\n", name);

    return err;

#if 0
out_irqdesc_free:
    irq_free_descs(irq_base, 32);
#endif
out_gpiochip_remove:
    gpiochip_remove(&port->gc);
out_bgpio:

    if (port->irq_high > 0) {
        vmm_host_irq_unregister(port->irq_high, dev);
    }

out_irq_reg_high:
    vmm_host_irq_unregister(port->irq, dev);
out_irq_reg:
out_irq_get:
    vmm_device_tree_regunmap_release(np, (virtual_addr_t)port->base, 0);
out_regmap:
    devm_kfree(dev, port);
    dev_info(dev, "%s failed with errno %d\n", __func__, err);
    return err;
}

static vmm_driver_t mxc_gpio_driver = {
    .name        = "gpio-mxc",
    .match_table = mxc_gpio_device_tree_ids,
    .probe       = mxc_gpio_probe,
};

/**
 * @brief i.MX GPIO 驱动模块初始化
 *
 * @details 向 VMM 设备驱动框架注册 mxc_gpio_driver，匹配表为
 *      mxc_gpio_device_tree_ids，驱动的 probe 完成实际端口注册。
 *
 * @return VMM_OK 表示驱动注册成功；否则为设备驱动框架的错误码。
 */

static int __init gpio_mxc_init(void)
{
    return vmm_device_driver_register_driver(&mxc_gpio_driver);
}
#if 0
postcore_initcall(gpio_mxc_init);
#endif

VMM_DECLARE_MODULE("i.MX GPIO driver", "Jimmy Durand Wesolowski", "GPL", 1, gpio_mxc_init, NULL);

#if 0
MODULE_AUTHOR("Freescale Semiconductor, "
              "Daniel Mack <danielncaiaq.de>, "
              "Juergen Beisert <kernel@pengutronix.de>");
MODULE_DESCRIPTION("Freescale MXC GPIO");
MODULE_LICENSE("GPL");
#endif
