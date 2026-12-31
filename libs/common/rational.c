/**
 * @file libs/common/rational.c
 * @brief 中文简要说明
 */
// SPDX-License-Identifier: GPL-2.0
/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file rational.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 有理分数 (rational fraction) API 实现
 *
 * The source has been largely adapted from:
 * linux/lib/rational.c
 *
 * rational fractions
 *
 * Copyright (C) 2009 emlix GmbH, Oskar Schirmer <oskar@scara.com>
 *
 * helper functions when coping with rational numbers
 *
 * The original code is licensed under the GPL.
 */

#include <libs/mathlib.h>
#include <libs/rational.h>

/**
 * @brief 在分子、分母上限约束下计算给定分数的最佳有理逼近
 *
 * @details 按连分数展开逐项迭代: 维护相邻两个渐近分数 n0/d0 与 n1/d1,
 *          每一项用辗转相除得到的商 a 递推, 一旦 n1 或 d1 超过上限
 *          就回退到上一项作为结果。典型用途是把频率比 (如 3.1415)
 *          映射到寄存器位宽受限的 PLL 分频值。
 *
 * @param[in] given_numerator 目标分数的分子
 * @param[in] given_denominator 目标分数的分母
 * @param[in] max_numerator 允许的最大分子
 * @param[in] max_denominator 允许的最大分母
 * @param[out] best_numerator 返回的最佳逼近分子
 * @param[out] best_denominator 返回的最佳逼近分母
 *
 * @note 当 given_denominator 为 0 时不报错, 直接返回初始的 1/1,
 *       调用者需自行保证分母非零。属代码现状，本批仅登记不改。
 */

void rational_best_approximation(
    uint64_t given_numerator, uint64_t given_denominator, uint64_t max_numerator, uint64_t max_denominator, uint64_t *best_numerator,
    uint64_t *best_denominator)
{
    uint64_t n, d, n0, d0, n1, d1;
    n  = given_numerator;
    d  = given_denominator;
    n0 = d1 = 0;
    n1 = d0 = 1;

    for (;;) {
        uint64_t t, a;

        if ((n1 > max_numerator) || (d1 > max_denominator)) {
            n1 = n0;
            d1 = d0;
            break;
        }

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (d == 0) {
            break;
        }

        t  = d;
        a  = (uint64_t)udiv64(n, d);
        d  = (uint64_t)umod64(n, d);
        n  = t;
        t  = n0 + a * n1;
        n0 = n1;
        n1 = t;
        t  = d0 + a * d1;
        d0 = d1;
        d1 = t;
    }

    *best_numerator   = n1;
    *best_denominator = d1;
}
