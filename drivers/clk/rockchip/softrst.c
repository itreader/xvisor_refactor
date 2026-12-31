/**
 * @file drivers/clk/rockchip/softrst.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2014 MundoReader S.L.
 * Author: Heiko Stuebner <heiko@sntech.de>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

/**
 * @file softrst.c
 * @brief Rockchip CRU 软复位控制器的注册与单条复位线的置位、撤销。
 *
 * 该文件把 CRU 中按寄存器分组的复位位实现为 reset 框架控制器：
 * 一个寄存器最多承载 16 条（HIWORD_MASK 布局）或 32 条（普通布局）复位线，
 * 复位线编号按「寄存器序号 * 每寄存器线数 + 位偏移」线性映射到硬件位。
 */
#include <linux/io.h>
#include <linux/reset-controller.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include "clk.h"

/**
 * @struct rockchip_softrst
 * @brief 一个 CRU 软复位控制器实例的私有数据。
 *
 * 内嵌 reset 框架的控制器描述符，回调中通过 container_of 从 rcdev 反查本结构。
 * 成员说明：
 * - rcdev：reset 框架控制器对象，注册后由框架持有，回调参数即指向它。
 * - reg_base：CRU 软复位寄存器组的虚拟基地址，第 bank 个寄存器位于 reg_base + bank * 4。
 * - num_regs：复位寄存器个数，用于计算 rcdev 管理的复位线总数。
 * - num_per_reg：单个寄存器承载的复位线条数，HIWORD_MASK 布局为 16，否则为 32。
 * - flags：注册时传入的布局标志，仅使用 ROCKCHIP_SOFTRST_HIWORD_MASK 一位。
 * - lock：非 HIWORD_MASK 布局下保护「读-改-写」序列的自旋锁，同时关中断。
 */
struct rockchip_softrst {
    struct reset_controller_dev rcdev;
    void __iomem               *reg_base;
    int                         num_regs;
    int                         num_per_reg;
    uint8_t                     flags;
    spinlock_t                  lock;
};

/**
 * @brief 置位一条复位线，使对应外设进入复位状态。
 *
 * 先用 id 除以每寄存器线数得到寄存器序号 bank，取余得到寄存器内位偏移 offset。
 * 若带 HIWORD_MASK 标志，则一次写入「低 16 位目标位置 1、高 16 位同位置 1」的组合值，
 * 高 16 位作为写使能掩码，硬件只改动被选中的位，因此无需读改写与加锁。
 * 否则在关中断的自旋锁临界区内读出整字、按位或上目标位后写回。
 * @param[in] rcdev reset 框架控制器，指向内嵌于 rockchip_softrst 的描述符。
 * @param[in] id 复位线编号，取值从 0 到 num_regs * num_per_reg - 1。
 * @return 恒返回 0，表示置位请求已下发。
 */
static int rockchip_softrst_assert(struct reset_controller_dev *rcdev, uint64_t id)
{
    struct rockchip_softrst *softrst = container_of(rcdev, struct rockchip_softrst, rcdev);
    int                      bank    = id / softrst->num_per_reg;
    int                      offset  = id % softrst->num_per_reg;

    if (softrst->flags & ROCKCHIP_SOFTRST_HIWORD_MASK) {
        writel(BIT(offset) | (BIT(offset) << 16), softrst->reg_base + (bank * 4));
    } else {
        uint64_t flags;
        uint32_t reg;

        spin_lock_irq_save(&softrst->lock, flags);

        reg = readl(softrst->reg_base + (bank * 4));
        writel(reg | BIT(offset), softrst->reg_base + (bank * 4));

        spin_unlock_irq_restore(&softrst->lock, flags);
    }

    return 0;
}

/**
 * @brief 清除一条复位线，使对应外设退出复位状态。
 *
 * bank 与 offset 的换算同置位路径。HIWORD_MASK 布局下只写高 16 位的目标位，
 * 低 16 位写 0，硬件据此把目标位清 0 而不影响同寄存器内其它复位线；
 * 普通布局下在关中断的自旋锁内读出整字、按位与非目标位后写回。
 * @param[in] rcdev reset 框架控制器，指向内嵌于 rockchip_softrst 的描述符。
 * @param[in] id 复位线编号，取值从 0 到 num_regs * num_per_reg - 1。
 * @return 恒返回 0，表示撤销请求已下发。
 */
static int rockchip_softrst_deassert(struct reset_controller_dev *rcdev, uint64_t id)
{
    struct rockchip_softrst *softrst = container_of(rcdev, struct rockchip_softrst, rcdev);
    int                      bank    = id / softrst->num_per_reg;
    int                      offset  = id % softrst->num_per_reg;

    if (softrst->flags & ROCKCHIP_SOFTRST_HIWORD_MASK) {
        writel((BIT(offset) << 16), softrst->reg_base + (bank * 4));
    } else {
        uint64_t flags;
        uint32_t reg;

        spin_lock_irq_save(&softrst->lock, flags);

        reg = readl(softrst->reg_base + (bank * 4));
        writel(reg & ~BIT(offset), softrst->reg_base + (bank * 4));

        spin_unlock_irq_restore(&softrst->lock, flags);
    }

    return 0;
}

static struct reset_control_ops rockchip_softrst_ops = {
    .assert   = rockchip_softrst_assert,
    .deassert = rockchip_softrst_deassert,
};

/**
 * @brief 为一片 CRU 软复位寄存器组创建并注册 reset 控制器。
 *
 * 用 kzalloc 分配私有数据，分配失败时静默返回而不报错；随后初始化自旋锁，
 * 记录寄存器基地址、布局标志与寄存器个数，并按布局标志决定每寄存器 16 条还是 32 条复位线，
 * 复位线总数即两者乘积。填入回调表与设备节点后调用 reset_controller_register；
 * 注册失败时打印错误并释放私有数据，成功时内存归 reset 框架随控制器生命周期持有。
 * @param[in] np 设备树中对应 CRU 的节点，注册后挂在控制器描述符上。
 * @param[in] num_regs 该组复位寄存器的个数，每寄存器占 4 字节。
 * @param[in] base 复位寄存器组的虚拟基地址，调用方负责完成地址映射。
 * @param[in] flags 布局标志，带 ROCKCHIP_SOFTRST_HIWORD_MASK 时表示高 16 位为写使能掩码。
 */
void __init rockchip_register_softrst(struct device_node *np, uint32_t num_regs, void __iomem *base, uint8_t flags)
{
    struct rockchip_softrst *softrst;
    int                      ret;

    softrst = kzalloc(sizeof(*softrst), GFP_KERNEL);

    if (!softrst) {
        return;
    }

    spin_lock_init(&softrst->lock);

    softrst->reg_base    = base;
    softrst->flags       = flags;
    softrst->num_regs    = num_regs;
    softrst->num_per_reg = (flags & ROCKCHIP_SOFTRST_HIWORD_MASK) ? 16 : 32;
#if 0
    softrst->rcdev.owner = THIS_MODULE;
#endif
    softrst->rcdev.nr_resets = num_regs * softrst->num_per_reg;
    softrst->rcdev.ops       = &rockchip_softrst_ops;
#if 0
    softrst->rcdev.of_node = np;
#else
    softrst->rcdev.node = np;
#endif
    ret = reset_controller_register(&softrst->rcdev);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ret) {
        pr_err("%s: could not register reset controller, %d\n", __func__, ret);
        kfree(softrst);
    }
};
