/**
 * @file drivers/clk/rockchip/clk-rk3368.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2015 Heiko Stuebner <heiko@sntech.de>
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
 * @file clk-rk3368.c
 * @brief Rockchip RK3368 时钟控制器（CRU）的时钟表与初始化。
 *
 * 包含大小核两套 CPU 频率表、PLL 与 NPLL 速率表、DDRPHY 分频查表与分支
 * 时钟描述符，并在 rk3368_clock_init 中注册 PLL、分支时钟、两簇 ARMCLK、
 * 软复位与重启通知。
 */

#include <dt-bindings/clock/rk3368-cru.h>
#include <linux/clk-provider.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include "clk.h"

#define RK3368_GRF_SOC_STATUS0      0x480
#define RK3368_I2S_FRAC_MAX_PRATE   600000000
#define RK3368_UART_FRAC_MAX_PRATE  600000000
#define RK3368_SPDIF_FRAC_MAX_PRATE 600000000

/**
 * @enum rk3368_plls
 * @brief RK3368 各路 PLL 在 rk3368_pll_clocks 数组中的下标。
 *
 * - apllb：大核簇 PLL，供 armclkb 使用。
 * - aplll：小核簇 PLL，供 armclkl 使用。
 * - dpll：DDR PLL，速率表为空。
 * - cpll：通用 PLL。
 * - gpll：通用 PLL，总线主源，带速率同步标志。
 * - npll：NPU 与显示相关 PLL，使用独立的 npll 速率表。
 */
enum rk3368_plls {
    apllb,
    aplll,
    dpll,
    cpll,
    gpll,
    npll,
};

/*
 * RK3368 的 PLL 速率表，频率从高到低排列，末项 rate 为 0 作哨兵。每项由
 * RK3036_PLL_RATE 展开为 rate、refdiv、fbdiv、postdiv1、postdiv2、dsmpd 与
 * frac：输出频率等于 24MHz 乘 fbdiv，再除以 refdiv 与两级后分频之积。
 */
static struct rockchip_pll_rate_table rk3368_pll_rates[] = {
    RK3066_PLL_RATE(2208000000, 1, 92, 1), RK3066_PLL_RATE(2184000000, 1, 91, 1),
    RK3066_PLL_RATE(2160000000, 1, 90, 1), RK3066_PLL_RATE(2136000000, 1, 89, 1),
    RK3066_PLL_RATE(2112000000, 1, 88, 1), RK3066_PLL_RATE(2088000000, 1, 87, 1),
    RK3066_PLL_RATE(2064000000, 1, 86, 1), RK3066_PLL_RATE(2040000000, 1, 85, 1),
    RK3066_PLL_RATE(2016000000, 1, 84, 1), RK3066_PLL_RATE(1992000000, 1, 83, 1),
    RK3066_PLL_RATE(1968000000, 1, 82, 1), RK3066_PLL_RATE(1944000000, 1, 81, 1),
    RK3066_PLL_RATE(1920000000, 1, 80, 1), RK3066_PLL_RATE(1896000000, 1, 79, 1),
    RK3066_PLL_RATE(1872000000, 1, 78, 1), RK3066_PLL_RATE(1848000000, 1, 77, 1),
    RK3066_PLL_RATE(1824000000, 1, 76, 1), RK3066_PLL_RATE(1800000000, 1, 75, 1),
    RK3066_PLL_RATE(1776000000, 1, 74, 1), RK3066_PLL_RATE(1752000000, 1, 73, 1),
    RK3066_PLL_RATE(1728000000, 1, 72, 1), RK3066_PLL_RATE(1704000000, 1, 71, 1),
    RK3066_PLL_RATE(1680000000, 1, 70, 1), RK3066_PLL_RATE(1656000000, 1, 69, 1),
    RK3066_PLL_RATE(1632000000, 1, 68, 1), RK3066_PLL_RATE(1608000000, 1, 67, 1),
    RK3066_PLL_RATE(1560000000, 1, 65, 1), RK3066_PLL_RATE(1512000000, 1, 63, 1),
    RK3066_PLL_RATE(1488000000, 1, 62, 1), RK3066_PLL_RATE(1464000000, 1, 61, 1),
    RK3066_PLL_RATE(1440000000, 1, 60, 1), RK3066_PLL_RATE(1416000000, 1, 59, 1),
    RK3066_PLL_RATE(1392000000, 1, 58, 1), RK3066_PLL_RATE(1368000000, 1, 57, 1),
    RK3066_PLL_RATE(1344000000, 1, 56, 1), RK3066_PLL_RATE(1320000000, 1, 55, 1),
    RK3066_PLL_RATE(1296000000, 1, 54, 1), RK3066_PLL_RATE(1272000000, 1, 53, 1),
    RK3066_PLL_RATE(1248000000, 1, 52, 1), RK3066_PLL_RATE(1224000000, 1, 51, 1),
    RK3066_PLL_RATE(1200000000, 1, 50, 1), RK3066_PLL_RATE(1188000000, 2, 99, 1),
    RK3066_PLL_RATE(1176000000, 1, 49, 1), RK3066_PLL_RATE(1128000000, 1, 47, 1),
    RK3066_PLL_RATE(1104000000, 1, 46, 1), RK3066_PLL_RATE(1008000000, 1, 84, 2),
    RK3066_PLL_RATE(912000000, 1, 76, 2),  RK3066_PLL_RATE(888000000, 1, 74, 2),
    RK3066_PLL_RATE(816000000, 1, 68, 2),  RK3066_PLL_RATE(792000000, 1, 66, 2),
    RK3066_PLL_RATE(696000000, 1, 58, 2),  RK3066_PLL_RATE(672000000, 1, 56, 2),
    RK3066_PLL_RATE(648000000, 1, 54, 2),  RK3066_PLL_RATE(624000000, 1, 52, 2),
    RK3066_PLL_RATE(600000000, 1, 50, 2),  RK3066_PLL_RATE(576000000, 1, 48, 2),
    RK3066_PLL_RATE(552000000, 1, 46, 2),  RK3066_PLL_RATE(528000000, 1, 88, 4),
    RK3066_PLL_RATE(504000000, 1, 84, 4),  RK3066_PLL_RATE(480000000, 1, 80, 4),
    RK3066_PLL_RATE(456000000, 1, 76, 4),  RK3066_PLL_RATE(408000000, 1, 68, 4),
    RK3066_PLL_RATE(312000000, 1, 52, 4),  RK3066_PLL_RATE(252000000, 1, 84, 8),
    RK3066_PLL_RATE(216000000, 1, 72, 8),  RK3066_PLL_RATE(126000000, 2, 84, 8),
    RK3066_PLL_RATE(48000000, 2, 32, 8),   {/* sentinel */},
};

/*
 * RK3368 的 NPLL 专用速率表，字段布局与主表相同，但只列出 NPLL 支持的
 * 频点，末项以 rate 为 0 收尾。
 */
static struct rockchip_pll_rate_table rk3368_npll_rates[] = {
    RK3066_PLL_RATE_NB(594000000, 1, 99, 4, 32),   RK3066_PLL_RATE_NB(585000000, 6, 585, 4, 32),  RK3066_PLL_RATE_NB(432000000, 3, 216, 4, 32),
    RK3066_PLL_RATE_NB(426000000, 3, 213, 4, 32),  RK3066_PLL_RATE_NB(400000000, 1, 100, 6, 32),  RK3066_PLL_RATE_NB(342000000, 3, 171, 4, 32),
    RK3066_PLL_RATE_NB(297000000, 2, 198, 8, 16),  RK3066_PLL_RATE_NB(270000000, 1, 135, 12, 32), RK3066_PLL_RATE_NB(260000000, 1, 130, 12, 32),
    RK3066_PLL_RATE_NB(148500000, 1, 99, 16, 32),  RK3066_PLL_RATE_NB(146250000, 6, 585, 16, 32), RK3066_PLL_RATE_NB(108000000, 1, 54, 12, 32),
    RK3066_PLL_RATE_NB(106500000, 4, 213, 12, 32), RK3066_PLL_RATE_NB(85500000, 4, 171, 12, 32),  RK3066_PLL_RATE_NB(74250000, 4, 198, 16, 32),
};

PNAME(mux_pll_p)                                                = {"xin24m", "xin32k"};
PNAME(mux_armclkb_p)                                            = {"apllb_core", "gpllb_core"};
PNAME(mux_armclkl_p)                                            = {"aplll_core", "gplll_core"};
PNAME(mux_ddrphy_p)                                             = {"dpll_ddr", "gpll_ddr"};
PNAME(mux_cs_src_p)                                             = {"apllb_cs", "aplll_cs", "gpll_cs"};
PNAME(mux_aclock_bus_src_p)                                     = {"cpll_aclock_bus", "gpll_aclock_bus"};

PNAME(mux_pll_src_cpll_gpll_p)                                  = {"cpll", "gpll"};
PNAME(mux_pll_src_cpll_gpll_npll_p)                             = {"cpll", "gpll", "dummy_npll"};
PNAME(mux_pll_src_dmycpll_dmygpll_npll_p)                       = {"dummy_cpll", "dummy_gpll", "npll"};
PNAME(mux_pll_src_npll_cpll_gpll_p)                             = {"dummy_npll", "cpll", "gpll"};
PNAME(mux_pll_src_cpll_gpll_usb_p)                              = {"cpll", "gpll", "usbphy_480m"};
PNAME(mux_pll_src_cpll_gpll_usb_usb_p)                          = {"cpll", "gpll", "usbphy_480m", "usbphy_480m"};
PNAME(mux_pll_src_cpll_gpll_usb_npll_p)                         = {"cpll", "gpll", "usbphy_480m", "dummy_npll"};
PNAME(mux_pll_src_cpll_gpll_npll_npll_p)                        = {"cpll", "gpll", "dummy_npll", "dummy_npll"};
PNAME(mux_pll_src_cpll_gpll_npll_usb_p)                         = {"cpll", "gpll", "dummy_npll", "usbphy_480m"};

PNAME(mux_i2s_8ch_pre_p)                                        = {"i2s_8ch_src", "i2s_8ch_frac", "ext_i2s", "xin12m"};
PNAME(mux_i2s_8ch_clockout_p)                                   = {"i2s_8ch_pre", "xin12m"};
PNAME(mux_i2s_2ch_p)                                            = {"i2s_2ch_src", "i2s_2ch_frac", "dummy", "xin12m"};
PNAME(mux_spdif_8ch_p)                                          = {"spdif_8ch_src", "spdif_8ch_frac", "ext_i2s", "xin12m"};
PNAME(mux_edp_24m_p)                                            = {"xin24m", "dummy"};
PNAME(mux_vip_out_p)                                            = {"vip_src", "xin24m"};
PNAME(mux_usbphy480m_p)                                         = {"usbotg_out", "xin24m"};
PNAME(mux_hsic_usbphy480m_p)                                    = {"usbotg_out", "dummy"};
PNAME(mux_hsicphy480m_p)                                        = {"cpll", "gpll", "usbphy_480m"};
PNAME(mux_uart0_p)                                              = {"uart0_src", "uart0_frac", "xin24m"};
PNAME(mux_uart1_p)                                              = {"uart1_src", "uart1_frac", "xin24m"};
PNAME(mux_uart2_p)                                              = {"uart2_src", "xin24m"};
PNAME(mux_uart3_p)                                              = {"uart3_src", "uart3_frac", "xin24m"};
PNAME(mux_uart4_p)                                              = {"uart4_src", "uart4_frac", "xin24m"};
PNAME(mux_mac_p)                                                = {"mac_pll_src", "ext_gmac"};
PNAME(mux_mmc_src_p)                                            = {"cpll", "gpll", "usbphy_480m", "xin24m"};

/*
 * 六路 PLL 描述符，类型 pll_rk3066；PLL_CON 偏移按 0x10 递增，模式寄存器取
 * 对应 PLL_CON 加 3 的寄存器、模式位固定在第 8 位，锁定状态位从第 0 位起
 * 递增；GPLL 带速率同步标志，NPLL 使用独立速率表。
 */
static struct rockchip_pll_clock rk3368_pll_clocks[] __initdata = {
    [apllb] = PLL(pll_rk3066, PLL_APLLB, "apllb", mux_pll_p, 0, RK3368_PLL_CON(0), RK3368_PLL_CON(3), 8, 1, 0, rk3368_pll_rates),
    [aplll] = PLL(pll_rk3066, PLL_APLLL, "aplll", mux_pll_p, 0, RK3368_PLL_CON(4), RK3368_PLL_CON(7), 8, 0, 0, rk3368_pll_rates),
    [dpll]  = PLL(pll_rk3066, PLL_DPLL, "dpll", mux_pll_p, 0, RK3368_PLL_CON(8), RK3368_PLL_CON(11), 8, 2, 0, NULL),
    [cpll]  = PLL(pll_rk3066, PLL_CPLL, "cpll", mux_pll_p, 0, RK3368_PLL_CON(12), RK3368_PLL_CON(15), 8, 3, 0, rk3368_pll_rates),
    [gpll]  = PLL(pll_rk3066, PLL_GPLL, "gpll", mux_pll_p, 0, RK3368_PLL_CON(16), RK3368_PLL_CON(19), 8, 4, ROCKCHIP_PLL_SYNC_RATE, rk3368_pll_rates),
    [npll]  = PLL(pll_rk3066, PLL_NPLL, "npll", mux_pll_p, 0, RK3368_PLL_CON(20), RK3368_PLL_CON(23), 8, 5, 0, rk3368_npll_rates),
};

/*
 * ddrphy 的分频查表：把寄存器编码映射为实际分频值，供 DDRPHY 复合时钟在
 * 计算频率时使用。
 */
static struct clock_div_table div_ddrphy_t[] = {
    {.val = 0, .div = 1},
    {.val = 1, .div = 2},
    {.val = 3, .div = 4},
    {/* sentinel */},
};

#define MFLAGS CLK_MUX_HIWORD_MASK
#define DFLAGS CLK_DIVIDER_HIWORD_MASK
#define GFLAGS (CLK_GATE_HIWORD_MASK | CLK_GATE_SET_TO_DISABLE)
#define IFLAGS ROCKCHIP_INVERTER_HIWORD_MASK

/*
 * 大核簇 ARMCLKB 的寄存器布局：core_reg 指向 CLKSEL_CON(0)，核心分频在
 * 第 0 位起、掩码 0x1f；复用器在第 7 位、掩码 1，0 选择 apllb_core，1 选择
 * 备用路径。
 */
static const struct rockchip_cpuclock_reg_data rk3368_cpuclkb_data = {
    .core_reg       = RK3368_CLKSEL_CON(0),
    .div_core_shift = 0,
    .div_core_mask  = 0x1f,
    .mux_core_alt   = 1,
    .mux_core_main  = 0,
    .mux_core_shift = 7,
    .mux_core_mask  = 0x1,
};

/*
 * 小核簇 ARMCLKL 的寄存器布局：core_reg 指向 CLKSEL_CON(2)，核心分频在
 * 第 0 位起、掩码 0x1f；复用器在第 7 位、掩码 1，0 选择 aplll_core，1 选择
 * 备用路径。
 */
static const struct rockchip_cpuclock_reg_data rk3368_cpuclkl_data = {
    .core_reg       = RK3368_CLKSEL_CON(2),
    .div_core_shift = 0,
    .mux_core_alt   = 1,
    .mux_core_main  = 0,
    .div_core_mask  = 0x1f,
    .mux_core_shift = 7,
    .mux_core_mask  = 0x1,
};

/*
 * CPU 频率相关分频位段：ACLKM 位于 CLKSEL 寄存器第 8 位起的 5 位，ATCLK
 * 位于第 0 位起的 5 位，PCLK_DBG 位于第 8 位起的 5 位。
 */
#define RK3368_DIV_ACLKM_MASK     0x1f
#define RK3368_DIV_ACLKM_SHIFT    8
#define RK3368_DIV_ATCLK_MASK     0x1f
#define RK3368_DIV_ATCLK_SHIFT    0
#define RK3368_DIV_PCLK_DBG_MASK  0x1f
#define RK3368_DIV_PCLK_DBG_SHIFT 8

/*
 * 构造 ACLKM 分频设置：reg 为 CLKSEL_CON(0 加 offs)，只覆盖第 12 到 8 位；
 * offs 为 0 表示大核簇，为 2 表示小核簇。
 */
#define RK3368_CLKSEL0(_offs, _aclkm)                                                                                                                \
    {                                                                                                                                                \
        .reg = RK3368_CLKSEL_CON(0 + _offs), .val = HIWORD_UPDATE(_aclkm, RK3368_DIV_ACLKM_MASK, RK3368_DIV_ACLKM_SHIFT),                            \
    }

/*
 * 构造 ATCLK 与 PCLK_DBG 分频设置：reg 为 CLKSEL_CON(1 加 offs)，两个
 * HIWORD_UPDATE 相或，分别覆盖第 4 到 0 位与第 12 到 8 位。
 */
#define RK3368_CLKSEL1(_offs, _atclk, _pdbg)                                                                                                         \
    {                                                                                                                                                \
        .reg = RK3368_CLKSEL_CON(1 + _offs),                                                                                                         \
        .val = HIWORD_UPDATE(_atclk, RK3368_DIV_ATCLK_MASK, RK3368_DIV_ATCLK_SHIFT) |                                                                \
               HIWORD_UPDATE(_pdbg, RK3368_DIV_PCLK_DBG_MASK, RK3368_DIV_PCLK_DBG_SHIFT),                                                            \
    }

/*
 * 构造大核簇频率表条目：prate 为目标主频，divs 前一项写 CLKSEL_CON(0) 的
 * ACLKM 分频，后一项写 CLKSEL_CON(1) 的 ATCLK 与 PCLK_DBG 分频。
 */
#define RK3368_CPUCLKB_RATE(_prate, _aclkm, _atclk, _pdbg)                                                                                           \
    {                                                                                                                                                \
        .prate = _prate,                                                                                                                             \
        .divs  = {                                                                                                                                   \
            RK3368_CLKSEL0(0, _aclkm),                                                                                                              \
            RK3368_CLKSEL1(0, _atclk, _pdbg),                                                                                                       \
        },                                                                                                                                          \
    }

/*
 * 构造小核簇频率表条目：prate 为目标主频，divs 前一项写 CLKSEL_CON(2) 的
 * ACLKM 分频，后一项写 CLKSEL_CON(3) 的 ATCLK 与 PCLK_DBG 分频。
 */
#define RK3368_CPUCLKL_RATE(_prate, _aclkm, _atclk, _pdbg)                                                                                           \
    {                                                                                                                                                \
        .prate = _prate,                                                                                                                             \
        .divs  = {                                                                                                                                   \
            RK3368_CLKSEL0(2, _aclkm),                                                                                                              \
            RK3368_CLKSEL1(2, _atclk, _pdbg),                                                                                                       \
        },                                                                                                                                          \
    }

/*
 * 大核簇 CPU 频率与配套分频表，按频率降序排列，最高 1.512GHz；正常应由
 * RK3368_CPUCLKB_RATE 构造，切换主频时按 prate 查表。
 */
static struct rockchip_cpuclock_rate_table rk3368_cpuclkb_rates[] __initdata = {
    RK3368_CPUCLKB_RATE(1512000000, 1, 5, 5), RK3368_CPUCLKB_RATE(1488000000, 1, 4, 4), RK3368_CPUCLKB_RATE(1416000000, 1, 4, 4),
    RK3368_CPUCLKL_RATE(1296000000, 1, 4, 4), RK3368_CPUCLKB_RATE(1200000000, 1, 3, 3), RK3368_CPUCLKB_RATE(1008000000, 1, 3, 3),
    RK3368_CPUCLKB_RATE(816000000, 1, 2, 2),  RK3368_CPUCLKB_RATE(696000000, 1, 2, 2),  RK3368_CPUCLKB_RATE(600000000, 1, 1, 1),
    RK3368_CPUCLKB_RATE(408000000, 1, 1, 1),  RK3368_CPUCLKB_RATE(312000000, 1, 1, 1),  RK3368_CPUCLKB_RATE(216000000, 1, 1, 1),
    RK3368_CPUCLKB_RATE(126000000, 1, 1, 1),
};

/*
 * 小核簇 CPU 频率与配套分频表，按频率降序排列，最高 1.512GHz；由
 * RK3368_CPUCLKL_RATE 构造，写入 CLKSEL_CON(2) 与 CLKSEL_CON(3)。
 */
static struct rockchip_cpuclock_rate_table rk3368_cpuclkl_rates[] __initdata = {
    RK3368_CPUCLKL_RATE(1512000000, 1, 6, 6), RK3368_CPUCLKL_RATE(1488000000, 1, 5, 5), RK3368_CPUCLKL_RATE(1416000000, 1, 5, 5),
    RK3368_CPUCLKL_RATE(1296000000, 1, 5, 5), RK3368_CPUCLKL_RATE(1200000000, 1, 4, 4), RK3368_CPUCLKL_RATE(1008000000, 1, 4, 4),
    RK3368_CPUCLKL_RATE(816000000, 1, 3, 3),  RK3368_CPUCLKL_RATE(696000000, 1, 2, 2),  RK3368_CPUCLKL_RATE(600000000, 1, 2, 2),
    RK3368_CPUCLKL_RATE(408000000, 1, 1, 1),  RK3368_CPUCLKL_RATE(312000000, 1, 1, 1),  RK3368_CPUCLKL_RATE(216000000, 1, 1, 1),
    RK3368_CPUCLKL_RATE(126000000, 1, 1, 1),
};

/*
 * 小数分频器的后级复用器描述符：在对应 CLKSEL_CON 第 8 位起取 2 位，在源
 * 时钟、小数分频输出与晶振之间选择，带 CLK_SET_RATE_PARENT 允许向上游传播
 * 改频请求。
 */
static struct rockchip_clock_branch rk3368_i2s_8ch_fracmux __initdata =
    MUX(0, "i2s_8ch_pre", mux_i2s_8ch_pre_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(27), 8, 2, MFLAGS);

static struct rockchip_clock_branch rk3368_spdif_8ch_fracmux __initdata =
    MUX(0, "spdif_8ch_pre", mux_spdif_8ch_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(31), 8, 2, MFLAGS);

static struct rockchip_clock_branch rk3368_i2s_2ch_fracmux __initdata =
    MUX(0, "i2s_2ch_pre", mux_i2s_2ch_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(53), 8, 2, MFLAGS);

static struct rockchip_clock_branch rk3368_uart0_fracmux __initdata =
    MUX(SCLK_UART0, "sclock_uart0", mux_uart0_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(33), 8, 2, MFLAGS);

static struct rockchip_clock_branch rk3368_uart1_fracmux __initdata =
    MUX(SCLK_UART1, "sclock_uart1", mux_uart1_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(35), 8, 2, MFLAGS);

static struct rockchip_clock_branch rk3368_uart3_fracmux __initdata =
    MUX(SCLK_UART3, "sclock_uart3", mux_uart3_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(39), 8, 2, MFLAGS);

static struct rockchip_clock_branch rk3368_uart4_fracmux __initdata =
    MUX(SCLK_UART4, "sclock_uart4", mux_uart4_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(41), 8, 2, MFLAGS);

/*
 * RK3368 的分支时钟表，按芯片时钟架构图分组：
 * - GATE 在 CLKGATE_CON 的指定偏移与位号建门控。
 * - COMPOSITE 在同一 CLKSEL_CON 内组合复用器、分频器与门控。
 * - COMPOSITE_NOMUX、COMPOSITE_NODIV 与 COMPOSITE_NOGATE 为简化组合。
 * - COMPOSITE_FRACMUX 为小数分频器加输出复用器，末尾给出父时钟最大频率。
 * - DIV、FACTOR、FACTOR_GATE、MMC 与 INVERTER 对应纯分频、固定比例、
 *   带门控比例、MMC 相位与反相时钟。
 */
static struct rockchip_clock_branch rk3368_clock_branches[] __initdata = {
    /*
     * Clock-Architecture Diagram 2
     */

    FACTOR(0, "xin12m", "xin24m", 0, 1, 2),

    MUX(SCLK_USBPHY480M, "usbphy_480m", mux_usbphy480m_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(13), 8, 1, MFLAGS),

    GATE(0, "apllb_core", "apllb", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(0), 0, GFLAGS),
    GATE(0, "gpllb_core", "gpll", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(0), 1, GFLAGS),

    GATE(0, "aplll_core", "aplll", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(0), 4, GFLAGS),
    GATE(0, "gplll_core", "gpll", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(0), 5, GFLAGS),

    DIV(0, "aclkm_core_b", "armclkb", 0, RK3368_CLKSEL_CON(0), 8, 5, DFLAGS | CLK_DIVIDER_READ_ONLY),
    DIV(0, "atclock_core_b", "armclkb", 0, RK3368_CLKSEL_CON(1), 0, 5, DFLAGS | CLK_DIVIDER_READ_ONLY),
    DIV(0, "pclock_dbg_b", "armclkb", 0, RK3368_CLKSEL_CON(1), 8, 5, DFLAGS | CLK_DIVIDER_READ_ONLY),

    DIV(0, "aclkm_core_l", "armclkl", 0, RK3368_CLKSEL_CON(2), 8, 5, DFLAGS | CLK_DIVIDER_READ_ONLY),
    DIV(0, "atclock_core_l", "armclkl", 0, RK3368_CLKSEL_CON(3), 0, 5, DFLAGS | CLK_DIVIDER_READ_ONLY),
    DIV(0, "pclock_dbg_l", "armclkl", 0, RK3368_CLKSEL_CON(3), 8, 5, DFLAGS | CLK_DIVIDER_READ_ONLY),

    GATE(0, "apllb_cs", "apllb", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(0), 9, GFLAGS),
    GATE(0, "aplll_cs", "aplll", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(0), 10, GFLAGS),
    GATE(0, "gpll_cs", "gpll", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(0), 8, GFLAGS),
    COMPOSITE_NOGATE(0, "sclock_cs_pre", mux_cs_src_p, CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(4), 6, 2, MFLAGS, 0, 5, DFLAGS),
    COMPOSITE_NOMUX(0, "clkin_trace", "sclock_cs_pre", CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(4), 8, 5, DFLAGS, RK3368_CLKGATE_CON(0), 13, GFLAGS),

    COMPOSITE(
        ACLK_CCI_PRE, "aclock_cci_pre", mux_pll_src_cpll_gpll_usb_npll_p, CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(5), 6, 2, MFLAGS, 0, 5, DFLAGS,
        RK3368_CLKGATE_CON(0), 12, GFLAGS),
    GATE(SCLK_PVTM_CORE, "sclock_pvtm_core", "xin24m", 0, RK3368_CLKGATE_CON(7), 10, GFLAGS),

    GATE(0, "dpll_ddr", "dpll", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(1), 8, GFLAGS),
    GATE(0, "gpll_ddr", "gpll", 0, RK3368_CLKGATE_CON(1), 9, GFLAGS),
    COMPOSITE_DDRCLK(SCLK_DDRCLK, "sclock_ddrc", mux_ddrphy_p, 0, RK3368_CLKSEL_CON(13), 4, 1, 0, 0, ROCKCHIP_DDRCLK_SCPI),

    COMPOSITE_NOGATE_DIVTBL(0, "ddrphy_src", mux_ddrphy_p, CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(13), 4, 1, MFLAGS, 0, 2, DFLAGS, div_ddrphy_t),

    FACTOR_GATE(0, "sclock_ddr", "ddrphy_src", CLK_IGNORE_UNUSED, 1, 4, RK3368_CLKGATE_CON(6), 14, GFLAGS),
    GATE(0, "sclock_ddr4x", "ddrphy_src", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(6), 15, GFLAGS),

    GATE(0, "gpll_aclock_bus", "gpll", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(1), 10, GFLAGS),
    GATE(0, "cpll_aclock_bus", "cpll", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(1), 11, GFLAGS),
    COMPOSITE_NOGATE(0, "aclock_bus_src", mux_aclock_bus_src_p, CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(8), 7, 1, MFLAGS, 0, 5, DFLAGS),

    GATE(ACLK_BUS, "aclock_bus", "aclock_bus_src", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(1), 0, GFLAGS),
    COMPOSITE_NOMUX(
        PCLK_BUS, "pclock_bus", "aclock_bus_src", CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(8), 12, 3, DFLAGS, RK3368_CLKGATE_CON(1), 2, GFLAGS),
    COMPOSITE_NOMUX(
        HCLK_BUS, "hclock_bus", "aclock_bus_src", CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(8), 8, 2, DFLAGS, RK3368_CLKGATE_CON(1), 1, GFLAGS),
    COMPOSITE_NOMUX(SCLK_CRYPTO, "sclock_crypto", "aclock_bus_src", 0, RK3368_CLKSEL_CON(10), 14, 2, DFLAGS, RK3368_CLKGATE_CON(7), 2, GFLAGS),

    COMPOSITE(
        0, "fclock_mcu_src", mux_pll_src_cpll_gpll_p, CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(12), 7, 1, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(1), 3,
        GFLAGS),
    /*
     * stclock_mcu is listed as child of fclock_mcu_src in diagram 5,
     * but stclock_mcu has an additional own divider in diagram 2
     */
    COMPOSITE_NOMUX(0, "stclock_mcu", "fclock_mcu_src", CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(12), 8, 3, DFLAGS, RK3368_CLKGATE_CON(13), 13, GFLAGS),

    COMPOSITE(0, "i2s_8ch_src", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(27), 12, 1, MFLAGS, 0, 7, DFLAGS, RK3368_CLKGATE_CON(6), 1, GFLAGS),
    COMPOSITE_FRACMUX(
        0, "i2s_8ch_frac", "i2s_8ch_src", CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(28), 0, RK3368_CLKGATE_CON(6), 2, GFLAGS, &rk3368_i2s_8ch_fracmux,
        RK3368_I2S_FRAC_MAX_PRATE),
    COMPOSITE_NODIV(
        SCLK_I2S_8CH_OUT, "i2s_8ch_clockout", mux_i2s_8ch_clockout_p, 0, RK3368_CLKSEL_CON(27), 15, 1, MFLAGS, RK3368_CLKGATE_CON(6), 0, GFLAGS),
    GATE(SCLK_I2S_8CH, "sclock_i2s_8ch", "i2s_8ch_pre", CLK_SET_RATE_PARENT, RK3368_CLKGATE_CON(6), 3, GFLAGS),
    COMPOSITE(0, "spdif_8ch_src", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(31), 12, 1, MFLAGS, 0, 7, DFLAGS, RK3368_CLKGATE_CON(6), 4, GFLAGS),
    COMPOSITE_FRACMUX(
        0, "spdif_8ch_frac", "spdif_8ch_src", CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(32), 0, RK3368_CLKGATE_CON(6), 5, GFLAGS,
        &rk3368_spdif_8ch_fracmux, RK3368_SPDIF_FRAC_MAX_PRATE),
    GATE(SCLK_SPDIF_8CH, "sclock_spdif_8ch", "spdif_8ch_pre", CLK_SET_RATE_PARENT, RK3368_CLKGATE_CON(6), 6, GFLAGS),
    COMPOSITE(0, "i2s_2ch_src", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(53), 12, 1, MFLAGS, 0, 7, DFLAGS, RK3368_CLKGATE_CON(5), 13, GFLAGS),
    COMPOSITE_FRACMUX(
        0, "i2s_2ch_frac", "i2s_2ch_src", CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(54), 0, RK3368_CLKGATE_CON(5), 14, GFLAGS, &rk3368_i2s_2ch_fracmux,
        RK3368_I2S_FRAC_MAX_PRATE),
    GATE(SCLK_I2S_2CH, "sclock_i2s_2ch", "i2s_2ch_pre", CLK_SET_RATE_PARENT, RK3368_CLKGATE_CON(5), 15, GFLAGS),

    COMPOSITE(
        SCLK_TSP, "sclock_tsp", mux_pll_src_cpll_gpll_npll_p, 0, RK3368_CLKSEL_CON(46), 6, 2, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(6), 12,
        GFLAGS),
    GATE(SCLK_HSADC_TSP, "sclock_hsadc_tsp", "ext_hsadc_tsp", 0, RK3368_CLKGATE_CON(13), 7, GFLAGS),

    MUX(0, "uart_src", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(35), 12, 1, MFLAGS),
    COMPOSITE_NOMUX(0, "uart2_src", "uart_src", 0, RK3368_CLKSEL_CON(37), 0, 7, DFLAGS, RK3368_CLKGATE_CON(2), 4, GFLAGS),
    MUX(SCLK_UART2, "sclock_uart2", mux_uart2_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(37), 8, 1, MFLAGS),

    /*
     * Clock-Architecture Diagram 3
     */

    COMPOSITE(
        0, "aclock_vepu", mux_pll_src_cpll_gpll_npll_usb_p, 0, RK3368_CLKSEL_CON(15), 6, 2, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(4), 6, GFLAGS),
    COMPOSITE(
        0, "aclock_vdpu", mux_pll_src_cpll_gpll_npll_usb_p, 0, RK3368_CLKSEL_CON(15), 14, 2, MFLAGS, 8, 5, DFLAGS, RK3368_CLKGATE_CON(4), 7, GFLAGS),

    /*
     * We use aclock_vdpu by default ---GRF_SOC_CON0[7] setting in system,
     * so we ignore the mux and make clocks nodes as following,
     */
    FACTOR_GATE(0, "hclock_video_pre", "aclock_vdpu", 0, 1, 4, RK3368_CLKGATE_CON(4), 8, GFLAGS),

    COMPOSITE(
        0, "sclock_hevc_cabac_src", mux_pll_src_cpll_gpll_npll_usb_p, 0, RK3368_CLKSEL_CON(17), 6, 2, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(5), 1,
        GFLAGS),
    COMPOSITE(
        0, "sclock_hevc_core_src", mux_pll_src_cpll_gpll_npll_usb_p, 0, RK3368_CLKSEL_CON(17), 14, 2, MFLAGS, 8, 5, DFLAGS, RK3368_CLKGATE_CON(5), 2,
        GFLAGS),

    COMPOSITE(
        0, "aclock_vio0", mux_pll_src_cpll_gpll_usb_p, CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(19), 6, 2, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(4), 0,
        GFLAGS),
    DIV(0, "hclock_vio", "aclock_vio0", 0, RK3368_CLKSEL_CON(21), 0, 5, DFLAGS),

    COMPOSITE(
        0, "aclock_rga_pre", mux_pll_src_cpll_gpll_usb_p, 0, RK3368_CLKSEL_CON(18), 14, 2, MFLAGS, 8, 5, DFLAGS, RK3368_CLKGATE_CON(4), 3, GFLAGS),
    COMPOSITE(
        SCLK_RGA, "sclock_rga", mux_pll_src_cpll_gpll_usb_p, 0, RK3368_CLKSEL_CON(18), 6, 2, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(4), 4, GFLAGS),

    COMPOSITE(
        DCLK_VOP, "dclock_vop", mux_pll_src_dmycpll_dmygpll_npll_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(20), 8, 2, MFLAGS, 0, 8, DFLAGS,
        RK3368_CLKGATE_CON(4), 1, GFLAGS),

    GATE(SCLK_VOP0_PWM, "sclock_vop0_pwm", "xin24m", 0, RK3368_CLKGATE_CON(4), 2, GFLAGS),

    COMPOSITE(
        SCLK_ISP, "sclock_isp", mux_pll_src_cpll_gpll_npll_npll_p, 0, RK3368_CLKSEL_CON(22), 6, 2, MFLAGS, 0, 6, DFLAGS, RK3368_CLKGATE_CON(4), 9,
        GFLAGS),

    GATE(0, "pclock_isp_in", "ext_isp", 0, RK3368_CLKGATE_CON(17), 2, GFLAGS),
    INVERTER(PCLK_ISP, "pclock_isp", "pclock_isp_in", RK3368_CLKSEL_CON(21), 6, IFLAGS),

    GATE(0, "pclock_vip_in", "ext_vip", 0, RK3368_CLKGATE_CON(16), 13, GFLAGS),
    INVERTER(PCLK_VIP, "pclock_vip", "pclock_vip_in", RK3368_CLKSEL_CON(21), 13, IFLAGS),

    GATE(SCLK_HDMI_HDCP, "sclock_hdmi_hdcp", "xin24m", 0, RK3368_CLKGATE_CON(4), 13, GFLAGS),
    GATE(SCLK_HDMI_CEC, "sclock_hdmi_cec", "xin32k", 0, RK3368_CLKGATE_CON(4), 12, GFLAGS),

    COMPOSITE_NODIV(SCLK_VIP_SRC, "vip_src", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(21), 15, 1, MFLAGS, RK3368_CLKGATE_CON(4), 5, GFLAGS),
    COMPOSITE_NOGATE(SCLK_VIP_OUT, "sclock_vip_out", mux_vip_out_p, 0, RK3368_CLKSEL_CON(21), 14, 1, MFLAGS, 8, 5, DFLAGS),

    COMPOSITE_NODIV(SCLK_EDP_24M, "sclock_edp_24m", mux_edp_24m_p, 0, RK3368_CLKSEL_CON(23), 8, 1, MFLAGS, RK3368_CLKGATE_CON(5), 4, GFLAGS),
    COMPOSITE(
        SCLK_EDP, "sclock_edp", mux_pll_src_cpll_gpll_npll_npll_p, 0, RK3368_CLKSEL_CON(23), 6, 2, MFLAGS, 0, 6, DFLAGS, RK3368_CLKGATE_CON(5), 3,
        GFLAGS),

    COMPOSITE(
        SCLK_HDCP, "sclock_hdcp", mux_pll_src_cpll_gpll_npll_npll_p, 0, RK3368_CLKSEL_CON(55), 6, 2, MFLAGS, 0, 6, DFLAGS, RK3368_CLKGATE_CON(5), 5,
        GFLAGS),

    DIV(0, "pclock_pd_alive", "gpll", 0, RK3368_CLKSEL_CON(10), 8, 5, DFLAGS),

    /* sclock_timer has a gate in the sgrf */

    COMPOSITE_NOMUX(0, "pclock_pd_pmu", "gpll", CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(10), 0, 5, DFLAGS, RK3368_CLKGATE_CON(7), 9, GFLAGS),
    GATE(SCLK_PVTM_PMU, "sclock_pvtm_pmu", "xin24m", 0, RK3368_CLKGATE_CON(7), 3, GFLAGS),
    COMPOSITE(
        0, "sclock_gpu_core_src", mux_pll_src_cpll_gpll_usb_npll_p, 0, RK3368_CLKSEL_CON(14), 6, 2, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(4), 11,
        GFLAGS),
    MUX(0, "aclock_gpu_src", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(14), 14, 1, MFLAGS),
    COMPOSITE_NOMUX(0, "aclock_gpu_mem_pre", "aclock_gpu_src", 0, RK3368_CLKSEL_CON(14), 8, 5, DFLAGS, RK3368_CLKGATE_CON(5), 8, GFLAGS),
    COMPOSITE_NOMUX(0, "aclock_gpu_cfg_pre", "aclock_gpu_src", 0, RK3368_CLKSEL_CON(16), 8, 5, DFLAGS, RK3368_CLKGATE_CON(5), 9, GFLAGS),
    GATE(SCLK_PVTM_GPU, "sclock_pvtm_gpu", "xin24m", 0, RK3368_CLKGATE_CON(7), 11, GFLAGS),

    COMPOSITE(
        0, "aclock_peri_src", mux_pll_src_cpll_gpll_p, CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(9), 7, 1, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(3), 0,
        GFLAGS),
    COMPOSITE_NOMUX(
        PCLK_PERI, "pclock_peri", "aclock_peri_src", 0, RK3368_CLKSEL_CON(9), 12, 2, DFLAGS | CLK_DIVIDER_POWER_OF_TWO, RK3368_CLKGATE_CON(3), 3,
        GFLAGS),
    COMPOSITE_NOMUX(
        HCLK_PERI, "hclock_peri", "aclock_peri_src", CLK_IGNORE_UNUSED, RK3368_CLKSEL_CON(9), 8, 2, DFLAGS | CLK_DIVIDER_POWER_OF_TWO,
        RK3368_CLKGATE_CON(3), 2, GFLAGS),
    GATE(ACLK_PERI, "aclock_peri", "aclock_peri_src", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(3), 1, GFLAGS),

    GATE(SCLK_MIPIDSI_24M, "sclock_mipidsi_24m", "xin24m", 0, RK3368_CLKGATE_CON(4), 14, GFLAGS),

    /*
     * Clock-Architecture Diagram 4
     */

    COMPOSITE(
        SCLK_SPI0, "sclock_spi0", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(45), 7, 1, MFLAGS, 0, 7, DFLAGS, RK3368_CLKGATE_CON(3), 7, GFLAGS),
    COMPOSITE(
        SCLK_SPI1, "sclock_spi1", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(45), 15, 1, MFLAGS, 8, 7, DFLAGS, RK3368_CLKGATE_CON(3), 8, GFLAGS),
    COMPOSITE(
        SCLK_SPI2, "sclock_spi2", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(46), 15, 1, MFLAGS, 8, 7, DFLAGS, RK3368_CLKGATE_CON(3), 9, GFLAGS),

    COMPOSITE(SCLK_SDMMC, "sclock_sdmmc", mux_mmc_src_p, 0, RK3368_CLKSEL_CON(50), 8, 2, MFLAGS, 0, 7, DFLAGS, RK3368_CLKGATE_CON(7), 12, GFLAGS),
    COMPOSITE(SCLK_SDIO0, "sclock_sdio0", mux_mmc_src_p, 0, RK3368_CLKSEL_CON(48), 8, 2, MFLAGS, 0, 7, DFLAGS, RK3368_CLKGATE_CON(7), 13, GFLAGS),
    COMPOSITE(SCLK_EMMC, "sclock_emmc", mux_mmc_src_p, 0, RK3368_CLKSEL_CON(51), 8, 2, MFLAGS, 0, 7, DFLAGS, RK3368_CLKGATE_CON(7), 15, GFLAGS),

    MMC(SCLK_SDMMC_DRV, "sdmmc_drv", "sclock_sdmmc", RK3368_SDMMC_CON0, 1),
    MMC(SCLK_SDMMC_SAMPLE, "sdmmc_sample", "sclock_sdmmc", RK3368_SDMMC_CON1, 0),

    MMC(SCLK_SDIO0_DRV, "sdio0_drv", "sclock_sdio0", RK3368_SDIO0_CON0, 1),
    MMC(SCLK_SDIO0_SAMPLE, "sdio0_sample", "sclock_sdio0", RK3368_SDIO0_CON1, 0),

    MMC(SCLK_EMMC_DRV, "emmc_drv", "sclock_emmc", RK3368_EMMC_CON0, 1),
    MMC(SCLK_EMMC_SAMPLE, "emmc_sample", "sclock_emmc", RK3368_EMMC_CON1, 0),

    GATE(SCLK_OTGPHY0, "sclock_otgphy0", "xin24m", 0, RK3368_CLKGATE_CON(8), 1, GFLAGS),

    /* pmu_grf_soc_con0[6] allows to select between xin32k and pvtm_pmu */
    GATE(SCLK_OTG_ADP, "sclock_otg_adp", "xin32k", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(8), 4, GFLAGS),

    /* pmu_grf_soc_con0[6] allows to select between xin32k and pvtm_pmu */
    COMPOSITE_NOMUX(SCLK_TSADC, "sclock_tsadc", "xin32k", 0, RK3368_CLKSEL_CON(25), 0, 6, DFLAGS, RK3368_CLKGATE_CON(3), 5, GFLAGS),

    COMPOSITE_NOMUX(SCLK_SARADC, "sclock_saradc", "xin24m", 0, RK3368_CLKSEL_CON(25), 8, 8, DFLAGS, RK3368_CLKGATE_CON(3), 6, GFLAGS),

    COMPOSITE(
        SCLK_NANDC0, "sclock_nandc0", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(47), 7, 1, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(7), 8,
        GFLAGS),

    COMPOSITE(
        SCLK_SFC, "sclock_sfc", mux_pll_src_cpll_gpll_p, 0, RK3368_CLKSEL_CON(52), 7, 1, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(6), 7, GFLAGS),

    COMPOSITE(
        0, "uart0_src", mux_pll_src_cpll_gpll_usb_usb_p, 0, RK3368_CLKSEL_CON(33), 12, 2, MFLAGS, 0, 7, DFLAGS, RK3368_CLKGATE_CON(2), 0, GFLAGS),
    COMPOSITE_FRACMUX(
        0, "uart0_frac", "uart0_src", CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(34), 0, RK3368_CLKGATE_CON(2), 1, GFLAGS, &rk3368_uart0_fracmux,
        RK3368_UART_FRAC_MAX_PRATE),

    COMPOSITE_NOMUX(0, "uart1_src", "uart_src", 0, RK3368_CLKSEL_CON(35), 0, 7, DFLAGS, RK3368_CLKGATE_CON(2), 2, GFLAGS),
    COMPOSITE_FRACMUX(
        0, "uart1_frac", "uart1_src", CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(36), 0, RK3368_CLKGATE_CON(2), 3, GFLAGS, &rk3368_uart1_fracmux,
        RK3368_UART_FRAC_MAX_PRATE),

    COMPOSITE_NOMUX(0, "uart3_src", "uart_src", 0, RK3368_CLKSEL_CON(39), 0, 7, DFLAGS, RK3368_CLKGATE_CON(2), 6, GFLAGS),
    COMPOSITE_FRACMUX(
        0, "uart3_frac", "uart3_src", CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(40), 0, RK3368_CLKGATE_CON(2), 7, GFLAGS, &rk3368_uart3_fracmux,
        RK3368_UART_FRAC_MAX_PRATE),

    COMPOSITE_NOMUX(0, "uart4_src", "uart_src", 0, RK3368_CLKSEL_CON(41), 0, 7, DFLAGS, RK3368_CLKGATE_CON(2), 8, GFLAGS),
    COMPOSITE_FRACMUX(
        0, "uart4_frac", "uart4_src", CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(42), 0, RK3368_CLKGATE_CON(2), 9, GFLAGS, &rk3368_uart4_fracmux,
        RK3368_UART_FRAC_MAX_PRATE),

    COMPOSITE(0, "mac_pll_src", mux_pll_src_npll_cpll_gpll_p, 0, RK3368_CLKSEL_CON(43), 6, 2, MFLAGS, 0, 5, DFLAGS, RK3368_CLKGATE_CON(3), 4, GFLAGS),
    MUX(SCLK_MAC, "mac_clock", mux_mac_p, CLK_SET_RATE_PARENT, RK3368_CLKSEL_CON(43), 8, 1, MFLAGS),
    GATE(SCLK_MACREF_OUT, "sclock_macref_out", "mac_clock", 0, RK3368_CLKGATE_CON(7), 7, GFLAGS),
    GATE(SCLK_MACREF, "sclock_macref", "mac_clock", 0, RK3368_CLKGATE_CON(7), 6, GFLAGS),
    GATE(SCLK_MAC_RX, "sclock_mac_rx", "mac_clock", 0, RK3368_CLKGATE_CON(7), 4, GFLAGS),
    GATE(SCLK_MAC_TX, "sclock_mac_tx", "mac_clock", 0, RK3368_CLKGATE_CON(7), 5, GFLAGS),

    GATE(0, "jtag", "ext_jtag", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(7), 0, GFLAGS),

    COMPOSITE_NODIV(0, "hsic_usbphy_480m", mux_hsic_usbphy480m_p, 0, RK3368_CLKSEL_CON(26), 8, 2, MFLAGS, RK3368_CLKGATE_CON(8), 0, GFLAGS),
    COMPOSITE_NODIV(
        SCLK_HSICPHY480M, "sclock_hsicphy480m", mux_hsicphy480m_p, 0, RK3368_CLKSEL_CON(26), 12, 2, MFLAGS, RK3368_CLKGATE_CON(8), 7, GFLAGS),
    GATE(SCLK_HSICPHY12M, "sclock_hsicphy12m", "xin12m", 0, RK3368_CLKGATE_CON(8), 6, GFLAGS),

    /*
     * Clock-Architecture Diagram 5
     */

    /* aclock_cci_pre gates */
    GATE(0, "aclock_core_niu_cpup", "aclock_cci_pre", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(11), 4, GFLAGS),
    GATE(0, "aclock_core_niu_cci", "aclock_cci_pre", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(11), 3, GFLAGS),
    GATE(0, "aclock_cci400", "aclock_cci_pre", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(11), 2, GFLAGS),
    GATE(0, "aclock_adb400m_pd_core_b", "aclock_cci_pre", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(11), 1, GFLAGS),
    GATE(0, "aclock_adb400m_pd_core_l", "aclock_cci_pre", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(11), 0, GFLAGS),

    /* aclkm_core_* gates */
    GATE(0, "aclock_adb400s_pd_core_b", "aclkm_core_b", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(10), 0, GFLAGS),
    GATE(0, "aclock_adb400s_pd_core_l", "aclkm_core_l", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(9), 0, GFLAGS),

    /* armclk* gates */
    GATE(0, "sclock_dbg_pd_core_b", "armclkb", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(10), 1, GFLAGS),
    GATE(0, "sclock_dbg_pd_core_l", "armclkl", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(9), 1, GFLAGS),

    /* sclock_cs_pre gates */
    GATE(0, "sclock_dbg", "sclock_cs_pre", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(11), 7, GFLAGS),
    GATE(0, "pclock_core_niu_sdbg", "sclock_cs_pre", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(11), 6, GFLAGS),
    GATE(0, "hclock_core_niu_dbg", "sclock_cs_pre", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(11), 5, GFLAGS),

    /* aclock_bus gates */
    GATE(0, "aclock_strc_sys", "aclock_bus", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(12), 12, GFLAGS),
    GATE(ACLK_DMAC_BUS, "aclock_dmac_bus", "aclock_bus", 0, RK3368_CLKGATE_CON(12), 11, GFLAGS),
    GATE(0, "sclock_intmem1", "aclock_bus", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(12), 6, GFLAGS),
    GATE(0, "sclock_intmem0", "aclock_bus", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(12), 5, GFLAGS),
    GATE(0, "aclock_intmem", "aclock_bus", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(12), 4, GFLAGS),
    GATE(0, "aclock_gic400", "aclock_bus", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(13), 9, GFLAGS),

    /* sclock_ddr gates */
    GATE(0, "nclock_ddrupctl", "sclock_ddr", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(13), 2, GFLAGS),

    /* clock_hsadc_tsp is part of diagram2 */

    /* fclock_mcu_src gates */
    GATE(0, "hclock_noc_mcu", "fclock_mcu_src", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(13), 14, GFLAGS),
    GATE(0, "fclock_mcu", "fclock_mcu_src", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(13), 12, GFLAGS),
    GATE(0, "hclock_mcu", "fclock_mcu_src", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(13), 11, GFLAGS),

    /* hclock_cpu gates */
    GATE(HCLK_SPDIF, "hclock_spdif", "hclock_bus", 0, RK3368_CLKGATE_CON(12), 10, GFLAGS),
    GATE(HCLK_ROM, "hclock_rom", "hclock_bus", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(12), 9, GFLAGS),
    GATE(HCLK_I2S_2CH, "hclock_i2s_2ch", "hclock_bus", 0, RK3368_CLKGATE_CON(12), 8, GFLAGS),
    GATE(HCLK_I2S_8CH, "hclock_i2s_8ch", "hclock_bus", 0, RK3368_CLKGATE_CON(12), 7, GFLAGS),
    GATE(HCLK_TSP, "hclock_tsp", "hclock_bus", 0, RK3368_CLKGATE_CON(13), 10, GFLAGS),
    GATE(HCLK_CRYPTO, "hclock_crypto", "hclock_bus", 0, RK3368_CLKGATE_CON(13), 4, GFLAGS),
    GATE(MCLK_CRYPTO, "mclock_crypto", "hclock_bus", 0, RK3368_CLKGATE_CON(13), 3, GFLAGS),

    /* pclock_cpu gates */
    GATE(PCLK_DDRPHY, "pclock_ddrphy", "pclock_bus", 0, RK3368_CLKGATE_CON(12), 14, GFLAGS),
    GATE(PCLK_DDRUPCTL, "pclock_ddrupctl", "pclock_bus", 0, RK3368_CLKGATE_CON(12), 13, GFLAGS),
    GATE(PCLK_I2C1, "pclock_i2c1", "pclock_bus", 0, RK3368_CLKGATE_CON(12), 3, GFLAGS),
    GATE(PCLK_I2C0, "pclock_i2c0", "pclock_bus", 0, RK3368_CLKGATE_CON(12), 2, GFLAGS),
    GATE(PCLK_MAILBOX, "pclock_mailbox", "pclock_bus", 0, RK3368_CLKGATE_CON(12), 1, GFLAGS),
    GATE(PCLK_PWM0, "pclock_pwm0", "pclock_bus", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(12), 0, GFLAGS),
    GATE(PCLK_SIM, "pclock_sim", "pclock_bus", 0, RK3368_CLKGATE_CON(13), 8, GFLAGS),
    GATE(PCLK_PWM1, "pclock_pwm1", "pclock_bus", 0, RK3368_CLKGATE_CON(13), 6, GFLAGS),
    GATE(PCLK_UART2, "pclock_uart2", "pclock_bus", 0, RK3368_CLKGATE_CON(13), 5, GFLAGS),
    GATE(PCLK_EFUSE256, "pclock_efuse_256", "pclock_bus", 0, RK3368_CLKGATE_CON(13), 1, GFLAGS),
    GATE(PCLK_EFUSE1024, "pclock_efuse_1024", "pclock_bus", 0, RK3368_CLKGATE_CON(13), 0, GFLAGS),

    /*
     * video clk gates
     * aclock_video(_pre) can actually select between parents of aclock_vdpu
     * and aclock_vepu by setting bit GRF_SOC_CON0[7].
     */
    GATE(ACLK_VIDEO, "aclock_video", "aclock_vdpu", 0, RK3368_CLKGATE_CON(15), 0, GFLAGS),
    GATE(SCLK_HEVC_CABAC, "sclock_hevc_cabac", "sclock_hevc_cabac_src", 0, RK3368_CLKGATE_CON(15), 3, GFLAGS),
    GATE(SCLK_HEVC_CORE, "sclock_hevc_core", "sclock_hevc_core_src", 0, RK3368_CLKGATE_CON(15), 2, GFLAGS),
    GATE(HCLK_VIDEO, "hclock_video", "hclock_video_pre", 0, RK3368_CLKGATE_CON(15), 1, GFLAGS),

    /* aclock_rga_pre gates */
    GATE(ACLK_VIO1_NOC, "aclock_vio1_noc", "aclock_rga_pre", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(16), 10, GFLAGS),
    GATE(ACLK_RGA, "aclock_rga", "aclock_rga_pre", 0, RK3368_CLKGATE_CON(16), 0, GFLAGS),
    GATE(ACLK_HDCP, "aclock_hdcp", "aclock_rga_pre", 0, RK3368_CLKGATE_CON(17), 10, GFLAGS),

    /* aclock_vio0 gates */
    GATE(ACLK_VIP, "aclock_vip", "aclock_vio0", 0, RK3368_CLKGATE_CON(16), 11, GFLAGS),
    GATE(ACLK_VIO0_NOC, "aclock_vio0_noc", "aclock_vio0", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(16), 9, GFLAGS),
    GATE(ACLK_VOP, "aclock_vop", "aclock_vio0", 0, RK3368_CLKGATE_CON(16), 5, GFLAGS),
    GATE(ACLK_VOP_IEP, "aclock_vop_iep", "aclock_vio0", 0, RK3368_CLKGATE_CON(16), 4, GFLAGS),
    GATE(ACLK_IEP, "aclock_iep", "aclock_vio0", 0, RK3368_CLKGATE_CON(16), 2, GFLAGS),

    /* sclock_isp gates */
    GATE(HCLK_ISP, "hclock_isp", "sclock_isp", 0, RK3368_CLKGATE_CON(16), 14, GFLAGS),
    GATE(ACLK_ISP, "aclock_isp", "sclock_isp", 0, RK3368_CLKGATE_CON(17), 0, GFLAGS),

    /* hclock_vio gates */
    GATE(HCLK_VIP, "hclock_vip", "hclock_vio", 0, RK3368_CLKGATE_CON(16), 12, GFLAGS),
    GATE(HCLK_VIO_NOC, "hclock_vio_noc", "hclock_vio", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(16), 8, GFLAGS),
    GATE(HCLK_VIO_AHB_ARBI, "hclock_vio_ahb_arbi", "hclock_vio", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(16), 7, GFLAGS),
    GATE(HCLK_VOP, "hclock_vop", "hclock_vio", 0, RK3368_CLKGATE_CON(16), 6, GFLAGS),
    GATE(HCLK_IEP, "hclock_iep", "hclock_vio", 0, RK3368_CLKGATE_CON(16), 3, GFLAGS),
    GATE(HCLK_RGA, "hclock_rga", "hclock_vio", 0, RK3368_CLKGATE_CON(16), 1, GFLAGS),
    GATE(HCLK_VIO_HDCPMMU, "hclock_hdcpmmu", "hclock_vio", 0, RK3368_CLKGATE_CON(17), 12, GFLAGS),
    GATE(HCLK_VIO_H2P, "hclock_vio_h2p", "hclock_vio", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(17), 7, GFLAGS),

    /*
     * pclock_vio gates
     * pclock_vio comes from the exactly same source as hclock_vio
     */
    GATE(PCLK_HDCP, "pclock_hdcp", "hclock_vio", 0, RK3368_CLKGATE_CON(17), 11, GFLAGS),
    GATE(PCLK_EDP_CTRL, "pclock_edp_ctrl", "hclock_vio", 0, RK3368_CLKGATE_CON(17), 9, GFLAGS),
    GATE(PCLK_VIO_H2P, "pclock_vio_h2p", "hclock_vio", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(17), 8, GFLAGS),
    GATE(PCLK_HDMI_CTRL, "pclock_hdmi_ctrl", "hclock_vio", 0, RK3368_CLKGATE_CON(17), 6, GFLAGS),
    GATE(PCLK_MIPI_CSI, "pclock_mipi_csi", "hclock_vio", 0, RK3368_CLKGATE_CON(17), 4, GFLAGS),
    GATE(PCLK_MIPI_DSI0, "pclock_mipi_dsi0", "hclock_vio", 0, RK3368_CLKGATE_CON(17), 3, GFLAGS),

    /* ext_vip gates in diagram3 */

    /* gpu gates */
    GATE(SCLK_GPU_CORE, "sclock_gpu_core", "sclock_gpu_core_src", 0, RK3368_CLKGATE_CON(18), 2, GFLAGS),
    GATE(ACLK_GPU_MEM, "aclock_gpu_mem", "aclock_gpu_mem_pre", 0, RK3368_CLKGATE_CON(18), 1, GFLAGS),
    GATE(ACLK_GPU_CFG, "aclock_gpu_cfg", "aclock_gpu_cfg_pre", 0, RK3368_CLKGATE_CON(18), 0, GFLAGS),

    /* aclock_peri gates */
    GATE(ACLK_DMAC_PERI, "aclock_dmac_peri", "aclock_peri", 0, RK3368_CLKGATE_CON(19), 3, GFLAGS),
    GATE(0, "aclock_peri_axi_matrix", "aclock_peri", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(19), 2, GFLAGS),
    GATE(HCLK_SFC, "hclock_sfc", "aclock_peri", 0, RK3368_CLKGATE_CON(20), 15, GFLAGS),
    GATE(ACLK_GMAC, "aclock_gmac", "aclock_peri", 0, RK3368_CLKGATE_CON(20), 13, GFLAGS),
    GATE(0, "aclock_peri_niu", "aclock_peri", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(20), 8, GFLAGS),
    GATE(ACLK_PERI_MMU, "aclock_peri_mmu", "aclock_peri", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(21), 4, GFLAGS),

    /* hclock_peri gates */
    GATE(0, "hclock_peri_axi_matrix", "hclock_peri", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(19), 0, GFLAGS),
    GATE(HCLK_NANDC0, "hclock_nandc0", "hclock_peri", 0, RK3368_CLKGATE_CON(20), 11, GFLAGS),
    GATE(0, "hclock_mmc_peri", "hclock_peri", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(20), 10, GFLAGS),
    GATE(0, "hclock_emem_peri", "hclock_peri", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(20), 9, GFLAGS),
    GATE(0, "hclock_peri_ahb_arbi", "hclock_peri", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(20), 7, GFLAGS),
    GATE(HCLK_USB_PERI, "hclock_usb_peri", "hclock_peri", 0, RK3368_CLKGATE_CON(20), 6, GFLAGS),
    GATE(HCLK_HSIC, "hclock_hsic", "hclock_peri", 0, RK3368_CLKGATE_CON(20), 5, GFLAGS),
    GATE(HCLK_HOST1, "hclock_host1", "hclock_peri", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(20), 4, GFLAGS),
    GATE(HCLK_HOST0, "hclock_host0", "hclock_peri", 0, RK3368_CLKGATE_CON(20), 3, GFLAGS),
    GATE(0, "pmu_hclock_otg0", "hclock_peri", 0, RK3368_CLKGATE_CON(20), 2, GFLAGS),
    GATE(HCLK_OTG0, "hclock_otg0", "hclock_peri", 0, RK3368_CLKGATE_CON(20), 1, GFLAGS),
    GATE(HCLK_HSADC, "hclock_hsadc", "hclock_peri", 0, RK3368_CLKGATE_CON(21), 3, GFLAGS),
    GATE(HCLK_EMMC, "hclock_emmc", "hclock_peri", 0, RK3368_CLKGATE_CON(21), 2, GFLAGS),
    GATE(HCLK_SDIO0, "hclock_sdio0", "hclock_peri", 0, RK3368_CLKGATE_CON(21), 1, GFLAGS),
    GATE(HCLK_SDMMC, "hclock_sdmmc", "hclock_peri", 0, RK3368_CLKGATE_CON(21), 0, GFLAGS),

    /* pclock_peri gates */
    GATE(PCLK_SARADC, "pclock_saradc", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 15, GFLAGS),
    GATE(PCLK_I2C5, "pclock_i2c5", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 14, GFLAGS),
    GATE(PCLK_I2C4, "pclock_i2c4", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 13, GFLAGS),
    GATE(PCLK_I2C3, "pclock_i2c3", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 12, GFLAGS),
    GATE(PCLK_I2C2, "pclock_i2c2", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 11, GFLAGS),
    GATE(PCLK_UART4, "pclock_uart4", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 10, GFLAGS),
    GATE(PCLK_UART3, "pclock_uart3", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 9, GFLAGS),
    GATE(PCLK_UART1, "pclock_uart1", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 8, GFLAGS),
    GATE(PCLK_UART0, "pclock_uart0", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 7, GFLAGS),
    GATE(PCLK_SPI2, "pclock_spi2", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 6, GFLAGS),
    GATE(PCLK_SPI1, "pclock_spi1", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 5, GFLAGS),
    GATE(PCLK_SPI0, "pclock_spi0", "pclock_peri", 0, RK3368_CLKGATE_CON(19), 4, GFLAGS),
    GATE(0, "pclock_peri_axi_matrix", "pclock_peri", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(19), 1, GFLAGS),
    GATE(PCLK_GMAC, "pclock_gmac", "pclock_peri", 0, RK3368_CLKGATE_CON(20), 14, GFLAGS),
    GATE(PCLK_TSADC, "pclock_tsadc", "pclock_peri", 0, RK3368_CLKGATE_CON(20), 0, GFLAGS),

    /* pclock_pd_alive gates */
    GATE(PCLK_TIMER1, "pclock_timer1", "pclock_pd_alive", 0, RK3368_CLKGATE_CON(22), 13, GFLAGS),
    GATE(PCLK_TIMER0, "pclock_timer0", "pclock_pd_alive", 0, RK3368_CLKGATE_CON(22), 12, GFLAGS),
    GATE(0, "pclock_alive_niu", "pclock_pd_alive", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(22), 9, GFLAGS),
    GATE(PCLK_GRF, "pclock_grf", "pclock_pd_alive", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(22), 8, GFLAGS),
    GATE(PCLK_GPIO3, "pclock_gpio3", "pclock_pd_alive", 0, RK3368_CLKGATE_CON(22), 3, GFLAGS),
    GATE(PCLK_GPIO2, "pclock_gpio2", "pclock_pd_alive", 0, RK3368_CLKGATE_CON(22), 2, GFLAGS),
    GATE(PCLK_GPIO1, "pclock_gpio1", "pclock_pd_alive", 0, RK3368_CLKGATE_CON(22), 1, GFLAGS),

    /*
     * pclock_vio gates
     * pclock_vio comes from the exactly same source as hclock_vio
     */
    GATE(PCLK_DPHYRX, "pclock_dphyrx", "hclock_vio", 0, RK3368_CLKGATE_CON(22), 11, GFLAGS),
    GATE(PCLK_DPHYTX0, "pclock_dphytx", "hclock_vio", 0, RK3368_CLKGATE_CON(22), 10, GFLAGS),

    /* pclock_pd_pmu gates */
    GATE(PCLK_PMUGRF, "pclock_pmugrf", "pclock_pd_pmu", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(23), 5, GFLAGS),
    GATE(PCLK_GPIO0, "pclock_gpio0", "pclock_pd_pmu", 0, RK3368_CLKGATE_CON(23), 4, GFLAGS),
    GATE(PCLK_SGRF, "pclock_sgrf", "pclock_pd_pmu", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(23), 3, GFLAGS),
    GATE(0, "pclock_pmu_noc", "pclock_pd_pmu", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(23), 2, GFLAGS),
    GATE(0, "pclock_intmem1", "pclock_pd_pmu", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(23), 1, GFLAGS),
    GATE(PCLK_PMU, "pclock_pmu", "pclock_pd_pmu", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(23), 0, GFLAGS),

    /* timer gates */
    GATE(SCLK_TIMER15, "sclock_timer15", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 11, GFLAGS),
    GATE(SCLK_TIMER14, "sclock_timer14", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 10, GFLAGS),
    GATE(SCLK_TIMER13, "sclock_timer13", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 9, GFLAGS),
    GATE(SCLK_TIMER12, "sclock_timer12", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 8, GFLAGS),
    GATE(SCLK_TIMER11, "sclock_timer11", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 7, GFLAGS),
    GATE(SCLK_TIMER10, "sclock_timer10", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 6, GFLAGS),
    GATE(SCLK_TIMER05, "sclock_timer05", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 5, GFLAGS),
    GATE(SCLK_TIMER04, "sclock_timer04", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 4, GFLAGS),
    GATE(SCLK_TIMER03, "sclock_timer03", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 3, GFLAGS),
    GATE(SCLK_TIMER02, "sclock_timer02", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 2, GFLAGS),
    GATE(SCLK_TIMER01, "sclock_timer01", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 1, GFLAGS),
    GATE(SCLK_TIMER00, "sclock_timer00", "xin24m", CLK_IGNORE_UNUSED, RK3368_CLKGATE_CON(24), 0, GFLAGS),
};

/*
 * 关键时钟名单：包含总线与外设时钟、两路 PMU 时钟、DDRPHY 与 DDR 控制器
 * 时钟。其中 pclock_pwm1 在许多板子上为 vdd_logic 供电，必须连同父时钟
 * 一直保持开启。
 */
static const char *const rk3368_critical_clocks[] __initconst = {
    "aclock_bus",
    "aclock_peri",
    /*
     * pwm1 supplies vdd_logic on a lot of boards, is currently unhandled
     * but needs to stay enabled there (including its parents) at all times.
     */
    "pclock_pwm1",
    "pclock_pd_pmu",
    "pclock_pd_alive",
    "pclock_peri",
    "hclock_peri",
    "pclock_ddrphy",
    "pclock_ddrupctl",
    "pmu_hclock_otg0",
    "aclock_dmac_bus",
};

/**
 * @brief 初始化 RK3368 时钟控制器并注册全部时钟。
 *
 * 映射 CRU 寄存器区，失败时打印错误返回；建立提供者上下文，失败时打印
 * 错误、解除映射并返回。随后注册 pclock_wdt 固定比例时钟（取自
 * pclock_pd_alive，比例 1 比 1），成功后按 PCLK_WDT 建立查找项，失败只
 * 告警。
 *
 * 之后依次注册 PLL 表（GRF 状态偏移 0x480）、分支表与关键时钟，分别用
 * cpuclkb 与 cpuclkl 的寄存器布局和频率表注册 armclkb、armclkl，再注册
 * 15 组软复位（基址偏移 0x300）与 0x280 的重启通知，最后登记时钟提供者。
 *
 * @note 大核簇频率表 rk3368_cpuclkb_rates 中 1.296GHz 条目误用了
 *       RK3368_CPUCLKL_RATE 宏，会改写到小核簇的 CLKSEL_CON(2) 与
 *       CLKSEL_CON(3)。属代码现状，本批仅登记不改。
 *
 * @param[in] np 设备树中 CRU 控制器节点。
 */
static void __init rk3368_clock_init(struct device_node *np)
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

    ctx = rockchip_clock_init(np, reg_base, CLK_NR_CLKS);

    if (IS_ERR(ctx)) {
        pr_err("%s: rockchip clk init failed\n", __func__);
        iounmap(reg_base);
        return;
    }

    /* Watchdog pclk is controlled by sgrf_soc_con3[7]. */
    clk = clock_register_fixed_factor(NULL, "pclock_wdt", "pclock_pd_alive", 0, 1, 1);

    if (IS_ERR(clk)) {
        pr_warn("%s: could not register clock pclock_wdt: %ld\n", __func__, PTR_ERR(clk));
    } else {
        rockchip_clock_add_lookup(ctx, clk, PCLK_WDT);
    }

    rockchip_clock_register_plls(ctx, rk3368_pll_clocks, ARRAY_SIZE(rk3368_pll_clocks), RK3368_GRF_SOC_STATUS0);
    rockchip_clock_register_branches(ctx, rk3368_clock_branches, ARRAY_SIZE(rk3368_clock_branches));
    rockchip_clock_protect_critical(rk3368_critical_clocks, ARRAY_SIZE(rk3368_critical_clocks));

    rockchip_clock_register_armclk(
        ctx, ARMCLKB, "armclkb", mux_armclkb_p, ARRAY_SIZE(mux_armclkb_p), &rk3368_cpuclkb_data, rk3368_cpuclkb_rates,
        ARRAY_SIZE(rk3368_cpuclkb_rates));

    rockchip_clock_register_armclk(
        ctx, ARMCLKL, "armclkl", mux_armclkl_p, ARRAY_SIZE(mux_armclkl_p), &rk3368_cpuclkl_data, rk3368_cpuclkl_rates,
        ARRAY_SIZE(rk3368_cpuclkl_rates));

    rockchip_register_softrst(np, 15, reg_base + RK3368_SOFTRST_CON(0), ROCKCHIP_SOFTRST_HIWORD_MASK);

    rockchip_register_restart_notifier(ctx, RK3368_GLB_SRST_FST, NULL);

    rockchip_clock_of_add_provider(np, ctx);
}

CLK_OF_DECLARE(rk3368_cru, "rockchip,rk3368-cru", rk3368_clock_init);
