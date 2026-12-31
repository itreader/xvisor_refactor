/**
 * Copyright (c) 2012 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file icst.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief calculate clocks/divisors for the ICST307 clock generator
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * arch/arm/common/icst.c
 *
 *  Copyright (C) 2003 Deep Blue Solutions, Ltd, All Rights Reserved.
 *
 *  Support functions for calculating clocks/divisors for the ICST
 *  clock generators.  See http://www.idt.com/ for more information
 *  on these devices.
 *
 * The original code is licensed under the GPL.
 */

#include <asm/hardware/icst.h>
#include <libs/mathlib.h>

/*
 * ICST307/ICST525 每个输出分频编码 s 对应的实际分频值。
 * ICST307 与 ICST525 在 s=6 时不同，因此各有一张表。
 */
const unsigned char icst307_s2div[8] = {10, 2, 8, 4, 5, 7, 3, 6};
const unsigned char icst525_s2div[8] = {10, 2, 8, 4, 5, 7, 9, 6};

/**
 * @brief 由 V/R/S 参数计算 ICST 输出频率
 *
 * @details 按参考频率乘 2、乘 (v+8)，再除以 (r+2) 与 s 对应分频值的乘积。
 *
 * @param[in] p   该 ICST 实例的参数表
 * @param[in] vco VCO 的 V/R/S 取值
 * @return 输出频率（Hz）
 */
uint64_t icst_hz(const struct icst_params *p, struct icst_vco vco)
{
    return udiv32(p->ref * 2 * (vco.v + 8), ((vco.r + 2) * p->s2div[vco.s]));
}

/*
 * 按分频值升序排列的 s 编码查找表，供反解时从最小分频开始尝试。
 */
const unsigned char icst307_idx2s[8] = {1, 6, 3, 4, 7, 5, 2, 0};
const unsigned char icst525_idx2s[8] = {1, 3, 4, 7, 5, 2, 6, 0};

/**
 * @brief 为期望频率反解最接近的 V/R/S 组合
 *
 * @details 先按升序分频表挑选使 VCO 输出落在 vco_min..vco_max 的 s；再遍历
 *          参考分频 r，按四舍五入求出 v，超出 vd_min..vd_max 的组合跳过，
 *          取频差最小者；频差为 0 时提前结束。
 *
 * @param[in] p    该 ICST 实例的参数表
 * @param[in] freq 期望输出频率
 * @return 解出的 V/R/S；没有任何分频能让 VCO 落入合法区间时，返回以
 *         最大参考/输出分频填充的初始值
 *
 * @note 频差用 int 保存，而 f_pll 与 f 都是 64 位量，频差很大时会被截断，
 *       可能误选组合。属代码现状，本批仅登记不改。
 */
struct icst_vco icst_hz_to_vco(const struct icst_params *p, uint64_t freq)
{
    struct icst_vco vco = {.s = 1, .v = p->vd_max, .r = p->rd_max};
    uint64_t        f;
    uint32_t        i = 0, rd, best = (uint32_t)-1;

    /*
     * First, find the PLL output divisor such
     * that the PLL output is within spec.
     */
    do {
        f = freq * p->s2div[p->idx2s[i]];

        if (f > p->vco_min && f <= p->vco_max) {
            break;
        }

        i++;
    } while (i < 8);

    if (i == 8) {
        return vco;
    }

    vco.s = p->idx2s[i];

    /*
     * Now find the closest divisor combination
     * which gives a PLL output of 'f'.
     */
    for (rd = p->rd_min; rd <= p->rd_max; rd++) {
        uint64_t fref_div, f_pll;
        uint32_t vd;
        int      f_diff;

        fref_div = udiv32((2 * p->ref), rd);

        vd       = udiv32((f + fref_div / 2), fref_div);

        if (vd < p->vd_min || vd > p->vd_max) {
            continue;
        }

        f_pll  = fref_div * vd;
        f_diff = f_pll - f;

        if (f_diff < 0) {
            f_diff = -f_diff;
        }

        if ((unsigned)f_diff < best) {
            vco.v = vd - 8;
            vco.r = rd - 2;

            /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (f_diff == 0) {
                break;
            }

            best = f_diff;
        }
    }

    return vco;
}
