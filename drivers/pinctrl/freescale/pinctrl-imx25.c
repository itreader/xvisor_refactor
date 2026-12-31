/**
 * @file drivers/pinctrl/freescale/pinctrl-imx25.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2015 Jean-Christophe Dubois.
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
 * @file pinctrl-imx25.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief i.MX25 pinctrl driver
 *
 * Adapted from Linux Kernel 4.2.0 drivers/pinctrl/freescale/pinctrl-imx25.c
 *
 * Copyright 2013 Eukrea Electromatique <denis@eukrea.com>
 *
 * This driver was mostly copied from the imx51 pinctrl driver which has:
 *
 * Copyright (C) 2012 Freescale Semiconductor, Inc.
 * Copyright (C) 2012 Linaro, Inc.
 *
 * Author: Denis Carikli <denis@eukrea.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as published
 * by the Free Software Foundation.
 */

/**
 * @file pinctrl-imx25.c
 * @brief Freescale i.MX25 焊盘控制驱动，向 i.MX 引脚控制核心提供本型号的焊盘名表
 *
 * 本文件从 Linux 的同类驱动移植而来，除把平台驱动结构换成虚拟机的设备驱动结构外，
 * 保留了一批恒假预处理分支以记录原始的平台注册写法。焊盘表之外只有探入与模块出入口
 * 三个函数，寄存器读写、设备树解析、功能与组的构建全在 pinctrl-imx.c 的核心里。
 *
 * IOMUXC 与 GPR 寄存器布局：i.MX25 沿用与 i.MX6Quad 相同的分离式布局，每个焊盘有一对
 * 32 位寄存器，分别是选择复用模式的 SW_MUX_CTL 与设置驱动强度、上拉、滞回等电气参数的
 * SW_PAD_CTL，两者各自成段并按 4 字节步长连续排列，核心把设备树 fsl,pins 里的偏移除以
 * 4 反推焊盘号；数据输入选择集中在 IOMUXC 的 SELECT_INPUT 寄存器组，个别外设的输入选择
 * 落在 GPR 通用寄存器区，由设备树用高字节取特殊值的编码给出位段宽度与偏移。本驱动的
 * 描述结构不设置任何行为标志，意味着复用与配置寄存器不共享，且偏移为零不代表有效寄存器。
 *
 * 焊盘功能表：枚举 imx25_pads 列出 138 个焊盘，编号从 1 开始连续排到 138，其中 1 号为
 * 保留占位；其余按外设归组，覆盖地址线 A10 与 A13 至 A25、外部接口总线的控制与数据线、
 * LCD 显示数据线与时钟、SPI 片选、UART、CAN、DSPI、I2C、CSPI、SD 卡、键盘矩阵 KPP、
 * 百兆以太网 FEC、通用 GPIO 组以及时钟与启动模式引脚。焊盘名表用 IMX_PINCTRL_PIN 宏把
 * 枚举项名转成同名字符串，顺序与枚举一致。
 * @note 焊盘编号从 1 起，而名表下标从 0 起，二者相差一位：核心按 pins 数组下标取焊盘名
 *       时会得到相邻焊盘的名字；同时核心为每个焊盘建立的寄存器映射表长度取自名表长度
 *       138，合法下标只到 137，而设备树偏移除以 4 得到的最大焊盘号可达 138，该情况下
 *       寄存器映射表会被越界访问。属代码现状，本批仅登记不改。
 */

#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/pinctrl/pinctrl.h>

#include "pinctrl-imx.h"

#define DRV_NAME         "imx25-pinctrl"
#define DRV_VERSION      "1.0"

#define MODULE_DESC      "i.MX25 pin control driver"
#define MODULE_AUTHOR    "Jean-Christophe Dubois"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (2)
#define MODULE_INIT      imx25_pinctrl_init
#define MODULE_EXIT      imx25_pinctrl_exit

/**
 * @brief i.MX25 焊盘编号枚举
 *
 * 显式赋值的序号就是设备树与驱动之间约定的焊盘号，注意首个有效项从 1 开始，
 * 因此本枚举的值比名数组的下标大 1。
 */
enum imx25_pads {
    MX25_PAD_RESERVE0    = 1,
    MX25_PAD_A10         = 2,
    MX25_PAD_A13         = 3,
    MX25_PAD_A14         = 4,
    MX25_PAD_A15         = 5,
    MX25_PAD_A16         = 6,
    MX25_PAD_A17         = 7,
    MX25_PAD_A18         = 8,
    MX25_PAD_A19         = 9,
    MX25_PAD_A20         = 10,
    MX25_PAD_A21         = 11,
    MX25_PAD_A22         = 12,
    MX25_PAD_A23         = 13,
    MX25_PAD_A24         = 14,
    MX25_PAD_A25         = 15,
    MX25_PAD_EB0         = 16,
    MX25_PAD_EB1         = 17,
    MX25_PAD_OE          = 18,
    MX25_PAD_CS0         = 19,
    MX25_PAD_CS1         = 20,
    MX25_PAD_CS4         = 21,
    MX25_PAD_CS5         = 22,
    MX25_PAD_NF_CE0      = 23,
    MX25_PAD_ECB         = 24,
    MX25_PAD_LBA         = 25,
    MX25_PAD_BCLK        = 26,
    MX25_PAD_RW          = 27,
    MX25_PAD_NFWE_B      = 28,
    MX25_PAD_NFRE_B      = 29,
    MX25_PAD_NFALE       = 30,
    MX25_PAD_NFCLE       = 31,
    MX25_PAD_NFWP_B      = 32,
    MX25_PAD_NFRB        = 33,
    MX25_PAD_D15         = 34,
    MX25_PAD_D14         = 35,
    MX25_PAD_D13         = 36,
    MX25_PAD_D12         = 37,
    MX25_PAD_D11         = 38,
    MX25_PAD_D10         = 39,
    MX25_PAD_D9          = 40,
    MX25_PAD_D8          = 41,
    MX25_PAD_D7          = 42,
    MX25_PAD_D6          = 43,
    MX25_PAD_D5          = 44,
    MX25_PAD_D4          = 45,
    MX25_PAD_D3          = 46,
    MX25_PAD_D2          = 47,
    MX25_PAD_D1          = 48,
    MX25_PAD_D0          = 49,
    MX25_PAD_LD0         = 50,
    MX25_PAD_LD1         = 51,
    MX25_PAD_LD2         = 52,
    MX25_PAD_LD3         = 53,
    MX25_PAD_LD4         = 54,
    MX25_PAD_LD5         = 55,
    MX25_PAD_LD6         = 56,
    MX25_PAD_LD7         = 57,
    MX25_PAD_LD8         = 58,
    MX25_PAD_LD9         = 59,
    MX25_PAD_LD10        = 60,
    MX25_PAD_LD11        = 61,
    MX25_PAD_LD12        = 62,
    MX25_PAD_LD13        = 63,
    MX25_PAD_LD14        = 64,
    MX25_PAD_LD15        = 65,
    MX25_PAD_HSYNC       = 66,
    MX25_PAD_VSYNC       = 67,
    MX25_PAD_LSCLK       = 68,
    MX25_PAD_OE_ACD      = 69,
    MX25_PAD_CONTRAST    = 70,
    MX25_PAD_PWM         = 71,
    MX25_PAD_CSI_D2      = 72,
    MX25_PAD_CSI_D3      = 73,
    MX25_PAD_CSI_D4      = 74,
    MX25_PAD_CSI_D5      = 75,
    MX25_PAD_CSI_D6      = 76,
    MX25_PAD_CSI_D7      = 77,
    MX25_PAD_CSI_D8      = 78,
    MX25_PAD_CSI_D9      = 79,
    MX25_PAD_CSI_MCLK    = 80,
    MX25_PAD_CSI_VSYNC   = 81,
    MX25_PAD_CSI_HSYNC   = 82,
    MX25_PAD_CSI_PIXCLK  = 83,
    MX25_PAD_I2C1_CLK    = 84,
    MX25_PAD_I2C1_DAT    = 85,
    MX25_PAD_CSPI1_MOSI  = 86,
    MX25_PAD_CSPI1_MISO  = 87,
    MX25_PAD_CSPI1_SS0   = 88,
    MX25_PAD_CSPI1_SS1   = 89,
    MX25_PAD_CSPI1_SCLK  = 90,
    MX25_PAD_CSPI1_RDY   = 91,
    MX25_PAD_UART1_RXD   = 92,
    MX25_PAD_UART1_TXD   = 93,
    MX25_PAD_UART1_RTS   = 94,
    MX25_PAD_UART1_CTS   = 95,
    MX25_PAD_UART2_RXD   = 96,
    MX25_PAD_UART2_TXD   = 97,
    MX25_PAD_UART2_RTS   = 98,
    MX25_PAD_UART2_CTS   = 99,
    MX25_PAD_SD1_CMD     = 100,
    MX25_PAD_SD1_CLK     = 101,
    MX25_PAD_SD1_DATA0   = 102,
    MX25_PAD_SD1_DATA1   = 103,
    MX25_PAD_SD1_DATA2   = 104,
    MX25_PAD_SD1_DATA3   = 105,
    MX25_PAD_KPP_ROW0    = 106,
    MX25_PAD_KPP_ROW1    = 107,
    MX25_PAD_KPP_ROW2    = 108,
    MX25_PAD_KPP_ROW3    = 109,
    MX25_PAD_KPP_COL0    = 110,
    MX25_PAD_KPP_COL1    = 111,
    MX25_PAD_KPP_COL2    = 112,
    MX25_PAD_KPP_COL3    = 113,
    MX25_PAD_FEC_MDC     = 114,
    MX25_PAD_FEC_MDIO    = 115,
    MX25_PAD_FEC_TDATA0  = 116,
    MX25_PAD_FEC_TDATA1  = 117,
    MX25_PAD_FEC_TX_EN   = 118,
    MX25_PAD_FEC_RDATA0  = 119,
    MX25_PAD_FEC_RDATA1  = 120,
    MX25_PAD_FEC_RX_DV   = 121,
    MX25_PAD_FEC_TX_CLK  = 122,
    MX25_PAD_RTCK        = 123,
    MX25_PAD_DE_B        = 124,
    MX25_PAD_GPIO_A      = 125,
    MX25_PAD_GPIO_B      = 126,
    MX25_PAD_GPIO_C      = 127,
    MX25_PAD_GPIO_D      = 128,
    MX25_PAD_GPIO_E      = 129,
    MX25_PAD_GPIO_F      = 130,
    MX25_PAD_EXT_ARMCLK  = 131,
    MX25_PAD_UPLL_BYPCLK = 132,
    MX25_PAD_VSTBY_REQ   = 133,
    MX25_PAD_VSTBY_ACK   = 134,
    MX25_PAD_POWER_FAIL  = 135,
    MX25_PAD_CLKO        = 136,
    MX25_PAD_BOOT_MODE0  = 137,
    MX25_PAD_BOOT_MODE1  = 138,
};

/**
 * @brief 供 pinmux 子系统登记的 i.MX25 焊盘名表
 *
 * 每一项由 IMX_PINCTRL_PIN 宏展开成编号与同名字符串，登记时以编号而非下标建立索引，
 * 所以本表的第 0 项对应编号 1，表中不存在编号 0 的焊盘。
 * @note 核心用焊盘号作为本表下标取名字，与本表的实际编号约定差一位，属代码现状，本批仅登记不改。
 */
static const struct pinctrl_pin_desc imx25_pinctrl_pads[] = {
    IMX_PINCTRL_PIN(MX25_PAD_RESERVE0),  IMX_PINCTRL_PIN(MX25_PAD_A10),        IMX_PINCTRL_PIN(MX25_PAD_A13),
    IMX_PINCTRL_PIN(MX25_PAD_A14),       IMX_PINCTRL_PIN(MX25_PAD_A15),        IMX_PINCTRL_PIN(MX25_PAD_A16),
    IMX_PINCTRL_PIN(MX25_PAD_A17),       IMX_PINCTRL_PIN(MX25_PAD_A18),        IMX_PINCTRL_PIN(MX25_PAD_A19),
    IMX_PINCTRL_PIN(MX25_PAD_A20),       IMX_PINCTRL_PIN(MX25_PAD_A21),        IMX_PINCTRL_PIN(MX25_PAD_A22),
    IMX_PINCTRL_PIN(MX25_PAD_A23),       IMX_PINCTRL_PIN(MX25_PAD_A24),        IMX_PINCTRL_PIN(MX25_PAD_A25),
    IMX_PINCTRL_PIN(MX25_PAD_EB0),       IMX_PINCTRL_PIN(MX25_PAD_EB1),        IMX_PINCTRL_PIN(MX25_PAD_OE),
    IMX_PINCTRL_PIN(MX25_PAD_CS0),       IMX_PINCTRL_PIN(MX25_PAD_CS1),        IMX_PINCTRL_PIN(MX25_PAD_CS4),
    IMX_PINCTRL_PIN(MX25_PAD_CS5),       IMX_PINCTRL_PIN(MX25_PAD_NF_CE0),     IMX_PINCTRL_PIN(MX25_PAD_ECB),
    IMX_PINCTRL_PIN(MX25_PAD_LBA),       IMX_PINCTRL_PIN(MX25_PAD_BCLK),       IMX_PINCTRL_PIN(MX25_PAD_RW),
    IMX_PINCTRL_PIN(MX25_PAD_NFWE_B),    IMX_PINCTRL_PIN(MX25_PAD_NFRE_B),     IMX_PINCTRL_PIN(MX25_PAD_NFALE),
    IMX_PINCTRL_PIN(MX25_PAD_NFCLE),     IMX_PINCTRL_PIN(MX25_PAD_NFWP_B),     IMX_PINCTRL_PIN(MX25_PAD_NFRB),
    IMX_PINCTRL_PIN(MX25_PAD_D15),       IMX_PINCTRL_PIN(MX25_PAD_D14),        IMX_PINCTRL_PIN(MX25_PAD_D13),
    IMX_PINCTRL_PIN(MX25_PAD_D12),       IMX_PINCTRL_PIN(MX25_PAD_D11),        IMX_PINCTRL_PIN(MX25_PAD_D10),
    IMX_PINCTRL_PIN(MX25_PAD_D9),        IMX_PINCTRL_PIN(MX25_PAD_D8),         IMX_PINCTRL_PIN(MX25_PAD_D7),
    IMX_PINCTRL_PIN(MX25_PAD_D6),        IMX_PINCTRL_PIN(MX25_PAD_D5),         IMX_PINCTRL_PIN(MX25_PAD_D4),
    IMX_PINCTRL_PIN(MX25_PAD_D3),        IMX_PINCTRL_PIN(MX25_PAD_D2),         IMX_PINCTRL_PIN(MX25_PAD_D1),
    IMX_PINCTRL_PIN(MX25_PAD_D0),        IMX_PINCTRL_PIN(MX25_PAD_LD0),        IMX_PINCTRL_PIN(MX25_PAD_LD1),
    IMX_PINCTRL_PIN(MX25_PAD_LD2),       IMX_PINCTRL_PIN(MX25_PAD_LD3),        IMX_PINCTRL_PIN(MX25_PAD_LD4),
    IMX_PINCTRL_PIN(MX25_PAD_LD5),       IMX_PINCTRL_PIN(MX25_PAD_LD6),        IMX_PINCTRL_PIN(MX25_PAD_LD7),
    IMX_PINCTRL_PIN(MX25_PAD_LD8),       IMX_PINCTRL_PIN(MX25_PAD_LD9),        IMX_PINCTRL_PIN(MX25_PAD_LD10),
    IMX_PINCTRL_PIN(MX25_PAD_LD11),      IMX_PINCTRL_PIN(MX25_PAD_LD12),       IMX_PINCTRL_PIN(MX25_PAD_LD13),
    IMX_PINCTRL_PIN(MX25_PAD_LD14),      IMX_PINCTRL_PIN(MX25_PAD_LD15),       IMX_PINCTRL_PIN(MX25_PAD_HSYNC),
    IMX_PINCTRL_PIN(MX25_PAD_VSYNC),     IMX_PINCTRL_PIN(MX25_PAD_LSCLK),      IMX_PINCTRL_PIN(MX25_PAD_OE_ACD),
    IMX_PINCTRL_PIN(MX25_PAD_CONTRAST),  IMX_PINCTRL_PIN(MX25_PAD_PWM),        IMX_PINCTRL_PIN(MX25_PAD_CSI_D2),
    IMX_PINCTRL_PIN(MX25_PAD_CSI_D3),    IMX_PINCTRL_PIN(MX25_PAD_CSI_D4),     IMX_PINCTRL_PIN(MX25_PAD_CSI_D5),
    IMX_PINCTRL_PIN(MX25_PAD_CSI_D6),    IMX_PINCTRL_PIN(MX25_PAD_CSI_D7),     IMX_PINCTRL_PIN(MX25_PAD_CSI_D8),
    IMX_PINCTRL_PIN(MX25_PAD_CSI_D9),    IMX_PINCTRL_PIN(MX25_PAD_CSI_MCLK),   IMX_PINCTRL_PIN(MX25_PAD_CSI_VSYNC),
    IMX_PINCTRL_PIN(MX25_PAD_CSI_HSYNC), IMX_PINCTRL_PIN(MX25_PAD_CSI_PIXCLK), IMX_PINCTRL_PIN(MX25_PAD_I2C1_CLK),
    IMX_PINCTRL_PIN(MX25_PAD_I2C1_DAT),  IMX_PINCTRL_PIN(MX25_PAD_CSPI1_MOSI), IMX_PINCTRL_PIN(MX25_PAD_CSPI1_MISO),
    IMX_PINCTRL_PIN(MX25_PAD_CSPI1_SS0), IMX_PINCTRL_PIN(MX25_PAD_CSPI1_SS1),  IMX_PINCTRL_PIN(MX25_PAD_CSPI1_SCLK),
    IMX_PINCTRL_PIN(MX25_PAD_CSPI1_RDY), IMX_PINCTRL_PIN(MX25_PAD_UART1_RXD),  IMX_PINCTRL_PIN(MX25_PAD_UART1_TXD),
    IMX_PINCTRL_PIN(MX25_PAD_UART1_RTS), IMX_PINCTRL_PIN(MX25_PAD_UART1_CTS),  IMX_PINCTRL_PIN(MX25_PAD_UART2_RXD),
    IMX_PINCTRL_PIN(MX25_PAD_UART2_TXD), IMX_PINCTRL_PIN(MX25_PAD_UART2_RTS),  IMX_PINCTRL_PIN(MX25_PAD_UART2_CTS),
    IMX_PINCTRL_PIN(MX25_PAD_SD1_CMD),   IMX_PINCTRL_PIN(MX25_PAD_SD1_CLK),    IMX_PINCTRL_PIN(MX25_PAD_SD1_DATA0),
    IMX_PINCTRL_PIN(MX25_PAD_SD1_DATA1), IMX_PINCTRL_PIN(MX25_PAD_SD1_DATA2),  IMX_PINCTRL_PIN(MX25_PAD_SD1_DATA3),
    IMX_PINCTRL_PIN(MX25_PAD_KPP_ROW0),  IMX_PINCTRL_PIN(MX25_PAD_KPP_ROW1),   IMX_PINCTRL_PIN(MX25_PAD_KPP_ROW2),
    IMX_PINCTRL_PIN(MX25_PAD_KPP_ROW3),  IMX_PINCTRL_PIN(MX25_PAD_KPP_COL0),   IMX_PINCTRL_PIN(MX25_PAD_KPP_COL1),
    IMX_PINCTRL_PIN(MX25_PAD_KPP_COL2),  IMX_PINCTRL_PIN(MX25_PAD_KPP_COL3),   IMX_PINCTRL_PIN(MX25_PAD_FEC_MDC),
    IMX_PINCTRL_PIN(MX25_PAD_FEC_MDIO),  IMX_PINCTRL_PIN(MX25_PAD_FEC_TDATA0), IMX_PINCTRL_PIN(MX25_PAD_FEC_TDATA1),
    IMX_PINCTRL_PIN(MX25_PAD_FEC_TX_EN), IMX_PINCTRL_PIN(MX25_PAD_FEC_RDATA0), IMX_PINCTRL_PIN(MX25_PAD_FEC_RDATA1),
    IMX_PINCTRL_PIN(MX25_PAD_FEC_RX_DV), IMX_PINCTRL_PIN(MX25_PAD_FEC_TX_CLK), IMX_PINCTRL_PIN(MX25_PAD_RTCK),
    IMX_PINCTRL_PIN(MX25_PAD_DE_B),      IMX_PINCTRL_PIN(MX25_PAD_GPIO_A),     IMX_PINCTRL_PIN(MX25_PAD_GPIO_B),
    IMX_PINCTRL_PIN(MX25_PAD_GPIO_C),    IMX_PINCTRL_PIN(MX25_PAD_GPIO_D),     IMX_PINCTRL_PIN(MX25_PAD_GPIO_E),
    IMX_PINCTRL_PIN(MX25_PAD_GPIO_F),    IMX_PINCTRL_PIN(MX25_PAD_EXT_ARMCLK), IMX_PINCTRL_PIN(MX25_PAD_UPLL_BYPCLK),
    IMX_PINCTRL_PIN(MX25_PAD_VSTBY_REQ), IMX_PINCTRL_PIN(MX25_PAD_VSTBY_ACK),  IMX_PINCTRL_PIN(MX25_PAD_POWER_FAIL),
    IMX_PINCTRL_PIN(MX25_PAD_CLKO),      IMX_PINCTRL_PIN(MX25_PAD_BOOT_MODE0), IMX_PINCTRL_PIN(MX25_PAD_BOOT_MODE1),
};

/**
 * @brief i.MX25 交给公共核心的型号描述结构
 *
 * 只提供焊盘名表与其长度两项，设备指针、每焊盘寄存器偏移表、功能表与组表都由核心在
 * 探入时填写，行为标志保持默认零值，表示复用与配置寄存器互相独立。
 */
static struct imx_pinctrl_soc_info imx25_pinctrl_info = {
    .pins  = imx25_pinctrl_pads,
    .npins = ARRAY_SIZE(imx25_pinctrl_pads),
};

/**
 * @brief 设备树兼容性匹配表
 *
 * 只匹配 i.MX25 的 IOMUXC 控制器节点，末尾空项作为遍历结束哨兵。
 */
static const struct of_device_id imx25_pinctrl_of_match[] = {
    {
     .compatible = "fsl,imx25-iomuxc",
     },
    {/* sentinel */}
};

/**
 * @brief i.MX25 的探入入口，把本型号描述表交给公共核心
 * @param[in] pdev 已按 fsl,imx25-iomuxc 匹配到的设备，其设备树节点提供寄存器区间与
 *                 功能、引脚组定义；恒假分支里保留的是原平台设备形态的同名参数
 * @return 透传核心探入结果：成功为 0；描述表非法、内存不足、寄存器映射失败、设备树
 *         解析失败或 pinctrl 注册失败时返回相应错误码
 *
 * 本函数不触碰任何寄存器，全部工作交给 imx_pinctrl_probe；型号差异只体现在传入的
 * 静态描述表上。
 */
#if 0
static int imx25_pinctrl_probe(struct platform_device *pdev)
#else
static int imx25_pinctrl_probe(vmm_device_t *pdev)
#endif
{
    return imx_pinctrl_probe(pdev, &imx25_pinctrl_info);
}

/**
 * @brief 注册到设备模型的 i.MX25 引脚控制驱动对象
 *
 * 驱动名用于设备与驱动配对，匹配表决定可绑定哪些 IOMUXC 节点，探入回调是本型号的
 * 薄封装，移除回调直接复用公共核心的实现。恒假分支保留的是原始的平台驱动写法，其
 * 名字与匹配表放在内层的设备结构里。
 * @note 驱动名字符串与文件头的 DRV_NAME 宏内容重复但并未使用该宏；该对象非只读且
 *       没有拥有者字段，属代码现状，本批仅登记不改。
 */
#if 0
static struct platform_driver imx25_pinctrl_driver = {
#else
static vmm_driver_t imx25_pinctrl_driver = {
#endif
#if 0
    .driver = {
        .name = "imx25-pinctrl",
        .of_match_table = of_match_ptr(imx25_pinctrl_of_match),
    },
#else
    .name        = "imx25-pinctrl",
    .match_table = imx25_pinctrl_of_match,
#endif
    .probe  = imx25_pinctrl_probe,
    .remove = imx_pinctrl_remove,
};

/**
 * @brief 模块初始化入口：把 i.MX25 引脚控制驱动注册到虚拟机的设备模型
 * @return 返回驱动注册结果，成功为 0，失败为相应错误码
 *
 * 注册仅登记匹配表与探入、移除回调，真正的焊盘表安装与寄存器映射在设备匹配后的探入
 * 流程中完成。本函数由文件末尾的模块声明宏以初始化优先级 2 登记为模块入口。
 * @note 恒假分支保留的是原始的平台驱动注册调用，其后原本的内建级注册语句也被放在
 *       恒假分支中，若模块表扫描未执行到本入口驱动不会自动生效；注册失败无额外清理。
 *       属代码现状，本批仅登记不改。
 */
static int __init imx25_pinctrl_init(void)
{
#if 0
    return platform_driver_register(&imx25_pinctrl_driver);
#else
    return vmm_device_driver_register_driver(&imx25_pinctrl_driver);
#endif
}
#if 0
arch_initcall(imx25_pinctrl_init);
#endif

/**
 * @brief 模块退出入口：注销 i.MX25 引脚控制驱动
 *
 * 注销驱动会对其名下已探入的设备逐个执行公共核心的移除回调，先注销 pinctrl 设备再
 * 解除寄存器映射；驱动对象与型号描述表都是静态数据，无需释放。本函数由文件末尾的
 * 模块声明宏登记为模块退出入口。
 * @note 无返回值，注销过程中的问题无法向模块框架报告；恒假分支保留原始的注销与模块
 *       元信息声明。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static void __exit imx25_pinctrl_exit(void)
{
#if 0
    platform_driver_unregister(&imx25_pinctrl_driver);
#else
    vmm_device_driver_unregister_driver(&imx25_pinctrl_driver);
#endif
}
#if 0
module_exit(imx25_pinctrl_exit);
MODULE_AUTHOR("Denis Carikli <denis@eukrea.com>");
MODULE_DESCRIPTION("Freescale IMX25 pinctrl driver");
MODULE_LICENSE("GPL v2");
#else
VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
#endif
