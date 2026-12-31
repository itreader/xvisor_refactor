/**
 * @file drivers/clk/rockchip/rk618/clk-regmap-divider.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2017 Rockchip Electronics Co. Ltd.
 *
 * Base on code in drivers/clk/clk-divider.c.
 * See clk-divider.c for further copyright information.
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
 * @file clk-regmap-divider.c
 * @brief RK618 的 regmap 型整数分频器实现。
 *
 * 分频值位于寄存器的连续位段内，重算频率、取整频率与设频都复用时钟
 * 框架的 divider 辅助函数：重算与取整按四舍五入策略处理，设频则由
 * divider_get_val 依据父频率折算分频值；写寄存器时用高字掩码只改动
 * 分频位段。
 */
#include "clk-regmap.h"

/**
 * @brief 生成指定宽度的全 1 掩码。
 *
 * 展开为 1 左移 width 位再减 1，用于截取分频位段。
 * @param width 位段宽度。
 * @return 低 width 位全为 1 的数值。
 */
#define div_mask(width)              ((1 << (width)) - 1)

/**
 * @brief 由硬件时钟句柄反查外层分频器。
 *
 * 以 hw 成员为锚点做 container_of，得到 clock_regmap_divider 指针。
 * @param _hw 内嵌的硬件时钟句柄。
 * @return 外层 clock_regmap_divider 指针。
 */
#define to_clock_regmap_divider(_hw) container_of(_hw, struct clock_regmap_divider, hw)

/**
 * @brief 按硬件当前分频值重算输出频率。
 *
 * 读出整个寄存器，把值右移 shift 位后用位宽掩码截出分频字段，再交给
 * divider_recalc_rate 以四舍五入策略换算；寄存器读操作不检查返回值。
 * @param hw 分频器的硬件时钟句柄。
 * @param parent_rate 父时钟频率，单位赫兹。
 * @return 按当前分频值折算出的输出频率。
 */
static uint64_t clock_regmap_divider_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_regmap_divider *divider = to_clock_regmap_divider(hw);
    uint32_t                     val, div;

    regmap_read(divider->regmap, divider->reg, &val);

    div = val >> divider->shift;
    div &= div_mask(divider->width);

    return divider_recalc_rate(hw, parent_rate, div, NULL, CLK_DIVIDER_ROUND_CLOSEST);
}

/**
 * @brief 为期望频率挑选最接近的合法分频值。
 *
 * 直接转交 divider_round_rate，位宽取自本分频器，分频表为空，
 * 采用四舍五入策略；必要时经 prate 回写选中的父频率。
 * @param hw 分频器的硬件时钟句柄。
 * @param rate 期望的输出频率。
 * @param prate 输入父频率，输出为取整后实际使用的父频率。
 * @return 取整后可达的输出频率。
 */
static long clock_regmap_divider_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct clock_regmap_divider *divider = to_clock_regmap_divider(hw);

    return divider_round_rate(hw, rate, prate, NULL, divider->width, CLK_DIVIDER_ROUND_CLOSEST);
}

/**
 * @brief 把分频值写入硬件寄存器。
 *
 * 先由 divider_get_val 依据父频率算出分频值并打印调试信息，然后拼出
 * 「位宽掩码左移 shift 加 16 位」的写使能高字，以及「分频值左移 shift」
 * 的数据低字，一次 regmap_write 写入，无需读改写。
 * @param hw 分频器的硬件时钟句柄。
 * @param rate 期望的输出频率。
 * @param parent_rate 父时钟频率。
 * @return regmap_write 的返回值，0 表示成功。
 * @note divider_get_val 可能返回负数错误码，这里存入无符号变量既未判断
 * 也未向上传递，失败时会算出一个极大的分频值写进硬件。
 * 属代码现状，本批仅登记不改。
 */
static int clock_regmap_divider_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_regmap_divider *divider = to_clock_regmap_divider(hw);
    uint32_t                     val, div;

    div = divider_get_val(rate, parent_rate, NULL, divider->width, CLK_DIVIDER_ROUND_CLOSEST);

    dev_dbg(divider->dev, "%s: parent_rate=%ld, div=%d, rate=%ld\n", clock_hw_get_name(hw), parent_rate, div, rate);

    val = div_mask(divider->width) << (divider->shift + 16);
    val |= div << divider->shift;

    return regmap_write(divider->regmap, divider->reg, val);
}

/**
 * @brief 分频器操作集，挂接重算频率、取整频率与设频三个回调。
 */
const struct clock_ops clock_regmap_divider_ops = {
    .recalc_rate = clock_regmap_divider_recalc_rate,
    .round_rate  = clock_regmap_divider_round_rate,
    .set_rate    = clock_regmap_divider_set_rate,
};
EXPORT_SYMBOL_GPL(clock_regmap_divider_ops);

/**
 * @brief 注册一个 regmap 型整数分频器。
 *
 * 用 devm_kzalloc 分配私有数据，填写栈上的初始化结构并记录设备、
 * regmap、寄存器偏移、移位与位宽；注册调用内即复制所需字段，返回后
 * 不再解引用该栈结构，内存由设备托管并在解绑时释放。
 * @param dev 所属设备，同时作为托管内存的归属者。
 * @param name 时钟名。
 * @param parent_name 父时钟名，为 NULL 时不设置父时钟。
 * @param regmap CRU 寄存器映射。
 * @param reg 分频控制寄存器偏移。
 * @param shift 分频位段最低位号。
 * @param width 分频位段宽度。
 * @param flags 时钟框架标志。
 * @return 成功返回时钟句柄，内存分配失败返回 -ENOMEM 编码的错误指针。
 */
struct clk *devm_clock_regmap_register_divider(
    struct device *dev, const char *name, const char *parent_name, struct regmap *regmap, uint32_t reg, uint8_t shift, uint8_t width, uint64_t flags)
{
    struct clock_regmap_divider *divider;
    struct clock_init_data       init;

    divider = devm_kzalloc(dev, sizeof(*divider), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!divider) {
        return ERR_PTR(-ENOMEM);
    }

    init.name         = name;
    init.ops          = &clock_regmap_divider_ops;
    init.flags        = flags;
    init.parent_names = (parent_name ? &parent_name : NULL);
    init.num_parents  = (parent_name ? 1 : 0);

    divider->dev      = dev;
    divider->regmap   = regmap;
    divider->reg      = reg;
    divider->shift    = shift;
    divider->width    = width;
    divider->hw.init  = &init;

    return devm_clock_register(dev, &divider->hw);
}

EXPORT_SYMBOL_GPL(devm_clock_regmap_register_divider);
