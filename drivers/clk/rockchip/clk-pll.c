/**
 * @file drivers/clk/rockchip/clk-pll.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2014 MundoReader S.L.
 * Author: Heiko Stuebner <heiko@sntech.de>
 *
 * Copyright (c) 2015 Rockchip Electronics Co. Ltd.
 * Author: Xing Zheng <zhengxing@rock-chips.com>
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
 * @file clk-pll.c
 * @brief Rockchip CRU 通用 PLL 时钟驱动。
 *
 * 实现 RK3036、RK3066、RK3328、RK3366、RK3399 等 SoC 的 PLL 时钟注册、
 * 频率重算、倍频参数配置、锁定等待以及 boost 调频辅助逻辑。PLL 输出经
 * 三选一 mux（慢速 24MHz、PLL 本体、32kHz）接入时钟树，倍频参数通过
 * CRU 寄存器写入，锁定状态则从 GRF 或 PLL 自身状态位轮询。
 */
#include <asm/div64.h>
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gcd.h>
#include <linux/io.h>
#include <linux/list.h>
#include <linux/mfd/syscon.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include "clk.h"

/**
 * @brief PLL 输出模式 mux 的取值与掩码定义。
 *
 * - PLL_MODE_MASK：模式选择位宽，两位。
 * - PLL_MODE_SLOW：选择 24MHz 慢速时钟。
 * - PLL_MODE_NORM：选择 PLL 倍频输出。
 * - PLL_MODE_DEEP：选择深度慢速模式。
 * - PLL_RK3328_MODE_MASK：RK3328 只有一位模式选择，单独使用。
 */
#define PLL_MODE_MASK        0x3
#define PLL_MODE_SLOW        0x0
#define PLL_MODE_NORM        0x1
#define PLL_MODE_DEEP        0x2
#define PLL_RK3328_MODE_MASK 0x1

/**
 * @struct rockchip_clock_pll
 * @brief Rockchip PLL 时钟的私有描述结构。
 *
 * 内嵌通用时钟对象，并额外保存 PLL 类型、寄存器基址、锁定状态位置、
 * 倍频参数表以及 boost 调频所需的 syscon 句柄与阈值。
 *
 * - hw：通用时钟对象，注册时交给时钟框架。
 * - pll_mux：位于 PLL 输出之上的三选一模式 mux。
 * - pll_mux_ops：mux 操作集，默认指向 clock_mux_ops。
 * - clock_nb：预留的时钟通知块。
 * - reg_base：PLL 控制寄存器窗口基址，已叠加 con_offset。
 * - lock_offset：GRF 中锁定状态寄存器的偏移。
 * - lock_shift：锁定状态位在寄存器中的位号。
 * - type：PLL 硬件类型，决定寄存器位段与操作集。
 * - flags：PLL 标志，含 ROCKCHIP_PLL_SYNC_RATE 等。
 * - rate_table：倍频参数表副本，由 kmemdup 分配。
 * - rate_count：倍频参数表条目数，以 rate 为 0 的条目终止。
 * - sel：自适应调频时选中的档位索引。
 * - scaling：自适应调频缓存的目标频率，非 0 时重算直接返回它。
 * - lock：指向 CRU 全局自旋锁。
 * - ctx：所属时钟提供者上下文。
 * - boost_enabled：boost 调频是否已使能。
 * - boost_backup_pll_usage：备份 PLL 的用途编码。
 * - boost_backup_pll_rate：最近一次记录的备份 PLL 频率。
 * - boost_low_rate：boost 低频阈值对应的频率。
 * - boost_high_rate：boost 高频阈值对应的频率。
 * - boost：boost 模块的 syscon regmap。
 * - debug_node：调试文件系统链表节点，仅在 CONFIG_DEBUG_FS 下存在。
 */
struct rockchip_clock_pll {
    struct clock_hw hw;

    struct clock_mux        pll_mux;
    const struct clock_ops *pll_mux_ops;

    struct notifier_block clock_nb;

    void __iomem                         *reg_base;
    int                                   lock_offset;
    uint32_t                              lock_shift;
    enum rockchip_pll_type                type;
    uint8_t                               flags;
    const struct rockchip_pll_rate_table *rate_table;
    uint32_t                              rate_count;
    int                                   sel;
    uint64_t                              scaling;
    spinlock_t                           *lock;

    struct rockchip_clock_provider *ctx;

    bool           boost_enabled;
    uint32_t       boost_backup_pll_usage;
    uint64_t       boost_backup_pll_rate;
    uint64_t       boost_low_rate;
    uint64_t       boost_high_rate;
    struct regmap *boost;
#ifdef CONFIG_DEBUG_FS
    struct hlist_node debug_node;
#endif
};

/**
 * @brief 由内嵌的通用时钟对象反推 PLL 私有结构。
 * @param[in] _hw 指向 clock_hw 成员的指针。
 * @return 指向所属 rockchip_clock_pll 的指针。
 */
#define to_rockchip_clock_pll(_hw)   container_of(_hw, struct rockchip_clock_pll, hw)
/**
 * @brief 由通知块反推 PLL 私有结构。
 * @param[in] nb 指向 clock_nb 成员的指针。
 * @return 指向所属 rockchip_clock_pll 的指针。
 */
#define to_rockchip_clock_pll_nb(nb) container_of(nb, struct rockchip_clock_pll, clock_nb)

/**
 * @brief 前向声明 RK3366 PLL 参数读取函数。
 */
static void rockchip_rk3366_pll_get_params(struct rockchip_clock_pll *pll, struct rockchip_pll_rate_table *rate);
/**
 * @brief 前向声明 RK3366 PLL 参数写入函数。
 */
static int  rockchip_rk3366_pll_set_params(struct rockchip_clock_pll *pll, const struct rockchip_pll_rate_table *rate);
/**
 * @brief 前向声明 boost 低频模式关闭函数。
 */
static void rockchip_boost_disable_low(struct rockchip_clock_pll *pll);

/**
 * @brief 频率换算常量。
 *
 * - MHZ：一兆赫兹对应的赫兹数。
 * - KHZ：一千赫兹对应的赫兹数。
 */
#define MHZ              (1000UL * 1000UL)
#define KHZ              (1000UL)

/**
 * @brief RK3066 自动参数搜索使用的频率与分频系数约束。
 *
 * 这些常量限定参考时钟、VCO 与输出频率的合法区间，以及各分频系数的
 * 最大值，供自动搜索时逐项过滤候选组合。
 *
 * - PLL_FREF_MIN：参考时钟下限，269kHz。
 * - PLL_FREF_MAX：参考时钟上限，2200MHz。
 * - PLL_FVCO_MIN：VCO 频率下限，440MHz。
 * - PLL_FVCO_MAX：VCO 频率上限，2200MHz。
 * - PLL_FOUT_MIN：输出频率下限，27.5MHz。
 * - PLL_FOUT_MAX：输出频率上限，2200MHz。
 * - PLL_NF_MAX：反馈分频 nf 上限，4096。
 * - PLL_NR_MAX：参考分频 nr 上限，64。
 * - PLL_NO_MAX：输出分频 no 上限，16。
 */
#define PLL_FREF_MIN     (269 * KHZ)
#define PLL_FREF_MAX     (2200 * MHZ)

#define PLL_FVCO_MIN     (440 * MHZ)
#define PLL_FVCO_MAX     (2200 * MHZ)

#define PLL_FOUT_MIN     (27500 * KHZ)
#define PLL_FOUT_MAX     (2200 * MHZ)

#define PLL_NF_MAX       (4096)
#define PLL_NR_MAX       (64)
#define PLL_NO_MAX       (16)

/**
 * @brief RK3036、RK3366、RK3399 自动参数搜索使用的 VCO 频率范围。
 *
 * - MIN_FOUTVCO_FREQ：VCO 频率下限，800MHz。
 * - MAX_FOUTVCO_FREQ：VCO 频率上限，2000MHz。
 *
 * 输出分频搜索会把目标频率抬升到该区间内，以保证 PLL 稳定工作。
 */
#define MIN_FOUTVCO_FREQ (800 * MHZ)
#define MAX_FOUTVCO_FREQ (2000 * MHZ)

/**
 * @brief 自动推导倍频参数时复用的全局参数表。
 *
 * 每次自动计算都会覆盖其内容，返回的指针不能被长期缓存。
 */
static struct rockchip_pll_rate_table auto_table;
#ifdef CONFIG_DEBUG_FS
/**
 * @brief boost 调试文件系统使用的全局链表与互斥锁。
 *
 * - clock_boost_list：已使能 boost 的 PLL 调试节点链表。
 * - clock_boost_lock：保护该链表的互斥锁。
 */
static HLIST_HEAD(clock_boost_list);
static DEFINE_MUTEX(clock_boost_lock);
#endif

/**
 * @brief 设置 PLL 自适应调频的目标档位。
 *
 * 取出传入时钟的父时钟，再通过 __clock_get_hw 得到父时钟对应的 PLL
 * 私有结构，把档位索引记录到 sel 字段；后续 recalc 会结合 scaling
 * 返回缓存的目标频率。
 *
 * @param[in] clk PLL 模式 mux 时钟。
 * @param[in] sel 倍频参数表中的档位索引。
 * @return 成功返回 0，父时钟或 PLL 无效时返回 -EINVAL。
 */
int rockchip_pll_clock_adaptive_scaling(struct clk *clk, int sel)
{
    struct clk                *parent = clock_get_parent(clk);
    struct rockchip_clock_pll *pll;

    if (IS_ERR_OR_NULL(parent)) {
        return -EINVAL;
    }

    pll = to_rockchip_clock_pll(__clock_get_hw(parent));

    if (!pll) {
        return -EINVAL;
    }

    pll->sel = sel;

    return 0;
}

/**
 * @brief 把目标频率映射为倍频参数表的档位索引。
 *
 * 遍历 PLL 的倍频参数表，返回第一个表项频率不高于请求频率的下标；
 * 表项按频率从高到低排列，因此结果代表可覆盖该请求的最高档位。
 *
 * @param[in] clk PLL 模式 mux 时钟。
 * @param[in] rate 请求的目标频率，单位 Hz。
 * @return 成功返回档位下标，无匹配或父时钟无效时返回 -EINVAL。
 */
int rockchip_pll_clock_rate_to_scale(struct clk *clk, uint64_t rate)
{
    const struct rockchip_pll_rate_table *rate_table;
    struct clk                           *parent = clock_get_parent(clk);
    struct rockchip_clock_pll            *pll;
    uint32_t                              i;

    if (IS_ERR_OR_NULL(parent)) {
        return -EINVAL;
    }

    pll = to_rockchip_clock_pll(__clock_get_hw(parent));

    if (!pll) {
        return -EINVAL;
    }

    rate_table = pll->rate_table;

    for (i = 0; i < pll->rate_count; i++) {
        if (rate >= rate_table[i].rate) {
            return i;
        }
    }

    return -EINVAL;
}

/**
 * @brief 把倍频参数表档位索引换算为频率。
 *
 * @param[in] clk PLL 模式 mux 时钟。
 * @param[in] scale 档位索引。
 * @return 对应档位的频率，越界或父时钟无效时返回 -EINVAL。
 */
int rockchip_pll_clock_scale_to_rate(struct clk *clk, uint32_t scale)
{
    const struct rockchip_pll_rate_table *rate_table;
    struct clk                           *parent = clock_get_parent(clk);
    struct rockchip_clock_pll            *pll;
    uint32_t                              i;

    if (IS_ERR_OR_NULL(parent)) {
        return -EINVAL;
    }

    pll = to_rockchip_clock_pll(__clock_get_hw(parent));

    if (!pll) {
        return -EINVAL;
    }

    rate_table = pll->rate_table;

    for (i = 0; i < pll->rate_count; i++) {
        if (i == scale) {
            return rate_table[i].rate;
        }
    }

    return -EINVAL;
}

/**
 * @brief 获取自动计算参数使用的全局参数表。
 *
 * @return 指向静态 auto_table 的指针；该表全局共享，内容会被后续调用覆盖。
 */
static struct rockchip_pll_rate_table *rk_pll_rate_table_get(void)
{
    return &auto_table;
}

/**
 * @brief 为自动倍频参数计算选择输出分频。
 *
 * 目标频率低于 800MHz 时，暴力搜索 1 到 7 的 postdiv1 与 postdiv2，
 * 使 fout_hz 乘以两个分频后落入 800MHz 到 2000MHz 的 VCO 范围；
 * 目标频率本身已不低于 800MHz 时直接把两个分频置 1，VCO 等于目标频率。
 *
 * @param[in] fout_hz 目标输出频率，单位 Hz。
 * @param[out] postdiv1 一级输出分频。
 * @param[out] postdiv2 二级输出分频。
 * @param[out] foutvco 计算出的 VCO 频率。
 * @return 恒返回 0。
 * @note 搜索失败时只打印错误并返回 0，foutvco 未被赋值且分频停在 7 和 7，
 *       调用方无法区分成功与失败，属代码现状，本批仅登记不改。
 */
static int rockchip_pll_clock_set_postdiv(uint64_t fout_hz, uint32_t *postdiv1, uint32_t *postdiv2, uint32_t *foutvco)
{
    uint64_t freq;

    if (fout_hz < MIN_FOUTVCO_FREQ) {
        for (*postdiv1 = 1; *postdiv1 <= 7; (*postdiv1)++) {
            for (*postdiv2 = 1; *postdiv2 <= 7; (*postdiv2)++) {
                freq = fout_hz * (*postdiv1) * (*postdiv2);

                if (freq >= MIN_FOUTVCO_FREQ && freq <= MAX_FOUTVCO_FREQ) {
                    *foutvco = freq;
                    return 0;
                }
            }
        }

        pr_err("CANNOT FIND postdiv1/2 to make fout in range from 800M to 2000M,fout = %lu\n", fout_hz);
    } else {
        *postdiv1 = 1;
        *postdiv2 = 1;
    }

    return 0;
}

/**
 * @brief 按目标频率自动推导 RK3036 型 PLL 的倍频参数。
 *
 * 先调用 set_postdiv 得到输出分频与 VCO 频率，再分两种情形：
 * 输入输出都是整 MHz 时用最大公约数直接求 refdiv 与 fbdiv；
 * 否则按 MHz 截断求整数部分，并用 foutvco 对 MHz 的余数左移 24 位，
 * 再除以 fin 与 refdiv 的商得到小数 frac，frac 非 0 时把 dsmpd 置 0。
 * 结果写入全局 auto_table 并返回其地址。
 *
 * @param[in] pll PLL 私有结构，本函数未使用。
 * @param[in] fin_hz 输入参考时钟频率，单位 Hz。
 * @param[in] fout_hz 目标输出频率，单位 Hz。
 * @return 成功返回全局参数表指针，输入为 0 或输入输出相等时返回 NULL。
 * @note 未检查 set_postdiv 的结果，搜索失败时仍以目标频率本身作为 VCO
 *       继续计算，得到错误参数，属代码现状，本批仅登记不改。
 */
static struct rockchip_pll_rate_table *rockchip_pll_clock_set_by_auto(struct rockchip_clock_pll *pll, uint64_t fin_hz, uint64_t fout_hz)
{
    struct rockchip_pll_rate_table *rate_table = rk_pll_rate_table_get();
    /* FIXME set postdiv1/2 always 1*/
    uint32_t                        foutvco    = fout_hz;
    uint64_t                        fin_64, frac_64;
    uint32_t                        f_frac, postdiv1, postdiv2;
    uint64_t                        clock_gcd = 0;

    if (fin_hz == 0 || fout_hz == 0 || fout_hz == fin_hz) {
        return NULL;
    }

    rockchip_pll_clock_set_postdiv(fout_hz, &postdiv1, &postdiv2, &foutvco);
    rate_table->postdiv1 = postdiv1;
    rate_table->postdiv2 = postdiv2;
    rate_table->dsmpd    = 1;

    if (fin_hz / MHZ * MHZ == fin_hz && fout_hz / MHZ * MHZ == fout_hz) {
        fin_hz /= MHZ;
        foutvco /= MHZ;
        clock_gcd          = gcd(fin_hz, foutvco);
        rate_table->refdiv = fin_hz / clock_gcd;
        rate_table->fbdiv  = foutvco / clock_gcd;

        rate_table->frac   = 0;

        pr_debug(
            "fin = %lu, fout = %lu, clock_gcd = %lu, refdiv = %u, fbdiv = %u, postdiv1 = %u, postdiv2 = %u, frac = %u\n", fin_hz, fout_hz, clock_gcd,
            rate_table->refdiv, rate_table->fbdiv, rate_table->postdiv1, rate_table->postdiv2, rate_table->frac);
    } else {
        pr_debug(
            "frac div running, fin_hz = %lu, fout_hz = %lu, fin_INT_mhz = %lu, fout_INT_mhz = %lu\n", fin_hz, fout_hz, fin_hz / MHZ * MHZ,
            fout_hz / MHZ * MHZ);
        pr_debug("frac get postdiv1 = %u,  postdiv2 = %u, foutvco = %u\n", rate_table->postdiv1, rate_table->postdiv2, foutvco);
        clock_gcd          = gcd(fin_hz / MHZ, foutvco / MHZ);
        rate_table->refdiv = fin_hz / MHZ / clock_gcd;
        rate_table->fbdiv  = foutvco / MHZ / clock_gcd;
        pr_debug("frac get refdiv = %u,  fbdiv = %u\n", rate_table->refdiv, rate_table->fbdiv);

        rate_table->frac = 0;

        f_frac           = (foutvco % MHZ);
        fin_64           = fin_hz;
        do_div(fin_64, (uint64_t)rate_table->refdiv);
        frac_64 = (uint64_t)f_frac << 24;
        do_div(frac_64, fin_64);
        rate_table->frac = (uint32_t)frac_64;

        if (rate_table->frac > 0) {
            rate_table->dsmpd = 0;
        }

        pr_debug("frac = %x\n", rate_table->frac);
    }

    return rate_table;
}

/**
 * @brief 按目标频率自动搜索 RK3066 型 PLL 的参数组合。
 *
 * 以 fin 与 fout 的最大公约数把频率比化为 numerator 与 denominator，
 * 再枚举整数倍 n，使 nf 与 n 倍分母分别不超过 NF 与 NO 乘 NR 的上限；
 * 内层枚举输出分频 no（只取 1 或偶数），要求分母能被 no 整除、
 * nr 不超过 NR 上限，并依次校验参考频率、VCO 频率与输出频率范围。
 * 在所有可行组合中优先选择 no 最大、no 相同时 nr 最小的组合。
 *
 * @param[in] pll PLL 私有结构，本函数未使用。
 * @param[in] fin_hz 输入参考时钟频率，单位 Hz。
 * @param[in] fout_hz 目标输出频率，单位 Hz。
 * @return 成功返回全局参数表指针，无可行组合或输入非法时返回 NULL。
 */
static struct rockchip_pll_rate_table *rockchip_rk3066_pll_clock_set_by_auto(struct rockchip_clock_pll *pll, uint64_t fin_hz, uint64_t fout_hz)
{
    struct rockchip_pll_rate_table *rate_table = rk_pll_rate_table_get();
    uint32_t                        nr, nf, no, nonr;
    uint32_t                        nr_out, nf_out, no_out;
    uint32_t                        n;
    uint32_t                        numerator, denominator;
    uint64_t                        fref, fvco, fout;
    uint64_t                        clock_gcd = 0;

    nr_out                                    = PLL_NR_MAX + 1;
    no_out                                    = 0;
    nf_out                                    = 0;

    if (fin_hz == 0 || fout_hz == 0 || fout_hz == fin_hz) {
        return NULL;
    }

    clock_gcd   = gcd(fin_hz, fout_hz);

    numerator   = fout_hz / clock_gcd;
    denominator = fin_hz / clock_gcd;

    for (n = 1;; n++) {
        nf   = numerator * n;
        nonr = denominator * n;

        if (nf > PLL_NF_MAX || nonr > (PLL_NO_MAX * PLL_NR_MAX)) {
            break;
        }

        for (no = 1; no <= PLL_NO_MAX; no++) {
            if (!(no == 1 || !(no % 2))) {
                continue;
            }

            if (nonr % no) {
                continue;
            }

            nr = nonr / no;

            if (nr > PLL_NR_MAX) {
                continue;
            }

            fref = fin_hz / nr;

            if (fref < PLL_FREF_MIN || fref > PLL_FREF_MAX) {
                continue;
            }

            fvco = fref * nf;

            if (fvco < PLL_FVCO_MIN || fvco > PLL_FVCO_MAX) {
                continue;
            }

            fout = fvco / no;

            if (fout < PLL_FOUT_MIN || fout > PLL_FOUT_MAX) {
                continue;
            }

            /* select the best from all available PLL settings */
            if ((no > no_out) || ((no == no_out) && (nr < nr_out))) {
                nr_out = nr;
                nf_out = nf;
                no_out = no;
            }
        }
    }

    /* output the best PLL setting */
    if ((nr_out <= PLL_NR_MAX) && (no_out > 0)) {
        rate_table->nr = nr_out;
        rate_table->nf = nf_out;
        rate_table->no = no_out;
    } else {
        return NULL;
    }

    return rate_table;
}

/**
 * @brief 查找或生成目标频率对应的倍频参数。
 *
 * 先在倍频参数表中精确匹配频率：命中且下标小于自适应档位 sel 时，
 * 把请求频率记入 scaling 并返回 sel 档参数，否则清空 scaling 返回命中项。
 * 表中没有精确匹配时清空 scaling，并按 PLL 类型以 24MHz 输入自动推导参数。
 *
 * @param[in] pll PLL 私有结构。
 * @param[in] rate 目标频率，单位 Hz。
 * @return 参数表项指针，无法生成时返回 NULL。
 */
static const struct rockchip_pll_rate_table *rockchip_get_pll_settings(struct rockchip_clock_pll *pll, uint64_t rate)
{
    const struct rockchip_pll_rate_table *rate_table = pll->rate_table;
    int                                   i;

    for (i = 0; i < pll->rate_count; i++) {
        if (rate == rate_table[i].rate) {
            if (i < pll->sel) {
                pll->scaling = rate;
                return &rate_table[pll->sel];
            }

            pll->scaling = 0;
            return &rate_table[i];
        }
    }

    pll->scaling = 0;

    if (pll->type == pll_rk3066) {
        return rockchip_rk3066_pll_clock_set_by_auto(pll, 24 * MHZ, rate);
    } else {
        return rockchip_pll_clock_set_by_auto(pll, 24 * MHZ, rate);
    }
}

/**
 * @brief PLL 的近似频率计算回调。
 *
 * PLL 只能输出参数表中列出的离散频率，因此直接把请求频率原样返回，
 * 由 set_rate 阶段在参数表中查找或自动推导实际参数。
 *
 * @param[in] hw PLL 时钟对象。
 * @param[in] drate 请求频率，单位 Hz。
 * @param[in] prate 父时钟频率，单位 Hz，本函数未使用。
 * @return 原样返回 drate。
 */
static long rockchip_pll_round_rate(struct clock_hw *hw, uint64_t drate, uint64_t *prate)
{
    return drate;
}

/**
 * @brief 轮询 GRF 中的 PLL 锁定状态位。
 *
 * 通过时钟提供者上下文取得 GRF regmap，循环读取 lock_offset 处的寄存器，
 * 检查第 lock_shift 位；读到置位即返回 0。每轮递减 delay 计数，
 * 计数初值 24000000，耗尽后打印超时并返回 -ETIMEDOUT。调用 set_rate
 * 的函数负责保证 GRF regmap 可用。
 *
 * @param[in] pll PLL 私有结构。
 * @return 锁定成功返回 0，寄存器读取失败返回其错误码，超时返回 -ETIMEDOUT。
 * @note 本函数未校验 GRF regmap 是否为错误指针，init 路径直接调用时可能
 *       把无效 regmap 传入 regmap_read，属代码现状，本批仅登记不改。
 */
static int rockchip_pll_wait_lock(struct rockchip_clock_pll *pll)
{
    struct regmap *grf = rockchip_clock_get_grf(pll->ctx);
    uint32_t       val;
    int            delay = 24000000, ret;

    while (delay > 0) {
        ret = regmap_read(grf, pll->lock_offset, &val);

        if (ret) {
            pr_err("%s: failed to read pll lock status: %d\n", __func__, ret);
            return ret;
        }

        if (val & BIT(pll->lock_shift)) {
            return 0;
        }

        delay--;
    }

    pr_err("%s: timeout waiting for pll to lock\n", __func__);
    return -ETIMEDOUT;
}

/**
 * @brief RK3036 型 PLL 的寄存器布局与位段定义。
 *
 * - RK3036_PLLCON：第 i 个控制寄存器的偏移，步长 4 字节。
 * - RK3036_PLLCON0_FBDIV_MASK/SHIFT：反馈分频 fbdiv，位 11:0。
 * - RK3036_PLLCON0_POSTDIV1_MASK/SHIFT：一级输出分频，位 14:12。
 * - RK3036_PLLCON1_REFDIV_MASK/SHIFT：参考分频，位 5:0。
 * - RK3036_PLLCON1_POSTDIV2_MASK/SHIFT：二级输出分频，位 8:6。
 * - RK3036_PLLCON1_DSMPD_MASK/SHIFT：小数模式开关，位 12，0 表示小数模式。
 * - RK3036_PLLCON2_FRAC_MASK/SHIFT：24 位小数部分，位 23:0。
 * - RK3036_PLLCON1_PWRDOWN：掉电控制位，位 13。
 */
#define RK3036_PLLCON(i)              (i * 0x4)
#define RK3036_PLLCON0_FBDIV_MASK     0xfff
#define RK3036_PLLCON0_FBDIV_SHIFT    0
#define RK3036_PLLCON0_POSTDIV1_MASK  0x7
#define RK3036_PLLCON0_POSTDIV1_SHIFT 12
#define RK3036_PLLCON1_REFDIV_MASK    0x3f
#define RK3036_PLLCON1_REFDIV_SHIFT   0
#define RK3036_PLLCON1_POSTDIV2_MASK  0x7
#define RK3036_PLLCON1_POSTDIV2_SHIFT 6
#define RK3036_PLLCON1_DSMPD_MASK     0x1
#define RK3036_PLLCON1_DSMPD_SHIFT    12
#define RK3036_PLLCON2_FRAC_MASK      0xffffff
#define RK3036_PLLCON2_FRAC_SHIFT     0

#define RK3036_PLLCON1_PWRDOWN        (1 << 13)

/**
 * @brief 根据两个控制寄存器值计算 RK3036 型 PLL 的输出频率。
 *
 * 从 con0 解出 fbdiv 与 postdiv1，从 con1 解出 refdiv 与 postdiv2，
 * 以 24MHz 为输入依次乘以 fbdiv、除以 refdiv、postdiv1、postdiv2。
 *
 * @param[in] pll PLL 私有结构，本函数未使用。
 * @param[in] con0 第一个控制寄存器的值。
 * @param[in] con1 第二个控制寄存器的值。
 * @return 计算出的输出频率，单位 Hz。
 */
static uint64_t rockchip_rk3036_pll_con_to_rate(struct rockchip_clock_pll *pll, uint32_t con0, uint32_t con1)
{
    uint32_t fbdiv, postdiv1, refdiv, postdiv2;
    uint64_t rate64 = 24000000;

    fbdiv           = ((con0 >> RK3036_PLLCON0_FBDIV_SHIFT) & RK3036_PLLCON0_FBDIV_MASK);
    postdiv1        = ((con0 >> RK3036_PLLCON0_POSTDIV1_SHIFT) & RK3036_PLLCON0_POSTDIV1_MASK);
    refdiv          = ((con1 >> RK3036_PLLCON1_REFDIV_SHIFT) & RK3036_PLLCON1_REFDIV_MASK);
    postdiv2        = ((con1 >> RK3036_PLLCON1_POSTDIV2_SHIFT) & RK3036_PLLCON1_POSTDIV2_MASK);

    rate64 *= fbdiv;
    do_div(rate64, refdiv);
    do_div(rate64, postdiv1);
    do_div(rate64, postdiv2);

    return (uint64_t)rate64;
}

/**
 * @brief 读取 RK3036 型 PLL 当前的倍频参数。
 *
 * 依次读取 CON0、CON1、CON2，按位段解出 fbdiv、postdiv1、refdiv、
 * postdiv2、dsmpd 与 frac，写入调用方提供的参数表项。
 *
 * @param[in] pll PLL 私有结构。
 * @param[out] rate 输出的倍频参数。
 */
static void rockchip_rk3036_pll_get_params(struct rockchip_clock_pll *pll, struct rockchip_pll_rate_table *rate)
{
    uint32_t pllcon;

    pllcon         = readl_relaxed(pll->reg_base + RK3036_PLLCON(0));
    rate->fbdiv    = ((pllcon >> RK3036_PLLCON0_FBDIV_SHIFT) & RK3036_PLLCON0_FBDIV_MASK);
    rate->postdiv1 = ((pllcon >> RK3036_PLLCON0_POSTDIV1_SHIFT) & RK3036_PLLCON0_POSTDIV1_MASK);

    pllcon         = readl_relaxed(pll->reg_base + RK3036_PLLCON(1));
    rate->refdiv   = ((pllcon >> RK3036_PLLCON1_REFDIV_SHIFT) & RK3036_PLLCON1_REFDIV_MASK);
    rate->postdiv2 = ((pllcon >> RK3036_PLLCON1_POSTDIV2_SHIFT) & RK3036_PLLCON1_POSTDIV2_MASK);
    rate->dsmpd    = ((pllcon >> RK3036_PLLCON1_DSMPD_SHIFT) & RK3036_PLLCON1_DSMPD_MASK);

    pllcon         = readl_relaxed(pll->reg_base + RK3036_PLLCON(2));
    rate->frac     = ((pllcon >> RK3036_PLLCON2_FRAC_SHIFT) & RK3036_PLLCON2_FRAC_MASK);
}

/**
 * @brief 重算 RK3036 型 PLL 的输出频率。
 *
 * 自适应调频且存在缓存频率时直接返回 scaling；否则读取当前参数
 * （RK3366 类型使用其独立的参数读取函数），按 prate 乘 fbdiv 除以
 * refdiv 计算整数部分，dsmpd 为 0 时再加上 prate 乘 frac 除以 refdiv
 * 后右移 24 位的小数部分，最后依次除以 postdiv1 与 postdiv2。
 *
 * @param[in] hw PLL 时钟对象。
 * @param[in] prate 输入参考时钟频率，单位 Hz。
 * @return 重算出的输出频率，单位 Hz。
 */
static uint64_t rockchip_rk3036_pll_recalc_rate(struct clock_hw *hw, uint64_t prate)
{
    struct rockchip_clock_pll     *pll = to_rockchip_clock_pll(hw);
    struct rockchip_pll_rate_table cur;
    uint64_t                       rate64 = prate, frac_rate64 = prate;

    if (pll->sel && pll->scaling) {
        return pll->scaling;
    }

    if (pll->type == pll_rk3366) {
        rockchip_rk3366_pll_get_params(pll, &cur);
    } else {
        rockchip_rk3036_pll_get_params(pll, &cur);
    }

    rate64 *= cur.fbdiv;
    do_div(rate64, cur.refdiv);

    if (cur.dsmpd == 0) {
        /* fractional mode */
        frac_rate64 *= cur.frac;

        do_div(frac_rate64, cur.refdiv);
        rate64 += frac_rate64 >> 24;
    }

    do_div(rate64, cur.postdiv1);
    do_div(rate64, cur.postdiv2);

    return (uint64_t)rate64;
}

/**
 * @brief 写入 RK3036 型 PLL 的倍频参数。
 *
 * 先保存当前参数，若模式 mux 处于 NORM 则切到 SLOW 以免输出毛刺；
 * 随后置 PWRDOWN 掉电，用 HIWORD_UPDATE 写 CON0 的 fbdiv 与 postdiv1、
 * CON1 的 refdiv、postdiv2 与 dsmpd，CON2 则做普通读改写写入 frac；
 * 关闭 boost 低频模式后重新上电并等待锁定。锁定失败时打印警告并递归
 * 写回旧参数，最后把 mux 恢复到 NORM 并返回原错误码。
 *
 * @param[in] pll PLL 私有结构。
 * @param[in] rate 待写入的倍频参数。
 * @return 成功返回 0，等待锁定失败返回负值。
 * @note 回滚时递归调用自身但忽略返回值，若回滚同样失败，PLL 会停留在
 *       中间状态，属代码现状，本批仅登记不改。
 */
static int rockchip_rk3036_pll_set_params(struct rockchip_clock_pll *pll, const struct rockchip_pll_rate_table *rate)
{
    const struct clock_ops        *pll_mux_ops = pll->pll_mux_ops;
    struct clock_mux              *pll_mux     = &pll->pll_mux;
    struct rockchip_pll_rate_table cur;
    uint32_t                       pllcon;
    int                            rate_change_remuxed = 0;
    int                            cur_parent;
    int                            ret;

    pr_debug(
        "%s: rate settings for %lu fbdiv: %d, postdiv1: %d, refdiv: %d, postdiv2: %d, dsmpd: %d, frac: %d\n", __func__, rate->rate, rate->fbdiv,
        rate->postdiv1, rate->refdiv, rate->postdiv2, rate->dsmpd, rate->frac);

    rockchip_rk3036_pll_get_params(pll, &cur);
    cur.rate   = 0;

    cur_parent = pll_mux_ops->get_parent(&pll_mux->hw);

    if (cur_parent == PLL_MODE_NORM) {
        pll_mux_ops->set_parent(&pll_mux->hw, PLL_MODE_SLOW);
        rate_change_remuxed = 1;
    }

    /* set pll power down */
    writel(HIWORD_UPDATE(RK3036_PLLCON1_PWRDOWN, RK3036_PLLCON1_PWRDOWN, 0), pll->reg_base + RK3036_PLLCON(1));

    /* update pll values */
    writel_relaxed(
        HIWORD_UPDATE(rate->fbdiv, RK3036_PLLCON0_FBDIV_MASK, RK3036_PLLCON0_FBDIV_SHIFT) |
            HIWORD_UPDATE(rate->postdiv1, RK3036_PLLCON0_POSTDIV1_MASK, RK3036_PLLCON0_POSTDIV1_SHIFT),
        pll->reg_base + RK3036_PLLCON(0));

    writel_relaxed(
        HIWORD_UPDATE(rate->refdiv, RK3036_PLLCON1_REFDIV_MASK, RK3036_PLLCON1_REFDIV_SHIFT) |
            HIWORD_UPDATE(rate->postdiv2, RK3036_PLLCON1_POSTDIV2_MASK, RK3036_PLLCON1_POSTDIV2_SHIFT) |
            HIWORD_UPDATE(rate->dsmpd, RK3036_PLLCON1_DSMPD_MASK, RK3036_PLLCON1_DSMPD_SHIFT),
        pll->reg_base + RK3036_PLLCON(1));

    /* GPLL CON2 is not HIWORD_MASK */
    pllcon = readl_relaxed(pll->reg_base + RK3036_PLLCON(2));
    pllcon &= ~(RK3036_PLLCON2_FRAC_MASK << RK3036_PLLCON2_FRAC_SHIFT);
    pllcon |= rate->frac << RK3036_PLLCON2_FRAC_SHIFT;
    writel_relaxed(pllcon, pll->reg_base + RK3036_PLLCON(2));

    rockchip_boost_disable_low(pll);

    /* set pll power up */
    writel(HIWORD_UPDATE(0, RK3036_PLLCON1_PWRDOWN, 0), pll->reg_base + RK3036_PLLCON(1));

    /* wait for the pll to lock */
    ret = rockchip_pll_wait_lock(pll);

    if (ret) {
        pr_warn("%s: pll update unsucessful, trying to restore old params\n", __func__);
        rockchip_rk3036_pll_set_params(pll, &cur);
    }

    if (rate_change_remuxed) {
        pll_mux_ops->set_parent(&pll_mux->hw, PLL_MODE_NORM);
    }

    return ret;
}

/**
 * @brief 设置 RK3036 型 PLL 的输出频率。
 *
 * 先取得并校验 GRF regmap，再根据目标频率查找或自动生成参数；
 * 找不到参数时返回 -EINVAL。RK3366 类型改走其参数写入函数，
 * 其余类型调用 RK3036 的参数写入函数。
 *
 * @param[in] hw PLL 时钟对象。
 * @param[in] drate 目标频率，单位 Hz。
 * @param[in] prate 父时钟频率，单位 Hz。
 * @return 成功返回 0，GRF 不可用或频率非法返回负值。
 */
static int rockchip_rk3036_pll_set_rate(struct clock_hw *hw, uint64_t drate, uint64_t prate)
{
    struct rockchip_clock_pll            *pll = to_rockchip_clock_pll(hw);
    const struct rockchip_pll_rate_table *rate;
#if defined(DEBUG)
    uint64_t old_rate = rockchip_rk3036_pll_recalc_rate(hw, prate);
#endif
    struct regmap *grf = rockchip_clock_get_grf(pll->ctx);

    if (IS_ERR(grf)) {
        pr_debug("%s: grf regmap not available, aborting rate change\n", __func__);
        return PTR_ERR(grf);
    }

    pr_debug("%s: changing %s from %lu to %lu with a parent rate of %lu\n", __func__, __clock_get_name(hw->clk), old_rate, drate, prate);

    /* Get required rate settings from table */
    rate = rockchip_get_pll_settings(pll, drate);

    if (!rate) {
        pr_err("%s: Invalid rate : %lu for pll clk %s\n", __func__, drate, __clock_get_name(hw->clk));
        return -EINVAL;
    }

    if (pll->type == pll_rk3366) {
        return rockchip_rk3366_pll_set_params(pll, rate);
    }

    return rockchip_rk3036_pll_set_params(pll, rate);
}

/**
 * @brief 使能 RK3036 型 PLL。
 *
 * 清除 CON1 的掉电位后等待锁定，等待结果被忽略，函数始终返回 0。
 *
 * @param[in] hw PLL 时钟对象。
 * @return 恒返回 0。
 * @note 未把等待锁定的结果向上传递，锁定超时也会报告成功，属代码现状，
 *       本批仅登记不改。
 */
static int rockchip_rk3036_pll_enable(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll = to_rockchip_clock_pll(hw);

    writel(HIWORD_UPDATE(0, RK3036_PLLCON1_PWRDOWN, 0), pll->reg_base + RK3036_PLLCON(1));
    rockchip_pll_wait_lock(pll);

    return 0;
}

/**
 * @brief 关闭 RK3036 型 PLL。
 *
 * 通过 HIWORD_UPDATE 置位 CON1 的 PWRDOWN，使 PLL 进入掉电状态。
 *
 * @param[in] hw PLL 时钟对象。
 */
static void rockchip_rk3036_pll_disable(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll = to_rockchip_clock_pll(hw);

    writel(HIWORD_UPDATE(RK3036_PLLCON1_PWRDOWN, RK3036_PLLCON1_PWRDOWN, 0), pll->reg_base + RK3036_PLLCON(1));
}

/**
 * @brief 查询 RK3036 型 PLL 是否使能。
 *
 * 读取 CON1 并检查掉电位，位为 0 表示处于使能状态。
 *
 * @param[in] hw PLL 时钟对象。
 * @return 使能返回 1，掉电返回 0。
 */
static int rockchip_rk3036_pll_is_enabled(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll    = to_rockchip_clock_pll(hw);
    uint32_t                   pllcon = readl(pll->reg_base + RK3036_PLLCON(1));

    return !(pllcon & RK3036_PLLCON1_PWRDOWN);
}

/**
 * @brief 启动时校准 RK3036 型 PLL 的倍频参数。
 *
 * 仅在置有 ROCKCHIP_PLL_SYNC_RATE 标志时执行：按当前频率查找参数表项，
 * 无对应项则直接返回；读取当前寄存器参数并与表项逐项比较，只要有一项
 * 不同且父时钟存在，就调用参数写入函数按表项重新配置。RK3366 类型使用
 * 其独立的参数读取与写入函数。
 *
 * @param[in] hw PLL 时钟对象。
 */
static void rockchip_rk3036_pll_init(struct clock_hw *hw)
{
    struct rockchip_clock_pll            *pll = to_rockchip_clock_pll(hw);
    const struct rockchip_pll_rate_table *rate;
    struct rockchip_pll_rate_table        cur;
    uint64_t                              drate;

    if (!(pll->flags & ROCKCHIP_PLL_SYNC_RATE)) {
        return;
    }

    drate = clock_hw_get_rate(hw);
    rate  = rockchip_get_pll_settings(pll, drate);

    /* when no rate setting for the current rate, rely on clock_set_rate */
    if (!rate) {
        return;
    }

    if (pll->type == pll_rk3366) {
        rockchip_rk3366_pll_get_params(pll, &cur);
    } else {
        rockchip_rk3036_pll_get_params(pll, &cur);
    }

    pr_debug("%s: pll %s@%lu: Hz\n", __func__, __clock_get_name(hw->clk), drate);
    pr_debug(
        "old - fbdiv: %d, postdiv1: %d, refdiv: %d, postdiv2: %d, dsmpd: %d, frac: %d\n", cur.fbdiv, cur.postdiv1, cur.refdiv, cur.postdiv2,
        cur.dsmpd, cur.frac);
    pr_debug(
        "new - fbdiv: %d, postdiv1: %d, refdiv: %d, postdiv2: %d, dsmpd: %d, frac: %d\n", rate->fbdiv, rate->postdiv1, rate->refdiv, rate->postdiv2,
        rate->dsmpd, rate->frac);

    if (rate->fbdiv != cur.fbdiv || rate->postdiv1 != cur.postdiv1 || rate->refdiv != cur.refdiv || rate->postdiv2 != cur.postdiv2 ||
        rate->dsmpd != cur.dsmpd || rate->frac != cur.frac) {
        struct clk *parent = clock_get_parent(hw->clk);

        if (!parent) {
            pr_warn("%s: parent of %s not available\n", __func__, __clock_get_name(hw->clk));
            return;
        }

        pr_debug("%s: pll %s: rate params do not match rate table, adjusting\n", __func__, __clock_get_name(hw->clk));

        if (pll->type == pll_rk3366) {
            rockchip_rk3366_pll_set_params(pll, rate);
        } else {
            rockchip_rk3036_pll_set_params(pll, rate);
        }
    }
}

static const struct clock_ops rockchip_rk3036_pll_clock_norate_ops = {
    .recalc_rate = rockchip_rk3036_pll_recalc_rate,
    .enable      = rockchip_rk3036_pll_enable,
    .disable     = rockchip_rk3036_pll_disable,
    .is_enabled  = rockchip_rk3036_pll_is_enabled,
};

static const struct clock_ops rockchip_rk3036_pll_clock_ops = {
    .recalc_rate = rockchip_rk3036_pll_recalc_rate,
    .round_rate  = rockchip_pll_round_rate,
    .set_rate    = rockchip_rk3036_pll_set_rate,
    .enable      = rockchip_rk3036_pll_enable,
    .disable     = rockchip_rk3036_pll_disable,
    .is_enabled  = rockchip_rk3036_pll_is_enabled,
    .init        = rockchip_rk3036_pll_init,
};

#define RK3066_PLL_RESET_DELAY(nr) ((nr * 500) / 24 + 1)

/**
 * @brief RK3066、RK3188 与 RK3288 型 PLL 的寄存器布局与位段定义。
 *
 * RK3066 型 PLL 用 nr、nf、no、nb 四个系数描述频率，寄存器中存放的是
 * 系数减一后的编码。
 *
 * - RK3066_PLL_RESET_DELAY：复位保持时间，按 nr 计算为 nr 乘 500 除以 24 加 1 微秒。
 * - RK3066_PLLCON：第 i 个控制寄存器的偏移，步长 4 字节。
 * - RK3066_PLLCON0_OD_MASK/SHIFT：输出分频 no 的编码，位 3:0。
 * - RK3066_PLLCON0_NR_MASK/SHIFT：参考分频 nr 的编码，位 13:8。
 * - RK3066_PLLCON1_NF_MASK/SHIFT：反馈分频 nf 的编码，位 12:0。
 * - RK3066_PLLCON2_NB_MASK/SHIFT：旁路分频 nb 的编码，位 11:0。
 * - RK3066_PLLCON3_RESET：复位控制位，位 5。
 * - RK3066_PLLCON3_PWRDOWN：掉电控制位，位 1。
 * - RK3066_PLLCON3_BYPASS：旁路状态位，位 0。
 */
#define RK3066_PLLCON(i)           (i * 0x4)
#define RK3066_PLLCON0_OD_MASK     0xf
#define RK3066_PLLCON0_OD_SHIFT    0
#define RK3066_PLLCON0_NR_MASK     0x3f
#define RK3066_PLLCON0_NR_SHIFT    8
#define RK3066_PLLCON1_NF_MASK     0x1fff
#define RK3066_PLLCON1_NF_SHIFT    0
#define RK3066_PLLCON2_NB_MASK     0xfff
#define RK3066_PLLCON2_NB_SHIFT    0
#define RK3066_PLLCON3_RESET       (1 << 5)
#define RK3066_PLLCON3_PWRDOWN     (1 << 1)
#define RK3066_PLLCON3_BYPASS      (1 << 0)

/**
 * @brief 读取 RK3066 型 PLL 当前的倍频系数。
 *
 * 寄存器中存放的是系数减一后的编码，解出 nr、no、nf、nb 后都加一，
 * 还原为实际分频系数。
 *
 * @param[in] pll PLL 私有结构。
 * @param[out] rate 输出的倍频参数。
 */
static void rockchip_rk3066_pll_get_params(struct rockchip_clock_pll *pll, struct rockchip_pll_rate_table *rate)
{
    uint32_t pllcon;

    pllcon   = readl_relaxed(pll->reg_base + RK3066_PLLCON(0));
    rate->nr = ((pllcon >> RK3066_PLLCON0_NR_SHIFT) & RK3066_PLLCON0_NR_MASK) + 1;
    rate->no = ((pllcon >> RK3066_PLLCON0_OD_SHIFT) & RK3066_PLLCON0_OD_MASK) + 1;

    pllcon   = readl_relaxed(pll->reg_base + RK3066_PLLCON(1));
    rate->nf = ((pllcon >> RK3066_PLLCON1_NF_SHIFT) & RK3066_PLLCON1_NF_MASK) + 1;

    pllcon   = readl_relaxed(pll->reg_base + RK3066_PLLCON(2));
    rate->nb = ((pllcon >> RK3066_PLLCON2_NB_SHIFT) & RK3066_PLLCON2_NB_MASK) + 1;
}

/**
 * @brief 重算 RK3066 型 PLL 的输出频率。
 *
 * 先读 CON3 判断 BYPASS 位，处于旁路时直接返回父时钟频率；自适应调频
 * 且存在缓存频率时返回 scaling；否则读取 nr、nf、no 三个系数，
 * 按 prate 乘 nf 除以 nr 再除以 no 计算输出频率，nb 不参与该公式。
 *
 * @param[in] hw PLL 时钟对象。
 * @param[in] prate 输入参考时钟频率，单位 Hz。
 * @return 重算出的输出频率，单位 Hz。
 */
static uint64_t rockchip_rk3066_pll_recalc_rate(struct clock_hw *hw, uint64_t prate)
{
    struct rockchip_clock_pll     *pll = to_rockchip_clock_pll(hw);
    struct rockchip_pll_rate_table cur;
    uint64_t                       rate64 = prate;
    uint32_t                       pllcon;

    pllcon = readl_relaxed(pll->reg_base + RK3066_PLLCON(3));

    if (pllcon & RK3066_PLLCON3_BYPASS) {
        pr_debug("%s: pll %s is bypassed\n", __func__, clock_hw_get_name(hw));
        return prate;
    }

    if (pll->sel && pll->scaling) {
        return pll->scaling;
    }

    rockchip_rk3066_pll_get_params(pll, &cur);

    rate64 *= cur.nf;
    do_div(rate64, cur.nr);
    do_div(rate64, cur.no);

    return (uint64_t)rate64;
}

/**
 * @brief 写入 RK3066 型 PLL 的倍频系数。
 *
 * 保存当前参数，模式 mux 处于 NORM 时先切到 SLOW；置 CON3 的 RESET 位
 * 进入复位，随后用 HIWORD_UPDATE 写入 nr 减一、no 减一、nf 减一、
 * nb 减一，释放复位并按 nr 计算出的时间延时，等待锁定。失败时打印
 * 警告并递归写回旧参数，最后把 mux 恢复到 NORM 并返回错误码。
 *
 * @param[in] pll PLL 私有结构。
 * @param[in] rate 待写入的倍频参数。
 * @return 成功返回 0，等待锁定失败返回负值。
 * @note 回滚时递归调用自身但忽略返回值，若回滚同样失败，PLL 会停留在
 *       中间状态，属代码现状，本批仅登记不改。
 */
static int rockchip_rk3066_pll_set_params(struct rockchip_clock_pll *pll, const struct rockchip_pll_rate_table *rate)
{
    const struct clock_ops        *pll_mux_ops = pll->pll_mux_ops;
    struct clock_mux              *pll_mux     = &pll->pll_mux;
    struct rockchip_pll_rate_table cur;
    int                            rate_change_remuxed = 0;
    int                            cur_parent;
    int                            ret;

    pr_debug("%s: rate settings for %lu (nr, no, nf): (%d, %d, %d)\n", __func__, rate->rate, rate->nr, rate->no, rate->nf);

    rockchip_rk3066_pll_get_params(pll, &cur);
    cur.rate   = 0;

    cur_parent = pll_mux_ops->get_parent(&pll_mux->hw);

    if (cur_parent == PLL_MODE_NORM) {
        pll_mux_ops->set_parent(&pll_mux->hw, PLL_MODE_SLOW);
        rate_change_remuxed = 1;
    }

    /* enter reset mode */
    writel(HIWORD_UPDATE(RK3066_PLLCON3_RESET, RK3066_PLLCON3_RESET, 0), pll->reg_base + RK3066_PLLCON(3));

    /* update pll values */
    writel(
        HIWORD_UPDATE(rate->nr - 1, RK3066_PLLCON0_NR_MASK, RK3066_PLLCON0_NR_SHIFT) |
            HIWORD_UPDATE(rate->no - 1, RK3066_PLLCON0_OD_MASK, RK3066_PLLCON0_OD_SHIFT),
        pll->reg_base + RK3066_PLLCON(0));

    writel_relaxed(HIWORD_UPDATE(rate->nf - 1, RK3066_PLLCON1_NF_MASK, RK3066_PLLCON1_NF_SHIFT), pll->reg_base + RK3066_PLLCON(1));
    writel_relaxed(HIWORD_UPDATE(rate->nb - 1, RK3066_PLLCON2_NB_MASK, RK3066_PLLCON2_NB_SHIFT), pll->reg_base + RK3066_PLLCON(2));

    /* leave reset and wait the reset_delay */
    writel(HIWORD_UPDATE(0, RK3066_PLLCON3_RESET, 0), pll->reg_base + RK3066_PLLCON(3));
    udelay(RK3066_PLL_RESET_DELAY(rate->nr));

    /* wait for the pll to lock */
    ret = rockchip_pll_wait_lock(pll);

    if (ret) {
        pr_warn("%s: pll update unsucessful, trying to restore old params\n", __func__);
        rockchip_rk3066_pll_set_params(pll, &cur);
    }

    if (rate_change_remuxed) {
        pll_mux_ops->set_parent(&pll_mux->hw, PLL_MODE_NORM);
    }

    return ret;
}

/**
 * @brief 设置 RK3066 型 PLL 的输出频率。
 *
 * 校验 GRF regmap 后查找或自动生成倍频参数，参数非法返回 -EINVAL；
 * 写入失败时清空自适应调频缓存 scaling，避免重算继续返回旧频率。
 *
 * @param[in] hw PLL 时钟对象。
 * @param[in] drate 目标频率，单位 Hz。
 * @param[in] prate 父时钟频率，单位 Hz。
 * @return 成功返回 0，失败返回负值。
 */
static int rockchip_rk3066_pll_set_rate(struct clock_hw *hw, uint64_t drate, uint64_t prate)
{
    struct rockchip_clock_pll            *pll = to_rockchip_clock_pll(hw);
    const struct rockchip_pll_rate_table *rate;
#if defined(DEBUG)
    uint64_t old_rate = rockchip_rk3066_pll_recalc_rate(hw, prate);
#endif
    struct regmap *grf = rockchip_clock_get_grf(pll->ctx);
    int            ret;

    if (IS_ERR(grf)) {
        pr_debug("%s: grf regmap not available, aborting rate change\n", __func__);
        return PTR_ERR(grf);
    }

    pr_debug("%s: changing %s from %lu to %lu with a parent rate of %lu\n", __func__, clock_hw_get_name(hw), old_rate, drate, prate);

    /* Get required rate settings from table */
    rate = rockchip_get_pll_settings(pll, drate);

    if (!rate) {
        pr_err("%s: Invalid rate : %lu for pll clk %s\n", __func__, drate, clock_hw_get_name(hw));
        return -EINVAL;
    }

    ret = rockchip_rk3066_pll_set_params(pll, rate);

    if (ret) {
        pll->scaling = 0;
    }

    return ret;
}

/**
 * @brief 使能 RK3066 型 PLL。
 *
 * 清除 CON3 的掉电位并等待锁定，等待结果被忽略，函数始终返回 0。
 *
 * @param[in] hw PLL 时钟对象。
 * @return 恒返回 0。
 * @note 未把等待锁定的结果向上传递，锁定超时也会报告成功，属代码现状，
 *       本批仅登记不改。
 */
static int rockchip_rk3066_pll_enable(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll = to_rockchip_clock_pll(hw);

    writel(HIWORD_UPDATE(0, RK3066_PLLCON3_PWRDOWN, 0), pll->reg_base + RK3066_PLLCON(3));
    rockchip_pll_wait_lock(pll);

    return 0;
}

/**
 * @brief 关闭 RK3066 型 PLL。
 *
 * 通过 HIWORD_UPDATE 置位 CON3 的 PWRDOWN，使 PLL 掉电。
 *
 * @param[in] hw PLL 时钟对象。
 */
static void rockchip_rk3066_pll_disable(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll = to_rockchip_clock_pll(hw);

    writel(HIWORD_UPDATE(RK3066_PLLCON3_PWRDOWN, RK3066_PLLCON3_PWRDOWN, 0), pll->reg_base + RK3066_PLLCON(3));
}

/**
 * @brief 查询 RK3066 型 PLL 是否使能。
 *
 * @param[in] hw PLL 时钟对象。
 * @return 掉电位为 0 返回 1，否则返回 0。
 */
static int rockchip_rk3066_pll_is_enabled(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll    = to_rockchip_clock_pll(hw);
    uint32_t                   pllcon = readl(pll->reg_base + RK3066_PLLCON(3));

    return !(pllcon & RK3066_PLLCON3_PWRDOWN);
}

/**
 * @brief 启动时校准 RK3066 型 PLL 的倍频系数。
 *
 * 仅在置有 ROCKCHIP_PLL_SYNC_RATE 标志时执行：按当前频率查找参数表项，
 * 无对应项直接返回；比较表项与寄存器的 nr、no、nf、nb，不一致时先
 * 确认 GRF regmap 可用，再调用参数写入函数重新配置。
 *
 * @param[in] hw PLL 时钟对象。
 */
static void rockchip_rk3066_pll_init(struct clock_hw *hw)
{
    struct rockchip_clock_pll            *pll = to_rockchip_clock_pll(hw);
    const struct rockchip_pll_rate_table *rate;
    struct rockchip_pll_rate_table        cur;
    uint64_t                              drate;

    if (!(pll->flags & ROCKCHIP_PLL_SYNC_RATE)) {
        return;
    }

    drate = clock_hw_get_rate(hw);
    rate  = rockchip_get_pll_settings(pll, drate);

    /* when no rate setting for the current rate, rely on clock_set_rate */
    if (!rate) {
        return;
    }

    rockchip_rk3066_pll_get_params(pll, &cur);

    pr_debug(
        "%s: pll %s@%lu: nr (%d:%d); no (%d:%d); nf(%d:%d), nb(%d:%d)\n", __func__, clock_hw_get_name(hw), drate, rate->nr, cur.nr, rate->no, cur.no,
        rate->nf, cur.nf, rate->nb, cur.nb);

    if (rate->nr != cur.nr || rate->no != cur.no || rate->nf != cur.nf || rate->nb != cur.nb) {
        struct regmap *grf = rockchip_clock_get_grf(pll->ctx);

        if (IS_ERR(grf)) {
            return;
        }

        pr_debug("%s: pll %s: rate params do not match rate table, adjusting\n", __func__, clock_hw_get_name(hw));
        rockchip_rk3066_pll_set_params(pll, rate);
    }
}

static const struct clock_ops rockchip_rk3066_pll_clock_norate_ops = {
    .recalc_rate = rockchip_rk3066_pll_recalc_rate,
    .enable      = rockchip_rk3066_pll_enable,
    .disable     = rockchip_rk3066_pll_disable,
    .is_enabled  = rockchip_rk3066_pll_is_enabled,
};

static const struct clock_ops rockchip_rk3066_pll_clock_ops = {
    .recalc_rate = rockchip_rk3066_pll_recalc_rate,
    .round_rate  = rockchip_pll_round_rate,
    .set_rate    = rockchip_rk3066_pll_set_rate,
    .enable      = rockchip_rk3066_pll_enable,
    .disable     = rockchip_rk3066_pll_disable,
    .is_enabled  = rockchip_rk3066_pll_is_enabled,
    .init        = rockchip_rk3066_pll_init,
};

/**
 * @brief RK3366 型 PLL 的寄存器布局与位段定义。
 *
 * 与 RK3036 类似使用 fbdiv、refdiv、postdiv 与小数分频，但小数模式位
 * 位于第三个控制寄存器的位 2。
 *
 * - RK3366_PLLCON：第 i 个控制寄存器的偏移，步长 4 字节。
 * - RK3366_PLLCON0_FBDIV_MASK/SHIFT：反馈分频，位 11:0。
 * - RK3366_PLLCON0_POSTDIV1_MASK/SHIFT：一级输出分频，位 14:12。
 * - RK3366_PLLCON1_REFDIV_MASK/SHIFT：参考分频，位 5:0。
 * - RK3366_PLLCON1_POSTDIV2_MASK/SHIFT：二级输出分频，位 8:6。
 * - RK3366_PLLCON2_FRAC_MASK/SHIFT：24 位小数部分，位 23:0。
 * - RK3366_PLLCON3_DSMPD_MASK/SHIFT：小数模式开关，位 2。
 * - RK3366_PLLCON3_PWRDOWN：掉电控制位，位 0。
 */
#define RK3366_PLLCON(i)              (i * 0x4)
#define RK3366_PLLCON0_FBDIV_MASK     0xfff
#define RK3366_PLLCON0_FBDIV_SHIFT    0
#define RK3366_PLLCON0_POSTDIV1_MASK  0x7
#define RK3366_PLLCON0_POSTDIV1_SHIFT 12
#define RK3366_PLLCON1_REFDIV_MASK    0x3f
#define RK3366_PLLCON1_REFDIV_SHIFT   0
#define RK3366_PLLCON1_POSTDIV2_MASK  0x7
#define RK3366_PLLCON1_POSTDIV2_SHIFT 6
#define RK3366_PLLCON2_FRAC_MASK      0xffffff
#define RK3366_PLLCON2_FRAC_SHIFT     0
#define RK3366_PLLCON3_DSMPD_MASK     0x1
#define RK3366_PLLCON3_DSMPD_SHIFT    2

#define RK3366_PLLCON3_PWRDOWN        (1 << 0)

/**
 * @brief 读取 RK3366 型 PLL 当前的倍频参数。
 *
 * 从 CON0 解出 fbdiv 与 postdiv1，从 CON1 解出 refdiv 与 postdiv2，
 * 从 CON2 解出 frac，从 CON3 的位 2 解出 dsmpd。
 *
 * @param[in] pll PLL 私有结构。
 * @param[out] rate 输出的倍频参数。
 */
static void rockchip_rk3366_pll_get_params(struct rockchip_clock_pll *pll, struct rockchip_pll_rate_table *rate)
{
    uint32_t pllcon;

    pllcon         = readl_relaxed(pll->reg_base + RK3366_PLLCON(0));
    rate->fbdiv    = ((pllcon >> RK3366_PLLCON0_FBDIV_SHIFT) & RK3366_PLLCON0_FBDIV_MASK);
    rate->postdiv1 = ((pllcon >> RK3366_PLLCON0_POSTDIV1_SHIFT) & RK3366_PLLCON0_POSTDIV1_MASK);

    pllcon         = readl_relaxed(pll->reg_base + RK3366_PLLCON(1));
    rate->refdiv   = ((pllcon >> RK3366_PLLCON1_REFDIV_SHIFT) & RK3366_PLLCON1_REFDIV_MASK);
    rate->postdiv2 = ((pllcon >> RK3366_PLLCON1_POSTDIV2_SHIFT) & RK3366_PLLCON1_POSTDIV2_MASK);

    pllcon         = readl_relaxed(pll->reg_base + RK3366_PLLCON(2));
    rate->frac     = ((pllcon >> RK3366_PLLCON2_FRAC_SHIFT) & RK3366_PLLCON2_FRAC_MASK);

    pllcon         = readl_relaxed(pll->reg_base + RK3366_PLLCON(3));
    rate->dsmpd    = ((pllcon >> RK3366_PLLCON3_DSMPD_SHIFT) & RK3366_PLLCON3_DSMPD_MASK);
}

/**
 * @brief 写入 RK3366 型 PLL 的倍频参数。
 *
 * 保存当前参数，模式 mux 处于 NORM 时先切到 SLOW；与 RK3036 不同，
 * 这里没有先掉电，直接用 HIWORD_UPDATE 写 CON0 的 fbdiv 与 postdiv1、
 * CON1 的 refdiv 与 postdiv2，CON2 做普通读改写写入 frac，再单独写
 * CON3 的 dsmpd，随后等待锁定。失败时打印警告并递归写回旧参数，
 * 最后把 mux 恢复到 NORM 并返回错误码。
 *
 * @param[in] pll PLL 私有结构。
 * @param[in] rate 待写入的倍频参数。
 * @return 成功返回 0，等待锁定失败返回负值。
 * @note 回滚时递归调用自身但忽略返回值，若回滚同样失败，PLL 会停留在
 *       中间状态，属代码现状，本批仅登记不改。
 */
static int rockchip_rk3366_pll_set_params(struct rockchip_clock_pll *pll, const struct rockchip_pll_rate_table *rate)
{
    const struct clock_ops        *pll_mux_ops = pll->pll_mux_ops;
    struct clock_mux              *pll_mux     = &pll->pll_mux;
    struct rockchip_pll_rate_table cur;
    uint32_t                       pllcon;
    int                            rate_change_remuxed = 0;
    int                            cur_parent;
    int                            ret;

    pr_debug(
        "%s: rate settings for %lu fbdiv: %d, postdiv1: %d, refdiv: %d, postdiv2: %d, dsmpd: %d, frac: %d\n", __func__, rate->rate, rate->fbdiv,
        rate->postdiv1, rate->refdiv, rate->postdiv2, rate->dsmpd, rate->frac);

    rockchip_rk3366_pll_get_params(pll, &cur);
    cur.rate   = 0;

    cur_parent = pll_mux_ops->get_parent(&pll_mux->hw);

    if (cur_parent == PLL_MODE_NORM) {
        pll_mux_ops->set_parent(&pll_mux->hw, PLL_MODE_SLOW);
        rate_change_remuxed = 1;
    }

    /* update pll values */
    writel_relaxed(
        HIWORD_UPDATE(rate->fbdiv, RK3366_PLLCON0_FBDIV_MASK, RK3366_PLLCON0_FBDIV_SHIFT) |
            HIWORD_UPDATE(rate->postdiv1, RK3366_PLLCON0_POSTDIV1_MASK, RK3366_PLLCON0_POSTDIV1_SHIFT),
        pll->reg_base + RK3366_PLLCON(0));

    writel_relaxed(
        HIWORD_UPDATE(rate->refdiv, RK3366_PLLCON1_REFDIV_MASK, RK3366_PLLCON1_REFDIV_SHIFT) |
            HIWORD_UPDATE(rate->postdiv2, RK3366_PLLCON1_POSTDIV2_MASK, RK3366_PLLCON1_POSTDIV2_SHIFT),
        pll->reg_base + RK3366_PLLCON(1));

    /* GPLL CON2 is not HIWORD_MASK */
    pllcon = readl_relaxed(pll->reg_base + RK3366_PLLCON(2));
    pllcon &= ~(RK3366_PLLCON2_FRAC_MASK << RK3366_PLLCON2_FRAC_SHIFT);
    pllcon |= rate->frac << RK3366_PLLCON2_FRAC_SHIFT;
    writel_relaxed(pllcon, pll->reg_base + RK3366_PLLCON(2));

    writel_relaxed(HIWORD_UPDATE(rate->dsmpd, RK3366_PLLCON3_DSMPD_MASK, RK3366_PLLCON3_DSMPD_SHIFT), pll->reg_base + RK3366_PLLCON(3));

    /* wait for the pll to lock */
    ret = rockchip_pll_wait_lock(pll);

    if (ret) {
        pr_warn("%s: pll update unsucessful, trying to restore old params\n", __func__);
        rockchip_rk3366_pll_set_params(pll, &cur);
    }

    if (rate_change_remuxed) {
        pll_mux_ops->set_parent(&pll_mux->hw, PLL_MODE_NORM);
    }

    return ret;
}

/**
 * @brief 使能 RK3366 型 PLL。
 *
 * 清除 CON3 的掉电位，不等待锁定，直接返回 0。
 *
 * @param[in] hw PLL 时钟对象。
 * @return 恒返回 0。
 */
static int rockchip_rk3366_pll_enable(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll = to_rockchip_clock_pll(hw);

    writel(HIWORD_UPDATE(0, RK3366_PLLCON3_PWRDOWN, 0), pll->reg_base + RK3366_PLLCON(3));

    return 0;
}

/**
 * @brief 关闭 RK3366 型 PLL。
 *
 * 通过 HIWORD_UPDATE 置位 CON3 的 PWRDOWN。
 *
 * @param[in] hw PLL 时钟对象。
 */
static void rockchip_rk3366_pll_disable(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll = to_rockchip_clock_pll(hw);

    writel(HIWORD_UPDATE(RK3366_PLLCON3_PWRDOWN, RK3366_PLLCON3_PWRDOWN, 0), pll->reg_base + RK3366_PLLCON(3));
}

/**
 * @brief 查询 RK3366 型 PLL 是否使能。
 *
 * @param[in] hw PLL 时钟对象。
 * @return 掉电位为 0 返回 1，否则返回 0。
 */
static int rockchip_rk3366_pll_is_enabled(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll    = to_rockchip_clock_pll(hw);
    uint32_t                   pllcon = readl(pll->reg_base + RK3366_PLLCON(3));

    return !(pllcon & RK3366_PLLCON3_PWRDOWN);
}

static const struct clock_ops rockchip_rk3366_pll_clock_norate_ops = {
    .recalc_rate = rockchip_rk3036_pll_recalc_rate,
    .enable      = rockchip_rk3366_pll_enable,
    .disable     = rockchip_rk3366_pll_disable,
    .is_enabled  = rockchip_rk3366_pll_is_enabled,
};

static const struct clock_ops rockchip_rk3366_pll_clock_ops = {
    .recalc_rate = rockchip_rk3036_pll_recalc_rate,
    .round_rate  = rockchip_pll_round_rate,
    .set_rate    = rockchip_rk3036_pll_set_rate,
    .enable      = rockchip_rk3366_pll_enable,
    .disable     = rockchip_rk3366_pll_disable,
    .is_enabled  = rockchip_rk3366_pll_is_enabled,
    .init        = rockchip_rk3036_pll_init,
};

/**
 * @brief RK3399 型 PLL 的寄存器布局与位段定义。
 *
 * RK3399 把 postdiv1 与 postdiv2 都放在 CON1，锁定状态则回读 CON2
 * 的最高位，因此不需要通过 GRF 查询锁定。
 *
 * - RK3399_PLLCON：第 i 个控制寄存器的偏移，步长 4 字节。
 * - RK3399_PLLCON0_FBDIV_MASK/SHIFT：反馈分频，位 11:0。
 * - RK3399_PLLCON1_REFDIV_MASK/SHIFT：参考分频，位 5:0。
 * - RK3399_PLLCON1_POSTDIV1_MASK/SHIFT：一级输出分频，位 10:8。
 * - RK3399_PLLCON1_POSTDIV2_MASK/SHIFT：二级输出分频，位 14:12。
 * - RK3399_PLLCON2_FRAC_MASK/SHIFT：24 位小数部分，位 23:0。
 * - RK3399_PLLCON2_LOCK_STATUS：锁定状态位，位 31。
 * - RK3399_PLLCON3_PWRDOWN：掉电控制位，位 0。
 * - RK3399_PLLCON3_DSMPD_MASK/SHIFT：小数模式开关，位 3。
 */
#define RK3399_PLLCON(i)              (i * 0x4)
#define RK3399_PLLCON0_FBDIV_MASK     0xfff
#define RK3399_PLLCON0_FBDIV_SHIFT    0
#define RK3399_PLLCON1_REFDIV_MASK    0x3f
#define RK3399_PLLCON1_REFDIV_SHIFT   0
#define RK3399_PLLCON1_POSTDIV1_MASK  0x7
#define RK3399_PLLCON1_POSTDIV1_SHIFT 8
#define RK3399_PLLCON1_POSTDIV2_MASK  0x7
#define RK3399_PLLCON1_POSTDIV2_SHIFT 12
#define RK3399_PLLCON2_FRAC_MASK      0xffffff
#define RK3399_PLLCON2_FRAC_SHIFT     0
#define RK3399_PLLCON2_LOCK_STATUS    BIT(31)
#define RK3399_PLLCON3_PWRDOWN        BIT(0)
#define RK3399_PLLCON3_DSMPD_MASK     0x1
#define RK3399_PLLCON3_DSMPD_SHIFT    3

/**
 * @brief 轮询 RK3399 型 PLL 自身的锁定状态位。
 *
 * RK3399 的锁定状态位于 CON2 的位 31，不需要 GRF；循环读取该寄存器，
 * 位 31 置位即返回 0，delay 计数从 24000000 递减到 0 后返回 -ETIMEDOUT。
 *
 * @param[in] pll PLL 私有结构。
 * @return 锁定成功返回 0，超时返回 -ETIMEDOUT。
 */
static int rockchip_rk3399_pll_wait_lock(struct rockchip_clock_pll *pll)
{
    uint32_t pllcon;
    int      delay = 24000000;

    /* poll check the lock status in rk3399 xPLLCON2 */
    while (delay > 0) {
        pllcon = readl_relaxed(pll->reg_base + RK3399_PLLCON(2));

        if (pllcon & RK3399_PLLCON2_LOCK_STATUS) {
            return 0;
        }

        delay--;
    }

    pr_err("%s: timeout waiting for pll to lock\n", __func__);
    return -ETIMEDOUT;
}

/**
 * @brief 读取 RK3399 型 PLL 当前的倍频参数。
 *
 * 从 CON0 解出 fbdiv，从 CON1 解出 refdiv、postdiv1 与 postdiv2，
 * 从 CON2 解出 frac，从 CON3 的位 3 解出 dsmpd。
 *
 * @param[in] pll PLL 私有结构。
 * @param[out] rate 输出的倍频参数。
 */
static void rockchip_rk3399_pll_get_params(struct rockchip_clock_pll *pll, struct rockchip_pll_rate_table *rate)
{
    uint32_t pllcon;

    pllcon         = readl_relaxed(pll->reg_base + RK3399_PLLCON(0));
    rate->fbdiv    = ((pllcon >> RK3399_PLLCON0_FBDIV_SHIFT) & RK3399_PLLCON0_FBDIV_MASK);

    pllcon         = readl_relaxed(pll->reg_base + RK3399_PLLCON(1));
    rate->refdiv   = ((pllcon >> RK3399_PLLCON1_REFDIV_SHIFT) & RK3399_PLLCON1_REFDIV_MASK);
    rate->postdiv1 = ((pllcon >> RK3399_PLLCON1_POSTDIV1_SHIFT) & RK3399_PLLCON1_POSTDIV1_MASK);
    rate->postdiv2 = ((pllcon >> RK3399_PLLCON1_POSTDIV2_SHIFT) & RK3399_PLLCON1_POSTDIV2_MASK);

    pllcon         = readl_relaxed(pll->reg_base + RK3399_PLLCON(2));
    rate->frac     = ((pllcon >> RK3399_PLLCON2_FRAC_SHIFT) & RK3399_PLLCON2_FRAC_MASK);

    pllcon         = readl_relaxed(pll->reg_base + RK3399_PLLCON(3));
    rate->dsmpd    = ((pllcon >> RK3399_PLLCON3_DSMPD_SHIFT) & RK3399_PLLCON3_DSMPD_MASK);
}

/**
 * @brief 重算 RK3399 型 PLL 的输出频率。
 *
 * 自适应调频且存在缓存频率时返回 scaling；否则读取当前参数，按 prate
 * 乘 fbdiv 除以 refdiv 得到整数部分，dsmpd 为 0 时加上 prate 乘 frac
 * 除以 refdiv 后右移 24 位的小数部分，最后除以 postdiv1 与 postdiv2。
 *
 * @param[in] hw PLL 时钟对象。
 * @param[in] prate 输入参考时钟频率，单位 Hz。
 * @return 重算出的输出频率，单位 Hz。
 */
static uint64_t rockchip_rk3399_pll_recalc_rate(struct clock_hw *hw, uint64_t prate)
{
    struct rockchip_clock_pll     *pll = to_rockchip_clock_pll(hw);
    struct rockchip_pll_rate_table cur;
    uint64_t                       rate64 = prate;

    if (pll->sel && pll->scaling) {
        return pll->scaling;
    }

    rockchip_rk3399_pll_get_params(pll, &cur);

    rate64 *= cur.fbdiv;
    do_div(rate64, cur.refdiv);

    if (cur.dsmpd == 0) {
        /* fractional mode */
        uint64_t frac_rate64 = prate * cur.frac;

        do_div(frac_rate64, cur.refdiv);
        rate64 += frac_rate64 >> 24;
    }

    do_div(rate64, cur.postdiv1);
    do_div(rate64, cur.postdiv2);

    return (uint64_t)rate64;
}

/**
 * @brief 写入 RK3399 型 PLL 的倍频参数。
 *
 * 保存当前参数，模式 mux 处于 NORM 时先切到 SLOW；置 CON3 的 PWRDOWN
 * 掉电，用 HIWORD_UPDATE 写 CON0 的 fbdiv、CON1 的 refdiv、postdiv1
 * 与 postdiv2，CON2 做普通读改写写入 frac，再写 CON3 的 dsmpd，
 * 随后重新上电并轮询 CON2 的锁定位。失败时打印警告并递归写回旧参数，
 * 最后把 mux 恢复到 NORM 并返回错误码。
 *
 * @param[in] pll PLL 私有结构。
 * @param[in] rate 待写入的倍频参数。
 * @return 成功返回 0，等待锁定失败返回负值。
 * @note 回滚时递归调用自身但忽略返回值，若回滚同样失败，PLL 会停留在
 *       中间状态，属代码现状，本批仅登记不改。
 */
static int rockchip_rk3399_pll_set_params(struct rockchip_clock_pll *pll, const struct rockchip_pll_rate_table *rate)
{
    const struct clock_ops        *pll_mux_ops = pll->pll_mux_ops;
    struct clock_mux              *pll_mux     = &pll->pll_mux;
    struct rockchip_pll_rate_table cur;
    uint32_t                       pllcon;
    int                            rate_change_remuxed = 0;
    int                            cur_parent;
    int                            ret;

    pr_debug(
        "%s: rate settings for %lu fbdiv: %d, postdiv1: %d, refdiv: %d, postdiv2: %d, dsmpd: %d, frac: %d\n", __func__, rate->rate, rate->fbdiv,
        rate->postdiv1, rate->refdiv, rate->postdiv2, rate->dsmpd, rate->frac);

    rockchip_rk3399_pll_get_params(pll, &cur);
    cur.rate   = 0;

    cur_parent = pll_mux_ops->get_parent(&pll_mux->hw);

    if (cur_parent == PLL_MODE_NORM) {
        pll_mux_ops->set_parent(&pll_mux->hw, PLL_MODE_SLOW);
        rate_change_remuxed = 1;
    }

    /* set pll power down */
    writel(HIWORD_UPDATE(RK3399_PLLCON3_PWRDOWN, RK3399_PLLCON3_PWRDOWN, 0), pll->reg_base + RK3399_PLLCON(3));

    /* update pll values */
    writel_relaxed(HIWORD_UPDATE(rate->fbdiv, RK3399_PLLCON0_FBDIV_MASK, RK3399_PLLCON0_FBDIV_SHIFT), pll->reg_base + RK3399_PLLCON(0));

    writel_relaxed(
        HIWORD_UPDATE(rate->refdiv, RK3399_PLLCON1_REFDIV_MASK, RK3399_PLLCON1_REFDIV_SHIFT) |
            HIWORD_UPDATE(rate->postdiv1, RK3399_PLLCON1_POSTDIV1_MASK, RK3399_PLLCON1_POSTDIV1_SHIFT) |
            HIWORD_UPDATE(rate->postdiv2, RK3399_PLLCON1_POSTDIV2_MASK, RK3399_PLLCON1_POSTDIV2_SHIFT),
        pll->reg_base + RK3399_PLLCON(1));

    /* xPLL CON2 is not HIWORD_MASK */
    pllcon = readl_relaxed(pll->reg_base + RK3399_PLLCON(2));
    pllcon &= ~(RK3399_PLLCON2_FRAC_MASK << RK3399_PLLCON2_FRAC_SHIFT);
    pllcon |= rate->frac << RK3399_PLLCON2_FRAC_SHIFT;
    writel_relaxed(pllcon, pll->reg_base + RK3399_PLLCON(2));

    writel_relaxed(HIWORD_UPDATE(rate->dsmpd, RK3399_PLLCON3_DSMPD_MASK, RK3399_PLLCON3_DSMPD_SHIFT), pll->reg_base + RK3399_PLLCON(3));

    /* set pll power up */
    writel(HIWORD_UPDATE(0, RK3399_PLLCON3_PWRDOWN, 0), pll->reg_base + RK3399_PLLCON(3));

    /* wait for the pll to lock */
    ret = rockchip_rk3399_pll_wait_lock(pll);

    if (ret) {
        pr_warn("%s: pll update unsucessful, trying to restore old params\n", __func__);
        rockchip_rk3399_pll_set_params(pll, &cur);
    }

    if (rate_change_remuxed) {
        pll_mux_ops->set_parent(&pll_mux->hw, PLL_MODE_NORM);
    }

    return ret;
}

/**
 * @brief 设置 RK3399 型 PLL 的输出频率。
 *
 * 查找或自动生成倍频参数，参数非法返回 -EINVAL；写入失败时清空自适应
 * 调频缓存 scaling。本函数不访问 GRF，因此也不校验其可用性。
 *
 * @param[in] hw PLL 时钟对象。
 * @param[in] drate 目标频率，单位 Hz。
 * @param[in] prate 父时钟频率，单位 Hz。
 * @return 成功返回 0，失败返回负值。
 */
static int rockchip_rk3399_pll_set_rate(struct clock_hw *hw, uint64_t drate, uint64_t prate)
{
    struct rockchip_clock_pll            *pll = to_rockchip_clock_pll(hw);
    const struct rockchip_pll_rate_table *rate;
#if defined(DEBUG)
    uint64_t old_rate = rockchip_rk3399_pll_recalc_rate(hw, prate);
#endif
    int ret;

    pr_debug("%s: changing %s from %lu to %lu with a parent rate of %lu\n", __func__, __clock_get_name(hw->clk), old_rate, drate, prate);

    /* Get required rate settings from table */
    rate = rockchip_get_pll_settings(pll, drate);

    if (!rate) {
        pr_err("%s: Invalid rate : %lu for pll clk %s\n", __func__, drate, __clock_get_name(hw->clk));
        return -EINVAL;
    }

    ret = rockchip_rk3399_pll_set_params(pll, rate);

    if (ret) {
        pll->scaling = 0;
    }

    return ret;
}

/**
 * @brief 使能 RK3399 型 PLL。
 *
 * 清除 CON3 的掉电位后轮询锁定位，等待结果被忽略，函数始终返回 0。
 *
 * @param[in] hw PLL 时钟对象。
 * @return 恒返回 0。
 * @note 未把等待锁定的结果向上传递，锁定超时也会报告成功，属代码现状，
 *       本批仅登记不改。
 */
static int rockchip_rk3399_pll_enable(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll = to_rockchip_clock_pll(hw);

    writel(HIWORD_UPDATE(0, RK3399_PLLCON3_PWRDOWN, 0), pll->reg_base + RK3399_PLLCON(3));
    rockchip_rk3399_pll_wait_lock(pll);

    return 0;
}

/**
 * @brief 关闭 RK3399 型 PLL。
 *
 * 通过 HIWORD_UPDATE 置位 CON3 的 PWRDOWN。
 *
 * @param[in] hw PLL 时钟对象。
 */
static void rockchip_rk3399_pll_disable(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll = to_rockchip_clock_pll(hw);

    writel(HIWORD_UPDATE(RK3399_PLLCON3_PWRDOWN, RK3399_PLLCON3_PWRDOWN, 0), pll->reg_base + RK3399_PLLCON(3));
}

/**
 * @brief 查询 RK3399 型 PLL 是否使能。
 *
 * @param[in] hw PLL 时钟对象。
 * @return 掉电位为 0 返回 1，否则返回 0。
 */
static int rockchip_rk3399_pll_is_enabled(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll    = to_rockchip_clock_pll(hw);
    uint32_t                   pllcon = readl(pll->reg_base + RK3399_PLLCON(3));

    return !(pllcon & RK3399_PLLCON3_PWRDOWN);
}

/**
 * @brief 启动时校准 RK3399 型 PLL 的倍频参数。
 *
 * 仅在置有 ROCKCHIP_PLL_SYNC_RATE 标志时执行：按当前频率查找参数表项，
 * 无对应项直接返回；逐项比较表项与寄存器中的 fbdiv、postdiv1、refdiv、
 * postdiv2、dsmpd 与 frac，不一致且父时钟存在时调用参数写入函数重新配置。
 *
 * @param[in] hw PLL 时钟对象。
 */
static void rockchip_rk3399_pll_init(struct clock_hw *hw)
{
    struct rockchip_clock_pll            *pll = to_rockchip_clock_pll(hw);
    const struct rockchip_pll_rate_table *rate;
    struct rockchip_pll_rate_table        cur;
    uint64_t                              drate;

    if (!(pll->flags & ROCKCHIP_PLL_SYNC_RATE)) {
        return;
    }

    drate = clock_hw_get_rate(hw);
    rate  = rockchip_get_pll_settings(pll, drate);

    /* when no rate setting for the current rate, rely on clock_set_rate */
    if (!rate) {
        return;
    }

    rockchip_rk3399_pll_get_params(pll, &cur);

    pr_debug("%s: pll %s@%lu: Hz\n", __func__, __clock_get_name(hw->clk), drate);
    pr_debug(
        "old - fbdiv: %d, postdiv1: %d, refdiv: %d, postdiv2: %d, dsmpd: %d, frac: %d\n", cur.fbdiv, cur.postdiv1, cur.refdiv, cur.postdiv2,
        cur.dsmpd, cur.frac);
    pr_debug(
        "new - fbdiv: %d, postdiv1: %d, refdiv: %d, postdiv2: %d, dsmpd: %d, frac: %d\n", rate->fbdiv, rate->postdiv1, rate->refdiv, rate->postdiv2,
        rate->dsmpd, rate->frac);

    if (rate->fbdiv != cur.fbdiv || rate->postdiv1 != cur.postdiv1 || rate->refdiv != cur.refdiv || rate->postdiv2 != cur.postdiv2 ||
        rate->dsmpd != cur.dsmpd || rate->frac != cur.frac) {
        struct clk *parent = clock_get_parent(hw->clk);

        if (!parent) {
            pr_warn("%s: parent of %s not available\n", __func__, __clock_get_name(hw->clk));
            return;
        }

        pr_debug("%s: pll %s: rate params do not match rate table, adjusting\n", __func__, __clock_get_name(hw->clk));
        rockchip_rk3399_pll_set_params(pll, rate);
    }
}

static const struct clock_ops rockchip_rk3399_pll_clock_norate_ops = {
    .recalc_rate = rockchip_rk3399_pll_recalc_rate,
    .enable      = rockchip_rk3399_pll_enable,
    .disable     = rockchip_rk3399_pll_disable,
    .is_enabled  = rockchip_rk3399_pll_is_enabled,
};

static const struct clock_ops rockchip_rk3399_pll_clock_ops = {
    .recalc_rate = rockchip_rk3399_pll_recalc_rate,
    .round_rate  = rockchip_pll_round_rate,
    .set_rate    = rockchip_rk3399_pll_set_rate,
    .enable      = rockchip_rk3399_pll_enable,
    .disable     = rockchip_rk3399_pll_disable,
    .is_enabled  = rockchip_rk3399_pll_is_enabled,
    .init        = rockchip_rk3399_pll_init,
};

/**
 * @brief 注册一个 Rockchip PLL 时钟及其输出模式 mux。
 *
 * 先校验父时钟数量：RK3328 只接受一个父时钟，其余类型必须为两个。
 * 随后在栈上拼出 pll_name（前缀 pll_ 加传入名称），分配 PLL 私有结构，
 * 以 mode_offset 与 mode_shift 构造三选一 mux，父时钟依次为
 * parent_names[0]、PLL 本体和 parent_names[1]；RK3328 只使用前两个。
 * mux 注册成功后再注册真正的 PLL 时钟：遍历 rate_table 直到 rate 为 0
 * 得到条目数并用 kmemdup 复制一份，按类型和参数表有无选择操作集，
 * 填入寄存器基址、锁定位置、标志与上下文，最后调用 clock_register。
 *
 * @param[in] ctx 时钟提供者上下文，提供寄存器基址与全局锁。
 * @param[in] pll_type PLL 硬件类型。
 * @param[in] name 时钟名称，用于生成 pll_ 前缀的 PLL 本体名称。
 * @param[in] parent_names 父时钟名称数组，至少两项。
 * @param[in] num_parents 父时钟数量，RK3328 为 1，其余为 2。
 * @param[in] con_offset PLL 控制寄存器相对 CRU 基址的偏移。
 * @param[in] grf_lock_offset GRF 中锁定状态寄存器的偏移。
 * @param[in] lock_shift 锁定状态位在寄存器中的位号。
 * @param[in] mode_offset 模式 mux 寄存器相对 CRU 基址的偏移。
 * @param[in] mode_shift 模式 mux 在寄存器中的起始位。
 * @param[in] rate_table 倍频参数表，以 rate 为 0 的条目结束，可为 NULL。
 * @param[in] flags 注册 PLL 本体时附加的时钟标志。
 * @param[in] clock_pll_flags PLL 私有标志，例如同步频率标志。
 * @return 成功返回 mux 时钟指针，参数或内存错误时返回错误指针。
 * @note PLL 注册失败时只注销 mux 并释放 PLL 私有结构，已由 kmemdup
 *       复制的 rate_table 没有释放，属代码现状，本批仅登记不改。
 */
struct clk *rockchip_clock_register_pll(
    struct rockchip_clock_provider *ctx, enum rockchip_pll_type pll_type, const char *name, const char *const *parent_names, uint8_t num_parents,
    int con_offset, int grf_lock_offset, int lock_shift, int mode_offset, int mode_shift, struct rockchip_pll_rate_table *rate_table, uint64_t flags,
    uint8_t clock_pll_flags)
{
    const char                *pll_parents[3];
    struct clock_init_data     init;
    struct rockchip_clock_pll *pll;
    struct clock_mux          *pll_mux;
    struct clk                *pll_clock, *mux_clock;
    char                       pll_name[20];

    if ((pll_type != pll_rk3328 && num_parents != 2) || (pll_type == pll_rk3328 && num_parents != 1)) {
        pr_err("%s: needs two parent clocks\n", __func__);
        return ERR_PTR(-EINVAL);
    }

    /* name the actual pll */
    snprintf(pll_name, sizeof(pll_name), "pll_%s", name);

    pll = kzalloc(sizeof(*pll), GFP_KERNEL);

    if (!pll) {
        return ERR_PTR(-ENOMEM);
    }

    /* create the mux on top of the real pll */
    pll->pll_mux_ops = &clock_mux_ops;
    pll_mux          = &pll->pll_mux;
    pll_mux->reg     = ctx->reg_base + mode_offset;
    pll_mux->shift   = mode_shift;

    if (pll_type == pll_rk3328) {
        pll_mux->mask = PLL_RK3328_MODE_MASK;
    } else {
        pll_mux->mask = PLL_MODE_MASK;
    }

    pll_mux->flags   = 0;
    pll_mux->lock    = &ctx->lock;
    pll_mux->hw.init = &init;

    if (pll_type == pll_rk3036 || pll_type == pll_rk3066 || pll_type == pll_rk3328 || pll_type == pll_rk3366 || pll_type == pll_rk3399) {
        pll_mux->flags |= CLK_MUX_HIWORD_MASK;
    }

    /* the actual muxing is xin24m, pll-output, xin32k */
    pll_parents[0]    = parent_names[0];
    pll_parents[1]    = pll_name;
    pll_parents[2]    = parent_names[1];

    init.name         = name;
    init.flags        = CLK_SET_RATE_PARENT;
    init.ops          = pll->pll_mux_ops;
    init.parent_names = pll_parents;

    if (pll_type == pll_rk3328) {
        init.num_parents = 2;
    } else {
        init.num_parents = ARRAY_SIZE(pll_parents);
    }

    mux_clock = clock_register(NULL, &pll_mux->hw);

    if (IS_ERR(mux_clock)) {
        goto err_mux;
    }

    /* now create the actual pll */
    init.name         = pll_name;

    /* keep all plls untouched for now */
    init.flags        = flags | CLK_IGNORE_UNUSED;

    init.parent_names = &parent_names[0];
    init.num_parents  = 1;

    if (rate_table) {
        int len;

        /* find count of rates in rate_table */
        for (len = 0; rate_table[len].rate != 0;) {
            len++;
        }

        pll->rate_count = len;
        pll->rate_table = kmemdup(rate_table, pll->rate_count * sizeof(struct rockchip_pll_rate_table), GFP_KERNEL);
        WARN(!pll->rate_table, "%s: could not allocate rate table for %s\n", __func__, name);
    }

    switch (pll_type) {
        case pll_rk3036:
        case pll_rk3328:
            if (!pll->rate_table) {
                init.ops = &rockchip_rk3036_pll_clock_norate_ops;
            } else {
                init.ops = &rockchip_rk3036_pll_clock_ops;
            }

            break;

        case pll_rk3066:
            if (!pll->rate_table) {
                init.ops = &rockchip_rk3066_pll_clock_norate_ops;
            } else {
                init.ops = &rockchip_rk3066_pll_clock_ops;
            }

            break;

        case pll_rk3366:
            if (!pll->rate_table) {
                init.ops = &rockchip_rk3366_pll_clock_norate_ops;
            } else {
                init.ops = &rockchip_rk3366_pll_clock_ops;
            }

            break;

        case pll_rk3399:
            if (!pll->rate_table) {
                init.ops = &rockchip_rk3399_pll_clock_norate_ops;
            } else {
                init.ops = &rockchip_rk3399_pll_clock_ops;
            }

            break;

        default:
            pr_warn("%s: Unknown pll type for pll clk %s\n", __func__, name);
    }

    pll->hw.init     = &init;
    pll->type        = pll_type;
    pll->reg_base    = ctx->reg_base + con_offset;
    pll->lock_offset = grf_lock_offset;
    pll->lock_shift  = lock_shift;
    pll->flags       = clock_pll_flags;
    pll->lock        = &ctx->lock;
    pll->ctx         = ctx;

    pll_clock        = clock_register(NULL, &pll->hw);

    if (IS_ERR(pll_clock)) {
        pr_err("%s: failed to register pll clock %s : %ld\n", __func__, name, PTR_ERR(pll_clock));
        goto err_pll;
    }

    return mux_clock;

err_pll:
    clock_unregister(mux_clock);
    mux_clock = pll_clock;
err_mux:
    kfree(pll);
    return mux_clock;
}

/**
 * @brief 按 PLL 类型把控制寄存器值换算为频率。
 *
 * 只有 RK3036 与 RK3328 复用 RK3036 的换算函数；RK3066、RK3366、
 * RK3399 的分支为空，直接落到返回 0 的路径，未知类型还会打印警告。
 *
 * @param[in] pll PLL 私有结构。
 * @param[in] con0 第一个控制寄存器的值。
 * @param[in] con1 第二个控制寄存器的值。
 * @return RK3036 与 RK3328 返回计算频率，其余类型返回 0。
 * @note 三个分支未实现换算，boost 初始化时据此算出的低频与高频阈值
 *       恒为 0，属代码现状，本批仅登记不改。
 */
static uint64_t rockchip_pll_con_to_rate(struct rockchip_clock_pll *pll, uint32_t con0, uint32_t con1)
{
    switch (pll->type) {
        case pll_rk3036:
        case pll_rk3328:
            return rockchip_rk3036_pll_con_to_rate(pll, con0, con1);

        case pll_rk3066:
            break;

        case pll_rk3366:
            break;

        case pll_rk3399:
            break;

        default:
            pr_warn("%s: Unknown pll type\n", __func__);
    }

    return 0;
}

/**
 * @brief 解析设备树中的 boost 配置并初始化 PLL 调频模块。
 *
 * 从 CRU 节点取得 rockchip,boost 句柄并转换为 syscon regmap，然后依次
 * 读取低频与高频参数对，写入 BOOST_PLL_L_CON 或 BOOST_PLL_H_CON 并用
 * con_to_rate 换算出阈值频率；继续读取备份 PLL、备份用途、切换阈值、
 * 统计阈值与统计使能等属性。最后读取 boost-enable，写入使能位并在
 * 值为非 0 时置 boost_enabled；调试文件系统开启时把该 PLL 挂入全局链表。
 *
 * @param[in] hw PLL 时钟对象，为空时直接返回。
 * @note 通过 of_parse_phandle 取得的设备节点引用在函数内没有释放，
 *       节点引用会泄漏，属代码现状，本批仅登记不改。
 */
void rockchip_boost_init(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll;
    struct device_node        *np;
    uint32_t                   value, con0, con1;

    if (!hw) {
        return;
    }

    pll = to_rockchip_clock_pll(hw);
    np  = of_parse_phandle(pll->ctx->cru_node, "rockchip,boost", 0);

    if (!np) {
        pr_debug("%s: failed to get boost np\n", __func__);
        return;
    }

    pll->boost = syscon_node_to_regmap(np);

    if (IS_ERR(pll->boost)) {
        pr_debug("%s: failed to get boost regmap\n", __func__);
        return;
    }

    if (!of_property_read_u32(np, "rockchip,boost-low-con0", &con0) && !of_property_read_u32(np, "rockchip,boost-low-con1", &con1)) {
        pr_debug("boost-low-con=0x%x 0x%x\n", con0, con1);
        regmap_write(pll->boost, BOOST_PLL_L_CON(0), HIWORD_UPDATE(con0, BOOST_PLL_CON_MASK, 0));
        regmap_write(pll->boost, BOOST_PLL_L_CON(1), HIWORD_UPDATE(con1, BOOST_PLL_CON_MASK, 0));
        pll->boost_low_rate = rockchip_pll_con_to_rate(pll, con0, con1);
        pr_debug("boost-low-rate=%lu\n", pll->boost_low_rate);
    }

    if (!of_property_read_u32(np, "rockchip,boost-high-con0", &con0) && !of_property_read_u32(np, "rockchip,boost-high-con1", &con1)) {
        pr_debug("boost-high-con=0x%x 0x%x\n", con0, con1);
        regmap_write(pll->boost, BOOST_PLL_H_CON(0), HIWORD_UPDATE(con0, BOOST_PLL_CON_MASK, 0));
        regmap_write(pll->boost, BOOST_PLL_H_CON(1), HIWORD_UPDATE(con1, BOOST_PLL_CON_MASK, 0));
        pll->boost_high_rate = rockchip_pll_con_to_rate(pll, con0, con1);
        pr_debug("boost-high-rate=%lu\n", pll->boost_high_rate);
    }

    if (!of_property_read_u32(np, "rockchip,boost-backup-pll", &value)) {
        pr_debug("boost-backup-pll=0x%x\n", value);
        regmap_write(pll->boost, BOOST_CLK_CON, HIWORD_UPDATE(value, BOOST_BACKUP_PLL_MASK, BOOST_BACKUP_PLL_SHIFT));
    }

    if (!of_property_read_u32(np, "rockchip,boost-backup-pll-usage", &pll->boost_backup_pll_usage)) {
        pr_debug("boost-backup-pll-usage=0x%x\n", pll->boost_backup_pll_usage);
        regmap_write(
            pll->boost, BOOST_CLK_CON, HIWORD_UPDATE(pll->boost_backup_pll_usage, BOOST_BACKUP_PLL_USAGE_MASK, BOOST_BACKUP_PLL_USAGE_SHIFT));
    }

    if (!of_property_read_u32(np, "rockchip,boost-switch-threshold", &value)) {
        pr_debug("boost-switch-threshold=0x%x\n", value);
        regmap_write(pll->boost, BOOST_SWITCH_THRESHOLD, value);
    }

    if (!of_property_read_u32(np, "rockchip,boost-statis-threshold", &value)) {
        pr_debug("boost-statis-threshold=0x%x\n", value);
        regmap_write(pll->boost, BOOST_STATIS_THRESHOLD, value);
    }

    if (!of_property_read_u32(np, "rockchip,boost-statis-enable", &value)) {
        pr_debug("boost-statis-enable=0x%x\n", value);
        regmap_write(pll->boost, BOOST_BOOST_CON, HIWORD_UPDATE(value, BOOST_STATIS_ENABLE_MASK, BOOST_STATIS_ENABLE_SHIFT));
    }

    if (!of_property_read_u32(np, "rockchip,boost-enable", &value)) {
        pr_debug("boost-enable=0x%x\n", value);
        regmap_write(pll->boost, BOOST_BOOST_CON, HIWORD_UPDATE(value, BOOST_ENABLE_MASK, BOOST_ENABLE_SHIFT));

        if (value) {
            pll->boost_enabled = true;
        }
    }

#ifdef CONFIG_DEBUG_FS

    if (pll->boost_enabled) {
        mutex_lock(&clock_boost_lock);
        hlist_add_head(&pll->debug_node, &clock_boost_list);
        mutex_unlock(&clock_boost_lock);
    }

#endif
}

/**
 * @brief 触发 boost 恢复流程并切换到软件控制的低频模式。
 *
 * 未使能 boost 时直接返回；否则写 BOOST_BOOST_CON 的 RECOVERY 位，
 * 然后忙等 BOOST_FSM_STATUS 的 BUSY 状态位置位，最后同时写 SW_CTRL
 * 与 LOW_FREQ_EN 两位，让软件接管低频切换。
 *
 * @param[in] hw PLL 时钟对象，为空时直接返回。
 * @note 等待状态位的循环没有超时，硬件若始终不置位会一直自旋，
 *       属代码现状，本批仅登记不改。
 */
void rockchip_boost_enable_recovery_sw_low(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll;
    uint32_t                   val;

    if (!hw) {
        return;
    }

    pll = to_rockchip_clock_pll(hw);

    if (!pll->boost_enabled) {
        return;
    }

    regmap_write(pll->boost, BOOST_BOOST_CON, HIWORD_UPDATE(1, BOOST_RECOVERY_MASK, BOOST_RECOVERY_SHIFT));

    do {
        regmap_read(pll->boost, BOOST_FSM_STATUS, &val);
    } while (!(val & BOOST_BUSY_STATE));

    regmap_write(
        pll->boost, BOOST_BOOST_CON,
        HIWORD_UPDATE(1, BOOST_SW_CTRL_MASK, BOOST_SW_CTRL_SHIFT) | HIWORD_UPDATE(1, BOOST_LOW_FREQ_EN_MASK, BOOST_LOW_FREQ_EN_SHIFT));
}

/**
 * @brief 关闭 boost 低频模式。
 *
 * 未使能 boost 时直接返回，否则清除 BOOST_BOOST_CON 的 LOW_FREQ_EN 位。
 *
 * @param[in] pll PLL 私有结构。
 */
static void rockchip_boost_disable_low(struct rockchip_clock_pll *pll)
{
    if (!pll->boost_enabled) {
        return;
    }

    regmap_write(pll->boost, BOOST_BOOST_CON, HIWORD_UPDATE(0, BOOST_LOW_FREQ_EN_MASK, BOOST_LOW_FREQ_EN_SHIFT));
}

/**
 * @brief 退出 boost 恢复流程并释放软件控制。
 *
 * 未使能 boost 时直接返回，否则依次清除 RECOVERY 位与 SW_CTRL 位。
 *
 * @param[in] hw PLL 时钟对象，为空时直接返回。
 */
void rockchip_boost_disable_recovery_sw(struct clock_hw *hw)
{
    struct rockchip_clock_pll *pll;

    if (!hw) {
        return;
    }

    pll = to_rockchip_clock_pll(hw);

    if (!pll->boost_enabled) {
        return;
    }

    regmap_write(pll->boost, BOOST_BOOST_CON, HIWORD_UPDATE(0, BOOST_RECOVERY_MASK, BOOST_RECOVERY_SHIFT));
    regmap_write(pll->boost, BOOST_BOOST_CON, HIWORD_UPDATE(0, BOOST_SW_CTRL_MASK, BOOST_SW_CTRL_SHIFT));
}

/**
 * @brief 按低频阈值调整 boost 核心分频并记录备份 PLL 频率。
 *
 * boost 未使能或备份频率已等于 prate 时直接返回；备份 PLL 用途为
 * TARGET 时也直接返回，代码中该分支保留 todo 标记。当低频阈值非 0
 * 且 prate 高于该阈值时，用向上取整除法算出分频减一的值写入
 * BOOST_CLK_CON 的 CORE_DIV 位段，并把 prate 记录为新的备份频率。
 *
 * @param[in] hw PLL 时钟对象，为空时直接返回。
 * @param[in] prate 当前 PLL 频率，单位 Hz。
 */
void rockchip_boost_add_core_div(struct clock_hw *hw, uint64_t prate)
{
    struct rockchip_clock_pll *pll;
    uint32_t                   div;

    if (!hw) {
        return;
    }

    pll = to_rockchip_clock_pll(hw);

    if (!pll->boost_enabled || pll->boost_backup_pll_rate == prate) {
        return;
    }

    /* todo */
    if (pll->boost_backup_pll_usage == BOOST_BACKUP_PLL_USAGE_TARGET) {
        return;
    }

    /*
     * cpu clock rate should be less than or equal to
     * low rate when change pll rate in boost module
     */
    if (pll->boost_low_rate && prate > pll->boost_low_rate) {
        div = DIV_ROUND_UP(prate, pll->boost_low_rate) - 1;
        regmap_write(pll->boost, BOOST_CLK_CON, HIWORD_UPDATE(div, BOOST_CORE_DIV_MASK, BOOST_CORE_DIV_SHIFT));
        pll->boost_backup_pll_rate = prate;
    }
}

#ifdef CONFIG_DEBUG_FS
#include <linux/debugfs.h>

/**
 * @brief 输出 boost 运行统计信息。
 *
 * 打印表头与 PLL 名称，读取切换次数、两个 32 位高频计数并拼成 64 位
 * 总计数，总计数除以 24 得到高频时间；再读取短切换次数、统计阈值与
 * 切换阈值，按固定列宽输出一行统计。
 *
 * @param[in] s seq_file 对象，private 字段指向 PLL 私有结构。
 * @param[in] data 未使用的额外参数。
 * @return 恒返回 0。
 */
static int boost_summary_show(struct seq_file *s, void *data)
{
    struct rockchip_clock_pll *pll         = (struct rockchip_clock_pll *)s->private;
    uint32_t                   boost_count = 0;
    uint32_t                   freq_cnt0 = 0, freq_cnt1 = 0;
    uint64_t                   freq_cnt = 0, high_freq_time = 0;
    uint32_t                   short_count = 0, short_threshold = 0;
    uint32_t                   interval_time = 0;

    seq_puts(s, " device    boost_count   high_freq_count  high_freq_time  short_count  short_threshold  interval_count\n");
    seq_puts(s, "------------------------------------------------------------------------------------------------------\n");
    seq_printf(s, " %s\n", clock_hw_get_name(&pll->hw));

    regmap_read(pll->boost, BOOST_SWITCH_CNT, &boost_count);

    regmap_read(pll->boost, BOOST_HIGH_PERF_CNT0, &freq_cnt0);
    regmap_read(pll->boost, BOOST_HIGH_PERF_CNT1, &freq_cnt1);
    freq_cnt       = ((uint64_t)freq_cnt1 << 32) + (uint64_t)freq_cnt0;
    high_freq_time = freq_cnt;
    do_div(high_freq_time, 24);

    regmap_read(pll->boost, BOOST_SHORT_SWITCH_CNT, &short_count);
    regmap_read(pll->boost, BOOST_STATIS_THRESHOLD, &short_threshold);
    regmap_read(pll->boost, BOOST_SWITCH_THRESHOLD, &interval_time);

    seq_printf(s, "%22u %17llu %15llu %12u %16u %15u\n", boost_count, freq_cnt, high_freq_time, short_count, short_threshold, interval_time);

    return 0;
}

/**
 * @brief 打开 boost 统计文件。
 *
 * 以 inode 的 private 字段作为私有数据，调用 single_open 注册
 * boost_summary_show 作为读取回调。
 *
 * @param[in] inode 文件 inode。
 * @param[in] file 打开的文件对象。
 * @return single_open 的返回值，0 表示成功。
 */
static int boost_summary_open(struct inode *inode, struct file *file)
{
    return single_open(file, boost_summary_show, inode->i_private);
}

static const struct file_operations boost_summary_fops = {
    .open    = boost_summary_open,
    .read    = seq_read,
    .llseek  = seq_lseek,
    .release = single_release,
};

/**
 * @brief 输出 boost 配置信息。
 *
 * 打印 boost 使能状态、低频阈值与高频阈值。
 *
 * @param[in] s seq_file 对象，private 字段指向 PLL 私有结构。
 * @param[in] data 未使用的额外参数。
 * @return 恒返回 0。
 */
static int boost_config_show(struct seq_file *s, void *data)
{
    struct rockchip_clock_pll *pll = (struct rockchip_clock_pll *)s->private;

    seq_printf(s, "boost_enabled:   %d\n", pll->boost_enabled);
    seq_printf(s, "boost_low_rate:  %lu\n", pll->boost_low_rate);
    seq_printf(s, "boost_high_rate: %lu\n", pll->boost_high_rate);

    return 0;
}

/**
 * @brief 打开 boost 配置文件。
 *
 * @param[in] inode 文件 inode，其 private 字段作为私有数据。
 * @param[in] file 打开的文件对象。
 * @return single_open 的返回值，0 表示成功。
 */
static int boost_config_open(struct inode *inode, struct file *file)
{
    return single_open(file, boost_config_show, inode->i_private);
}

static const struct file_operations boost_config_fops = {
    .open    = boost_config_open,
    .read    = seq_read,
    .llseek  = seq_lseek,
    .release = single_release,
};

/**
 * @brief 为一个 PLL 创建 boost 调试文件。
 *
 * 在给定的调试根目录下按 PLL 名称查找子目录，找不到则返回 -ENOMEM；
 * 随后依次创建只读的 boost_summary 与 boost_config 文件，任一创建
 * 失败都打印错误并返回 -ENOMEM。
 *
 * @param[in] pll PLL 私有结构。
 * @param[in] rootdir 调试文件系统的 clk 目录。
 * @return 成功返回 0，查找目录或创建文件失败返回 -ENOMEM。
 * @note 第二个文件创建失败时，第一个已创建的节点没有删除，属代码现状，
 *       本批仅登记不改。
 */
static int boost_debug_create_one(struct rockchip_clock_pll *pll, struct dentry *rootdir)
{
    struct dentry *pdentry, *d;

    pdentry = debugfs_lookup(clock_hw_get_name(&pll->hw), rootdir);

    if (!pdentry) {
        pr_err("%s: failed to lookup %s dentry\n", __func__, clock_hw_get_name(&pll->hw));
        return -ENOMEM;
    }

    d = debugfs_create_file("boost_summary", 0444, pdentry, pll, &boost_summary_fops);

    if (!d) {
        pr_err("%s: failed to create boost_summary file\n", __func__);
        return -ENOMEM;
    }

    d = debugfs_create_file("boost_config", 0444, pdentry, pll, &boost_config_fops);

    if (!d) {
        pr_err("%s: failed to create boost config file\n", __func__);
        return -ENOMEM;
    }

    return 0;
}

/**
 * @brief 延迟初始化 boost 调试文件。
 *
 * 查找调试文件系统的 clk 目录，找不到则返回 -ENOMEM；随后加锁遍历
 * 全局 boost 链表，为每个 PLL 创建调试文件，最后解锁并返回 0。
 *
 * @return 成功返回 0，找不到 clk 目录返回 -ENOMEM。
 */
static int __init boost_debug_init(void)
{
    struct rockchip_clock_pll *pll;
    struct dentry             *rootdir;

    rootdir = debugfs_lookup("clk", NULL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!rootdir) {
        pr_err("%s: failed to lookup clk dentry\n", __func__);
        return -ENOMEM;
    }

    mutex_lock(&clock_boost_lock);

    hlist_for_each_entry(pll, &clock_boost_list, debug_node) boost_debug_create_one(pll, rootdir);

    mutex_unlock(&clock_boost_lock);

    return 0;
}

late_initcall(boost_debug_init);
#endif
