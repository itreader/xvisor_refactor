/**
 * @file drivers/clk/rockchip/clk-inverter.c
 * @brief 中文简要说明
 */
/*
 * Copyright 2015 Heiko Stuebner <heiko@sntech.de>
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
 * @file clk-inverter.c
 * @brief Rockchip 时钟反相器，用单个寄存器位表示 0 度或 180 度相位。
 *
 * 反相器没有分频与倍频能力，只在父时钟频率上翻转相位，
 * 因此固定带 CLK_SET_RATE_PARENT，改频率一律转交父时钟处理。
 */
#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include "clk.h"

/**
 * @struct rockchip_inv_clock
 * @brief 反相器的私有数据。
 *
 * 成员说明：
 * - hw：内嵌的通用时钟硬件对象。
 * - reg：反相位所在的寄存器虚拟地址。
 * - shift：反相位在该寄存器中的位偏移。
 * - flags：布局标志，带 ROCKCHIP_INVERTER_HIWORD_MASK 时使用高 16 位写使能。
 * - lock：普通布局下保护读改写序列的自旋锁，由调用方提供，可为空表示不加锁。
 */
struct rockchip_inv_clock {
    struct clock_hw hw;
    void __iomem   *reg;
    int             shift;
    int             flags;
    spinlock_t     *lock;
};

/**
 * @brief 由通用时钟硬件对象反查反相器私有数据。
 *
 * 宏展开为 container_of 调用，返回 rockchip_inv_clock 指针。
 */
#define to_inv_clock(_hw) container_of(_hw, struct rockchip_inv_clock, hw)

/**
 * @brief 反相器单比特位段的掩码常量。
 *
 * 取值 1，配合位移使用；注意宏无括号包裹，只能用作位运算操作数。
 */
#define INVERTER_MASK     0x1

/**
 * @brief 读取反相器当前相位。
 *
 * 读出寄存器、右移 shift 位并与单比特掩码相与，位为 1 表示 180 度，为 0 表示 0 度。
 * @param[in] hw 反相器对应的通用时钟硬件对象。
 * @return 当前相位角，取值为 0 或 180。
 */
static int rockchip_inv_get_phase(struct clock_hw *hw)
{
    struct rockchip_inv_clock *inv_clock = to_inv_clock(hw);
    uint32_t                   val;

    val = readl(inv_clock->reg) >> inv_clock->shift;
    val &= INVERTER_MASK;
    return val ? 180 : 0;
}

/**
 * @brief 设置反相器相位。
 *
 * 只接受 180 的整数倍：0 度或 180 度折算成比特值 0 或 1，其余角度打印错误并返回无效参数。
 * 带 HIWORD_MASK 标志时用 HIWORD_UPDATE 把数据位与高 16 位写使能合成一次写入；
 * 否则在关中断的自旋锁临界区内读出整字、清掉目标位、再置入新值后写回。
 * @param[in] hw 反相器对应的通用时钟硬件对象。
 * @param[in] degrees 目标相位角，必须为 180 的整数倍。
 * @return 设置成功返回 0，角度非法返回负的错误码。
 * @note 普通布局分支把未移位的比特值直接或入寄存器，只在 shift 为 0 时正确；
 * 目标位实际位于第 shift 位，此处缺少左移 shift 的对齐；属代码现状，本批仅登记不改。
 */
static int rockchip_inv_set_phase(struct clock_hw *hw, int degrees)
{
    struct rockchip_inv_clock *inv_clock = to_inv_clock(hw);
    uint32_t                   val;

    if (degrees % 180 == 0) {
        val = !!degrees;
    } else {
        pr_err("%s: unsupported phase %d for %s\n", __func__, degrees, clock_hw_get_name(hw));
        return -EINVAL;
    }

    if (inv_clock->flags & ROCKCHIP_INVERTER_HIWORD_MASK) {
        writel(HIWORD_UPDATE(val, INVERTER_MASK, inv_clock->shift), inv_clock->reg);
    } else {
        uint64_t flags;
        uint32_t reg;

        spin_lock_irq_save(inv_clock->lock, flags);

        reg = readl(inv_clock->reg);
        reg &= ~BIT(inv_clock->shift);
        reg |= val;
        writel(reg, inv_clock->reg);

        spin_unlock_irq_restore(inv_clock->lock, flags);
    }

    return 0;
}

static const struct clock_ops rockchip_inv_clock_ops = {
    .get_phase = rockchip_inv_get_phase,
    .set_phase = rockchip_inv_set_phase,
};

/**
 * @brief 注册一个时钟反相器。
 *
 * 为私有数据分配内存，失败返回空指针。在栈上的初始化描述里固定写入 CLK_SET_RATE_PARENT，
 * 使改频率请求上溯到父时钟，然后填入名称、父时钟数组与回调表，
 * 连同寄存器地址、位偏移、布局标志与外部自旋锁一并保存，调用 clock_register 注册。
 * 注册失败时释放私有数据并返回空指针；初始化描述只在注册期间被读取。
 * @param[in] name 时钟名称，注册期间被复制。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] reg 反相位所在寄存器的虚拟地址。
 * @param[in] shift 反相位在寄存器中的位偏移。
 * @param[in] flags 布局标志，带 ROCKCHIP_INVERTER_HIWORD_MASK 时使用高 16 位写使能。
 * @param[in] lock 普通布局下使用的自旋锁，由调用方提供。
 * @return 成功返回时钟句柄，失败返回空指针。
 */
struct clk *rockchip_clock_register_inverter(
    const char *name, const char *const *parent_names, uint8_t num_parents, void __iomem *reg, int shift, int flags, spinlock_t *lock)
{
    struct clock_init_data     init;
    struct rockchip_inv_clock *inv_clock;
    struct clk                *clk;

    inv_clock = kmalloc(sizeof(*inv_clock), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!inv_clock) {
        return NULL;
    }

    init.name          = name;
    init.num_parents   = num_parents;
    init.flags         = CLK_SET_RATE_PARENT;
    init.parent_names  = parent_names;
    init.ops           = &rockchip_inv_clock_ops;

    inv_clock->hw.init = &init;
    inv_clock->reg     = reg;
    inv_clock->shift   = shift;
    inv_clock->flags   = flags;
    inv_clock->lock    = lock;

    clk                = clock_register(NULL, &inv_clock->hw);

    if (IS_ERR(clk)) {
        goto err_free;
    }

    return clk;

err_free:
    kfree(inv_clock);
    return NULL;
}
