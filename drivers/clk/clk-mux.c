/*
 * Copyright (C) 2011 Sascha Hauer, Pengutronix <s.hauer@pengutronix.de>
 * Copyright (C) 2011 Richard Zhao, Linaro <richard.zhao@linaro.org>
 * Copyright (C) 2011-2012 Mike Turquette, Linaro Ltd <mturquette@linaro.org>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Simple multiplexer clock implementation
 */

/**
 * @file clk-mux.c
 * @brief 可切换父时钟的多路选择器时钟（mux）实现
 *
 * @details 本文件实现"只选父、不改频"的时钟：输出频率完全由当前选中的父时钟
 *          决定，选择结果存放在某个 32 位寄存器的连续位段里。父索引与寄存器
 *          编码之间的换算有三种约定：默认按数值直写；CLK_MUX_INDEX_BIT 把索引
 *          当位号（写 1 左移索引位）；CLK_MUX_INDEX_ONE 把索引加一后再写；
 *          也可以给一张"父索引对应编码"的表。带 CLK_MUX_HIWORD_MASK 标志时用
 *          高 16 位掩码写法只更新目标字段，写寄存器时受可选的共享自旋锁保护。
 *          只读时钟注册成 clock_mux_ro_ops，框架不会回调 set_parent。
 *          本文件是 Linux drivers/clk/clk-mux.c 的改编副本。
 */
#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/slab.h>

/*
 * DOC: basic adjustable multiplexer clock that cannot gate
 *
 * Traits of this clock:
 * prepare - clock_prepare only ensures that parents are prepared
 * enable - clock_enable only ensures that parents are enabled
 * rate - rate is only affected by parent switching.  No clock_set_rate support
 * parent - parent is adjustable through clock_set_parent
 */

/**
 * @brief 读寄存器字段并换算成当前父时钟索引
 *
 * @details 先取本时钟的父时钟个数，再读寄存器、右移 mux->shift 位、用 mux->mask
 *          截出字段。若配置了 mux->table，就把字段值当编码在表里线性查找，
 *          命中返回下标，查不到返回 -EINVAL。没有表时依次归一化：字段非 0 且
 *          置了 CLK_MUX_INDEX_BIT，用 ffs 求最低置位下标再减一；字段非 0 且置了
 *          CLK_MUX_INDEX_ONE，减一。最后若结果不小于父时钟个数也返回 -EINVAL，
 *          否则返回该索引。
 *
 * @param[in] hw 时钟硬件描述，内部经 to_clock_mux 取出选择器上下文
 * @return 父时钟索引；表里没有该编码或索引越界时返回 -EINVAL
 *
 * @note 返回类型是 uint8_t，-EINVAL 会被截断成 234，返回值既不是合法索引也不再
 *       是负错误码；调用方若按"结果为负"判断失败会漏判，只能靠与父时钟个数比较
 *       来识别。属代码现状，本批仅登记不改。
 */
static uint8_t clock_mux_get_parent(struct clock_hw *hw)
{
    struct clock_mux *mux         = to_clock_mux(hw);
    int               num_parents = clock_hw_get_num_parents(hw);
    uint32_t          val;

    /*
     * FIXME need a mux-specific flag to determine if val is bitwise or numeric
     * e.g. sys_clockin_ck's clksel field is 3 bits wide, but ranges from 0x1
     * to 0x7 (index starts at one)
     * OTOH, pmd_trace_clock_mux_ck uses a separate bit for each clock, so
     * val = 0x4 really means "bit 2, index starts at bit 0"
     */
    val = clock_readl(mux->reg) >> mux->shift;
    val &= mux->mask;

    if (mux->table) {
        int i;

        for (i = 0; i < num_parents; i++) {
            if (mux->table[i] == val) {
                return i;
            }
        }

        return -EINVAL;
    }

    if (val && (mux->flags & CLK_MUX_INDEX_BIT)) {
        val = ffs(val) - 1;
    }

    if (val && (mux->flags & CLK_MUX_INDEX_ONE)) {
        val--;
    }

    if (val >= num_parents) {
        return -EINVAL;
    }

    return val;
}

/**
 * @brief 把父时钟索引换算成编码并写进选择字段
 *
 * @details 先做索引到编码的换算：配置了 mux->table 时直接用 index 作下标查表；
 *          否则置了 CLK_MUX_INDEX_BIT 就把索引当位号（写 1 左移索引位），再按
 *          CLK_MUX_INDEX_ONE 决定是否加一。换算后若 mux->lock 非空就
 *          spin_lock_irq_save 关中断进临界区。带 CLK_MUX_HIWORD_MASK 时只构造
 *          val：字段掩码左移 shift 加 16 位作为高 16 位的写使能位，其余位为 0；
 *          否则读回整个寄存器再清掉字段。最后把编码左移 shift 位或进去、整字
 *          写回，并按相反顺序解锁。
 *
 * @param[in] hw 时钟硬件描述
 * @param[in] index 目标父时钟索引，由框架保证小于父时钟个数
 * @return 恒返回 0
 *
 * @note 写回前没有把编码裁剪到 mux->mask 的位宽，若父时钟个数超过字段能表达的
 *       范围（或查表得到的编码过宽），会把相邻位一起改写。
 *       属代码现状，本批仅登记不改。
 */
static int clock_mux_set_parent(struct clock_hw *hw, uint8_t index)
{
    struct clock_mux *mux = to_clock_mux(hw);
    uint32_t          val;
    uint64_t          flags = 0;

    if (mux->table) {
        index = mux->table[index];
    } else {
        if (mux->flags & CLK_MUX_INDEX_BIT) {
            index = 1 << index;
        }

        if (mux->flags & CLK_MUX_INDEX_ONE) {
            index++;
        }
    }

    if (mux->lock) {
        spin_lock_irq_save(mux->lock, flags);
    }

    if (mux->flags & CLK_MUX_HIWORD_MASK) {
        val = mux->mask << (mux->shift + 16);
    } else {
        val = clock_readl(mux->reg);
        val &= ~(mux->mask << mux->shift);
    }

    val |= index << mux->shift;
    clock_writel(val, mux->reg);

    if (mux->lock) {
        spin_unlock_irq_restore(mux->lock, flags);
    }

    return 0;
}

/**
 * @brief 可写选择器的操作集
 *
 * @details 由 get_parent、set_parent 与 determine_rate 三个回调组成；其中
 *          determine_rate 复用框架里通用的时钟选择逻辑，按父时钟逐个试算。
 */
const struct clock_ops clock_mux_ops = {
    .get_parent     = clock_mux_get_parent,
    .set_parent     = clock_mux_set_parent,
    .determine_rate = __clock_mux_determine_rate,
};
EXPORT_SYMBOL_GPL(clock_mux_ops);

/**
 * @brief 只读选择器的操作集
 *
 * @details 只有 get_parent，没有 set_parent，因此框架不会尝试改写硬件；
 *          配合 CLK_MUX_READ_ONLY 在注册时选用。
 */
const struct clock_ops clock_mux_ro_ops = {
    .get_parent = clock_mux_get_parent,
};
EXPORT_SYMBOL_GPL(clock_mux_ro_ops);

/**
 * @brief 分配并注册一个按表或按位段编码的选择器时钟
 *
 * @details 先做参数自检：带 CLK_MUX_HIWORD_MASK 时现场用 fls 与 ffs 从 mask 反推
 *          字段宽度，要求宽度加 shift 不超过 16（字段必须整个落在低 16 位），
 *          否则打印错误并返回 -EINVAL。随后 kzalloc 一个 clock_mux，按
 *          CLK_MUX_READ_ONLY 选择只读或可写的 ops，填好 init 与寄存器地址、
 *          起始位、掩码、私有标志、锁和查找表，最后调用 clock_hw_register。
 *          注册失败时释放刚分配的结构并返回错误指针，成功则返回内嵌的 clock_hw。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_names 父时钟名数组，按引用保存、不做拷贝
 * @param[in] num_parents 父时钟个数，也是 get_parent 的合法索引上界
 * @param[in] flags 框架级标志，会与 CLK_IS_BASIC 相或
 * @param[in] reg 选择字段所在寄存器
 * @param[in] shift 字段起始位
 * @param[in] mask 字段在寄存器内的掩码，需与 shift 对齐
 * @param[in] clock_mux_flags 选择器私有标志
 * @param[in] table 父索引到寄存器编码的对照表，可为 NULL
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟硬件描述指针；参数非法或注册失败返回 ERR_PTR 编码的错误指针
 *
 * @note init 是栈上的局部 clock_init_data，其地址被存进 mux->hw.init，函数返回
 *       后该指针悬空，只因注册路径在返回前已同步读完 init 才没有立刻出错。
 *       属代码现状，本批仅登记不改。
 */
struct clock_hw *clock_hw_register_mux_table(
    struct device *dev, const char *name, const char *const *parent_names, uint8_t num_parents, uint64_t flags, void __iomem *reg, uint8_t shift,
    uint32_t mask, uint8_t clock_mux_flags, uint32_t *table, spinlock_t *lock)
{
    struct clock_mux      *mux;
    struct clock_hw       *hw;
    struct clock_init_data init;
    uint8_t                width = 0;
    int                    ret;

    if (clock_mux_flags & CLK_MUX_HIWORD_MASK) {
        width = fls(mask) - ffs(mask) + 1;

        if (width + shift > 16) {
            pr_err("mux value exceeds LOWORD field\n");
            return ERR_PTR(-EINVAL);
        }
    }

    /* allocate the mux */
    mux = kzalloc(sizeof(*mux), GFP_KERNEL);

    if (!mux) {
        return ERR_PTR(-ENOMEM);
    }

    init.name = name;

    if (clock_mux_flags & CLK_MUX_READ_ONLY) {
        init.ops = &clock_mux_ro_ops;
    } else {
        init.ops = &clock_mux_ops;
    }

    init.flags        = flags | CLK_IS_BASIC;
    init.parent_names = parent_names;
    init.num_parents  = num_parents;

    /* struct clock_mux assignments */
    mux->reg          = reg;
    mux->shift        = shift;
    mux->mask         = mask;
    mux->flags        = clock_mux_flags;
    mux->lock         = lock;
    mux->table        = table;
    mux->hw.init      = &init;

    hw                = &mux->hw;
    ret               = clock_hw_register(dev, hw);

    if (ret) {
        kfree(mux);
        hw = ERR_PTR(ret);
    }

    return hw;
}

EXPORT_SYMBOL_GPL(clock_hw_register_mux_table);

/**
 * @brief 注册按表编码的选择器时钟并返回时钟句柄
 *
 * @details 转调 clock_hw_register_mux_table；失败时把硬件层的错误指针转换成
 *          struct clk 的错误指针返回，成功则返回内嵌的 clk 句柄。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_names 父时钟名数组，按引用保存
 * @param[in] num_parents 父时钟个数
 * @param[in] flags 框架级标志
 * @param[in] reg 选择字段所在寄存器
 * @param[in] shift 字段起始位
 * @param[in] mask 字段在寄存器内的掩码
 * @param[in] clock_mux_flags 选择器私有标志
 * @param[in] table 父索引到寄存器编码的对照表，可为 NULL
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟句柄；失败返回 ERR_PTR 编码的错误指针
 */
struct clk *clock_register_mux_table(
    struct device *dev, const char *name, const char *const *parent_names, uint8_t num_parents, uint64_t flags, void __iomem *reg, uint8_t shift,
    uint32_t mask, uint8_t clock_mux_flags, uint32_t *table, spinlock_t *lock)
{
    struct clock_hw *hw;

    hw = clock_hw_register_mux_table(dev, name, parent_names, num_parents, flags, reg, shift, mask, clock_mux_flags, table, lock);

    if (IS_ERR(hw)) {
        return ERR_CAST(hw);
    }

    return hw->clk;
}

EXPORT_SYMBOL_GPL(clock_register_mux_table);

/**
 * @brief 按位宽注册选择器时钟并返回时钟句柄
 *
 * @details 由宽度现场算出掩码（1 左移 width 位再减一），不带查找表，转调
 *          clock_register_mux_table。width 需小于 32，否则左移位数超出类型宽度。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_names 父时钟名数组，按引用保存
 * @param[in] num_parents 父时钟个数
 * @param[in] flags 框架级标志
 * @param[in] reg 选择字段所在寄存器
 * @param[in] shift 字段起始位
 * @param[in] width 字段宽度
 * @param[in] clock_mux_flags 选择器私有标志
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟句柄；失败返回 ERR_PTR 编码的错误指针
 */
struct clk *clock_register_mux(
    struct device *dev, const char *name, const char *const *parent_names, uint8_t num_parents, uint64_t flags, void __iomem *reg, uint8_t shift,
    uint8_t width, uint8_t clock_mux_flags, spinlock_t *lock)
{
    uint32_t mask = BIT(width) - 1;

    return clock_register_mux_table(dev, name, parent_names, num_parents, flags, reg, shift, mask, clock_mux_flags, NULL, lock);
}

EXPORT_SYMBOL_GPL(clock_register_mux);

/**
 * @brief 按位宽注册选择器时钟并返回硬件描述
 *
 * @details 由宽度现场算出掩码（1 左移 width 位再减一），不带查找表，转调
 *          clock_hw_register_mux_table，错误指针原样返回。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_names 父时钟名数组，按引用保存
 * @param[in] num_parents 父时钟个数
 * @param[in] flags 框架级标志
 * @param[in] reg 选择字段所在寄存器
 * @param[in] shift 字段起始位
 * @param[in] width 字段宽度
 * @param[in] clock_mux_flags 选择器私有标志
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟硬件描述指针；失败返回 ERR_PTR 编码的错误指针
 */
struct clock_hw *clock_hw_register_mux(
    struct device *dev, const char *name, const char *const *parent_names, uint8_t num_parents, uint64_t flags, void __iomem *reg, uint8_t shift,
    uint8_t width, uint8_t clock_mux_flags, spinlock_t *lock)
{
    uint32_t mask = BIT(width) - 1;

    return clock_hw_register_mux_table(dev, name, parent_names, num_parents, flags, reg, shift, mask, clock_mux_flags, NULL, lock);
}

EXPORT_SYMBOL_GPL(clock_hw_register_mux);

/**
 * @brief 注销选择器时钟并释放其上下文
 *
 * @details 先用 __clock_get_hw 把 clk 句柄换成 clock_hw，换不到就直接返回、
 *          不报错也不释放；取回 clock_mux 容器后先调 clock_unregister 摘除
 *          框架侧对象，再 kfree 释放容器。释放责任在本函数。
 *
 * @param[in] clk 要注销的时钟句柄
 */
void clock_unregister_mux(struct clk *clk)
{
    struct clock_mux *mux;
    struct clock_hw  *hw;

    hw = __clock_get_hw(clk);

    if (!hw) {
        return;
    }

    mux = to_clock_mux(hw);

    clock_unregister(clk);
    kfree(mux);
}

EXPORT_SYMBOL_GPL(clock_unregister_mux);

/**
 * @brief 按硬件描述注销选择器时钟并释放其上下文
 *
 * @details 从 hw 取回 clock_mux 容器，调 clock_hw_unregister 摘除框架侧对象后
 *          kfree 释放容器。调用方不得再引用 hw。
 *
 * @param[in] hw 要注销的时钟硬件描述
 */
void clock_hw_unregister_mux(struct clock_hw *hw)
{
    struct clock_mux *mux;

    mux = to_clock_mux(hw);

    clock_hw_unregister(hw);
    kfree(mux);
}

EXPORT_SYMBOL_GPL(clock_hw_unregister_mux);
