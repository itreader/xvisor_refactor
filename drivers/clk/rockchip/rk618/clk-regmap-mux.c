/**
 * @file drivers/clk/rockchip/rk618/clk-regmap-mux.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2017 Rockchip Electronics Co. Ltd.
 *
 * Base on code in drivers/clk/clk-mux.c.
 * See clk-mux.c for further copyright information.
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
 * @file clk-regmap-mux.c
 * @brief RK618 的 regmap 型父时钟选择器实现。
 *
 * 选择字段是寄存器中的一个连续位段，读回调按移位加掩码取出下标，
 * 写回调按高字写使能约定把新下标与掩码一次写入。
 */
#include "clk-regmap.h"

/**
 * @brief 由硬件时钟句柄反查外层选择器。
 *
 * 以 hw 成员为锚点做 container_of，得到 clock_regmap_mux 指针。
 * @param _hw 内嵌的硬件时钟句柄。
 * @return 外层 clock_regmap_mux 指针。
 */
#define to_clock_regmap_mux(_hw) container_of(_hw, struct clock_regmap_mux, hw)

/**
 * @brief 读取当前选中的父时钟下标。
 *
 * 读出整个寄存器，把值右移 shift 位后再与 mask 相与截出选择字段；
 * 寄存器读操作的返回值未检查。
 * @param hw 选择器的硬件时钟句柄。
 * @return 截出的父时钟下标，即父时钟数组中的序号。
 */
static uint8_t clock_regmap_mux_get_parent(struct clock_hw *hw)
{
    struct clock_regmap_mux *mux = to_clock_regmap_mux(hw);
    uint8_t                  index;
    uint32_t                 val;

    regmap_read(mux->regmap, mux->reg, &val);

    index = val >> mux->shift;
    index &= mux->mask;

    return index;
}

/**
 * @brief 切换父时钟下标。
 *
 * 低 16 位写「下标左移 shift」，高 16 位写「mask 左移 shift 加 16 位」作为
 * 写使能，一次 regmap_write 完成，不会触碰同寄存器的其它字段。
 * @param hw 选择器的硬件时钟句柄。
 * @param index 新的父时钟下标。
 * @return regmap_write 的返回值，0 表示成功。
 */
static int clock_regmap_mux_set_parent(struct clock_hw *hw, uint8_t index)
{
    struct clock_regmap_mux *mux = to_clock_regmap_mux(hw);

    return regmap_write(mux->regmap, mux->reg, (index << mux->shift) | (mux->mask << (mux->shift + 16)));
}

/**
 * @brief 选择器操作集，读写父时钟之外还复用框架的父时钟选取回调。
 */
const struct clock_ops clock_regmap_mux_ops = {
    .set_parent     = clock_regmap_mux_set_parent,
    .get_parent     = clock_regmap_mux_get_parent,
    .determine_rate = __clock_mux_determine_rate,
};
EXPORT_SYMBOL_GPL(clock_regmap_mux_ops);

/**
 * @brief 注册一个 regmap 型父时钟选择器。
 *
 * 用 devm_kzalloc 分配私有数据，按 width 算出掩码并与寄存器、移位一起记录，
 * 再交给 devm_clock_register 托管；注册调用内即复制初始化字段，返回后
 * 不再解引用栈上的初始化结构。
 * @param dev 所属设备，同时作为托管内存的归属者。
 * @param name 时钟名。
 * @param parent_names 候选父时钟名数组，注册时逐个复制名字。
 * @param num_parents 候选父时钟个数。
 * @param regmap CRU 寄存器映射。
 * @param reg 父时钟选择寄存器偏移。
 * @param shift 选择字段最低位号。
 * @param width 选择字段宽度。
 * @param flags 时钟框架标志。
 * @return 成功返回时钟句柄，内存分配失败返回 -ENOMEM 编码的错误指针。
 */
struct clk *devm_clock_regmap_register_mux(
    struct device *dev, const char *name, const char *const *parent_names, uint8_t num_parents, struct regmap *regmap, uint32_t reg, uint8_t shift,
    uint8_t width, uint64_t flags)
{
    struct clock_regmap_mux *mux;
    struct clock_init_data   init;

    mux = devm_kzalloc(dev, sizeof(*mux), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!mux) {
        return ERR_PTR(-ENOMEM);
    }

    init.name         = name;
    init.ops          = &clock_regmap_mux_ops;
    init.flags        = flags;
    init.parent_names = parent_names;
    init.num_parents  = num_parents;

    mux->dev          = dev;
    mux->regmap       = regmap;
    mux->reg          = reg;
    mux->shift        = shift;
    mux->mask         = BIT(width) - 1;
    mux->hw.init      = &init;

    return devm_clock_register(dev, &mux->hw);
}

EXPORT_SYMBOL_GPL(devm_clock_regmap_register_mux);
