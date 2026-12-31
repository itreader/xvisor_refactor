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
 * @file icst.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief calculate clocks/divisors for the ICST307 clock generator
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * arch/arm/include/asm/hardware/icst.h
 *
 *  Copyright (C) 2003 Deep Blue Solutions, Ltd, All Rights Reserved.
 *
 *  Support functions for calculating clocks/divisors for the ICST
 *  clock generators.  See http://www.idt.com/ for more information
 *  on these devices.
 *
 * The original code is licensed under the GPL.
 */
#ifndef __ICST_H__
#define __ICST_H__

struct icst_params {
    uint64_t             ref;
    uint64_t             vco_max; /* inclusive */
    uint64_t             vco_min; /* exclusive */
    unsigned short       vd_min;  /* inclusive */
    unsigned short       vd_max;  /* inclusive */
    unsigned char        rd_min;  /* inclusive */
    unsigned char        rd_max;  /* inclusive */
    const unsigned char *s2div;   /* chip specific s2div array */
    const unsigned char *idx2s;   /* chip specific idx2s array */
};

struct icst_vco {
    unsigned short v;
    unsigned char  r;
    unsigned char  s;
};

/**
 * @brief 由 VCO 分频设置计算 ICST 时钟发生器的输出频率
 *
 * @param p 芯片相关的 ICST 参数表（参考频率、VCO 上下限、分频范围与查表数组）
 * @param vco 待换算的 VCO 分频设置（v、r、s 三个寄存器字段，按值传递）
 *
 * @return 输出频率，单位 Hz，即 ref * 2 * (v + 8) / ((r + 2) * s2div[s])
 */
uint64_t        icst_hz(const struct icst_params *p, struct icst_vco vco);

/**
 * @brief 由期望输出频率反求最接近的 VCO 分频设置
 *
 * @param p 芯片相关的 ICST 参数表（参考频率、VCO 上下限、分频范围与查表数组）
 * @param freq 期望的输出频率，单位 Hz
 *
 * @return 使实际频率与期望频率误差最小的 vco 设置；若没有任何输出分频
 *         能让 VCO 落在允许范围内，则返回默认值 { .s = 1, .v = vd_max,
 *         .r = rd_max }
 *
 * @details 先用 idx2s/s2div 查表找到使 VCO 频率落在 (vco_min, vco_max]
 *          区间的输出分频，再在 [rd_min, rd_max] 内遍历 r，按
 *          vd = (f + fref_div/2) / fref_div 求出最接近的 v/r 组合。
 */
struct icst_vco icst_hz_to_vco(const struct icst_params *p, uint64_t freq);

/*
 * ICST307 VCO frequency must be between 6MHz and 200MHz (3.3 or 5V).
 * This frequency is pre-output divider.
 */
#define ICST307_VCO_MIN 6000000
#define ICST307_VCO_MAX 200000000

extern const unsigned char icst307_s2div[];
extern const unsigned char icst307_idx2s[];

/*
 * ICST525 VCO frequency must be between 10MHz and 200MHz (3V) or 320MHz (5V).
 * This frequency is pre-output divider.
 */
#define ICST525_VCO_MIN    10000000
#define ICST525_VCO_MAX_3V 200000000
#define ICST525_VCO_MAX_5V 320000000

extern const unsigned char icst525_s2div[];
extern const unsigned char icst525_idx2s[];

#endif /* __ICST_H__ */
