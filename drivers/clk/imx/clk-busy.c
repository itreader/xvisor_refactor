/**
 * @file drivers/clk/imx/clk-busy.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 arch/arm/mach-imx/clk-busy.c
 *
 * Copyright 2012 Freescale Semiconductor, Inc.
 * Copyright 2012 Linaro Ltd.
 *
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 *
 * @file clk-busy.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Freescale i.MX "busy" clock function helpers
 */

#include <imx-common.h>
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/slab.h>
#include "clk.h"

/**
 * @brief 轮询等待 busy 状态位清零
 *
 * 先以当前 jiffies 加 10 毫秒换算出的节拍数作为截止时刻，再循环用
 * readl_relaxed 读取寄存器并检查第 shift 位（即 1 左移 shift 位）是否仍为 1。
 * 一旦 time_after 判定已超过截止时刻就立即返回 -ETIMEDOUT，否则在 busy 位
 * 清零后返回 0。
 *
 * @param[in] reg 待轮询的状态寄存器虚拟地址
 * @param[in] shift busy 位在寄存器中的位号
 * @return 0 表示 busy 位已清零；-ETIMEDOUT 表示 10 毫秒内未等到清零
 */
static int clock_busy_wait(void __iomem *reg, uint8_t shift)
{
    uint64_t timeout = jiffies + msecs_to_jiffies(10);

    while (readl_relaxed(reg) & (1 << shift)) {
        if (time_after(jiffies, timeout)) {
            return -ETIMEDOUT;
        }
    }

    return 0;
}

/**
 * @struct clock_busy_divider
 * @brief 带 busy 等待的 i.MX 整数分频器
 *
 * 在通用 clock_divider 之外再记录一份 busy 状态寄存器，分频值写入后必须
 * 等硬件把 busy 位清零，时钟输出才算稳定。
 * - div：内嵌的通用分频器，承载寄存器、移位、位宽与自旋锁
 * - div_ops：指向通用分频器操作集，实际收窄与设频都转交给它
 * - reg：busy 状态寄存器虚拟地址
 * - shift：busy 位在 reg 中的位号
 */
struct clock_busy_divider {
    struct clock_divider    div;
    const struct clock_ops *div_ops;
    void __iomem           *reg;
    uint8_t                 shift;
};

/**
 * @brief 由硬件时钟句柄反查外层 busy 分频器
 *
 * 先用 container_of 从 hw 得到内嵌的 clock_divider，再以 div 成员为锚点
 * 取出外层的 clock_busy_divider。
 *
 * @param[in] hw 内嵌分频器的硬件时钟句柄
 * @return 外层 clock_busy_divider 指针
 */
static inline struct clock_busy_divider *to_clock_busy_divider(struct clock_hw *hw)
{
    struct clock_divider *div = container_of(hw, struct clock_divider, hw);

    return container_of(div, struct clock_busy_divider, div);
}

/**
 * @brief 计算 busy 分频器当前输出频率
 *
 * 自身不做任何运算，直接转交内嵌通用分频器的 recalc_rate，由它读取
 * 分频位段并按父频率除以分频值得到结果。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] parent_rate 父时钟频率（Hz）
 * @return 输出频率（Hz）
 */
static uint64_t clock_busy_divider_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_busy_divider *busy = to_clock_busy_divider(hw);

    return busy->div_ops->recalc_rate(&busy->div.hw, parent_rate);
}

/**
 * @brief 为目标频率挑选可实现的分频值
 *
 * 转交通用分频器的 round_rate 做整数分频取整，并通过 prate 回写该分频
 * 实际对应的父频率。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 期望输出频率（Hz）
 * @param[out] prate 回写实际采用的父频率（Hz）
 * @return 取整后的输出频率（Hz），负值表示无法满足
 */
static long clock_busy_divider_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct clock_busy_divider *busy = to_clock_busy_divider(hw);

    return busy->div_ops->round_rate(&busy->div.hw, rate, prate);
}

/**
 * @brief 写分频值并等待 busy 位清零
 *
 * 先调用内嵌通用分频器的 set_rate 写入新分频比；只有它返回 0 时才继续
 * 调用 clock_busy_wait 等待 busy 位清零，任一环节失败都把该负错误码
 * 原样返回。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 目标输出频率（Hz）
 * @param[in] parent_rate 父时钟频率（Hz）
 * @return 0 表示成功；否则为底层设频失败或等待超时的负错误码
 */
static int clock_busy_divider_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_busy_divider *busy = to_clock_busy_divider(hw);
    int                        ret;

    ret = busy->div_ops->set_rate(&busy->div.hw, rate, parent_rate);

    if (!ret) {
        ret = clock_busy_wait(busy->reg, busy->shift);
    }

    return ret;
}

/**
 * @brief busy 分频器对外的时钟操作集
 *
 * 只实现收窄、取整、设频三项；取父等未覆盖的成员保持为空，由时钟框架
 * 按缺省方式处理。
 */
static struct clock_ops clock_busy_divider_ops = {
    .recalc_rate = clock_busy_divider_recalc_rate,
    .round_rate  = clock_busy_divider_round_rate,
    .set_rate    = clock_busy_divider_set_rate,
};

/**
 * @brief 注册一个带 busy 等待的 i.MX 分频器时钟
 *
 * 依次填写内嵌分频器的寄存器、移位、位宽，固定用全局 imx_ccm_lock 保护，
 * 并把实际运算转交 clock_divider_ops。时钟带 CLK_SET_RATE_PARENT 标志，
 * 允许向上调整父时钟。内存归属：kzalloc 得到的 busy 结构在注册成功后由
 * 时钟框架长期持有，只有 clock_register 返回错误时才在此 kfree；栈上的
 * init 会被 clock_register 复制名称与父名，返回后不会悬空。
 *
 * @param[in] name 时钟名
 * @param[in] parent_name 唯一父时钟名
 * @param[in] reg 分频值所在寄存器
 * @param[in] shift 分频值起始位号
 * @param[in] width 分频值位宽
 * @param[in] busy_reg busy 状态寄存器
 * @param[in] busy_shift busy 位在 busy_reg 中的位号
 * @return 成功返回时钟句柄；内存不足返回 ERR_PTR(-ENOMEM)；注册失败时
 *         透传 clock_register 的错误指针
 */
struct clk *imx_clock_busy_divider(
    const char *name, const char *parent_name, void __iomem *reg, uint8_t shift, uint8_t width, void __iomem *busy_reg, uint8_t busy_shift)
{
    struct clock_busy_divider *busy;
    struct clk                *clk;
    struct clock_init_data     init;

    busy = kzalloc(sizeof(*busy), GFP_KERNEL);

    if (!busy) {
        return ERR_PTR(-ENOMEM);
    }

    busy->reg         = busy_reg;
    busy->shift       = busy_shift;

    busy->div.reg     = reg;
    busy->div.shift   = shift;
    busy->div.width   = width;
    busy->div.lock    = &imx_ccm_lock;
    busy->div_ops     = &clock_divider_ops;

    init.name         = name;
    init.ops          = &clock_busy_divider_ops;
    init.flags        = CLK_SET_RATE_PARENT;
    init.parent_names = &parent_name;
    init.num_parents  = 1;

    busy->div.hw.init = &init;

    clk               = clock_register(NULL, &busy->div.hw);

    if (IS_ERR(clk)) {
        kfree(busy);
    }

    return clk;
}

/**
 * @struct clock_busy_mux
 * @brief 带 busy 等待的 i.MX 多路选择器
 *
 * 在通用 clock_mux 之上记录 busy 状态寄存器，父源切换后需轮询 busy 位
 * 确认切换完成。
 * - mux：内嵌的通用多路选择器，承载寄存器、移位、掩码与自旋锁
 * - mux_ops：指向通用多路选择器操作集，取父与设父都转交给它
 * - reg：busy 状态寄存器虚拟地址
 * - shift：busy 位在 reg 中的位号
 */
struct clock_busy_mux {
    struct clock_mux        mux;
    const struct clock_ops *mux_ops;
    void __iomem           *reg;
    uint8_t                 shift;
};

/**
 * @brief 由硬件时钟句柄反查外层 busy 多路选择器
 *
 * 先由 hw 取得内嵌 clock_mux，再以 mux 成员为锚点取出外层 clock_busy_mux。
 *
 * @param[in] hw 内嵌多路选择器的硬件时钟句柄
 * @return 外层 clock_busy_mux 指针
 */
static inline struct clock_busy_mux *to_clock_busy_mux(struct clock_hw *hw)
{
    struct clock_mux *mux = container_of(hw, struct clock_mux, hw);

    return container_of(mux, struct clock_busy_mux, mux);
}

/**
 * @brief 读取当前选中的父源序号
 *
 * 直接转交通用多路选择器的 get_parent，由它按掩码从寄存器位段取出序号。
 *
 * @param[in] hw 硬件时钟句柄
 * @return 当前父源在父名数组中的下标
 */
static uint8_t clock_busy_mux_get_parent(struct clock_hw *hw)
{
    struct clock_busy_mux *busy = to_clock_busy_mux(hw);

    return busy->mux_ops->get_parent(&busy->mux.hw);
}

/**
 * @brief 切换父源并等待 busy 位清零
 *
 * 先调用通用多路选择器的 set_parent 写入新父源序号；仅当返回 0 时再
 * 轮询 busy 位，确保硬件完成切换。等待失败的 -ETIMEDOUT 会原样返回，
 * 此时寄存器已改写但硬件是否切换完成不确定。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] index 目标父源在父名数组中的下标
 * @return 0 表示成功；否则为设父失败或等待超时的负错误码
 */
static int clock_busy_mux_set_parent(struct clock_hw *hw, uint8_t index)
{
    struct clock_busy_mux *busy = to_clock_busy_mux(hw);
    int                    ret;

    ret = busy->mux_ops->set_parent(&busy->mux.hw, index);

    if (!ret) {
        ret = clock_busy_wait(busy->reg, busy->shift);
    }

    return ret;
}

/**
 * @brief busy 多路选择器对外的时钟操作集
 *
 * 仅覆盖取父与设父两项，频率相关操作保持为空。
 */
static struct clock_ops clock_busy_mux_ops = {
    .get_parent = clock_busy_mux_get_parent,
    .set_parent = clock_busy_mux_set_parent,
};

/**
 * @brief 注册一个带 busy 等待的 i.MX 多路选择器时钟
 *
 * 用位宽 width 计算掩码（1 左移 width 位再减一），移位与寄存器填入内嵌
 * 的 clock_mux，锁固定为全局 imx_ccm_lock，实际读写转交 clock_mux_ops。
 * 内存归属：kzalloc 得到的 busy 结构注册成功后归时钟框架所有，仅注册
 * 失败路径在此 kfree；init 为栈上临时结构，其父名数组会被 clock_register
 * 逐项复制。
 *
 * @param[in] name 时钟名
 * @param[in] reg 父源选择位所在寄存器
 * @param[in] shift 父源选择位起始位号
 * @param[in] width 父源选择位宽
 * @param[in] busy_reg busy 状态寄存器
 * @param[in] busy_shift busy 位在 busy_reg 中的位号
 * @param[in] parent_names 父时钟名数组
 * @param[in] num_parents 父时钟个数，同时决定父名数组长度
 * @return 成功返回时钟句柄；内存不足返回 ERR_PTR(-ENOMEM)；注册失败时
 *         透传 clock_register 的错误指针
 */
struct clk *imx_clock_busy_mux(
    const char *name, void __iomem *reg, uint8_t shift, uint8_t width, void __iomem *busy_reg, uint8_t busy_shift, const char **parent_names,
    int num_parents)
{
    struct clock_busy_mux *busy;
    struct clk            *clk;
    struct clock_init_data init;

    busy = kzalloc(sizeof(*busy), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!busy) {
        return ERR_PTR(-ENOMEM);
    }

    busy->reg         = busy_reg;
    busy->shift       = busy_shift;

    busy->mux.reg     = reg;
    busy->mux.shift   = shift;
    busy->mux.mask    = BIT(width) - 1;
    busy->mux.lock    = &imx_ccm_lock;
    busy->mux_ops     = &clock_mux_ops;

    init.name         = name;
    init.ops          = &clock_busy_mux_ops;
    init.flags        = 0;
    init.parent_names = parent_names;
    init.num_parents  = num_parents;

    busy->mux.hw.init = &init;

    clk               = clock_register(NULL, &busy->mux.hw);

    if (IS_ERR(clk)) {
        kfree(busy);
    }

    return clk;
}
