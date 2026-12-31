/**
 * @file drivers/clk/sunxi/clk-sunxi.c
 * @brief 中文简要说明
 */
/*
 * Copyright 2013 Emilio López
 *
 * Emilio López <emilio@elopez.com.ar>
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
 * @file clk-sunxi.c
 * @brief 全志（sunxi）平台时钟驱动
 *
 * 从设备树解析各时钟节点的兼容字符串，按因子时钟、多路选择器、分频器和门控
 * 四类模型建立时钟树，并用 of_sunxi_table_clock_setup 系列辅助函数批量注册。
 */

#include <linux/clk-provider.h>
#include <linux/clkdev.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/reset-controller.h>

#include "clk-factors.h"

/**
 * @brief 全志时钟驱动的全局自旋锁
 *
 * 因子时钟、分频器、选择器与门控的寄存器读改写都用它做临界区。
 */
static DEFINE_SPINLOCK(clock_lock);

/**
 * @brief 单个时钟最多支持的父时钟个数
 *
 * 用来定长声明父名数组，解析设备树时最多收集这么多项。
 */
#define SUNXI_MAX_PARENTS 5

/**
 * sun4i_osc_clock_setup() - Setup function for gatable oscillator
 */

/**
 * @brief 24 MHz 振荡器门控在寄存器中的位号
 *
 * 该门控固定占第 0 位。
 */
#define SUNXI_OSC24M_GATE 0

/**
 * @brief 注册带门控的 24 MHz 振荡器时钟
 *
 * 先读 clock-frequency，读不到直接返回；随后各分配一个固定频率时钟与一个
 * 门控，读出 clock-output-names 覆盖时钟名，把映射到的寄存器与第 0 位门控
 * 填进门控对象，把频率填进固定频率对象。两者作为复合时钟以 CLK_IS_ROOT
 * 注册，成功后加入时钟提供者表并登记时钟别名；失败时先释放门控再释放固定
 * 频率对象。
 *
 * @param[in] node 振荡器对应的设备树节点
 *
 * @note of_iomap 的返回值没有判空就写进门控对象，映射失败时后续访问会解引用
 *       空指针。属代码现状，本批仅登记不改。
 */
static void __init sun4i_osc_clock_setup(struct device_node *node)
{
    struct clk              *clk;
    struct clock_fixed_rate *fixed;
    struct clock_gate       *gate;
    const char              *clock_name = node->name;
    uint32_t                 rate;

    if (of_property_read_u32(node, "clock-frequency", &rate)) {
        return;
    }

    /* allocate fixed-rate and gate clock structs */
    fixed = kzalloc(sizeof(struct clock_fixed_rate), GFP_KERNEL);

    if (!fixed) {
        return;
    }

    gate = kzalloc(sizeof(struct clock_gate), GFP_KERNEL);

    if (!gate) {
        goto err_free_fixed;
    }

    of_property_read_string(node, "clock-output-names", &clock_name);

    /* set up gate and fixed rate properties */
    gate->reg         = of_iomap(node, 0);
    gate->bit_idx     = SUNXI_OSC24M_GATE;
    gate->lock        = &clock_lock;
    fixed->fixed_rate = rate;

    clk = clock_register_composite(NULL, clock_name, NULL, 0, NULL, NULL, &fixed->hw, &clock_fixed_rate_ops, &gate->hw, &clock_gate_ops, CLK_IS_ROOT);

    if (IS_ERR(clk)) {
        goto err_free_gate;
    }

    of_clock_add_provider(node, of_clock_src_simple_get, clk);
    clock_register_clockdev(clk, clock_name, NULL);

    return;

err_free_gate:
    kfree(gate);
err_free_fixed:
    kfree(fixed);
}

CLK_OF_DECLARE(sun4i_osc, "allwinner,sun4i-a10-osc-clk", sun4i_osc_clock_setup);

/**
 * sun4i_get_pll1_factors() - calculates n, k, m, p factors for PLL1
 * PLL1 rate is calculated as follows
 * rate = (parent_rate * n * (k + 1) >> p) / (m + 1);
 * parent_rate is always 24Mhz
 */

/**
 * @brief 为 sun4i 的 PLL1 反推 n、k、m、p 因子
 *
 * 先把目标频率向下取整到 6 MHz 的整数倍，并把该值写回 freq；随后若 n 为空，
 * 说明只是取整调用，直接返回。m 恒为 0；目标不低于 768 MHz 或恰为 42 MHz、
 * 54 MHz 时 k 取 1，否则取 0。p 按 6 MHz 整数倍的大小分档：小于 10 取 3，
 * 小于 20 或小于 32 的奇数取 2，小于 40 或小于 64 且第 1 位为 1 的取 1，
 * 其余取 0。最后把整数倍左移 p 位、除以 k 加一，再除以 4 得到 n；这个除法
 * 在零恒假预处理分支里被换成 udiv32。
 *
 * @param[in,out] freq 目标频率（Hz），取整后被改写为可实现的频率
 * @param[in] parent_rate 父时钟频率（Hz），本函数假定为 24 MHz
 * @param[out] n 输出的 n 因子，为空表示只做取整
 * @param[out] k 输出的 k 因子
 * @param[out] m 输出的 m 因子，恒为 0
 * @param[out] p 输出的 p 因子
 */
static void sun4i_get_pll1_factors(uint32_t *freq, uint32_t parent_rate, uint8_t *n, uint8_t *k, uint8_t *m, uint8_t *p)
{
    uint8_t div;

    /* Normalize value to a 6M multiple */
    div   = *freq / 6000000;
    *freq = 6000000 * div;

    /* we were called to round the frequency, we can now return */
    if (n == NULL) {
        return;
    }

    /* m is always zero for pll1 */
    *m = 0;

    /* k is 1 only on these cases */
    if (*freq >= 768000000 || *freq == 42000000 || *freq == 54000000) {
        *k = 1;
    } else {
        *k = 0;
    }

    /* p will be 3 for divs under 10 */
    if (div < 10) {
        *p = 3;
    }

    /* p will be 2 for divs between 10 - 20 and odd divs under 32 */
    else if (div < 20 || (div < 32 && (div & 1))) {
        *p = 2;
    }

    /* p will be 1 for even divs under 32, divs under 40 and odd pairs
     * of divs between 40-62 */
    else if (div < 40 || (div < 64 && (div & 2))) {
        *p = 1;
    }

    /* any other entries have p = 0 */
    else {
        *p = 0;
    }

    /* calculate a suitable n based on k and p */
    div <<= *p;
#if 0
    div /= (*k + 1);
#else
    div = udiv32(div, (*k + 1));
#endif
    *n = div / 4;
}

/**
 * @brief 为 A31 的 PLL1 反推 n、k、m 因子
 *
 * 先换算成 MHz 整数运算：分别向下取整到 6 与 16 的整数倍，取较大者写回
 * freq；n 为空时只做取整并返回。k 按频率是否为 32、9、8 的整数倍依次取
 * 3、2、1，否则取 0。m 按频率对 6 取余是否为 2 或 4 取 2，否则在商为奇数时
 * 取 3，其余取 1。最后用频率乘 m 加一、除以 k 加一与父频率 MHz 的乘积再减
 * 一得到 n；若 n 超出 5 位字段范围且 m 还能压缩，就把 n 与 m 一起减半。
 * 除法在零恒假预处理分支里被换成 udiv32。
 *
 * @param[in,out] freq 目标频率（Hz），取整后被改写为可实现的频率
 * @param[in] parent_rate 父时钟频率（Hz），应为 24 MHz
 * @param[out] n 输出的 n 因子，为空表示只做取整
 * @param[out] k 输出的 k 因子
 * @param[out] m 输出的 m 因子
 * @param[out] p 输出的 p 因子，本芯片未使用，不写
 */
static void sun6i_a31_get_pll1_factors(uint32_t *freq, uint32_t parent_rate, uint8_t *n, uint8_t *k, uint8_t *m, uint8_t *p)
{
    /*
     * We can operate only on MHz, this will make our life easier
     * later.
     */
    uint32_t freq_mhz        = *freq / 1000000;
    uint32_t parent_freq_mhz = parent_rate / 1000000;

    /*
     * Round down the frequency to the closest multiple of either
     * 6 or 16
     */
    uint32_t round_freq_6    = round_down(freq_mhz, 6);
    uint32_t round_freq_16   = round_down(freq_mhz, 16);

    if (round_freq_6 > round_freq_16) {
        freq_mhz = round_freq_6;
    } else {
        freq_mhz = round_freq_16;
    }

    *freq = freq_mhz * 1000000;

    /*
     * If the factors pointer are null, we were just called to
     * round down the frequency.
     * Exit.
     */
    if (n == NULL) {
        return;
    }

    /* If the frequency is a multiple of 32 MHz, k is always 3 */
    if (!(freq_mhz % 32)) {
        *k = 3;
    }
    /* If the frequency is a multiple of 9 MHz, k is always 2 */
    else if (!(freq_mhz % 9)) {
        *k = 2;
    }
    /* If the frequency is a multiple of 8 MHz, k is always 1 */
    else if (!(freq_mhz % 8)) {
        *k = 1;
    }
    /* Otherwise, we don't use the k factor */
    else {
        *k = 0;
    }

    /*
     * If the frequency is a multiple of 2 but not a multiple of
     * 3, m is 3. This is the first time we use 6 here, yet we
     * will use it on several other places.
     * We use this number because it's the lowest frequency we can
     * generate (with n = 0, k = 0, m = 3), so every other frequency
     * somehow relates to this frequency.
     */
    if ((freq_mhz % 6) == 2 || (freq_mhz % 6) == 4) {
        *m = 2;
    }
    /*
     * If the frequency is a multiple of 6MHz, but the factor is
     * odd, m will be 3
     */
    else if ((freq_mhz / 6) & 1) {
        *m = 3;
    }
    /* Otherwise, we end up with m = 1 */
    else {
        *m = 1;
    }

    /* Calculate n thanks to the above factors we already got */
#if 0
    *n = freq_mhz * (*m + 1) / ((*k + 1) * parent_freq_mhz) - 1;
#else
    *n = udiv32((freq_mhz * (*m + 1)), ((*k + 1) * parent_freq_mhz)) - 1;
#endif

    /*
     * If n end up being outbound, and that we can still decrease
     * m, do it.
     */
    if ((*n + 1) > 31 && (*m + 1) > 1) {
        *n = (*n + 1) / 2 - 1;
        *m = (*m + 1) / 2 - 1;
    }
}

/**
 * sun4i_get_pll5_factors() - calculates n, k factors for PLL5
 * PLL5 rate is calculated as follows
 * rate = parent_rate * n * (k + 1)
 * parent_rate is always 24Mhz
 */

/**
 * @brief 为 sun4i 的 PLL5 反推 n、k 因子
 *
 * 先把目标频率向下取整到父频率的整数倍并写回 freq，n 为空时直接返回。
 * k 按整数倍大小选：小于 31 取 0，折半后小于 31 取 1，三等分后小于 31 取
 * 2，否则取 3；n 等于整数倍除以 k 加一并向上取整。m 与 p 不使用，也不写。
 *
 * @param[in,out] freq 目标频率（Hz），取整后被改写
 * @param[in] parent_rate 父时钟频率（Hz），应为 24 MHz
 * @param[out] n 输出的 n 因子，为空表示只做取整
 * @param[out] k 输出的 k 因子
 * @param[out] m 输出的 m 因子，本芯片未使用
 * @param[out] p 输出的 p 因子，本芯片未使用
 */
static void sun4i_get_pll5_factors(uint32_t *freq, uint32_t parent_rate, uint8_t *n, uint8_t *k, uint8_t *m, uint8_t *p)
{
    uint8_t div;

    /* Normalize value to a parent_rate multiple (24M) */
#if 0
    div = *freq / parent_rate;
#else
    div = udiv32(*freq, parent_rate);
#endif
    *freq = parent_rate * div;

    /* we were called to round the frequency, we can now return */
    if (n == NULL) {
        return;
    }

    if (div < 31) {
        *k = 0;
    } else if (div / 2 < 31) {
        *k = 1;
    } else if (div / 3 < 31) {
        *k = 2;
    } else {
        *k = 3;
    }

    *n = DIV_ROUND_UP(div, (*k + 1));
}

/**
 * sun6i_a31_get_pll6_factors() - calculates n, k factors for A31 PLL6
 * PLL6 rate is calculated as follows
 * rate = parent_rate * n * (k + 1) / 2
 * parent_rate is always 24Mhz
 */

/**
 * @brief 为 A31 的 PLL6 反推 n、k 因子
 *
 * PLL6 的父时钟要先二分频，所以这里先把父频率除以 2，再据此把目标频率向下
 * 取整到它的整数倍并写回 freq；n 为空时直接返回。k 取整数倍除以 32 并钳在
 * 3 以内（实际只有 0 到 3 这四档），n 等于整数倍除以 k 加一向上取整。
 *
 * @param[in,out] freq 目标频率（Hz），取整后被改写
 * @param[in] parent_rate 父时钟频率（Hz），函数内部先除以 2
 * @param[out] n 输出的 n 因子，为空表示只做取整
 * @param[out] k 输出的 k 因子
 * @param[out] m 输出的 m 因子，本芯片未使用
 * @param[out] p 输出的 p 因子，本芯片未使用
 */
static void sun6i_a31_get_pll6_factors(uint32_t *freq, uint32_t parent_rate, uint8_t *n, uint8_t *k, uint8_t *m, uint8_t *p)
{
    uint8_t div;

    /*
     * We always have 24MHz / 2, so we can just say that our
     * parent clock is 12MHz.
     */
    parent_rate = parent_rate / 2;

    /* Normalize value to a parent_rate multiple (24M / 2) */
#if 0
    div = *freq / parent_rate;
#else
    div = udiv32(*freq, parent_rate);
#endif
    *freq = parent_rate * div;

    /* we were called to round the frequency, we can now return */
    if (n == NULL) {
        return;
    }

    *k = div / 32;

    if (*k > 3) {
        *k = 3;
    }

    *n = DIV_ROUND_UP(div, (*k + 1));
}

/**
 * sun4i_get_apb1_factors() - calculates m, p factors for APB1
 * APB1 rate is calculated as follows
 * rate = (parent_rate >> p) / (m + 1);
 */

/**
 * @brief 为 APB1 反推 m、p 因子
 *
 * 目标高于父频率时先钳到父频率；随后把父频率与目标频率的比值向上取整暂存
 * 进 parent_rate，比值超过 32 视为无解直接返回（此时既不写 m、p，也不修正
 * freq）。比值不超过 4、8、16 时 p 分别取 0、1、2，否则取 3；m 等于比值
 * 右移 p 位再减一。然后用比值右移 p 位除以 m 加一算出结果写回 freq，n 为空
 * 时到此为止，否则再写出 m 与 p。除法在零恒假预处理分支里被换成 udiv32。
 *
 * @param[in,out] freq 目标频率（Hz），取整后被改写为算出的值
 * @param[in] parent_rate 父时钟频率（Hz）
 * @param[out] n 输出的 n 因子，为空表示只做取整
 * @param[out] k 输出的 k 因子，本时钟未使用
 * @param[out] m 输出的 m 因子
 * @param[out] p 输出的 p 因子
 *
 * @note 计算过程中 parent_rate 已被改写为父子频率的比值，最后又把比值除以
 *       分频的结果写回 freq，因此取整路径返回的是约 1 到 2 的小数值而不是
 *       频率。属代码现状，本批仅登记不改。
 */
static void sun4i_get_apb1_factors(uint32_t *freq, uint32_t parent_rate, uint8_t *n, uint8_t *k, uint8_t *m, uint8_t *p)
{
    uint8_t calcm, calcp;

    if (parent_rate < *freq) {
        *freq = parent_rate;
    }

    parent_rate = DIV_ROUND_UP(parent_rate, *freq);

    /* Invalid rate! */
    if (parent_rate > 32) {
        return;
    }

    if (parent_rate <= 4) {
        calcp = 0;
    } else if (parent_rate <= 8) {
        calcp = 1;
    } else if (parent_rate <= 16) {
        calcp = 2;
    } else {
        calcp = 3;
    }

    calcm = (parent_rate >> calcp) - 1;

#if 0
    *freq = (parent_rate >> calcp) / (calcm + 1);
#else
    *freq = udiv32((parent_rate >> calcp), (calcm + 1));
#endif

    /* we were called to round the frequency, we can now return */
    if (n == NULL) {
        return;
    }

    *m = calcm;
    *p = calcp;
}

/**
 * sun4i_get_mod0_factors() - calculates m, n factors for MOD0-style clocks
 * MOD0 rate is calculated as follows
 * rate = (parent_rate >> p) / (m + 1);
 */

/**
 * @brief 为 MOD0 风格时钟反推 m、p 因子
 *
 * 这类时钟只能分频，目标高于父频率时先钳到父频率；随后把父频率与目标频率
 * 的比值向上取整，比值小于 16 取 p 为 0，折半后小于 16 取 1，四等分后小于
 * 16 取 2，否则取 3。m 加一等于比值除以 2 的 p 次方并向上取整。结果用父
 * 频率右移 p 位再除以 m 加一算得并写回 freq，n 为空时到此为止，否则写出
 * m 与 p。除法在零恒假预处理分支里被换成 udiv32。
 *
 * @param[in,out] freq 目标频率（Hz），取整后被改写
 * @param[in] parent_rate 父时钟频率（Hz）
 * @param[out] n 输出的 n 因子，为空表示只做取整
 * @param[out] k 输出的 k 因子，本时钟未使用
 * @param[out] m 输出的 m 因子
 * @param[out] p 输出的 p 因子
 */
static void sun4i_get_mod0_factors(uint32_t *freq, uint32_t parent_rate, uint8_t *n, uint8_t *k, uint8_t *m, uint8_t *p)
{
    uint8_t div, calcm, calcp;

    /* These clocks can only divide, so we will never be able to achieve
     * frequencies higher than the parent frequency */
    if (*freq > parent_rate) {
        *freq = parent_rate;
    }

    div = DIV_ROUND_UP(parent_rate, *freq);

    if (div < 16) {
        calcp = 0;
    } else if (div / 2 < 16) {
        calcp = 1;
    } else if (div / 4 < 16) {
        calcp = 2;
    } else {
        calcp = 3;
    }

    calcm = DIV_ROUND_UP(div, 1 << calcp);

#if 0
    *freq = (parent_rate >> calcp) / calcm;
#else
    *freq = udiv32((parent_rate >> calcp), calcm);
#endif

    /* we were called to round the frequency, we can now return */
    if (n == NULL) {
        return;
    }

    *m = calcm - 1;
    *p = calcp;
}

/**
 * sun7i_a20_get_out_factors() - calculates m, p factors for CLK_OUT_A/B
 * CLK_OUT rate is calculated as follows
 * rate = (parent_rate >> p) / (m + 1);
 */

/**
 * @brief 为 A20 的 CLK_OUT 输出反推 m、p 因子
 *
 * 与 MOD0 的算法相同，只是分档阈值从 16 放大到 32：目标先钳到父频率，再把
 * 父子比值向上取整，比值小于 32 取 p 为 0，折半、四等分后仍小于 32 分别取
 * 1 与 2，否则取 3；m 加一等于比值除以 2 的 p 次方并向上取整。结果写回
 * freq，n 为空时到此为止，否则写出 m 与 p。
 *
 * @param[in,out] freq 目标频率（Hz），取整后被改写
 * @param[in] parent_rate 父时钟频率（Hz）
 * @param[out] n 输出的 n 因子，为空表示只做取整
 * @param[out] k 输出的 k 因子，本时钟未使用
 * @param[out] m 输出的 m 因子
 * @param[out] p 输出的 p 因子
 */
static void sun7i_a20_get_out_factors(uint32_t *freq, uint32_t parent_rate, uint8_t *n, uint8_t *k, uint8_t *m, uint8_t *p)
{
    uint8_t div, calcm, calcp;

    /* These clocks can only divide, so we will never be able to achieve
     * frequencies higher than the parent frequency */
    if (*freq > parent_rate) {
        *freq = parent_rate;
    }

    div = DIV_ROUND_UP(parent_rate, *freq);

    if (div < 32) {
        calcp = 0;
    } else if (div / 2 < 32) {
        calcp = 1;
    } else if (div / 4 < 32) {
        calcp = 2;
    } else {
        calcp = 3;
    }

    calcm = DIV_ROUND_UP(div, 1 << calcp);

#if 0
    *freq = (parent_rate >> calcp) / calcm;
#else
    *freq = udiv32((parent_rate >> calcp), calcm);
#endif

    /* we were called to round the frequency, we can now return */
    if (n == NULL) {
        return;
    }

    *m = calcm - 1;
    *p = calcp;
}

/**
 * sun7i_a20_gmac_clock_setup - Setup function for A20/A31 GMAC clock module
 *
 * This clock looks something like this
 *                               ________________________
 *  MII TX clock from PHY >-----|___________    _________|----> to GMAC core
 *  GMAC Int. RGMII TX clk >----|___________\__/__gate---|----> to PHY
 *  Ext. 125MHz RGMII TX clk >--|__divider__/            |
 *                              |________________________|
 *
 * The external 125 MHz reference is optional, i.e. GMAC can use its
 * internal TX clock just fine. The A31 GMAC clock module does not have
 * the divider controls for the external reference.
 *
 * To keep it simple, let the GMAC use either the MII TX clock for MII mode,
 * and its internal TX clock for GMII and RGMII modes. The GMAC driver should
 * select the appropriate source and gate/ungate the output to the PHY.
 *
 * Only the GMAC should use this clock. Altering the clock so that it doesn't
 * match the GMAC's operation parameters will result in the GMAC not being
 * able to send traffic out. The GMAC driver should set the clock rate and
 * enable/disable this clock to configure the required state. The clock
 * driver then responds by auto-reparenting the clock.
 */

/**
 * @brief A20/A31 GMAC 时钟模块的门控位号
 *
 * 该位控制输出到 PHY 的时钟是否打开。
 */
#define SUN7I_A20_GMAC_GPIT    2
/**
 * @brief GMAC 时钟模块选择字段的掩码
 *
 * 两位宽，用来在两路源时钟之间二选一。
 */
#define SUN7I_A20_GMAC_MASK    0x3
/**
 * @brief GMAC 时钟模块的父时钟个数
 *
 * 必须正好两路：MII 发送时钟与芯片内部发送时钟。
 */
#define SUN7I_A20_GMAC_PARENTS 2

/**
 * @brief 注册 A20/A31 的 GMAC 时钟模块
 *
 * 该模块把两路发送时钟经选择器与门控送给 GMAC 与 PHY：MII 模式用 PHY 送来
 * 的发送时钟，GMII 与 RGMII 模式用芯片内部发送时钟，外部 125 MHz 参考是可
 * 选的。实现上先读时钟输出名（读不到直接返回），分配选择器与门控对象，取
 * 设备树里的两个父时钟名，映射寄存器，把门控定位到第 2 位、选择器设为两位
 * 掩码并按父序号索引，最后以复合时钟注册；成功后加入提供者表并登记别名，
 * 失败时按分配逆序释放并解除映射。
 *
 * @param[in] node GMAC 时钟模块对应的设备树节点
 *
 * @note 父时钟名与映射失败都只释放内存，不复位已读取的状态；另外选择器的
 *       shift 一直保持 0，完全依赖 CLK_MUX_INDEX_BIT 语义。属代码现状，
 *       本批仅登记不改。
 */
static void __init sun7i_a20_gmac_clock_setup(struct device_node *node)
{
    struct clk        *clk;
    struct clock_mux  *mux;
    struct clock_gate *gate;
    const char        *clock_name = node->name;
    const char        *parents[SUN7I_A20_GMAC_PARENTS];
    void              *reg;

    if (of_property_read_string(node, "clock-output-names", &clock_name)) {
        return;
    }

    /* allocate mux and gate clock structs */
    mux = kzalloc(sizeof(struct clock_mux), GFP_KERNEL);

    if (!mux) {
        return;
    }

    gate = kzalloc(sizeof(struct clock_gate), GFP_KERNEL);

    if (!gate) {
        goto free_mux;
    }

    /* gmac clock requires exactly 2 parents */
    parents[0] = of_clock_get_parent_name(node, 0);
    parents[1] = of_clock_get_parent_name(node, 1);

    if (!parents[0] || !parents[1]) {
        goto free_gate;
    }

    reg = of_iomap(node, 0);

    if (!reg) {
        goto free_gate;
    }

    /* set up gate and fixed rate properties */
    gate->reg     = reg;
    gate->bit_idx = SUN7I_A20_GMAC_GPIT;
    gate->lock    = &clock_lock;
    mux->reg      = reg;
    mux->mask     = SUN7I_A20_GMAC_MASK;
    mux->flags    = CLK_MUX_INDEX_BIT;
    mux->lock     = &clock_lock;

    clk           = clock_register_composite(
        NULL, clock_name, parents, SUN7I_A20_GMAC_PARENTS, &mux->hw, &clock_mux_ops, NULL, NULL, &gate->hw, &clock_gate_ops, 0);

    if (IS_ERR(clk)) {
        goto iounmap_reg;
    }

    of_clock_add_provider(node, of_clock_src_simple_get, clk);
    clock_register_clockdev(clk, clock_name, NULL);

    return;

iounmap_reg:
    iounmap(reg);
free_gate:
    kfree(gate);
free_mux:
    kfree(mux);
}

CLK_OF_DECLARE(sun7i_a20_gmac, "allwinner,sun7i-a20-gmac-clk", sun7i_a20_gmac_clock_setup);

/**
 * sunxi_factors_clock_setup() - Setup function for factor clocks
 */

/**
 * @brief 因子时钟内部选择器的掩码
 *
 * 两位宽，配合配置里的 mux 移位使用。
 */
#define SUNXI_FACTORS_MUX_MASK 0x3

/**
 * @struct factors_data
 * @brief 因子时钟的注册参数
 *
 * 每种兼容串对应一份，描述该时钟是否有门控、是否有选择器、因子位段放在哪、
 * 以及用什么算法反推因子。
 * - enable：门控位号，0 表示没有门控
 * - mux：选择字段的移位，0 表示没有选择器
 * - table：四个因子的位段配置
 * - getter：由频率反推因子的回调
 * - name：固定的输出名，非空时优先于设备树里的 clock-output-names
 */
struct factors_data {
    int                          enable;
    int                          mux;
    struct clock_factors_config *table;
    void (*getter)(uint32_t *rate, uint32_t parent_rate, uint8_t *n, uint8_t *k, uint8_t *m, uint8_t *p);
    const char *name;
};

static struct clock_factors_config sun4i_pll1_config = {
    .nshift = 8,
    .nwidth = 5,
    .kshift = 4,
    .kwidth = 2,
    .mshift = 0,
    .mwidth = 2,
    .pshift = 16,
    .pwidth = 2,
};

static struct clock_factors_config sun6i_a31_pll1_config = {
    .nshift = 8,
    .nwidth = 5,
    .kshift = 4,
    .kwidth = 2,
    .mshift = 0,
    .mwidth = 2,
};

static struct clock_factors_config sun4i_pll5_config = {
    .nshift = 8,
    .nwidth = 5,
    .kshift = 4,
    .kwidth = 2,
};

static struct clock_factors_config sun6i_a31_pll6_config = {
    .nshift = 8,
    .nwidth = 5,
    .kshift = 4,
    .kwidth = 2,
};

static struct clock_factors_config sun4i_apb1_config = {
    .mshift = 0,
    .mwidth = 5,
    .pshift = 16,
    .pwidth = 2,
};

/* user manual says "n" but it's really "p" */
static struct clock_factors_config sun4i_mod0_config = {
    .mshift = 0,
    .mwidth = 4,
    .pshift = 16,
    .pwidth = 2,
};

/* user manual says "n" but it's really "p" */
static struct clock_factors_config sun7i_a20_out_config = {
    .mshift = 8,
    .mwidth = 5,
    .pshift = 20,
    .pwidth = 2,
};

static const struct factors_data sun4i_pll1_data __initconst = {
    .enable = 31,
    .table  = &sun4i_pll1_config,
    .getter = sun4i_get_pll1_factors,
};

static const struct factors_data sun6i_a31_pll1_data __initconst = {
    .enable = 31,
    .table  = &sun6i_a31_pll1_config,
    .getter = sun6i_a31_get_pll1_factors,
};

static const struct factors_data sun7i_a20_pll4_data __initconst = {
    .enable = 31,
    .table  = &sun4i_pll5_config,
    .getter = sun4i_get_pll5_factors,
};

static const struct factors_data sun4i_pll5_data __initconst = {
    .enable = 31,
    .table  = &sun4i_pll5_config,
    .getter = sun4i_get_pll5_factors,
    .name   = "pll5",
};

static const struct factors_data sun4i_pll6_data __initconst = {
    .enable = 31,
    .table  = &sun4i_pll5_config,
    .getter = sun4i_get_pll5_factors,
    .name   = "pll6",
};

static const struct factors_data sun6i_a31_pll6_data __initconst = {
    .enable = 31,
    .table  = &sun6i_a31_pll6_config,
    .getter = sun6i_a31_get_pll6_factors,
};

static const struct factors_data sun4i_apb1_data __initconst = {
    .table  = &sun4i_apb1_config,
    .getter = sun4i_get_apb1_factors,
};

static const struct factors_data sun4i_mod0_data __initconst = {
    .enable = 31,
    .mux    = 24,
    .table  = &sun4i_mod0_config,
    .getter = sun4i_get_mod0_factors,
};

static const struct factors_data sun7i_a20_out_data __initconst = {
    .enable = 31,
    .mux    = 24,
    .table  = &sun7i_a20_out_config,
    .getter = sun7i_a20_get_out_factors,
};

/**
 * @brief 按注册参数创建一个因子时钟
 *
 * 先映射寄存器并最多收集 SUNXI_MAX_PARENTS 个父时钟名，再确定时钟名（data
 * 里给了固定名就用它，否则读设备树的 clock-output-names）。随后分配因子
 * 对象；data 有 enable 时再分配门控并定位到该位，有 mux 时再分配选择器并
 * 按两位掩码定位。三者的寄存器、锁与回调填好后以复合时钟注册（选择器、
 * 因子、门控三段都可为空），注册成功才加入提供者表并登记别名。
 *
 * @param[in] node 时钟对应的设备树节点
 * @param[in] data 该兼容串对应的注册参数
 * @return 成功返回时钟句柄；分配失败返回 NULL；注册失败返回错误指针
 *
 * @note 映射结果没有判空；分配失败的各条返回路径都不解除已建立的映射，注册
 *       失败时也不会释放已分配的因子、选择器与门控对象。属代码现状，本批
 *       仅登记不改。
 */
static struct clk *__init sunxi_factors_clock_setup(struct device_node *node, const struct factors_data *data)
{
    struct clk           *clk;
    struct clock_factors *factors;
    struct clock_gate    *gate       = NULL;
    struct clock_mux     *mux        = NULL;
    struct clock_hw      *gate_hw    = NULL;
    struct clock_hw      *mux_hw     = NULL;
    const char           *clock_name = node->name;
    const char           *parents[SUNXI_MAX_PARENTS];
    void                 *reg;
    int                   i = 0;

    reg                     = of_iomap(node, 0);

    /* if we have a mux, we will have >1 parents */
    while (i < SUNXI_MAX_PARENTS && (parents[i] = of_clock_get_parent_name(node, i)) != NULL) {
        i++;
    }

    /*
     * some factor clocks, such as pll5 and pll6, may have multiple
     * outputs, and have their name designated in factors_data
     */
    if (data->name) {
        clock_name = data->name;
    } else {
        of_property_read_string(node, "clock-output-names", &clock_name);
    }

    factors = kzalloc(sizeof(struct clock_factors), GFP_KERNEL);

    if (!factors) {
        return NULL;
    }

    /* Add a gate if this factor clock can be gated */
    if (data->enable) {
        gate = kzalloc(sizeof(struct clock_gate), GFP_KERNEL);

        if (!gate) {
            kfree(factors);
            return NULL;
        }

        /* set up gate properties */
        gate->reg     = reg;
        gate->bit_idx = data->enable;
        gate->lock    = &clock_lock;
        gate_hw       = &gate->hw;
    }

    /* Add a mux if this factor clock can be muxed */
    if (data->mux) {
        mux = kzalloc(sizeof(struct clock_mux), GFP_KERNEL);

        if (!mux) {
            kfree(factors);
            kfree(gate);
            return NULL;
        }

        /* set up gate properties */
        mux->reg   = reg;
        mux->shift = data->mux;
        mux->mask  = SUNXI_FACTORS_MUX_MASK;
        mux->lock  = &clock_lock;
        mux_hw     = &mux->hw;
    }

    /* set up factors properties */
    factors->reg         = reg;
    factors->config      = data->table;
    factors->get_factors = data->getter;
    factors->lock        = &clock_lock;

    clk =
        clock_register_composite(NULL, clock_name, parents, i, mux_hw, &clock_mux_ops, &factors->hw, &clock_factors_ops, gate_hw, &clock_gate_ops, 0);

    if (!IS_ERR(clk)) {
        of_clock_add_provider(node, of_clock_src_simple_get, clk);
        clock_register_clockdev(clk, clock_name, NULL);
    }

    return clk;
}

/**
 * sunxi_mux_clock_setup() - Setup function for muxes
 */

/**
 * @brief 独立选择器时钟的选择位宽
 *
 * 所有由本文件的 mux 注册路径创建的时钟都固定两位宽。
 */
#define SUNXI_MUX_GATE_WIDTH 2

/**
 * @struct mux_data
 * @brief 独立选择器时钟的注册参数
 *
 * - shift：选择字段在寄存器中的移位，宽度固定为两位
 */
struct mux_data {
    uint8_t shift;
};

static const struct mux_data sun4i_cpu_mux_data __initconst = {
    .shift = 16,
};

static const struct mux_data sun6i_a31_ahb1_mux_data __initconst = {
    .shift = 12,
};

static const struct mux_data sun4i_apb1_mux_data __initconst = {
    .shift = 24,
};

/**
 * @brief 注册一个独立的选择器时钟
 *
 * 映射寄存器、收集父时钟名、读输出名后，以 CLK_SET_RATE_NO_REPARENT 标志、
 * 两位宽度和 data 给出的移位创建选择器，锁为全局时钟锁；创建成功就加入
 * 提供者表并登记别名。
 *
 * @param[in] node 时钟对应的设备树节点
 * @param[in] data 选择字段的移位描述
 *
 * @note 只用真值判断注册结果，错误指针同样会被当作成功继续登记提供者。
 *       属代码现状，本批仅登记不改。
 */
static void __init sunxi_mux_clock_setup(struct device_node *node, struct mux_data *data)
{
    struct clk *clk;
    const char *clock_name = node->name;
    const char *parents[SUNXI_MAX_PARENTS];
    void       *reg;
    int         i = 0;

    reg           = of_iomap(node, 0);

    while (i < SUNXI_MAX_PARENTS && (parents[i] = of_clock_get_parent_name(node, i)) != NULL) {
        i++;
    }

    of_property_read_string(node, "clock-output-names", &clock_name);

    clk = clock_register_mux(NULL, clock_name, parents, i, CLK_SET_RATE_NO_REPARENT, reg, data->shift, SUNXI_MUX_GATE_WIDTH, 0, &clock_lock);

    if (clk) {
        of_clock_add_provider(node, of_clock_src_simple_get, clk);
        clock_register_clockdev(clk, clock_name, NULL);
    }
}

/**
 * sunxi_divider_clock_setup() - Setup function for simple divider clocks
 */

/**
 * @struct div_data
 * @brief 简单分频器时钟的注册参数
 *
 * - shift：分频字段的移位
 * - pow：非零表示分频值是 2 的幂，寄存器里存的是指数
 * - width：分频字段的位宽
 */
struct div_data {
    uint8_t shift;
    uint8_t pow;
    uint8_t width;
};

static const struct div_data sun4i_axi_data __initconst = {
    .shift = 0,
    .pow   = 0,
    .width = 2,
};

static const struct div_data sun4i_ahb_data __initconst = {
    .shift = 4,
    .pow   = 1,
    .width = 2,
};

static const struct div_data sun4i_apb0_data __initconst = {
    .shift = 8,
    .pow   = 1,
    .width = 2,
};

static const struct div_data sun6i_a31_apb2_div_data __initconst = {
    .shift = 0,
    .pow   = 0,
    .width = 4,
};

/**
 * @brief 注册一个简单分频器时钟
 *
 * 映射寄存器、取第一个父时钟名与输出名，按 data 的移位、位宽和是否为 2 的
 * 幂创建分频器（2 的幂时置 CLK_DIVIDER_POWER_OF_TWO），锁为全局时钟锁；
 * 创建成功就加入提供者表并登记别名。
 *
 * @param[in] node 时钟对应的设备树节点
 * @param[in] data 分频字段的移位、幂标志与位宽
 *
 * @note 与选择器路径一样只用真值判断注册结果，错误指针会被继续登记。
 *       属代码现状，本批仅登记不改。
 */
static void __init sunxi_divider_clock_setup(struct device_node *node, struct div_data *data)
{
    struct clk *clk;
    const char *clock_name = node->name;
    const char *clock_parent;
    void       *reg;

    reg          = of_iomap(node, 0);

    clock_parent = of_clock_get_parent_name(node, 0);

    of_property_read_string(node, "clock-output-names", &clock_name);

    clk = clock_register_divider(
        NULL, clock_name, clock_parent, 0, reg, data->shift, data->width, data->pow ? CLK_DIVIDER_POWER_OF_TWO : 0, &clock_lock);

    if (clk) {
        of_clock_add_provider(node, of_clock_src_simple_get, clk);
        clock_register_clockdev(clk, clock_name, NULL);
    }
}

#if 0
/**
 * sunxi_gates_reset... - reset bits in leaf gate clk registers handling
 */

struct gates_reset_data {
    void __iomem            *reg;
    spinlock_t          *lock;
    struct reset_controller_dev rcdev;
};

/**
 * @brief 断言某一路门控对应的复位
 *
 * 处于零恒假预处理分支内，当前不参与编译：在全局时钟锁的中断保存临界区里
 * 读寄存器，清掉第 id 位后写回，最后解锁并返回 0。
 *
 * @param[in] rcdev 复位控制器
 * @param[in] id 复位线编号，同时是寄存器位号
 * @return 恒为 0
 */
static int sunxi_gates_reset_assert(struct reset_controller_dev *rcdev,
                                    uint64_t id)
{
    struct gates_reset_data *data = container_of(rcdev,
                                    struct gates_reset_data,
                                    rcdev);
    uint64_t flags;
    uint32_t reg;

    spin_lock_irq_save(data->lock, flags);

    reg = readl(data->reg);
    writel(reg & ~BIT(id), data->reg);

    spin_unlock_irq_restore(data->lock, flags);

    return 0;
}

/**
 * @brief 撤销某一路门控对应的复位
 *
 * 处于零恒假预处理分支内，当前不参与编译：在全局时钟锁的中断保存临界区里
 * 读寄存器，置起第 id 位后写回，最后解锁并返回 0。
 *
 * @param[in] rcdev 复位控制器
 * @param[in] id 复位线编号，同时是寄存器位号
 * @return 恒为 0
 */
static int sunxi_gates_reset_deassert(struct reset_controller_dev *rcdev,
                                      uint64_t id)
{
    struct gates_reset_data *data = container_of(rcdev,
                                    struct gates_reset_data,
                                    rcdev);
    uint64_t flags;
    uint32_t reg;

    spin_lock_irq_save(data->lock, flags);

    reg = readl(data->reg);
    writel(reg | BIT(id), data->reg);

    spin_unlock_irq_restore(data->lock, flags);

    return 0;
}

static struct reset_control_ops sunxi_gates_reset_ops = {
    .assert     = sunxi_gates_reset_assert,
    .deassert   = sunxi_gates_reset_deassert,
};
#endif

/**
 * sunxi_gates_clock_setup() - Setup function for leaf gates on clocks
 */

/**
 * @brief 门控位图的位数上限
 *
 * 决定 gates_data 中位图的大小，也决定门控注册循环的扫描范围。
 */
#define SUNXI_GATES_MAX_SIZE 64

/**
 * @struct gates_data
 * @brief 一组叶子门控的位图描述
 *
 * 位图中为 1 的位置表示该 SoC 在该门控寄存器组里实现了对应的门控，注册时
 * 只给这些位建时钟，其余位跳过。
 * - mask：按位标记哪些门控存在，最多 SUNXI_GATES_MAX_SIZE 位
 * - reset_mask：带复位功能时标记哪些位对应复位，0 表示没有复位控制器
 */
struct gates_data {
    DECLARE_BITMAP(mask, SUNXI_GATES_MAX_SIZE);
    uint32_t reset_mask;
};

static const struct gates_data sun4i_axi_gates_data __initconst = {
    .mask = {1},
};

static const struct gates_data sun4i_ahb_gates_data __initconst = {
    .mask = {0x7F77FFF, 0x14FB3F},
};

static const struct gates_data sun5i_a10s_ahb_gates_data __initconst = {
    .mask = {0x147667e7, 0x185915},
};

static const struct gates_data sun5i_a13_ahb_gates_data __initconst = {
    .mask = {0x107067e7, 0x185111},
};

static const struct gates_data sun6i_a31_ahb1_gates_data __initconst = {
    .mask = {0xEDFE7F62, 0x794F931},
};

static const struct gates_data sun7i_a20_ahb_gates_data __initconst = {
    .mask = {0x12f77fff, 0x16ff3f},
};

static const struct gates_data sun4i_apb0_gates_data __initconst = {
    .mask = {0x4EF},
};

static const struct gates_data sun5i_a10s_apb0_gates_data __initconst = {
    .mask = {0x469},
};

static const struct gates_data sun5i_a13_apb0_gates_data __initconst = {
    .mask = {0x61},
};

static const struct gates_data sun7i_a20_apb0_gates_data __initconst = {
    .mask = {0x4ff},
};

static const struct gates_data sun4i_apb1_gates_data __initconst = {
    .mask = {0xFF00F7},
};

static const struct gates_data sun5i_a10s_apb1_gates_data __initconst = {
    .mask = {0xf0007},
};

static const struct gates_data sun5i_a13_apb1_gates_data __initconst = {
    .mask = {0xa0007},
};

static const struct gates_data sun6i_a31_apb1_gates_data __initconst = {
    .mask = {0x3031},
};

static const struct gates_data sun6i_a31_apb2_gates_data __initconst = {
    .mask = {0x3F000F},
};

static const struct gates_data sun7i_a20_apb1_gates_data __initconst = {
    .mask = {0xff80ff},
};

static const struct gates_data sun4i_a10_usb_gates_data __initconst = {
    .mask       = {0x1C0},
    .reset_mask = 0x07,
};

static const struct gates_data sun5i_a13_usb_gates_data __initconst = {
    .mask       = {0x140},
    .reset_mask = 0x03,
};

/**
 * @brief 按位图批量注册叶子门控时钟
 *
 * 映射寄存器、取父时钟名后，用位图里最高置位的下标加一估算门控个数，分配
 * 单表描述结构与时钟指针数组。随后遍历位图中每个置位，依次读第 j 个输出名，
 * 名为 ahb_sdram 的时钟额外带上 CLK_IGNORE_UNUSED 以免被框架关掉，其余按
 * 位号换算出寄存器偏移与位号注册单位门控，注册失败只告警。循环结束后把实际
 * 个数写进描述结构并注册单表提供者；带复位掩码的数据还预留了注册复位控制器
 * 的位置，但那部分处于零恒假预处理分支，当前不生效。
 *
 * @param[in] node 门控寄存器组对应的设备树节点
 * @param[in] data 该 SoC 的门控位图与复位掩码
 *
 * @note 循环结束后 i 停在最后一个置位的下标而不是个数，写进 clock_num 后
 *       最小的那个门控反而落在索引范围之外，其他设备按编号取不到它；另外
 *       输出名读取失败时 clock_name 未赋值就参与字符串比较。
 *       属代码现状，本批仅登记不改。
 */
static void __init sunxi_gates_clock_setup(struct device_node *node, struct gates_data *data)
{
    struct clock_onecell_data *clock_data;
#if 0
    struct gates_reset_data *reset_data;
#endif
    const char *clock_parent;
    const char *clock_name;
    void       *reg;
    int         qty;
    int         i = 0;
    int         j = 0;
    int         ignore;

    reg          = of_iomap(node, 0);

    clock_parent = of_clock_get_parent_name(node, 0);

    /* Worst-case size approximation and memory allocation */
    qty          = find_last_bit(data->mask, SUNXI_GATES_MAX_SIZE);
    clock_data   = kmalloc(sizeof(struct clock_onecell_data), GFP_KERNEL);

    if (!clock_data) {
        return;
    }

    clock_data->clks = kzalloc((qty + 1) * sizeof(struct clk *), GFP_KERNEL);

    if (!clock_data->clks) {
        kfree(clock_data);
        return;
    }

    for_each_set_bit(i, data->mask, SUNXI_GATES_MAX_SIZE)
    {
        of_property_read_string_index(node, "clock-output-names", j, &clock_name);

        /* No driver claims this clock, but it should remain gated */
        ignore              = !strcmp("ahb_sdram", clock_name) ? CLK_IGNORE_UNUSED : 0;

        clock_data->clks[i] = clock_register_gate(NULL, clock_name, clock_parent, ignore, reg + 4 * (i / 32), i % 32, 0, &clock_lock);
        WARN_ON(IS_ERR(clock_data->clks[i]));

        j++;
    }

    /* Adjust to the real max */
    clock_data->clock_num = i;

    of_clock_add_provider(node, of_clock_src_onecell_get, clock_data);

    /* Register a reset controler for gates with reset bits */
    if (data->reset_mask == 0) {
        return;
    }

#if 0
    reset_data = kzalloc(sizeof(*reset_data), GFP_KERNEL);

    if (!reset_data)
        return;

    reset_data->reg = reg;
    reset_data->lock = &clock_lock;
    reset_data->rcdev.nr_resets = __fls(data->reset_mask) + 1;
    reset_data->rcdev.ops = &sunxi_gates_reset_ops;
    reset_data->rcdev.of_node = node;
    reset_controller_register(&reset_data->rcdev);
#endif
}

/**
 * sunxi_divs_clock_setup() helper data
 */

/**
 * @brief 带输出分频的 PLL 最多有几个叶子分频
 *
 * pll5、pll6 各有两路输出分频。
 */
#define SUNXI_DIVS_MAX_QTY  2
/**
 * @brief 叶子分频器字段的位宽
 *
 * 所有由 divs 注册路径创建的分频器都固定两位宽。
 */
#define SUNXI_DIVISOR_WIDTH 2

/**
 * @struct divs_data
 * @brief 带输出分频的 PLL 的注册参数
 *
 * - factors：底层因子时钟的注册参数
 * - div：两路叶子输出的描述数组，每项含 fixed、table、shift、pow、gate 五个
 *   字段，分别表示固定分频值、表驱动分频表、普通分频的移位、是否为 2 的幂、
 *   以及可选门控的位号
 */
struct divs_data {
    const struct factors_data *factors; /* data for the factor clock */

    struct {
        uint8_t                 fixed;  /* is it a fixed divisor? if not... */
        struct clock_div_table *table;  /* is it a table based divisor? */
        uint8_t                 shift;  /* otherwise it's a normal divisor with this shift */
        uint8_t                 pow;    /* is it power-of-two based? */
        uint8_t                 gate;   /* is it independently gateable? */
    } div[SUNXI_DIVS_MAX_QTY];
};

/**
 * @brief pll6 的 SATA 输出分频表
 *
 * 寄存器值 0 到 3 分别对应 6、12、18、24 分频，末尾留一项全零哨兵供表驱动
 * 分频器判断表尾。
 */
static struct clock_div_table pll6_sata_tbl[] = {
    {
     .val = 0,
     .div = 6,
     },
    {
     .val = 1,
     .div = 12,
     },
    {
     .val = 2,
     .div = 18,
     },
    {
     .val = 3,
     .div = 24,
     },
    {}  /* sentinel */
};

/**
 * @brief pll5 的输出分频参数
 *
 * 第一路输出用移位 0、非 2 的幂的普通分频（对应 M，DDR 用），第二路用移位
 * 16、2 的幂分频（对应 P）。
 */
static const struct divs_data pll5_divs_data __initconst = {
    .factors = &sun4i_pll5_data,
    .div     = {
                {
                .shift = 0,
                .pow   = 0,
        }, /* M, DDR */
        {
                .shift = 16,
                .pow   = 1,
        }, /* P, other */
    }
};

/**
 * @brief pll6 的输出分频参数
 *
 * 第一路用 pll6_sata_tbl 表驱动分频并带第 14 位门控（对应 SATA），第二路是
 * 固定 2 分频且不可门控。
 */
static const struct divs_data pll6_divs_data __initconst = {
    .factors = &sun4i_pll6_data,
    .div     = {
                {.shift = 0, .table = pll6_sata_tbl, .gate = 14}, /* M, SATA */
        {.fixed = 2},                                     /* P, other */
    }
};

/**
 * sunxi_divs_clock_setup() - Setup function for leaf divisors on clocks
 *
 * These clocks look something like this
 *            ________________________
 *           |         ___divisor 1---|----> to consumer
 * parent >--|  pll___/___divisor 2---|----> to consumer
 *           |        \_______________|____> to consumer
 *           |________________________|
 */

/**
 * @brief 注册带多路输出分频的 PLL 时钟
 *
 * 先用给定参数建好底层因子时钟并取其名字作为叶子时钟的父名，再映射寄存器、
 * 分配单表描述结构与三项指针数组（两路分频加一项留给父时钟）。父名为 pll5
 * 时不带 CLK_SET_RATE_PARENT，避免自动换父改坏内存时钟，其余带该标志。
 * 逐路读输出名：需要门控时先按位号建门控，需要固定分频时用倍频 1 的固定
 * 倍频比对象，否则按两位宽建普通分频器（可带 2 的幂标志或分频表），然后
 * 把速率段与门控段组成复合时钟注册并登记别名，注册失败只告警。循环结束后
 * 把父时钟本身也放进数组末尾，写实际个数并注册单表提供者。
 *
 * @param[in] node PLL 对应的设备树节点
 * @param[in] data 因子时钟参数与两路输出分频描述
 *
 * @note 底层因子时钟的返回值没有判错就被取名字；错误路径只释放当前门控、
 *       指针数组与描述结构，已注册的时钟、映射以及前面各轮分配的分频器都
 *       不回收。属代码现状，本批仅登记不改。
 */
static void __init sunxi_divs_clock_setup(struct device_node *node, struct divs_data *data)
{
    struct clock_onecell_data *clock_data;
    const char                *parent;
    const char                *clock_name;
    struct clk               **clks, *pclk;
    struct clock_hw           *gate_hw, *rate_hw;
    const struct clock_ops    *rate_ops;
    struct clock_gate         *gate = NULL;
    struct clock_fixed_factor *fix_factor;
    struct clock_divider      *divider;
    void                      *reg;
    int                        i = 0;
    int                        flags, clkflags;

    /* Set up factor clock that we will be dividing */
    pclk       = sunxi_factors_clock_setup(node, data->factors);
    parent     = __clock_get_name(pclk);

    reg        = of_iomap(node, 0);

    clock_data = kmalloc(sizeof(struct clock_onecell_data), GFP_KERNEL);

    if (!clock_data) {
        return;
    }

    clks = kzalloc((SUNXI_DIVS_MAX_QTY + 1) * sizeof(*clks), GFP_KERNEL);

    if (!clks) {
        goto free_clockdata;
    }

    clock_data->clks = clks;

    /* It's not a good idea to have automatic reparenting changing
     * our RAM clock! */
    clkflags         = !strcmp("pll5", parent) ? 0 : CLK_SET_RATE_PARENT;

    for (i = 0; i < SUNXI_DIVS_MAX_QTY; i++) {
        if (of_property_read_string_index(node, "clock-output-names", i, &clock_name) != 0) {
            break;
        }

        gate_hw  = NULL;
        rate_hw  = NULL;
        rate_ops = NULL;

        /* If this leaf clock can be gated, create a gate */
        if (data->div[i].gate) {
            gate = kzalloc(sizeof(*gate), GFP_KERNEL);

            if (!gate) {
                goto free_clocks;
            }

            gate->reg     = reg;
            gate->bit_idx = data->div[i].gate;
            gate->lock    = &clock_lock;

            gate_hw       = &gate->hw;
        }

        /* Leaves can be fixed or configurable divisors */
        if (data->div[i].fixed) {
            fix_factor = kzalloc(sizeof(*fix_factor), GFP_KERNEL);

            if (!fix_factor) {
                goto free_gate;
            }

            fix_factor->mult = 1;
            fix_factor->div  = data->div[i].fixed;

            rate_hw          = &fix_factor->hw;
            rate_ops         = &clock_fixed_factor_ops;
        } else {
            divider = kzalloc(sizeof(*divider), GFP_KERNEL);

            if (!divider) {
                goto free_gate;
            }

            flags          = data->div[i].pow ? CLK_DIVIDER_POWER_OF_TWO : 0;

            divider->reg   = reg;
            divider->shift = data->div[i].shift;
            divider->width = SUNXI_DIVISOR_WIDTH;
            divider->flags = flags;
            divider->lock  = &clock_lock;
            divider->table = data->div[i].table;

            rate_hw        = &divider->hw;
            rate_ops       = &clock_divider_ops;
        }

        /* Wrap the (potential) gate and the divisor on a composite
         * clock to unify them */
        clks[i] = clock_register_composite(NULL, clock_name, &parent, 1, NULL, NULL, rate_hw, rate_ops, gate_hw, &clock_gate_ops, clkflags);

        WARN_ON(IS_ERR(clock_data->clks[i]));
        clock_register_clockdev(clks[i], clock_name, NULL);
    }

    /* The last clock available on the getter is the parent */
    clks[i++]             = pclk;

    /* Adjust to the real max */
    clock_data->clock_num = i;

    of_clock_add_provider(node, of_clock_src_onecell_get, clock_data);

    return;

free_gate:
    kfree(gate);
free_clocks:
    kfree(clks);
free_clockdata:
    kfree(clock_data);
}

/**
 * @cond
 * 以下五张 of_device_id 匹配表均以数组加段属性宏的形式声明，Doxygen 的 C 解析器
 * 无法处理这种声明，会把随后的声明误判为“已文档化但未定义”，故整体从文档中排除。
 */

/* Matches for factors clocks */
static const struct of_device_id clock_factors_match[] __initconst = {
    {
     .compatible = "allwinner,sun4i-a10-pll1-clk",
     .data       = &sun4i_pll1_data,
     },
    {
     .compatible = "allwinner,sun6i-a31-pll1-clk",
     .data       = &sun6i_a31_pll1_data,
     },
    {
     .compatible = "allwinner,sun7i-a20-pll4-clk",
     .data       = &sun7i_a20_pll4_data,
     },
    {
     .compatible = "allwinner,sun6i-a31-pll6-clk",
     .data       = &sun6i_a31_pll6_data,
     },
    {
     .compatible = "allwinner,sun4i-a10-apb1-clk",
     .data       = &sun4i_apb1_data,
     },
    {
     .compatible = "allwinner,sun4i-a10-mod0-clk",
     .data       = &sun4i_mod0_data,
     },
    {
     .compatible = "allwinner,sun7i-a20-out-clk",
     .data       = &sun7i_a20_out_data,
     },
    {                                           }
};

/* Matches for divider clocks */
static const struct of_device_id clock_div_match[] __initconst = {
    {
     .compatible = "allwinner,sun4i-a10-axi-clk",
     .data       = &sun4i_axi_data,
     },
    {
     .compatible = "allwinner,sun4i-a10-ahb-clk",
     .data       = &sun4i_ahb_data,
     },
    {
     .compatible = "allwinner,sun4i-a10-apb0-clk",
     .data       = &sun4i_apb0_data,
     },
    {
     .compatible = "allwinner,sun6i-a31-apb2-div-clk",
     .data       = &sun6i_a31_apb2_div_data,
     },
    {}
};

/* Matches for divided outputs */
static const struct of_device_id clock_divs_match[] __initconst = {
    {
     .compatible = "allwinner,sun4i-a10-pll5-clk",
     .data       = &pll5_divs_data,
     },
    {
     .compatible = "allwinner,sun4i-a10-pll6-clk",
     .data       = &pll6_divs_data,
     },
    {}
};

/* Matches for mux clocks */
static const struct of_device_id clock_mux_match[] __initconst = {
    {
     .compatible = "allwinner,sun4i-a10-cpu-clk",
     .data       = &sun4i_cpu_mux_data,
     },
    {
     .compatible = "allwinner,sun4i-a10-apb1-mux-clk",
     .data       = &sun4i_apb1_mux_data,
     },
    {
     .compatible = "allwinner,sun6i-a31-ahb1-mux-clk",
     .data       = &sun6i_a31_ahb1_mux_data,
     },
    {                                               }
};

/* Matches for gate clocks */
static const struct of_device_id clock_gates_match[] __initconst = {
    {
     .compatible = "allwinner,sun4i-a10-axi-gates-clk",
     .data       = &sun4i_axi_gates_data,
     },
    {
     .compatible = "allwinner,sun4i-a10-ahb-gates-clk",
     .data       = &sun4i_ahb_gates_data,
     },
    {
     .compatible = "allwinner,sun5i-a10s-ahb-gates-clk",
     .data       = &sun5i_a10s_ahb_gates_data,
     },
    {
     .compatible = "allwinner,sun5i-a13-ahb-gates-clk",
     .data       = &sun5i_a13_ahb_gates_data,
     },
    {
     .compatible = "allwinner,sun6i-a31-ahb1-gates-clk",
     .data       = &sun6i_a31_ahb1_gates_data,
     },
    {
     .compatible = "allwinner,sun7i-a20-ahb-gates-clk",
     .data       = &sun7i_a20_ahb_gates_data,
     },
    {
     .compatible = "allwinner,sun4i-a10-apb0-gates-clk",
     .data       = &sun4i_apb0_gates_data,
     },
    {
     .compatible = "allwinner,sun5i-a10s-apb0-gates-clk",
     .data       = &sun5i_a10s_apb0_gates_data,
     },
    {
     .compatible = "allwinner,sun5i-a13-apb0-gates-clk",
     .data       = &sun5i_a13_apb0_gates_data,
     },
    {
     .compatible = "allwinner,sun7i-a20-apb0-gates-clk",
     .data       = &sun7i_a20_apb0_gates_data,
     },
    {
     .compatible = "allwinner,sun4i-a10-apb1-gates-clk",
     .data       = &sun4i_apb1_gates_data,
     },
    {
     .compatible = "allwinner,sun5i-a10s-apb1-gates-clk",
     .data       = &sun5i_a10s_apb1_gates_data,
     },
    {
     .compatible = "allwinner,sun5i-a13-apb1-gates-clk",
     .data       = &sun5i_a13_apb1_gates_data,
     },
    {
     .compatible = "allwinner,sun6i-a31-apb1-gates-clk",
     .data       = &sun6i_a31_apb1_gates_data,
     },
    {
     .compatible = "allwinner,sun7i-a20-apb1-gates-clk",
     .data       = &sun7i_a20_apb1_gates_data,
     },
    {
     .compatible = "allwinner,sun6i-a31-apb2-gates-clk",
     .data       = &sun6i_a31_apb2_gates_data,
     },
    {
     .compatible = "allwinner,sun4i-a10-usb-clk",
     .data       = &sun4i_a10_usb_gates_data,
     },
    {
     .compatible = "allwinner,sun5i-a13-usb-clk",
     .data       = &sun5i_a13_usb_gates_data,
     },
    { }
};

/**
 * @endcond
 */

#if 0
/**
 * @brief 遍历匹配表并为每个节点调用注册函数
 *
 * 处于零恒假预处理分支内，当前不参与编译：逐个匹配节点取出表项的 data，
 * 再以节点与 data 调用注册函数。
 *
 * @param[in] clock_match 兼容串匹配表
 * @param[in] function 注册函数指针
 */
static void __init of_sunxi_table_clock_setup(const struct of_device_id *clock_match,
        void *function)
{
    struct device_node *np;
    const struct div_data *data;
    const struct of_device_id *match;
    void (*setup_function)(struct device_node *, const void *) = function;

    for_each_matching_node(np, clock_match) {
        match = of_match_node(clock_match, np);
        data = match->data;
        setup_function(np, data);
    }
}
#else
/**
 * @brief 设备树迭代回调，转发到具体的注册函数
 *
 * 从匹配表项取出 data 字段，与节点一起交给调用者传入的注册函数；注册函数为
 * 空时什么也不做。data 在此只当不透明指针转交，标成分频器参数类型仅是名义。
 *
 * @param[in] node 命中的设备树节点
 * @param[in] match 命中的匹配表项，其 data 字段是注册参数
 * @param[in] data 具体的注册函数指针
 */
static void __init of_sunxi_table_clock_setup_found(vmm_device_tree_node_t *node, const struct vmm_device_tree_nodeid *match, void *data)
{
    const struct div_data *ddata                                   = match->data;
    void (*setup_function)(vmm_device_tree_node_t *, const void *) = data;

    if (setup_function) {
        setup_function(node, ddata);
    }
}

/**
 * @brief 按匹配表遍历设备树并注册对应时钟
 *
 * 把回调与注册函数交给设备树迭代接口，由它遍历所有命中 clock_match 的节点。
 *
 * @param[in] clock_match 兼容串匹配表
 * @param[in] function 具体的注册函数指针
 */
static void __init of_sunxi_table_clock_setup(const struct vmm_device_tree_nodeid *clock_match, void *function)
{
    vmm_device_tree_iterate_matching(NULL, clock_match, of_sunxi_table_clock_setup_found, function);
}
#endif

/**
 * @brief 提前使能关键系统时钟
 *
 * 按名字取 mbus 与 pll5_ddr 两个时钟，取到就准备并使能再放回引用，防止它们
 * 被时钟框架当作未使用而关掉；取不到（返回错误指针）就跳过。函数没有返回值。
 */
static void __init sunxi_clock_protect(void)
{
    struct clk *clk;

    /* memory bus clock - sun5i+ */
    clk = clock_get(NULL, "mbus");

    if (!IS_ERR(clk)) {
        clock_prepare_enable(clk);
        clock_put(clk);
    }

    /* DDR clock - sun4i+ */
    clk = clock_get(NULL, "pll5_ddr");

    if (!IS_ERR(clk)) {
        clock_prepare_enable(clk);
        clock_put(clk);
    }
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __init sunxi_init_clocks(void)
{
    /* Register factor clocks */
    of_sunxi_table_clock_setup(clock_factors_match, sunxi_factors_clock_setup);

    /* Register divider clocks */
    of_sunxi_table_clock_setup(clock_div_match, sunxi_divider_clock_setup);

    /* Register divided output clocks */
    of_sunxi_table_clock_setup(clock_divs_match, sunxi_divs_clock_setup);

    /* Register mux clocks */
    of_sunxi_table_clock_setup(clock_mux_match, sunxi_mux_clock_setup);

    /* Register gate clocks */
    of_sunxi_table_clock_setup(clock_gates_match, sunxi_gates_clock_setup);

    /* Enable core system clocks */
    sunxi_clock_protect();
}

CLK_OF_DECLARE(sun4i_a10_clock_init, "allwinner,sun4i-a10", sunxi_init_clocks);
CLK_OF_DECLARE(sun5i_a10s_clock_init, "allwinner,sun5i-a10s", sunxi_init_clocks);
CLK_OF_DECLARE(sun5i_a13_clock_init, "allwinner,sun5i-a13", sunxi_init_clocks);
CLK_OF_DECLARE(sun6i_a31_clock_init, "allwinner,sun6i-a31", sunxi_init_clocks);
CLK_OF_DECLARE(sun7i_a20_clock_init, "allwinner,sun7i-a20", sunxi_init_clocks);
