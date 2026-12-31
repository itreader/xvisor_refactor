/**
 * @file drivers/clk/rockchip/rk618/clk-regmap-composite.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2017 Rockchip Electronics Co. Ltd.
 *
 * Base on code in drivers/clk/clk-composite.c.
 * See clk-composite.c for further copyright information.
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
 * @file clk-regmap-composite.c
 * @brief RK618 的 regmap 型复合时钟实现。
 *
 * 复合时钟把父时钟选择器、分频器与门控三种构件拼成一个对外时钟：
 * 每个回调先把自己的 clk 与 core 指针复制给子构件，再转交给子构件的
 * 同名回调，由子构件完成真正的寄存器读写。
 */
#include "clk-regmap.h"

/**
 * @struct clock_regmap_composite
 * @brief 复合时钟的私有数据。
 *
 * 三类子构件按需创建，可以为空；操作集是内嵌副本，注册前按子构件能力
 * 逐项填充，避免引用未实现的方法。
 * - dev：所属设备，仅用于调试。
 * - hw：内嵌的硬件时钟句柄，注册后代表整个复合时钟。
 * - ops：内嵌的操作集副本，注册时逐项填入可用的回调。
 * - mux_hw：父时钟选择子构件的硬件句柄，没有时为 NULL。
 * - rate_hw：分频子构件的硬件句柄，没有时为 NULL。
 * - gate_hw：门控子构件的硬件句柄，没有时为 NULL。
 * - mux_ops：选择器的操作集，父时钟读写转交给它。
 * - rate_ops：分频器的操作集，频率相关运算转交给它。
 * - gate_ops：门控的操作集，开关时钟转交给它。
 */
struct clock_regmap_composite {
    struct device   *dev;
    struct clock_hw  hw;
    struct clock_ops ops;

    struct clock_hw *mux_hw;
    struct clock_hw *rate_hw;
    struct clock_hw *gate_hw;

    const struct clock_ops *mux_ops;
    const struct clock_ops *rate_ops;
    const struct clock_ops *gate_ops;
};

/**
 * @brief 由硬件时钟句柄反查外层复合时钟。
 *
 * 以 hw 成员为锚点做 container_of，得到 clock_regmap_composite 指针。
 * @param _hw 内嵌的硬件时钟句柄。
 * @return 外层 clock_regmap_composite 指针。
 */
#define to_clock_regmap_composite(_hw) container_of(_hw, struct clock_regmap_composite, hw)

/**
 * @brief 读取复合时钟当前选中的父时钟下标。
 *
 * 先把复合时钟的 clk 与 core 指针复制给 mux 子构件，再调用选择器的
 * get_parent 读寄存器，使子构件沿用复合时钟在框架中的身份。
 * @param hw 复合时钟的硬件句柄。
 * @return 选择器返回的父时钟下标。
 */
static uint8_t clock_regmap_composite_get_parent(struct clock_hw *hw)
{
    struct clock_regmap_composite *composite = to_clock_regmap_composite(hw);
    const struct clock_ops        *mux_ops   = composite->mux_ops;
    struct clock_hw               *mux_hw    = composite->mux_hw;

    __clock_hw_set_clock(mux_hw, hw);

    return mux_ops->get_parent(mux_hw);
}

/**
 * @brief 切换复合时钟的父时钟。
 *
 * 绑定子构件身份后转交选择器的 set_parent，由它按高字写使能约定写寄存器。
 * @param hw 复合时钟的硬件句柄。
 * @param index 新的父时钟下标。
 * @return 选择器 set_parent 的返回值，0 表示成功。
 */
static int clock_regmap_composite_set_parent(struct clock_hw *hw, uint8_t index)
{
    struct clock_regmap_composite *composite = to_clock_regmap_composite(hw);
    const struct clock_ops        *mux_ops   = composite->mux_ops;
    struct clock_hw               *mux_hw    = composite->mux_hw;

    __clock_hw_set_clock(mux_hw, hw);

    return mux_ops->set_parent(mux_hw, index);
}

/**
 * @brief 按分频子构件的当前值重算输出频率。
 *
 * 绑定子构件身份后转交分频器的 recalc_rate，寄存器读取与位段截取都在
 * 分频器内完成。
 * @param hw 复合时钟的硬件句柄。
 * @param parent_rate 父时钟频率，单位赫兹。
 * @return 重算得到的输出频率。
 */
static uint64_t clock_regmap_composite_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_regmap_composite *composite = to_clock_regmap_composite(hw);
    const struct clock_ops        *rate_ops  = composite->rate_ops;
    struct clock_hw               *rate_hw   = composite->rate_hw;

    __clock_hw_set_clock(rate_hw, hw);

    return rate_ops->recalc_rate(rate_hw, parent_rate);
}

/**
 * @brief 为请求频率挑选父时钟与分频值。
 *
 * 按能力分三条路径处理：
 * 其一，分频子构件自带 determine_rate 时直接转交，由它一次定好父时钟与频率；
 * 其二，分频子构件只有 round_rate 且选择器可切换父时钟时，若带
 * CLK_SET_RATE_NO_REPARENT 标志则只在当前父时钟上取整，否则遍历全部父时钟，
 * 逐个取整后与请求频率求差，保留差值最小者，遇到差值为 0 立即返回；
 * 其三，前两条都不成立但选择器自带 determine_rate 时转交给选择器。
 * 三条路径都不满足时返回 -EINVAL。
 * @param hw 复合时钟的硬件句柄。
 * @param req 频率请求，携带目标频率并回填最优父时钟、父频率与可达频率。
 * @return 成功返回 0，无可用的取整或选取方法时返回 -EINVAL。
 * @note 求频差时把 64 位差值直接传给取绝对值函数，参数会先被截断成
 * 32 位整数，频差较大时比较结果失真；另外所有父时钟都取整失败时会以
 * 可达频率 0 返回成功。
 * 属代码现状，本批仅登记不改。
 */
static int clock_regmap_composite_determine_rate(struct clock_hw *hw, struct clock_rate_request *req)
{
    struct clock_regmap_composite *composite = to_clock_regmap_composite(hw);
    const struct clock_ops        *rate_ops  = composite->rate_ops;
    const struct clock_ops        *mux_ops   = composite->mux_ops;
    struct clock_hw               *rate_hw   = composite->rate_hw;
    struct clock_hw               *mux_hw    = composite->mux_hw;
    struct clock_hw               *parent;
    uint64_t                       parent_rate;
    long                           tmp_rate, best_rate = 0;
    uint64_t                       rate_diff;
    uint64_t                       best_rate_diff = ULONG_MAX;
    long                           rate;
    int                            i;

    if (rate_hw && rate_ops && rate_ops->determine_rate) {
        __clock_hw_set_clock(rate_hw, hw);
        return rate_ops->determine_rate(rate_hw, req);
    } else if (rate_hw && rate_ops && rate_ops->round_rate && mux_hw && mux_ops && mux_ops->set_parent) {
        req->best_parent_hw = NULL;

        if (clock_hw_get_flags(hw) & CLK_SET_RATE_NO_REPARENT) {
            parent                = clock_hw_get_parent(mux_hw);
            req->best_parent_hw   = parent;
            req->best_parent_rate = clock_hw_get_rate(parent);

            rate                  = rate_ops->round_rate(rate_hw, req->rate, &req->best_parent_rate);

            if (rate < 0) {
                return rate;
            }

            req->rate = rate;
            return 0;
        }

        for (i = 0; i < clock_hw_get_num_parents(mux_hw); i++) {
            parent = clock_hw_get_parent_by_index(mux_hw, i);

            if (!parent) {
                continue;
            }

            parent_rate = clock_hw_get_rate(parent);

            tmp_rate    = rate_ops->round_rate(rate_hw, req->rate, &parent_rate);

            if (tmp_rate < 0) {
                continue;
            }

            rate_diff = abs(req->rate - tmp_rate);

            if (!rate_diff || !req->best_parent_hw || best_rate_diff > rate_diff) {
                req->best_parent_hw   = parent;
                req->best_parent_rate = parent_rate;
                best_rate_diff        = rate_diff;
                best_rate             = tmp_rate;
            }

            if (!rate_diff) {
                return 0;
            }
        }

        req->rate = best_rate;
        return 0;
    } else if (mux_hw && mux_ops && mux_ops->determine_rate) {
        __clock_hw_set_clock(mux_hw, hw);
        return mux_ops->determine_rate(mux_hw, req);
    } else {
        return -EINVAL;
    }

    return 0;
}

/**
 * @brief 对期望频率做取整。
 *
 * 绑定子构件身份后转交分频器的 round_rate，位宽与取整策略都由分频器决定。
 * @param hw 复合时钟的硬件句柄。
 * @param rate 期望的输出频率。
 * @param prate 输入父频率，输出为取整后实际使用的父频率。
 * @return 取整后可达的输出频率。
 */
static long clock_regmap_composite_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct clock_regmap_composite *composite = to_clock_regmap_composite(hw);
    const struct clock_ops        *rate_ops  = composite->rate_ops;
    struct clock_hw               *rate_hw   = composite->rate_hw;

    __clock_hw_set_clock(rate_hw, hw);

    return rate_ops->round_rate(rate_hw, rate, prate);
}

/**
 * @brief 设置复合时钟的输出频率。
 *
 * 绑定子构件身份后转交分频器的 set_rate，实际写寄存器由分频器完成。
 * @param hw 复合时钟的硬件句柄。
 * @param rate 期望的输出频率。
 * @param parent_rate 父时钟频率。
 * @return 分频器 set_rate 的返回值，0 表示成功。
 */
static int clock_regmap_composite_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_regmap_composite *composite = to_clock_regmap_composite(hw);
    const struct clock_ops        *rate_ops  = composite->rate_ops;
    struct clock_hw               *rate_hw   = composite->rate_hw;

    __clock_hw_set_clock(rate_hw, hw);

    return rate_ops->set_rate(rate_hw, rate, parent_rate);
}

/**
 * @brief 查询复合时钟是否已打开。
 *
 * 绑定子构件身份后转交门控的 is_prepared，由门控读寄存器判断门控位。
 * @param hw 复合时钟的硬件句柄。
 * @return 门控位为 0 表示已打开时返回 1，否则返回 0。
 */
static int clock_regmap_composite_is_prepared(struct clock_hw *hw)
{
    struct clock_regmap_composite *composite = to_clock_regmap_composite(hw);
    const struct clock_ops        *gate_ops  = composite->gate_ops;
    struct clock_hw               *gate_hw   = composite->gate_hw;

    __clock_hw_set_clock(gate_hw, hw);

    return gate_ops->is_prepared(gate_hw);
}

/**
 * @brief 打开复合时钟。
 *
 * 绑定子构件身份后转交门控的 prepare，由其清除门控位。
 * @param hw 复合时钟的硬件句柄。
 * @return 门控 prepare 的返回值，0 表示成功。
 */
static int clock_regmap_composite_prepare(struct clock_hw *hw)
{
    struct clock_regmap_composite *composite = to_clock_regmap_composite(hw);
    const struct clock_ops        *gate_ops  = composite->gate_ops;
    struct clock_hw               *gate_hw   = composite->gate_hw;

    __clock_hw_set_clock(gate_hw, hw);

    return gate_ops->prepare(gate_hw);
}

/**
 * @brief 关闭复合时钟。
 *
 * 绑定子构件身份后转交门控的 unprepare，由其置位门控位。
 * @param hw 复合时钟的硬件句柄。
 */
static void clock_regmap_composite_unprepare(struct clock_hw *hw)
{
    struct clock_regmap_composite *composite = to_clock_regmap_composite(hw);
    const struct clock_ops        *gate_ops  = composite->gate_ops;
    struct clock_hw               *gate_hw   = composite->gate_hw;

    __clock_hw_set_clock(gate_hw, hw);

    gate_ops->unprepare(gate_hw);
}

/**
 * @brief 注册一个 regmap 型复合时钟。
 *
 * 先按入参决定创建哪些子构件：候选父时钟多于一个才建 mux，门控寄存器
 * 偏移非 0 才建 gate，分频位宽大于 0 才建 div；每块内存都由 devm_kzalloc
 * 分配，归设备托管。随后把子构件挂到复合时钟上，并只把子构件真正实现了
 * 的回调填进内嵌操作集；任何一步校验失败都返回错误指针。注册成功后把
 * 返回的 clk 指针回填给各子构件，供子构件在调试与命名时使用。栈上的
 * 初始化结构在注册调用内即被复制，返回后不再解引用。
 * @param dev 所属设备，同时作为各构件托管内存的归属者。
 * @param name 时钟名。
 * @param parent_names 候选父时钟名数组。
 * @param num_parents 候选父时钟个数，大于 1 时才创建选择器。
 * @param regmap CRU 寄存器映射。
 * @param mux_reg 父时钟选择寄存器偏移。
 * @param mux_shift 选择字段最低位号。
 * @param mux_width 选择字段宽度。
 * @param div_reg 分频控制寄存器偏移。
 * @param div_shift 分频位段最低位号。
 * @param div_width 分频位段宽度，为 0 时不创建分频器。
 * @param gate_reg 门控位所在寄存器偏移，为 0 时不创建门控。
 * @param gate_shift 门控位位号。
 * @param flags 时钟框架标志。
 * @return 成功返回时钟句柄，内存不足返回 -ENOMEM 编码的错误指针，
 * 子构件缺少必需回调返回 -EINVAL 编码的错误指针。
 */
struct clk *devm_clock_regmap_register_composite(
    struct device *dev, const char *name, const char *const *parent_names, uint8_t num_parents, struct regmap *regmap, uint32_t mux_reg,
    uint8_t mux_shift, uint8_t mux_width, uint32_t div_reg, uint8_t div_shift, uint8_t div_width, uint32_t gate_reg, uint8_t gate_shift,
    uint64_t flags)
{
    struct clock_regmap_gate      *gate    = NULL;
    struct clock_regmap_mux       *mux     = NULL;
    struct clock_regmap_divider   *div     = NULL;
    const struct clock_ops        *mux_ops = NULL, *div_ops = NULL, *gate_ops = NULL;
    struct clock_hw               *mux_hw = NULL, *div_hw = NULL, *gate_hw = NULL;
    struct clk                    *clk;
    struct clock_init_data         init;
    struct clock_regmap_composite *composite;
    struct clock_ops              *clock_composite_ops;

    if (num_parents > 1) {
        mux = devm_kzalloc(dev, sizeof(*mux), GFP_KERNEL);

        if (!mux) {
            return ERR_PTR(-ENOMEM);
        }

        mux->dev    = dev;
        mux->regmap = regmap;
        mux->reg    = mux_reg;
        mux->shift  = mux_shift;
        mux->mask   = BIT(mux_width) - 1;
        mux_ops     = &clock_regmap_mux_ops;
        mux_hw      = &mux->hw;
    }

    if (gate_reg > 0) {
        gate = devm_kzalloc(dev, sizeof(*gate), GFP_KERNEL);

        if (!gate) {
            return ERR_PTR(-ENOMEM);
        }

        gate->dev    = dev;
        gate->regmap = regmap;
        gate->reg    = gate_reg;
        gate->shift  = gate_shift;
        gate_ops     = &clock_regmap_gate_ops;
        gate_hw      = &gate->hw;
    }

    if (div_width > 0) {
        div = devm_kzalloc(dev, sizeof(*div), GFP_KERNEL);

        if (!div) {
            return ERR_PTR(-ENOMEM);
        }

        div->dev    = dev;
        div->regmap = regmap;
        div->reg    = div_reg;
        div->shift  = div_shift;
        div->width  = div_width;
        div_ops     = &clock_regmap_divider_ops;
        div_hw      = &div->hw;
    }

    composite = devm_kzalloc(dev, sizeof(*composite), GFP_KERNEL);

    if (!composite) {
        return ERR_PTR(-ENOMEM);
    }

    init.name           = name;
    init.flags          = flags;
    init.parent_names   = parent_names;
    init.num_parents    = num_parents;

    clock_composite_ops = &composite->ops;

    if (mux_hw && mux_ops) {
        if (!mux_ops->get_parent) {
            return ERR_PTR(-EINVAL);
        }

        composite->mux_hw               = mux_hw;
        composite->mux_ops              = mux_ops;
        clock_composite_ops->get_parent = clock_regmap_composite_get_parent;

        if (mux_ops->set_parent) {
            clock_composite_ops->set_parent = clock_regmap_composite_set_parent;
        }

        if (mux_ops->determine_rate) {
            clock_composite_ops->determine_rate = clock_regmap_composite_determine_rate;
        }
    }

    if (div_hw && div_ops) {
        if (!div_ops->recalc_rate) {
            return ERR_PTR(-EINVAL);
        }

        clock_composite_ops->recalc_rate = clock_regmap_composite_recalc_rate;

        if (div_ops->determine_rate) {
            clock_composite_ops->determine_rate = clock_regmap_composite_determine_rate;
        } else if (div_ops->round_rate) {
            clock_composite_ops->round_rate = clock_regmap_composite_round_rate;
        }

        /* .set_rate requires either .round_rate or .determine_rate */
        if (div_ops->set_rate) {
            if (div_ops->determine_rate || div_ops->round_rate) {
                clock_composite_ops->set_rate = clock_regmap_composite_set_rate;
            } else {
                WARN(1, "missing round_rate op\n");
            }
        }

        composite->rate_hw  = div_hw;
        composite->rate_ops = div_ops;
    }

    if (gate_hw && gate_ops) {
        if (!gate_ops->is_prepared || !gate_ops->prepare || !gate_ops->unprepare) {
            return ERR_PTR(-EINVAL);
        }

        composite->gate_hw               = gate_hw;
        composite->gate_ops              = gate_ops;
        clock_composite_ops->is_prepared = clock_regmap_composite_is_prepared;
        clock_composite_ops->prepare     = clock_regmap_composite_prepare;
        clock_composite_ops->unprepare   = clock_regmap_composite_unprepare;
    }

    init.ops           = clock_composite_ops;
    composite->dev     = dev;
    composite->hw.init = &init;

    clk                = devm_clock_register(dev, &composite->hw);

    if (IS_ERR(clk)) {
        return clk;
    }

    if (composite->mux_hw) {
        composite->mux_hw->clk = clk;
    }

    if (composite->rate_hw) {
        composite->rate_hw->clk = clk;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (composite->gate_hw) {
        composite->gate_hw->clk = clk;
    }

    return clk;
}

EXPORT_SYMBOL_GPL(devm_clock_regmap_register_composite);
