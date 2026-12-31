/*
 * Copyright (C) 2011 Sascha Hauer, Pengutronix <s.hauer@pengutronix.de>
 * Copyright (C) 2011 Richard Zhao, Linaro <richard.zhao@linaro.org>
 * Copyright (C) 2011-2012 Mike Turquette, Linaro Ltd <mturquette@linaro.org>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Adjustable divider clock implementation
 */

/**
 * @file clk-divider.c
 * @brief 通用可调整数分频时钟（divider）的注册与速率换算
 *
 * @details 本文件实现"只能分频、不能门控"的时钟：输出频率等于父频率除以
 *          分频值，分频值存放在某个 32 位寄存器的连续位段里。字段编码由
 *          clock_divider_flags 决定：默认线性编码（写入值 = 分频值减一）、
 *          CLK_DIVIDER_ONE_BASED（写入值就是分频值）、
 *          CLK_DIVIDER_POWER_OF_TWO（写入值是 2 的指数）、
 *          CLK_DIVIDER_MAX_AT_ZERO（编码 0 表示最大分频），另外也可以给一张
 *          "分频值/编码"对照表。写寄存器时用可选的共享自旋锁保护；带
 *          CLK_DIVIDER_HIWORD_MASK 标志时改成高 16 位掩码写法，只更新目标
 *          字段。只读时钟注册成 clock_divider_ro_ops，框架不会回调 set_rate。
 *          本文件是 Linux drivers/clk/clk-divider.c 的改编副本。
 */
#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/log2.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>

/*
 * DOC: basic adjustable divider clock that cannot gate
 *
 * Traits of this clock:
 * prepare - clock_prepare only ensures that parents are prepared
 * enable - clock_enable only ensures that parents are enabled
 * rate - rate is adjustable.  clk->rate = ceiling(parent->rate / divisor)
 * parent - fixed parent.  No clock_set_parent support
 */

/**
 * @brief 生成宽度为 width 的分频字段全 1 掩码
 *
 * @details 展开为 1 左移 width 位再减一，中间结果按 int 计算，因此仅适用于
 *          width 小于 32 的场合；width 为 0 时结果为 0。
 *
 * @param[in] width 掩码位宽
 */
#define div_mask(width) ((1 << (width)) - 1)

/**
 * @brief 在分频表里找编码范围内的最大分频值
 *
 * @details 表以 div 为 0 的条目作为结束标志，逐项比较：只有编码 val 落在
 *          div_mask(width) 之内的条目才参与比较，取其中最大的 div。
 *
 * @param[in] table 分频表，末项 div 必须为 0
 * @param[in] width 寄存器字段宽度，用于生成编码上限
 * @return 合格条目中的最大分频值；没有合格条目返回 0
 */
static uint32_t _get_table_maxdiv(const struct clock_div_table *table, uint8_t width)
{
    uint32_t                      maxdiv = 0, mask = div_mask(width);
    const struct clock_div_table *clkt;

    for (clkt = table; clkt->div; clkt++) {
        if (clkt->div > maxdiv && clkt->val <= mask) {
            maxdiv = clkt->div;
        }
    }

    return maxdiv;
}

/**
 * @brief 取分频表中的最小分频值
 *
 * @details 线性扫描到 div 为 0 的结束项为止，记录最小 div。初值是 UINT_MAX，
 *          所以空表（首项即结束项）会原样返回这个哨兵值。
 *
 * @param[in] table 分频表，末项 div 必须为 0
 * @return 表中最小的分频值；空表返回 UINT_MAX
 */
static uint32_t _get_table_mindiv(const struct clock_div_table *table)
{
    uint32_t                      mindiv = UINT_MAX;
    const struct clock_div_table *clkt;

    for (clkt = table; clkt->div; clkt++) {
        if (clkt->div < mindiv) {
            mindiv = clkt->div;
        }
    }

    return mindiv;
}

/**
 * @brief 推算该分频时钟可表达的最大分频值
 *
 * @details 判定顺序固定：先看 CLK_DIVIDER_ONE_BASED，编码值即分频值，上限是
 *          div_mask(width)；再看 CLK_DIVIDER_POWER_OF_TWO，编码是指数，上限
 *          为 1 左移 div_mask(width) 位；有表时查表；都没有则按"编码加一"
 *          理解，上限为 div_mask(width) 加一。
 *
 * @param[in] table 分频表，可为 NULL
 * @param[in] width 寄存器字段宽度
 * @param[in] flags 时钟或分频器标志位
 * @return 最大分频值
 */
static uint32_t _get_maxdiv(const struct clock_div_table *table, uint8_t width, uint64_t flags)
{
    if (flags & CLK_DIVIDER_ONE_BASED) {
        return div_mask(width);
    }

    if (flags & CLK_DIVIDER_POWER_OF_TWO) {
        return 1 << div_mask(width);
    }

    if (table) {
        return _get_table_maxdiv(table, width);
    }

    return div_mask(width) + 1;
}

/**
 * @brief 用寄存器编码值在分频表里反查分频值
 *
 * @param[in] table 分频表，末项 div 必须为 0
 * @param[in] val 寄存器字段的原始编码值
 * @return 命中的分频值；表中没有该编码时返回 0
 */
static uint32_t _get_table_div(const struct clock_div_table *table, uint32_t val)
{
    const struct clock_div_table *clkt;

    for (clkt = table; clkt->div; clkt++) {
        if (clkt->val == val) {
            return clkt->div;
        }
    }

    return 0;
}

/**
 * @brief 把寄存器字段编码换算成分频值
 *
 * @details 与 _get_val 互逆，判定顺序为：CLK_DIVIDER_ONE_BASED 直接返回编码；
 *          CLK_DIVIDER_POWER_OF_TWO 返回 1 左移编码位；CLK_DIVIDER_MAX_AT_ZERO
 *          把编码 0 解释成 div_mask(width) 加一、其余按编码原值；有表时查表；
 *          否则返回编码加一。
 *
 * @param[in] table 分频表，可为 NULL
 * @param[in] val 寄存器字段的原始编码值
 * @param[in] flags 时钟或分频器标志位
 * @param[in] width 寄存器字段宽度
 * @return 分频值；表里查不到编码时返回 0，调用方需按零分频处理
 */
static uint32_t _get_div(const struct clock_div_table *table, uint32_t val, uint64_t flags, uint8_t width)
{
    if (flags & CLK_DIVIDER_ONE_BASED) {
        return val;
    }

    if (flags & CLK_DIVIDER_POWER_OF_TWO) {
        return 1 << val;
    }

    if (flags & CLK_DIVIDER_MAX_AT_ZERO) {
        return val ? val : div_mask(width) + 1;
    }

    if (table) {
        return _get_table_div(table, val);
    }

    return val + 1;
}

/**
 * @brief 用分频值在分频表里反查要写入的编码
 *
 * @param[in] table 分频表，末项 div 必须为 0
 * @param[in] div 目标分频值
 * @return 对应的 val 字段；表中没有该分频值时返回 0
 */
static uint32_t _get_table_val(const struct clock_div_table *table, uint32_t div)
{
    const struct clock_div_table *clkt;

    for (clkt = table; clkt->div; clkt++) {
        if (clkt->div == div) {
            return clkt->val;
        }
    }

    return 0;
}

/**
 * @brief 把分频值换算成要写进寄存器字段的编码
 *
 * @details 判定顺序与 _get_div 对称：CLK_DIVIDER_ONE_BASED 原样写入；
 *          CLK_DIVIDER_POWER_OF_TWO 写入 __ffs(div)，即 div 最低置位的下标，
 *          隐含要求 div 是 2 的幂；CLK_DIVIDER_MAX_AT_ZERO 在 div 等于
 *          div_mask(width) 加一时写 0；有表时反查；否则写 div 减一。
 *
 * @param[in] table 分频表，可为 NULL
 * @param[in] div 目标分频值
 * @param[in] flags 时钟或分频器标志位
 * @param[in] width 寄存器字段宽度
 * @return 寄存器字段编码；表里没有该分频值时返回 0
 */
static uint32_t _get_val(const struct clock_div_table *table, uint32_t div, uint64_t flags, uint8_t width)
{
    if (flags & CLK_DIVIDER_ONE_BASED) {
        return div;
    }

    if (flags & CLK_DIVIDER_POWER_OF_TWO) {
        return __ffs(div);
    }

    if (flags & CLK_DIVIDER_MAX_AT_ZERO) {
        return (div == div_mask(width) + 1) ? 0 : div;
    }

    if (table) {
        return _get_table_val(table, div);
    }

    return div - 1;
}

/**
 * @brief 由寄存器编码值反算输出频率，结果向上取整
 *
 * @details 先用 _get_div 把编码换成分频值。分频值为 0 时：未置
 *          CLK_DIVIDER_ALLOW_ZERO 会打一条 WARN 日志，随后无论是否允许零分频
 *          都按"不分频"直接返回父频率。正常路径返回父频率除以分频值并向上
 *          取整（64 位无符号除法），避免整除丢精度。
 *
 * @param[in] hw 时钟硬件描述，内部经 to_clock_divider 取出分频器上下文
 * @param[in] parent_rate 父时钟频率
 * @param[in] val 寄存器字段的原始编码值
 * @param[in] table 分频表，可为 NULL
 * @param[in] flags 时钟或分频器标志位
 * @return 输出频率；零分频时返回 parent_rate
 */
uint64_t divider_recalc_rate(struct clock_hw *hw, uint64_t parent_rate, uint32_t val, const struct clock_div_table *table, uint64_t flags)
{
    struct clock_divider *divider = to_clock_divider(hw);
    uint32_t              div;

    div = _get_div(table, val, flags, divider->width);

    if (!div) {
        WARN(!(flags & CLK_DIVIDER_ALLOW_ZERO), "%s: Zero divisor and CLK_DIVIDER_ALLOW_ZERO not set\n", clock_hw_get_name(hw));
        return parent_rate;
    }

    return DIV_ROUND_UP_ULL((uint64_t)parent_rate, div);
}

EXPORT_SYMBOL_GPL(divider_recalc_rate);

/**
 * @brief 读寄存器字段并反算当前输出频率
 *
 * @details 从 divider->reg 读 32 位寄存器，右移 divider->shift 位后用
 *          div_mask(divider->width) 截出字段，再交给 divider_recalc_rate 完成
 *          编码到频率的换算。读取不加锁，按单次原子读处理。
 *
 * @param[in] hw 时钟硬件描述
 * @param[in] parent_rate 父时钟频率
 * @return 输出频率
 */
static uint64_t clock_divider_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_divider *divider = to_clock_divider(hw);
    uint32_t              val;

    val = clock_readl(divider->reg) >> divider->shift;
    val &= div_mask(divider->width);

    return divider_recalc_rate(hw, parent_rate, val, divider->table, divider->flags);
}

/**
 * @brief 判断分频值是否出现在分频表中
 *
 * @param[in] table 分频表，末项 div 必须为 0
 * @param[in] div 待检查的分频值
 * @return 表中有该分频值返回 true，否则返回 false
 */
static bool _is_valid_table_div(const struct clock_div_table *table, uint32_t div)
{
    const struct clock_div_table *clkt;

    for (clkt = table; clkt->div; clkt++) {
        if (clkt->div == div) {
            return true;
        }
    }

    return false;
}

/**
 * @brief 判断目标分频值对该时钟是否合法
 *
 * @details 置了 CLK_DIVIDER_POWER_OF_TWO 时要求 div 是 2 的幂；有表时要求表里
 *          存在该分频值；其余编码方式（ONE_BASED、MAX_AT_ZERO、线性编码）
 *          一律视为合法。
 *
 * @param[in] table 分频表，可为 NULL
 * @param[in] div 待检查的分频值
 * @param[in] flags 时钟或分频器标志位
 * @return 合法返回 true，否则返回 false
 */
static bool _is_valid_div(const struct clock_div_table *table, uint32_t div, uint64_t flags)
{
    if (flags & CLK_DIVIDER_POWER_OF_TWO) {
        return is_power_of_2(div);
    }

    if (table) {
        return _is_valid_table_div(table, div);
    }

    return true;
}

/**
 * @brief 在分频表里找不小于给定分频值的最小项
 *
 * @details 精确命中立即返回；否则只在比 div 大的条目里挑离 div 最近的一个。
 *          若表内没有更大的条目，初值 INT_MAX 保持不变被原样返回，调用方
 *          必须自己识别这个哨兵值。
 *
 * @param[in] table 分频表，末项 div 必须为 0
 * @param[in] div 目标分频值
 * @return 不小于 div 的最小表项；没有则返回 INT_MAX
 */
static int _round_up_table(const struct clock_div_table *table, int div)
{
    const struct clock_div_table *clkt;
    int                           up = INT_MAX;

    for (clkt = table; clkt->div; clkt++) {
        if (clkt->div == div) {
            return clkt->div;
        } else if (clkt->div < div) {
            continue;
        }

        if ((clkt->div - div) < (up - div)) {
            up = clkt->div;
        }
    }

    return up;
}

/**
 * @brief 在分频表里找不大于给定分频值的最大项
 *
 * @details 初值取表内最小分频值；精确命中立即返回，否则只在小于等于 div 的
 *          条目里挑离 div 最近的一个。若所有条目都大于 div，返回值就是最小
 *          分频值，即结果可能反而大于入参。
 *
 * @param[in] table 分频表，末项 div 必须为 0
 * @param[in] div 目标分频值
 * @return 不大于 div 的最大表项；都比 div 大时返回表内最小分频值
 */
static int _round_down_table(const struct clock_div_table *table, int div)
{
    const struct clock_div_table *clkt;
    int                           down = _get_table_mindiv(table);

    for (clkt = table; clkt->div; clkt++) {
        if (clkt->div == div) {
            return clkt->div;
        } else if (clkt->div > div) {
            continue;
        }

        if ((div - clkt->div) < (div - down)) {
            down = clkt->div;
        }
    }

    return down;
}

/**
 * @brief 按向上取整策略计算分频值
 *
 * @details 先算父频率除以目标频率的上取整；置了 CLK_DIVIDER_POWER_OF_TWO 时
 *          再向上对齐到 2 的幂；有表时再经 _round_up_table 落到表内不小于该值
 *          的最近项。
 *
 * @param[in] table 分频表，可为 NULL
 * @param[in] parent_rate 父时钟频率
 * @param[in] rate 目标频率
 * @param[in] flags 时钟或分频器标志位
 * @return 分频值
 */
static int _div_round_up(const struct clock_div_table *table, uint64_t parent_rate, uint64_t rate, uint64_t flags)
{
    int div = DIV_ROUND_UP_ULL((uint64_t)parent_rate, rate);

    if (flags & CLK_DIVIDER_POWER_OF_TWO) {
        div = __roundup_pow_of_two(div);
    }

    if (table) {
        div = _round_up_table(table, div);
    }

    return div;
}

/**
 * @brief 按频率最接近策略在上下两个候选分频值之间挑选
 *
 * @details 分别算上取整与下取整两个候选：up 为父频率除以目标频率的上取整，
 *          down 为下取整；置了 CLK_DIVIDER_POWER_OF_TWO 时把 up 向上、down
 *          向下对齐到 2 的幂，有表时分别走 _round_up_table 与
 *          _round_down_table。随后按两个候选各反算一次输出频率（同样上取整），
 *          返回绝对误差较小者，误差相等时取 up。
 *
 * @param[in] table 分频表，可为 NULL
 * @param[in] parent_rate 父时钟频率
 * @param[in] rate 目标频率
 * @param[in] flags 时钟或分频器标志位
 * @return 选中的分频值
 *
 * @note 目标频率高于父频率且既无分频表又不是 2 的幂编码时，下取整结果为 0，
 *       紧接着按 0 反算频率会除零；有表时 _round_down_table 会把结果抬到表内
 *       最小分频值，从而掩盖该路径。属代码现状，本批仅登记不改。
 */
static int _div_round_closest(const struct clock_div_table *table, uint64_t parent_rate, uint64_t rate, uint64_t flags)
{
    int      up, down;
    uint64_t up_rate, down_rate;

    up   = DIV_ROUND_UP_ULL((uint64_t)parent_rate, rate);
    down = udiv64(parent_rate, rate);

    if (flags & CLK_DIVIDER_POWER_OF_TWO) {
        up   = __roundup_pow_of_two(up);
        down = __rounddown_pow_of_two(down);
    } else if (table) {
        up   = _round_up_table(table, up);
        down = _round_down_table(table, down);
    }

    up_rate   = DIV_ROUND_UP_ULL((uint64_t)parent_rate, up);
    down_rate = DIV_ROUND_UP_ULL((uint64_t)parent_rate, down);

    return (rate - up_rate) <= (down_rate - rate) ? up : down;
}

/**
 * @brief 按标志选择取整策略计算分频值
 *
 * @details 置了 CLK_DIVIDER_ROUND_CLOSEST 时走频率最接近策略，否则走向上
 *          取整策略。
 *
 * @param[in] table 分频表，可为 NULL
 * @param[in] parent_rate 父时钟频率
 * @param[in] rate 目标频率
 * @param[in] flags 时钟或分频器标志位
 * @return 分频值
 */
static int _div_round(const struct clock_div_table *table, uint64_t parent_rate, uint64_t rate, uint64_t flags)
{
    if (flags & CLK_DIVIDER_ROUND_CLOSEST) {
        return _div_round_closest(table, parent_rate, rate, flags);
    }

    return _div_round_up(table, parent_rate, rate, flags);
}

/**
 * @brief 判断新的候选分频值是否优于当前最优
 *
 * @details CLK_DIVIDER_ROUND_CLOSEST 模式下比较候选输出频率与目标频率的绝对
 *          误差，严格更小才算更优；其它模式下要求候选频率不超过目标频率且
 *          大于当前最优，即取"不超过目标的最大频率"，因此 best 初值为 0 时
 *          第一个非零候选即可入选。
 *
 * @param[in] rate 目标频率
 * @param[in] now 新候选对应的输出频率
 * @param[in] best 当前最优候选对应的输出频率
 * @param[in] flags 时钟或分频器标志位
 * @return 新候选更优返回 true，否则返回 false
 */
static bool _is_best_div(uint64_t rate, uint64_t now, uint64_t best, uint64_t flags)
{
    if (flags & CLK_DIVIDER_ROUND_CLOSEST) {
        return abs(rate - now) < abs(rate - best);
    }

    return now <= rate && now > best;
}

/**
 * @brief 求当前分频值的下一个合法值
 *
 * @details 先自增；置了 CLK_DIVIDER_POWER_OF_TWO 时向上对齐到 2 的幂；有表时
 *          取表内不小于自增结果的最小项，表内没有更大项时会得到 INT_MAX
 *          哨兵；否则直接返回自增值。
 *
 * @param[in] table 分频表，可为 NULL
 * @param[in] div 当前分频值
 * @param[in] flags 时钟或分频器标志位
 * @return 下一个可用分频值
 */
static int _next_div(const struct clock_div_table *table, int div, uint64_t flags)
{
    div++;

    if (flags & CLK_DIVIDER_POWER_OF_TWO) {
        return __roundup_pow_of_two(div);
    }

    if (table) {
        return _round_up_table(table, div);
    }

    return div;
}

/**
 * @brief 在可选分频与父时钟频率的组合里挑出最优方案
 *
 * @details 目标频率为 0 时按 1 处理；先用 _get_maxdiv 得到本时钟能表达的最大
 *          分频。若时钟没有 CLK_SET_RATE_PARENT（不允许改父频率），只按当前
 *          父频率 *best_parent_rate 求分频值，结果夹到 1 与 maxdiv 之间后直接
 *          返回，*best_parent_rate 保持不变。
 *          允许改父频率时，先把 maxdiv 再限制到 ULONG_MAX 除以 rate，避免下面
 *          计算 rate 乘 i 时溢出 64 位；随后从 _next_div(0) 起步遍历到 maxdiv：
 *          若 rate 乘 i 恰好等于进函数时保存的父频率，说明不必改父频率，立即
 *          回写 *best_parent_rate 并返回该分频值；否则用 clock_hw_round_rate 求
 *          该分频下父时钟能给出的最接近频率，反算输出频率 now，再按
 *          _is_best_div 决定是否刷新 bestdiv、best 与 *best_parent_rate。
 *          循环结束仍无候选入选时退回 maxdiv，并把 *best_parent_rate 置为父
 *          时钟对频率 1 的取整结果。
 *
 * @param[in] hw 时钟硬件描述，用于读取时钟标志
 * @param[in] parent 父时钟硬件描述，用于对候选父频率取整
 * @param[in] rate 目标频率
 * @param[in,out] best_parent_rate 入参为当前父频率，出参为选中方案的父频率
 * @param[in] table 分频表，可为 NULL
 * @param[in] width 寄存器字段宽度
 * @param[in] flags 时钟或分频器标志位
 * @return 选中的分频值；不允许改父频率时保证落在 1 到 maxdiv 之间
 */
static int clock_divider_bestdiv(
    struct clock_hw *hw, struct clock_hw *parent, uint64_t rate, uint64_t *best_parent_rate, const struct clock_div_table *table, uint8_t width,
    uint64_t flags)
{
    int      i, bestdiv        = 0;
    uint64_t parent_rate, best = 0, now, maxdiv;
    uint64_t parent_rate_saved = *best_parent_rate;

    if (!rate) {
        rate = 1;
    }

    maxdiv = _get_maxdiv(table, width, flags);

    if (!(clock_hw_get_flags(hw) & CLK_SET_RATE_PARENT)) {
        parent_rate = *best_parent_rate;
        bestdiv     = _div_round(table, parent_rate, rate, flags);
        bestdiv     = bestdiv == 0 ? 1 : bestdiv;
        bestdiv     = bestdiv > maxdiv ? maxdiv : bestdiv;
        return bestdiv;
    }

    /*
     * The maximum divider we can use without overflowing
     * uint64_t in rate * i below
     */
    maxdiv = min(udiv64(ULONG_MAX, rate), (uint64_t)maxdiv);

    for (i = _next_div(table, 0, flags); i <= maxdiv; i = _next_div(table, i, flags)) {
        if (rate * i == parent_rate_saved) {
            /*
             * It's the most ideal case if the requested rate can be
             * divided from parent clock without needing to change
             * parent rate, so return the divider immediately.
             */
            *best_parent_rate = parent_rate_saved;
            return i;
        }

        parent_rate = clock_hw_round_rate(parent, rate * i);
        now         = DIV_ROUND_UP_ULL((uint64_t)parent_rate, i);

        if (_is_best_div(rate, now, best, flags)) {
            bestdiv           = i;
            best              = now;
            *best_parent_rate = parent_rate;
        }
    }

    if (!bestdiv) {
        bestdiv           = _get_maxdiv(table, width, flags);
        *best_parent_rate = clock_hw_round_rate(parent, 1);
    }

    return bestdiv;
}

/**
 * @brief 按父时钟取整结果反算分频后的输出频率
 *
 * @details 先由 clock_divider_bestdiv 选出分频值并刷新 *prate，再返回
 *          *prate 除以该分频值的上取整结果。计算过程是 64 位无符号除法，
 *          返回类型却是有符号 long。
 *
 * @param[in] hw 时钟硬件描述
 * @param[in] parent 父时钟硬件描述
 * @param[in] rate 目标频率
 * @param[in,out] prate 入参为当前父频率，出参为选中方案的父频率
 * @param[in] table 分频表，可为 NULL
 * @param[in] width 寄存器字段宽度
 * @param[in] flags 时钟或分频器标志位
 * @return 取整后的输出频率
 */
long divider_round_rate_parent(
    struct clock_hw *hw, struct clock_hw *parent, uint64_t rate, uint64_t *prate, const struct clock_div_table *table, uint8_t width, uint64_t flags)
{
    int div;

    div = clock_divider_bestdiv(hw, parent, rate, prate, table, width, flags);

    return DIV_ROUND_UP_ULL((uint64_t)*prate, div);
}

EXPORT_SYMBOL_GPL(divider_round_rate_parent);

/**
 * @brief 为分频时钟计算最接近目标频率的输出频率
 *
 * @details 置了 CLK_DIVIDER_READ_ONLY 时不改动父频率：直接读寄存器、右移
 *          divider->shift 位、截出 divider->width 位，再换算成分频值，返回
 *          父频率除以该分频值的上取整；否则转交 divider_round_rate 走完整的
 *          最优分频搜索。
 *
 * @param[in] hw 时钟硬件描述
 * @param[in] rate 目标频率，只读分支不使用
 * @param[in,out] prate 入参为当前父频率，出参可能被改成选中方案的父频率
 * @return 取整后的输出频率
 *
 * @note 只读分支没有复用 divider_recalc_rate 里的零分频保护，若字段解出的
 *       分频值为 0（例如置了 CLK_DIVIDER_ALLOW_ZERO 而硬件停在 0 编码），
 *       会直接按 0 做 64 位除法。属代码现状，本批仅登记不改。
 */
static long clock_divider_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct clock_divider *divider = to_clock_divider(hw);
    int                   bestdiv;

    /* if read only, just return current value */
    if (divider->flags & CLK_DIVIDER_READ_ONLY) {
        bestdiv = clock_readl(divider->reg) >> divider->shift;
        bestdiv &= div_mask(divider->width);
        bestdiv = _get_div(divider->table, bestdiv, divider->flags, divider->width);
        return DIV_ROUND_UP_ULL((uint64_t)*prate, bestdiv);
    }

    return divider_round_rate(hw, rate, prate, divider->table, divider->width, divider->flags);
}

/**
 * @brief 由目标频率与父频率算出要写进寄存器字段的编码
 *
 * @details 先算父频率除以目标频率的上取整得到分频值，用 _is_valid_div 校验，
 *          不合法直接返回 -EINVAL；合法则经 _get_val 换成编码，并与
 *          div_mask(width) 取较小值，防止编码超出字段宽度。
 *
 * @param[in] rate 目标频率
 * @param[in] parent_rate 父时钟频率
 * @param[in] table 分频表，可为 NULL
 * @param[in] width 寄存器字段宽度
 * @param[in] flags 时钟或分频器标志位
 * @return 非负的寄存器编码；分频值不合法时返回 -EINVAL
 */
int divider_get_val(uint64_t rate, uint64_t parent_rate, const struct clock_div_table *table, uint8_t width, uint64_t flags)
{
    uint32_t div, value;

    div = DIV_ROUND_UP_ULL((uint64_t)parent_rate, rate);

    if (!_is_valid_div(table, div, flags)) {
        return -EINVAL;
    }

    value = _get_val(table, div, flags, width);

    return min_t(uint32_t, value, div_mask(width));
}

EXPORT_SYMBOL_GPL(divider_get_val);

/**
 * @brief 把目标频率换算成编码并写入分频寄存器
 *
 * @details 先经 divider_get_val 求编码，返回负值（-EINVAL）时原样上抛且不碰
 *          硬件。要写寄存器时，若 divider->lock 非空就 spin_lock_irq_save 关
 *          中断进入临界区。置了 CLK_DIVIDER_HIWORD_MASK 时只构造 val：字段掩码
 *          左移 shift 加 16 位作为高 16 位的写使能位，其余位为 0，硬件只更新
 *          掩码覆盖的位；否则读回整个寄存器再清掉字段。最后把编码左移 shift
 *          位或进 val 写回，并按相反顺序解锁。
 *
 * @param[in] hw 时钟硬件描述
 * @param[in] rate 目标频率
 * @param[in] parent_rate 父时钟频率
 * @return 成功返回 0；编码不合法时返回 -EINVAL
 */
static int clock_divider_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_divider *divider = to_clock_divider(hw);
    int                   value;
    uint64_t              flags = 0;
    uint32_t              val;

    value = divider_get_val(rate, parent_rate, divider->table, divider->width, divider->flags);

    if (value < 0) {
        return value;
    }

    if (divider->lock) {
        spin_lock_irq_save(divider->lock, flags);
    }

    if (divider->flags & CLK_DIVIDER_HIWORD_MASK) {
        val = div_mask(divider->width) << (divider->shift + 16);
    } else {
        val = clock_readl(divider->reg);
        val &= ~(div_mask(divider->width) << divider->shift);
    }

    val |= (uint32_t)value << divider->shift;
    clock_writel(val, divider->reg);

    if (divider->lock) {
        spin_unlock_irq_restore(divider->lock, flags);
    }

    return 0;
}

/**
 * @brief 可写分频时钟的操作集
 *
 * @details 提供 recalc_rate、round_rate、set_rate 三个回调，注册时供框架
 *          按需回调；没有 enable/disable 语义，门控由外层时钟负责。
 */
const struct clock_ops clock_divider_ops = {
    .recalc_rate = clock_divider_recalc_rate,
    .round_rate  = clock_divider_round_rate,
    .set_rate    = clock_divider_set_rate,
};
EXPORT_SYMBOL_GPL(clock_divider_ops);

/**
 * @brief 只读分频时钟的操作集
 *
 * @details 只有 recalc_rate 与 round_rate，没有 set_rate，因此框架不会尝试
 *          改写硬件；配合 CLK_DIVIDER_READ_ONLY 在 _register_divider 中选用。
 */
const struct clock_ops clock_divider_ro_ops = {
    .recalc_rate = clock_divider_recalc_rate,
    .round_rate  = clock_divider_round_rate,
};
EXPORT_SYMBOL_GPL(clock_divider_ro_ops);

/**
 * @brief 分配并注册分频时钟的公共实现
 *
 * @details 先做参数自检：置了 CLK_DIVIDER_HIWORD_MASK 时要求 width 加 shift
 *          不超过 16（字段必须整个落在低 16 位），否则打印告警并返回
 *          -EINVAL。随后 kzalloc 一个 clock_divider，按 CLK_DIVIDER_READ_ONLY
 *          选择只读或可写的 ops，填好 init 与寄存器、起始位、宽度、私有标志、
 *          锁和分频表，最后调用 clock_hw_register。注册失败时释放刚分配的结构
 *          并返回错误指针，成功则返回其内嵌的 clock_hw。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志，会与 CLK_IS_BASIC 相或
 * @param[in] reg 分频字段所在寄存器
 * @param[in] shift 字段起始位
 * @param[in] width 字段宽度
 * @param[in] clock_divider_flags 分频器私有标志
 * @param[in] table 分频表，可为 NULL
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟硬件描述指针；失败返回 ERR_PTR 编码的错误指针
 *
 * @note init 是栈上的局部 clock_init_data，其地址被存进 div->hw.init；函数
 *       返回后该指针悬空，只因注册路径在返回前已同步读完 init 才没有立刻
 *       出错。属代码现状，本批仅登记不改。
 */
static struct clock_hw *_register_divider(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t shift, uint8_t width,
    uint8_t clock_divider_flags, const struct clock_div_table *table, spinlock_t *lock)
{
    struct clock_divider  *div;
    struct clock_hw       *hw;
    struct clock_init_data init;
    int                    ret;

    if (clock_divider_flags & CLK_DIVIDER_HIWORD_MASK) {
        if (width + shift > 16) {
            pr_warn("divider value exceeds LOWORD field\n");
            return ERR_PTR(-EINVAL);
        }
    }

    /* allocate the divider */
    div = kzalloc(sizeof(*div), GFP_KERNEL);

    if (!div) {
        return ERR_PTR(-ENOMEM);
    }

    init.name = name;

    if (clock_divider_flags & CLK_DIVIDER_READ_ONLY) {
        init.ops = &clock_divider_ro_ops;
    } else {
        init.ops = &clock_divider_ops;
    }

    init.flags        = flags | CLK_IS_BASIC;
    init.parent_names = (parent_name ? &parent_name : NULL);
    init.num_parents  = (parent_name ? 1 : 0);

    /* struct clock_divider assignments */
    div->reg          = reg;
    div->shift        = shift;
    div->width        = width;
    div->flags        = clock_divider_flags;
    div->lock         = lock;
    div->hw.init      = &init;
    div->table        = table;

    /* register the clock */
    hw                = &div->hw;
    ret               = clock_hw_register(dev, hw);

    if (ret) {
        kfree(div);
        hw = ERR_PTR(ret);
    }

    return hw;
}

/**
 * @brief 注册一个线性编码的分频时钟并返回时钟句柄
 *
 * @details 以空分频表转调 _register_divider；失败时把错误指针转换成
 *          struct clk 的错误指针返回，成功则返回内嵌的 clk 句柄。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志
 * @param[in] reg 分频字段所在寄存器
 * @param[in] shift 字段起始位
 * @param[in] width 字段宽度
 * @param[in] clock_divider_flags 分频器私有标志
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟句柄；失败返回 ERR_PTR 编码的错误指针
 */
struct clk *clock_register_divider(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t shift, uint8_t width,
    uint8_t clock_divider_flags, spinlock_t *lock)
{
    struct clock_hw *hw;

    hw = _register_divider(dev, name, parent_name, flags, reg, shift, width, clock_divider_flags, NULL, lock);

    if (IS_ERR(hw)) {
        return ERR_CAST(hw);
    }

    return hw->clk;
}

EXPORT_SYMBOL_GPL(clock_register_divider);

/**
 * @brief 注册一个线性编码的分频时钟并返回硬件描述
 *
 * @details 以空分频表直接转调 _register_divider，错误指针原样返回。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志
 * @param[in] reg 分频字段所在寄存器
 * @param[in] shift 字段起始位
 * @param[in] width 字段宽度
 * @param[in] clock_divider_flags 分频器私有标志
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟硬件描述指针；失败返回 ERR_PTR 编码的错误指针
 */
struct clock_hw *clock_hw_register_divider(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t shift, uint8_t width,
    uint8_t clock_divider_flags, spinlock_t *lock)
{
    return _register_divider(dev, name, parent_name, flags, reg, shift, width, clock_divider_flags, NULL, lock);
}

EXPORT_SYMBOL_GPL(clock_hw_register_divider);

/**
 * @brief 注册一个按表编码的分频时钟并返回时钟句柄
 *
 * @details 把分频表转给 _register_divider；失败时转换成 struct clk 的错误指针。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志
 * @param[in] reg 分频字段所在寄存器
 * @param[in] shift 字段起始位
 * @param[in] width 字段宽度
 * @param[in] clock_divider_flags 分频器私有标志
 * @param[in] table 分频表，末项 div 必须为 0
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟句柄；失败返回 ERR_PTR 编码的错误指针
 */
struct clk *clock_register_divider_table(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t shift, uint8_t width,
    uint8_t clock_divider_flags, const struct clock_div_table *table, spinlock_t *lock)
{
    struct clock_hw *hw;

    hw = _register_divider(dev, name, parent_name, flags, reg, shift, width, clock_divider_flags, table, lock);

    if (IS_ERR(hw)) {
        return ERR_CAST(hw);
    }

    return hw->clk;
}

EXPORT_SYMBOL_GPL(clock_register_divider_table);

/**
 * @brief 注册一个按表编码的分频时钟并返回硬件描述
 *
 * @details 把分频表直接转给 _register_divider，错误指针原样返回。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志
 * @param[in] reg 分频字段所在寄存器
 * @param[in] shift 字段起始位
 * @param[in] width 字段宽度
 * @param[in] clock_divider_flags 分频器私有标志
 * @param[in] table 分频表，末项 div 必须为 0
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟硬件描述指针；失败返回 ERR_PTR 编码的错误指针
 */
struct clock_hw *clock_hw_register_divider_table(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t shift, uint8_t width,
    uint8_t clock_divider_flags, const struct clock_div_table *table, spinlock_t *lock)
{
    return _register_divider(dev, name, parent_name, flags, reg, shift, width, clock_divider_flags, table, lock);
}

EXPORT_SYMBOL_GPL(clock_hw_register_divider_table);

/**
 * @brief 注销分频时钟并释放其上下文
 *
 * @details 先用 __clock_get_hw 把 clk 句柄换成 clock_hw，换不到就直接返回、
 *          不报错也不释放；再用 to_clock_divider 取回容器，先调
 *          clock_unregister 摘除框架侧对象，最后 kfree 释放 clock_divider。
 *          释放责任在本函数，调用方之后不得再引用该内存。
 *
 * @param[in] clk 要注销的时钟句柄
 */
void clock_unregister_divider(struct clk *clk)
{
    struct clock_divider *div;
    struct clock_hw      *hw;

    hw = __clock_get_hw(clk);

    if (!hw) {
        return;
    }

    div = to_clock_divider(hw);

    clock_unregister(clk);
    kfree(div);
}

EXPORT_SYMBOL_GPL(clock_unregister_divider);

/**
 * @brief 按硬件描述注销分频时钟并释放其上下文
 *
 * @details 直接从 hw 取回 clock_divider 容器，调 clock_hw_unregister 摘除
 *          框架侧对象后 kfree 释放容器。调用方不得再引用 hw。
 *
 * @param[in] hw 要注销的时钟硬件描述
 */
void clock_hw_unregister_divider(struct clock_hw *hw)
{
    struct clock_divider *div;

    div = to_clock_divider(hw);

    clock_hw_unregister(hw);
    kfree(div);
}

EXPORT_SYMBOL_GPL(clock_hw_unregister_divider);
