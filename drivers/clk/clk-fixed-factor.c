/**
 * @file drivers/clk/clk-fixed-factor.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2011 Sascha Hauer, Pengutronix <s.hauer@pengutronix.de>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Standard functionality for the common clock API.
 */

/**
 * @file clk-fixed-factor.c
 * @brief 固定倍率/分频比时钟（fixed-factor）的实现
 *
 * @details 本文件实现频率恒为"父频率乘以 mult 再除以 div"的时钟：倍率与分频比
 *          在注册时给定，运行期不可改，也没有门控能力。recalc_rate 按当前父
 *          频率重算输出频率；round_rate 在时钟带 CLK_SET_RATE_PARENT 时会反推
 *          父时钟应给出的频率并通过父时钟的 round_rate 取整，同时回写父频率；
 *          set_rate 只返回成功，因为 round_rate 已经保证不会真的改倍率。
 *          带 CONFIG_OF 时还提供 "fixed-factor-clock" 设备树节点的解析入口。
 *          本文件是 Linux drivers/clk/clk-fixed-factor.c 的改编副本。
 */

#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

/*
 * DOC: basic fixed multiplier and divider clock that cannot gate
 *
 * Traits of this clock:
 * prepare - clock_prepare only ensures that parents are prepared
 * enable - clock_enable only ensures that parents are enabled
 * rate - rate is fixed.  clk->rate = parent->rate / div * mult
 * parent - fixed parent.  No clock_set_parent support
 */

/**
 * @brief 按固定倍率与分频比由父频率计算输出频率
 *
 * @details 先算父频率乘以 fix->mult（64 位无符号乘法，不做溢出饱和），再除以
 *          fix->div。除法有两种写法：恒假的预处理分支里用 do_div 就地改商，
 *          实际编译的是另一支，用 udiv64 返回商。框架里的分频与倍率都是无符号
 *          整数，结果向零截断。
 *
 * @param[in] hw 时钟硬件描述，内部经 to_clock_fixed_factor 取出倍率上下文
 * @param[in] parent_rate 父时钟频率
 * @return 输出频率，等于父频率乘 mult 再整除 div
 */
static uint64_t clock_factor_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_fixed_factor *fix = to_clock_fixed_factor(hw);
    uint64_t                   rate;

    rate = (uint64_t)parent_rate * fix->mult;
#if 0
    do_div(rate, fix->div);
#else
    rate = udiv64(rate, fix->div);
#endif
    return (uint64_t)rate;
}

/**
 * @brief 计算最接近目标频率的输出频率，必要时向父时钟提出频率要求
 *
 * @details 若时钟带 CLK_SET_RATE_PARENT，先反推父时钟需要的频率：目标频率除以
 *          fix->mult（恒假分支写作直接整除，实际编译的分支用 udiv64）再乘
 *          fix->div，然后交给父时钟的 round_rate 取整，并把结果写回 *prate。
 *          最后由 *prate 除以 fix->div 再乘 fix->mult 得到返回频率，同样走
 *          udiv64 那一支。没有 CLK_SET_RATE_PARENT 时不改 *prate，直接用调用方
 *          给的父频率换算。
 *
 * @param[in] hw 时钟硬件描述
 * @param[in] rate 目标频率，仅在需要改父频率时参与反推
 * @param[in,out] prate 入参为当前父频率；需要改父频率时被改写为父时钟取整结果
 * @return 取整后最接近目标频率的输出频率
 */
static long clock_factor_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct clock_fixed_factor *fix = to_clock_fixed_factor(hw);

    if (clock_hw_get_flags(hw) & CLK_SET_RATE_PARENT) {
        uint64_t best_parent;

#if 0
        best_parent = (rate / fix->mult) * fix->div;
#else
        best_parent = udiv64(rate, fix->mult) * fix->div;
#endif
        *prate = clock_hw_round_rate(clock_hw_get_parent(hw), best_parent);
    }

#if 0
    return (*prate / fix->div) * fix->mult;
#else
    return udiv64(*prate, fix->div) * fix->mult;
#endif
}

/**
 * @brief 固定倍率时钟的空实现，恒返回成功
 *
 * @details 倍率与分频比是注册时固定的常量，硬件没有可写的速率字段，因此不需要
 *          任何动作。框架能走到这里，说明 round_rate 已经把频率取整成硬件真正
 *          能给出的值，本回调只需回报成功。
 *
 * @param[in] hw 时钟硬件描述，本函数不使用
 * @param[in] rate 目标频率，本函数不使用
 * @param[in] parent_rate 父时钟频率，本函数不使用
 * @return 恒返回 0
 */
static int clock_factor_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    /*
     * We must report success but we can do so unconditionally because
     * clock_factor_round_rate returns values that ensure this call is a
     * nop.
     */

    return 0;
}

/**
 * @brief 固定倍率时钟的操作集
 *
 * @details 由 round_rate、set_rate、recalc_rate 三个回调组成，注册时被写进
 *          clock_init_data；没有 enable/disable 与 set_parent 语义。
 */
const struct clock_ops clock_fixed_factor_ops = {
    .round_rate  = clock_factor_round_rate,
    .set_rate    = clock_factor_set_rate,
    .recalc_rate = clock_factor_recalc_rate,
};
EXPORT_SYMBOL_GPL(clock_fixed_factor_ops);

/**
 * @brief 分配并注册一个固定倍率时钟
 *
 * @details 用 kmalloc（未清零）分配 clock_fixed_factor，只填 mult、div 与内嵌
 *          clock_hw 的 init 指针，其余字段保持未初始化。init 里写入名称、
 *          clock_fixed_factor_ops、与 CLK_IS_BASIC 相或后的标志，父时钟名固定
 *          取一个、父个数固定为 1。随后调用 clock_hw_register；失败时释放刚
 *          分配的结构并返回错误指针，成功则返回内嵌的 clock_hw。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，按单父时钟处理
 * @param[in] flags 框架级标志，会与 CLK_IS_BASIC 相或
 * @param[in] mult 倍率分子
 * @param[in] div 分频比，后续换算中作除数
 * @return 成功返回时钟硬件描述指针；分配或注册失败返回 ERR_PTR 编码的错误指针
 *
 * @note 本函数不校验 mult 与 div 是否为 0，而 recalc_rate 与 round_rate 都会拿
 *       它们作除数，注册一个 div 为 0 的时钟会在换算时除零。另外 init 是栈上
 *       局部 clock_init_data，其地址被存进 fix->hw.init，函数返回后该指针悬空，
 *       只因注册路径在返回前已同步读完 init 才没有立刻出错。
 *       属代码现状，本批仅登记不改。
 */
struct clock_hw *clock_hw_register_fixed_factor(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, uint32_t mult, uint32_t div)
{
    struct clock_fixed_factor *fix;
    struct clock_init_data     init;
    struct clock_hw           *hw;
    int                        ret;

    fix = kmalloc(sizeof(*fix), GFP_KERNEL);

    if (!fix) {
        return ERR_PTR(-ENOMEM);
    }

    /* struct clock_fixed_factor assignments */
    fix->mult         = mult;
    fix->div          = div;
    fix->hw.init      = &init;

    init.name         = name;
    init.ops          = &clock_fixed_factor_ops;
    init.flags        = flags | CLK_IS_BASIC;
    init.parent_names = &parent_name;
    init.num_parents  = 1;

    hw                = &fix->hw;
    ret               = clock_hw_register(dev, hw);

    if (ret) {
        kfree(fix);
        hw = ERR_PTR(ret);
    }

    return hw;
}

EXPORT_SYMBOL_GPL(clock_hw_register_fixed_factor);

/**
 * @brief 注册固定倍率时钟并返回时钟句柄
 *
 * @details 直接转调 clock_hw_register_fixed_factor；失败时把硬件层的错误指针
 *          原样转换成 struct clk 的错误指针返回，成功则返回内嵌的 clk 句柄。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名
 * @param[in] flags 框架级标志
 * @param[in] mult 倍率分子
 * @param[in] div 分频比
 * @return 成功返回时钟句柄；失败返回 ERR_PTR 编码的错误指针
 */
struct clk *clock_register_fixed_factor(struct device *dev, const char *name, const char *parent_name, uint64_t flags, uint32_t mult, uint32_t div)
{
    struct clock_hw *hw;

    hw = clock_hw_register_fixed_factor(dev, name, parent_name, flags, mult, div);

    if (IS_ERR(hw)) {
        return ERR_CAST(hw);
    }

    return hw->clk;
}

EXPORT_SYMBOL_GPL(clock_register_fixed_factor);

/**
 * @brief 注销固定倍率时钟并释放其上下文
 *
 * @details 先用 __clock_get_hw 把 clk 句柄换成 clock_hw，换不到就直接返回、
 *          不报错也不释放；取回 clock_fixed_factor 容器后先调 clock_unregister
 *          摘除框架侧对象，再 kfree 释放容器。释放责任在本函数。
 *
 * @param[in] clk 要注销的时钟句柄
 */
void clock_unregister_fixed_factor(struct clk *clk)
{
    struct clock_hw *hw;

    hw = __clock_get_hw(clk);

    if (!hw) {
        return;
    }

    clock_unregister(clk);
    kfree(to_clock_fixed_factor(hw));
}

EXPORT_SYMBOL_GPL(clock_unregister_fixed_factor);

/**
 * @brief 按硬件描述注销固定倍率时钟并释放其上下文
 *
 * @details 从 hw 取回 clock_fixed_factor 容器，调 clock_hw_unregister 摘除框架
 *          侧对象后 kfree 释放容器。调用方不得再引用 hw。
 *
 * @param[in] hw 要注销的时钟硬件描述
 */
void clock_hw_unregister_fixed_factor(struct clock_hw *hw)
{
    struct clock_fixed_factor *fix;

    fix = to_clock_fixed_factor(hw);

    clock_hw_unregister(hw);
    kfree(fix);
}

EXPORT_SYMBOL_GPL(clock_hw_unregister_fixed_factor);

#ifdef CONFIG_OF
/**
 * @brief 解析 fixed-factor-clock 设备树节点并注册时钟
 *
 * @details 依次读取 clock-div 与 clock-mult 两个 32 位属性，任何一个缺失都打印
 *          带节点名的错误并直接返回，不注册任何时钟。随后尝试用
 *          clock-output-names 覆盖默认名称（读取失败则保留节点名），再取节点
 *          clocks 属性里第 0 个父时钟的名字。注册成功后把该节点登记为时钟提供者，
 *          供后续按 phandle 反查；注册失败则静默返回，不释放节点。
 *
 * @param[in] node 设备树节点，需带 clock-div 与 clock-mult 属性
 *
 * @note 父时钟名可能取不到而返回 NULL，此时注册仍按"一个父时钟"进行，名称拷贝
 *       失败会让 clock_hw_register 以内存不足收场，错误码与真实原因不符。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void __init of_fixed_factor_clock_setup(struct device_node *node)
{
    struct clk *clk;
    const char *clock_name = node->name;
    const char *parent_name;
    uint32_t    div, mult;

    if (of_property_read_u32(node, "clock-div", &div)) {
        pr_err("%s Fixed factor clock <%s> must have a clock-div property\n", __func__, node->name);
        return;
    }

    if (of_property_read_u32(node, "clock-mult", &mult)) {
        pr_err("%s Fixed factor clock <%s> must have a clock-mult property\n", __func__, node->name);
        return;
    }

    of_property_read_string(node, "clock-output-names", &clock_name);
    parent_name = of_clock_get_parent_name(node, 0);

    clk         = clock_register_fixed_factor(NULL, clock_name, parent_name, 0, mult, div);

    if (!IS_ERR(clk)) {
        of_clock_add_provider(node, of_clock_src_simple_get, clk);
    }
}

EXPORT_SYMBOL_GPL(of_fixed_factor_clock_setup);
CLK_OF_DECLARE(fixed_factor_clock, "fixed-factor-clock", of_fixed_factor_clock_setup);
#endif
