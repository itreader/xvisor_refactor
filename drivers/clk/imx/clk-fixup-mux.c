/**
 * @file drivers/clk/imx/clk-fixup-mux.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 arch/arm/mach-imx/clk-fixup-mux.c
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
 * @file clk-fixup-mux.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Freescale i.MX "fixup" clock function helpers
 */

#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/slab.h>
#include "clk.h"

/**
 * @brief 由硬件时钟句柄取回内嵌的通用多路选择器
 *
 * 纯粹的 container_of 包装，不做任何合法性检查。
 */
#define to_clock_mux(_hw) container_of(_hw, struct clock_mux, hw)

/**
 * @struct clock_fixup_mux
 * @brief 带写值修正钩子的 i.MX 多路选择器
 *
 * 是通用 clock_mux 的子类，切换父源前把待写值交给 fixup 钩子换算，适配
 * 读编码与写编码不一致的选择位段。
 * - mux：内嵌的通用多路选择器，承载寄存器、移位、掩码与自旋锁
 * - ops：指向通用多路选择器操作集，取父操作转交给它
 * - fixup：写值修正钩子，入参是待写入值的指针，就地修改
 */
struct clock_fixup_mux {
    struct clock_mux        mux;
    const struct clock_ops *ops;
    void (*fixup)(uint32_t *val);
};

/**
 * @brief 由硬件时钟句柄反查外层修正多路选择器
 *
 * 先用 to_clock_mux 得到内嵌的 clock_mux，再以 mux 成员为锚点取出外层
 * 的 clock_fixup_mux。
 *
 * @param[in] hw 内嵌多路选择器的硬件时钟句柄
 * @return 外层 clock_fixup_mux 指针
 */
static inline struct clock_fixup_mux *to_clock_fixup_mux(struct clock_hw *hw)
{
    struct clock_mux *mux = to_clock_mux(hw);

    return container_of(mux, struct clock_fixup_mux, mux);
}

/**
 * @brief 读取当前父源序号
 *
 * 直接转交通用多路选择器的 get_parent，由它按掩码从寄存器位段取值。
 *
 * @param[in] hw 硬件时钟句柄
 * @return 当前父源在父名数组中的下标
 */
static uint8_t clock_fixup_mux_get_parent(struct clock_hw *hw)
{
    struct clock_fixup_mux *fixup_mux = to_clock_fixup_mux(hw);

    return fixup_mux->ops->get_parent(&fixup_mux->mux.hw);
}

/**
 * @brief 切换父源，写前先做编码修正
 *
 * 在 mux->lock 的中断保存临界区里读寄存器，清掉移位后的掩码位段，填入新
 * 父源序号，调用 fixup 钩子换算编码后整字写回，最后恢复中断。只写寄存器，
 * 不校验 index 是否小于父时钟个数。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] index 目标父源在父名数组中的下标
 * @return 恒为 0
 */
static int clock_fixup_mux_set_parent(struct clock_hw *hw, uint8_t index)
{
    struct clock_fixup_mux *fixup_mux = to_clock_fixup_mux(hw);
    struct clock_mux       *mux       = to_clock_mux(hw);
    uint64_t                flags     = 0;
    uint32_t                val;

    spin_lock_irq_save(mux->lock, flags);

    val = readl(mux->reg);
    val &= ~(mux->mask << mux->shift);
    val |= index << mux->shift;
    fixup_mux->fixup(&val);
    writel(val, mux->reg);

    spin_unlock_irq_restore(mux->lock, flags);

    return 0;
}

/**
 * @brief 修正多路选择器对外的时钟操作集
 *
 * 只覆盖取父与设父，频率相关操作保持为空。
 */
static const struct clock_ops clock_fixup_mux_ops = {
    .get_parent = clock_fixup_mux_get_parent,
    .set_parent = clock_fixup_mux_set_parent,
};

/**
 * @brief 注册一个带写值修正的 i.MX 多路选择器时钟
 *
 * 先拒绝空 fixup 钩子（返回 ERR_PTR(-EINVAL)），再按位宽 width 算出掩码
 * （1 左移 width 位再减一），把寄存器、移位、掩码填入内嵌 clock_mux，锁固定
 * 为全局 imx_ccm_lock，取父操作交给 clock_mux_ops。内存归属：kzalloc 得到
 * 的结构注册成功后归时钟框架所有，只有 clock_register 失败时才在此 kfree；
 * 父名数组由 clock_register 逐项复制。
 *
 * @param[in] name 时钟名
 * @param[in] reg 父源选择位所在寄存器
 * @param[in] shift 父源选择位起始位号
 * @param[in] width 父源选择位宽
 * @param[in] parents 父时钟名数组
 * @param[in] num_parents 父时钟个数
 * @param[in] fixup 写值修正钩子，不可为空
 * @return 成功返回时钟句柄；钩子为空返回 ERR_PTR(-EINVAL)，内存不足返回
 *         ERR_PTR(-ENOMEM)，其余错误由 clock_register 透传
 */
struct clk *imx_clock_fixup_mux(
    const char *name, void __iomem *reg, uint8_t shift, uint8_t width, const char **parents, int num_parents, void (*fixup)(uint32_t *val))
{
    struct clock_fixup_mux *fixup_mux;
    struct clk             *clk;
    struct clock_init_data  init;

    if (!fixup) {
        return ERR_PTR(-EINVAL);
    }

    fixup_mux = kzalloc(sizeof(*fixup_mux), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!fixup_mux) {
        return ERR_PTR(-ENOMEM);
    }

    init.name              = name;
    init.ops               = &clock_fixup_mux_ops;
    init.parent_names      = parents;
    init.num_parents       = num_parents;
    init.flags             = 0;

    fixup_mux->mux.reg     = reg;
    fixup_mux->mux.shift   = shift;
    fixup_mux->mux.mask    = BIT(width) - 1;
    fixup_mux->mux.lock    = &imx_ccm_lock;
    fixup_mux->mux.hw.init = &init;
    fixup_mux->ops         = &clock_mux_ops;
    fixup_mux->fixup       = fixup;

    clk                    = clock_register(NULL, &fixup_mux->mux.hw);

    if (IS_ERR(clk)) {
        kfree(fixup_mux);
    }

    return clk;
}
