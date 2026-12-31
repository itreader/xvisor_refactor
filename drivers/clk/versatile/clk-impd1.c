/**
 * @file drivers/clk/versatile/clk-impd1.c
 * @brief 中文简要说明
 */
/*
 * Clock driver for the ARM Integrator/IM-PD1 board
 * Copyright (C) 2012-2013 Linus Walleij
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

/**
 * @file clk-impd1.c
 * @brief ARM Integrator/IM-PD1 逻辑模块的时钟树
 *
 * 每个逻辑模块有两个 ICST525 VCO，并派生固定分频的 UART、SPI、智能卡
 * 与 MMC 时钟，注册后挂到 clkdev 供平台设备查找。
 */

#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/platform_data/clk-integrator.h>

#include "clk-icst.h"

#define IMPD1_OSC1 0x00
#define IMPD1_OSC2 0x04
#define IMPD1_LOCK 0x08

/**
 * @struct impd1_clock
 * @brief 一个 IM-PD1 逻辑模块的时钟与查找表
 *
 * 名称字符串由本驱动分配并在退出时释放；时钟句柄由时钟框架与 clkdev
 * 持有。
 *
 * - vco1name：VCO1 时钟名
 * - vco1clk：VCO1 时钟句柄
 * - vco2name：VCO2 时钟名
 * - vco2clk：VCO2 时钟句柄
 * - mmciclk：MMC 使用的 VCO2 句柄
 * - uartname：UART 时钟名
 * - uartclk：UART 时钟句柄
 * - spiname：SPI 时钟名
 * - spiclk：SPI 时钟句柄
 * - scname：智能卡时钟名
 * - scclk：智能卡时钟句柄
 * - clks：注册到 clkdev 的六个查找项
 */
struct impd1_clock {
    char                *vco1name;
    struct clk          *vco1clk;
    char                *vco2name;
    struct clk          *vco2clk;
    struct clk          *mmciclk;
    char                *uartname;
    struct clk          *uartclk;
    char                *spiname;
    struct clk          *spiclk;
    char                *scname;
    struct clk          *scclk;
    struct clock_lookup *clks[6];
};

/* One entry for each connected IM-PD1 LM */
/**
 * @brief 每个逻辑模块 ID 对应的时钟状态
 */
static struct impd1_clock impd1_clocks[4];

/*
 * There are two VCO's on the IM-PD1
 */

/**
 * @brief VCO1 的 ICST525 参数表，参考频率 24MHz
 */
static const struct icst_params impd1_vco1_params = {
    .ref     = 24000000, /* 24 MHz */
    .vco_max = ICST525_VCO_MAX_3V,
    .vco_min = ICST525_VCO_MIN,
    .vd_min  = 12,
    .vd_max  = 519,
    .rd_min  = 3,
    .rd_max  = 120,
    .s2div   = icst525_s2div,
    .idx2s   = icst525_idx2s,
};

/**
 * @brief VCO1 的描述：参数表与 OSC1/LOCK 寄存器偏移
 */
static const struct clock_icst_desc impd1_icst1_desc = {
    .params      = &impd1_vco1_params,
    .vco_offset  = IMPD1_OSC1,
    .lock_offset = IMPD1_LOCK,
};

/**
 * @brief VCO2 的 ICST525 参数表，参考频率 24MHz
 */
static const struct icst_params impd1_vco2_params = {
    .ref     = 24000000, /* 24 MHz */
    .vco_max = ICST525_VCO_MAX_3V,
    .vco_min = ICST525_VCO_MIN,
    .vd_min  = 12,
    .vd_max  = 519,
    .rd_min  = 3,
    .rd_max  = 120,
    .s2div   = icst525_s2div,
    .idx2s   = icst525_idx2s,
};

/**
 * @brief VCO2 的描述：参数表与 OSC2/LOCK 寄存器偏移
 */
static const struct clock_icst_desc impd1_icst2_desc = {
    .params      = &impd1_vco2_params,
    .vco_offset  = IMPD1_OSC2,
    .lock_offset = IMPD1_LOCK,
};

/**
 * @brief 为一个逻辑模块建立完整时钟树
 *
 * @details 按 ID 取得模块状态，依次创建 VCO1、VCO2 以及由 VCO2 派生的
 *          UART（1/4）、SPI（1/64）、智能卡（1/4）固定分频时钟，把六个
 *          查找项加入 clkdev 表。名称缓冲由本函数分配，长度为 32 字节。
 *
 * @param[in] base 逻辑模块寄存器基址
 * @param[in] id   逻辑模块编号，只允许 0..3
 *
 * @note 任一次名称分配失败都会立即返回，此前已注册的时钟与已分配的
 *       名称不会回收；icst_clock_register 与 clkdev_alloc 的返回值也未
 *       检查。属代码现状，本批仅登记不改。
 */
void integrator_impd1_clock_init(void __iomem *base, uint32_t id)
{
    struct impd1_clock *imc;
    struct clk         *clk;
    int                 i;

    if (id > 3) {
        pr_crit("no more than 4 LMs can be attached\n");
        return;
    }

    imc = &impd1_clocks[id];

#if 0
    imc->vco1name = kasprintf(GFP_KERNEL, "lm%x-vco1", id);
#else
    imc->vco1name = vmm_zalloc(32);

    if (!imc->vco1name) {
        return;
    }

    vmm_snprintf(imc->vco1name, 32, "lm%x-vco1", id);
#endif
    clk          = icst_clock_register(NULL, &impd1_icst1_desc, imc->vco1name, NULL, base);
    imc->vco1clk = clk;
    imc->clks[0] = clkdev_alloc(clk, NULL, "lm%x:01000", id);

    /* VCO2 is also called "CLK2" */
#if 0
    imc->vco2name = kasprintf(GFP_KERNEL, "lm%x-vco2", id);
#else
    imc->vco2name = vmm_zalloc(32);

    if (!imc->vco2name) {
        return;
    }

    vmm_snprintf(imc->vco2name, 32, "lm%x-vco2", id);
#endif
    clk          = icst_clock_register(NULL, &impd1_icst2_desc, imc->vco2name, NULL, base);
    imc->vco2clk = clk;

    /* MMCI uses CLK2 right off */
    imc->clks[1] = clkdev_alloc(clk, NULL, "lm%x:00700", id);

    /* UART reference clock divides CLK2 by a fixed factor 4 */
#if 0
    imc->uartname = kasprintf(GFP_KERNEL, "lm%x-uartclk", id);
#else
    imc->uartname = vmm_zalloc(32);

    if (!imc->uartname) {
        return;
    }

    vmm_snprintf(imc->uartname, 32, "lm%x-uartclk", id);
#endif
    clk          = clock_register_fixed_factor(NULL, imc->uartname, imc->vco2name, CLK_IGNORE_UNUSED, 1, 4);
    imc->uartclk = clk;
    imc->clks[2] = clkdev_alloc(clk, NULL, "lm%x:00100", id);
    imc->clks[3] = clkdev_alloc(clk, NULL, "lm%x:00200", id);

    /* SPI PL022 clock divides CLK2 by a fixed factor 64 */
#if 0
    imc->spiname = kasprintf(GFP_KERNEL, "lm%x-spiclk", id);
#else
    imc->spiname = vmm_zalloc(32);

    if (!imc->spiname) {
        return;
    }

    vmm_snprintf(imc->spiname, 32, "lm%x-spiclk", id);
#endif
    clk          = clock_register_fixed_factor(NULL, imc->spiname, imc->vco2name, CLK_IGNORE_UNUSED, 1, 64);
    imc->clks[4] = clkdev_alloc(clk, NULL, "lm%x:00300", id);

    /* Smart Card clock divides CLK2 by a fixed factor 4 */
#if 0
    imc->scname = kasprintf(GFP_KERNEL, "lm%x-scclk", id);
#else
    imc->scname = vmm_zalloc(32);

    if (!imc->scname) {
        return;
    }

    vmm_snprintf(imc->scname, 32, "lm%x-scclk", id);
#endif
    clk          = clock_register_fixed_factor(NULL, imc->scname, imc->vco2name, CLK_IGNORE_UNUSED, 1, 4);
    imc->scclk   = clk;
    imc->clks[5] = clkdev_alloc(clk, NULL, "lm%x:00600", id);

    for (i = 0; i < ARRAY_SIZE(imc->clks); i++) {
        clkdev_add(imc->clks[i]);
    }
}

/**
 * @brief 拆除一个逻辑模块的时钟树
 *
 * @details 逐个 drop clkdev 查找项，注销 UART、SPI 与两个 VCO 时钟，
 *          最后释放全部名称缓冲。编号越界时直接返回。
 *
 * @param[in] id 逻辑模块编号
 *
 * @note 智能卡时钟 scclk 只被 clkdev_drop，没有 clock_unregister；名称
 *       释放后全局状态中的指针也未清空。属代码现状，本批仅登记不改。
 */
void integrator_impd1_clock_exit(uint32_t id)
{
    int                 i;
    struct impd1_clock *imc;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (id > 3) {
        return;
    }

    imc = &impd1_clocks[id];

    for (i = 0; i < ARRAY_SIZE(imc->clks); i++) {
        clkdev_drop(imc->clks[i]);
    }

    clock_unregister(imc->spiclk);
    clock_unregister(imc->uartclk);
    clock_unregister(imc->vco2clk);
    clock_unregister(imc->vco1clk);
    kfree(imc->scname);
    kfree(imc->spiname);
    kfree(imc->uartname);
    kfree(imc->vco2name);
    kfree(imc->vco1name);
}
