/**
 * @file drivers/clk/versatile/clk-vexpress-osc.c
 * @brief 中文简要说明
 */
/*
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * Copyright (C) 2012 ARM Limited
 */

/**
 * @file clk-vexpress-osc.c
 * @brief Versatile Express 可配置振荡器时钟驱动
 *
 * 通过 vexpress-config 总线读写振荡器频率寄存器，并按 freq-range 属性
 * 限制可用频率范围。
 */

#define pr_fmt(fmt) "vexpress-osc: " fmt

#include <linux/clk-provider.h>
#include <linux/clkdev.h>
#include <linux/err.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/vexpress.h>

/**
 * @struct vexpress_osc
 * @brief 一个可配置振荡器的上下文
 *
 * - func：vexpress-config 总线上的功能句柄
 * - hw：通用时钟硬件描述
 * - rate_min：允许的最小频率，0 表示不限制
 * - rate_max：允许的最大频率，0 表示不限制
 */
struct vexpress_osc {
    struct vexpress_config_func *func;
    struct clock_hw              hw;
    uint64_t                     rate_min;
    uint64_t                     rate_max;
};

/**
 * @brief 由 clock_hw 成员地址反查 vexpress_osc 容器
 */
#define to_vexpress_osc(osc) container_of(osc, struct vexpress_osc, hw)

/**
 * @brief 从振荡器配置寄存器读回当前频率
 *
 * @details 以偏移 0 读取 32 位频率值；读取失败不会被检查，rate 保持
 *          调用前的值。
 *
 * @param[in] hw          时钟硬件描述
 * @param[in] parent_rate 父时钟频率，本实现未使用
 * @return 读到的频率（Hz）
 */
static uint64_t vexpress_osc_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct vexpress_osc *osc = to_vexpress_osc(hw);
    uint32_t             rate;

    vexpress_config_read(osc->func, 0, &rate);

    return rate;
}

/**
 * @brief 把目标频率夹到振荡器允许的范围内
 *
 * @details rate_min/rate_max 非 0 时分别作为下、上界；越界会触发 WARN 并
 *          改为边界值。
 *
 * @param[in] hw          时钟硬件描述
 * @param[in] rate        目标频率
 * @param[in] parent_rate 父时钟频率，本实现未使用
 * @return 夹紧后的频率
 */
static long vexpress_osc_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *parent_rate)
{
    struct vexpress_osc *osc = to_vexpress_osc(hw);

    if (WARN_ON(osc->rate_min && rate < osc->rate_min)) {
        rate = osc->rate_min;
    }

    if (WARN_ON(osc->rate_max && rate > osc->rate_max)) {
        rate = osc->rate_max;
    }

    return rate;
}

/**
 * @brief 把新频率写入振荡器配置寄存器
 *
 * @param[in] hw          时钟硬件描述
 * @param[in] rate        目标频率（Hz）
 * @param[in] parent_rate 父时钟频率，本实现未使用
 * @return 配置写入的返回值，0 表示成功
 */
static int vexpress_osc_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct vexpress_osc *osc = to_vexpress_osc(hw);

    return vexpress_config_write(osc->func, 0, rate);
}

/**
 * @brief 可配置振荡器的操作集
 */
static struct clock_ops vexpress_osc_ops = {
    .recalc_rate = vexpress_osc_recalc_rate,
    .round_rate  = vexpress_osc_round_rate,
    .set_rate    = vexpress_osc_set_rate,
};

/**
 * @brief 按平台设备创建并注册振荡器时钟
 *
 * @details 分配上下文并取得设备对应的 config 功能句柄，然后以设备名作为
 *          时钟名注册为根时钟。名称在注册时被复制，设备对象无需常驻。
 *
 * @param[in] dev 平台设备
 * @return 注册成功的时钟句柄；分配或取句柄失败时返回 NULL
 *
 * @note 时钟注册失败时没有释放 osc，也没有归还 config 功能句柄。
 *       属代码现状，本批仅登记不改。
 */
struct clk *__init vexpress_osc_setup(struct device *dev)
{
    struct clock_init_data init;
    struct vexpress_osc   *osc = kzalloc(sizeof(*osc), GFP_KERNEL);

    if (!osc) {
        return NULL;
    }

    osc->func = vexpress_config_func_get_by_dev(dev);

    if (!osc->func) {
        kfree(osc);
        return NULL;
    }

    init.name        = dev_name(dev);
    init.ops         = &vexpress_osc_ops;
    init.flags       = CLK_IS_ROOT;
    init.num_parents = 0;
    osc->hw.init     = &init;

    return clock_register(NULL, &osc->hw);
}

/**
 * @brief 按设备树节点创建并注册振荡器时钟
 *
 * @details 分配上下文，取 config 功能句柄，解析 freq-range 属性得到频率
 *          上下界，用 clock-output-names 或节点名注册根时钟，最后把节点
 *          登记为 onecell 时钟提供者。
 *
 * @param[in] node 振荡器设备树节点
 *
 * @note 上下文分配失败时直接跳转到错误处理，而错误处理会解引用 osc，
 *       存在空指针访问；成功路径也没有归还 config 功能句柄。
 *       属代码现状，本批仅登记不改。
 */
void __init vexpress_osc_of_setup(struct device_node *node)
{
    struct clock_init_data init;
    struct vexpress_osc   *osc;
    struct clk            *clk;
    uint32_t               range[2];

    osc = kzalloc(sizeof(*osc), GFP_KERNEL);

    if (!osc) {
        goto error;
    }

    osc->func = vexpress_config_func_get_by_node(node);

    if (!osc->func) {
#if 0
        pr_err("Failed to obtain config func for node '%s'!\n",
               node->full_name);
#else
        pr_err("Failed to obtain config func for node '%s'!\n", node->name);
#endif
        goto error;
    }

    if (of_property_read_u32_array(node, "freq-range", range, ARRAY_SIZE(range)) == 0) {
        osc->rate_min = range[0];
        osc->rate_max = range[1];
    }

    of_property_read_string(node, "clock-output-names", &init.name);

    if (!init.name)
#if 0
        init.name = node->full_name;

#else
        init.name = node->name;
#endif

    init.ops         = &vexpress_osc_ops;
    init.flags       = CLK_IS_ROOT;
    init.num_parents = 0;

    osc->hw.init     = &init;

    clk              = clock_register(NULL, &osc->hw);

    if (IS_ERR(clk)) {
        pr_err("Failed to register clock '%s'!\n", init.name);
        goto error;
    }

    of_clock_add_provider(node, of_clock_src_simple_get, clk);

    pr_debug("Registered clock '%s'\n", init.name);

    return;

error:

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (osc->func) {
        vexpress_config_func_put(osc->func);
    }

    kfree(osc);
}

CLK_OF_DECLARE(vexpress_soc, "arm,vexpress-osc", vexpress_osc_of_setup);
