/**
 * @file drivers/clk/imx/clk-fixup-div.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 arch/arm/mach-imx/clk-fixup-div.c
 *
 * Copyright (C) 2013 Freescale Semiconductor, Inc.
 *
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 *
 * @file clk-fixup-div.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Freescale i.MX "fixup" clock function helpers
 */

#include <imx-common.h>
#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/slab.h>
#include "clk.h"

/**
 * @brief 由硬件时钟句柄取回内嵌的通用分频器
 *
 * 纯粹的 container_of 包装，不做任何合法性检查。
 */
#define to_clock_div(_hw) container_of(_hw, struct clock_divider, hw)
/**
 * @brief 按分频器位宽算出掩码
 *
 * 展开为 (1 左移 width 位) 再减一，结果是不带括号的立即数表达式，因此调用处
 * 必须自己加括号；width 达到 31 时左移会触及有符号整数的符号位。
 */
#define div_mask(d)       ((1 << (d->width)) - 1)

/**
 * @struct clock_fixup_div
 * @brief 带写值修正钩子的 i.MX 整数分频器
 *
 * 是通用 clock_divider 的子类，写寄存器之前先把待写值交给 fixup 钩子换算，
 * 用于那些读编码与写编码不一致的寄存器字段。
 * - divider：内嵌的通用分频器，承载寄存器、移位、位宽与自旋锁
 * - ops：指向通用分频器操作集，收窄与取整直接转交给它
 * - fixup：写值修正钩子，入参是待写入值的指针，就地修改
 */
struct clock_fixup_div {
    struct clock_divider    divider;
    const struct clock_ops *ops;
    void (*fixup)(uint32_t *val);
};

/**
 * @brief 由硬件时钟句柄反查外层修正分频器
 *
 * 先用 to_clock_div 得到内嵌的 clock_divider，再以 divider 成员为锚点取出
 * 外层的 clock_fixup_div。
 *
 * @param[in] hw 内嵌分频器的硬件时钟句柄
 * @return 外层 clock_fixup_div 指针
 */
static inline struct clock_fixup_div *to_clock_fixup_div(struct clock_hw *hw)
{
    struct clock_divider *divider = to_clock_div(hw);

    return container_of(divider, struct clock_fixup_div, divider);
}

/**
 * @brief 计算修正分频器当前输出频率
 *
 * 不做修正，直接转交内嵌通用分频器的 recalc_rate，由它读位段并做父频率
 * 除以分频值的整数运算。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] parent_rate 父时钟频率（Hz）
 * @return 输出频率（Hz）
 */
static uint64_t clock_fixup_div_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_fixup_div *fixup_div = to_clock_fixup_div(hw);

    return fixup_div->ops->recalc_rate(&fixup_div->divider.hw, parent_rate);
}

/**
 * @brief 为期望频率挑选分频值并回写父频率
 *
 * 转交通用分频器的 round_rate 完成整数取整，并通过 prate 回写该分频对应
 * 的父频率，便于上层再向父时钟提需求。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 期望输出频率（Hz）
 * @param[out] prate 回写实际采用的父频率（Hz）
 * @return 取整后的输出频率（Hz），负值表示无法满足
 */
static long clock_fixup_div_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct clock_fixup_div *fixup_div = to_clock_fixup_div(hw);

    return fixup_div->ops->round_rate(&fixup_div->divider.hw, rate, prate);
}

/**
 * @brief 写入分频值，写前先做编码修正
 *
 * 用 do_div 求 parent_rate 除以 rate 的余数得到分频数，减一换成从零开始
 * 的寄存器值；超过掩码时钳到最大值。随后在 div->lock 的中断保存临界区里
 * 读寄存器、清掉移位后的掩码位段、填入新值，调用 fixup 钩子换算编码，
 * 再整字写回，最后恢复中断。target 大于父频率时余数为 0，减一会回绕成
 * 全 1 并被钳成最大分频。函数恒返回 0，不报告硬件是否接受该分频。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 目标输出频率（Hz）
 * @param[in] parent_rate 父时钟频率（Hz），按值传入并被 do_div 就地修改
 * @return 恒为 0
 */
static int clock_fixup_div_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_fixup_div *fixup_div = to_clock_fixup_div(hw);
    struct clock_divider   *div       = to_clock_div(hw);
    uint32_t                divider, value;
    uint64_t                flags = 0;
    uint32_t                val;

    divider = do_div(parent_rate, rate);

    /* Zero based divider */
    value   = divider - 1;

    if (value > div_mask(div)) {
        value = div_mask(div);
    }

    spin_lock_irq_save(div->lock, flags);

    val = readl(div->reg);
    val &= ~(div_mask(div) << div->shift);
    val |= value << div->shift;
    fixup_div->fixup(&val);
    writel(val, div->reg);

    spin_unlock_irq_restore(div->lock, flags);

    return 0;
}

/**
 * @brief 修正分频器对外的时钟操作集
 *
 * 三项频率相关操作全部有实现，父源相关操作保持为空。
 */
static const struct clock_ops clock_fixup_div_ops = {
    .recalc_rate = clock_fixup_div_recalc_rate,
    .round_rate  = clock_fixup_div_round_rate,
    .set_rate    = clock_fixup_div_set_rate,
};

/**
 * @brief 注册一个带写值修正的 i.MX 分频器时钟
 *
 * 先拒绝空 fixup 钩子（返回 ERR_PTR(-EINVAL)），再分配并填写内嵌分频器的
 * 寄存器、移位、位宽，锁固定为全局 imx_ccm_lock，底层运算交给
 * clock_divider_ops。时钟带 CLK_SET_RATE_PARENT；parent 为空时父名数组
 * 置空且父时钟数记 0。内存归属：kzalloc 得到的结构在注册成功后由时钟框架
 * 长期持有，只有 clock_register 失败时才在此 kfree。
 *
 * @param[in] name 时钟名
 * @param[in] parent 父时钟名，可为空表示无父时钟
 * @param[in] reg 分频值所在寄存器
 * @param[in] shift 分频值起始位号
 * @param[in] width 分频值位宽
 * @param[in] fixup 写值修正钩子，不可为空
 * @return 成功返回时钟句柄；钩子为空返回 ERR_PTR(-EINVAL)，内存不足返回
 *         ERR_PTR(-ENOMEM)，其余错误由 clock_register 透传
 */
struct clk *imx_clock_fixup_divider(
    const char *name, const char *parent, void __iomem *reg, uint8_t shift, uint8_t width, void (*fixup)(uint32_t *val))
{
    struct clock_fixup_div *fixup_div;
    struct clk             *clk;
    struct clock_init_data  init;

    if (!fixup) {
        return ERR_PTR(-EINVAL);
    }

    fixup_div = kzalloc(sizeof(*fixup_div), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!fixup_div) {
        return ERR_PTR(-ENOMEM);
    }

    init.name                  = name;
    init.ops                   = &clock_fixup_div_ops;
    init.flags                 = CLK_SET_RATE_PARENT;
    init.parent_names          = parent ? &parent : NULL;
    init.num_parents           = parent ? 1 : 0;

    fixup_div->divider.reg     = reg;
    fixup_div->divider.shift   = shift;
    fixup_div->divider.width   = width;
    fixup_div->divider.lock    = &imx_ccm_lock;
    fixup_div->divider.hw.init = &init;
    fixup_div->ops             = &clock_divider_ops;
    fixup_div->fixup           = fixup;

    clk                        = clock_register(NULL, &fixup_div->divider.hw);

    if (IS_ERR(clk)) {
        kfree(fixup_div);
    }

    return clk;
}
