/**
 * @file drivers/clk/clk-fixed-rate.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2010-2011 Canonical Ltd <jeremy.kerr@canonical.com>
 * Copyright (C) 2011-2012 Mike Turquette, Linaro Ltd <mturquette@linaro.org>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Fixed rate clock implementation
 */

/**
 * @file clk-fixed-rate.c
 * @brief 固定频率时钟（fixed-rate）的实现
 *
 * @details 本文件实现输出频率在注册时就定死、运行期既不能调频也不能门控的时钟，
 *          典型来源是晶振或外部固定时钟源。两个回调只是把结构体里存的固定频率
 *          与固定精度原样返回，父频率与父精度参数都不参与计算。注册接口有两组：
 *          带 accuracy 的一组会同时记录频率精度，不带的那组把精度置 0；
 *          另外每组都提供返回时钟句柄与返回硬件描述两种形式。
 *          带 CONFIG_OF 时还提供 "fixed-clock" 设备树节点的解析入口。
 *          本文件是 Linux drivers/clk/clk-fixed-rate.c 的改编副本。
 */
#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

/*
 * DOC: basic fixed-rate clock that cannot gate
 *
 * Traits of this clock:
 * prepare - clock_(un)prepare only ensures parents are prepared
 * enable - clock_enable only ensures parents are enabled
 * rate - rate is always a fixed value.  No clock_set_rate support
 * parent - fixed parent.  No clock_set_parent support
 */

/**
 * @brief 返回注册时记录的固定频率
 *
 * @details 直接把 clock_fixed_rate 里的 fixed_rate 字段返回，不读任何寄存器，
 *          也不看父频率，因此无论时钟树上层怎么变化，结果都恒定。
 *
 * @param[in] hw 时钟硬件描述，内部经 to_clock_fixed_rate 取出上下文
 * @param[in] parent_rate 父时钟频率，本函数不使用
 * @return 注册时给定的固定频率
 */
static uint64_t clock_fixed_rate_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    return to_clock_fixed_rate(hw)->fixed_rate;
}

/**
 * @brief 返回注册时记录的固定频率精度
 *
 * @details 与 recalc_rate 对称，只把 fixed_accuracy 字段原样返回；父精度参数
 *          不参与计算，未通过 with_accuracy 接口注册时该字段为 0。
 *
 * @param[in] hw 时钟硬件描述
 * @param[in] parent_accuracy 父时钟精度，本函数不使用
 * @return 注册时给定的固定精度，未指定时为 0
 */
static uint64_t clock_fixed_rate_recalc_accuracy(struct clock_hw *hw, uint64_t parent_accuracy)
{
    return to_clock_fixed_rate(hw)->fixed_accuracy;
}

/**
 * @brief 固定频率时钟的操作集
 *
 * @details 只包含 recalc_rate 与 recalc_accuracy 两个回调；没有 set_rate，
 *          也没有 enable/disable，框架不会尝试改写硬件。
 */
const struct clock_ops clock_fixed_rate_ops = {
    .recalc_rate     = clock_fixed_rate_recalc_rate,
    .recalc_accuracy = clock_fixed_rate_recalc_accuracy,
};
EXPORT_SYMBOL_GPL(clock_fixed_rate_ops);

/**
 * @brief 分配并注册一个固定频率时钟，同时记录频率精度
 *
 * @details 用 kzalloc 分配并清零 clock_fixed_rate，填好名称、ops、
 *          与 CLK_IS_BASIC 相或后的标志以及父时钟名数组（无父时钟时个数为 0），
 *          再把固定频率与固定精度写进结构体。随后调用 clock_hw_register；
 *          失败时释放刚分配的结构并返回错误指针，成功则返回内嵌的 clock_hw。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志，会与 CLK_IS_BASIC 相或
 * @param[in] fixed_rate 固定的输出频率
 * @param[in] fixed_accuracy 固定的频率精度
 * @return 成功返回时钟硬件描述指针；分配或注册失败返回 ERR_PTR 编码的错误指针
 *
 * @note init 是栈上的局部 clock_init_data，其地址被存进 fixed->hw.init，函数
 *       返回后该指针悬空，只因注册路径在返回前已同步读完 init 才没有立刻出错。
 *       属代码现状，本批仅登记不改。
 */
struct clock_hw *clock_hw_register_fixed_rate_with_accuracy(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, uint64_t fixed_rate, uint64_t fixed_accuracy)
{
    struct clock_fixed_rate *fixed;
    struct clock_hw         *hw;
    struct clock_init_data   init;
    int                      ret;

    /* allocate fixed-rate clock */
    fixed = kzalloc(sizeof(*fixed), GFP_KERNEL);

    if (!fixed) {
        return ERR_PTR(-ENOMEM);
    }

    init.name             = name;
    init.ops              = &clock_fixed_rate_ops;
    init.flags            = flags | CLK_IS_BASIC;
    init.parent_names     = (parent_name ? &parent_name : NULL);
    init.num_parents      = (parent_name ? 1 : 0);

    /* struct clock_fixed_rate assignments */
    fixed->fixed_rate     = fixed_rate;
    fixed->fixed_accuracy = fixed_accuracy;
    fixed->hw.init        = &init;

    /* register the clock */
    hw                    = &fixed->hw;
    ret                   = clock_hw_register(dev, hw);

    if (ret) {
        kfree(fixed);
        hw = ERR_PTR(ret);
    }

    return hw;
}

EXPORT_SYMBOL_GPL(clock_hw_register_fixed_rate_with_accuracy);

/**
 * @brief 注册带精度的固定频率时钟并返回时钟句柄
 *
 * @details 转调 clock_hw_register_fixed_rate_with_accuracy；失败时把硬件层的
 *          错误指针转换成 struct clk 的错误指针返回，成功则返回内嵌的 clk 句柄。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志
 * @param[in] fixed_rate 固定的输出频率
 * @param[in] fixed_accuracy 固定的频率精度
 * @return 成功返回时钟句柄；失败返回 ERR_PTR 编码的错误指针
 */
struct clk *clock_register_fixed_rate_with_accuracy(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, uint64_t fixed_rate, uint64_t fixed_accuracy)
{
    struct clock_hw *hw;

    hw = clock_hw_register_fixed_rate_with_accuracy(dev, name, parent_name, flags, fixed_rate, fixed_accuracy);

    if (IS_ERR(hw)) {
        return ERR_CAST(hw);
    }

    return hw->clk;
}

EXPORT_SYMBOL_GPL(clock_register_fixed_rate_with_accuracy);

/**
 * @brief 注册不带精度的固定频率时钟并返回硬件描述
 *
 * @details 以精度 0 转调 clock_hw_register_fixed_rate_with_accuracy，错误指针
 *          原样返回。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志
 * @param[in] fixed_rate 固定的输出频率
 * @return 成功返回时钟硬件描述指针；失败返回 ERR_PTR 编码的错误指针
 */
struct clock_hw *clock_hw_register_fixed_rate(struct device *dev, const char *name, const char *parent_name, uint64_t flags, uint64_t fixed_rate)
{
    return clock_hw_register_fixed_rate_with_accuracy(dev, name, parent_name, flags, fixed_rate, 0);
}

EXPORT_SYMBOL_GPL(clock_hw_register_fixed_rate);

/**
 * @brief 注册不带精度的固定频率时钟并返回时钟句柄
 *
 * @details 以精度 0 转调 clock_register_fixed_rate_with_accuracy，错误指针
 *          原样返回。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志
 * @param[in] fixed_rate 固定的输出频率
 * @return 成功返回时钟句柄；失败返回 ERR_PTR 编码的错误指针
 */
struct clk *clock_register_fixed_rate(struct device *dev, const char *name, const char *parent_name, uint64_t flags, uint64_t fixed_rate)
{
    return clock_register_fixed_rate_with_accuracy(dev, name, parent_name, flags, fixed_rate, 0);
}

EXPORT_SYMBOL_GPL(clock_register_fixed_rate);

/**
 * @brief 注销固定频率时钟并释放其上下文
 *
 * @details 先用 __clock_get_hw 把 clk 句柄换成 clock_hw，换不到就直接返回、
 *          不报错也不释放；取回 clock_fixed_rate 容器后先调 clock_unregister
 *          摘除框架侧对象，再 kfree 释放容器。释放责任在本函数。
 *
 * @param[in] clk 要注销的时钟句柄
 */
void clock_unregister_fixed_rate(struct clk *clk)
{
    struct clock_hw *hw;

    hw = __clock_get_hw(clk);

    if (!hw) {
        return;
    }

    clock_unregister(clk);
    kfree(to_clock_fixed_rate(hw));
}

EXPORT_SYMBOL_GPL(clock_unregister_fixed_rate);

/**
 * @brief 按硬件描述注销固定频率时钟并释放其上下文
 *
 * @details 从 hw 取回 clock_fixed_rate 容器，调 clock_hw_unregister 摘除框架侧
 *          对象后 kfree 释放容器。调用方不得再引用 hw。
 *
 * @param[in] hw 要注销的时钟硬件描述
 */
void clock_hw_unregister_fixed_rate(struct clock_hw *hw)
{
    struct clock_fixed_rate *fixed;

    fixed = to_clock_fixed_rate(hw);

    clock_hw_unregister(hw);
    kfree(fixed);
}

EXPORT_SYMBOL_GPL(clock_hw_unregister_fixed_rate);

#ifdef CONFIG_OF
/**
 * @brief 解析 fixed-clock 设备树节点并注册固定频率时钟
 *
 * @details 先读 clock-frequency 32 位属性，读不到就静默返回、不注册任何时钟；
 *          再读可选的 clock-accuracy（缺失时保持 0）与 clock-output-names
 *          （缺失时沿用节点名）。注册时以 CLK_IS_ROOT 标志、无父时钟的方式调用
 *          带精度的注册接口，成功后把该节点登记为时钟提供者，供后续按 phandle
 *          反查。
 *
 * @param[in] node 设备树节点，需带 clock-frequency 属性
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void of_fixed_clock_setup(struct device_node *node)
{
    struct clk *clk;
    const char *clock_name = node->name;
    uint32_t    rate;
    uint32_t    accuracy = 0;

    if (of_property_read_u32(node, "clock-frequency", &rate)) {
        return;
    }

    of_property_read_u32(node, "clock-accuracy", &accuracy);

    of_property_read_string(node, "clock-output-names", &clock_name);

    clk = clock_register_fixed_rate_with_accuracy(NULL, clock_name, NULL, CLK_IS_ROOT, rate, accuracy);

    if (!IS_ERR(clk)) {
        of_clock_add_provider(node, of_clock_src_simple_get, clk);
    }
}

EXPORT_SYMBOL_GPL(of_fixed_clock_setup);
CLK_OF_DECLARE(fixed_clock, "fixed-clock", of_fixed_clock_setup);
#endif
