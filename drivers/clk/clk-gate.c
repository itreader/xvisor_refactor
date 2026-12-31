/*
 * Copyright (C) 2010-2011 Canonical Ltd <jeremy.kerr@canonical.com>
 * Copyright (C) 2011-2012 Mike Turquette, Linaro Ltd <mturquette@linaro.org>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Gated clock implementation
 */

/**
 * @file clk-gate.c
 * @brief 可门控时钟（gate）的实现
 *
 * @details 本文件实现只能在"开/关"之间切换、不能调频的时钟：开关状态由某个
 *          32 位寄存器里的单独一位表示，位号在注册时给出。默认置 1 表示打开，
 *          置 CLK_GATE_SET_TO_DISABLE 后语义反过来（置 1 表示关闭）；带
 *          CLK_GATE_HIWORD_MASK 标志时改用高 16 位掩码写法，只更新目标位。
 *          读写该位时用可选的共享自旋锁保护。频率直接继承父时钟，没有 set_rate
 *          与 set_parent 能力。本文件是 Linux drivers/clk/clk-gate.c 的改编副本。
 */
#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>

/**
 * DOC: basic gatable clock which can gate and ungate it's ouput
 *
 * Traits of this clock:
 * prepare - clock_(un)prepare only ensures parent is (un)prepared
 * enable - clock_enable and clock_disable are functional & control gating
 * rate - inherits rate from parent.  No clock_set_rate support
 * parent - fixed parent.  No clock_set_parent support
 */

/*
 * It works on following logic:
 *
 * For enabling clock, enable = 1
 *  set2dis = 1 -> clear bit    -> set = 0
 *  set2dis = 0 -> set bit  -> set = 1
 *
 * For disabling clock, enable = 0
 *  set2dis = 1 -> set bit  -> set = 1
 *  set2dis = 0 -> clear bit    -> set = 0
 *
 * So, result is always: enable xor set2dis.
 */

/**
 * @brief 按"打开/关闭"请求改写门控位
 *
 * @details 先把 CLK_GATE_SET_TO_DISABLE 折算成基准值 set（置位关闭时为 1，
 *          否则为 0），再与入参 enable 异或，得到本次真正要写进寄存器的位值：
 *          打开时写"使能值"，关闭时写它的反。若 gate->lock 非空就
 *          spin_lock_irq_save 关中断进临界区。
 *          带 CLK_GATE_HIWORD_MASK 时不读回寄存器，直接把 bit_idx 加 16 位的
 *          写使能位放进 reg，需要置位时再把 bit_idx 位置 1，其余位保持 0，
 *          硬件只更新掩码覆盖的位；否则先读回整个寄存器，置位用或、清零用与反。
 *          最后整字写回并按相反顺序解锁。
 *
 * @param[in] hw 时钟硬件描述，内部经 to_clock_gate 取出门控上下文
 * @param[in] enable 非 0 表示请求打开，0 表示请求关闭
 */
static void clock_gate_endisable(struct clock_hw *hw, int enable)
{
    struct clock_gate *gate  = to_clock_gate(hw);
    int                set   = gate->flags & CLK_GATE_SET_TO_DISABLE ? 1 : 0;
    uint64_t           flags = 0;
    uint32_t           reg;

    set ^= enable;

    if (gate->lock) {
        spin_lock_irq_save(gate->lock, flags);
    }

    if (gate->flags & CLK_GATE_HIWORD_MASK) {
        reg = BIT(gate->bit_idx + 16);

        if (set) {
            reg |= BIT(gate->bit_idx);
        }
    } else {
        reg = clock_readl(gate->reg);

        if (set) {
            reg |= BIT(gate->bit_idx);
        } else {
            reg &= ~BIT(gate->bit_idx);
        }
    }

    clock_writel(reg, gate->reg);

    if (gate->lock) {
        spin_unlock_irq_restore(gate->lock, flags);
    }
}

/**
 * @brief 打开门控，让时钟输出
 *
 * @details 以 enable 为 1 调用 clock_gate_endisable 改写门控位；硬件没有回读
 *          确认，因此无论实际结果如何都回报成功。
 *
 * @param[in] hw 时钟硬件描述
 * @return 恒返回 0
 */
static int clock_gate_enable(struct clock_hw *hw)
{
    clock_gate_endisable(hw, 1);

    return 0;
}

/**
 * @brief 关闭门控，停止时钟输出
 *
 * @details 以 enable 为 0 调用 clock_gate_endisable，按开关位的极性写入关闭值。
 *
 * @param[in] hw 时钟硬件描述
 */
static void clock_gate_disable(struct clock_hw *hw)
{
    clock_gate_endisable(hw, 0);
}

/**
 * @brief 查询门控位当前是否处于打开状态
 *
 * @details 读一次寄存器；若置了 CLK_GATE_SET_TO_DISABLE，先异或掉该位把"置位
 *          表示关闭"的语义翻正，再用 bit_idx 掩出这一位。读取不加锁，结果是
 *          一次快照。返回归一化成 0 或 1 的布尔值，而不是原始位值。
 *
 * @param[in] hw 时钟硬件描述
 * @return 位被掩出后非 0 返回 1（打开），否则返回 0（关闭）
 */
int clock_gate_is_enabled(struct clock_hw *hw)
{
    uint32_t           reg;
    struct clock_gate *gate = to_clock_gate(hw);

    reg                     = clock_readl(gate->reg);

    /* if a set bit disables this clk, flip it before masking */
    if (gate->flags & CLK_GATE_SET_TO_DISABLE) {
        reg ^= BIT(gate->bit_idx);
    }

    reg &= BIT(gate->bit_idx);

    return reg ? 1 : 0;
}

EXPORT_SYMBOL_GPL(clock_gate_is_enabled);

/**
 * @brief 可门控时钟的操作集
 *
 * @details 由 enable、disable、is_enabled 三个回调组成；没有 rate 相关回调，
 *          输出频率恒等于父时钟。
 */
const struct clock_ops clock_gate_ops = {
    .enable     = clock_gate_enable,
    .disable    = clock_gate_disable,
    .is_enabled = clock_gate_is_enabled,
};
EXPORT_SYMBOL_GPL(clock_gate_ops);

/**
 * @brief 分配并注册一个门控时钟
 *
 * @details 先做参数自检：带 CLK_GATE_HIWORD_MASK 时要求 bit_idx 不超过 15
 *          （门控位必须落在低 16 位），否则打印错误并返回 -EINVAL。随后 kzalloc
 *          一个 clock_gate，填好名称、ops、与 CLK_IS_BASIC 相或后的标志、父时钟
 *          名数组，以及寄存器地址、位号、私有标志与锁，最后调用
 *          clock_hw_register。注册失败时释放刚分配的结构并返回错误指针，成功则
 *          返回内嵌的 clock_hw。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志，会与 CLK_IS_BASIC 相或
 * @param[in] reg 门控位所在寄存器
 * @param[in] bit_idx 门控位在寄存器中的位号
 * @param[in] clock_gate_flags 门控私有标志
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟硬件描述指针；参数非法或注册失败返回 ERR_PTR 编码的错误指针
 *
 * @note init 是栈上的局部 clock_init_data，其地址被存进 gate->hw.init，函数返回
 *       后该指针悬空，只因注册路径在返回前已同步读完 init 才没有立刻出错。
 *       属代码现状，本批仅登记不改。
 */
struct clock_hw *clock_hw_register_gate(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t bit_idx, uint8_t clock_gate_flags,
    spinlock_t *lock)
{
    struct clock_gate     *gate;
    struct clock_hw       *hw;
    struct clock_init_data init;
    int                    ret;

    if (clock_gate_flags & CLK_GATE_HIWORD_MASK) {
        if (bit_idx > 15) {
            pr_err("gate bit exceeds LOWORD field\n");
            return ERR_PTR(-EINVAL);
        }
    }

    /* allocate the gate */
    gate = kzalloc(sizeof(*gate), GFP_KERNEL);

    if (!gate) {
        return ERR_PTR(-ENOMEM);
    }

    init.name         = name;
    init.ops          = &clock_gate_ops;
    init.flags        = flags | CLK_IS_BASIC;
    init.parent_names = parent_name ? &parent_name : NULL;
    init.num_parents  = parent_name ? 1 : 0;

    /* struct clock_gate assignments */
    gate->reg         = reg;
    gate->bit_idx     = bit_idx;
    gate->flags       = clock_gate_flags;
    gate->lock        = lock;
    gate->hw.init     = &init;

    hw                = &gate->hw;
    ret               = clock_hw_register(dev, hw);

    if (ret) {
        kfree(gate);
        hw = ERR_PTR(ret);
    }

    return hw;
}

EXPORT_SYMBOL_GPL(clock_hw_register_gate);

/**
 * @brief 注册门控时钟并返回时钟句柄
 *
 * @details 转调 clock_hw_register_gate；失败时把硬件层的错误指针转换成
 *          struct clk 的错误指针返回，成功则返回内嵌的 clk 句柄。
 *
 * @param[in] dev 发起注册的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，为 NULL 表示没有父时钟
 * @param[in] flags 框架级标志
 * @param[in] reg 门控位所在寄存器
 * @param[in] bit_idx 门控位在寄存器中的位号
 * @param[in] clock_gate_flags 门控私有标志
 * @param[in] lock 保护该寄存器的共享自旋锁，可为 NULL
 * @return 成功返回时钟句柄；失败返回 ERR_PTR 编码的错误指针
 */
struct clk *clock_register_gate(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t bit_idx, uint8_t clock_gate_flags,
    spinlock_t *lock)
{
    struct clock_hw *hw;

    hw = clock_hw_register_gate(dev, name, parent_name, flags, reg, bit_idx, clock_gate_flags, lock);

    if (IS_ERR(hw)) {
        return ERR_CAST(hw);
    }

    return hw->clk;
}

EXPORT_SYMBOL_GPL(clock_register_gate);

/**
 * @brief 注销门控时钟并释放其上下文
 *
 * @details 先用 __clock_get_hw 把 clk 句柄换成 clock_hw，换不到就直接返回、
 *          不报错也不释放；取回 clock_gate 容器后先调 clock_unregister 摘除
 *          框架侧对象，再 kfree 释放容器。释放责任在本函数。
 *
 * @param[in] clk 要注销的时钟句柄
 */
void clock_unregister_gate(struct clk *clk)
{
    struct clock_gate *gate;
    struct clock_hw   *hw;

    hw = __clock_get_hw(clk);

    if (!hw) {
        return;
    }

    gate = to_clock_gate(hw);

    clock_unregister(clk);
    kfree(gate);
}

EXPORT_SYMBOL_GPL(clock_unregister_gate);

/**
 * @brief 按硬件描述注销门控时钟并释放其上下文
 *
 * @details 从 hw 取回 clock_gate 容器，调 clock_hw_unregister 摘除框架侧对象后
 *          kfree 释放容器。调用方不得再引用 hw。
 *
 * @param[in] hw 要注销的时钟硬件描述
 */
void clock_hw_unregister_gate(struct clock_hw *hw)
{
    struct clock_gate *gate;

    gate = to_clock_gate(hw);

    clock_hw_unregister(hw);
    kfree(gate);
}

EXPORT_SYMBOL_GPL(clock_hw_unregister_gate);
