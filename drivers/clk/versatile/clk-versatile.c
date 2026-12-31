/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file clk-versatile.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM Versatile boards clock implementation
 */
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/platform_data/clk-versatile.h>

#include "clk-icst.h"

#define VERSATILE_SYS_OSC4_OFFSET 0x1C
#define VERSATILE_SYS_LOCK_OFFSET 0x20

/*
 * Implementation of the ARM Versatile clock trees.
 */

/*
 * Versatile OSC4 的 ICST307 参数表，参考频率 24MHz。
 */
static const struct icst_params versatile_oscvco_params = {
    .ref     = 24000000,
    .vco_max = ICST307_VCO_MAX,
    .vco_min = ICST307_VCO_MIN,
    .vd_min  = 4 + 8,
    .vd_max  = 511 + 8,
    .rd_min  = 1 + 2,
    .rd_max  = 127 + 2,
    .s2div   = icst307_s2div,
    .idx2s   = icst307_idx2s,
};

/*
 * OSC4 描述：参数表与 OSC4/LOCK 寄存器偏移。
 */
static const struct clock_icst_desc __initdata versatile_osc4_desc = {
    .params      = &versatile_oscvco_params,
    .vco_offset  = VERSATILE_SYS_OSC4_OFFSET,
    .lock_offset = VERSATILE_SYS_LOCK_OFFSET,
};

/**
 * @brief 建立 Versatile 开发板的时钟树
 *
 * @details 用 OSC4 寄存器偏移注册 ICST VCO 时钟，并为 CLCD 控制器登记
 *          一个同名别名。
 *
 * @param[in] sysbase 系统控制器寄存器基址
 *
 * @note icst_clock_register 的返回值未检查，注册失败时会把错误指针交给
 *       clock_register_clockdev。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
void __init versatile_clock_init(void *sysbase)
{
    struct clk *clk;

    /* ICST VCO clock */
    clk = icst_clock_register(NULL, &versatile_osc4_desc, "osc4", NULL, sysbase);

    /* FIXME: Dummy clocks to force match with device tree node names */
    clock_register_clockdev(clk, NULL, "clcd");
}
