/**
 * @file drivers/clk/versatile/clk-integrator.c
 * @brief 中文简要说明
 */
/*
 * Clock driver for the ARM Integrator/AP and Integrator/CP boards
 * Copyright (C) 2012 Linus Walleij
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

/**
 * @file clk-integrator.c
 * @brief ARM Integrator/AP 与 Integrator/CP 的 auxosc 时钟驱动
 *
 * 通过设备树节点注册核心模块上的 ICST525 VCO，并按需把核心模块寄存器
 * 块映射一次后缓存。
 */

#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/err.h>
#include <linux/of.h>
#include <linux/of_address.h>

#include "clk-icst.h"

#define INTEGRATOR_HDR_LOCK_OFFSET 0x14

/* Base offset for the core module */
/*
 * 核心模块寄存器基址，首次注册 auxosc 时映射，之后所有节点复用。
 */
static void __iomem *cm_base;

/*
 * CP 板 auxosc 的 ICST525 参数表：未填 ref，运行时由父时钟频率更新。
 */
static const struct icst_params cp_auxosc_params = {
    .vco_max = ICST525_VCO_MAX_5V,
    .vco_min = ICST525_VCO_MIN,
    .vd_min  = 8,
    .vd_max  = 263,
    .rd_min  = 3,
    .rd_max  = 65,
    .s2div   = icst525_s2div,
    .idx2s   = icst525_idx2s,
};

/*
 * 核心模块 auxosc 的描述：参数表与 OSC/LOCK 寄存器偏移。
 */
static const struct clock_icst_desc __initdata cm_auxosc_desc = {
    .params      = &cp_auxosc_params,
    .vco_offset  = 0x1c,
    .lock_offset = INTEGRATOR_HDR_LOCK_OFFSET,
};

/**
 * @brief 为 Integrator 核心模块的 auxosc 节点注册 ICST 时钟
 *
 * @details 首次调用时取父节点并映射其寄存器块，地址缓存到全局 cm_base；
 *          随后取第一个父时钟名并注册 VCO 时钟，成功则把节点登记为
 *          onecell 时钟提供者。
 *
 * @param[in] np auxosc 设备树节点
 *
 * @note 映射寄存器前判断的是 np 而不是 of_get_parent 的结果，父节点为空时
 *       不会被拦截；父时钟名与注册失败也没有日志。映射失败前已缓存的
 *       cm_base 不会重试成功。属代码现状，本批仅登记不改。
 */
static void __init of_integrator_cm_osc_setup(struct device_node *np)
{
    struct clk                   *clk        = ERR_PTR(-EINVAL);
    const char                   *clock_name = np->name;
    const struct clock_icst_desc *desc       = &cm_auxosc_desc;
    const char                   *parent_name;

    if (!cm_base) {
        /* Remap the core module base if not done yet */
        struct device_node *parent;

        parent = of_get_parent(np);

        if (!np) {
            pr_err("no parent on core module clock\n");
            return;
        }

        cm_base = of_iomap(parent, 0);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!cm_base) {
            pr_err("could not remap core module base\n");
            return;
        }
    }

    parent_name = of_clock_get_parent_name(np, 0);
    clk         = icst_clock_register(NULL, desc, clock_name, parent_name, cm_base);

    if (!IS_ERR(clk)) {
        of_clock_add_provider(np, of_clock_src_simple_get, clk);
    }
}

CLK_OF_DECLARE(integrator_cm_auxosc_clock, "arm,integrator-cm-auxosc", of_integrator_cm_osc_setup);
