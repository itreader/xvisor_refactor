/**
 * @file drivers/clk/imx/clk-imx25.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2015 Jean-Christophe Dubois.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 4.0.0 arch/arm/mach-imx/clk-imx25.c
 *
 * Copyright (C) 2009 by Sascha Hauer, Pengutronix
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 * MA 02110-1301, USA.
 *
 * @file clk-imx25.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief Freescale i.MX25 clock management
 */

#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>

#include "clk.h"
#if 0
#include "common.h"
#include "hardware.h"
#include "mx25.h"
#endif

/**
 * @brief 主 PLL（MPLL）控制寄存器偏移
 *
 * 寄存器内容由 imx_clock_pllv1 按 PLL v1 布局解析。
 */
#define CCM_MPCTL 0x00
/**
 * @brief USB PLL（UPLL）控制寄存器偏移
 *
 * 与 MPCTL 同布局，用来派生 usb_div 等 USB 时钟。
 */
#define CCM_UPCTL 0x04
/**
 * @brief 时钟控制寄存器偏移
 *
 * 内含 cpu 源选择（第 14 位）、USB 分频（第 16 位起 6 位）、ahb 分频（第 28
 * 位起 2 位）与 cpu 分频（第 30 位起 2 位）。
 */
#define CCM_CCTL  0x08
/**
 * @brief 门控寄存器 0 偏移
 *
 * 第 0 到 15 位依次是 per0 到 per15 的门控，其后是各 ahb 外设门控。
 */
#define CCM_CGCR0 0x0C
/**
 * @brief 门控寄存器 1 偏移
 *
 * 承载 can、cspi、esdhc、fec、gpt 等 ipg 外设的门控位。
 */
#define CCM_CGCR1 0x10
/**
 * @brief 门控寄存器 2 偏移
 *
 * 承载 pwm、sdma、uart、ssi、wdt 等 ipg 外设的门控位。
 */
#define CCM_CGCR2 0x14
/**
 * @brief 外设分频寄存器 0 偏移
 *
 * 每 8 位放一个从零开始的 6 位分频值，对应 per0 到 per3。
 */
#define CCM_PCDR0 0x18
/**
 * @brief 外设分频寄存器 1 偏移
 *
 * 同样按字节分区，对应 per4 到 per7。
 */
#define CCM_PCDR1 0x1C
/**
 * @brief 外设分频寄存器 2 偏移
 *
 * 同样按字节分区，对应 per8 到 per11。
 */
#define CCM_PCDR2 0x20
/**
 * @brief 外设分频寄存器 3 偏移
 *
 * 同样按字节分区，对应 per12 到 per15。
 */
#define CCM_PCDR3 0x24
/**
 * @brief 时钟源与复位状态寄存器偏移
 *
 * 本文件只登记偏移，没有任何时钟对象使用它。
 */
#define CCM_RCSR  0x28
/**
 * @brief 时钟复位寄存器偏移
 *
 * 本文件只登记偏移，没有任何时钟对象使用它。
 */
#define CCM_CRDR  0x2C
/**
 * @brief 保留寄存器 0 偏移
 *
 * 本文件只登记偏移，没有任何时钟对象使用它。
 */
#define CCM_DCVR0 0x30
/**
 * @brief 保留寄存器 1 偏移
 *
 * 本文件只登记偏移，没有任何时钟对象使用它。
 */
#define CCM_DCVR1 0x34
/**
 * @brief 保留寄存器 2 偏移
 *
 * 本文件只登记偏移，没有任何时钟对象使用它。
 */
#define CCM_DCVR2 0x38
/**
 * @brief 保留寄存器 3 偏移
 *
 * 本文件只登记偏移，没有任何时钟对象使用它。
 */
#define CCM_DCVR3 0x3c
/**
 * @brief 保留寄存器 4 偏移
 *
 * 本文件只登记偏移，没有任何时钟对象使用它。
 */
#define CCM_LTR0  0x40
/**
 * @brief 保留寄存器 5 偏移
 *
 * 本文件只登记偏移，没有任何时钟对象使用它。
 */
#define CCM_LTR1  0x44
/**
 * @brief 保留寄存器 6 偏移
 *
 * 本文件只登记偏移，没有任何时钟对象使用它。
 */
#define CCM_LTR2  0x48
/**
 * @brief 保留寄存器 7 偏移
 *
 * 本文件只登记偏移，没有任何时钟对象使用它。
 */
#define CCM_LTR3  0x4c
/**
 * @brief 杂项控制寄存器偏移
 *
 * 低 16 位是 per0 到 per15 的源选择，第 20 位起 4 位是 cko 源选择，第 24
 * 位起 6 位是 cko 分频，第 30 位是 cko 门控。
 */
#define CCM_MCR   0x64

/**
 * @brief 把 CCM 寄存器偏移折算成可直接访问的地址
 *
 * 展开为偏移加上 ccm_base，因此只能在存在同名基址形参（或同名可见变量）的
 * 函数里使用，实际只服务于 __mx25_clocks_init。
 */
#define ccm(x)    (ccm_base + (x))

/**
 * @brief 单表时钟提供者的描述结构
 *
 * 在设备树初始化末尾填入 clk 数组与元素个数，交给 of_clock_add_provider，
 * 之后按索引查找时钟都走这张表。
 */
static struct clock_onecell_data clock_data;

/**
 * @brief cpu 时钟源备选名，供 cpu_sel 多路选择器使用
 *
 * 0 号是主 PLL，1 号是主 PLL 的 3/4 分频。
 */
static const char *cpu_sel_clocks[] = {
    "mpll",
    "mpll_cpu_3_4",
};
/**
 * @brief 外设时钟源备选名，供 per0 到 per15 的选择器使用
 *
 * 0 号是 ahb，1 号是 USB PLL。
 */
static const char *per_sel_clocks[] = {
    "ahb",
    "upll",
};
/**
 * @brief CLKO 引脚输出源备选名
 *
 * 共 16 项，按 CCM_MCR 中 cko 源选择字段取值索引；未实现的档位用 dummy
 * 占位，保证下标与硬件编码一一对应。
 */
static const char *cko_sel_clocks[] = {
    "dummy", "osc", "cpu", "ahb", "ipg", "dummy", "dummy", "dummy", "dummy", "dummy", "per0", "per2", "per13", "per14", "usbotg_ahb", "dummy",
};

/**
 * @enum mx25_clocks
 * @brief i.MX25 时钟表的下标
 *
 * 枚举顺序就是 clk 数组的下标，也是单表提供者对外的索引，因此增删枚举项
 * 会直接改变外部按索引取到的时钟。
 * - dummy、osc、mpll、upll、mpll_cpu_3_4：根时钟与两个 PLL
 * - cpu_sel 到 ipg：cpu 通路上的选择器、分频器与 ipg 固定二分频
 * - per0_sel 到 per15_sel：16 个外设时钟源选择器
 * - per0 到 per15：16 个外设分频器
 * - 带 ipg_per、ahb、ipg 后缀的项：各外设的门控时钟
 * - reserved 系列：保留占位，维持与硬件编码一致的顺序
 * - cko_div、cko_sel、cko：CLKO 输出通路
 * - clock_max：数组长度哨兵，本身不对应任何时钟
 */
enum mx25_clocks {
    dummy,
    osc,
    mpll,
    upll,
    mpll_cpu_3_4,
    cpu_sel,
    cpu,
    ahb,
    usb_div,
    ipg,
    per0_sel,
    per1_sel,
    per2_sel,
    per3_sel,
    per4_sel,
    per5_sel,
    per6_sel,
    per7_sel,
    per8_sel,
    per9_sel,
    per10_sel,
    per11_sel,
    per12_sel,
    per13_sel,
    per14_sel,
    per15_sel,
    per0,
    per1,
    per2,
    per3,
    per4,
    per5,
    per6,
    per7,
    per8,
    per9,
    per10,
    per11,
    per12,
    per13,
    per14,
    per15,
    csi_ipg_per,
    epit_ipg_per,
    esai_ipg_per,
    esdhc1_ipg_per,
    esdhc2_ipg_per,
    gpt_ipg_per,
    i2c_ipg_per,
    lcdc_ipg_per,
    nfc_ipg_per,
    owire_ipg_per,
    pwm_ipg_per,
    sim1_ipg_per,
    sim2_ipg_per,
    ssi1_ipg_per,
    ssi2_ipg_per,
    uart_ipg_per,
    ata_ahb,
    reserved1,
    csi_ahb,
    emi_ahb,
    esai_ahb,
    esdhc1_ahb,
    esdhc2_ahb,
    fec_ahb,
    lcdc_ahb,
    rtic_ahb,
    sdma_ahb,
    slcdc_ahb,
    usbotg_ahb,
    reserved2,
    reserved3,
    reserved4,
    reserved5,
    can1_ipg,
    can2_ipg,
    csi_ipg,
    cspi1_ipg,
    cspi2_ipg,
    cspi3_ipg,
    dryice_ipg,
    ect_ipg,
    epit1_ipg,
    epit2_ipg,
    reserved6,
    esdhc1_ipg,
    esdhc2_ipg,
    fec_ipg,
    reserved7,
    reserved8,
    reserved9,
    gpt1_ipg,
    gpt2_ipg,
    gpt3_ipg,
    gpt4_ipg,
    reserved10,
    reserved11,
    reserved12,
    iim_ipg,
    reserved13,
    reserved14,
    kpp_ipg,
    lcdc_ipg,
    reserved15,
    pwm1_ipg,
    pwm2_ipg,
    pwm3_ipg,
    pwm4_ipg,
    rngb_ipg,
    reserved16,
    scc_ipg,
    sdma_ipg,
    sim1_ipg,
    sim2_ipg,
    slcdc_ipg,
    spba_ipg,
    ssi1_ipg,
    ssi2_ipg,
    tsc_ipg,
    uart1_ipg,
    uart2_ipg,
    uart3_ipg,
    uart4_ipg,
    uart5_ipg,
    reserved17,
    wdt_ipg,
    cko_div,
    cko_sel,
    cko,
    clock_max
};

/**
 * @brief 全部 i.MX25 时钟句柄的索引表
 *
 * 以 mx25_clocks 枚举为下标，初始化时逐项注册；同时直接作为单表时钟提供者
 * 的数据源，因此注册失败的错误指针也会留在表里。
 */
static struct clk *clk[clock_max];

/**
 * @brief 注册 i.MX25 的全部时钟
 *
 * 以 osc_rate 为振荡器频率、ccm_base 为 CCM 基址，按树形顺序逐项注册：先
 * 建 dummy 与 osc 根时钟，再由 MPCTL/UPCTL 建两个 PLL，接着是 cpu 通路的
 * 选择器与分频器、16 路外设选择器与分频器，最后按 CCM_CGCR0 到 CCM_CGCR2
 * 的位序建各个门控；保留位只在源码注释里标注，不建时钟。注册完用
 * imx_check_clocks 统一检查并打印错误，然后使能 emi_ahb，把 per5 的源切到
 * ahb（gpt 需要），把 cko_sel 的源切到 ipg（部分板卡用 CLKO 给音频编解码
 * 供时钟）。ccm_base 为空会触发 BUG_ON。
 *
 * @param[in] osc_rate 振荡器频率（Hz）
 * @param[in] ccm_base CCM 寄存器基址，不可为空
 * @return 恒为 0，注册过程中的错误只打印不返回
 */
static int __init __mx25_clocks_init(uint64_t osc_rate, void __iomem *ccm_base)
{
    BUG_ON(!ccm_base);

    clk[dummy]          = imx_clock_fixed("dummy", 0);
    clk[osc]            = imx_clock_fixed("osc", osc_rate);
    clk[mpll]           = imx_clock_pllv1("mpll", "osc", ccm(CCM_MPCTL));
    clk[upll]           = imx_clock_pllv1("upll", "osc", ccm(CCM_UPCTL));
    clk[mpll_cpu_3_4]   = imx_clock_fixed_factor("mpll_cpu_3_4", "mpll", 3, 4);
    clk[cpu_sel]        = imx_clock_mux("cpu_sel", ccm(CCM_CCTL), 14, 1, cpu_sel_clocks, ARRAY_SIZE(cpu_sel_clocks));
    clk[cpu]            = imx_clock_divider("cpu", "cpu_sel", ccm(CCM_CCTL), 30, 2);
    clk[ahb]            = imx_clock_divider("ahb", "cpu", ccm(CCM_CCTL), 28, 2);
    clk[usb_div]        = imx_clock_divider("usb_div", "upll", ccm(CCM_CCTL), 16, 6);
    clk[ipg]            = imx_clock_fixed_factor("ipg", "ahb", 1, 2);
    clk[per0_sel]       = imx_clock_mux("per0_sel", ccm(CCM_MCR), 0, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per1_sel]       = imx_clock_mux("per1_sel", ccm(CCM_MCR), 1, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per2_sel]       = imx_clock_mux("per2_sel", ccm(CCM_MCR), 2, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per3_sel]       = imx_clock_mux("per3_sel", ccm(CCM_MCR), 3, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per4_sel]       = imx_clock_mux("per4_sel", ccm(CCM_MCR), 4, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per5_sel]       = imx_clock_mux("per5_sel", ccm(CCM_MCR), 5, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per6_sel]       = imx_clock_mux("per6_sel", ccm(CCM_MCR), 6, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per7_sel]       = imx_clock_mux("per7_sel", ccm(CCM_MCR), 7, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per8_sel]       = imx_clock_mux("per8_sel", ccm(CCM_MCR), 8, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per9_sel]       = imx_clock_mux("per9_sel", ccm(CCM_MCR), 9, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per10_sel]      = imx_clock_mux("per10_sel", ccm(CCM_MCR), 10, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per11_sel]      = imx_clock_mux("per11_sel", ccm(CCM_MCR), 11, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per12_sel]      = imx_clock_mux("per12_sel", ccm(CCM_MCR), 12, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per13_sel]      = imx_clock_mux("per13_sel", ccm(CCM_MCR), 13, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per14_sel]      = imx_clock_mux("per14_sel", ccm(CCM_MCR), 14, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[per15_sel]      = imx_clock_mux("per15_sel", ccm(CCM_MCR), 15, 1, per_sel_clocks, ARRAY_SIZE(per_sel_clocks));
    clk[cko_div]        = imx_clock_divider("cko_div", "cko_sel", ccm(CCM_MCR), 24, 6);
    clk[cko_sel]        = imx_clock_mux("cko_sel", ccm(CCM_MCR), 20, 4, cko_sel_clocks, ARRAY_SIZE(cko_sel_clocks));
    clk[cko]            = imx_clock_gate("cko", "cko_div", ccm(CCM_MCR), 30);
    clk[per0]           = imx_clock_divider("per0", "per0_sel", ccm(CCM_PCDR0), 0, 6);
    clk[per1]           = imx_clock_divider("per1", "per1_sel", ccm(CCM_PCDR0), 8, 6);
    clk[per2]           = imx_clock_divider("per2", "per2_sel", ccm(CCM_PCDR0), 16, 6);
    clk[per3]           = imx_clock_divider("per3", "per3_sel", ccm(CCM_PCDR0), 24, 6);
    clk[per4]           = imx_clock_divider("per4", "per4_sel", ccm(CCM_PCDR1), 0, 6);
    clk[per5]           = imx_clock_divider("per5", "per5_sel", ccm(CCM_PCDR1), 8, 6);
    clk[per6]           = imx_clock_divider("per6", "per6_sel", ccm(CCM_PCDR1), 16, 6);
    clk[per7]           = imx_clock_divider("per7", "per7_sel", ccm(CCM_PCDR1), 24, 6);
    clk[per8]           = imx_clock_divider("per8", "per8_sel", ccm(CCM_PCDR2), 0, 6);
    clk[per9]           = imx_clock_divider("per9", "per9_sel", ccm(CCM_PCDR2), 8, 6);
    clk[per10]          = imx_clock_divider("per10", "per10_sel", ccm(CCM_PCDR2), 16, 6);
    clk[per11]          = imx_clock_divider("per11", "per11_sel", ccm(CCM_PCDR2), 24, 6);
    clk[per12]          = imx_clock_divider("per12", "per12_sel", ccm(CCM_PCDR3), 0, 6);
    clk[per13]          = imx_clock_divider("per13", "per13_sel", ccm(CCM_PCDR3), 8, 6);
    clk[per14]          = imx_clock_divider("per14", "per14_sel", ccm(CCM_PCDR3), 16, 6);
    clk[per15]          = imx_clock_divider("per15", "per15_sel", ccm(CCM_PCDR3), 24, 6);
    clk[csi_ipg_per]    = imx_clock_gate("csi_ipg_per", "per0", ccm(CCM_CGCR0), 0);
    clk[epit_ipg_per]   = imx_clock_gate("epit_ipg_per", "per1", ccm(CCM_CGCR0), 1);
    clk[esai_ipg_per]   = imx_clock_gate("esai_ipg_per", "per2", ccm(CCM_CGCR0), 2);
    clk[esdhc1_ipg_per] = imx_clock_gate("esdhc1_ipg_per", "per3", ccm(CCM_CGCR0), 3);
    clk[esdhc2_ipg_per] = imx_clock_gate("esdhc2_ipg_per", "per4", ccm(CCM_CGCR0), 4);
    clk[gpt_ipg_per]    = imx_clock_gate("gpt_ipg_per", "per5", ccm(CCM_CGCR0), 5);
    clk[i2c_ipg_per]    = imx_clock_gate("i2c_ipg_per", "per6", ccm(CCM_CGCR0), 6);
    clk[lcdc_ipg_per]   = imx_clock_gate("lcdc_ipg_per", "per7", ccm(CCM_CGCR0), 7);
    clk[nfc_ipg_per]    = imx_clock_gate("nfc_ipg_per", "per8", ccm(CCM_CGCR0), 8);
    clk[owire_ipg_per]  = imx_clock_gate("owire_ipg_per", "per9", ccm(CCM_CGCR0), 9);
    clk[pwm_ipg_per]    = imx_clock_gate("pwm_ipg_per", "per10", ccm(CCM_CGCR0), 10);
    clk[sim1_ipg_per]   = imx_clock_gate("sim1_ipg_per", "per11", ccm(CCM_CGCR0), 11);
    clk[sim2_ipg_per]   = imx_clock_gate("sim2_ipg_per", "per12", ccm(CCM_CGCR0), 12);
    clk[ssi1_ipg_per]   = imx_clock_gate("ssi1_ipg_per", "per13", ccm(CCM_CGCR0), 13);
    clk[ssi2_ipg_per]   = imx_clock_gate("ssi2_ipg_per", "per14", ccm(CCM_CGCR0), 14);
    clk[uart_ipg_per]   = imx_clock_gate("uart_ipg_per", "per15", ccm(CCM_CGCR0), 15);
    clk[ata_ahb]        = imx_clock_gate("ata_ahb", "ahb", ccm(CCM_CGCR0), 16);
    /* CCM_CGCR0(17): reserved */
    clk[csi_ahb]        = imx_clock_gate("csi_ahb", "ahb", ccm(CCM_CGCR0), 18);
    clk[emi_ahb]        = imx_clock_gate("emi_ahb", "ahb", ccm(CCM_CGCR0), 19);
    clk[esai_ahb]       = imx_clock_gate("esai_ahb", "ahb", ccm(CCM_CGCR0), 20);
    clk[esdhc1_ahb]     = imx_clock_gate("esdhc1_ahb", "ahb", ccm(CCM_CGCR0), 21);
    clk[esdhc2_ahb]     = imx_clock_gate("esdhc2_ahb", "ahb", ccm(CCM_CGCR0), 22);
    clk[fec_ahb]        = imx_clock_gate("fec_ahb", "ahb", ccm(CCM_CGCR0), 23);
    clk[lcdc_ahb]       = imx_clock_gate("lcdc_ahb", "ahb", ccm(CCM_CGCR0), 24);
    clk[rtic_ahb]       = imx_clock_gate("rtic_ahb", "ahb", ccm(CCM_CGCR0), 25);
    clk[sdma_ahb]       = imx_clock_gate("sdma_ahb", "ahb", ccm(CCM_CGCR0), 26);
    clk[slcdc_ahb]      = imx_clock_gate("slcdc_ahb", "ahb", ccm(CCM_CGCR0), 27);
    clk[usbotg_ahb]     = imx_clock_gate("usbotg_ahb", "ahb", ccm(CCM_CGCR0), 28);
    /* CCM_CGCR0(29-31): reserved */
    /* CCM_CGCR1(0): reserved in datasheet, used as audmux in FSL kernel */
    clk[can1_ipg]       = imx_clock_gate("can1_ipg", "ipg", ccm(CCM_CGCR1), 2);
    clk[can2_ipg]       = imx_clock_gate("can2_ipg", "ipg", ccm(CCM_CGCR1), 3);
    clk[csi_ipg]        = imx_clock_gate("csi_ipg", "ipg", ccm(CCM_CGCR1), 4);
    clk[cspi1_ipg]      = imx_clock_gate("cspi1_ipg", "ipg", ccm(CCM_CGCR1), 5);
    clk[cspi2_ipg]      = imx_clock_gate("cspi2_ipg", "ipg", ccm(CCM_CGCR1), 6);
    clk[cspi3_ipg]      = imx_clock_gate("cspi3_ipg", "ipg", ccm(CCM_CGCR1), 7);
    clk[dryice_ipg]     = imx_clock_gate("dryice_ipg", "ipg", ccm(CCM_CGCR1), 8);
    clk[ect_ipg]        = imx_clock_gate("ect_ipg", "ipg", ccm(CCM_CGCR1), 9);
    clk[epit1_ipg]      = imx_clock_gate("epit1_ipg", "ipg", ccm(CCM_CGCR1), 10);
    clk[epit2_ipg]      = imx_clock_gate("epit2_ipg", "ipg", ccm(CCM_CGCR1), 11);
    /* CCM_CGCR1(12): reserved in datasheet, used as esai in FSL kernel */
    clk[esdhc1_ipg]     = imx_clock_gate("esdhc1_ipg", "ipg", ccm(CCM_CGCR1), 13);
    clk[esdhc2_ipg]     = imx_clock_gate("esdhc2_ipg", "ipg", ccm(CCM_CGCR1), 14);
    clk[fec_ipg]        = imx_clock_gate("fec_ipg", "ipg", ccm(CCM_CGCR1), 15);
    /* CCM_CGCR1(16): reserved in datasheet, used as gpio1 in FSL kernel */
    /* CCM_CGCR1(17): reserved in datasheet, used as gpio2 in FSL kernel */
    /* CCM_CGCR1(18): reserved in datasheet, used as gpio3 in FSL kernel */
    clk[gpt1_ipg]       = imx_clock_gate("gpt1_ipg", "ipg", ccm(CCM_CGCR1), 19);
    clk[gpt2_ipg]       = imx_clock_gate("gpt2_ipg", "ipg", ccm(CCM_CGCR1), 20);
    clk[gpt3_ipg]       = imx_clock_gate("gpt3_ipg", "ipg", ccm(CCM_CGCR1), 21);
    clk[gpt4_ipg]       = imx_clock_gate("gpt4_ipg", "ipg", ccm(CCM_CGCR1), 22);
    /* CCM_CGCR1(23): reserved in datasheet, used as i2c1 in FSL kernel */
    /* CCM_CGCR1(24): reserved in datasheet, used as i2c2 in FSL kernel */
    /* CCM_CGCR1(25): reserved in datasheet, used as i2c3 in FSL kernel */
    clk[iim_ipg]        = imx_clock_gate("iim_ipg", "ipg", ccm(CCM_CGCR1), 26);
    /* CCM_CGCR1(27): reserved in datasheet, used as iomuxc in FSL kernel */
    /* CCM_CGCR1(28): reserved in datasheet, used as kpp in FSL kernel */
    clk[kpp_ipg]        = imx_clock_gate("kpp_ipg", "ipg", ccm(CCM_CGCR1), 28);
    clk[lcdc_ipg]       = imx_clock_gate("lcdc_ipg", "ipg", ccm(CCM_CGCR1), 29);
    /* CCM_CGCR1(30): reserved in datasheet, used as owire in FSL kernel */
    clk[pwm1_ipg]       = imx_clock_gate("pwm1_ipg", "ipg", ccm(CCM_CGCR1), 31);
    clk[pwm2_ipg]       = imx_clock_gate("pwm2_ipg", "ipg", ccm(CCM_CGCR2), 0);
    clk[pwm3_ipg]       = imx_clock_gate("pwm3_ipg", "ipg", ccm(CCM_CGCR2), 1);
    clk[pwm4_ipg]       = imx_clock_gate("pwm4_ipg", "ipg", ccm(CCM_CGCR2), 2);
    clk[rngb_ipg]       = imx_clock_gate("rngb_ipg", "ipg", ccm(CCM_CGCR2), 3);
    /* CCM_CGCR2(4): reserved in datasheet, used as rtic in FSL kernel */
    clk[scc_ipg]        = imx_clock_gate("scc_ipg", "ipg", ccm(CCM_CGCR2), 5);
    clk[sdma_ipg]       = imx_clock_gate("sdma_ipg", "ipg", ccm(CCM_CGCR2), 6);
    clk[sim1_ipg]       = imx_clock_gate("sim1_ipg", "ipg", ccm(CCM_CGCR2), 7);
    clk[sim2_ipg]       = imx_clock_gate("sim2_ipg", "ipg", ccm(CCM_CGCR2), 8);
    clk[slcdc_ipg]      = imx_clock_gate("slcdc_ipg", "ipg", ccm(CCM_CGCR2), 9);
    clk[spba_ipg]       = imx_clock_gate("spba_ipg", "ipg", ccm(CCM_CGCR2), 10);
    clk[ssi1_ipg]       = imx_clock_gate("ssi1_ipg", "ipg", ccm(CCM_CGCR2), 11);
    clk[ssi2_ipg]       = imx_clock_gate("ssi2_ipg", "ipg", ccm(CCM_CGCR2), 12);
    clk[tsc_ipg]        = imx_clock_gate("tsc_ipg", "ipg", ccm(CCM_CGCR2), 13);
    clk[uart1_ipg]      = imx_clock_gate("uart1_ipg", "ipg", ccm(CCM_CGCR2), 14);
    clk[uart2_ipg]      = imx_clock_gate("uart2_ipg", "ipg", ccm(CCM_CGCR2), 15);
    clk[uart3_ipg]      = imx_clock_gate("uart3_ipg", "ipg", ccm(CCM_CGCR2), 16);
    clk[uart4_ipg]      = imx_clock_gate("uart4_ipg", "ipg", ccm(CCM_CGCR2), 17);
    clk[uart5_ipg]      = imx_clock_gate("uart5_ipg", "ipg", ccm(CCM_CGCR2), 18);
    /* CCM_CGCR2(19): reserved in datasheet, but used as wdt in FSL kernel */
    clk[wdt_ipg]        = imx_clock_gate("wdt_ipg", "ipg", ccm(CCM_CGCR2), 19);

    imx_check_clocks(clk, ARRAY_SIZE(clk));

    clock_prepare_enable(clk[emi_ahb]);

    /* Clock source for gpt must be derived from AHB */
    clock_set_parent(clk[per5_sel], clk[ahb]);

    /*
     * Let's initially set up CLKO parent as ipg, since this configuration
     * is used on some imx25 board designs to clock the audio codec.
     */
    clock_set_parent(clk[cko_sel], clk[ipg]);

    return 0;
}

#if 0
/**
 * @brief 板级旧路径下的 i.MX25 时钟初始化
 *
 * 处于零恒假预处理分支内，当前不参与编译：先 ioremap 出 16KB 的 CCM 空间，
 * 以 24 MHz 振荡器调用 __mx25_clocks_init，然后为 gpt、uart、usb、sdhc 等
 * 设备逐个注册时钟别名，最后初始化 GPT1 定时器。
 *
 * @return 恒为 0
 */
int __init mx25_clocks_init(void)
{
    void __iomem *ccm;

    ccm = ioremap(MX25_CRM_BASE_ADDR, SZ_16K);

    __mx25_clocks_init(24000000, ccm);

    clock_register_clockdev(clk[gpt1_ipg], "ipg", "imx-gpt.0");
    clock_register_clockdev(clk[gpt_ipg_per], "per", "imx-gpt.0");
    /* i.mx25 has the i.mx21 type uart */
    clock_register_clockdev(clk[uart1_ipg], "ipg", "imx21-uart.0");
    clock_register_clockdev(clk[uart_ipg_per], "per", "imx21-uart.0");
    clock_register_clockdev(clk[uart2_ipg], "ipg", "imx21-uart.1");
    clock_register_clockdev(clk[uart_ipg_per], "per", "imx21-uart.1");
    clock_register_clockdev(clk[uart3_ipg], "ipg", "imx21-uart.2");
    clock_register_clockdev(clk[uart_ipg_per], "per", "imx21-uart.2");
    clock_register_clockdev(clk[uart4_ipg], "ipg", "imx21-uart.3");
    clock_register_clockdev(clk[uart_ipg_per], "per", "imx21-uart.3");
    clock_register_clockdev(clk[uart5_ipg], "ipg", "imx21-uart.4");
    clock_register_clockdev(clk[uart_ipg_per], "per", "imx21-uart.4");
    clock_register_clockdev(clk[ipg], "ipg", "mxc-ehci.0");
    clock_register_clockdev(clk[usbotg_ahb], "ahb", "mxc-ehci.0");
    clock_register_clockdev(clk[usb_div], "per", "mxc-ehci.0");
    clock_register_clockdev(clk[ipg], "ipg", "mxc-ehci.1");
    clock_register_clockdev(clk[usbotg_ahb], "ahb", "mxc-ehci.1");
    clock_register_clockdev(clk[usb_div], "per", "mxc-ehci.1");
    clock_register_clockdev(clk[ipg], "ipg", "mxc-ehci.2");
    clock_register_clockdev(clk[usbotg_ahb], "ahb", "mxc-ehci.2");
    clock_register_clockdev(clk[usb_div], "per", "mxc-ehci.2");
    clock_register_clockdev(clk[ipg], "ipg", "imx-udc-mx27");
    clock_register_clockdev(clk[usbotg_ahb], "ahb", "imx-udc-mx27");
    clock_register_clockdev(clk[usb_div], "per", "imx-udc-mx27");
    clock_register_clockdev(clk[nfc_ipg_per], NULL, "imx25-nand.0");
    /* i.mx25 has the i.mx35 type cspi */
    clock_register_clockdev(clk[cspi1_ipg], NULL, "imx35-cspi.0");
    clock_register_clockdev(clk[cspi2_ipg], NULL, "imx35-cspi.1");
    clock_register_clockdev(clk[cspi3_ipg], NULL, "imx35-cspi.2");
    clock_register_clockdev(clk[kpp_ipg], NULL, "imx-keypad");
    clock_register_clockdev(clk[tsc_ipg], NULL, "mx25-adc");
    clock_register_clockdev(clk[i2c_ipg_per], NULL, "imx21-i2c.0");
    clock_register_clockdev(clk[i2c_ipg_per], NULL, "imx21-i2c.1");
    clock_register_clockdev(clk[i2c_ipg_per], NULL, "imx21-i2c.2");
    clock_register_clockdev(clk[fec_ipg], "ipg", "imx25-fec.0");
    clock_register_clockdev(clk[fec_ahb], "ahb", "imx25-fec.0");
    clock_register_clockdev(clk[dryice_ipg], NULL, "imxdi_rtc.0");
    clock_register_clockdev(clk[lcdc_ipg_per], "per", "imx21-fb.0");
    clock_register_clockdev(clk[lcdc_ipg], "ipg", "imx21-fb.0");
    clock_register_clockdev(clk[lcdc_ahb], "ahb", "imx21-fb.0");
    clock_register_clockdev(clk[wdt_ipg], NULL, "imx2-wdt.0");
    clock_register_clockdev(clk[ssi1_ipg], NULL, "imx-ssi.0");
    clock_register_clockdev(clk[ssi2_ipg], NULL, "imx-ssi.1");
    clock_register_clockdev(clk[esdhc1_ipg_per], "per", "sdhci-esdhc-imx25.0");
    clock_register_clockdev(clk[esdhc1_ipg], "ipg", "sdhci-esdhc-imx25.0");
    clock_register_clockdev(clk[esdhc1_ahb], "ahb", "sdhci-esdhc-imx25.0");
    clock_register_clockdev(clk[esdhc2_ipg_per], "per", "sdhci-esdhc-imx25.1");
    clock_register_clockdev(clk[esdhc2_ipg], "ipg", "sdhci-esdhc-imx25.1");
    clock_register_clockdev(clk[esdhc2_ahb], "ahb", "sdhci-esdhc-imx25.1");
    clock_register_clockdev(clk[csi_ipg_per], "per", "imx25-camera.0");
    clock_register_clockdev(clk[csi_ipg], "ipg", "imx25-camera.0");
    clock_register_clockdev(clk[csi_ahb], "ahb", "imx25-camera.0");
    clock_register_clockdev(clk[dummy], "audmux", NULL);
    clock_register_clockdev(clk[can1_ipg], NULL, "flexcan.0");
    clock_register_clockdev(clk[can2_ipg], NULL, "flexcan.1");
    /* i.mx25 has the i.mx35 type sdma */
    clock_register_clockdev(clk[sdma_ipg], "ipg", "imx35-sdma");
    clock_register_clockdev(clk[sdma_ahb], "ahb", "imx35-sdma");
    clock_register_clockdev(clk[iim_ipg], "iim", NULL);

    mxc_timer_init(MX25_IO_ADDRESS(MX25_GPT1_BASE_ADDR), MX25_INT_GPT1);

    return 0;
}
#endif

/**
 * @brief 设备树上初始化 i.MX25 时钟
 *
 * 振荡器频率固定取 24 MHz，解析设备树频率的那段代码位于零恒假预处理分支，
 * 当前不生效。随后通过 vmm_device_tree_request_regmap 映射 CCM 寄存器，失败
 * 时打印错误并直接返回，成功则调用 __mx25_clocks_init 注册全部时钟。最后把
 * clk 数组与长度填入 clock_data，用 of_clock_add_provider 注册单表时钟提供者，
 * 供其他设备按索引取时钟。
 *
 * @param[in] np 时钟控制器对应的设备树节点
 */
static void __init mx25_clocks_init_dt(struct device_node *np)
{
#if 0
    struct device_node *refnp;
#endif
    uint64_t osc_rate = 24000000;
#if 0
    void __iomem *ccm;
#else
    virtual_addr_t ccm;
#endif

#if 0
    /* retrieve the freqency of fixed clocks from device tree */
    for_each_compatible_node(refnp, NULL, "fixed-clock") {
        uint32_t rate;

        if (of_property_read_u32(refnp, "clock-frequency", &rate))
            continue;

        if (of_device_is_compatible(refnp, "fsl,imx-osc"))
            osc_rate = rate;
    }
#endif

#if 0
    ccm = of_iomap(np, 0);
#else

    if (vmm_device_tree_request_regmap(np, &ccm, 0, "i.MX25 CCM") != VMM_OK) {
        vmm_printf("Failed to map CCM registers\n");
        return;
    }

#endif
    __mx25_clocks_init(osc_rate, (void __iomem *)ccm);

    clock_data.clks      = clk;
    clock_data.clock_num = ARRAY_SIZE(clk);
    of_clock_add_provider(np, of_clock_src_onecell_get, &clock_data);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










CLK_OF_DECLARE(imx25_ccm, "fsl,imx25-ccm", mx25_clocks_init_dt);
