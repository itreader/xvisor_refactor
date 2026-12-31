/**
 * @file drivers/clk/imx/clk-gate2.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 arch/arm/mach-imx/clk-gate2.c
 *
 * Copyright (C) 2010-2011 Canonical Ltd <jeremy.kerr@canonical.com>
 * Copyright (C) 2011-2012 Mike Turquette, Linaro Ltd <mturquette@linaro.org>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Gated clock implementation
 *
 * @file clk-gate2.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Freescale i.MX 双位门控时钟实现
 */

#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "clk.h"

/**
 * @struct clock_gate2
 * @brief i.MX 双位门控时钟
 *
 * 每个门控在寄存器里占相邻两位，使能时把两位一起置 1。prepare 只保证父
 * 时钟已就绪，enable 与 disable 才真正操作门控位；频率完全继承父时钟，
 * 父源固定不可切换，也没有设频能力。
 * - hw：硬件时钟句柄，init 指向注册时填好的操作集
 * - reg：门控位所在寄存器
 * - bit_idx：门控两位中低位的位号
 * - flags：注册时传入的门控私有标志，当前没有任何操作读取它
 * - lock：保护读改写与共享计数的自旋锁，由调用者传入且本文件不查空
 * - share_count：可选的共享引用计数，多个时钟共用一个门控时避免提前关闭
 */

struct clock_gate2 {
    struct clock_hw hw;
    void __iomem   *reg;
    uint8_t         bit_idx;
    uint8_t         flags;
    spinlock_t     *lock;
    uint32_t       *share_count;
};

/**
 * @brief 由硬件时钟句柄取回门控时钟对象
 *
 * 纯粹的 container_of 包装，不做任何合法性检查。
 */
#define to_clock_gate2(_hw) container_of(_hw, struct clock_gate2, hw)

/**
 * @brief 使能双位门控时钟
 *
 * 在 gate->lock 的中断保存临界区里处理共享计数：若存在 share_count，则先
 * 后增再判断旧值，旧值大于 0 说明同组时钟已把门控打开，直接跳到解锁返回，
 * 不再重复写寄存器。否则读寄存器，把 bit_idx 起的相邻两位置 1（即 3 左移
 * bit_idx 位）后写回。共享计数在跳过分支里同样已经自增。
 *
 * @param[in] hw 硬件时钟句柄
 * @return 恒为 0
 */
static int clock_gate2_enable(struct clock_hw *hw)
{
    struct clock_gate2 *gate = to_clock_gate2(hw);
    uint32_t            reg;
    uint64_t            flags = 0;

    spin_lock_irq_save(gate->lock, flags);

    if (gate->share_count && (*gate->share_count)++ > 0) {
        goto out;
    }

    reg = readl(gate->reg);
    reg |= 3 << gate->bit_idx;
    writel(reg, gate->reg);

out:
    spin_unlock_irq_restore(gate->lock, flags);

    return 0;
}

/**
 * @brief 关闭双位门控时钟
 *
 * 在 gate->lock 的中断保存临界区里先自减共享计数，若自减后仍大于 0 则说明
 * 还有别的时钟在用这个门控，直接解锁返回；否则读寄存器，清掉 bit_idx 起的
 * 相邻两位后写回。没有 share_count 时每次调用都直接写寄存器。
 *
 * @param[in] hw 硬件时钟句柄
 *
 * @note 共享计数为 0 时仍会再减一次，回绕成最大值，此后该时钟的使能判断
 *       都会误以为还有其他使用者而不再真正操作门控位。
 *       属代码现状，本批仅登记不改。
 */
static void clock_gate2_disable(struct clock_hw *hw)
{
    struct clock_gate2 *gate = to_clock_gate2(hw);
    uint32_t            reg;
    uint64_t            flags = 0;

    spin_lock_irq_save(gate->lock, flags);

    if (gate->share_count && --(*gate->share_count) > 0) {
        goto out;
    }

    reg = readl(gate->reg);
    reg &= ~(3 << gate->bit_idx);
    writel(reg, gate->reg);

out:
    spin_unlock_irq_restore(gate->lock, flags);
}

/**
 * @brief 查询门控是否已打开
 *
 * 读寄存器后只取双位门控中的低位（右移 bit_idx 位再与 1），为 1 即认为
 * 门控已使能，不检查高位。
 *
 * @param[in] hw 硬件时钟句柄
 * @return 1 表示已使能，0 表示未使能
 */
static int clock_gate2_is_enabled(struct clock_hw *hw)
{
    uint32_t            reg;
    struct clock_gate2 *gate = to_clock_gate2(hw);

    reg                      = readl(gate->reg);

    if (((reg >> gate->bit_idx) & 1) == 1) {
        return 1;
    }

    return 0;
}

/**
 * @brief 双位门控时钟对外的操作集
 *
 * 只实现使能、关闭与状态查询；没有频率与父源操作，频率完全继承父时钟。
 */
static struct clock_ops clock_gate2_ops = {
    .enable     = clock_gate2_enable,
    .disable    = clock_gate2_disable,
    .is_enabled = clock_gate2_is_enabled,
};

/**
 * @brief 注册一个双位门控时钟
 *
 * 分配并填写门控对象：寄存器、低位位号、门控标志、自旋锁与可选共享计数，
 * 再用给定标志与父时钟信息注册。parent_name 为空时父名数组置空、父时钟数
 * 记 0。内存归属：kzalloc 得到的 gate 在注册成功后由时钟框架长期持有，只有
 * clock_register 失败时才在此 kfree；init 是栈上临时结构，内容会被
 * clock_register 复制。
 *
 * @param[in] dev 发起注册的设备，可为空
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，可为空
 * @param[in] flags 传给时钟框架的标志字
 * @param[in] reg 门控位所在寄存器
 * @param[in] bit_idx 门控两位中低位的位号
 * @param[in] clock_gate2_flags 门控私有标志，仅存入门控对象
 * @param[in] lock 保护读改写的自旋锁，调用者须保证非空
 * @param[in] share_count 可选的共享引用计数指针，可为空
 * @return 成功返回时钟句柄；内存不足返回 ERR_PTR(-ENOMEM)，其余错误由
 *         clock_register 透传
 */
struct clk *clock_register_gate2(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t bit_idx, uint8_t clock_gate2_flags,
    spinlock_t *lock, uint32_t *share_count)
{
    struct clock_gate2    *gate;
    struct clk            *clk;
    struct clock_init_data init;

    gate = kzalloc(sizeof(struct clock_gate2), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!gate) {
        return ERR_PTR(-ENOMEM);
    }

    /* struct clock_gate2 assignments */
    gate->reg         = reg;
    gate->bit_idx     = bit_idx;
    gate->flags       = clock_gate2_flags;
    gate->lock        = lock;
    gate->share_count = share_count;

    init.name         = name;
    init.ops          = &clock_gate2_ops;
    init.flags        = flags;
    init.parent_names = parent_name ? &parent_name : NULL;
    init.num_parents  = parent_name ? 1 : 0;

    gate->hw.init     = &init;

    clk               = clock_register(dev, &gate->hw);

    if (IS_ERR(clk)) {
        kfree(gate);
    }

    return clk;
}
