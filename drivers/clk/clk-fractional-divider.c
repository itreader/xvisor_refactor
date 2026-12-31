/**
 * @file drivers/clk/clk-fractional-divider.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Intel Corporation
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Adjustable fractional divider clock implementation.
 * Output rate = (m / n) * parent_rate.
 * Uses rational best approximation algorithm.
 */

/**
 * @file clk-fractional-divider.c
 * @brief 分数分频时钟（fractional divider）的实现
 *
 * @details 本文件实现按"分子/分母"比例分频的时钟：输出频率等于父频率乘以 m
 *          再除以 n，m 与 n 各占寄存器里一段连续位段，掩码由注册时给的起始位与
 *          宽度在现场算出。求 m/n 用的是有理数最佳逼近算法，在各自位宽允许的
 *          最大值范围内寻找与目标比例最接近的有理数。读改写寄存器时用可选的
 *          共享自旋锁保护；带精度要求的硬件还可以注册自己的逼近回调，在
 *          round_rate 阶段替代通用算法。本文件是 Linux
 *          drivers/clk/clk-fractional-divider.c 的改编副本。
 */
#include <linux/clk-provider.h>
#include <linux/device.h>
#include <linux/module.h>
#include <linux/rational.h>
#include <linux/slab.h>

/**
 * @brief 读出 m、n 字段并反算当前输出频率
 *
 * @details 若 fd->lock 非空，先 spin_lock_irq_save 关中断，再读一次寄存器，
 *          然后 spin_unlock_irq_restore 解锁，即锁只覆盖这一次读取。两处恒假的
 *          预处理分支（\#if 0 开头）在编译时被丢弃，原本是给稀疏锁检查用的
 *          __acquire 与 __release 配对。出临界区后用 mmask 与 mshift 取出 m、
 *          用 nmask 与 nshift 取出 n；任一为 0 都按"不分频"返回父频率，
 *          否则返回父频率乘 m 再整除 n 的结果。
 *
 * @param[in] hw 时钟硬件描述，内部经 to_clock_fd 取出分数分频上下文
 * @param[in] parent_rate 父时钟频率
 * @return 输出频率；m 或 n 为 0 时返回 parent_rate
 */
static uint64_t clock_fd_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_fractional_divider *fd    = to_clock_fd(hw);
    uint64_t                         flags = 0;
    uint64_t                         m, n;
    uint32_t                         val;
    uint64_t                         ret;

    if (fd->lock) {
        spin_lock_irq_save(fd->lock, flags);
    }

#if 0
    else
        __acquire(fd->lock);

#endif

    val = clock_readl(fd->reg);

    if (fd->lock) {
        spin_unlock_irq_restore(fd->lock, flags);
    }

#if 0
    else
        __release(fd->lock);

#endif

    m = (val & fd->mmask) >> fd->mshift;
    n = (val & fd->nmask) >> fd->nshift;

    if (!n || !m) {
        return parent_rate;
    }

    ret = (uint64_t)parent_rate * m;
    ret = udiv64(ret, n);

    return ret;
}

/**
 * @brief 通用逼近：在 m、n 位宽允许的范围内找最接近目标比例的有理数
 *
 * @details 先用父频率除以目标频率（不留余数）再减一，用 fls_long 求其最高有效位
 *          位置作为缩放量 scale；若 scale 超过 n 的位宽，就把目标频率左移
 *          scale 减 nwidth 位，抬高比例的量级，避免逼近时 m、n 溢出各自位宽。
 *          随后调用 rational_best_approximation，以 mwidth 与 nwidth 位全 1 作为
 *          分子、分母上限，把结果写进调用方给的两个输出参数。
 *
 * @param[in] hw 时钟硬件描述，用于取 m、n 的位宽
 * @param[in] rate 目标频率，调用方必须保证它小于父频率且非 0
 * @param[in] parent_rate 父时钟频率
 * @param[out] m 逼近得到的分子
 * @param[out] n 逼近得到的分母
 *
 * @note 本函数自身不校验目标频率是否小于父频率：若入参反过来，父频率除以目标
 *       频率得 0，减一会下溢成极大的无符号数，缩放量随之失去意义。现有调用点
 *       （round_rate 的通用分支）已在入口处挡掉了这种情况。
 *       属代码现状，本批仅登记不改。
 */
static void clock_fd_general_approximation(struct clock_hw *hw, uint64_t rate, uint64_t *parent_rate, uint64_t *m, uint64_t *n)
{
    struct clock_fractional_divider *fd = to_clock_fd(hw);
    uint64_t                         scale;

    /*
     * Get rate closer to *parent_rate to guarantee there is no overflow
     * for m and n. In the result it will be the nearest rate left shifted
     * by (scale - fd->nwidth) bits.
     */
    scale = fls_long((uint64_t)udiv64(*parent_rate, rate) - 1);

    if (scale > fd->nwidth) {
        rate <<= scale - fd->nwidth;
    }

    rational_best_approximation(rate, *parent_rate, GENMASK(fd->mwidth - 1, 0), GENMASK(fd->nwidth - 1, 0), m, n);
}

/**
 * @brief 计算最接近目标频率的输出频率，不改动父频率
 *
 * @details 目标频率为 0 或已经不低于父频率时，分频比无法小于 1，直接返回父频率
 *          并保持 *parent_rate 不变。否则先求有理逼近：注册时给了
 *          fd->approximation 回调就交给它（硬件可能有额外约束），否则走通用
 *          逼近。得到 m、n 后返回父频率乘 m 再整除 n 的结果。
 *
 * @param[in] hw 时钟硬件描述
 * @param[in] rate 目标频率
 * @param[in,out] parent_rate 入参为当前父频率，本函数只读不改
 * @return 取整后最接近目标频率的输出频率
 */
static long clock_fd_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *parent_rate)
{
    struct clock_fractional_divider *fd = to_clock_fd(hw);
    uint64_t                         m, n;
    uint64_t                         ret;

    if (!rate || rate >= *parent_rate) {
        return *parent_rate;
    }

    if (fd->approximation) {
        fd->approximation(hw, rate, parent_rate, &m, &n);
    } else {
        clock_fd_general_approximation(hw, rate, parent_rate, &m, &n);
    }

    ret = (uint64_t)*parent_rate * m;
    ret = udiv64(ret, n);

    return ret;
}

/**
 * @brief 按目标频率求出 m、n 并写进寄存器对应位段
 *
 * @details 先用 rational_best_approximation 在 m、n 各自位宽上限内求最佳有理
 *          逼近。若 fd->lock 非空就 spin_lock_irq_save 关中断（两处恒假的
 *          预处理分支里是给稀疏锁检查用的 __acquire 与 __release 配对），然后
 *          读回整个寄存器，用 mmask 或 nmask 清掉两个字段，再把 m 左移 mshift、
 *          n 左移 nshift 或进去，最后整字写回并解锁。
 *
 * @param[in] hw 时钟硬件描述
 * @param[in] rate 目标频率
 * @param[in] parent_rate 父时钟频率
 * @return 恒返回 0
 *
 * @note 本函数直接做无约束逼近，不支持 fd->approximation 回调；注册了硬件专用
 *       逼近回调的时钟，round_rate 报出的频率与 set_rate 实际写入的 m、n 可能
 *       不一致。属代码现状，本批仅登记不改。
 */
static int clock_fd_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_fractional_divider *fd    = to_clock_fd(hw);
    uint64_t                         flags = 0;
    uint64_t                         m, n;
    uint32_t                         val;

    rational_best_approximation(rate, parent_rate, GENMASK(fd->mwidth - 1, 0), GENMASK(fd->nwidth - 1, 0), &m, &n);

    if (fd->lock) {
        spin_lock_irq_save(fd->lock, flags);
    }

#if 0
    else
        __acquire(fd->lock);

#endif

    val = clock_readl(fd->reg);
    val &= ~(fd->mmask | fd->nmask);
    val |= (m << fd->mshift) | (n << fd->nshift);
    clock_writel(val, fd->reg);

    if (fd->lock) {
        spin_unlock_irq_restore(fd->lock, flags);
    }

#if 0
    else
        __release(fd->lock);

#endif

    return 0;
}

/**
 * @brief 分数分频时钟的操作集
 *
 * @details 由 recalc_rate、round_rate、set_rate 三个回调组成，注册时写进
 *          clock_init_data；没有 enable/disable 与 set_parent 语义。
 */
const struct clock_ops clock_fractional_divider_ops = {
    .recalc_rate = clock_fd_recalc_rate,
    .round_rate  = clock_fd_round_rate,
    .set_rate    = clock_fd_set_rate,
};
EXPORT_SYMBOL_GPL(clock_fractional_divider_ops);

/**
 * @brief 分配并注册一个分数分频时钟
 *
 * @details 用 kzalloc 分配并清零 clock_fractional_divider，填好名称、ops、
 *          与 CLK_IS_BASIC 相或后的标志以及父时钟名数组。寄存器地址、m 与 n 的
 *          起始位和位宽原样保存，两个掩码则按"位宽内全 1 再左移起始位"现场算出，
 *          这样读改写时可以直接与寄存器做与或。最后调用 clock_hw_register；
 *          失败时释放刚分配的结构并返回错误指针，成功则返回内嵌的 clock_hw。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志，会与 CLK_IS_BASIC 相或
 * @param[in] reg 分子分母字段所在寄存器
 * @param[in] mshift 分子字段起始位
 * @param[in] mwidth 分子字段宽度
 * @param[in] nshift 分母字段起始位
 * @param[in] nwidth 分母字段宽度
 * @param[in] clock_divider_flags 分频器私有标志，本文件内只做保存
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟硬件描述指针；分配或注册失败返回 ERR_PTR 编码的错误指针
 *
 * @note init 是栈上的局部 clock_init_data，其地址被存进 fd->hw.init，函数返回
 *       后该指针悬空，只因注册路径在返回前已同步读完 init 才没有立刻出错。
 *       属代码现状，本批仅登记不改。
 */
struct clock_hw *clock_hw_register_fractional_divider(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t mshift, uint8_t mwidth, uint8_t nshift,
    uint8_t nwidth, uint8_t clock_divider_flags, spinlock_t *lock)
{
    struct clock_fractional_divider *fd;
    struct clock_init_data           init;
    struct clock_hw                 *hw;
    int                              ret;

    fd = kzalloc(sizeof(*fd), GFP_KERNEL);

    if (!fd) {
        return ERR_PTR(-ENOMEM);
    }

    init.name         = name;
    init.ops          = &clock_fractional_divider_ops;
    init.flags        = flags | CLK_IS_BASIC;
    init.parent_names = parent_name ? &parent_name : NULL;
    init.num_parents  = parent_name ? 1 : 0;

    fd->reg           = reg;
    fd->mshift        = mshift;
    fd->mwidth        = mwidth;
    fd->mmask         = GENMASK(mwidth - 1, 0) << mshift;
    fd->nshift        = nshift;
    fd->nwidth        = nwidth;
    fd->nmask         = GENMASK(nwidth - 1, 0) << nshift;
    fd->flags         = clock_divider_flags;
    fd->lock          = lock;
    fd->hw.init       = &init;

    hw                = &fd->hw;
    ret               = clock_hw_register(dev, hw);

    if (ret) {
        kfree(fd);
        hw = ERR_PTR(ret);
    }

    return hw;
}

EXPORT_SYMBOL_GPL(clock_hw_register_fractional_divider);

/**
 * @brief 注册分数分频时钟并返回时钟句柄
 *
 * @details 转调 clock_hw_register_fractional_divider；失败时把硬件层的错误指针
 *          转换成 struct clk 的错误指针返回，成功则返回内嵌的 clk 句柄。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志
 * @param[in] reg 分子分母字段所在寄存器
 * @param[in] mshift 分子字段起始位
 * @param[in] mwidth 分子字段宽度
 * @param[in] nshift 分母字段起始位
 * @param[in] nwidth 分母字段宽度
 * @param[in] clock_divider_flags 分频器私有标志
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟句柄；失败返回 ERR_PTR 编码的错误指针
 */
struct clk *clock_register_fractional_divider(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t mshift, uint8_t mwidth, uint8_t nshift,
    uint8_t nwidth, uint8_t clock_divider_flags, spinlock_t *lock)
{
    struct clock_hw *hw;

    hw = clock_hw_register_fractional_divider(dev, name, parent_name, flags, reg, mshift, mwidth, nshift, nwidth, clock_divider_flags, lock);

    if (IS_ERR(hw)) {
        return ERR_CAST(hw);
    }

    return hw->clk;
}

EXPORT_SYMBOL_GPL(clock_register_fractional_divider);

/**
 * @brief 按硬件描述注销分数分频时钟并释放其上下文
 *
 * @details 从 hw 取回 clock_fractional_divider 容器，调 clock_hw_unregister
 *          摘除框架侧对象后 kfree 释放容器。调用方不得再引用 hw。
 *
 * @param[in] hw 要注销的时钟硬件描述
 *
 * @note 同族的其它时钟文件都会给注销函数补一条 EXPORT_SYMBOL_GPL，本函数没有，
 *       因此该符号不在导出表里，外部模块无法引用它来释放分数分频时钟。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void clock_hw_unregister_fractional_divider(struct clock_hw *hw)
{
    struct clock_fractional_divider *fd;

    fd = to_clock_fd(hw);

    clock_hw_unregister(hw);
    kfree(fd);
}
