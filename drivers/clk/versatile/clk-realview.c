/**
 * @file drivers/clk/versatile/clk-realview.c
 * @brief 中文简要说明
 */
/*
 * Clock driver for the ARM RealView boards
 * Copyright (C) 2012 Linus Walleij
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/err.h>
#include <linux/io.h>

#if 0
#include <mach/hardware.h>
#include <mach/platform.h>
#else
#define REALVIEW_SYS_OSC0_OFFSET 0x0C
#define REALVIEW_SYS_OSC4_OFFSET 0x1C /* OSC1 for RealView/AB */
#define REALVIEW_SYS_LOCK_OFFSET 0x20
#endif

#include "clk-icst.h"

/*
 * Implementation of the ARM RealView clock trees.
 */

/*
 * RealView OSC0/OSC4 共用的 ICST307 参数表，参考频率 24MHz。
 */
static const struct icst_params realview_oscvco_params = {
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
 * OSC0 描述：PB1176 使用，偏移 0x0C。
 */
static const struct clock_icst_desc __initdata realview_osc0_desc = {
    .params      = &realview_oscvco_params,
    .vco_offset  = REALVIEW_SYS_OSC0_OFFSET,
    .lock_offset = REALVIEW_SYS_LOCK_OFFSET,
};

/*
 * OSC4 描述：其余 RealView 板使用，偏移 0x1C。
 */
static const struct clock_icst_desc __initdata realview_osc4_desc = {
    .params      = &realview_oscvco_params,
    .vco_offset  = REALVIEW_SYS_OSC4_OFFSET,
    .lock_offset = REALVIEW_SYS_LOCK_OFFSET,
};

/**
 * @brief 建立 RealView 开发板的时钟树
 *
 * @details 注册 dummy APB 时钟、24MHz 与 1MHz 固定时钟，并为 UART、KMI、
 *          MMC、SSP、LCD 等设备登记别名；随后按板型选择 OSC0 或 OSC4
 *          寄存器偏移注册 ICST VCO 时钟，再给两个 LCD 控制器登记时钟。
 *
 * @param[in] sysbase   系统控制器寄存器基址
 * @param[in] is_pb1176 为真表示 PB1176 板，UART3/4 位于 dev 芯片而不是 FPGA
 *
 * @note 所有注册调用的返回值都没有检查，失败时错误指针仍会传给后续
 *       的 clock_register_clockdev。属代码现状，本批仅登记不改。
 */
void __init realview_clock_init(void __iomem *sysbase, bool is_pb1176)
{
    struct clk *clk;

    /* APB clock dummy */
    clk = clock_register_fixed_rate(NULL, "apb_pclk", NULL, CLK_IS_ROOT, 0);
    clock_register_clockdev(clk, "apb_pclk", NULL);

    /* 24 MHz clock */
    clk = clock_register_fixed_rate(NULL, "clk24mhz", NULL, CLK_IS_ROOT, 24000000);
    clock_register_clockdev(clk, NULL, "dev:uart0");
    clock_register_clockdev(clk, NULL, "dev:uart1");
    clock_register_clockdev(clk, NULL, "dev:uart2");
    clock_register_clockdev(clk, NULL, "fpga:kmi0");
    clock_register_clockdev(clk, NULL, "fpga:kmi1");
    clock_register_clockdev(clk, NULL, "fpga:mmc0");
    clock_register_clockdev(clk, NULL, "dev:ssp0");

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (is_pb1176) {
        /*
         * UART3 is on the dev chip in PB1176
         * UART4 only exists in PB1176
         */
        clock_register_clockdev(clk, NULL, "dev:uart3");
        clock_register_clockdev(clk, NULL, "dev:uart4");
    } else {
        clock_register_clockdev(clk, NULL, "fpga:uart3");
    }

#if 1 /* FIXME: */
    /* Dummy clocks to force match with device tree node names */
    clock_register_clockdev(clk, NULL, "kmi0");
    clock_register_clockdev(clk, NULL, "kmi1");
#endif

    /* 1 MHz clock */
    clk = clock_register_fixed_rate(NULL, "clk1mhz", NULL, CLK_IS_ROOT, 1000000);
    clock_register_clockdev(clk, NULL, "sp804");

    /* ICST VCO clock */
    if (is_pb1176) {
        clk = icst_clock_register(NULL, &realview_osc0_desc, "osc0", NULL, sysbase);
    } else {
        clk = icst_clock_register(NULL, &realview_osc4_desc, "osc4", NULL, sysbase);
    }

    clock_register_clockdev(clk, NULL, "dev:clcd");
    clock_register_clockdev(clk, NULL, "issp:clcd");

#if 1 /* FIXME: */
    /* Dummy clocks to force match with device tree node names */
    clock_register_clockdev(clk, NULL, "clcd");
#endif
}
