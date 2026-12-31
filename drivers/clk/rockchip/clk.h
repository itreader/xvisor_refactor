/**
 * @file drivers/clk/rockchip/clk.h
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2014 MundoReader S.L.
 * Author: Heiko Stuebner <heiko@sntech.de>
 *
 * Copyright (c) 2015 Rockchip Electronics Co. Ltd.
 * Author: Xing Zheng <zhengxing@rock-chips.com>
 *
 * based on
 *
 * samsung/clk.h
 * Copyright (c) 2013 Samsung Electronics Co., Ltd.
 * Copyright (c) 2013 Linaro Ltd.
 * Author: Thomas Abraham <thomas.ab@samsung.com>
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
 * @file clk.h
 * @brief Rockchip 时钟驱动的公共接口：寄存器偏移表、描述结构与注册原型。
 *
 * 本头文件给各 SoC 的时钟表提供统一描述语言：用一组宏把 CPU 侧的时钟分支
 * （多路选择器、分频器、门控的组合）写成静态初始化项，再由公共注册代码按类型分派；
 * 同时给出 CRU 与 GRF 的寄存器偏移、PLL 类型枚举、频率表格式与对外注册函数原型。
 */
#ifndef CLK_ROCKCHIP_CLK_H
#define CLK_ROCKCHIP_CLK_H

#include <linux/clk-provider.h>
#include <linux/io.h>

struct clk;

/**
 * @brief 构造带高 16 位写使能掩码的寄存器写值。
 *
 * 低半部把数据 val 左移 shift 位对齐到目标位段，高半部把掩码 mask 左移
 * 「shift 加 16」位作为写使能，硬件只更新被掩码覆盖的位。
 * 宏体没有外层括号且参数未加括号保护，参与更大表达式时需自行补括号。
 */
#define HIWORD_UPDATE(val, mask, shift) ((val) << (shift) | (mask) << ((shift) + 16))

/**
 * @brief CPU 升压（boost）模块的寄存器偏移与位段定义。
 *
 * 升压模块根据负载在 PLL 高低频点之间切换，这组宏给出它的一整套寄存器：
 * - BOOST_PLL_H_CON：第 x 个 PLL 的高性能频点寄存器，偏移 0 起每项 4 字节。
 * - BOOST_CLK_CON：升压时钟与控制寄存器，偏移 0x8。
 * - BOOST_BOOST_CON：升压使能寄存器，偏移 0xc。
 * - BOOST_SWITCH_CNT：切换计数寄存器，偏移 0x10。
 * - BOOST_HIGH_PERF_CNT0 与 BOOST_HIGH_PERF_CNT1：高性能计数寄存器，偏移 0x14 与 0x18。
 * - BOOST_STATIS_THRESHOLD：统计阈值寄存器，偏移 0x1c。
 * - BOOST_SHORT_SWITCH_CNT：短窗口切换计数寄存器，偏移 0x20。
 * - BOOST_SWITCH_THRESHOLD：切换阈值寄存器，偏移 0x24。
 * - BOOST_FSM_STATUS：状态机状态寄存器，偏移 0x28。
 * - BOOST_PLL_L_CON：第 x 个 PLL 的低性能频点寄存器，偏移 0x2c 起每项 4 字节。
 * - BOOST_PLL_CON_MASK：频点寄存器中频率字段的 16 位掩码。
 * - BOOST_CORE_DIV_MASK 与 BOOST_CORE_DIV_SHIFT：核心分频值的掩码 0x1f 与位移 0。
 * - BOOST_BACKUP_PLL_MASK 与 BOOST_BACKUP_PLL_SHIFT：备用 PLL 编号的 2 位掩码与位移 8。
 * - BOOST_BACKUP_PLL_USAGE_MASK 与 BOOST_BACKUP_PLL_SHIFT：备用 PLL 用途位的掩码与位移 12。
 * - BOOST_BACKUP_PLL_USAGE_BORROW：用途位取值 0，表示借用备用 PLL 顶替。
 * - BOOST_BACKUP_PLL_USAGE_TARGET：用途位取值 1，表示直接切到目标频点。
 * - BOOST_ENABLE_MASK 与 BOOST_ENABLE_SHIFT：升压总使能位，位移 0。
 * - BOOST_RECOVERY_MASK 与 BOOST_RECOVERY_SHIFT：恢复控制位，位移 1。
 * - BOOST_SW_CTRL_MASK 与 BOOST_SW_CTRL_SHIFT：软件接管位，位移 2。
 * - BOOST_LOW_FREQ_EN_MASK 与 BOOST_LOW_FREQ_EN_SHIFT：低频使能位，位移 3。
 * - BOOST_STATIS_ENABLE_MASK 与 BOOST_STATIS_ENABLE_SHIFT：统计使能位，位移 4。
 * - BOOST_BUSY_STATE：状态寄存器中的忙标志，位于第 8 位。
 */
#define BOOST_PLL_H_CON(x)              ((x) * 0x4)
#define BOOST_CLK_CON                   0x0008
#define BOOST_BOOST_CON                 0x000c
#define BOOST_SWITCH_CNT                0x0010
#define BOOST_HIGH_PERF_CNT0            0x0014
#define BOOST_HIGH_PERF_CNT1            0x0018
#define BOOST_STATIS_THRESHOLD          0x001c
#define BOOST_SHORT_SWITCH_CNT          0x0020
#define BOOST_SWITCH_THRESHOLD          0x0024
#define BOOST_FSM_STATUS                0x0028
#define BOOST_PLL_L_CON(x)              ((x) * 0x4 + 0x2c)
#define BOOST_PLL_CON_MASK              0xffff
#define BOOST_CORE_DIV_MASK             0x1f
#define BOOST_CORE_DIV_SHIFT            0
#define BOOST_BACKUP_PLL_MASK           0x3
#define BOOST_BACKUP_PLL_SHIFT          8
#define BOOST_BACKUP_PLL_USAGE_MASK     0x1
#define BOOST_BACKUP_PLL_USAGE_SHIFT    12
#define BOOST_BACKUP_PLL_USAGE_BORROW   0
#define BOOST_BACKUP_PLL_USAGE_TARGET   1
#define BOOST_ENABLE_MASK               0x1
#define BOOST_ENABLE_SHIFT              0
#define BOOST_RECOVERY_MASK             0x1
#define BOOST_RECOVERY_SHIFT            1
#define BOOST_SW_CTRL_MASK              0x1
#define BOOST_SW_CTRL_SHIFT             2
#define BOOST_LOW_FREQ_EN_MASK          0x1
#define BOOST_LOW_FREQ_EN_SHIFT         3
#define BOOST_STATIS_ENABLE_MASK        0x1
#define BOOST_STATIS_ENABLE_SHIFT       4
#define BOOST_BUSY_STATE                BIT(8)

/**
 * @brief PX30 的 CRU 与 PMU 寄存器偏移。
 *
 * 宏含义如下：
 * - PX30_PLL_CON：第 x 个 PLL 的控制寄存器，偏移 0 起每项 4 字节。
 * - PX30_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x100。
 * - PX30_CLKGATE_CON：第 x 个门控寄存器，基址 0x200。
 * - PX30_GLB_SRST_FST 与 PX30_GLB_SRST_SND：两级全局软复位触发寄存器，偏移 0xb8 与 0xbc。
 * - PX30_SOFTRST_CON：第 x 个软复位寄存器，基址 0x300。
 * - PX30_MODE_CON 与 PX30_MISC_CON：模式与杂项控制寄存器，偏移 0xa0 与 0xa4。
 * - PX30_SDMMC_CON0 与 PX30_SDMMC_CON1：SDMMC 时钟延时控制，偏移 0x380 与 0x384。
 * - PX30_SDIO_CON0 与 PX30_SDIO_CON1：SDIO 时钟延时控制，偏移 0x388 与 0x38c。
 * - PX30_EMMC_CON0 与 PX30_EMMC_CON1：EMMC 时钟延时控制，偏移 0x390 与 0x394。
 * - PX30_PMU_PLL_CON、PX30_PMU_CLKSEL_CON、PX30_PMU_CLKGATE_CON：PMU 电源域内独立的
 * PLL、时钟选择与门控寄存器组，基址分别为 0、0x40 与 0x80。
 * - PX30_PMU_MODE：PMU 电源域的模式寄存器，偏移 0x20。
 */
#define PX30_PLL_CON(x)                 ((x) * 0x4)
#define PX30_CLKSEL_CON(x)              ((x) * 0x4 + 0x100)
#define PX30_CLKGATE_CON(x)             ((x) * 0x4 + 0x200)
#define PX30_GLB_SRST_FST               0xb8
#define PX30_GLB_SRST_SND               0xbc
#define PX30_SOFTRST_CON(x)             ((x) * 0x4 + 0x300)
#define PX30_MODE_CON                   0xa0
#define PX30_MISC_CON                   0xa4
#define PX30_SDMMC_CON0                 0x380
#define PX30_SDMMC_CON1                 0x384
#define PX30_SDIO_CON0                  0x388
#define PX30_SDIO_CON1                  0x38c
#define PX30_EMMC_CON0                  0x390
#define PX30_EMMC_CON1                  0x394

#define PX30_PMU_PLL_CON(x)             ((x) * 0x4)
#define PX30_PMU_CLKSEL_CON(x)          ((x) * 0x4 + 0x40)
#define PX30_PMU_CLKGATE_CON(x)         ((x) * 0x4 + 0x80)
#define PX30_PMU_MODE                   0x0020

/**
 * @brief RV1108 的 CRU 寄存器偏移，以及共用同一排布的一组 SoC。
 *
 * RV1108、RK1808、RK2928、RK3036、RK3066、RK3188 与 RK3228 的寄存器位置彼此兼容，
 * 所以后文不少宏直接引用 RK2928 的定义，只有地址空间不同的部分才单独给出。
 * 宏含义如下：
 * - RV1108_PLL_CON：第 x 个 PLL 的控制寄存器，偏移 0 起每项 4 字节。
 * - RV1108_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x60。
 * - RV1108_CLKGATE_CON：第 x 个门控寄存器，基址 0x120。
 * - RV1108_SOFTRST_CON：第 x 个软复位寄存器，基址 0x180。
 * - RV1108_GLB_SRST_FST：全局软复位第一级触发寄存器，偏移 0x1c0。
 * - RV1108_GLB_SRST_SND：全局软复位第二级触发寄存器，偏移 0x1c4。
 * - RV1108_MISC_CON：杂项控制寄存器，偏移 0x1cc。
 * - RV1108_SDMMC_CON0 与 RV1108_SDMMC_CON1：SDMMC 时钟延时控制，偏移 0x1d8 与 0x1dc。
 * - RV1108_SDIO_CON0 与 RV1108_SDIO_CON1：SDIO 时钟延时控制，偏移 0x1e0 与 0x1e4。
 * - RV1108_EMMC_CON0 与 RV1108_EMMC_CON1：EMMC 时钟延时控制，偏移 0x1e8 与 0x1ec。
 */

#define RV1108_PLL_CON(x)               ((x) * 0x4)
#define RV1108_CLKSEL_CON(x)            ((x) * 0x4 + 0x60)
#define RV1108_CLKGATE_CON(x)           ((x) * 0x4 + 0x120)
#define RV1108_SOFTRST_CON(x)           ((x) * 0x4 + 0x180)
#define RV1108_GLB_SRST_FST             0x1c0
#define RV1108_GLB_SRST_SND             0x1c4
#define RV1108_MISC_CON                 0x1cc
#define RV1108_SDMMC_CON0               0x1d8
#define RV1108_SDMMC_CON1               0x1dc
#define RV1108_SDIO_CON0                0x1e0
#define RV1108_SDIO_CON1                0x1e4
#define RV1108_EMMC_CON0                0x1e8
#define RV1108_EMMC_CON1                0x1ec

/**
 * @brief RK1808 的 CRU 与 PMU 寄存器偏移。
 *
 * 宏含义如下：
 * - RK1808_PLL_CON：第 x 个 PLL 的控制寄存器，偏移 0 起每项 4 字节。
 * - RK1808_MODE_CON、RK1808_MISC_CON、RK1808_MISC1_CON：模式与杂项控制寄存器，
 * 偏移 0xa0、0xa4 与 0xa8。
 * - RK1808_GLB_SRST_FST 与 RK1808_GLB_SRST_SND：两级全局软复位触发寄存器，偏移 0xb8 与 0xbc。
 * - RK1808_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x100。
 * - RK1808_CLKGATE_CON：第 x 个门控寄存器，基址 0x230。
 * - RK1808_SOFTRST_CON：第 x 个软复位寄存器，基址 0x300。
 * - RK1808_SDMMC_CON0 与 RK1808_SDMMC_CON1：SDMMC 时钟延时控制，偏移 0x380 与 0x384。
 * - RK1808_SDIO_CON0 与 RK1808_SDIO_CON1：SDIO 时钟延时控制，偏移 0x388 与 0x38c。
 * - RK1808_EMMC_CON0 与 RK1808_EMMC_CON1：EMMC 时钟延时控制，偏移 0x390 与 0x394。
 */
#define RK1808_PLL_CON(x)               ((x) * 0x4)
#define RK1808_MODE_CON                 0xa0
#define RK1808_MISC_CON                 0xa4
#define RK1808_MISC1_CON                0xa8
#define RK1808_GLB_SRST_FST             0xb8
#define RK1808_GLB_SRST_SND             0xbc
#define RK1808_CLKSEL_CON(x)            ((x) * 0x4 + 0x100)
#define RK1808_CLKGATE_CON(x)           ((x) * 0x4 + 0x230)
#define RK1808_SOFTRST_CON(x)           ((x) * 0x4 + 0x300)
#define RK1808_SDMMC_CON0               0x380
#define RK1808_SDMMC_CON1               0x384
#define RK1808_SDIO_CON0                0x388
#define RK1808_SDIO_CON1                0x38c
#define RK1808_EMMC_CON0                0x390
#define RK1808_EMMC_CON1                0x394

/**
 * @brief RK1808 PMU 电源域的寄存器偏移。
 *
 * 这组寄存器位于 PMU 地址空间，与主 CRU 相隔 0x4000，宏含义如下：
 * - RK1808_PMU_PLL_CON：第 x 个 PLL 控制寄存器，基址 0x4000。
 * - RK1808_PMU_MODE_CON：PMU 模式寄存器，偏移 0x4020。
 * - RK1808_PMU_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x4040。
 * - RK1808_PMU_CLKGATE_CON：第 x 个门控寄存器，基址 0x4080。
 */
#define RK1808_PMU_PLL_CON(x)           ((x) * 0x4 + 0x4000)
#define RK1808_PMU_MODE_CON             0x4020
#define RK1808_PMU_CLKSEL_CON(x)        ((x) * 0x4 + 0x4040)
#define RK1808_PMU_CLKGATE_CON(x)       ((x) * 0x4 + 0x4080)

/**
 * @brief RK2928 的 CRU 寄存器偏移，同时被多款 SoC 复用。
 *
 * 宏含义如下：
 * - RK2928_PLL_CON：第 x 个 PLL 的控制寄存器，偏移 0 起每项 4 字节。
 * - RK2928_MODE_CON：模式寄存器，偏移 0x40。
 * - RK2928_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x44。
 * - RK2928_CLKGATE_CON：第 x 个门控寄存器，基址 0xd0。
 * - RK2928_GLB_SRST_FST 与 RK2928_GLB_SRST_SND：两级全局软复位触发寄存器，偏移 0x100 与 0x104。
 * - RK2928_SOFTRST_CON：第 x 个软复位寄存器，基址 0x110。
 * - RK2928_MISC_CON：杂项控制寄存器，偏移 0x134。
 */
#define RK2928_PLL_CON(x)               ((x) * 0x4)
#define RK2928_MODE_CON                 0x40
#define RK2928_CLKSEL_CON(x)            ((x) * 0x4 + 0x44)
#define RK2928_CLKGATE_CON(x)           ((x) * 0x4 + 0xd0)
#define RK2928_GLB_SRST_FST             0x100
#define RK2928_GLB_SRST_SND             0x104
#define RK2928_SOFTRST_CON(x)           ((x) * 0x4 + 0x110)
#define RK2928_MISC_CON                 0x134

/**
 * @brief RK3036 的存储接口时钟延时寄存器偏移。
 *
 * 宏含义如下：
 * - RK3036_SDMMC_CON0 与 RK3036_SDMMC_CON1：SDMMC 时钟延时控制，偏移 0x144 与 0x148。
 * - RK3036_SDIO_CON0 与 RK3036_SDIO_CON1：SDIO 时钟延时控制，偏移 0x14c 与 0x150。
 * - RK3036_EMMC_CON0 与 RK3036_EMMC_CON1：EMMC 时钟延时控制，偏移 0x154 与 0x158。
 * 该 SoC 的其余寄存器位置沿用 RK2928 的定义。
 */
#define RK3036_SDMMC_CON0               0x144
#define RK3036_SDMMC_CON1               0x148
#define RK3036_SDIO_CON0                0x14c
#define RK3036_SDIO_CON1                0x150
#define RK3036_EMMC_CON0                0x154
#define RK3036_EMMC_CON1                0x158

/**
 * @brief RK3228 的软复位与存储接口寄存器偏移。
 *
 * 宏含义如下：
 * - RK3228_GLB_SRST_FST 与 RK3228_GLB_SRST_SND：两级全局软复位触发寄存器，偏移 0x1f0 与 0x1f4。
 * - RK3228_SDMMC_CON0 与 RK3228_SDMMC_CON1：SDMMC 时钟延时控制，偏移 0x1c0 与 0x1c4。
 * - RK3228_SDIO_CON0 与 RK3228_SDIO_CON1：SDIO 时钟延时控制，偏移 0x1c8 与 0x1cc。
 * - RK3228_EMMC_CON0 与 RK3228_EMMC_CON1：EMMC 时钟延时控制，偏移 0x1d8 与 0x1dc。
 * 该 SoC 的其余寄存器位置沿用 RK2928 的定义。
 */
#define RK3228_GLB_SRST_FST             0x1f0
#define RK3228_GLB_SRST_SND             0x1f4
#define RK3228_SDMMC_CON0               0x1c0
#define RK3228_SDMMC_CON1               0x1c4
#define RK3228_SDIO_CON0                0x1c8
#define RK3228_SDIO_CON1                0x1cc
#define RK3228_EMMC_CON0                0x1d8
#define RK3228_EMMC_CON1                0x1dc

/**
 * @brief RK3288 的 CRU 寄存器偏移。
 *
 * 宏含义如下：
 * - RK3288_PLL_CON：直接沿用 RK2928 的 PLL 控制寄存器定义。
 * - RK3288_MODE_CON：模式寄存器，偏移 0x50。
 * - RK3288_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x60。
 * - RK3288_CLKGATE_CON：第 x 个门控寄存器，基址 0x160。
 * - RK3288_GLB_SRST_FST 与 RK3288_GLB_SRST_SND：两级全局软复位触发寄存器，偏移 0x1b0 与 0x1b4。
 * - RK3288_SOFTRST_CON：第 x 个软复位寄存器，基址 0x1b8。
 * - RK3288_MISC_CON：杂项控制寄存器，偏移 0x1e8。
 * - RK3288_SDMMC_CON0 与 RK3288_SDMMC_CON1：SDMMC 时钟延时控制，偏移 0x200 与 0x204。
 * - RK3288_SDIO0_CON0 与 RK3288_SDIO0_CON1：SDIO0 时钟延时控制，偏移 0x208 与 0x20c。
 * - RK3288_SDIO1_CON0 与 RK3288_SDIO1_CON1：SDIO1 时钟延时控制，偏移 0x210 与 0x214。
 * - RK3288_EMMC_CON0 与 RK3288_EMMC_CON1：EMMC 时钟延时控制，偏移 0x218 与 0x21c。
 */
#define RK3288_PLL_CON(x)               RK2928_PLL_CON(x)
#define RK3288_MODE_CON                 0x50
#define RK3288_CLKSEL_CON(x)            ((x) * 0x4 + 0x60)
#define RK3288_CLKGATE_CON(x)           ((x) * 0x4 + 0x160)
#define RK3288_GLB_SRST_FST             0x1b0
#define RK3288_GLB_SRST_SND             0x1b4
#define RK3288_SOFTRST_CON(x)           ((x) * 0x4 + 0x1b8)
#define RK3288_MISC_CON                 0x1e8
#define RK3288_SDMMC_CON0               0x200
#define RK3288_SDMMC_CON1               0x204
#define RK3288_SDIO0_CON0               0x208
#define RK3288_SDIO0_CON1               0x20c
#define RK3288_SDIO1_CON0               0x210
#define RK3288_SDIO1_CON1               0x214
#define RK3288_EMMC_CON0                0x218
#define RK3288_EMMC_CON1                0x21c

/**
 * @brief RK3308 的 CRU 寄存器偏移。
 *
 * 宏含义如下：
 * - RK3308_PLL_CON：直接沿用 RK2928 的 PLL 控制寄存器定义。
 * - RK3308_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x100。
 * - RK3308_CLKGATE_CON：第 x 个门控寄存器，基址 0x300。
 * - RK3308_GLB_SRST_FST：全局软复位第一级触发寄存器，偏移 0xb8。
 * - RK3308_SOFTRST_CON：第 x 个软复位寄存器，基址 0x400。
 * - RK3308_MODE_CON：模式寄存器，偏移 0xa0。
 * - RK3308_SDMMC_CON0 与 RK3308_SDMMC_CON1：SDMMC 时钟延时控制，偏移 0x480 与 0x484。
 * - RK3308_SDIO_CON0 与 RK3308_SDIO_CON1：SDIO 时钟延时控制，偏移 0x488 与 0x48c。
 * - RK3308_EMMC_CON0 与 RK3308_EMMC_CON1：EMMC 时钟延时控制，偏移 0x490 与 0x494。
 */
#define RK3308_PLL_CON(x)               RK2928_PLL_CON(x)
#define RK3308_CLKSEL_CON(x)            ((x) * 0x4 + 0x100)
#define RK3308_CLKGATE_CON(x)           ((x) * 0x4 + 0x300)
#define RK3308_GLB_SRST_FST             0xb8
#define RK3308_SOFTRST_CON(x)           ((x) * 0x4 + 0x400)
#define RK3308_MODE_CON                 0xa0
#define RK3308_SDMMC_CON0               0x480
#define RK3308_SDMMC_CON1               0x484
#define RK3308_SDIO_CON0                0x488
#define RK3308_SDIO_CON1                0x48c
#define RK3308_EMMC_CON0                0x490
#define RK3308_EMMC_CON1                0x494

/**
 * @brief RK3328 的 CRU 寄存器偏移。
 *
 * 宏含义如下：
 * - RK3328_PLL_CON：直接沿用 RK2928 的 PLL 控制寄存器定义。
 * - RK3328_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x100。
 * - RK3328_CLKGATE_CON：第 x 个门控寄存器，基址 0x200。
 * - RK3328_GRFCLKSEL_CON：第 x 个位于 GRF 的时钟选择寄存器，基址 0x100。
 * - RK3328_GLB_SRST_FST 与 RK3328_GLB_SRST_SND：两级全局软复位触发寄存器，
 * 偏移 0x9c 与 0x98，注意此处先写第一级再写第二级的地址顺序与其他 SoC 相反。
 * - RK3328_SOFTRST_CON：第 x 个软复位寄存器，基址 0x300。
 * - RK3328_MODE_CON 与 RK3328_MISC_CON：模式与杂项控制寄存器，偏移 0x80 与 0x84。
 * - RK3328_SDMMC_CON0 与 RK3328_SDMMC_CON1：SDMMC 时钟延时控制，偏移 0x380 与 0x384。
 * - RK3328_SDIO_CON0 与 RK3328_SDIO_CON1：SDIO 时钟延时控制，偏移 0x388 与 0x38c。
 * - RK3328_EMMC_CON0 与 RK3328_EMMC_CON1：EMMC 时钟延时控制，偏移 0x390 与 0x394。
 * - RK3328_SDMMC_EXT_CON0 与 RK3328_SDMMC_EXT_CON1：SDMMC 扩展时钟延时控制，
 * 偏移 0x398 与 0x39c。
 */
#define RK3328_PLL_CON(x)               RK2928_PLL_CON(x)
#define RK3328_CLKSEL_CON(x)            ((x) * 0x4 + 0x100)
#define RK3328_CLKGATE_CON(x)           ((x) * 0x4 + 0x200)
#define RK3328_GRFCLKSEL_CON(x)         ((x) * 0x4 + 0x100)
#define RK3328_GLB_SRST_FST             0x9c
#define RK3328_GLB_SRST_SND             0x98
#define RK3328_SOFTRST_CON(x)           ((x) * 0x4 + 0x300)
#define RK3328_MODE_CON                 0x80
#define RK3328_MISC_CON                 0x84
#define RK3328_SDMMC_CON0               0x380
#define RK3328_SDMMC_CON1               0x384
#define RK3328_SDIO_CON0                0x388
#define RK3328_SDIO_CON1                0x38c
#define RK3328_EMMC_CON0                0x390
#define RK3328_EMMC_CON1                0x394
#define RK3328_SDMMC_EXT_CON0           0x398
#define RK3328_SDMMC_EXT_CON1           0x39C

/**
 * @brief RK3368 的 CRU 寄存器偏移。
 *
 * 宏含义如下：
 * - RK3368_PLL_CON：直接沿用 RK2928 的 PLL 控制寄存器定义。
 * - RK3368_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x100。
 * - RK3368_CLKGATE_CON：第 x 个门控寄存器，基址 0x200。
 * - RK3368_GLB_SRST_FST 与 RK3368_GLB_SRST_SND：两级全局软复位触发寄存器，偏移 0x280 与 0x284。
 * - RK3368_SOFTRST_CON：第 x 个软复位寄存器，基址 0x300。
 * - RK3368_MISC_CON：杂项控制寄存器，偏移 0x380。
 * - RK3368_SDMMC_CON0 与 RK3368_SDMMC_CON1：SDMMC 时钟延时控制，偏移 0x400 与 0x404。
 * - RK3368_SDIO0_CON0 与 RK3368_SDIO0_CON1：SDIO0 时钟延时控制，偏移 0x408 与 0x40c。
 * - RK3368_SDIO1_CON0 与 RK3368_SDIO1_CON1：SDIO1 时钟延时控制，偏移 0x410 与 0x414。
 * - RK3368_EMMC_CON0 与 RK3368_EMMC_CON1：EMMC 时钟延时控制，偏移 0x418 与 0x41c。
 */
#define RK3368_PLL_CON(x)               RK2928_PLL_CON(x)
#define RK3368_CLKSEL_CON(x)            ((x) * 0x4 + 0x100)
#define RK3368_CLKGATE_CON(x)           ((x) * 0x4 + 0x200)
#define RK3368_GLB_SRST_FST             0x280
#define RK3368_GLB_SRST_SND             0x284
#define RK3368_SOFTRST_CON(x)           ((x) * 0x4 + 0x300)
#define RK3368_MISC_CON                 0x380
#define RK3368_SDMMC_CON0               0x400
#define RK3368_SDMMC_CON1               0x404
#define RK3368_SDIO0_CON0               0x408
#define RK3368_SDIO0_CON1               0x40c
#define RK3368_SDIO1_CON0               0x410
#define RK3368_SDIO1_CON1               0x414
#define RK3368_EMMC_CON0                0x418
#define RK3368_EMMC_CON1                0x41c

/**
 * @brief RK3399 的 CRU 寄存器偏移。
 *
 * 宏含义如下：
 * - RK3399_PLL_CON：直接沿用 RK2928 的 PLL 控制寄存器定义。
 * - RK3399_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x100。
 * - RK3399_CLKGATE_CON：第 x 个门控寄存器，基址 0x300。
 * - RK3399_SOFTRST_CON：第 x 个软复位寄存器，基址 0x400。
 * - RK3399_GLB_SRST_FST 与 RK3399_GLB_SRST_SND：两级全局软复位触发寄存器，偏移 0x500 与 0x504。
 * - RK3399_GLB_CNT_TH：全局复位计数阈值寄存器，偏移 0x508。
 * - RK3399_MISC_CON：杂项控制寄存器，偏移 0x50c。
 * - RK3399_RST_CON 与 RK3399_RST_ST：全局复位控制与状态寄存器，偏移 0x510 与 0x514。
 * - RK3399_SDMMC_CON0 与 RK3399_SDMMC_CON1：SDMMC 时钟延时控制，偏移 0x580 与 0x584。
 * - RK3399_SDIO_CON0 与 RK3399_SDIO_CON1：SDIO 时钟延时控制，偏移 0x588 与 0x58c。
 */
#define RK3399_PLL_CON(x)               RK2928_PLL_CON(x)
#define RK3399_CLKSEL_CON(x)            ((x) * 0x4 + 0x100)
#define RK3399_CLKGATE_CON(x)           ((x) * 0x4 + 0x300)
#define RK3399_SOFTRST_CON(x)           ((x) * 0x4 + 0x400)
#define RK3399_GLB_SRST_FST             0x500
#define RK3399_GLB_SRST_SND             0x504
#define RK3399_GLB_CNT_TH               0x508
#define RK3399_MISC_CON                 0x50c
#define RK3399_RST_CON                  0x510
#define RK3399_RST_ST                   0x514
#define RK3399_SDMMC_CON0               0x580
#define RK3399_SDMMC_CON1               0x584
#define RK3399_SDIO_CON0                0x588
#define RK3399_SDIO_CON1                0x58c

/**
 * @brief RK3399 PMU 电源域的寄存器偏移。
 *
 * 宏含义如下：
 * - RK3399_PMU_PLL_CON：PMU 内的 PLL 控制寄存器，沿用 RK2928 的偏移算法。
 * - RK3399_PMU_CLKSEL_CON：第 x 个时钟选择寄存器，基址 0x80。
 * - RK3399_PMU_CLKGATE_CON：第 x 个门控寄存器，基址 0x100。
 * - RK3399_PMU_SOFTRST_CON：第 x 个软复位寄存器，基址 0x110。
 * - RK3399_PMU_RSTNHOLD_CON：第 x 个复位保持寄存器，基址 0x120。
 * - RK3399_PMU_GATEDIS_CON：第 x 个时钟门控屏蔽寄存器，基址 0x130。
 */
#define RK3399_PMU_PLL_CON(x)           RK2928_PLL_CON(x)
#define RK3399_PMU_CLKSEL_CON(x)        ((x) * 0x4 + 0x80)
#define RK3399_PMU_CLKGATE_CON(x)       ((x) * 0x4 + 0x100)
#define RK3399_PMU_SOFTRST_CON(x)       ((x) * 0x4 + 0x110)
#define RK3399_PMU_RSTNHOLD_CON(x)      ((x) * 0x4 + 0x120)
#define RK3399_PMU_GATEDIS_CON(x)       ((x) * 0x4 + 0x130)

/**
 * @enum rockchip_pll_type
 * @brief PLL 的硬件代数，决定寄存器位段的解析与写入方式。
 *
 * 取值说明：
 * - pll_rk3036：RK3036 一类的整数型 PLL，用小数字段表达，支持小数分频。
 * - pll_rk3066：RK3066 一类的 PLL，用 nr、nf、no、nb 四个字段表达。
 * - pll_rk3328：RK3328 使用的 PLL 变体。
 * - pll_rk3366：RK3366 使用的 PLL 变体。
 * - pll_rk3399：RK3399 使用的 PLL 变体，字段布局与 RK3036 相近。
 */
enum rockchip_pll_type {
    pll_rk3036,
    pll_rk3066,
    pll_rk3328,
    pll_rk3366,
    pll_rk3399,
};

/**
 * @brief 三类 PLL 频率表初始化宏。
 *
 * 展开后都是 PLL 频率表的一项静态初始化表达式，末尾带逗号，只能在数组初始化列表中使用：
 * - RK3036_PLL_RATE：按输出频率、参考分频、反馈分频、两级后分频、小数模式与小数部分填写，
 * 供 RK3036 与 RK3399 类 PLL 使用；频率字面量自动加无符号后缀。
 * - RK3066_PLL_RATE：按输出频率、参考分频 nr、反馈分频 nf、输出分频 no 填写，
 * 并把 nb 由 nf 推导出来，nf 小于 2 时取 1，否则右移一位。
 * - RK3066_PLL_RATE_NB：与上一条相同，但 nb 由调用方显式给出。
 */
#define RK3036_PLL_RATE(_rate, _refdiv, _fbdiv, _postdiv1, _postdiv2, _dsmpd, _frac)                                                                 \
    {                                                                                                                                                \
        .rate = _rate##U, .fbdiv = _fbdiv, .postdiv1 = _postdiv1, .refdiv = _refdiv, .postdiv2 = _postdiv2, .dsmpd = _dsmpd, .frac = _frac,          \
    }

#define RK3066_PLL_RATE(_rate, _nr, _nf, _no)                                                                                                        \
    {                                                                                                                                                \
        .rate = _rate##U, .nr = _nr, .nf = _nf, .no = _no, .nb = ((_nf) < 2) ? 1 : (_nf) >> 1,                                                       \
    }

#define RK3066_PLL_RATE_NB(_rate, _nr, _nf, _no, _nb)                                                                                                \
    {                                                                                                                                                \
        .rate = _rate##U, .nr = _nr, .nf = _nf, .no = _no, .nb = _nb,                                                                                \
    }

/**
 * @struct rockchip_clock_provider
 * @brief 一片 CRU 的时钟提供者上下文。
 *
 * 成员说明：
 * - reg_base：CRU 寄存器组虚拟基地址，所有分支时钟据此换算绝对地址。
 * - clock_data：单表时钟数据，含时钟指针数组与时钟个数，交给时钟框架按编号查询。
 * - cru_node：CRU 的设备节点，用于登记提供者以及按 phandle 查找 GRF。
 * - grf：通用寄存器文件（syscon）的 regmap，供寄存器位于 GRF 的选择器使用。
 * - lock：该提供者的所有回调共享的自旋锁，保证寄存器读改写互斥。
 */
struct rockchip_clock_provider {
    void __iomem             *reg_base;
    struct clock_onecell_data clock_data;
    struct device_node       *cru_node;
    struct regmap            *grf;
    spinlock_t                lock;
};

/**
 * @struct rockchip_pll_rate_table
 * @brief 一个 PLL 频率档位的参数。
 *
 * 前五个字段服务于 RK3066 类 PLL，后六个字段服务于 RK3036 与 RK3399 类 PLL，
 * 同一张表里只按 SoC 填写其中一组，未使用字段保持为 0。
 * 成员说明：
 * - rate：该档位的输出频率。
 * - nr：参考分频，输入时钟先除以该值。
 * - nf：反馈分频，决定倍频倍数。
 * - no：输出分频。
 * - nb：由反馈分频推导出的辅助分频，供硬件后级使用。
 * - fbdiv：RK3036 类 PLL 的反馈分频值。
 * - postdiv1：第一级后分频。
 * - refdiv：参考分频。
 * - postdiv2：第二级后分频。
 * - dsmpd：小数模式位，置 1 表示整数模式。
 * - frac：小数部分。
 */
struct rockchip_pll_rate_table {
    uint64_t rate;
    uint32_t nr;
    uint32_t nf;
    uint32_t no;
    uint32_t nb;
    /* for RK3036/RK3399 */
    uint32_t fbdiv;
    uint32_t postdiv1;
    uint32_t refdiv;
    uint32_t postdiv2;
    uint32_t dsmpd;
    uint32_t frac;
};

/**
 * @struct rockchip_pll_clock
 * @brief 一个 PLL 的静态描述，由各 SoC 时钟表给出。
 *
 * 成员说明：
 * - id：该 PLL 在设备树绑定中的编号。
 * - name：PLL 名称。
 * - parent_names：父时钟名字数组，通常是晶振。
 * - num_parents：父时钟个数。
 * - flags：时钟标志，注册时与「不缓存频率」合并。
 * - con_offset：PLL 控制寄存器偏移。
 * - mode_offset：慢速模式控制寄存器偏移。
 * - mode_shift：慢速模式位在模式寄存器中的位移。
 * - lock_shift：锁定状态位的位移，位于 GRF 或控制寄存器内。
 * - type：PLL 硬件代数，决定位段解析与写入方式。
 * - pll_flags：PLL 专有标志，目前只有「同步频率表」一位有效。
 * - rate_table：可用频率档位表，可为空表示只能按公式现算。
 *
 * 标志说明：ROCKCHIP_PLL_SYNC_RATE 要求把频率表参数与硬件现值比对并校正。
 */
struct rockchip_pll_clock {
    uint32_t                        id;
    const char                     *name;
    const char *const              *parent_names;
    uint8_t                         num_parents;
    uint64_t                        flags;
    int                             con_offset;
    int                             mode_offset;
    int                             mode_shift;
    int                             lock_shift;
    enum rockchip_pll_type          type;
    uint8_t                         pll_flags;
    struct rockchip_pll_rate_table *rate_table;
};

/**
 * @brief PLL 专有标志：改频时按频率表校正寄存器参数。
 *
 * 置位后，改频时会把目标频率命中的表项参数与硬件当前值逐字段比对，
 * 不一致则整组重写，使实际输出与表中标称频率一致。
 */
#define ROCKCHIP_PLL_SYNC_RATE BIT(0)

/**
 * @brief 以紧凑形式初始化一个 PLL 描述项。
 *
 * 展开后是 rockchip_pll_clock 的静态初始化表达式，末尾带逗号，只能用于数组初始化；
 * 父时钟个数自动取名字数组长度，标志中强制并入「不缓存频率」，保证每次反算都读硬件。
 */
#define PLL(_type, _id, _name, _pnames, _flags, _con, _mode, _mshift, _lshift, _pflags, _rtable)                                                     \
    {                                                                                                                                                \
        .id = _id, .type = _type, .name = _name, .parent_names = _pnames, .num_parents = ARRAY_SIZE(_pnames),                                        \
        .flags = CLK_GET_RATE_NOCACHE | _flags, .con_offset = _con, .mode_offset = _mode, .mode_shift = _mshift, .lock_shift = _lshift,              \
        .pll_flags = _pflags, .rate_table = _rtable,                                                                                                 \
    }

/**
 * @brief 按描述参数注册一个 PLL 时钟。
 *
 * 注册时会根据 PLL 代数选择对应的频率计算与写入实现，记录控制寄存器、模式寄存器、
 * 锁定状态位置，并在需要时把频率表挂到时钟上。
 * @param[in] ctx 时钟提供者上下文，提供寄存器基地址与共享自旋锁。
 * @param[in] pll_type PLL 硬件代数。
 * @param[in] name PLL 名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] con_offset PLL 控制寄存器偏移。
 * @param[in] grf_lock_offset 锁定状态位于 GRF 时的寄存器偏移。
 * @param[in] lock_shift 锁定状态位位移。
 * @param[in] mode_offset 慢速模式寄存器偏移。
 * @param[in] mode_shift 慢速模式位位移。
 * @param[in] rate_table 频率档位表，可为空。
 * @param[in] flags 时钟标志。
 * @param[in] clock_pll_flags PLL 专有标志。
 * @return 成功返回时钟句柄，失败返回空指针或错误指针。
 */
struct clk *rockchip_clock_register_pll(
    struct rockchip_clock_provider *ctx, enum rockchip_pll_type pll_type, const char *name, const char *const *parent_names, uint8_t num_parents,
    int con_offset, int grf_lock_offset, int lock_shift, int mode_offset, int mode_shift, struct rockchip_pll_rate_table *rate_table, uint64_t flags,
    uint8_t clock_pll_flags);

/**
 * @brief 初始化 CPU 升压模块的软硬件状态。
 *
 * 依据 PLL 当前频点判断升压模块是否可用，可用时记录该 PLL 的高低频点与
 * 核心分频基线，为后续变频时的临时降频与恢复做准备。
 * @param[in] hw 主 PLL 的通用时钟硬件对象。
 */
void rockchip_boost_init(struct clock_hw *hw);

/**
 * @brief 在变频前打开升压模块的低频恢复与软件接管。
 *
 * 置起低频使能与软件控制位，使升压状态机在改频期间不自行切换频点，
 * 而由软件通过核心分频器控制频率。
 * @param[in] hw 主 PLL 的通用时钟硬件对象。
 */
void rockchip_boost_enable_recovery_sw_low(struct clock_hw *hw);

/**
 * @brief 变频结束后交回升压模块的自动控制权。
 *
 * 清除软件接管位并解除低频强制，让升压状态机重新根据负载在频点间切换。
 * @param[in] hw 主 PLL 的通用时钟硬件对象。
 */
void rockchip_boost_disable_recovery_sw(struct clock_hw *hw);

/**
 * @brief 把备用父时钟下的核心分频值告知升压模块。
 *
 * 变频期间 CPU 由备用父时钟驱动，升压模块需要知道此刻的分频关系，
 * 才能在借频点切换时维持正确的输出频率。
 * @param[in] hw 主 PLL 的通用时钟硬件对象。
 * @param[in] prate 当前实际父频率，用于反推分频比例。
 */
void rockchip_boost_add_core_div(struct clock_hw *hw, uint64_t prate);

/**
 * @struct rockchip_cpuclock_clocksel
 * @brief 一个频率档位附带的一条分频寄存器设置。
 *
 * 成员说明：
 * - reg：寄存器偏移，为 0 表示该条目是占位，写入时跳过。
 * - val：要写入该寄存器的完整值。
 */
struct rockchip_cpuclock_clocksel {
    int      reg;
    uint32_t val;
};

/**
 * @brief 每个 CPU 频率档位最多携带的分频寄存器设置条数。
 *
 * 取值为 2，与频率表里 divs 数组的长度一致，写入时按该长度遍历。
 */
#define ROCKCHIP_CPUCLK_NUM_DIVIDERS 2

/**
 * @struct rockchip_cpuclock_rate_table
 * @brief CPU 时钟的一个频率档位。
 *
 * 成员说明：
 * - prate：该档位对应的父时钟频率，查表时按它精确匹配。
 * - divs：该档位需要写入的分频寄存器设置数组。
 */
struct rockchip_cpuclock_rate_table {
    uint64_t                          prate;
    struct rockchip_cpuclock_clocksel divs[ROCKCHIP_CPUCLK_NUM_DIVIDERS];
};

/**
 * @struct rockchip_cpuclock_reg_data
 * @brief CPU 时钟的寄存器偏移与位段描述。
 *
 * 成员说明：
 * - core_reg：核心配置寄存器偏移，分频值与 mux 都位于该寄存器。
 * - div_core_shift：核心分频值位段起始位。
 * - div_core_mask：核心分频值位段掩码，同时是分频值上限。
 * - mux_core_alt：切到备用父时钟时写入的 mux 取值。
 * - mux_core_main：切回主父时钟时写入的 mux 取值。
 * - mux_core_shift：mux 位段起始位。
 * - mux_core_mask：mux 位段掩码。
 * - pll_name：主父时钟名称，空表示不需要联动升压模块。
 */
struct rockchip_cpuclock_reg_data {
    int         core_reg;
    uint8_t     div_core_shift;
    uint32_t    div_core_mask;
    uint8_t     mux_core_alt;
    uint8_t     mux_core_main;
    uint8_t     mux_core_shift;
    uint32_t    mux_core_mask;
    const char *pll_name;
};

/**
 * @brief 注册 CPU 主频时钟。
 *
 * 注册时会校验父时钟个数、查找主父时钟与备用父时钟并上电备用时钟，
 * 在主父时钟上挂频率变化通知器，并按需深拷贝频率表。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数，至少为 2。
 * @param[in] reg_data 寄存器布局描述。
 * @param[in] rates 频率档位表。
 * @param[in] nrates 档位个数，为 0 表示不支持变频。
 * @param[in] reg_base CRU 寄存器组虚拟基地址。
 * @param[in] lock 保护寄存器操作的自旋锁。
 * @return 成功返回时钟句柄，失败返回错误指针。
 */
struct clk *rockchip_clock_register_cpuclk(
    const char *name, const char *const *parent_names, uint8_t num_parents, const struct rockchip_cpuclock_reg_data *reg_data,
    const struct rockchip_cpuclock_rate_table *rates, int nrates, void __iomem *reg_base, spinlock_t *lock);

/**
 * @brief 注册 MMC 相位时钟。
 *
 * 注册后会在该时钟上挂频率变化通知器，降频后自动恢复此前调好的采样相位。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] reg 相位控制寄存器虚拟地址。
 * @param[in] shift 相位位段起始位。
 * @return 成功返回时钟句柄，失败返回错误指针。
 */
struct clk *rockchip_clock_register_mmc(const char *name, const char *const *parent_names, uint8_t num_parents, void __iomem *reg, int shift);

/**
 * @brief DDR 时钟改频方式标志。
 *
 * 取值说明：
 * - ROCKCHIP_DDRCLK_SIP：以一次安全监控调用把目标频率交给固件。
 * - ROCKCHIP_DDRCLK_SCPI：经 SCPI 协议由协处理器改频。
 * - ROCKCHIP_DDRCLK_SIP_V2：在共享内存页写参数块后再发起安全监控调用。
 */
#define ROCKCHIP_DDRCLK_SIP    0x01
#define ROCKCHIP_DDRCLK_SCPI   0x02
#define ROCKCHIP_DDRCLK_SIP_V2 0x03

/**
 * @brief 注册 DDR 时钟。
 *
 * 注册时按改频方式标志选择后端操作表；在支持 PSCI 的平台上还会先确认
 * 多核服务可用，否则直接返回空指针。
 * @param[in] name 时钟名称。
 * @param[in] flags 时钟标志。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] mux_offset 父时钟选择寄存器偏移。
 * @param[in] mux_shift 父时钟选择位段起始位。
 * @param[in] mux_width 父时钟选择位段宽度。
 * @param[in] div_shift 分频位段起始位，仅作记录。
 * @param[in] div_width 分频位段宽度，仅作记录。
 * @param[in] ddr_flags 改频方式标志，注意此处形参名为复数形式，实现侧写作单数。
 * @param[in] reg_base CRU 寄存器组虚拟基地址。
 * @return 成功返回时钟句柄，失败返回空指针或错误指针。
 */
struct clk *rockchip_clock_register_ddrclk(
    const char *name, int flags, const char *const *parent_names, uint8_t num_parents, int mux_offset, int mux_shift, int mux_width, int div_shift,
    int div_width, int ddr_flags, void __iomem *reg_base);

/**
 * @brief 反相器的布局标志：写入时使用高 16 位写使能掩码。
 *
 * 置位后改相位只发一次写，高 16 位为掩码、低 16 位为数据；
 * 不置位则需在加锁的临界区内读出整字再回写。
 */
#define ROCKCHIP_INVERTER_HIWORD_MASK BIT(0)

/**
 * @brief 注册时钟反相器。
 *
 * 注册的时钟固定带 CLK_SET_RATE_PARENT，改频率请求一律转交父时钟。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] reg 反相位所在寄存器的虚拟地址。
 * @param[in] shift 反相位在寄存器中的位偏移。
 * @param[in] flags 布局标志。
 * @param[in] lock 普通布局下保护读改写的自旋锁。
 * @return 成功返回时钟句柄，失败返回空指针。
 */
struct clk *rockchip_clock_register_inverter(
    const char *name, const char *const *parent_names, uint8_t num_parents, void __iomem *reg, int shift, int flags, spinlock_t *lock);

/**
 * @brief 注册一个寄存器位于 GRF 中的时钟选择器。
 *
 * 与 CRU 内的选择器不同，该实现通过 regmap 访问寄存器，
 * 并支持用高 16 位写使能掩码一次写入。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] flags 时钟标志。
 * @param[in] grf GRF 的 regmap，不得为错误指针。
 * @param[in] reg 选择器寄存器偏移。
 * @param[in] shift 选择位段起始位。
 * @param[in] width 选择位段宽度。
 * @param[in] mux_flags 选择器布局标志。
 * @return 成功返回时钟句柄，失败返回错误指针。
 */
struct clk *rockchip_clock_register_muxgrf(
    const char *name, const char *const *parent_names, uint8_t num_parents, int flags, struct regmap *grf, int reg, int shift, int width,
    int mux_flags);

/**
 * @brief 声明一个只读的父时钟名字数组。
 *
 * 展开后带有静态与常量限定，并放在初始化完成后可回收的段中；
 * 因此数组本身只在启动阶段可用，注册时钟时由时钟核心复制名字字符串，
 * 调用方不得在运行期继续引用该数组。
 */
#define PNAME(x) static const char *const x[] __initconst

/**
 * @enum rockchip_clock_branch_type
 * @brief 时钟分支的类别，决定注册时调用哪个构造器。
 *
 * 取值说明：
 * - branch_composite：mux、分频器与门控的组合。
 * - branch_mux：单独的父时钟选择器。
 * - branch_muxgrf：寄存器位于 GRF 的选择器。
 * - branch_divider：单独的分频器，可带分频表。
 * - branch_fraction_divider：分数分频器，可带子 mux。
 * - branch_gate：单独的门控。
 * - branch_mmc：MMC 相位时钟。
 * - branch_inverter：反相器。
 * - branch_factor：固定倍频分频时钟。
 * - branch_ddrc：DDR 时钟，改频由固件完成。
 * - branch_half_divider：半整数分频器组成的复合时钟。
 */
enum rockchip_clock_branch_type {
    branch_composite,
    branch_mux,
    branch_muxgrf,
    branch_divider,
    branch_fraction_divider,
    branch_gate,
    branch_mmc,
    branch_inverter,
    branch_factor,
    branch_ddrc,
    branch_half_divider,
};

/**
 * @struct rockchip_clock_branch
 * @brief 一个时钟分支的静态描述，各 SoC 时钟表的主体结构。
 *
 * 同一结构中容纳所有类型的参数，实际使用哪些字段由 branch_type 决定，
 * 未用字段由初始化宏保持为 0。
 * 成员说明：
 * - id：该时钟在设备树绑定中的编号。
 * - branch_type：分支类别，决定注册路径。
 * - name：时钟名称。
 * - parent_names：父时钟名字数组。
 * - num_parents：父时钟个数。
 * - flags：时钟标志。
 * - muxdiv_offset：mux 与缺省分频器共用的寄存器偏移。
 * - mux_shift：mux 位段起始位。
 * - mux_width：mux 位段宽度。
 * - mux_flags：mux 标志，可含只读与高 16 位写使能。
 * - div_offset：分频寄存器独立偏移，为 0 时回退到 muxdiv_offset。
 * - div_shift：分频位段起始位。
 * - div_width：分频位段宽度。
 * - div_flags：分频器标志；对 DDR 时钟还承载改频方式。
 * - div_table：分频表，可为空。
 * - gate_offset：门控寄存器偏移，负值表示没有门控。
 * - gate_shift：门控位号。
 * - gate_flags：门控标志。
 * - child：分数分频器的子 mux 描述，可为空。
 * - max_prate：父频率上限，0 表示不限制。
 */
struct rockchip_clock_branch {
    uint32_t                        id;
    enum rockchip_clock_branch_type branch_type;
    const char                     *name;
    const char *const              *parent_names;
    uint8_t                         num_parents;
    uint64_t                        flags;
    int                             muxdiv_offset;
    uint8_t                         mux_shift;
    uint8_t                         mux_width;
    uint8_t                         mux_flags;
    int                             div_offset;
    uint8_t                         div_shift;
    uint8_t                         div_width;
    uint8_t                         div_flags;
    struct clock_div_table         *div_table;
    int                             gate_offset;
    uint8_t                         gate_shift;
    uint8_t                         gate_flags;
    struct rockchip_clock_branch   *child;
    uint64_t                        max_prate;
};

/**
 * @brief 复合时钟（mux、分频器、门控）的一组初始化宏。
 *
 * 展开后都是 rockchip_clock_branch 的静态初始化项，末尾带逗号，
 * 只能在数组初始化列表中使用；父时钟个数自动取名字数组长度：
 * - COMPOSITE：mux、分频器与门控共用同一个寄存器偏移，三者齐全。
 * - COMPOSITE_DIV_OFFSET：与上一条相同，但分频器另有独立寄存器偏移。
 * - COMPOSITE_NOMUX：只有一个父时钟，没有 mux，名称直接写单一路径。
 * - COMPOSITE_NOMUX_DIVTBL：同上去掉 mux，但分频器带分频表。
 * - COMPOSITE_NODIV：有 mux 与门控，没有分频器，分频位宽保持 0。
 * - COMPOSITE_NOGATE：有 mux 与分频器，没有门控，门控偏移固定写成负一。
 * - COMPOSITE_NOGATE_DIVTBL：同上并给分频器挂分频表。
 */
#define COMPOSITE(_id, cname, pnames, f, mo, ms, mw, mf, ds, dw, df, go, gs, gf)                                                                     \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_composite, .name = cname, .parent_names = pnames, .num_parents = ARRAY_SIZE(pnames), .flags = f,            \
        .muxdiv_offset = mo, .mux_shift = ms, .mux_width = mw, .mux_flags = mf, .div_shift = ds, .div_width = dw, .div_flags = df,                   \
        .gate_offset = go, .gate_shift = gs, .gate_flags = gf,                                                                                       \
    }

#define COMPOSITE_DIV_OFFSET(_id, cname, pnames, f, mo, ms, mw, mf, do, ds, dw, df, go, gs, gf)                                                      \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_composite, .name = cname, .parent_names = pnames, .num_parents = ARRAY_SIZE(pnames), .flags = f,            \
        .muxdiv_offset = mo, .mux_shift = ms, .mux_width = mw, .mux_flags = mf, .div_offset = do, .div_shift = ds, .div_width = dw, .div_flags = df, \
        .gate_offset = go, .gate_shift = gs, .gate_flags = gf,                                                                                       \
    }

#define COMPOSITE_NOMUX(_id, cname, pname, f, mo, ds, dw, df, go, gs, gf)                                                                            \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_composite, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,            \
        .muxdiv_offset = mo, .div_shift = ds, .div_width = dw, .div_flags = df, .gate_offset = go, .gate_shift = gs, .gate_flags = gf,               \
    }

#define COMPOSITE_NOMUX_DIVTBL(_id, cname, pname, f, mo, ds, dw, df, dt, go, gs, gf)                                                                 \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_composite, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,            \
        .muxdiv_offset = mo, .div_shift = ds, .div_width = dw, .div_flags = df, .div_table = dt, .gate_offset = go, .gate_shift = gs,                \
        .gate_flags = gf,                                                                                                                            \
    }

#define COMPOSITE_NODIV(_id, cname, pnames, f, mo, ms, mw, mf, go, gs, gf)                                                                           \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_composite, .name = cname, .parent_names = pnames, .num_parents = ARRAY_SIZE(pnames), .flags = f,            \
        .muxdiv_offset = mo, .mux_shift = ms, .mux_width = mw, .mux_flags = mf, .gate_offset = go, .gate_shift = gs, .gate_flags = gf,               \
    }

#define COMPOSITE_NOGATE(_id, cname, pnames, f, mo, ms, mw, mf, ds, dw, df)                                                                          \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_composite, .name = cname, .parent_names = pnames, .num_parents = ARRAY_SIZE(pnames), .flags = f,            \
        .muxdiv_offset = mo, .mux_shift = ms, .mux_width = mw, .mux_flags = mf, .div_shift = ds, .div_width = dw, .div_flags = df,                   \
        .gate_offset = -1,                                                                                                                           \
    }

#define COMPOSITE_NOGATE_DIVTBL(_id, cname, pnames, f, mo, ms, mw, mf, ds, dw, df, dt)                                                               \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_composite, .name = cname, .parent_names = pnames, .num_parents = ARRAY_SIZE(pnames), .flags = f,            \
        .muxdiv_offset = mo, .mux_shift = ms, .mux_width = mw, .mux_flags = mf, .div_shift = ds, .div_width = dw, .div_flags = df, .div_table = dt,  \
        .gate_offset = -1,                                                                                                                           \
    }

/**
 * @brief 分数分频时钟的一组初始化宏。
 *
 * 均为 rockchip_clock_branch 的静态初始化项，末尾带逗号；
 * 分频位段固定为从第 16 位起的 16 位，父时钟只有一个：
 * - COMPOSITE_FRAC：分数分频加门控，并给出父频率上限。
 * - COMPOSITE_FRACMUX：在此基础上带一个子 mux 描述，用于变频期间临时改选父时钟。
 * - COMPOSITE_FRACMUX_NOGATE：同上去掉门控，门控偏移固定写成负一。
 */
#define COMPOSITE_FRAC(_id, cname, pname, f, mo, df, go, gs, gf, prate)                                                                              \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_fraction_divider, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,     \
        .muxdiv_offset = mo, .div_shift = 16, .div_width = 16, .div_flags = df, .gate_offset = go, .gate_shift = gs, .gate_flags = gf,               \
        .max_prate = prate,                                                                                                                          \
    }

#define COMPOSITE_FRACMUX(_id, cname, pname, f, mo, df, go, gs, gf, ch, prate)                                                                       \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_fraction_divider, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,     \
        .muxdiv_offset = mo, .div_shift = 16, .div_width = 16, .div_flags = df, .gate_offset = go, .gate_shift = gs, .gate_flags = gf, .child = ch,  \
        .max_prate = prate,                                                                                                                          \
    }

#define COMPOSITE_FRACMUX_NOGATE(_id, cname, pname, f, mo, df, ch, prate)                                                                            \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_fraction_divider, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,     \
        .muxdiv_offset = mo, .div_shift = 16, .div_width = 16, .div_flags = df, .gate_offset = -1, .child = ch, .max_prate = prate,                  \
    }

/**
 * @brief DDR 时钟的初始化宏。
 *
 * 展开为分支描述项，类别为 DDR 时钟：mux 与分频位段照常给出，门控偏移写成负一。
 * 改频方式由调用方在 div_flags 位置旁另行传入，本宏只描述选择器与分频器的位置。
 */
#define COMPOSITE_DDRCLK(_id, cname, pnames, f, mo, ms, mw, ds, dw, df)                                                                              \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_ddrc, .name = cname, .parent_names = pnames, .num_parents = ARRAY_SIZE(pnames), .flags = f,                 \
        .muxdiv_offset = mo, .mux_shift = ms, .mux_width = mw, .div_shift = ds, .div_width = dw, .div_flags = df, .gate_offset = -1,                 \
    }

/**
 * @brief 父时钟选择器的初始化宏。
 *
 * 展开为分支描述项，只填 mux 相关字段，门控偏移写成负一，供 CRU 内的选择器使用：
 * - MUX：寄存器位于 CRU。
 * - MUXGRF：寄存器位于 GRF，注册时经 regmap 访问。
 */
#define MUX(_id, cname, pnames, f, o, s, w, mf)                                                                                                      \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_mux, .name = cname, .parent_names = pnames, .num_parents = ARRAY_SIZE(pnames), .flags = f,                  \
        .muxdiv_offset = o, .mux_shift = s, .mux_width = w, .mux_flags = mf, .gate_offset = -1,                                                      \
    }

#define MUXGRF(_id, cname, pnames, f, o, s, w, mf)                                                                                                   \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_muxgrf, .name = cname, .parent_names = pnames, .num_parents = ARRAY_SIZE(pnames), .flags = f,               \
        .muxdiv_offset = o, .mux_shift = s, .mux_width = w, .mux_flags = mf, .gate_offset = -1,                                                      \
    }

/**
 * @brief 分频器的初始化宏。
 *
 * 展开为分支描述项，只有一个父时钟，门控偏移写成负一：
 * - DIV：按 2 的幂线性分频。
 * - DIVTBL：按分频表取分频比，超出表的范围时按表的末项处理。
 */
#define DIV(_id, cname, pname, f, o, s, w, df)                                                                                                       \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_divider, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,              \
        .muxdiv_offset = o, .div_shift = s, .div_width = w, .div_flags = df, .gate_offset = -1,                                                      \
    }

#define DIVTBL(_id, cname, pname, f, o, s, w, df, dt)                                                                                                \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_divider, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,              \
        .muxdiv_offset = o, .div_shift = s, .div_width = w, .div_flags = df, .div_table = dt,                                                        \
    }

/**
 * @brief 门控时钟的初始化宏。
 *
 * 展开为分支描述项，只填门控偏移、位号与标志；注册时自动附加
 * CLK_SET_RATE_PARENT，使改频率请求上溯到父时钟。
 */
#define GATE(_id, cname, pname, f, o, b, gf)                                                                                                         \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_gate, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,                 \
        .gate_offset = o, .gate_shift = b, .gate_flags = gf,                                                                                         \
    }

/**
 * @brief MMC 相位时钟的初始化宏。
 *
 * 展开为分支描述项，偏移字段承载相位寄存器偏移，位移字段承载相位位段起始位，
 * 父时钟只有一个；注册后该时钟固定为父频率的二分之一。
 */
#define MMC(_id, cname, pname, offset, shift)                                                                                                        \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_mmc, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .muxdiv_offset = offset,     \
        .div_shift = shift,                                                                                                                          \
    }

/**
 * @brief 反相器的初始化宏。
 *
 * 展开为分支描述项，偏移字段承载相位寄存器偏移，位移字段承载反相位偏移，
 * 标志字段承载布局标志（如高 16 位写使能）。
 */
#define INVERTER(_id, cname, pname, io, is, if)                                                                                                      \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_inverter, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .muxdiv_offset = io,    \
        .div_shift = is, .div_flags = if,                                                                                                            \
    }

/**
 * @brief 固定倍频分频时钟的初始化宏。
 *
 * 展开为分支描述项，位移字段承载倍频系数、位宽字段承载分频系数：
 * - FACTOR：没有门控，注册为简单的固定倍频时钟。
 * - FACTOR_GATE：附带门控，注册为带门控的复合时钟。
 */
#define FACTOR(_id, cname, pname, f, fm, fd)                                                                                                         \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_factor, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,               \
        .div_shift = fm, .div_width = fd,                                                                                                            \
    }

#define FACTOR_GATE(_id, cname, pname, f, fm, fd, go, gb, gf)                                                                                        \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_factor, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,               \
        .div_shift = fm, .div_width = fd, .gate_offset = go, .gate_shift = gb, .gate_flags = gf,                                                     \
    }

/**
 * @brief 半整数分频复合时钟的一组初始化宏。
 *
 * 展开为分支描述项，分频位段编码奇数分频比 2 * 值 + 3：
 * - COMPOSITE_HALFDIV：mux、半整数分频器与门控齐全。
 * - COMPOSITE_NOGATE_HALFDIV：去掉门控，门控偏移写成负一。
 * - COMPOSITE_NOMUX_HALFDIV：只有一个父时钟，没有 mux。
 * - DIV_HALF：单独的半整数分频器，没有 mux 与门控。
 */
#define COMPOSITE_HALFDIV(_id, cname, pnames, f, mo, ms, mw, mf, ds, dw, df, go, gs, gf)                                                             \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_half_divider, .name = cname, .parent_names = pnames, .num_parents = ARRAY_SIZE(pnames), .flags = f,         \
        .muxdiv_offset = mo, .mux_shift = ms, .mux_width = mw, .mux_flags = mf, .div_shift = ds, .div_width = dw, .div_flags = df,                   \
        .gate_offset = go, .gate_shift = gs, .gate_flags = gf,                                                                                       \
    }

#define COMPOSITE_NOGATE_HALFDIV(_id, cname, pnames, f, mo, ms, mw, mf, ds, dw, df)                                                                  \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_half_divider, .name = cname, .parent_names = pnames, .num_parents = ARRAY_SIZE(pnames), .flags = f,         \
        .muxdiv_offset = mo, .mux_shift = ms, .mux_width = mw, .mux_flags = mf, .div_shift = ds, .div_width = dw, .div_flags = df,                   \
        .gate_offset = -1,                                                                                                                           \
    }

#define COMPOSITE_NOMUX_HALFDIV(_id, cname, pname, f, mo, ds, dw, df, go, gs, gf)                                                                    \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_half_divider, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,         \
        .muxdiv_offset = mo, .div_shift = ds, .div_width = dw, .div_flags = df, .gate_offset = go, .gate_shift = gs, .gate_flags = gf,               \
    }

#define DIV_HALF(_id, cname, pname, f, o, s, w, df)                                                                                                  \
    {                                                                                                                                                \
        .id = _id, .branch_type = branch_half_divider, .name = cname, .parent_names = (const char *[]){pname}, .num_parents = 1, .flags = f,         \
        .muxdiv_offset = o, .div_shift = s, .div_width = w, .div_flags = df, .gate_offset = -1,                                                      \
    }

/**
 * @brief 创建一片 CRU 的时钟提供者上下文。
 *
 * 分配上下文与时钟指针表，把每一项预置成「实体不存在」错误指针，
 * 记录寄存器基地址与设备节点，初始化共享自旋锁并尝试取得 GRF 的 regmap。
 * @param[in] np CRU 对应的设备节点。
 * @param[in] base CRU 寄存器组虚拟基地址。
 * @param[in] nr_clocks 该 CRU 管理的时钟个数。
 * @return 成功返回上下文指针，内存不足返回错误指针。
 */
struct rockchip_clock_provider *rockchip_clock_init(struct device_node *np, void __iomem *base, uint64_t nr_clocks);
/**
 * @brief 把 CRU 登记为设备树中的时钟提供者。
 *
 * 以单表查询回调把时钟表交给时钟框架，失败时打印错误。
 * @param[in] np CRU 对应的设备节点。
 * @param[in] ctx 已初始化的时钟提供者上下文。
 */
void                            rockchip_clock_of_add_provider(struct device_node *np, struct rockchip_clock_provider *ctx);
/**
 * @brief 取得 CRU 关联的 GRF regmap，必要时重试查询。
 *
 * 上下文中仍是错误指针时按 phandle 再查一次并写回，实现延迟探测后的自动恢复。
 * @param[in] ctx 时钟提供者上下文。
 * @return GRF 的 regmap，查不到时仍为错误指针。
 */
struct regmap                  *rockchip_clock_get_grf(struct rockchip_clock_provider *ctx);
/**
 * @brief 把已注册时钟按编号登记进时钟表。
 *
 * 时钟表存在且编号非 0 时才写入，编号 0 保留不用。
 * @param[in] ctx 时钟提供者上下文。
 * @param[in] clk 已注册的时钟句柄。
 * @param[in] id 该时钟在设备树绑定中的编号。
 */
void                            rockchip_clock_add_lookup(struct rockchip_clock_provider *ctx, struct clk *clk, uint32_t id);
/**
 * @brief 按分支描述表批量注册时钟。
 *
 * 逐项按类别分派到对应构造器，失败项打印错误后跳过，成功项按编号登记进查找表。
 * @param[in] ctx 时钟提供者上下文。
 * @param[in] list 分支描述数组。
 * @param[in] nr_clock 数组元素个数。
 */
void rockchip_clock_register_branches(struct rockchip_clock_provider *ctx, struct rockchip_clock_branch *list, uint32_t nr_clock);
/**
 * @brief 按 PLL 描述表批量注册锁相环。
 *
 * 逐项转交 PLL 注册函数并传入统一的 GRF 锁定偏移，失败项打印错误后继续。
 * @param[in] ctx 时钟提供者上下文。
 * @param[in] pll_list PLL 描述数组。
 * @param[in] nr_pll 数组元素个数。
 * @param[in] grf_lock_offset 锁定状态位于 GRF 时的寄存器偏移。
 */
void rockchip_clock_register_plls(struct rockchip_clock_provider *ctx, struct rockchip_pll_clock *pll_list, uint32_t nr_pll, int grf_lock_offset);
/**
 * @brief 注册 CPU 主频时钟并登记到查找表。
 *
 * 以提供者的寄存器基地址与自旋锁调用 CPU 时钟注册函数，失败时只打印错误。
 * @param[in] ctx 时钟提供者上下文。
 * @param[in] lookup_id 该时钟在设备树绑定中的编号。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] reg_data CPU 时钟寄存器布局描述。
 * @param[in] rates 频率档位表。
 * @param[in] nrates 档位个数。
 */
void rockchip_clock_register_armclk(
    struct rockchip_clock_provider *ctx, uint32_t lookup_id, const char *name, const char *const *parent_names, uint8_t num_parents,
    const struct rockchip_cpuclock_reg_data *reg_data, const struct rockchip_cpuclock_rate_table *rates, int nrates);
/**
 * @brief 让一批关键时钟保持使能。
 *
 * 逐个按名称查找时钟并调用「准备并使能」，查找失败或使能失败都静默跳过。
 * @param[in] clocks 时钟名称数组。
 * @param[in] nclocks 名称个数。
 */
void rockchip_clock_protect_critical(const char *const clocks[], int nclocks);
/**
 * @brief 设置 PLL 的自适应调频档位。
 *
 * 先取该时钟的父时钟并换算成 PLL 私有数据，任一环节为空或为错误指针即返回无效参数；
 * 否则把档位值记入 PLL 描述，供后续改频时按档位选频率。
 * @param[in] clk 引用该 PLL 的时钟句柄。
 * @param[in] sel 自适应档位编号。
 * @return 成功返回 0，父时钟或 PLL 不可用返回负的错误码。
 */
int  rockchip_pll_clock_adaptive_scaling(struct clk *clk, int sel);
/**
 * @brief 把目标频率换算成频率表中的档位序号。
 *
 * 频率表按从高到低排列，因此取第一个不高于目标频率的表项作为结果，
 * 即向下取整到最接近的可用档位。
 * @param[in] clk 引用该 PLL 的时钟句柄。
 * @param[in] rate 目标频率。
 * @return 档位序号，没有满足条件的表项或 PLL 不可用时返回负的错误码。
 */
int  rockchip_pll_clock_rate_to_scale(struct clk *clk, uint64_t rate);
/**
 * @brief 把档位序号换算成频率。
 *
 * 在频率表中查找下标与档位序号相等的表项并返回其频率。
 * @param[in] clk 引用该 PLL 的时钟句柄。
 * @param[in] scale 档位序号。
 * @return 该档位的频率，序号越界或 PLL 不可用时返回负的错误码。
 */
int  rockchip_pll_clock_scale_to_rate(struct clk *clk, uint32_t scale);
/**
 * @brief 注册基于 CRU 寄存器的重启处理器。
 *
 * 当前实现中函数体被整体编译掉，成为空函数，不会登记任何重启处理器。
 * @param[in] ctx 时钟提供者上下文。
 * @param[in] reg 触发重启的寄存器偏移。
 * @param[in] cb 重启前调用的回调。
 */
void rockchip_register_restart_notifier(struct rockchip_clock_provider *ctx, uint32_t reg, void (*cb)(void));

/**
 * @brief 软复位控制器的布局标志：写入时使用高 16 位写使能掩码。
 *
 * 置位时每个寄存器只承载 16 条复位线，写操作无需读改写与加锁；
 * 不置位时每个寄存器承载 32 条，需在加锁临界区内读出整字再回写。
 */
#define ROCKCHIP_SOFTRST_HIWORD_MASK BIT(0)

/**
 * @brief 注册由 mux、半整数分频器与门控组成的复合时钟。
 *
 * 各组件按需创建并共用同一把自旋锁，最后交给时钟核心组合注册。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数，大于 1 才创建 mux。
 * @param[in] base CRU 寄存器组虚拟基地址。
 * @param[in] muxdiv_offset mux 与分频器共用的寄存器偏移。
 * @param[in] mux_shift mux 位段起始位。
 * @param[in] mux_width mux 位段宽度。
 * @param[in] mux_flags mux 标志。
 * @param[in] div_shift 分频位段起始位。
 * @param[in] div_width 分频位段宽度，为 0 表示没有分频器。
 * @param[in] div_flags 分频器标志。
 * @param[in] gate_offset 门控寄存器偏移，负值表示没有门控。
 * @param[in] gate_shift 门控位号。
 * @param[in] gate_flags 门控标志。
 * @param[in] flags 时钟整体标志。
 * @param[in] lock 组件共用的自旋锁。
 * @return 成功返回时钟句柄，失败返回错误指针。
 */
struct clk *rockchip_clock_register_halfdiv(
    const char *name, const char *const *parent_names, uint8_t num_parents, void __iomem *base, int muxdiv_offset, uint8_t mux_shift,
    uint8_t mux_width, uint8_t mux_flags, uint8_t div_shift, uint8_t div_width, uint8_t div_flags, int gate_offset, uint8_t gate_shift,
    uint8_t gate_flags, uint64_t flags, spinlock_t *lock);

#ifdef CONFIG_RESET_CONTROLLER
/**
 * @brief 为一片 CRU 软复位寄存器组创建并注册 reset 控制器。
 *
 * 该原型仅在开启复位控制器支持时提供，私有数据用清零分配，
 * 注册失败时释放并打印错误。
 * @param[in] np CRU 对应的设备节点。
 * @param[in] num_regs 复位寄存器个数。
 * @param[in] base 复位寄存器组虚拟基地址。
 * @param[in] flags 布局标志。
 */
void rockchip_register_softrst(struct device_node *np, uint32_t num_regs, void __iomem *base, uint8_t flags);
#else
/**
 * @brief 未开启复位控制器支持时的空实现。
 *
 * 编译配置不含复位控制器时以空函数替代注册流程，参数全部忽略，
 * 使调用方无需条件编译；此时软复位控制器不会被创建。
 * @param[in] np CRU 对应的设备节点，实现中未使用。
 * @param[in] num_regs 复位寄存器个数，实现中未使用。
 * @param[in] base 复位寄存器组虚拟基地址，实现中未使用。
 * @param[in] flags 布局标志，实现中未使用。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline void rockchip_register_softrst(struct device_node *np, uint32_t num_regs, void __iomem *base, uint8_t flags) {}
#endif

#endif
