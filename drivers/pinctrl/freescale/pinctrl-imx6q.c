/**
 * @file drivers/pinctrl/freescale/pinctrl-imx6q.c
 * @brief 中文简要说明
 */
/*
 * imx6q pinctrl driver based on imx pinmux core
 *
 * Copyright (C) 2012 Freescale Semiconductor, Inc.
 * Copyright (C) 2012 Linaro, Inc.
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All right reserved.
 *
 * Originally from Dong Aisheng <dong.aisheng@linaro.org>
 * Ported by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * @file pinctrl-imx6q.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Freescale i.MX6Q pin control driver based on i.MX pinmux core
 */

/**
 * @file pinctrl-imx6q.c
 * @brief Freescale i.MX6Quad 焊盘控制驱动，仅向 i.MX 引脚控制核心提供本型号数据
 *
 * 描述对象是 i.MX6Quad 的 IOMUXC 模块，寄存器与焊盘信息全部以静态表形式给出，真正的
 * 读写与设备树解析由 pinctrl-imx.c 的核心完成，本文件的三个函数只是探入与模块出入口。
 *
 * IOMUXC 与 GPR 寄存器布局：i.MX6Quad 为每个焊盘提供彼此独立的 SW_MUX_CTL（复用
 * 选择）与 SW_PAD_CTL（焊盘配置）两个 32 位寄存器，两类寄存器在各自地址段内按 4 字节
 * 步长连续排布，故焊盘序号可由寄存器偏移除以 4 反推；本驱动不设置任何行为标志，因此
 * 核心走非共享分支，把复用模式整字写入复用寄存器、把配置值整字写入配置寄存器，无需
 * 读改写。少数焊盘的数据输入选择位不在标准 SELECT_INPUT 寄存器而在 GPR 通用寄存器区，
 * 设备树用高字节取特殊值的变通编码描述其位段宽度和偏移，由核心的切换函数解码。
 *
 * 焊盘功能表：枚举 imx6q_pads 给出 0 至 215 共 216 个焊盘序号，序号顺序即硬件焊盘
 * 编号，其中 0 至 18 为保留占位（封装未引出或系统保留），其余按外设归组，包括第二路
 * SD 卡数据、RGMII 千兆以太网、EIM 外部接口总线、显示接口 DI0 与 DISP0、百兆以太网
 * ENET、键盘矩阵 KEY、通用 GPIO、摄像头 CSI0、第三与第四路 SD 卡、NAND 闪存、第一与
 * 第二路 SD 卡。焊盘名表用 IMX_PINCTRL_PIN 宏把同名枚举项转成字符串，因此 pinctrl
 * 核心看到的焊盘名与设备树头文件里的焊盘宏完全一致；描述结构只提供焊盘名表与数量，
 * 功能表、组表、每焊盘寄存器偏移表都由核心在探入时按设备树建立。
 * @note DRV_NAME 与 DRV_VERSION 两个宏定义后从未被引用，驱动名以字面量形式重复写在
 *       驱动结构中，二者可能长期漂移；匹配表与驱动结构均非只读常量。属代码现状，
 *       本批仅登记不改。
 */

#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/pinctrl/pinctrl.h>

#include "pinctrl-imx.h"

#define DRV_NAME         "imx6q-pinctrl"
#define DRV_VERSION      "1.0"

#define MODULE_DESC      "i.MX6Q pin control driver"
#define MODULE_AUTHOR    "Jimmy Durand Wesolowski"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (2)
#define MODULE_INIT      imx6q_pinctrl_init
#define MODULE_EXIT      imx6q_pinctrl_exit

/** @brief i.MX6Quad 全部焊盘的编号枚举，序号即 pinctrl 核心使用的焊盘号 */
enum imx6q_pads {
    MX6Q_PAD_RESERVE0     = 0,
    MX6Q_PAD_RESERVE1     = 1,
    MX6Q_PAD_RESERVE2     = 2,
    MX6Q_PAD_RESERVE3     = 3,
    MX6Q_PAD_RESERVE4     = 4,
    MX6Q_PAD_RESERVE5     = 5,
    MX6Q_PAD_RESERVE6     = 6,
    MX6Q_PAD_RESERVE7     = 7,
    MX6Q_PAD_RESERVE8     = 8,
    MX6Q_PAD_RESERVE9     = 9,
    MX6Q_PAD_RESERVE10    = 10,
    MX6Q_PAD_RESERVE11    = 11,
    MX6Q_PAD_RESERVE12    = 12,
    MX6Q_PAD_RESERVE13    = 13,
    MX6Q_PAD_RESERVE14    = 14,
    MX6Q_PAD_RESERVE15    = 15,
    MX6Q_PAD_RESERVE16    = 16,
    MX6Q_PAD_RESERVE17    = 17,
    MX6Q_PAD_RESERVE18    = 18,
    MX6Q_PAD_SD2_DAT1     = 19,
    MX6Q_PAD_SD2_DAT2     = 20,
    MX6Q_PAD_SD2_DAT0     = 21,
    MX6Q_PAD_RGMII_TXC    = 22,
    MX6Q_PAD_RGMII_TD0    = 23,
    MX6Q_PAD_RGMII_TD1    = 24,
    MX6Q_PAD_RGMII_TD2    = 25,
    MX6Q_PAD_RGMII_TD3    = 26,
    MX6Q_PAD_RGMII_RX_CTL = 27,
    MX6Q_PAD_RGMII_RD0    = 28,
    MX6Q_PAD_RGMII_TX_CTL = 29,
    MX6Q_PAD_RGMII_RD1    = 30,
    MX6Q_PAD_RGMII_RD2    = 31,
    MX6Q_PAD_RGMII_RD3    = 32,
    MX6Q_PAD_RGMII_RXC    = 33,
    MX6Q_PAD_EIM_A25      = 34,
    MX6Q_PAD_EIM_EB2      = 35,
    MX6Q_PAD_EIM_D16      = 36,
    MX6Q_PAD_EIM_D17      = 37,
    MX6Q_PAD_EIM_D18      = 38,
    MX6Q_PAD_EIM_D19      = 39,
    MX6Q_PAD_EIM_D20      = 40,
    MX6Q_PAD_EIM_D21      = 41,
    MX6Q_PAD_EIM_D22      = 42,
    MX6Q_PAD_EIM_D23      = 43,
    MX6Q_PAD_EIM_EB3      = 44,
    MX6Q_PAD_EIM_D24      = 45,
    MX6Q_PAD_EIM_D25      = 46,
    MX6Q_PAD_EIM_D26      = 47,
    MX6Q_PAD_EIM_D27      = 48,
    MX6Q_PAD_EIM_D28      = 49,
    MX6Q_PAD_EIM_D29      = 50,
    MX6Q_PAD_EIM_D30      = 51,
    MX6Q_PAD_EIM_D31      = 52,
    MX6Q_PAD_EIM_A24      = 53,
    MX6Q_PAD_EIM_A23      = 54,
    MX6Q_PAD_EIM_A22      = 55,
    MX6Q_PAD_EIM_A21      = 56,
    MX6Q_PAD_EIM_A20      = 57,
    MX6Q_PAD_EIM_A19      = 58,
    MX6Q_PAD_EIM_A18      = 59,
    MX6Q_PAD_EIM_A17      = 60,
    MX6Q_PAD_EIM_A16      = 61,
    MX6Q_PAD_EIM_CS0      = 62,
    MX6Q_PAD_EIM_CS1      = 63,
    MX6Q_PAD_EIM_OE       = 64,
    MX6Q_PAD_EIM_RW       = 65,
    MX6Q_PAD_EIM_LBA      = 66,
    MX6Q_PAD_EIM_EB0      = 67,
    MX6Q_PAD_EIM_EB1      = 68,
    MX6Q_PAD_EIM_DA0      = 69,
    MX6Q_PAD_EIM_DA1      = 70,
    MX6Q_PAD_EIM_DA2      = 71,
    MX6Q_PAD_EIM_DA3      = 72,
    MX6Q_PAD_EIM_DA4      = 73,
    MX6Q_PAD_EIM_DA5      = 74,
    MX6Q_PAD_EIM_DA6      = 75,
    MX6Q_PAD_EIM_DA7      = 76,
    MX6Q_PAD_EIM_DA8      = 77,
    MX6Q_PAD_EIM_DA9      = 78,
    MX6Q_PAD_EIM_DA10     = 79,
    MX6Q_PAD_EIM_DA11     = 80,
    MX6Q_PAD_EIM_DA12     = 81,
    MX6Q_PAD_EIM_DA13     = 82,
    MX6Q_PAD_EIM_DA14     = 83,
    MX6Q_PAD_EIM_DA15     = 84,
    MX6Q_PAD_EIM_WAIT     = 85,
    MX6Q_PAD_EIM_BCLK     = 86,
    MX6Q_PAD_DI0_DISP_CLK = 87,
    MX6Q_PAD_DI0_PIN15    = 88,
    MX6Q_PAD_DI0_PIN2     = 89,
    MX6Q_PAD_DI0_PIN3     = 90,
    MX6Q_PAD_DI0_PIN4     = 91,
    MX6Q_PAD_DISP0_DAT0   = 92,
    MX6Q_PAD_DISP0_DAT1   = 93,
    MX6Q_PAD_DISP0_DAT2   = 94,
    MX6Q_PAD_DISP0_DAT3   = 95,
    MX6Q_PAD_DISP0_DAT4   = 96,
    MX6Q_PAD_DISP0_DAT5   = 97,
    MX6Q_PAD_DISP0_DAT6   = 98,
    MX6Q_PAD_DISP0_DAT7   = 99,
    MX6Q_PAD_DISP0_DAT8   = 100,
    MX6Q_PAD_DISP0_DAT9   = 101,
    MX6Q_PAD_DISP0_DAT10  = 102,
    MX6Q_PAD_DISP0_DAT11  = 103,
    MX6Q_PAD_DISP0_DAT12  = 104,
    MX6Q_PAD_DISP0_DAT13  = 105,
    MX6Q_PAD_DISP0_DAT14  = 106,
    MX6Q_PAD_DISP0_DAT15  = 107,
    MX6Q_PAD_DISP0_DAT16  = 108,
    MX6Q_PAD_DISP0_DAT17  = 109,
    MX6Q_PAD_DISP0_DAT18  = 110,
    MX6Q_PAD_DISP0_DAT19  = 111,
    MX6Q_PAD_DISP0_DAT20  = 112,
    MX6Q_PAD_DISP0_DAT21  = 113,
    MX6Q_PAD_DISP0_DAT22  = 114,
    MX6Q_PAD_DISP0_DAT23  = 115,
    MX6Q_PAD_ENET_MDIO    = 116,
    MX6Q_PAD_ENET_REF_CLK = 117,
    MX6Q_PAD_ENET_RX_ER   = 118,
    MX6Q_PAD_ENET_CRS_DV  = 119,
    MX6Q_PAD_ENET_RXD1    = 120,
    MX6Q_PAD_ENET_RXD0    = 121,
    MX6Q_PAD_ENET_TX_EN   = 122,
    MX6Q_PAD_ENET_TXD1    = 123,
    MX6Q_PAD_ENET_TXD0    = 124,
    MX6Q_PAD_ENET_MDC     = 125,
    MX6Q_PAD_KEY_COL0     = 126,
    MX6Q_PAD_KEY_ROW0     = 127,
    MX6Q_PAD_KEY_COL1     = 128,
    MX6Q_PAD_KEY_ROW1     = 129,
    MX6Q_PAD_KEY_COL2     = 130,
    MX6Q_PAD_KEY_ROW2     = 131,
    MX6Q_PAD_KEY_COL3     = 132,
    MX6Q_PAD_KEY_ROW3     = 133,
    MX6Q_PAD_KEY_COL4     = 134,
    MX6Q_PAD_KEY_ROW4     = 135,
    MX6Q_PAD_GPIO_0       = 136,
    MX6Q_PAD_GPIO_1       = 137,
    MX6Q_PAD_GPIO_9       = 138,
    MX6Q_PAD_GPIO_3       = 139,
    MX6Q_PAD_GPIO_6       = 140,
    MX6Q_PAD_GPIO_2       = 141,
    MX6Q_PAD_GPIO_4       = 142,
    MX6Q_PAD_GPIO_5       = 143,
    MX6Q_PAD_GPIO_7       = 144,
    MX6Q_PAD_GPIO_8       = 145,
    MX6Q_PAD_GPIO_16      = 146,
    MX6Q_PAD_GPIO_17      = 147,
    MX6Q_PAD_GPIO_18      = 148,
    MX6Q_PAD_GPIO_19      = 149,
    MX6Q_PAD_CSI0_PIXCLK  = 150,
    MX6Q_PAD_CSI0_MCLK    = 151,
    MX6Q_PAD_CSI0_DATA_EN = 152,
    MX6Q_PAD_CSI0_VSYNC   = 153,
    MX6Q_PAD_CSI0_DAT4    = 154,
    MX6Q_PAD_CSI0_DAT5    = 155,
    MX6Q_PAD_CSI0_DAT6    = 156,
    MX6Q_PAD_CSI0_DAT7    = 157,
    MX6Q_PAD_CSI0_DAT8    = 158,
    MX6Q_PAD_CSI0_DAT9    = 159,
    MX6Q_PAD_CSI0_DAT10   = 160,
    MX6Q_PAD_CSI0_DAT11   = 161,
    MX6Q_PAD_CSI0_DAT12   = 162,
    MX6Q_PAD_CSI0_DAT13   = 163,
    MX6Q_PAD_CSI0_DAT14   = 164,
    MX6Q_PAD_CSI0_DAT15   = 165,
    MX6Q_PAD_CSI0_DAT16   = 166,
    MX6Q_PAD_CSI0_DAT17   = 167,
    MX6Q_PAD_CSI0_DAT18   = 168,
    MX6Q_PAD_CSI0_DAT19   = 169,
    MX6Q_PAD_SD3_DAT7     = 170,
    MX6Q_PAD_SD3_DAT6     = 171,
    MX6Q_PAD_SD3_DAT5     = 172,
    MX6Q_PAD_SD3_DAT4     = 173,
    MX6Q_PAD_SD3_CMD      = 174,
    MX6Q_PAD_SD3_CLK      = 175,
    MX6Q_PAD_SD3_DAT0     = 176,
    MX6Q_PAD_SD3_DAT1     = 177,
    MX6Q_PAD_SD3_DAT2     = 178,
    MX6Q_PAD_SD3_DAT3     = 179,
    MX6Q_PAD_SD3_RST      = 180,
    MX6Q_PAD_NANDF_CLE    = 181,
    MX6Q_PAD_NANDF_ALE    = 182,
    MX6Q_PAD_NANDF_WP_B   = 183,
    MX6Q_PAD_NANDF_RB0    = 184,
    MX6Q_PAD_NANDF_CS0    = 185,
    MX6Q_PAD_NANDF_CS1    = 186,
    MX6Q_PAD_NANDF_CS2    = 187,
    MX6Q_PAD_NANDF_CS3    = 188,
    MX6Q_PAD_SD4_CMD      = 189,
    MX6Q_PAD_SD4_CLK      = 190,
    MX6Q_PAD_NANDF_D0     = 191,
    MX6Q_PAD_NANDF_D1     = 192,
    MX6Q_PAD_NANDF_D2     = 193,
    MX6Q_PAD_NANDF_D3     = 194,
    MX6Q_PAD_NANDF_D4     = 195,
    MX6Q_PAD_NANDF_D5     = 196,
    MX6Q_PAD_NANDF_D6     = 197,
    MX6Q_PAD_NANDF_D7     = 198,
    MX6Q_PAD_SD4_DAT0     = 199,
    MX6Q_PAD_SD4_DAT1     = 200,
    MX6Q_PAD_SD4_DAT2     = 201,
    MX6Q_PAD_SD4_DAT3     = 202,
    MX6Q_PAD_SD4_DAT4     = 203,
    MX6Q_PAD_SD4_DAT5     = 204,
    MX6Q_PAD_SD4_DAT6     = 205,
    MX6Q_PAD_SD4_DAT7     = 206,
    MX6Q_PAD_SD1_DAT1     = 207,
    MX6Q_PAD_SD1_DAT0     = 208,
    MX6Q_PAD_SD1_DAT3     = 209,
    MX6Q_PAD_SD1_CMD      = 210,
    MX6Q_PAD_SD1_DAT2     = 211,
    MX6Q_PAD_SD1_CLK      = 212,
    MX6Q_PAD_SD2_CLK      = 213,
    MX6Q_PAD_SD2_CMD      = 214,
    MX6Q_PAD_SD2_DAT3     = 215,
};

/**
 * @brief 供 pinmux 子系统按序号索引的焊盘名表
 *
 * 表项顺序与 imx6q_pads 枚举严格一一对应，IMX_PINCTRL_PIN 宏把枚举项名转成同名字符串
 * 作为焊盘名，编号复用枚举值，因此调试接口与设备树头文件中的焊盘宏写法保持一致。
 */
static const struct pinctrl_pin_desc imx6q_pinctrl_pads[] = {
    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE0),     IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE1),    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE2),
    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE3),     IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE4),    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE5),
    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE6),     IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE7),    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE8),
    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE9),     IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE10),   IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE11),
    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE12),    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE13),   IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE14),
    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE15),    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE16),   IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE17),
    IMX_PINCTRL_PIN(MX6Q_PAD_RESERVE18),    IMX_PINCTRL_PIN(MX6Q_PAD_SD2_DAT1),    IMX_PINCTRL_PIN(MX6Q_PAD_SD2_DAT2),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD2_DAT0),     IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_TXC),   IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_TD0),
    IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_TD1),    IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_TD2),   IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_TD3),
    IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_RX_CTL), IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_RD0),   IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_TX_CTL),
    IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_RD1),    IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_RD2),   IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_RD3),
    IMX_PINCTRL_PIN(MX6Q_PAD_RGMII_RXC),    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_A25),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_EB2),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D16),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D17),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D18),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D19),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D20),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D21),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D22),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D23),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_EB3),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D24),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D25),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D26),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D27),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D28),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D29),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D30),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_D31),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_A24),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_A23),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_A22),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_A21),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_A20),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_A19),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_A18),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_A17),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_A16),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_CS0),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_CS1),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_OE),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_RW),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_LBA),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_EB0),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_EB1),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA0),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA1),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA2),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA3),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA4),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA5),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA6),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA7),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA8),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA9),      IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA10),    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA11),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA12),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA13),    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA14),
    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_DA15),     IMX_PINCTRL_PIN(MX6Q_PAD_EIM_WAIT),    IMX_PINCTRL_PIN(MX6Q_PAD_EIM_BCLK),
    IMX_PINCTRL_PIN(MX6Q_PAD_DI0_DISP_CLK), IMX_PINCTRL_PIN(MX6Q_PAD_DI0_PIN15),   IMX_PINCTRL_PIN(MX6Q_PAD_DI0_PIN2),
    IMX_PINCTRL_PIN(MX6Q_PAD_DI0_PIN3),     IMX_PINCTRL_PIN(MX6Q_PAD_DI0_PIN4),    IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT0),
    IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT1),   IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT2),  IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT3),
    IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT4),   IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT5),  IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT6),
    IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT7),   IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT8),  IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT9),
    IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT10),  IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT11), IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT12),
    IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT13),  IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT14), IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT15),
    IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT16),  IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT17), IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT18),
    IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT19),  IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT20), IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT21),
    IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT22),  IMX_PINCTRL_PIN(MX6Q_PAD_DISP0_DAT23), IMX_PINCTRL_PIN(MX6Q_PAD_ENET_MDIO),
    IMX_PINCTRL_PIN(MX6Q_PAD_ENET_REF_CLK), IMX_PINCTRL_PIN(MX6Q_PAD_ENET_RX_ER),  IMX_PINCTRL_PIN(MX6Q_PAD_ENET_CRS_DV),
    IMX_PINCTRL_PIN(MX6Q_PAD_ENET_RXD1),    IMX_PINCTRL_PIN(MX6Q_PAD_ENET_RXD0),   IMX_PINCTRL_PIN(MX6Q_PAD_ENET_TX_EN),
    IMX_PINCTRL_PIN(MX6Q_PAD_ENET_TXD1),    IMX_PINCTRL_PIN(MX6Q_PAD_ENET_TXD0),   IMX_PINCTRL_PIN(MX6Q_PAD_ENET_MDC),
    IMX_PINCTRL_PIN(MX6Q_PAD_KEY_COL0),     IMX_PINCTRL_PIN(MX6Q_PAD_KEY_ROW0),    IMX_PINCTRL_PIN(MX6Q_PAD_KEY_COL1),
    IMX_PINCTRL_PIN(MX6Q_PAD_KEY_ROW1),     IMX_PINCTRL_PIN(MX6Q_PAD_KEY_COL2),    IMX_PINCTRL_PIN(MX6Q_PAD_KEY_ROW2),
    IMX_PINCTRL_PIN(MX6Q_PAD_KEY_COL3),     IMX_PINCTRL_PIN(MX6Q_PAD_KEY_ROW3),    IMX_PINCTRL_PIN(MX6Q_PAD_KEY_COL4),
    IMX_PINCTRL_PIN(MX6Q_PAD_KEY_ROW4),     IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_0),      IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_1),
    IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_9),       IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_3),      IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_6),
    IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_2),       IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_4),      IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_5),
    IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_7),       IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_8),      IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_16),
    IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_17),      IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_18),     IMX_PINCTRL_PIN(MX6Q_PAD_GPIO_19),
    IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_PIXCLK),  IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_MCLK),   IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DATA_EN),
    IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_VSYNC),   IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT4),   IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT5),
    IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT6),    IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT7),   IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT8),
    IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT9),    IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT10),  IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT11),
    IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT12),   IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT13),  IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT14),
    IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT15),   IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT16),  IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT17),
    IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT18),   IMX_PINCTRL_PIN(MX6Q_PAD_CSI0_DAT19),  IMX_PINCTRL_PIN(MX6Q_PAD_SD3_DAT7),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD3_DAT6),     IMX_PINCTRL_PIN(MX6Q_PAD_SD3_DAT5),    IMX_PINCTRL_PIN(MX6Q_PAD_SD3_DAT4),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD3_CMD),      IMX_PINCTRL_PIN(MX6Q_PAD_SD3_CLK),     IMX_PINCTRL_PIN(MX6Q_PAD_SD3_DAT0),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD3_DAT1),     IMX_PINCTRL_PIN(MX6Q_PAD_SD3_DAT2),    IMX_PINCTRL_PIN(MX6Q_PAD_SD3_DAT3),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD3_RST),      IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_CLE),   IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_ALE),
    IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_WP_B),   IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_RB0),   IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_CS0),
    IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_CS1),    IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_CS2),   IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_CS3),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD4_CMD),      IMX_PINCTRL_PIN(MX6Q_PAD_SD4_CLK),     IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_D0),
    IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_D1),     IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_D2),    IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_D3),
    IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_D4),     IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_D5),    IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_D6),
    IMX_PINCTRL_PIN(MX6Q_PAD_NANDF_D7),     IMX_PINCTRL_PIN(MX6Q_PAD_SD4_DAT0),    IMX_PINCTRL_PIN(MX6Q_PAD_SD4_DAT1),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD4_DAT2),     IMX_PINCTRL_PIN(MX6Q_PAD_SD4_DAT3),    IMX_PINCTRL_PIN(MX6Q_PAD_SD4_DAT4),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD4_DAT5),     IMX_PINCTRL_PIN(MX6Q_PAD_SD4_DAT6),    IMX_PINCTRL_PIN(MX6Q_PAD_SD4_DAT7),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD1_DAT1),     IMX_PINCTRL_PIN(MX6Q_PAD_SD1_DAT0),    IMX_PINCTRL_PIN(MX6Q_PAD_SD1_DAT3),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD1_CMD),      IMX_PINCTRL_PIN(MX6Q_PAD_SD1_DAT2),    IMX_PINCTRL_PIN(MX6Q_PAD_SD1_CLK),
    IMX_PINCTRL_PIN(MX6Q_PAD_SD2_CLK),      IMX_PINCTRL_PIN(MX6Q_PAD_SD2_CMD),     IMX_PINCTRL_PIN(MX6Q_PAD_SD2_DAT3),
};

/**
 * @brief i.MX6Quad 交给公共核心的型号描述结构
 *
 * 只初始化焊盘名表与数量两项：数量由数组长度求得，保证与枚举尾值一致；设备指针、
 * 每焊盘寄存器偏移表、功能表与组表由核心在探入时填写，行为标志保持默认零值，即
 * 复用与配置寄存器互相独立且偏移为零不代表有效寄存器。
 */
static struct imx_pinctrl_soc_info imx6q_pinctrl_info = {
    .pins  = imx6q_pinctrl_pads,
    .npins = ARRAY_SIZE(imx6q_pinctrl_pads),
};

/**
 * @brief 设备树兼容性匹配表
 *
 * 只匹配 i.MX6Quad IOMUXC 控制器节点，末尾的空项作为遍历结束哨兵，其注释仅用于标记
 * 哨兵位置。
 */
static struct of_device_id imx6q_pinctrl_of_match[] = {
    {
     .compatible = "fsl,imx6q-iomuxc",
     },
    {/* sentinel */}
};

/**
 * @brief i.MX6Quad 引脚控制的探入入口，把本型号描述表交给公共核心
 * @param[in] dev 已按 fsl,imx6q-iomuxc 匹配到的平台设备，其设备树节点提供寄存器区间
 *                与复用功能、引脚组定义
 * @return 直接透传核心探入结果：成功为 0；描述表非法或内存不足、寄存器映射失败、
 *         设备树解析失败、pinctrl 注册失败时返回相应错误码
 *
 * 本函数不做任何硬件访问：焊盘校验、寄存器窗口映射、功能与组的设备树构建、pinctrl
 * 设备注册以及把实例挂到 drvdata 全部由 imx_pinctrl_probe 完成，型号差异仅体现在
 * 传入的静态描述结构上。
 */
static int imx6q_pinctrl_probe(vmm_device_t *dev)
{
    return imx_pinctrl_probe(dev, &imx6q_pinctrl_info);
}

/**
 * @brief 注册到设备模型的 i.MX6Quad 引脚控制驱动对象
 *
 * 名字用于设备与驱动配对，匹配表决定能绑定哪些 IOMUXC 节点，探入回调是本型号的薄封装，
 * 移除回调直接复用公共核心的实现。
 * @note 名字字符串与文件头的 DRV_NAME 宏内容重复但并未使用该宏，属代码现状，本批仅登记不改。
 */
static vmm_driver_t imx6q_pinctrl_driver = {
    .name        = "imx6q-pinctrl",
    .match_table = imx6q_pinctrl_of_match,
    .probe       = imx6q_pinctrl_probe,
    .remove      = imx_pinctrl_remove,
};

/**
 * @brief 模块初始化入口：把 i.MX6Quad 引脚控制驱动注册到虚拟机的设备模型
 * @return 返回驱动注册结果，成功为 0，失败为相应负错误码
 *
 * 注册只是登记匹配表与探入、移除回调，真正的焊盘表安装和寄存器映射发生在设备匹配
 * 后的探入流程中。本函数由文件末尾的模块声明宏以初始化优先级 2 登记为模块入口。
 * @note 原本的内建级注册调用被整行注释屏蔽，若模块表扫描未执行到本入口，驱动不会
 *       自动生效；注册失败时没有额外清理动作。属代码现状，本批仅登记不改。
 */
static int __init imx6q_pinctrl_init(void)
{
    return vmm_device_driver_register_driver(&imx6q_pinctrl_driver);
}

/* arch_initcall(imx6q_pinctrl_init); */

/**
 * @brief 模块退出入口：注销 i.MX6Quad 引脚控制驱动
 *
 * 注销驱动会对其名下已探入的设备逐个走公共核心的移除回调，从而先注销 pinctrl 设备
 * 再解除寄存器映射；驱动结构本身是静态对象，无需释放。本函数由文件末尾的模块声明宏
 * 登记为模块退出入口。
 * @note 无返回值，底层注销过程中的问题无法向模块框架报告，属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static void __exit imx6q_pinctrl_exit(void)
{
    vmm_device_driver_unregister_driver(&imx6q_pinctrl_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
