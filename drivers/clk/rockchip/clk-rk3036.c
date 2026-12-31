/**
 * @file drivers/clk/rockchip/clk-rk3036.c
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
 * @file clk-rk3036.c
 * @brief Rockchip RK3036 时钟控制器（CRU）的时钟表与初始化。
 *
 * 文件给出 RK3036 的 PLL 速率表、CPU 频率与分频表、各路复用/分频/门控
 * 时钟描述符，并在 rk3036_clock_init 中完成 PLL、分支时钟、ARMCLK、
 * 软复位与重启通知的注册。
 */

#include <dt-bindings/clock/rk3036-cru.h>
#include <linux/clk-provider.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/syscore_ops.h>
#include "clk.h"

#define RK3036_GRF_SOC_STATUS0      0x14c
#define RK3036_UART_FRAC_MAX_PRATE  600000000
#define RK3036_I2S_FRAC_MAX_PRATE   600000000
#define RK3036_SPDIF_FRAC_MAX_PRATE 600000000

/**
 * @enum rk3036_plls
 * @brief RK3036 三路 PLL 在 rk3036_pll_clocks 数组中的下标。
 *
 * - apll：应用处理器 PLL，供 ARMCLK 使用，带完整速率表。
 * - dpll：DDR PLL，速率表为空，按硬件当前配置工作。
 * - gpll：通用 PLL，供外设与总线使用，带完整速率表并启用速率同步标志。
 */
enum rk3036_plls {
    apll,
    dpll,
    gpll,
};

/*
 * RK3036 的 PLL 速率表，按频率从高到低排列，最后一项是 rate 为 0 的哨兵。
 * 每个条目由 RK3036_PLL_RATE 展开为 rate、refdiv、fbdiv、postdiv1、postdiv2、
 * dsmpd 与 frac 七个字段：输出频率等于 24MHz 乘 fbdiv 再除以 refdiv 与两级
 * 后分频之积；dsmpd 为 1 表示小数分频关闭，frac 为小数部分。
 */
static struct rockchip_pll_rate_table rk3036_pll_rates[] = {
    /* _mhz, _refdiv, _fbdiv, _postdiv1, _postdiv2, _dsmpd, _frac */
    RK3036_PLL_RATE(1608000000, 1, 67, 1, 1, 1, 0),
    RK3036_PLL_RATE(1584000000, 1, 66, 1, 1, 1, 0),
    RK3036_PLL_RATE(1560000000, 1, 65, 1, 1, 1, 0),
    RK3036_PLL_RATE(1536000000, 1, 64, 1, 1, 1, 0),
    RK3036_PLL_RATE(1512000000, 1, 63, 1, 1, 1, 0),
    RK3036_PLL_RATE(1488000000, 1, 62, 1, 1, 1, 0),
    RK3036_PLL_RATE(1464000000, 1, 61, 1, 1, 1, 0),
    RK3036_PLL_RATE(1440000000, 1, 60, 1, 1, 1, 0),
    RK3036_PLL_RATE(1416000000, 1, 59, 1, 1, 1, 0),
    RK3036_PLL_RATE(1392000000, 1, 58, 1, 1, 1, 0),
    RK3036_PLL_RATE(1368000000, 1, 57, 1, 1, 1, 0),
    RK3036_PLL_RATE(1344000000, 1, 56, 1, 1, 1, 0),
    RK3036_PLL_RATE(1320000000, 1, 55, 1, 1, 1, 0),
    RK3036_PLL_RATE(1296000000, 1, 54, 1, 1, 1, 0),
    RK3036_PLL_RATE(1272000000, 1, 53, 1, 1, 1, 0),
    RK3036_PLL_RATE(1248000000, 1, 52, 1, 1, 1, 0),
    RK3036_PLL_RATE(1200000000, 1, 50, 1, 1, 1, 0),
    RK3036_PLL_RATE(1188000000, 2, 99, 1, 1, 1, 0),
    RK3036_PLL_RATE(1104000000, 1, 46, 1, 1, 1, 0),
    RK3036_PLL_RATE(1100000000, 12, 550, 1, 1, 1, 0),
    RK3036_PLL_RATE(1008000000, 1, 84, 2, 1, 1, 0),
    RK3036_PLL_RATE(1000000000, 6, 500, 2, 1, 1, 0),
    RK3036_PLL_RATE(984000000, 1, 82, 2, 1, 1, 0),
    RK3036_PLL_RATE(960000000, 1, 80, 2, 1, 1, 0),
    RK3036_PLL_RATE(936000000, 1, 78, 2, 1, 1, 0),
    RK3036_PLL_RATE(912000000, 1, 76, 2, 1, 1, 0),
    RK3036_PLL_RATE(900000000, 4, 300, 2, 1, 1, 0),
    RK3036_PLL_RATE(888000000, 1, 74, 2, 1, 1, 0),
    RK3036_PLL_RATE(864000000, 1, 72, 2, 1, 1, 0),
    RK3036_PLL_RATE(840000000, 1, 70, 2, 1, 1, 0),
    RK3036_PLL_RATE(816000000, 1, 68, 2, 1, 1, 0),
    RK3036_PLL_RATE(800000000, 6, 400, 2, 1, 1, 0),
    RK3036_PLL_RATE(700000000, 6, 350, 2, 1, 1, 0),
    RK3036_PLL_RATE(696000000, 1, 58, 2, 1, 1, 0),
    RK3036_PLL_RATE(600000000, 1, 75, 3, 1, 1, 0),
    RK3036_PLL_RATE(594000000, 2, 99, 2, 1, 1, 0),
    RK3036_PLL_RATE(504000000, 1, 63, 3, 1, 1, 0),
    RK3036_PLL_RATE(500000000, 6, 250, 2, 1, 1, 0),
    RK3036_PLL_RATE(408000000, 1, 68, 2, 2, 1, 0),
    RK3036_PLL_RATE(312000000, 1, 52, 2, 2, 1, 0),
    RK3036_PLL_RATE(216000000, 1, 72, 4, 2, 1, 0),
    RK3036_PLL_RATE(96000000, 1, 64, 4, 4, 1, 0),
    {/* sentinel */},
};

/*
 * CLKSEL_CON(1) 中各分频字段的掩码与移位：PERI 位于第 3 到 0 位，ACLK 位于
 * 第 6 到 4 位，HCLK 位于第 9 到 8 位，PCLK 位于第 14 到 12 位；CPU 分频位于
 * CLKSEL_CON(0) 第 12 到 8 位。这些常量只描述位段，真正写入需配合高 16 位
 * 写使能掩码。
 */
#define RK3036_DIV_CPU_MASK   0x1f
#define RK3036_DIV_CPU_SHIFT  8

#define RK3036_DIV_PERI_MASK  0xf
#define RK3036_DIV_PERI_SHIFT 0
#define RK3036_DIV_ACLK_MASK  0x7
#define RK3036_DIV_ACLK_SHIFT 4
#define RK3036_DIV_HCLK_MASK  0x3
#define RK3036_DIV_HCLK_SHIFT 8
#define RK3036_DIV_PCLK_MASK  0x7
#define RK3036_DIV_PCLK_SHIFT 12

/*
 * 构造 CPU 频率表中的一条分频设置：reg 指向 CLKSEL_CON(1)，val 用
 * HIWORD_UPDATE 生成，把分频值放到低 16 位、把同宽度的掩码放到高 16 位，
 * 这样一次写寄存器只修改 PERI 分频位段，其余位保持不变。
 */
#define RK3036_CLKSEL1(_core_periph_div)                                                                                                             \
    {                                                                                                                                                \
        .reg = RK2928_CLKSEL_CON(1), .val = HIWORD_UPDATE(_core_periph_div, RK3036_DIV_PERI_MASK, RK3036_DIV_PERI_SHIFT)                             \
    }

/*
 * 构造 CPU 频率表条目：prate 为目标主频，divs 数组里存放该频率下需要同步
 * 更新的分频寄存器与值。RK3036 只维护一项，即 CLKSEL_CON(1) 的 PERI 分频。
 */
#define RK3036_CPUCLK_RATE(_prate, _core_periph_div)                                                                                                 \
    {                                                                                                                                                \
        .prate = _prate,                                                                                                                             \
        .divs  = {                                                                                                                                   \
            RK3036_CLKSEL1(_core_periph_div),                                                                                                       \
        },                                                                                                                                          \
    }

/*
 * RK3036 的 CPU 频率与配套分频表，频率由高到低排列。切换主频时驱动会按
 * prate 查找条目并写入对应的 CLKSEL_CON(1) 分频值，PERI 分频固定为 4，
 * 使外设总线频率随主频变化保持在允许范围内。
 */
static struct rockchip_cpuclock_rate_table rk3036_cpuclock_rates[] __initdata = {
    RK3036_CPUCLK_RATE(1200000000, 4), RK3036_CPUCLK_RATE(1008000000, 4), RK3036_CPUCLK_RATE(816000000, 4),
    RK3036_CPUCLK_RATE(600000000, 4),  RK3036_CPUCLK_RATE(408000000, 4),  RK3036_CPUCLK_RATE(312000000, 4),
};

/*
 * ARMCLK 的寄存器布局描述：core_reg 指向 CLKSEL_CON(0)；div_core_shift 为 0、
 * div_core_mask 为 0x1f，对应核心分频位段；mux_core_shift 为 7、掩码为 1，
 * 取 0 选择主时钟 apll，取 1 选择备用时钟 gpll_armclk。
 */
static const struct rockchip_cpuclock_reg_data rk3036_cpuclock_data = {
    .core_reg       = RK2928_CLKSEL_CON(0),
    .div_core_shift = 0,
    .div_core_mask  = 0x1f,
    .mux_core_alt   = 1,
    .mux_core_main  = 0,
    .mux_core_shift = 7,
    .mux_core_mask  = 0x1,
};

/*
 * 各时钟的父时钟名数组，数组下标即复用器寄存器中的取值。PNAME 宏把每个
 * 数组定义为静态常量字符指针数组并放入 init 段，供分支描述符引用。
 */
PNAME(mux_pll_p)                                                = {"xin24m", "xin24m"};

PNAME(mux_armclock_p)                                           = {"apll", "gpll_armclk"};
PNAME(mux_busclock_p)                                           = {"dummy_apll", "dpll_cpu", "gpll_cpu"};
PNAME(mux_ddrphy_p)                                             = {"dpll_ddr", "gpll_ddr"};
PNAME(mux_pll_src_apll_dpll_gpll_p)                             = {"apll", "dpll", "gpll"};
PNAME(mux_pll_src_dmyapll_dpll_gpll_p)                          = {"dummy_apll", "dpll", "gpll"};

PNAME(mux_timer_p)                                              = {"xin24m", "pclock_peri_src"};

PNAME(mux_pll_src_dmyapll_dpll_gpll_usb480m_p)                  = {"dummy_apll", "dpll", "gpll", "usb480m"};

PNAME(mux_mmc_src_p)                                            = {"dummy_apll", "dpll", "gpll", "xin24m"};
PNAME(mux_i2s_pre_p)                                            = {"i2s_src", "i2s_frac", "ext_i2s", "xin12m"};
PNAME(mux_i2s_clockout_p)                                       = {"i2s_pre", "xin12m"};
PNAME(mux_spdif_p)                                              = {"spdif_src", "spdif_frac", "xin12m"};
PNAME(mux_uart0_p)                                              = {"uart0_src", "uart0_frac", "xin24m"};
PNAME(mux_uart1_p)                                              = {"uart1_src", "uart1_frac", "xin24m"};
PNAME(mux_uart2_p)                                              = {"uart2_src", "uart2_frac", "xin24m"};
PNAME(mux_mac_p)                                                = {"mac_pll_src", "rmii_clockin"};
PNAME(mux_dclock_p)                                             = {"dclock_lcdc", "dclock_cru"};

/*
 * 三路 PLL 的描述符数组，下标与 enum rk3036_plls 一致。每个 PLL 条目记录
 * 类型 pll_rk3036、平台时钟编号、名字、父时钟名数组、标志、PLL_CON 偏移、
 * MODE_CON 偏移与模式位、锁定状态位，以及可选的速率表；GPLL 带
 * ROCKCHIP_PLL_SYNC_RATE，表示改频时要按速率表校正参数。
 */
static struct rockchip_pll_clock rk3036_pll_clocks[] __initdata = {
    [apll] = PLL(pll_rk3036, PLL_APLL, "apll", mux_pll_p, 0, RK2928_PLL_CON(0), RK2928_MODE_CON, 0, 5, 0, rk3036_pll_rates),
    [dpll] = PLL(pll_rk3036, PLL_DPLL, "dpll", mux_pll_p, 0, RK2928_PLL_CON(4), RK2928_MODE_CON, 4, 4, 0, NULL),
    [gpll] = PLL(pll_rk3036, PLL_GPLL, "gpll", mux_pll_p, 0, RK2928_PLL_CON(12), RK2928_MODE_CON, 12, 6, ROCKCHIP_PLL_SYNC_RATE, rk3036_pll_rates),
};

/*
 * 分支时钟的通用标志组合：
 * - MFLAGS 为复用器高位掩码写，修改复用选择时只影响目标位段。
 * - DFLAGS 为分频器高位掩码写，修改分频值时只影响目标位段。
 * - GFLAGS 同时启用门控高位掩码写与“写 1 关闭门控”的极性。
 */
#define MFLAGS CLK_MUX_HIWORD_MASK
#define DFLAGS CLK_DIVIDER_HIWORD_MASK
#define GFLAGS (CLK_GATE_HIWORD_MASK | CLK_GATE_SET_TO_DISABLE)

/*
 * 小数分频器的后级复用器描述符：在对应 CLKSEL_CON 的第 8 位起取 2 位宽，
 * 在源时钟、小数分频输出与 12MHz 或 24MHz 晶振之间选择，并带
 * CLK_SET_RATE_PARENT，改频时允许向上游传播。
 */
static struct rockchip_clock_branch rk3036_uart0_fracmux __initdata =
    MUX(SCLK_UART0, "sclock_uart0", mux_uart0_p, CLK_SET_RATE_PARENT, RK2928_CLKSEL_CON(13), 8, 2, MFLAGS);

static struct rockchip_clock_branch rk3036_uart1_fracmux __initdata =
    MUX(SCLK_UART1, "sclock_uart1", mux_uart1_p, CLK_SET_RATE_PARENT, RK2928_CLKSEL_CON(14), 8, 2, MFLAGS);

static struct rockchip_clock_branch rk3036_uart2_fracmux __initdata =
    MUX(SCLK_UART2, "sclock_uart2", mux_uart2_p, CLK_SET_RATE_PARENT, RK2928_CLKSEL_CON(15), 8, 2, MFLAGS);

static struct rockchip_clock_branch rk3036_i2s_fracmux __initdata =
    MUX(SCLK_I2S_PRE, "i2s_pre", mux_i2s_pre_p, CLK_SET_RATE_PARENT, RK2928_CLKSEL_CON(3), 8, 2, MFLAGS);

static struct rockchip_clock_branch rk3036_spdif_fracmux __initdata =
    MUX(SCLK_SPDIF, "sclock_spdif", mux_spdif_p, 0, RK2928_CLKSEL_CON(5), 8, 2, MFLAGS);

/*
 * RK3036 的主分支时钟表，按芯片时钟架构图分组。条目类型包括：
 * - GATE：在 CLKGATE_CON 的指定偏移与位号上创建门控，GFLAGS 提供高位掩码。
 * - COMPOSITE：同一 CLKSEL_CON 内复用器加后级分频器，再挂一个门控。
 * - COMPOSITE_NOMUX、COMPOSITE_NODIV：省略复用器或分频器的简化组合。
 * - COMPOSITE_FRACMUX：小数分频器加输出复用器，末尾给出父时钟最大频率。
 * - DIV、FACTOR、FACTOR_GATE：纯分频器、固定比例因子与带门控的比例因子。
 * 寄存器偏移统一由 RK2928_CLKSEL_CON、RK2928_CLKGATE_CON 等宏换算。
 */
static struct rockchip_clock_branch rk3036_clock_branches[] __initdata = {
    /*
     * Clock-Architecture Diagram 1
     */

    GATE(0, "gpll_armclk", "gpll", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(0), 6, GFLAGS),

    FACTOR(0, "xin12m", "xin24m", 0, 1, 2),

    /*
     * Clock-Architecture Diagram 2
     */

    GATE(0, "dpll_ddr", "dpll", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(0), 2, GFLAGS),
    GATE(0, "gpll_ddr", "gpll", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(0), 8, GFLAGS),
    COMPOSITE_NOGATE(0, "ddrphy2x", mux_ddrphy_p, CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(26), 8, 1, MFLAGS, 0, 2, DFLAGS | CLK_DIVIDER_POWER_OF_TWO),
    FACTOR(0, "ddrphy", "ddrphy2x", 0, 1, 2),

    COMPOSITE_NOMUX(
        0, "pclock_dbg", "armclk", CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(1), 0, 4, DFLAGS | CLK_DIVIDER_READ_ONLY, RK2928_CLKGATE_CON(0), 7, GFLAGS),
    COMPOSITE_NOMUX(
        0, "aclock_core_pre", "armclk", CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(1), 4, 3, DFLAGS | CLK_DIVIDER_READ_ONLY, RK2928_CLKGATE_CON(0), 7,
        GFLAGS),

    GATE(0, "dpll_cpu", "dpll", 0, RK2928_CLKGATE_CON(10), 8, GFLAGS),
    GATE(0, "gpll_cpu", "gpll", 0, RK2928_CLKGATE_CON(0), 1, GFLAGS),
    COMPOSITE_NOGATE(0, "aclock_cpu_src", mux_busclock_p, 0, RK2928_CLKSEL_CON(0), 14, 2, MFLAGS, 8, 5, DFLAGS),
    GATE(ACLK_CPU, "aclock_cpu", "aclock_cpu_src", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(0), 3, GFLAGS),
    COMPOSITE_NOMUX(
        PCLK_CPU, "pclock_cpu", "aclock_cpu_src", CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(1), 12, 3, DFLAGS | CLK_DIVIDER_READ_ONLY,
        RK2928_CLKGATE_CON(0), 5, GFLAGS),
    COMPOSITE_NOMUX(
        HCLK_CPU, "hclock_cpu", "aclock_cpu_src", CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(1), 8, 2, DFLAGS | CLK_DIVIDER_READ_ONLY,
        RK2928_CLKGATE_CON(0), 4, GFLAGS),

    COMPOSITE(
        0, "aclock_peri_src", mux_pll_src_dmyapll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(10), 14, 2, MFLAGS, 0, 5, DFLAGS, RK2928_CLKGATE_CON(2), 0,
        GFLAGS),

    GATE(ACLK_PERI, "aclock_peri", "aclock_peri_src", 0, RK2928_CLKGATE_CON(2), 1, GFLAGS),
    DIV(0, "pclock_peri_src", "aclock_peri_src", CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(10), 12, 2, DFLAGS | CLK_DIVIDER_POWER_OF_TWO),
    GATE(PCLK_PERI, "pclock_peri", "pclock_peri_src", 0, RK2928_CLKGATE_CON(2), 3, GFLAGS),
    DIV(0, "hclock_peri_src", "aclock_peri_src", CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(10), 8, 2, DFLAGS | CLK_DIVIDER_POWER_OF_TWO),
    GATE(HCLK_PERI, "hclock_peri", "hclock_peri_src", 0, RK2928_CLKGATE_CON(2), 2, GFLAGS),

    COMPOSITE_NODIV(
        SCLK_TIMER0, "sclock_timer0", mux_timer_p, CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(2), 4, 1, MFLAGS, RK2928_CLKGATE_CON(1), 0, GFLAGS),
    COMPOSITE_NODIV(
        SCLK_TIMER1, "sclock_timer1", mux_timer_p, CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(2), 5, 1, MFLAGS, RK2928_CLKGATE_CON(1), 1, GFLAGS),
    COMPOSITE_NODIV(
        SCLK_TIMER2, "sclock_timer2", mux_timer_p, CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(2), 6, 1, MFLAGS, RK2928_CLKGATE_CON(2), 4, GFLAGS),
    COMPOSITE_NODIV(
        SCLK_TIMER3, "sclock_timer3", mux_timer_p, CLK_IGNORE_UNUSED, RK2928_CLKSEL_CON(2), 7, 1, MFLAGS, RK2928_CLKGATE_CON(2), 5, GFLAGS),

    MUX(0, "uart_pll_clock", mux_pll_src_dmyapll_dpll_gpll_usb480m_p, 0, RK2928_CLKSEL_CON(13), 10, 2, MFLAGS),
    COMPOSITE_NOMUX(0, "uart0_src", "uart_pll_clock", 0, RK2928_CLKSEL_CON(13), 0, 7, DFLAGS, RK2928_CLKGATE_CON(1), 8, GFLAGS),
    COMPOSITE_NOMUX(0, "uart1_src", "uart_pll_clock", 0, RK2928_CLKSEL_CON(14), 0, 7, DFLAGS, RK2928_CLKGATE_CON(1), 10, GFLAGS),
    COMPOSITE_NOMUX(0, "uart2_src", "uart_pll_clock", 0, RK2928_CLKSEL_CON(15), 0, 7, DFLAGS, RK2928_CLKGATE_CON(1), 12, GFLAGS),
    COMPOSITE_FRACMUX(
        0, "uart0_frac", "uart0_src", CLK_SET_RATE_PARENT, RK2928_CLKSEL_CON(17), 0, RK2928_CLKGATE_CON(1), 9, GFLAGS, &rk3036_uart0_fracmux,
        RK3036_UART_FRAC_MAX_PRATE),
    COMPOSITE_FRACMUX(
        0, "uart1_frac", "uart1_src", CLK_SET_RATE_PARENT, RK2928_CLKSEL_CON(18), 0, RK2928_CLKGATE_CON(1), 11, GFLAGS, &rk3036_uart1_fracmux,
        RK3036_UART_FRAC_MAX_PRATE),
    COMPOSITE_FRACMUX(
        0, "uart2_frac", "uart2_src", CLK_SET_RATE_PARENT, RK2928_CLKSEL_CON(19), 0, RK2928_CLKGATE_CON(1), 13, GFLAGS, &rk3036_uart2_fracmux,
        RK3036_UART_FRAC_MAX_PRATE),

    COMPOSITE(
        ACLK_VCODEC, "aclock_vcodec", mux_pll_src_dmyapll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(32), 14, 2, MFLAGS, 8, 5, DFLAGS, RK2928_CLKGATE_CON(3),
        11, GFLAGS),
    FACTOR_GATE(HCLK_VCODEC, "hclock_vcodec", "aclock_vcodec", 0, 1, 4, RK2928_CLKGATE_CON(3), 12, GFLAGS),

    COMPOSITE(
        ACLK_HEVC, "aclock_hevc", mux_pll_src_dmyapll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(20), 0, 2, MFLAGS, 2, 5, DFLAGS, RK2928_CLKGATE_CON(10), 6,
        GFLAGS),

    COMPOSITE(
        0, "aclock_disp1_pre", mux_pll_src_dmyapll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(31), 14, 2, MFLAGS, 8, 5, DFLAGS, RK2928_CLKGATE_CON(1), 4,
        GFLAGS),
    COMPOSITE(
        0, "hclock_disp_pre", mux_pll_src_dmyapll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(30), 14, 2, MFLAGS, 8, 5, DFLAGS, RK2928_CLKGATE_CON(0), 11,
        GFLAGS),
    COMPOSITE(
        SCLK_LCDC, "dclock_lcdc", mux_pll_src_apll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(28), 0, 2, MFLAGS, 8, 8, DFLAGS, RK2928_CLKGATE_CON(3), 2,
        GFLAGS),

    COMPOSITE_NODIV(0, "sclock_sdmmc_src", mux_mmc_src_p, 0, RK2928_CLKSEL_CON(12), 8, 2, MFLAGS, RK2928_CLKGATE_CON(2), 11, GFLAGS),
    DIV(SCLK_SDMMC, "sclock_sdmmc", "sclock_sdmmc_src", 0, RK2928_CLKSEL_CON(11), 0, 7, DFLAGS),

    COMPOSITE_NODIV(0, "sclock_sdio_src", mux_mmc_src_p, 0, RK2928_CLKSEL_CON(12), 10, 2, MFLAGS, RK2928_CLKGATE_CON(2), 13, GFLAGS),
    DIV(SCLK_SDIO, "sclock_sdio", "sclock_sdio_src", 0, RK2928_CLKSEL_CON(11), 8, 7, DFLAGS),

    COMPOSITE(SCLK_EMMC, "sclock_emmc", mux_mmc_src_p, 0, RK2928_CLKSEL_CON(12), 12, 2, MFLAGS, 0, 7, DFLAGS, RK2928_CLKGATE_CON(2), 14, GFLAGS),

    MMC(SCLK_SDMMC_DRV, "sdmmc_drv", "sclock_sdmmc", RK3036_SDMMC_CON0, 1),
    MMC(SCLK_SDMMC_SAMPLE, "sdmmc_sample", "sclock_sdmmc", RK3036_SDMMC_CON1, 0),

    MMC(SCLK_SDIO_DRV, "sdio_drv", "sclock_sdio", RK3036_SDIO_CON0, 1),
    MMC(SCLK_SDIO_SAMPLE, "sdio_sample", "sclock_sdio", RK3036_SDIO_CON1, 0),

    MMC(SCLK_EMMC_DRV, "emmc_drv", "sclock_emmc", RK3036_EMMC_CON0, 1),
    MMC(SCLK_EMMC_SAMPLE, "emmc_sample", "sclock_emmc", RK3036_EMMC_CON1, 0),

    COMPOSITE(0, "i2s_src", mux_pll_src_dmyapll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(3), 14, 2, MFLAGS, 0, 7, DFLAGS, RK2928_CLKGATE_CON(0), 9, GFLAGS),
    COMPOSITE_FRACMUX(
        SCLK_I2S_FRAC, "i2s_frac", "i2s_src", CLK_SET_RATE_PARENT, RK2928_CLKSEL_CON(7), 0, RK2928_CLKGATE_CON(0), 10, GFLAGS, &rk3036_i2s_fracmux,
        RK3036_I2S_FRAC_MAX_PRATE),
    COMPOSITE_NODIV(SCLK_I2S_OUT, "i2s_clockout", mux_i2s_clockout_p, 0, RK2928_CLKSEL_CON(3), 12, 1, MFLAGS, RK2928_CLKGATE_CON(0), 13, GFLAGS),
    GATE(SCLK_I2S, "sclock_i2s", "i2s_pre", CLK_SET_RATE_PARENT, RK2928_CLKGATE_CON(0), 14, GFLAGS),

    COMPOSITE(
        0, "spdif_src", mux_pll_src_dmyapll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(5), 10, 2, MFLAGS, 0, 7, DFLAGS, RK2928_CLKGATE_CON(2), 10, GFLAGS),
    COMPOSITE_FRACMUX(
        0, "spdif_frac", "spdif_src", 0, RK2928_CLKSEL_CON(9), 0, RK2928_CLKGATE_CON(2), 12, GFLAGS, &rk3036_spdif_fracmux,
        RK3036_SPDIF_FRAC_MAX_PRATE),

    GATE(SCLK_OTGPHY0, "sclock_otgphy0", "xin12m", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(1), 5, GFLAGS),

    COMPOSITE(
        SCLK_GPU, "sclock_gpu", mux_pll_src_dmyapll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(34), 8, 2, MFLAGS, 0, 5, DFLAGS, RK2928_CLKGATE_CON(3), 13,
        GFLAGS),

    COMPOSITE(
        SCLK_SPI, "sclock_spi", mux_pll_src_dmyapll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(25), 8, 2, MFLAGS, 0, 7, DFLAGS, RK2928_CLKGATE_CON(2), 9,
        GFLAGS),

    COMPOSITE(
        SCLK_NANDC, "sclock_nandc", mux_pll_src_dmyapll_dpll_gpll_p, 0, RK2928_CLKSEL_CON(16), 8, 2, MFLAGS, 10, 5, DFLAGS, RK2928_CLKGATE_CON(10), 4,
        GFLAGS),

    COMPOSITE(
        SCLK_SFC, "sclock_sfc", mux_pll_src_dmyapll_dpll_gpll_usb480m_p, 0, RK2928_CLKSEL_CON(16), 0, 2, MFLAGS, 2, 5, DFLAGS, RK2928_CLKGATE_CON(10),
        5, GFLAGS),

    COMPOSITE_NOGATE(
        SCLK_MACPLL, "mac_pll_src", mux_pll_src_apll_dpll_gpll_p, CLK_SET_RATE_NO_REPARENT, RK2928_CLKSEL_CON(21), 0, 2, MFLAGS, 9, 5, DFLAGS),
    MUX(SCLK_MACREF, "mac_clock_ref", mux_mac_p, CLK_SET_RATE_PARENT, RK2928_CLKSEL_CON(21), 3, 1, MFLAGS),

    COMPOSITE_NOMUX(SCLK_MAC, "mac_clock", "mac_clock_ref", 0, RK2928_CLKSEL_CON(21), 4, 5, DFLAGS, RK2928_CLKGATE_CON(2), 6, GFLAGS),
    FACTOR(0, "sclock_macref_out", "hclock_peri_src", 0, 1, 2),

    MUX(SCLK_HDMI, "dclock_hdmi", mux_dclock_p, 0, RK2928_CLKSEL_CON(31), 0, 1, MFLAGS),

    /*
     * Clock-Architecture Diagram 3
     */

    /* aclock_cpu gates */
    GATE(0, "sclock_intmem", "aclock_cpu", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(4), 12, GFLAGS),
    GATE(0, "aclock_strc_sys", "aclock_cpu", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(4), 10, GFLAGS),

    /* hclock_cpu gates */
    GATE(HCLK_ROM, "hclock_rom", "hclock_cpu", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(5), 6, GFLAGS),

    /* pclock_cpu gates */
    GATE(PCLK_GRF, "pclock_grf", "pclock_cpu", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(5), 4, GFLAGS),
    GATE(PCLK_DDRUPCTL, "pclock_ddrupctl", "pclock_cpu", 0, RK2928_CLKGATE_CON(5), 7, GFLAGS),
    GATE(PCLK_ACODEC, "pclock_acodec", "pclock_cpu", 0, RK2928_CLKGATE_CON(5), 14, GFLAGS),
    GATE(PCLK_HDMI, "pclock_hdmi", "pclock_cpu", 0, RK2928_CLKGATE_CON(3), 8, GFLAGS),

    /* aclock_vio gates */
    GATE(ACLK_VIO, "aclock_vio", "aclock_disp1_pre", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(6), 13, GFLAGS),
    GATE(ACLK_LCDC, "aclock_lcdc", "aclock_disp1_pre", 0, RK2928_CLKGATE_CON(9), 6, GFLAGS),

    GATE(HCLK_VIO_BUS, "hclock_vio_bus", "hclock_disp_pre", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(6), 12, GFLAGS),
    GATE(HCLK_LCDC, "hclock_lcdc", "hclock_disp_pre", 0, RK2928_CLKGATE_CON(9), 5, GFLAGS),

    /* xin24m gates */
    GATE(SCLK_PVTM_CORE, "sclock_pvtm_core", "xin24m", 0, RK2928_CLKGATE_CON(10), 0, GFLAGS),
    GATE(SCLK_PVTM_GPU, "sclock_pvtm_gpu", "xin24m", 0, RK2928_CLKGATE_CON(10), 1, GFLAGS),

    /* aclock_peri gates */
    GATE(0, "aclock_peri_axi_matrix", "aclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(4), 3, GFLAGS),
    GATE(0, "aclock_cpu_peri", "aclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(4), 2, GFLAGS),
    GATE(ACLK_DMAC2, "aclock_dmac2", "aclock_peri", 0, RK2928_CLKGATE_CON(5), 1, GFLAGS),
    GATE(0, "aclock_peri_niu", "aclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(9), 15, GFLAGS),

    /* hclock_peri gates */
    GATE(0, "hclock_peri_matrix", "hclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(4), 0, GFLAGS),
    GATE(0, "hclock_usb_peri", "hclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(9), 13, GFLAGS),
    GATE(0, "hclock_peri_arbi", "hclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(9), 14, GFLAGS),
    GATE(HCLK_NANDC, "hclock_nandc", "hclock_peri", 0, RK2928_CLKGATE_CON(5), 9, GFLAGS),
    GATE(HCLK_SDMMC, "hclock_sdmmc", "hclock_peri", 0, RK2928_CLKGATE_CON(5), 10, GFLAGS),
    GATE(HCLK_SDIO, "hclock_sdio", "hclock_peri", 0, RK2928_CLKGATE_CON(5), 11, GFLAGS),
    GATE(HCLK_EMMC, "hclock_emmc", "hclock_peri", 0, RK2928_CLKGATE_CON(7), 0, GFLAGS),
    GATE(HCLK_OTG0, "hclock_otg0", "hclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(5), 13, GFLAGS),
    GATE(HCLK_OTG1, "hclock_otg1", "hclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(7), 3, GFLAGS),
    GATE(HCLK_I2S, "hclock_i2s", "hclock_peri", 0, RK2928_CLKGATE_CON(7), 2, GFLAGS),
    GATE(HCLK_SFC, "hclock_sfc", "hclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(3), 14, GFLAGS),
    GATE(HCLK_MAC, "hclock_mac", "hclock_peri", 0, RK2928_CLKGATE_CON(3), 5, GFLAGS),

    /* pclock_peri gates */
    GATE(0, "pclock_peri_matrix", "pclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(4), 1, GFLAGS),
    GATE(0, "pclock_efuse", "pclock_peri", CLK_IGNORE_UNUSED, RK2928_CLKGATE_CON(5), 2, GFLAGS),
    GATE(PCLK_TIMER, "pclock_timer", "pclock_peri", 0, RK2928_CLKGATE_CON(7), 7, GFLAGS),
    GATE(PCLK_PWM, "pclock_pwm", "pclock_peri", 0, RK2928_CLKGATE_CON(7), 10, GFLAGS),
    GATE(PCLK_SPI, "pclock_spi", "pclock_peri", 0, RK2928_CLKGATE_CON(7), 12, GFLAGS),
    GATE(PCLK_WDT, "pclock_wdt", "pclock_peri", 0, RK2928_CLKGATE_CON(7), 15, GFLAGS),
    GATE(PCLK_UART0, "pclock_uart0", "pclock_peri", 0, RK2928_CLKGATE_CON(8), 0, GFLAGS),
    GATE(PCLK_UART1, "pclock_uart1", "pclock_peri", 0, RK2928_CLKGATE_CON(8), 1, GFLAGS),
    GATE(PCLK_UART2, "pclock_uart2", "pclock_peri", 0, RK2928_CLKGATE_CON(8), 2, GFLAGS),
    GATE(PCLK_I2C0, "pclock_i2c0", "pclock_peri", 0, RK2928_CLKGATE_CON(8), 4, GFLAGS),
    GATE(PCLK_I2C1, "pclock_i2c1", "pclock_peri", 0, RK2928_CLKGATE_CON(8), 5, GFLAGS),
    GATE(PCLK_I2C2, "pclock_i2c2", "pclock_peri", 0, RK2928_CLKGATE_CON(8), 6, GFLAGS),
    GATE(PCLK_GPIO0, "pclock_gpio0", "pclock_peri", 0, RK2928_CLKGATE_CON(8), 9, GFLAGS),
    GATE(PCLK_GPIO1, "pclock_gpio1", "pclock_peri", 0, RK2928_CLKGATE_CON(8), 10, GFLAGS),
    GATE(PCLK_GPIO2, "pclock_gpio2", "pclock_peri", 0, RK2928_CLKGATE_CON(8), 11, GFLAGS),
};

/*
 * 关键时钟名单：包含 ARMCLK、CPU/外设总线时钟与 DDR 控制器时钟。注册完成
 * 后逐个提升引用计数并禁止关闭，防止内核时钟框架在晚期初始化时误关门控。
 */
static const char *const rk3036_critical_clocks[] __initconst = {
    "armclk", "aclock_cpu", "aclock_peri", "hclock_peri", "pclock_peri", "pclock_ddrupctl",
};

/**
 * @brief 初始化 RK3036 时钟控制器并注册全部时钟。
 *
 * 主要步骤与失败处理：
 * - 映射 CRU 寄存器区；失败时打印错误并返回，此时无需解映射。
 * - 先把 CLKSEL_CON(13) 第 11 到 10 位写成 2，把 uart_pll_clock 固定选择
 *   GPLL，保证串口时钟源稳定可用。
 * - 调用 rockchip_clock_init 建立提供者上下文；失败时打印错误、解除映射并
 *   返回，不注册任何时钟。
 * - 以 20 比 1 的固定比例从 xin24m 派生 usb480m；失败只告警并继续，因为
 *   该时钟不是启动所必需。
 * - 依次注册 PLL 表（GRF 状态寄存器偏移 0x14c 用于读取锁定状态）、分支
 *   时钟表与 ARMCLK；ARMCLK 使用 mux_armclock_p 两个父时钟和独立的 CPU
 *   频率表。
 * - 保护关键时钟，注册 9 组软复位寄存器（基址 0x110，高位掩码写），再以
 *   0x100 的 GLB_SRST_FST 注册重启通知。
 * - 最后把上下文注册为设备树的时钟提供者。
 *
 * @param[in] np 设备树中 CRU 控制器节点。
 */
static void __init rk3036_clock_init(struct device_node *np)
{
    struct rockchip_clock_provider *ctx;
    void __iomem                   *reg_base;
    struct clk                     *clk;

    reg_base = of_iomap(np, 0);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!reg_base) {
        pr_err("%s: could not map cru region\n", __func__);
        return;
    }

    /*
     * Make uart_pll_clock a child of the gpll, as all other sources are
     * not that usable / stable.
     */
    writel_relaxed(HIWORD_UPDATE(0x2, 0x3, 10), reg_base + RK2928_CLKSEL_CON(13));

    ctx = rockchip_clock_init(np, reg_base, CLK_NR_CLKS);

    if (IS_ERR(ctx)) {
        pr_err("%s: rockchip clk init failed\n", __func__);
        iounmap(reg_base);
        return;
    }

    clk = clock_register_fixed_factor(NULL, "usb480m", "xin24m", 0, 20, 1);

    if (IS_ERR(clk)) {
        pr_warn("%s: could not register clock usb480m: %ld\n", __func__, PTR_ERR(clk));
    }

    rockchip_clock_register_plls(ctx, rk3036_pll_clocks, ARRAY_SIZE(rk3036_pll_clocks), RK3036_GRF_SOC_STATUS0);
    rockchip_clock_register_branches(ctx, rk3036_clock_branches, ARRAY_SIZE(rk3036_clock_branches));
    rockchip_clock_register_armclk(
        ctx, ARMCLK, "armclk", mux_armclock_p, ARRAY_SIZE(mux_armclock_p), &rk3036_cpuclock_data, rk3036_cpuclock_rates,
        ARRAY_SIZE(rk3036_cpuclock_rates));

    rockchip_clock_protect_critical(rk3036_critical_clocks, ARRAY_SIZE(rk3036_critical_clocks));

    rockchip_register_softrst(np, 9, reg_base + RK2928_SOFTRST_CON(0), ROCKCHIP_SOFTRST_HIWORD_MASK);

    rockchip_register_restart_notifier(ctx, RK2928_GLB_SRST_FST, NULL);

    rockchip_clock_of_add_provider(np, ctx);
}

CLK_OF_DECLARE(rk3036_cru, "rockchip,rk3036-cru", rk3036_clock_init);
