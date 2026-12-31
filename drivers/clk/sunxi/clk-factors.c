/**
 * @file drivers/clk/sunxi/clk-factors.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2013 Emilio López <emilio@elopez.com.ar>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Adjustable factor-based clock implementation
 */

/**
 * @file clk-factors.c
 * @brief 全志（sunxi）可调因子时钟实现
 *
 * 按 n、k、m、p 四个因子描述一类可调频时钟：输出频率等于父频率乘 n 再乘
 * (k + 1)，右移 p 位后除以 (m + 1)。各因子的位段布局由外部配置与取因子
 * 回调给出，本文件只负责读寄存器反算频率、为目标频率取整以及写回寄存器。
 */

#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>

#include <linux/delay.h>

#include "clk-factors.h"

/**
 * @brief 由硬件时钟句柄取回因子时钟对象
 *
 * 纯粹的 container_of 包装，不做任何合法性检查。
 */
#define to_clock_factors(_hw)          container_of(_hw, struct clock_factors, hw)

/**
 * @brief 生成从 pos 位起、宽度 len 的全 1 掩码
 *
 * 先用 1 左移 len 位再减一得到低位连续的 len 个 1，再整体左移 pos 位；
 * len 为 0 时结果为 0，len 达到 32 时左移行为未定义。
 */
#define SETMASK(len, pos)              (((1U << (len)) - 1) << (pos))
/**
 * @brief 生成 SETMASK 的按位取反，用于清位段
 *
 * 展开后是不带括号的取反表达式，因此只能出现在括号里使用。
 */
#define CLRMASK(len, pos)              (~(SETMASK(len, pos)))
/**
 * @brief 从寄存器值里取出某个因子字段
 *
 * 先与掩码相与把字段外的位清掉，再右移 bit 位对齐到最低位。
 */
#define FACTOR_GET(bit, len, reg)      (((reg) & SETMASK(len, bit)) >> (bit))

/**
 * @brief 把某个因子字段写进寄存器值
 *
 * 先按取反掩码清掉原字段，再把 val 左移 bit 位或进去，返回拼好的新值。
 *
 * @note 源码里原本的注释称宽度为 0 时该宏什么都不做，实际展开后掩码为 0、
 *       取反为全 1，等价于直接按位或上左移后的 val，并不清位也不丢弃。
 *       属代码现状，本批仅登记不改。
 */
#define FACTOR_SET(bit, len, reg, val) (((reg) & CLRMASK(len, bit)) | (val << (bit)))

/**
 * @brief 读寄存器反算因子时钟的输出频率
 *
 * 以 n 默认 1、k、m、p 默认 0 为初值，只对宽度不等于 SUNXI_FACTORS_NOT_APPLICABLE
 * 的因子调用 FACTOR_GET，从各自移位处取字段。随后按父频率乘 n 乘 (k + 1)、
 * 右移 p 位、再除以 (m + 1) 计算输出频率；源码里保留了一组编译期二选一的
 * 写法，零恒假预处理分支用 udiv64 代替普通除法。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] parent_rate 父时钟频率（Hz）
 * @return 反算得到的输出频率（Hz）
 */
static uint64_t clock_factors_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    uint8_t                      n = 1, k = 0, p = 0, m = 0;
    uint32_t                     reg;
    uint64_t                     rate;
    struct clock_factors        *factors = to_clock_factors(hw);
    struct clock_factors_config *config  = factors->config;

    /* Fetch the register value */
    reg                                  = readl(factors->reg);

    /* Get each individual factor if applicable */
    if (config->nwidth != SUNXI_FACTORS_NOT_APPLICABLE) {
        n = FACTOR_GET(config->nshift, config->nwidth, reg);
    }

    if (config->kwidth != SUNXI_FACTORS_NOT_APPLICABLE) {
        k = FACTOR_GET(config->kshift, config->kwidth, reg);
    }

    if (config->mwidth != SUNXI_FACTORS_NOT_APPLICABLE) {
        m = FACTOR_GET(config->mshift, config->mwidth, reg);
    }

    if (config->pwidth != SUNXI_FACTORS_NOT_APPLICABLE) {
        p = FACTOR_GET(config->pshift, config->pwidth, reg);
    }

    /* Calculate the rate */
#if 0
    rate = (parent_rate * n * (k + 1) >> p) / (m + 1);
#else
    rate = udiv64((parent_rate * n * (k + 1) >> p), (m + 1));
#endif

    return rate;
}

/**
 * @brief 为目标频率求出可实现的频率
 *
 * 把目标频率与父频率都收窄成 32 位后交给 get_factors，只取回调按该频率反推
 * 出的近似值，不要求写回任何因子，也不改动父频率指针的内容。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 期望输出频率（Hz）
 * @param[in] parent_rate 指向父频率（Hz），只读
 * @return 回调换算出的可实现频率
 */
static long clock_factors_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *parent_rate)
{
    struct clock_factors *factors = to_clock_factors(hw);
    factors->get_factors((uint32_t *)&rate, (uint32_t)*parent_rate, NULL, NULL, NULL, NULL);

    return rate;
}

/**
 * @brief 计算四个因子并写回寄存器
 *
 * 先让 get_factors 按目标频率与父频率填出 n、k、m、p，再在 factors->lock
 * 非空时进中断保存临界区（为空则完全不加锁）。随后读寄存器，用 FACTOR_SET
 * 依次替换四个字段并整字写回，然后按目标频率折算出一段忙等延时给 PLL 稳定
 * 之用（每 1 MHz 约 250 微秒），最后解锁。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 目标输出频率（Hz）
 * @param[in] parent_rate 父时钟频率（Hz）
 * @return 恒为 0，写寄存器与延时结果都不反馈
 *
 * @note 稳定性延时安排在自旋锁临界区之内，最长可达数百微秒并全程关中断。
 *       属代码现状，本批仅登记不改。
 */
static int clock_factors_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    uint8_t                      n = 0, k = 0, m = 0, p = 0;
    uint32_t                     reg;
    struct clock_factors        *factors = to_clock_factors(hw);
    struct clock_factors_config *config  = factors->config;
    uint64_t                     flags   = 0;

    factors->get_factors((uint32_t *)&rate, (uint32_t)parent_rate, &n, &k, &m, &p);

    if (factors->lock) {
        spin_lock_irq_save(factors->lock, flags);
    }

    /* Fetch the register value */
    reg = readl(factors->reg);

    /* Set up the new factors - macros do not do anything if width is 0 */
    reg = FACTOR_SET(config->nshift, config->nwidth, reg, n);
    reg = FACTOR_SET(config->kshift, config->kwidth, reg, k);
    reg = FACTOR_SET(config->mshift, config->mwidth, reg, m);
    reg = FACTOR_SET(config->pshift, config->pwidth, reg, p);

    /* Apply them now */
    writel(reg, factors->reg);

    /* delay 500us so pll stabilizes */
    __delay((rate >> 20) * 500 / 2);

    if (factors->lock) {
        spin_unlock_irq_restore(factors->lock, flags);
    }

    return 0;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










const struct clock_ops clock_factors_ops = {
    .recalc_rate = clock_factors_recalc_rate,
    .round_rate  = clock_factors_round_rate,
    .set_rate    = clock_factors_set_rate,
};
