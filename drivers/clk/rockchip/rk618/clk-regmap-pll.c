/**
 * @file drivers/clk/rockchip/rk618/clk-regmap-pll.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2017 Rockchip Electronics Co. Ltd.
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
 * @file clk-regmap-pll.c
 * @brief RK618 的 regmap 型小数分频 PLL 实现。
 *
 * PLL 由三组连续的控制寄存器描述：第一组放旁路、第一级后分频与反馈分频，
 * 第二组放整数模式、第二级后分频、参考分频与锁定状态，第三组放小数部分
 * 以及各路输出的掉电位。第一组与第二组的写操作采用高字写使能约定，
 * 只改动目标位段；第三组则整字写入小数部分。
 */
#include "clk-regmap.h"

/**
 * @brief 计算第 x 组 PLL 控制寄存器的字节偏移。
 *
 * 三组寄存器相邻，每组间隔 4 字节。
 * @param x 组号，取值为 0、1、2。
 * @return 相对 PLL 基址的字节偏移。
 */
#define PLLCON_OFFSET(x)               (x * 4)

/**
 * @brief 生成旁路控制位的写值。
 *
 * 数据位在寄存器位 15，写 1 表示 PLL 输出直通参考时钟，写 0 表示使用
 * 分频后的输出。
 * @param x 旁路值，0 或 1。
 * @return 带写使能高字的寄存器写值。
 */
#define PLL_BYPASS(x)                  HIWORD_UPDATE(x, 15, 15)
/**
 * @brief 旁路位的读掩码，对应控制寄存器位 15。
 */
#define PLL_BYPASS_MASK                BIT(15)
/**
 * @brief 旁路位在控制寄存器中的位号。
 */
#define PLL_BYPASS_SHIFT               15
/**
 * @brief 生成第一级后分频的写值。
 *
 * 位段为 14 到 12，分频值 1 到 7 由硬件解释。
 * @param x 第一级后分频值。
 * @return 带写使能高字的寄存器写值。
 */
#define PLL_POSTDIV1(x)                HIWORD_UPDATE(x, 14, 12)
/**
 * @brief 第一级后分频字段的读掩码，覆盖位 14 到 12。
 */
#define PLL_POSTDIV1_MASK              GENMASK(14, 12)
/**
 * @brief 第一级后分频字段的最低位的位号。
 */
#define PLL_POSTDIV1_SHIFT             12
/**
 * @brief 生成反馈分频比写值。
 *
 * 位段为 11 到 0，整数模式下 VCO 频率等于参考频率除以参考分频再乘该值。
 * @param x 反馈分频比。
 * @return 带写使能高字的寄存器写值。
 */
#define PLL_FBDIV(x)                   HIWORD_UPDATE(x, 11, 0)
/**
 * @brief 反馈分频字段的读掩码，覆盖位 11 到 0。
 */
#define PLL_FBDIV_MASK                 GENMASK(11, 0)
/**
 * @brief 反馈分频字段的最低位的位号。
 */
#define PLL_FBDIV_SHIFT                0

/**
 * @brief 锁定状态位，位于第二组控制寄存器位 15，只读，1 表示已锁定。
 */
#define PLL_LOCK                       BIT(15)
/**
 * @brief 掉电控制写值：数据位 10 置 1，并带同位的写使能高字。
 *
 * 注意该宏同时包含高字写使能，只适合作写值，不能直接当读掩码使用。
 */
#define PLL_POWER_DOWN                 HIWORD_UPDATE(1, 10, 10)
/**
 * @brief 上电控制写值：数据位 10 清 0，并带同位的写使能高字。
 */
#define PLL_POWER_UP                   HIWORD_UPDATE(0, 10, 10)
/**
 * @brief 小数调制模式位的读掩码，对应第二组控制寄存器位 9。
 */
#define PLL_DSMPD_MASK                 BIT(9)
/**
 * @brief 小数调制模式位的位号。
 */
#define PLL_DSMPD_SHIFT                9
/**
 * @brief 生成小数调制模式写值。
 *
 * 写 1 表示整数模式，关闭小数调制；写 0 表示小数模式，启用第三组寄存器
 * 中的小数部分。
 * @param x 模式值，0 或 1。
 * @return 带写使能高字的寄存器写值。
 */
#define PLL_DSMPD(x)                   HIWORD_UPDATE(x, 9, 9)
/**
 * @brief 生成第二级后分频的写值。
 *
 * 位段为 8 到 6，与第一级后分频串联。
 * @param x 第二级后分频值。
 * @return 带写使能高字的寄存器写值。
 */
#define PLL_POSTDIV2(x)                HIWORD_UPDATE(x, 8, 6)
/**
 * @brief 第二级后分频字段的读掩码，覆盖位 8 到 6。
 */
#define PLL_POSTDIV2_MASK              GENMASK(8, 6)
/**
 * @brief 第二级后分频字段的最低位的位号。
 */
#define PLL_POSTDIV2_SHIFT             6
/**
 * @brief 生成参考时钟分频写值。
 *
 * 位段为 5 到 0，参考频率先除以该值再进入鉴相器。
 * @param x 参考分频值。
 * @return 带写使能高字的寄存器写值。
 */
#define PLL_REFDIV(x)                  HIWORD_UPDATE(x, 5, 0)
/**
 * @brief 参考分频字段的读掩码，覆盖位 5 到 0。
 */
#define PLL_REFDIV_MASK                GENMASK(5, 0)
/**
 * @brief 参考分频字段的最低位的位号。
 */
#define PLL_REFDIV_SHIFT               0

/**
 * @brief 第三组控制寄存器中的四相输出时钟掉电位，本文件未使用。
 */
#define PLL_FOUT_4PHASE_CLK_POWER_DOWN BIT(27)
/**
 * @brief 第三组控制寄存器中的 VCO 输出时钟掉电位，本文件未使用。
 */
#define PLL_FOUT_VCO_CLK_POWER_DOWN    BIT(26)
/**
 * @brief 第三组控制寄存器中的后分频输出掉电位，本文件未使用。
 */
#define PLL_FOUT_POST_DIV_POWER_DOWN   BIT(25)
/**
 * @brief 第三组控制寄存器中的小数调制器掉电位，本文件未使用。
 */
#define PLL_DAC_POWER_DOWN             BIT(24)
/**
 * @brief 生成小数部分写值。
 *
 * 位段为 23 到 0，表示小数模式下不足一个反馈分频步长的部分。
 * @param x 24 位小数部分。
 * @return 已对齐到低 24 位的寄存器值，不带写使能高字。
 */
#define PLL_FRAC(x)                    UPDATE(x, 23, 0)
/**
 * @brief 小数部分字段的读掩码，覆盖位 23 到 0。
 */
#define PLL_FRAC_MASK                  GENMASK(23, 0)
/**
 * @brief 小数部分字段的最低位的位号。
 */
#define PLL_FRAC_SHIFT                 0

/**
 * @brief 参考时钟频率下限，10 兆赫兹，低于该值直接拒绝取整。
 */
#define MIN_FREF_RATE                  10000000UL
/**
 * @brief 参考时钟频率上限，800 兆赫兹。
 */
#define MAX_FREF_RATE                  800000000UL
/**
 * @brief 参考分频之后频率的下限，1 兆赫兹，用于推导参考分频上限。
 */
#define MIN_FREFDIV_RATE               1000000UL
/**
 * @brief 参考分频之后频率的上限，40 兆赫兹，用于推导参考分频下限。
 */
#define MAX_FREFDIV_RATE               40000000UL
/**
 * @brief 压控振荡器频率下限，400 兆赫兹。
 */
#define MIN_FVCO_RATE                  400000000UL
/**
 * @brief 压控振荡器频率上限，1.6 吉赫兹。
 */
#define MAX_FVCO_RATE                  1600000000UL
/**
 * @brief 后分频输出频率下限，8 兆赫兹。
 */
#define MIN_FOUTPOSTDIV_RATE           8000000UL
/**
 * @brief 后分频输出频率上限，1.6 吉赫兹。
 */
#define MAX_FOUTPOSTDIV_RATE           1600000000UL

/**
 * @struct clock_regmap_pll
 * @brief regmap 型 PLL 的私有数据。
 *
 * 只记录 PLL 第一组控制寄存器的偏移，三组寄存器按固定步长连续排布。
 * - hw：内嵌的硬件时钟句柄，注册时交给时钟框架。
 * - dev：所属设备，仅用于调试与错误打印。
 * - regmap：CRU 寄存器映射。
 * - reg：第一组控制寄存器偏移，其余两组由它加 4、加 8 得到。
 */
struct clock_regmap_pll {
    struct clock_hw hw;
    struct device  *dev;
    struct regmap  *regmap;
    uint32_t        reg;
};

/**
 * @brief 由硬件时钟句柄反查外层 PLL。
 *
 * 以 hw 成员为锚点做 container_of，得到 clock_regmap_pll 指针。
 * @param _hw 内嵌的硬件时钟句柄。
 * @return 外层 clock_regmap_pll 指针。
 */
#define to_clock_regmap_pll(_hw) container_of(_hw, struct clock_regmap_pll, hw)

/**
 * @brief 按硬件当前配置重算 PLL 输出频率。
 *
 * 依次读出三组控制寄存器，按掩码与移位截出旁路、两级后分频、反馈分频、
 * 整数模式位、参考分频与小数部分。旁路有效时直接返回参考频率；否则先算
 * 「参考频率乘反馈分频再除以参考分频」得到 VCO 频率，整数模式关闭时再
 * 加上「参考频率乘小数部分除以参考分频后右移 24 位」的修正量，最后依次
 * 除以两级后分频得到输出频率。
 * @param hw PLL 的硬件时钟句柄。
 * @param prate 参考时钟频率，单位赫兹。
 * @return 重算得到的输出频率。
 * @note 三次寄存器读的返回值都没有检查，读失败时局部变量未初始化即参与
 * 换算；参考分频读回 0 时还会触发除零异常。
 * 属代码现状，本批仅登记不改。
 */
static uint64_t clock_regmap_pll_recalc_rate(struct clock_hw *hw, uint64_t prate)
{
    struct clock_regmap_pll *pll = to_clock_regmap_pll(hw);
    uint32_t                 postdiv1, fbdiv, dsmpd, postdiv2, refdiv, frac, bypass;
    uint32_t                 con0, con1, con2;
    uint64_t                 foutvco, foutpostdiv;

    regmap_read(pll->regmap, pll->reg + PLLCON_OFFSET(0), &con0);
    regmap_read(pll->regmap, pll->reg + PLLCON_OFFSET(1), &con1);
    regmap_read(pll->regmap, pll->reg + PLLCON_OFFSET(2), &con2);

    bypass   = (con0 & PLL_BYPASS_MASK) >> PLL_BYPASS_SHIFT;
    postdiv1 = (con0 & PLL_POSTDIV1_MASK) >> PLL_POSTDIV1_SHIFT;
    fbdiv    = (con0 & PLL_FBDIV_MASK) >> PLL_FBDIV_SHIFT;
    dsmpd    = (con1 & PLL_DSMPD_MASK) >> PLL_DSMPD_SHIFT;
    postdiv2 = (con1 & PLL_POSTDIV2_MASK) >> PLL_POSTDIV2_SHIFT;
    refdiv   = (con1 & PLL_REFDIV_MASK) >> PLL_REFDIV_SHIFT;
    frac     = (con2 & PLL_FRAC_MASK) >> PLL_FRAC_SHIFT;

    if (bypass) {
        return prate;
    }

    foutvco = prate * fbdiv;
    do_div(foutvco, refdiv);

    if (!dsmpd) {
        uint64_t frac_rate = prate * frac;

        do_div(frac_rate, refdiv);
        foutvco += frac_rate >> 24;
    }

    foutpostdiv = foutvco;
    do_div(foutpostdiv, postdiv1);
    do_div(foutpostdiv, postdiv2);

    return foutpostdiv;
}

/**
 * @brief 为一对参考频率与目标频率求解 PLL 全部分频参数。
 *
 * 先校验参考频率与目标频率是否落在芯片允许的区间，不满足返回 -EINVAL；
 * 两者相等时置旁路标志并直接返回参考频率。随后由频率约束推导参考分频的
 * 上下限并把上限压到 64，目标频率低于 VCO 下限时先选一对后分频把目标
 * 抬进 VCO 区间。接着在参考分频范围内枚举能整除参考频率的取值，算出
 * 反馈分频比并限制在 10 到 1600，再求小数部分：不足一步长的部分乘以参考
 * 分频并左移 24 位后除以参考频率，得到 24 位定点小数，同时关闭整数模式。
 * 最后按整数或小数公式复算 VCO 与输出频率，并通过非空指针回填各参数。
 * @param fin 参考时钟频率。
 * @param fout 目标输出频率。
 * @param refdiv 输出参考分频值，可为 NULL。
 * @param fbdiv 输出反馈分频值，可为 NULL。
 * @param postdiv1 输出第一级后分频值，可为 NULL。
 * @param postdiv2 输出第二级后分频值，可为 NULL。
 * @param frac 输出 24 位小数部分，可为 NULL。
 * @param dsmpd 输出整数模式标志，可为 NULL。
 * @param bypass 输出旁路标志，可为 NULL。
 * @return 成功返回按参数复算出的输出频率，输入越界返回 -EINVAL。
 * @note 参考分频枚举结束时若没有任何取值能整除参考频率，函数仍以成功
 * 返回，此时回填的是越界的参考分频与 0 反馈分频。
 * 属代码现状，本批仅登记不改。
 */
static long clock_pll_round_rate(
    uint64_t fin, uint64_t fout, uint8_t *refdiv, uint16_t *fbdiv, uint8_t *postdiv1, uint8_t *postdiv2, uint32_t *frac, uint8_t *dsmpd,
    uint8_t *bypass)
{
    uint8_t  min_refdiv, max_refdiv, postdiv;
    uint8_t  _dsmpd = 1, _postdiv1 = 0, _postdiv2 = 0, _refdiv = 0;
    uint16_t _fbdiv = 0;
    uint32_t _frac  = 0;
    uint64_t foutvco, foutpostdiv;

    /*
     * FREF : 10MHz ~ 800MHz
     * FREFDIV : 1MHz ~ 40MHz
     * FOUTVCO : 400MHz ~ 1.6GHz
     * FOUTPOSTDIV : 8MHz ~ 1.6GHz
     */
    if (fin < MIN_FREF_RATE || fin > MAX_FREF_RATE) {
        return -EINVAL;
    }

    if (fout < MIN_FOUTPOSTDIV_RATE || fout > MAX_FOUTPOSTDIV_RATE) {
        return -EINVAL;
    }

    if (fin == fout) {
        if (bypass) {
            *bypass = true;
        }

        return fin;
    }

    min_refdiv = DIV_ROUND_UP(fin, MAX_FREFDIV_RATE);
    max_refdiv = fin / MIN_FREFDIV_RATE;

    if (max_refdiv > 64) {
        max_refdiv = 64;
    }

    if (fout < MIN_FVCO_RATE) {
        postdiv = DIV_ROUND_UP_ULL(MIN_FVCO_RATE, fout);

        for (_postdiv2 = 1; _postdiv2 < 8; _postdiv2++) {
            if (postdiv % _postdiv2) {
                continue;
            }

            _postdiv1 = postdiv / _postdiv2;

            if (_postdiv1 > 0 && _postdiv1 < 8) {
                break;
            }
        }

        fout *= _postdiv1 * _postdiv2;
    } else {
        _postdiv1 = 1;
        _postdiv2 = 1;
    }

    for (_refdiv = min_refdiv; _refdiv <= max_refdiv; _refdiv++) {
        uint64_t tmp, frac_rate;

        if (fin % _refdiv) {
            continue;
        }

        tmp = (uint64_t)fout * _refdiv;
        do_div(tmp, fin);
        _fbdiv = tmp;

        if (_fbdiv < 10 || _fbdiv > 1600) {
            continue;
        }

        tmp = (uint64_t)_fbdiv * fin;
        do_div(tmp, _refdiv);

        if (fout < MIN_FVCO_RATE || fout > MAX_FVCO_RATE) {
            continue;
        }

        frac_rate = fout - tmp;

        if (frac_rate) {
            tmp = (uint64_t)frac_rate * _refdiv;
            tmp <<= 24;
            do_div(tmp, fin);
            _frac  = tmp;
            _dsmpd = 0;
        }

        break;
    }

    /*
     * If DSMPD = 1 (DSM is disabled, "integer mode")
     * FOUTVCO = FREF / REFDIV * FBDIV
     * FOUTPOSTDIV = FOUTVCO / POSTDIV1 / POSTDIV2
     *
     * If DSMPD = 0 (DSM is enabled, "fractional mode")
     * FOUTVCO = FREF / REFDIV * (FBDIV + FRAC / 2^24)
     * FOUTPOSTDIV = FOUTVCO / POSTDIV1 / POSTDIV2
     */
    foutvco = fin * _fbdiv;
    do_div(foutvco, _refdiv);

    if (!_dsmpd) {
        uint64_t frac_rate = fin * _frac;

        do_div(frac_rate, _refdiv);
        foutvco += frac_rate >> 24;
    }

    foutpostdiv = foutvco;
    do_div(foutpostdiv, _postdiv1);
    do_div(foutpostdiv, _postdiv2);

    if (refdiv) {
        *refdiv = _refdiv;
    }

    if (fbdiv) {
        *fbdiv = _fbdiv;
    }

    if (postdiv1) {
        *postdiv1 = _postdiv1;
    }

    if (postdiv2) {
        *postdiv2 = _postdiv2;
    }

    if (frac) {
        *frac = _frac;
    }

    if (dsmpd) {
        *dsmpd = _dsmpd;
    }

    if (bypass) {
        *bypass = false;
    }

    return (uint64_t)foutpostdiv;
}

/**
 * @brief 时钟框架取整回调，只关心频率不关心分频参数。
 *
 * 以 prate 指向的父频率为参考调用参数求解函数，各分频参数指针传 NULL，
 * 表示不需要回填，随后打印调试信息。
 * @param hw PLL 的硬件时钟句柄。
 * @param drate 目标输出频率。
 * @param prate 输入参考频率，本回调不修改它。
 * @return 取整后可达的输出频率，或 -EINVAL。
 */
static long clock_regmap_pll_round_rate(struct clock_hw *hw, uint64_t drate, uint64_t *prate)
{
    struct clock_regmap_pll *pll = to_clock_regmap_pll(hw);
    long                     rate;

    rate = clock_pll_round_rate(*prate, drate, NULL, NULL, NULL, NULL, NULL, NULL, NULL);

    dev_dbg(pll->dev, "%s: prate=%ld, drate=%ld, rate=%ld\n", clock_hw_get_name(hw), *prate, drate, rate);

    return rate;
}

/**
 * @brief 求解分频参数并写入三组控制寄存器。
 *
 * 先调用参数求解函数拿到参考分频、反馈分频、两级后分频、小数部分、
 * 整数模式与旁路标志，返回负值就原样上报。旁路时只写第一组寄存器的
 * 旁路位；否则第一组写旁路 0、第一级后分频与反馈分频，第二组写整数模式、
 * 第二级后分频与参考分频，第三组整字写入小数部分，该组位 27 到 24 的输出
 * 掉电位因此被一并清 0，每步之后打印调试信息。三次写操作的返回值都未检查。
 * @param hw PLL 的硬件时钟句柄。
 * @param drate 目标输出频率。
 * @param prate 参考时钟频率。
 * @return 成功返回 0，参数求解失败时返回其负错误码。
 */
static int clock_regmap_pll_set_rate(struct clock_hw *hw, uint64_t drate, uint64_t prate)
{
    struct clock_regmap_pll *pll = to_clock_regmap_pll(hw);
    uint8_t                  refdiv, postdiv1, postdiv2, dsmpd, bypass;
    uint16_t                 fbdiv;
    uint32_t                 frac;
    long                     rate;

    rate = clock_pll_round_rate(prate, drate, &refdiv, &fbdiv, &postdiv1, &postdiv2, &frac, &dsmpd, &bypass);

    if (rate < 0) {
        return rate;
    }

    dev_dbg(pll->dev, "%s: rate=%ld, bypass=%d\n", clock_hw_get_name(hw), drate, bypass);

    if (bypass) {
        regmap_write(pll->regmap, pll->reg + PLLCON_OFFSET(0), PLL_BYPASS(1));
    } else {
        regmap_write(pll->regmap, pll->reg + PLLCON_OFFSET(0), PLL_BYPASS(0) | PLL_POSTDIV1(postdiv1) | PLL_FBDIV(fbdiv));
        regmap_write(pll->regmap, pll->reg + PLLCON_OFFSET(1), PLL_DSMPD(dsmpd) | PLL_POSTDIV2(postdiv2) | PLL_REFDIV(refdiv));
        regmap_write(pll->regmap, pll->reg + PLLCON_OFFSET(2), PLL_FRAC(frac));

        dev_dbg(pll->dev, "refdiv=%d, fbdiv=%d, frac=%d\n", refdiv, fbdiv, frac);
        dev_dbg(pll->dev, "postdiv1=%d, postdiv2=%d\n", postdiv1, postdiv2);
    }

    return 0;
}

/**
 * @brief 给 PLL 上电并等待锁定。
 *
 * 先向第二组寄存器写掉电位 0 完成上电，再以 50 微秒为间隔、最多 50000
 * 微秒轮询锁定状态位；超时只打印错误日志，函数仍返回成功。
 * @param hw PLL 的硬件时钟句柄。
 * @return 恒返回 0。
 * @note 锁定轮询失败的错误码被丢弃，PLL 未锁定时上层仍会认为上电成功。
 * 属代码现状，本批仅登记不改。
 */
static int clock_regmap_pll_prepare(struct clock_hw *hw)
{
    struct clock_regmap_pll *pll = to_clock_regmap_pll(hw);
    uint32_t                 v;
    int                      ret;

    regmap_write(pll->regmap, pll->reg + PLLCON_OFFSET(1), PLL_POWER_UP);

    ret = regmap_read_poll_timeout(pll->regmap, pll->reg + PLLCON_OFFSET(1), v, v & PLL_LOCK, 50, 50000);

    if (ret) {
        dev_err(pll->dev, "%s is not lock\n", clock_hw_get_name(hw));
    }

    return 0;
}

/**
 * @brief 给 PLL 掉电。
 *
 * 向第二组寄存器写掉电位 1，写操作的返回值未检查。
 * @param hw PLL 的硬件时钟句柄。
 */
static void clock_regmap_pll_unprepare(struct clock_hw *hw)
{
    struct clock_regmap_pll *pll = to_clock_regmap_pll(hw);

    regmap_write(pll->regmap, pll->reg + PLLCON_OFFSET(1), PLL_POWER_DOWN);
}

/**
 * @brief 查询 PLL 是否已上电。
 *
 * 读出第二组控制寄存器，若掉电位为 0 则返回 1，表示已上电。
 * @param hw PLL 的硬件时钟句柄。
 * @return 掉电位为 0 时返回 1，否则返回 0。
 * @note 判断时把带高字写使能的掉电宏当作纯读掩码使用，只有寄存器高 16 位
 * 读回为 0 时结论才正确。属代码现状，本批仅登记不改。
 */
static int clock_regmap_pll_is_prepared(struct clock_hw *hw)
{
    struct clock_regmap_pll *pll = to_clock_regmap_pll(hw);
    uint32_t                 con1;

    regmap_read(pll->regmap, pll->reg + PLLCON_OFFSET(1), &con1);

    return !(con1 & PLL_POWER_DOWN);
}

/**
 * @brief 注册阶段的初始化，把 PLL 置为旁路。
 *
 * 向第一组寄存器写旁路位 1，使输出先直通参考时钟，等设频时再切换。
 * @param hw PLL 的硬件时钟句柄。
 */
static void clock_regmap_pll_init(struct clock_hw *hw)
{
    struct clock_regmap_pll *pll = to_clock_regmap_pll(hw);

    regmap_write(pll->regmap, pll->reg + PLLCON_OFFSET(0), PLL_BYPASS(1));
}

/**
 * @brief PLL 操作集，覆盖重算频率、取整、设频、上下电与初始化回调。
 *
 * 该表为文件内静态常量，不经导出符号对外可见。
 */
static const struct clock_ops clock_regmap_pll_ops = {
    .recalc_rate = clock_regmap_pll_recalc_rate,
    .round_rate  = clock_regmap_pll_round_rate,
    .set_rate    = clock_regmap_pll_set_rate,
    .prepare     = clock_regmap_pll_prepare,
    .unprepare   = clock_regmap_pll_unprepare,
    .is_prepared = clock_regmap_pll_is_prepared,
    .init        = clock_regmap_pll_init,
};

/**
 * @brief 注册一个 regmap 型 PLL 时钟。
 *
 * 用 devm_kzalloc 分配私有数据，填写栈上的初始化结构并记录设备、regmap
 * 与第一组控制寄存器偏移；寄存器在注册调用内被复制，返回后不再解引用
 * 该栈结构，内存随设备解绑自动释放。
 * @param dev 所属设备，同时作为托管内存的归属者。
 * @param name 时钟名。
 * @param parent_name 参考时钟名，为 NULL 时不设置父时钟。
 * @param regmap CRU 寄存器映射。
 * @param reg 第一组控制寄存器偏移。
 * @param flags 时钟框架标志。
 * @return 成功返回时钟句柄，内存分配失败返回 -ENOMEM 编码的错误指针。
 */
struct clk *devm_clock_regmap_register_pll(
    struct device *dev, const char *name, const char *parent_name, struct regmap *regmap, uint32_t reg, uint64_t flags)
{
    struct clock_regmap_pll *pll;
    struct clock_init_data   init;

    pll = devm_kzalloc(dev, sizeof(*pll), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!pll) {
        return ERR_PTR(-ENOMEM);
    }

    init.name         = name;
    init.ops          = &clock_regmap_pll_ops;
    init.flags        = flags;
    init.parent_names = (parent_name ? &parent_name : NULL);
    init.num_parents  = (parent_name ? 1 : 0);

    pll->dev          = dev;
    pll->regmap       = regmap;
    pll->reg          = reg;
    pll->hw.init      = &init;

    return devm_clock_register(dev, &pll->hw);
}

EXPORT_SYMBOL_GPL(devm_clock_regmap_register_pll);
