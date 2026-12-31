/**
 * @file drivers/clk/rockchip/rk618/clk-regmap-gate.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2017 Rockchip Electronics Co. Ltd.
 *
 * Base on code in drivers/clk/clk-gate.c.
 * See clk-gate.c for further copyright information.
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
 * @file clk-regmap-gate.c
 * @brief RK618 的 regmap 型门控时钟实现。
 *
 * 门控位在寄存器中置 1 表示关闭时钟、清 0 表示打开时钟。两个写回调按
 * Rockchip 高字写使能约定只改动目标位，因此无需读改写，也不需要加锁；
 * 查询回调则直接读回整个寄存器。
 */
#include "clk-regmap.h"

/**
 * @brief 由硬件时钟句柄反查外层门控时钟。
 *
 * 以 hw 成员为锚点做 container_of，得到 clock_regmap_gate 指针。
 * @param _hw 内嵌的硬件时钟句柄。
 * @return 外层 clock_regmap_gate 指针。
 */
#define to_clock_regmap_gate(_hw) container_of(_hw, struct clock_regmap_gate, hw)

/**
 * @brief 打开门控时钟。
 *
 * 只写高字掩码位 BIT(shift + 16)，低 16 位数据为 0，于是硬件把门控位清 0，
 * 时钟输出被打开；写失败时把 regmap_write 的错误码向上返回。
 * @param hw 待打开的时钟硬件句柄。
 * @return regmap_write 的返回值，0 表示成功。
 */
static int clock_regmap_gate_prepare(struct clock_hw *hw)
{
    struct clock_regmap_gate *gate = to_clock_regmap_gate(hw);

    return regmap_write(gate->regmap, gate->reg, 0 | BIT(gate->shift + 16));
}

/**
 * @brief 关闭门控时钟。
 *
 * 同时写数据位 BIT(shift) 与写使能位 BIT(shift + 16)，硬件据此把门控位置 1，
 * 停止时钟输出。写操作的返回值未检查。
 * @param hw 待关闭的时钟硬件句柄。
 */
static void clock_regmap_gate_unprepare(struct clock_hw *hw)
{
    struct clock_regmap_gate *gate = to_clock_regmap_gate(hw);

    regmap_write(gate->regmap, gate->reg, BIT(gate->shift) | BIT(gate->shift + 16));
}

/**
 * @brief 查询门控时钟是否处于打开状态。
 *
 * 读出整个寄存器后检查门控位：位为 0 表示已打开，返回 1；位为 1 返回 0。
 * @param hw 待查询的时钟硬件句柄。
 * @return 门控位为 0 时返回 1，否则返回 0。
 * @note regmap_read 的返回值被忽略，读失败时 val 未初始化即参与判断，
 * 结果不可预期。属代码现状，本批仅登记不改。
 */
static int clock_regmap_gate_is_prepared(struct clock_hw *hw)
{
    struct clock_regmap_gate *gate = to_clock_regmap_gate(hw);
    uint32_t                  val;

    regmap_read(gate->regmap, gate->reg, &val);

    return !(val & BIT(gate->shift));
}

/**
 * @brief 门控时钟操作集，把 prepare、unprepare、is_prepared 三个回调挂到框架上。
 */
const struct clock_ops clock_regmap_gate_ops = {
    .prepare     = clock_regmap_gate_prepare,
    .unprepare   = clock_regmap_gate_unprepare,
    .is_prepared = clock_regmap_gate_is_prepared,
};
EXPORT_SYMBOL_GPL(clock_regmap_gate_ops);

/**
 * @brief 注册一个 regmap 型门控时钟。
 *
 * 先用 devm_kzalloc 分配私有数据，再填写栈上的初始化结构并记录设备、
 * regmap、寄存器偏移与门控位；clock_register 在调用内即复制所需字段，
 * 返回后不再解引用该栈结构。分配的内存归设备托管，解绑时自动释放。
 * @param dev 所属设备，同时作为托管内存的归属者。
 * @param name 时钟名。
 * @param parent_name 父时钟名，为 NULL 时不设置父时钟。
 * @param regmap CRU 寄存器映射。
 * @param reg 门控位所在寄存器偏移。
 * @param shift 门控位位号。
 * @param flags 时钟框架标志。
 * @return 成功返回时钟句柄，内存分配失败返回 -ENOMEM 编码的错误指针。
 */
struct clk *devm_clock_regmap_register_gate(
    struct device *dev, const char *name, const char *parent_name, struct regmap *regmap, uint32_t reg, uint8_t shift, uint64_t flags)
{
    struct clock_regmap_gate *gate;
    struct clock_init_data    init;

    gate = devm_kzalloc(dev, sizeof(*gate), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!gate) {
        return ERR_PTR(-ENOMEM);
    }

    init.name         = name;
    init.ops          = &clock_regmap_gate_ops;
    init.flags        = flags;
    init.parent_names = (parent_name ? &parent_name : NULL);
    init.num_parents  = (parent_name ? 1 : 0);

    gate->dev         = dev;
    gate->regmap      = regmap;
    gate->reg         = reg;
    gate->shift       = shift;
    gate->hw.init     = &init;

    return devm_clock_register(dev, &gate->hw);
}

EXPORT_SYMBOL_GPL(devm_clock_regmap_register_gate);
