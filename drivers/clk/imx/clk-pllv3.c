/**
 * @file drivers/clk/imx/clk-pllv3.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 arch/arm/mach-imx/clk-pllv3.c
 *
 * Copyright 2012 Freescale Semiconductor, Inc.
 * Copyright 2012 Linaro Ltd.
 *
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 *
 * @file clk-pllv3.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Freescale i.MX PLLv3 function helpers
 */

#include <imx-common.h>
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/slab.h>
#include "clk.h"

/**
 * @brief 小数分频分子 mfn 相对 PLL 基址的字节偏移
 *
 * 只有音视频 PLL 会用到该寄存器。
 */
#define PLL_NUM_OFFSET   0x10
/**
 * @brief 小数分频分母 mfd 相对 PLL 基址的字节偏移
 *
 * 音视频 PLL 的设频路径会把它固定写成一百万。
 */
#define PLL_DENOM_OFFSET 0x20

/**
 * @brief 寄存器第 12 位的上电控制位
 *
 * 该位语义随芯片而异：powerup_set 为真时置 1 表示上电，为假时相反。
 */
#define BM_PLL_POWER     (0x1 << 12)
/**
 * @brief 寄存器第 13 位的时钟输出使能位
 *
 * 置 1 输出 PLL 时钟，清 0 关闭输出，但不会让 PLL 掉电。
 */
#define BM_PLL_ENABLE    (0x1 << 13)
/**
 * @brief 寄存器第 16 位的旁路位
 *
 * 置 1 时输出直接取自参考时钟；prepare 完成锁定后清除它，unprepare 时重新置位。
 */
#define BM_PLL_BYPASS    (0x1 << 16)
/**
 * @brief 寄存器第 31 位的锁定指示位
 *
 * 由硬件置 1 表示 PLL 已锁定；轮询逻辑只读它，不写它。
 */
#define BM_PLL_LOCK      (0x1 << 31)

/**
 * @struct clock_pllv3
 * @brief i.MX6 系列的 PLL v3 时钟
 *
 * 分频字段在这里实际充当倍频系数，且固定从第 0 位开始，所以只需要掩码。
 * - hw：硬件时钟句柄
 * - base：PLL 寄存器基址
 * - powerup_set：上电位的有效极性，真表示置 1 上电
 * - div_mask：倍频字段在寄存器中的掩码
 */
struct clock_pllv3 {
    struct clock_hw hw;
    void __iomem   *base;
    bool            powerup_set;
    uint32_t        div_mask;
};

/**
 * @brief 由硬件时钟句柄取回 PLL v3 对象
 *
 * 纯粹的 container_of 包装，不做任何合法性检查。
 */
#define to_clock_pllv3(_hw) container_of(_hw, struct clock_pllv3, hw)

/**
 * @brief 等待 PLL 锁定，最长约 10 毫秒
 *
 * 先读一次 POWER 位：若上电位的当前极性与 powerup_set 期望相反，说明 PLL
 * 并未上电，直接返回 0 不等待。否则进入轮询，每次读 LOCK 位，锁定位为 1
 * 立即跳出；超过 jiffies 截止时刻也跳出（每轮间隔 250 微秒的 udelay）。
 * 最后再读一次，锁定位为 1 返回 0，否则返回 -ETIMEDOUT。
 *
 * @param[in] pll PLL v3 对象
 * @return 0 表示已锁定或无需等待；-ETIMEDOUT 表示超时仍未锁定
 */
static int clock_pllv3_wait_lock(struct clock_pllv3 *pll)
{
    uint64_t timeout = jiffies + msecs_to_jiffies(10);
    uint32_t val     = readl_relaxed(pll->base) & BM_PLL_POWER;

    /* No need to wait for lock when pll is not powered up */
    if ((pll->powerup_set && !val) || (!pll->powerup_set && val)) {
        return 0;
    }

    /* Wait for PLL to lock */
    do {
        if (readl_relaxed(pll->base) & BM_PLL_LOCK) {
            break;
        }

        if (time_after(jiffies, timeout)) {
            break;
        }

        /* usleep_range(50, 500); */
        udelay(250);
    } while (1);

    return readl_relaxed(pll->base) & BM_PLL_LOCK ? 0 : -ETIMEDOUT;
}

/**
 * @brief 给 PLL 上电、等锁定并撤掉旁路
 *
 * 读寄存器后按 powerup_set 决定置位还是清零 POWER 位并写回，然后调用
 * clock_pllv3_wait_lock 等锁定；等待失败立即返回该错误码，此时旁路位尚未
 * 改动。锁定成功后重新读寄存器、清 BYPASS 位再写回，让输出切到 PLL。
 *
 * @param[in] hw 硬件时钟句柄
 * @return 0 表示成功；-ETIMEDOUT 表示等待锁定超时
 */
static int clock_pllv3_prepare(struct clock_hw *hw)
{
    struct clock_pllv3 *pll = to_clock_pllv3(hw);
    uint32_t            val;
    int                 ret;

    val = readl_relaxed(pll->base);

    if (pll->powerup_set) {
        val |= BM_PLL_POWER;
    } else {
        val &= ~BM_PLL_POWER;
    }

    writel_relaxed(val, pll->base);

    ret = clock_pllv3_wait_lock(pll);

    if (ret) {
        return ret;
    }

    val = readl_relaxed(pll->base);
    val &= ~BM_PLL_BYPASS;
    writel_relaxed(val, pll->base);

    return 0;
}

/**
 * @brief 置旁路并让 PLL 掉电
 *
 * 读寄存器后先置 BYPASS 位把输出切回参考时钟，再按 powerup_set 反向写
 * POWER 位（powerup_set 为真时清位，为假时置位），只做一次整字写回。
 *
 * @param[in] hw 硬件时钟句柄
 */
static void clock_pllv3_unprepare(struct clock_hw *hw)
{
    struct clock_pllv3 *pll = to_clock_pllv3(hw);
    uint32_t            val;

    val = readl_relaxed(pll->base);
    val |= BM_PLL_BYPASS;

    if (pll->powerup_set) {
        val &= ~BM_PLL_POWER;
    } else {
        val |= BM_PLL_POWER;
    }

    writel_relaxed(val, pll->base);
}

/**
 * @brief 打开 PLL 时钟输出
 *
 * 读寄存器、置 ENABLE 位后整字写回，不等待也不检查结果。
 *
 * @param[in] hw 硬件时钟句柄
 * @return 恒为 0
 */
static int clock_pllv3_enable(struct clock_hw *hw)
{
    struct clock_pllv3 *pll = to_clock_pllv3(hw);
    uint32_t            val;

    val = readl_relaxed(pll->base);
    val |= BM_PLL_ENABLE;
    writel_relaxed(val, pll->base);

    return 0;
}

/**
 * @brief 关闭 PLL 时钟输出
 *
 * 读寄存器、清 ENABLE 位后整字写回；PLL 本体仍保持上电。
 *
 * @param[in] hw 硬件时钟句柄
 */
static void clock_pllv3_disable(struct clock_hw *hw)
{
    struct clock_pllv3 *pll = to_clock_pllv3(hw);
    uint32_t            val;

    val = readl_relaxed(pll->base);
    val &= ~BM_PLL_ENABLE;
    writel_relaxed(val, pll->base);
}

/**
 * @brief 按倍频字段反算通用 PLL v3 的频率
 *
 * 读寄存器并与 div_mask 相与取得倍频字段；字段为 1 时按 22 倍频计算，其余
 * 任何取值（包括 0）都按 20 倍频计算。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] parent_rate 参考时钟频率（Hz）
 * @return 输出频率（Hz）
 */
static uint64_t clock_pllv3_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_pllv3 *pll = to_clock_pllv3(hw);
    uint32_t            div = readl_relaxed(pll->base) & pll->div_mask;

    return (div == 1) ? parent_rate * 22 : parent_rate * 20;
}

/**
 * @brief 在 20 倍频与 22 倍频之间二选一
 *
 * 目标频率不低于父频率的 22 倍时返回 22 倍频结果，否则返回 20 倍频结果；
 * 没有中间档位可选，也不回写 prate。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 期望输出频率（Hz）
 * @param[in] prate 指向父频率（Hz），只读
 * @return 20 倍或 22 倍父频率
 */
static long clock_pllv3_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    uint64_t parent_rate = *prate;

    return (rate >= parent_rate * 22) ? parent_rate * 22 : parent_rate * 20;
}

/**
 * @brief 写入 20 倍或 22 倍频编码
 *
 * 只有恰好等于父频率 22 倍或 20 倍的目标才被接受，分别对应字段值 1 和 0，
 * 其他目标直接返回 -EINVAL。接受后读寄存器、清掉倍频位段、填入编码并写回，
 * 再等一次锁定。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 目标输出频率（Hz）
 * @param[in] parent_rate 父时钟频率（Hz）
 * @return 0 表示成功；-EINVAL 表示目标频率不是两档之一；-ETIMEDOUT 表示
 *         改频后等锁定超时
 */
static int clock_pllv3_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_pllv3 *pll = to_clock_pllv3(hw);
    uint32_t            val, div;

    if (rate == parent_rate * 22) {
        div = 1;
    } else if (rate == parent_rate * 20) {
        div = 0;
    } else {
        return -EINVAL;
    }

    val = readl_relaxed(pll->base);
    val &= ~pll->div_mask;
    val |= div;
    writel_relaxed(val, pll->base);

    return clock_pllv3_wait_lock(pll);
}

/**
 * @brief 通用 PLL v3 的操作集
 *
 * 准备、撤销准备、使能、关闭与三项频率操作都实现，父源固定。
 */
static const struct clock_ops clock_pllv3_ops = {
    .prepare     = clock_pllv3_prepare,
    .unprepare   = clock_pllv3_unprepare,
    .enable      = clock_pllv3_enable,
    .disable     = clock_pllv3_disable,
    .recalc_rate = clock_pllv3_recalc_rate,
    .round_rate  = clock_pllv3_round_rate,
    .set_rate    = clock_pllv3_set_rate,
};

/**
 * @brief 反算系统 PLL 的频率
 *
 * 读倍频字段后把父频率乘字段值再除以 2，本意是得到 27 到 54 倍的输出。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] parent_rate 参考时钟频率（Hz）
 * @return 每轮取模后剩下的余数
 *
 * @note do_div 的返回值是余数，商写回第一个实参；这里把返回值当成商返回，
 *       于是结果是父频率乘字段值对 2 取模的余数；而且第一个实参是乘式临时值，
 *       根本无法被赋值。属代码现状，本批仅登记不改。
 */
static uint64_t clock_pllv3_sys_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_pllv3 *pll = to_clock_pllv3(hw);
    uint32_t            div = readl_relaxed(pll->base) & pll->div_mask;

    return do_div(parent_rate * div, 2);
}

/**
 * @brief 把系统 PLL 的目标频率钳到合法区间再换算
 *
 * 先用父频率的 54 倍与 108 倍各自对 2 取模的结果充当上下限，超出就钳位，
 * 再按目标频率乘 2 除以父频率求出倍频字段，最后返回父频率乘字段值对 2
 * 取模的结果。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 期望输出频率（Hz）
 * @param[in] prate 指向父频率（Hz），只读
 * @return 钳位换算后得到的频率值
 *
 * @note 三处 do_div 都取了余数而不是商，上下限因此退化成 0，钳位形同虚设，
 *       返回值也与倍频值无关。属代码现状，本批仅登记不改。
 */
static long clock_pllv3_sys_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    uint64_t parent_rate = *prate;
    uint64_t min_rate    = do_div(parent_rate * 54, 2);
    uint64_t max_rate    = do_div(parent_rate * 108, 2);
    uint32_t div;

    if (rate > max_rate) {
        rate = max_rate;
    } else if (rate < min_rate) {
        rate = min_rate;
    }

    div = do_div(rate * 2, parent_rate);

    return do_div(parent_rate * div, 2);
}

/**
 * @brief 设置系统 PLL 的倍频字段
 *
 * 用普通除法算出父频率 27 倍到 54 倍的合法区间，越界返回 -EINVAL；否则用
 * do_div 处理目标频率乘 2 除以父频率的结果作为商写入倍频字段，再等锁定。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 目标输出频率（Hz）
 * @param[in] parent_rate 父时钟频率（Hz）
 * @return 0 表示成功；-EINVAL 表示越界；-ETIMEDOUT 表示等锁定超时
 *
 * @note 预期写入的商取自 do_div 的返回值，那其实是余数，写进倍频字段的值
 *       因此不对；另外 do_div 的第一个实参是乘式临时值，无法赋值。
 *       属代码现状，本批仅登记不改。
 */
static int clock_pllv3_sys_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_pllv3 *pll      = to_clock_pllv3(hw);
    uint64_t            min_rate = parent_rate * 54 / 2;
    uint64_t            max_rate = parent_rate * 108 / 2;
    uint32_t            val, div;

    if (rate < min_rate || rate > max_rate) {
        return -EINVAL;
    }

    div = do_div(rate * 2, parent_rate);
    val = readl_relaxed(pll->base);
    val &= ~pll->div_mask;
    val |= div;
    writel_relaxed(val, pll->base);

    return clock_pllv3_wait_lock(pll);
}

/**
 * @brief 系统 PLL 的操作集
 *
 * 准备、使能等动作复用通用实现，只有三项频率操作换成系统 PLL 版本。
 */
static const struct clock_ops clock_pllv3_sys_ops = {
    .prepare     = clock_pllv3_prepare,
    .unprepare   = clock_pllv3_unprepare,
    .enable      = clock_pllv3_enable,
    .disable     = clock_pllv3_disable,
    .recalc_rate = clock_pllv3_sys_recalc_rate,
    .round_rate  = clock_pllv3_sys_round_rate,
    .set_rate    = clock_pllv3_sys_set_rate,
};

/**
 * @brief 反算音视频 PLL 的频率
 *
 * 分别从分子偏移与分母偏移读出 mfn 与 mfd，再从基址读出整数倍频字段，
 * 计算父频率乘字段值，加上父频率对 mfd 取模的余数乘 mfn。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] parent_rate 参考时钟频率（Hz）
 * @return 按上述公式算出的频率
 *
 * @note 对 mfd 为 0 没有保护，会触发除零；而且 do_div 在此处把父频率就地
 *       改成了商，式子与注释里的原意已经不一致。属代码现状，本批仅登记不改。
 */
static uint64_t clock_pllv3_av_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_pllv3 *pll = to_clock_pllv3(hw);
    uint32_t            mfn = readl_relaxed(pll->base + PLL_NUM_OFFSET);
    uint32_t            mfd = readl_relaxed(pll->base + PLL_DENOM_OFFSET);
    uint32_t            div = readl_relaxed(pll->base) & pll->div_mask;

    return parent_rate * div + (do_div(parent_rate, mfd) * mfn);
}

/**
 * @brief 把音视频 PLL 的目标频率钳位后换算小数倍频
 *
 * 先把目标钳在父频率 27 倍到 54 倍之间，然后求整数部分：目标频率对父频率
 * 做 do_div 得到的返回值被当作余数，用它减去余数乘父频率剩下的差值乘一百
 * 万再除以父频率，得到小数分子 mfn，最后返回父频率乘整数部分加上父频率对
 * 一百万取模的余数乘 mfn。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 期望输出频率（Hz）
 * @param[in] prate 指向父频率（Hz），只读
 * @return 换算出的可实现频率
 *
 * @note 整数部分取的是 do_div 的余数而非商，mfn 与返回值的算式都随之失真；
 *       do_div 还会就地改写作为第一个实参的变量。属代码现状，本批仅登记不改。
 */
static long clock_pllv3_av_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    uint64_t parent_rate = *prate;
    uint64_t min_rate    = parent_rate * 27;
    uint64_t max_rate    = parent_rate * 54;
    uint32_t div;
    uint32_t mfn, mfd = 1000000;
    int64_t  temp64;

    if (rate > max_rate) {
        rate = max_rate;
    } else if (rate < min_rate) {
        rate = min_rate;
    }

    div    = do_div(rate, parent_rate);
    temp64 = (uint64_t)(rate - div * parent_rate);
    temp64 *= mfd;
    temp64 = do_div(temp64, parent_rate);
    mfn    = temp64;

    return parent_rate * div + do_div(parent_rate, mfd) * mfn;
}

/**
 * @brief 写入音视频 PLL 的整数与小数倍频
 *
 * 目标频率须落在父频率 27 倍到 54 倍之间，否则返回 -EINVAL。通过校验后先用
 * do_div 拆出整数部分，再沿用取整路径的公式算出一百万分母下的分子 mfn，
 * 然后把整数部分写进基址的倍频字段、mfn 写进分子偏移、一百万写进分母偏移，
 * 最后等锁定。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 目标输出频率（Hz）
 * @param[in] parent_rate 父时钟频率（Hz）
 * @return 0 表示成功；-EINVAL 表示越界；-ETIMEDOUT 表示等锁定超时
 *
 * @note 整数部分误取 do_div 的余数，写进寄存器的倍频值会明显偏小；分母写死
 *       一百万而分子按余数推算，两者不自洽。属代码现状，本批仅登记不改。
 */
static int clock_pllv3_av_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_pllv3 *pll      = to_clock_pllv3(hw);
    uint64_t            min_rate = parent_rate * 27;
    uint64_t            max_rate = parent_rate * 54;
    uint32_t            val, div;
    uint32_t            mfn, mfd = 1000000;
    int64_t             temp64;

    if (rate < min_rate || rate > max_rate) {
        return -EINVAL;
    }

    div    = do_div(rate, parent_rate);
    temp64 = (uint64_t)(rate - div * parent_rate);
    temp64 *= mfd;
    temp64 = do_div(temp64, parent_rate);
    mfn    = temp64;

    val    = readl_relaxed(pll->base);
    val &= ~pll->div_mask;
    val |= div;
    writel_relaxed(val, pll->base);
    writel_relaxed(mfn, pll->base + PLL_NUM_OFFSET);
    writel_relaxed(mfd, pll->base + PLL_DENOM_OFFSET);

    return clock_pllv3_wait_lock(pll);
}

/**
 * @brief 音视频 PLL 的操作集
 *
 * 只在频率三项上替换为小数倍频版本，其余复用通用实现。
 */
static const struct clock_ops clock_pllv3_av_ops = {
    .prepare     = clock_pllv3_prepare,
    .unprepare   = clock_pllv3_unprepare,
    .enable      = clock_pllv3_enable,
    .disable     = clock_pllv3_disable,
    .recalc_rate = clock_pllv3_av_recalc_rate,
    .round_rate  = clock_pllv3_av_round_rate,
    .set_rate    = clock_pllv3_av_set_rate,
};

/**
 * @brief 反算以太网 PLL 的频率
 *
 * 以太网 PLL 固定输出 500 MHz，因此不读寄存器也不看父频率，直接返回该常量。
 *
 * @param[in] hw 硬件时钟句柄，未使用
 * @param[in] parent_rate 参考时钟频率（Hz），未使用
 * @return 恒为 500000000
 */
static uint64_t clock_pllv3_enet_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    return 500000000;
}

/**
 * @brief 以太网 PLL 的操作集
 *
 * 没有取整与设频操作，频率恒为 500 MHz。
 */
static const struct clock_ops clock_pllv3_enet_ops = {
    .prepare     = clock_pllv3_prepare,
    .unprepare   = clock_pllv3_unprepare,
    .enable      = clock_pllv3_enable,
    .disable     = clock_pllv3_disable,
    .recalc_rate = clock_pllv3_enet_recalc_rate,
};

/**
 * @brief 注册一个 PLL v3 时钟
 *
 * 按 type 选操作集：SYS 用系统版，USB 用通用版并把 powerup_set 置真（上电
 * 位改为置 1 有效），AV 用音视频版，ENET 用以太网版，其余含 GENERIC 都落到
 * 通用版。随后记录基址与倍频掩码，父名与父时钟数固定为 1，标志为 0。
 * 内存归属：kzalloc 得到的 pll 结构注册成功后归时钟框架所有，只有
 * clock_register 失败时才在此 kfree。
 *
 * @param[in] type PLL 变体类型
 * @param[in] name 时钟名
 * @param[in] parent_name 唯一父时钟名
 * @param[in] base PLL 寄存器基址
 * @param[in] div_mask 倍频字段掩码
 * @return 成功返回时钟句柄；内存不足返回 ERR_PTR(-ENOMEM)，其余错误由
 *         clock_register 透传
 */
struct clk *imx_clock_pllv3(enum imx_pllv3_type type, const char *name, const char *parent_name, void __iomem *base, uint32_t div_mask)
{
    struct clock_pllv3     *pll;
    const struct clock_ops *ops;
    struct clk             *clk;
    struct clock_init_data  init;

    pll = kzalloc(sizeof(*pll), GFP_KERNEL);

    if (!pll) {
        return ERR_PTR(-ENOMEM);
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (type) {
        case IMX_PLLV3_SYS:
            ops = &clock_pllv3_sys_ops;
            break;

        case IMX_PLLV3_USB:
            ops              = &clock_pllv3_ops;
            pll->powerup_set = true;
            break;

        case IMX_PLLV3_AV:
            ops = &clock_pllv3_av_ops;
            break;

        case IMX_PLLV3_ENET:
            ops = &clock_pllv3_enet_ops;
            break;

        default:
            ops = &clock_pllv3_ops;
    }

    pll->base         = base;
    pll->div_mask     = div_mask;

    init.name         = name;
    init.ops          = ops;
    init.flags        = 0;
    init.parent_names = &parent_name;
    init.num_parents  = 1;

    pll->hw.init      = &init;

    clk               = clock_register(NULL, &pll->hw);

    if (IS_ERR(clk)) {
        kfree(pll);
    }

    return clk;
}
