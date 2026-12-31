/**
 * @file drivers/clk/versatile/clk-sp810.c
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
 * Copyright (C) 2013 ARM Limited
 */

/**
 * @file clk-sp810.c
 * @brief ARM SP810 系统控制器中的定时器时钟选择器驱动
 *
 * 为 SP810 的四个 timerclk 使能/选择位各注册一个时钟，父时钟在 refclk 与
 * timclk 之间按频率择优。
 */

#include <linux/amba/sp810.h>
#include <linux/clk-provider.h>
#include <linux/clkdev.h>
#include <linux/err.h>
#include <linux/of.h>
#include <linux/of_address.h>

#define to_clock_sp810_timerclken(_hw) container_of(_hw, struct clock_sp810_timerclken, hw)

/**
 * @struct clock_sp810_timerclken
 * @brief SP810 单个定时器时钟选择器的上下文
 *
 * - hw：通用时钟硬件描述，必须为首成员
 * - clk：注册后由框架回填的时钟句柄
 * - sp810：所属 SP810 控制器
 * - channel：定时器通道号，决定 SCCTRL 中使用的选择位
 */
struct clock_sp810;

struct clock_sp810_timerclken {
    struct clock_hw     hw;
    struct clk         *clk;
    struct clock_sp810 *sp810;
    int                 channel;
};

/**
 * @struct clock_sp810
 * @brief SP810 控制器级共享状态
 *
 * - node：设备树节点，prepare 时用于按索引取父时钟
 * - refclock_index：clock-names 中 refclk 的索引
 * - timclock_index：clock-names 中 timclk 的索引
 * - base：系统控制器寄存器映射基址
 * - lock：保护 SCCTRL 读改写的自旋锁
 * - timerclken：四个定时器时钟选择器的内嵌数组
 * - refclk：缓存的参考时钟句柄
 * - timclk：缓存的定时器时钟句柄
 */
struct clock_sp810 {
    struct device_node           *node;
    int                           refclock_index, timclock_index;
    void __iomem                 *base;
    spinlock_t                    lock;
    struct clock_sp810_timerclken timerclken[4];
    struct clk                   *refclk;
    struct clk                   *timclk;
};

/**
 * @brief 读取本通道当前选中的父时钟
 *
 * @details 读 SCCTRL，取出本通道选择位；该位为 1 表示选中第二个父时钟，
 *          为 0 表示选中第一个父时钟。
 *
 * @param[in] hw 时钟硬件描述
 * @return 父时钟索引（0 或 1）
 */
static uint8_t clock_sp810_timerclken_get_parent(struct clock_hw *hw)
{
    struct clock_sp810_timerclken *timerclken = to_clock_sp810_timerclken(hw);
    uint32_t                       val        = readl(timerclken->sp810->base + SCCTRL);

    return !!(val & (1 << SCCTRL_TIMERENnSEL_SHIFT(timerclken->channel)));
}

/**
 * @brief 改写本通道的父时钟选择位
 *
 * @details 持控制器锁读改写 SCCTRL：先清掉本通道的位，再写入索引值。
 *
 * @param[in] hw    时钟硬件描述
 * @param[in] index 新父时钟索引，只接受 0 或 1
 * @return 0 表示成功；索引越界返回 -EINVAL
 */
static int clock_sp810_timerclken_set_parent(struct clock_hw *hw, uint8_t index)
{
    struct clock_sp810_timerclken *timerclken = to_clock_sp810_timerclken(hw);
    struct clock_sp810            *sp810      = timerclken->sp810;
    uint32_t                       val, shift = SCCTRL_TIMERENnSEL_SHIFT(timerclken->channel);
    uint64_t                       flags = 0;

    if (WARN_ON(index > 1)) {
        return -EINVAL;
    }

    spin_lock_irq_save(&sp810->lock, flags);

    val = readl(sp810->base + SCCTRL);
    val &= ~(1 << shift);
    val |= index << shift;
    writel(val, sp810->base + SCCTRL);

    spin_unlock_irq_restore(&sp810->lock, flags);

    return 0;
}

/**
 * @brief 首次使用时按频率择优选择父时钟
 *
 * @details 按设备树属性索引取 refclk 与 timclk 句柄并缓存，比较两者频率后
 *          选择较快者；若与当前父时钟不同，则先 prepare 新父时钟、切换、
 *          再 unprepare 旧父时钟。
 *
 * @param[in] hw 时钟硬件描述
 * @return 0 表示成功；父时钟句柄无效时返回 -ENOENT
 *
 * @note 每次 prepare 都重新选择父时钟，效率不高，原注释建议改由初始化期的
 *       时钟树配置机制完成。缓存句柄不会在 unprepare 时清空，若 unprepare
 *       后再次 prepare，会继续使用已 put 的句柄而不重新获取。
 *       属代码现状，本批仅登记不改。
 */
static int clock_sp810_timerclken_prepare(struct clock_hw *hw)
{
    struct clock_sp810_timerclken *timerclken = to_clock_sp810_timerclken(hw);
    struct clock_sp810            *sp810      = timerclken->sp810;
    struct clock_hw               *old_hw     = clock_hw_get_parent(hw);
    struct clk                    *old_parent = (old_hw) ? old_hw->clk : NULL;
    struct clk                    *new_parent;

    if (!sp810->refclk) {
        sp810->refclk = of_clock_get(sp810->node, sp810->refclock_index);
    }

    if (!sp810->timclk) {
        sp810->timclk = of_clock_get(sp810->node, sp810->timclock_index);
    }

    if (WARN_ON(IS_ERR(sp810->refclk) || IS_ERR(sp810->timclk))) {
        return -ENOENT;
    }

    /* Select fastest parent */
    if (clock_get_rate(sp810->refclk) > clock_get_rate(sp810->timclk)) {
        new_parent = sp810->refclk;
    } else {
        new_parent = sp810->timclk;
    }

    /* Switch the parent if necessary */
    if (old_parent != new_parent) {
        clock_prepare(new_parent);
        clock_set_parent(hw->clk, new_parent);
        clock_unprepare(old_parent);
    }

    return 0;
}

/**
 * @brief 释放 prepare 期间持有的两个父时钟句柄
 *
 * @details 对缓存的两个父时钟各调用一次 clock_put，但不把字段置 NULL。
 *
 * @param[in] hw 时钟硬件描述
 *
 * @note 未清空 refclk/timclk 字段，之后再次 prepare 不会重新获取句柄，
 *       会继续使用已经释放的指针。
 *       属代码现状，本批仅登记不改。
 */
static void clock_sp810_timerclken_unprepare(struct clock_hw *hw)
{
    struct clock_sp810_timerclken *timerclken = to_clock_sp810_timerclken(hw);
    struct clock_sp810            *sp810      = timerclken->sp810;

    clock_put(sp810->timclk);
    clock_put(sp810->refclk);
}

/**
 * @brief SP810 定时器时钟选择器的操作集
 */
static const struct clock_ops clock_sp810_timerclken_ops = {
    .prepare    = clock_sp810_timerclken_prepare,
    .unprepare  = clock_sp810_timerclken_unprepare,
    .get_parent = clock_sp810_timerclken_get_parent,
    .set_parent = clock_sp810_timerclken_set_parent,
};

/**
 * @brief 设备树 onecell 回调：按通道号返回对应时钟
 *
 * @details 参数个数必须为 1，通道号用作 timerclken 数组下标。
 *
 * @param[in] clkspec 设备树 phandle 参数
 * @param[in] data    注册时传入的 clock_sp810 指针
 * @return 对应通道的时钟句柄；参数非法时返回 NULL
 *
 * @note 上界判断使用大于而非大于等于，通道号等于数组长度时不会被拦截，
 *       随后会读取数组尾后的内存。
 *       属代码现状，本批仅登记不改。
 */
static struct clk *clock_sp810_timerclken_of_get(struct of_phandle_args *clkspec, void *data)
{
    struct clock_sp810 *sp810 = data;

    if (WARN_ON(clkspec->args_count != 1 || clkspec->args[0] > ARRAY_SIZE(sp810->timerclken))) {
        return NULL;
    }

    return sp810->timerclken[clkspec->args[0]].clk;
}

/**
 * @brief 为 SP810 节点注册四个定时器时钟选择器
 *
 * @details 分配控制器状态，从 clock-names 解析 refclk/timclk 索引并取得父
 *          时钟名，映射寄存器；随后循环四次注册定时器时钟（每次改写共享
 *          init 结构的名称），最后把节点登记为 onecell 时钟提供者。时钟核心
 *          在 register 时复制名称与父名表，因此栈上 init 与 parent_names 在
 *          返回后不再被引用。
 *
 * @param[in] node 设备树中的 SP810 节点
 *
 * @note 父时钟名获取失败时直接返回，未释放已分配的 sp810；of_iomap 失败
 *       也没有检查；单个时钟注册失败只触发 WARN_ON，错误指针仍留在数组中
 *       并交给 onecell 回调。属代码现状，本批仅登记不改。
 */
void __init clock_sp810_of_setup(struct device_node *node)
{
    struct clock_sp810    *sp810 = kzalloc(sizeof(*sp810), GFP_KERNEL);
    const char            *parent_names[2];
    char                   name[12];
    struct clock_init_data init;
    int                    i;

    if (!sp810) {
        pr_err("Failed to allocate memory for SP810!\n");
        return;
    }

    sp810->refclock_index = of_property_match_string(node, "clock-names", "refclk");
    parent_names[0]       = of_clock_get_parent_name(node, sp810->refclock_index);

    sp810->timclock_index = of_property_match_string(node, "clock-names", "timclk");
    parent_names[1]       = of_clock_get_parent_name(node, sp810->timclock_index);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (parent_names[0] <= 0 || parent_names[1] <= 0) {
        pr_warn("Failed to obtain parent clocks for SP810!\n");
        return;
    }

    sp810->node = node;
    sp810->base = of_iomap(node, 0);
    spin_lock_init(&sp810->lock);

    init.name         = name;
    init.ops          = &clock_sp810_timerclken_ops;
    init.flags        = CLK_IS_BASIC;
    init.parent_names = parent_names;
    init.num_parents  = ARRAY_SIZE(parent_names);

    for (i = 0; i < ARRAY_SIZE(sp810->timerclken); i++) {
        snprintf(name, ARRAY_SIZE(name), "timerclken%d", i);

        sp810->timerclken[i].sp810   = sp810;
        sp810->timerclken[i].channel = i;
        sp810->timerclken[i].hw.init = &init;

        sp810->timerclken[i].clk     = clock_register(NULL, &sp810->timerclken[i].hw);
        WARN_ON(IS_ERR(sp810->timerclken[i].clk));
    }

    of_clock_add_provider(node, clock_sp810_timerclken_of_get, sp810);
}

CLK_OF_DECLARE(sp810, "arm,sp810", clock_sp810_of_setup);
