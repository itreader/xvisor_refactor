/**
 * @file drivers/clk/rockchip/clk-half-divider.c
 * @brief 中文简要说明
 */
// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2018 Fuzhou Rockchip Electronics Co., Ltd
 */

/**
 * @file clk-half-divider.c
 * @brief Rockchip 半整数分频器及其复合时钟注册。
 *
 * 这类分频器的寄存器值 i 并不直接等于分频比，而是编码奇数分频比 2 * i + 3，
 * 因此输出频率按「父频率乘 2 除以（2 * i + 3）」计算，最小分频比为 3。
 * 文件同时提供把 mux、半整数分频器与 gate 组装成复合时钟的注册入口。
 */
#include <linux/bitops.h>
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include "clk.h"

/**
 * @brief 由位宽生成全 1 掩码。
 *
 * 展开为左移 width 位后减一，width 为 0 时结果为 0；宏参数未加括号保护，
 * 传入表达式时需自行确保运算优先级。
 */
#define div_mask(width) ((1 << (width)) - 1)

/**
 * @brief 判断候选分频结果是否优于当前最优结果。
 *
 * 带 CLK_DIVIDER_ROUND_CLOSEST 标志时按「与目标频率的绝对差更小」判定，
 * 因此允许略高于目标的频率；否则只接受不超过目标且不低于当前最优的候选，
 * 即向下取整策略。
 * @param[in] rate 目标频率。
 * @param[in] now 候选分频比对应的实际频率。
 * @param[in] best 目前记录的最优频率，尚未有候选时为 0。
 * @param[in] flags 分频器标志，仅关注 CLK_DIVIDER_ROUND_CLOSEST。
 * @return true 表示候选更优，false 表示应保留当前最优。
 */
static bool _is_best_half_div(uint64_t rate, uint64_t now, uint64_t best, uint64_t flags)
{
    if (flags & CLK_DIVIDER_ROUND_CLOSEST) {
        return abs(rate - now) <= abs(rate - best);
    }

    return now <= rate && now >= best;
}

/**
 * @brief 按硬件寄存器值反算半整数分频器的输出频率。
 *
 * 从寄存器中取出 shift 起始、width 宽度的位段，再换算成奇数分频比 2 * 值 + 3，
 * 最后用「父频率乘 2 除以分频比」并向上取整，避免整数除法截断。
 * @param[in] hw 分频器对应的通用时钟硬件对象。
 * @param[in] parent_rate 父时钟频率。
 * @return 当前配置下的输出频率。
 */
static uint64_t clock_half_divider_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_divider *divider = to_clock_divider(hw);
    uint32_t              val;

    val = clock_readl(divider->reg) >> divider->shift;
    val &= div_mask(divider->width);
    val = val * 2 + 3;

    return DIV_ROUND_UP_ULL(((uint64_t)parent_rate * 2), val);
}

/**
 * @brief 为一个目标频率搜索最合适的半整数分频寄存器值。
 *
 * 目标频率为 0 时按 1 处理，避免后续除法出错。若时钟没有 CLK_SET_RATE_PARENT，
 * 父频率固定：先算「父频率乘 2 除以目标频率」的商并向上取整，商小于 3 说明
 * 目标高于该分频器能给的最高频率，直接取寄存器值 0，否则按（商减 3）除以 2 折算，
 * 最后把结果压到寄存器位宽的上限。
 *
 * 带 CLK_SET_RATE_PARENT 时父频率可调，于是把寄存器值从 0 遍历到「上限与
 * 防止乘法溢出的商之间的较小者」，对每个值向父时钟申请「目标频率乘以分频比再除以 2」
 * 的频率，再按实际父频率回算输出频率，用最优判据筛选。遍历完没有任何候选被选中时，
 * 退回最大分频值，并把父时钟向上取整到 1 Hz 后取回其可提供的频率，使上层至少拿到确定的父频率。
 * @param[in,out] hw 分频器对应的通用时钟硬件对象，搜索中会借它查询父时钟。
 * @param[in] rate 目标频率。
 * @param[in,out] best_parent_rate 输出参数：选中候选时写入对应父频率。
 * @param[in] width 分频值位段宽度，决定寄存器值上限。
 * @param[in] flags 分频器标志，用于选择最优判据。
 * @return 选中的寄存器值，即分频比减 3 再除以 2 的结果。
 */
static int clock_half_divider_bestdiv(struct clock_hw *hw, uint64_t rate, uint64_t *best_parent_rate, uint8_t width, uint64_t flags)
{
    uint32_t i, bestdiv        = 0;
    uint64_t parent_rate, best = 0, now, maxdiv;
    bool     is_bestdiv = false;

    if (!rate) {
        rate = 1;
    }

    maxdiv = div_mask(width);

    if (!(clock_hw_get_flags(hw) & CLK_SET_RATE_PARENT)) {
        parent_rate = *best_parent_rate;
        bestdiv     = DIV_ROUND_UP_ULL(((uint64_t)parent_rate * 2), rate);

        if (bestdiv < 3) {
            bestdiv = 0;
        } else {
            bestdiv = (bestdiv - 3) / 2;
        }

        bestdiv = bestdiv > maxdiv ? maxdiv : bestdiv;
        return bestdiv;
    }

    /*
     * The maximum divider we can use without overflowing
     * uint64_t in rate * i below
     */
    maxdiv = min(ULONG_MAX / rate, maxdiv);

    for (i = 0; i <= maxdiv; i++) {
        parent_rate = clock_hw_round_rate(clock_hw_get_parent(hw), ((uint64_t)rate * (i * 2 + 3)) / 2);
        now         = DIV_ROUND_UP_ULL(((uint64_t)parent_rate * 2), (i * 2 + 3));

        if (_is_best_half_div(rate, now, best, flags)) {
            is_bestdiv        = true;
            bestdiv           = i;
            best              = now;
            *best_parent_rate = parent_rate;
        }
    }

    if (!is_bestdiv) {
        bestdiv           = div_mask(width);
        *best_parent_rate = clock_hw_round_rate(clock_hw_get_parent(hw), 1);
    }

    return bestdiv;
}

/**
 * @brief 在不改硬件的前提下给出分频器能达到的输出频率。
 *
 * 先调用搜索函数得到寄存器值并同步更新父频率，再按「父频率乘 2 除以（2 * 值 + 3）」
 * 向上取整算出最终频率。
 * @param[in] hw 分频器对应的通用时钟硬件对象。
 * @param[in] rate 目标频率。
 * @param[in,out] prate 入参为当前父频率，出参为搜索选定的父频率。
 * @return 与该寄存器值对应的输出频率；注意返回类型为有符号长整型，而中间结果是 64 位无符号数。
 */
static long clock_half_divider_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct clock_divider *divider = to_clock_divider(hw);
    int                   div;

    div = clock_half_divider_bestdiv(hw, rate, prate, divider->width, divider->flags);

    return DIV_ROUND_UP_ULL(((uint64_t)*prate * 2), div * 2 + 3);
}

/**
 * @brief 把半整数分频器写入指定的输出频率对应的寄存器值。
 *
 * 先按「父频率乘 2 向上取整除以目标频率」求商，再按（商减 3）除以 2 折算成寄存器值，
 * 并压到位宽掩码以内。寄存器访问分两种布局：带 CLK_DIVIDER_HIWORD_MASK 时只写
 * 目标位段左移 16 位后的写使能掩码，无需读改写；否则读出整字、清掉目标位段后写回。
 * 若分频器带锁，则整个读改写过程在关中断的自旋锁临界区内完成。
 * @param[in] hw 分频器对应的通用时钟硬件对象。
 * @param[in] rate 目标输出频率。
 * @param[in] parent_rate 父时钟频率。
 * @return 恒返回 0。
 * @note 当目标频率高于「父频率乘 2 除以 3」时，商减 3 在无符号运算下回绕成极大值，
 * 经上限钳位后反而写入最大分频比，会得到最低频率而非预期的最高频率；
 * 正常调用路径先经 round_rate 收敛，故很少触发；属代码现状，本批仅登记不改。
 */
static int clock_half_divider_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_divider *divider = to_clock_divider(hw);
    uint32_t              value;
    uint64_t              flags = 0;
    uint32_t              val;

    value = DIV_ROUND_UP_ULL(((uint64_t)parent_rate * 2), rate);
    value = (value - 3) / 2;
    value = min_t(uint32_t, value, div_mask(divider->width));

    if (divider->lock) {
        spin_lock_irq_save(divider->lock, flags);
    }

#if 0
    else
        __acquire(divider->lock);

#endif

    if (divider->flags & CLK_DIVIDER_HIWORD_MASK) {
        val = div_mask(divider->width) << (divider->shift + 16);
    } else {
        val = clock_readl(divider->reg);
        val &= ~(div_mask(divider->width) << divider->shift);
    }

    val |= value << divider->shift;
    clock_writel(val, divider->reg);

    if (divider->lock) {
        spin_unlock_irq_restore(divider->lock, flags);
    }

#if 0
    else
        __release(divider->lock);

#endif

    return 0;
}

const struct clock_ops clock_half_divider_ops = {
    .recalc_rate = clock_half_divider_recalc_rate,
    .round_rate  = clock_half_divider_round_rate,
    .set_rate    = clock_half_divider_set_rate,
};
EXPORT_SYMBOL_GPL(clock_half_divider_ops);

/**
 * @brief 注册由可选 mux、半整数分频器与可选 gate 组成的复合时钟。
 *
 * 按需分配各组件私有数据：父时钟多于一个时分配 mux 并填入偏移、位移与「宽度位全 1」掩码，
 * 带 CLK_MUX_READ_ONLY 时改用只读操作表；gate 偏移非负时分配 gate 并记录位号；
 * 分频位宽大于 0 时分配分频器并绑定半整数分频操作表。三者都以传入的自旋锁做互斥，
 * 最后交给 clock_register_composite 组合注册并返回其时钟句柄。
 *
 * 各组件私有数据在注册成功后归时钟核心随时钟释放，调用方不再持有。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数，大于 1 才创建 mux。
 * @param[in] base CRU 寄存器组虚拟基地址。
 * @param[in] muxdiv_offset mux 与分频器共用的寄存器偏移。
 * @param[in] mux_shift mux 位段起始位。
 * @param[in] mux_width mux 位段宽度。
 * @param[in] mux_flags mux 标志，带 CLK_MUX_READ_ONLY 时使用只读操作表。
 * @param[in] div_shift 分频位段起始位。
 * @param[in] div_width 分频位段宽度，为 0 表示该时钟没有分频器。
 * @param[in] div_flags 分频器标志，决定写入布局与取整策略。
 * @param[in] gate_offset gate 寄存器偏移，负值表示没有 gate。
 * @param[in] gate_shift gate 位号。
 * @param[in] gate_flags gate 标志。
 * @param[in] flags 复合时钟的整体标志。
 * @param[in] lock 组件共用的自旋锁。
 * @return 成功返回时钟句柄，分配失败返回内存不足的错误指针。
 * @note 组合注册返回错误指针时未释放此前分配的 mux、gate、div，存在内存泄漏；
 * 属代码现状，本批仅登记不改。
 */
struct clk *rockchip_clock_register_halfdiv(
    const char *name, const char *const *parent_names, uint8_t num_parents, void __iomem *base, int muxdiv_offset, uint8_t mux_shift,
    uint8_t mux_width, uint8_t mux_flags, uint8_t div_shift, uint8_t div_width, uint8_t div_flags, int gate_offset, uint8_t gate_shift,
    uint8_t gate_flags, uint64_t flags, spinlock_t *lock)
{
    struct clk             *clk;
    struct clock_mux       *mux     = NULL;
    struct clock_gate      *gate    = NULL;
    struct clock_divider   *div     = NULL;
    const struct clock_ops *mux_ops = NULL, *div_ops = NULL, *gate_ops = NULL;

    if (num_parents > 1) {
        mux = kzalloc(sizeof(*mux), GFP_KERNEL);

        if (!mux) {
            return ERR_PTR(-ENOMEM);
        }

        mux->reg   = base + muxdiv_offset;
        mux->shift = mux_shift;
        mux->mask  = BIT(mux_width) - 1;
        mux->flags = mux_flags;
        mux->lock  = lock;
        mux_ops    = (mux_flags & CLK_MUX_READ_ONLY) ? &clock_mux_ro_ops : &clock_mux_ops;
    }

    if (gate_offset >= 0) {
        gate = kzalloc(sizeof(*gate), GFP_KERNEL);

        if (!gate) {
            goto err_gate;
        }

        gate->flags   = gate_flags;
        gate->reg     = base + gate_offset;
        gate->bit_idx = gate_shift;
        gate->lock    = lock;
        gate_ops      = &clock_gate_ops;
    }

    if (div_width > 0) {
        div = kzalloc(sizeof(*div), GFP_KERNEL);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!div) {
            goto err_div;
        }

        div->flags = div_flags;
        div->reg   = base + muxdiv_offset;
        div->shift = div_shift;
        div->width = div_width;
        div->lock  = lock;
        div_ops    = &clock_half_divider_ops;
    }

    clk = clock_register_composite(
        NULL, name, parent_names, num_parents, mux ? &mux->hw : NULL, mux_ops, div ? &div->hw : NULL, div_ops, gate ? &gate->hw : NULL, gate_ops,
        flags);

    return clk;
err_div:
    kfree(gate);
err_gate:
    kfree(mux);
    return ERR_PTR(-ENOMEM);
}
