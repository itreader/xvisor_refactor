/*
 * Copyright (c) 2014 MundoReader S.L.
 * Author: Heiko Stuebner <heiko@sntech.de>
 *
 * Copyright (c) 2016 Rockchip Electronics Co. Ltd.
 * Author: Xing Zheng <zhengxing@rock-chips.com>
 *
 * based on
 *
 * samsung/clk.c
 * Copyright (c) 2013 Samsung Electronics Co., Ltd.
 * Copyright (c) 2013 Linaro Ltd.
 * Author: Thomas Abraham <thomas.ab@samsung.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

/**
 * @file clk.c
 * @brief Rockchip 时钟驱动的公共注册骨架。
 *
 * 该文件不涉及具体 SoC 的时钟表，而是提供 SoC 描述文件共用的能力：
 * 时钟提供者上下文的创建与登记、按分支类型批量注册时钟、
 * 复合时钟与分数分频时钟的组装、以及关键时钟的保活。
 * 所有寄存器访问都基于提供者上下文中的 CRU 基地址与共享自旋锁。
 */
#include "clk.h"
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/mfd/syscon.h>
#include <linux/rational.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/slab.h>

/**
 * @brief 组装并注册一个由 mux、分频器、门控构成的复合时钟。
 *
 * 三类组件按需创建：父时钟多于一个才建 mux，并用「宽度位全 1」作为掩码，
 * 带 CLK_MUX_READ_ONLY 时改用只读操作表；gate 偏移非负才建门控并记录位号；
 * 分频位宽大于 0 才建分频器，分频偏移为 0 时与 mux 共用同一寄存器，
 * 带 CLK_DIVIDER_READ_ONLY 时改用只读操作表，并按需挂上分频表。
 * 三者都以传入的自旋锁互斥，最后交给 clock_register_composite 组合注册。
 *
 * 组件私有数据在注册成功后归时钟核心，随该时钟释放。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数，大于 1 才创建 mux。
 * @param[in] base CRU 寄存器组虚拟基地址。
 * @param[in] muxdiv_offset mux 与缺省分频器共用的寄存器偏移。
 * @param[in] mux_shift mux 位段起始位。
 * @param[in] mux_width mux 位段宽度。
 * @param[in] mux_flags mux 标志，带 CLK_MUX_READ_ONLY 时使用只读操作表。
 * @param[in] div_offset 分频寄存器偏移，为 0 时回退到 muxdiv_offset。
 * @param[in] div_shift 分频位段起始位。
 * @param[in] div_width 分频位段宽度，为 0 表示没有分频器。
 * @param[in] div_flags 分频器标志。
 * @param[in] div_table 分频表，可为空。
 * @param[in] gate_offset 门控寄存器偏移，负值表示没有门控。
 * @param[in] gate_shift 门控位号。
 * @param[in] gate_flags 门控标志。
 * @param[in] flags 复合时钟整体标志。
 * @param[in] lock 组件共用的自旋锁。
 * @return 成功返回时钟句柄，内存分配失败返回内存不足的错误指针。
 * @note 组合注册返回错误指针时未释放已分配的 mux、gate、div，存在内存泄漏；
 * 属代码现状，本批仅登记不改。
 */
static struct clk *rockchip_clock_register_branch(
    const char *name, const char *const *parent_names, uint8_t num_parents, void __iomem *base, int muxdiv_offset, uint8_t mux_shift,
    uint8_t mux_width, uint8_t mux_flags, int div_offset, uint8_t div_shift, uint8_t div_width, uint8_t div_flags, struct clock_div_table *div_table,
    int gate_offset, uint8_t gate_shift, uint8_t gate_flags, uint64_t flags, spinlock_t *lock)
{
    struct clk             *clk;
    struct clock_mux       *mux     = NULL;
    struct clock_gate      *gate    = NULL;
    struct clock_divider   *div     = NULL;
    const struct clock_ops *mux_ops = NULL, *div_ops = NULL, *gate_ops = NULL;

    if (num_parents > 1) {
        mux = kzalloc(sizeof(*mux), GFP_KERNEL);

        if (!mux) {
            return ERR_PTR(-ENOMEM);
        }

        mux->reg   = base + muxdiv_offset;
        mux->shift = mux_shift;
        mux->mask  = BIT(mux_width) - 1;
        mux->flags = mux_flags;
        mux->lock  = lock;
        mux_ops    = (mux_flags & CLK_MUX_READ_ONLY) ? &clock_mux_ro_ops : &clock_mux_ops;
    }

    if (gate_offset >= 0) {
        gate = kzalloc(sizeof(*gate), GFP_KERNEL);

        if (!gate) {
            goto err_gate;
        }

        gate->flags   = gate_flags;
        gate->reg     = base + gate_offset;
        gate->bit_idx = gate_shift;
        gate->lock    = lock;
        gate_ops      = &clock_gate_ops;
    }

    if (div_width > 0) {
        div = kzalloc(sizeof(*div), GFP_KERNEL);

        if (!div) {
            goto err_div;
        }

        div->flags = div_flags;

        if (div_offset) {
            div->reg = base + div_offset;
        } else {
            div->reg = base + muxdiv_offset;
        }

        div->shift = div_shift;
        div->width = div_width;
        div->lock  = lock;
        div->table = div_table;
        div_ops    = (div_flags & CLK_DIVIDER_READ_ONLY) ? &clock_divider_ro_ops : &clock_divider_ops;
    }

    clk = clock_register_composite(
        NULL, name, parent_names, num_parents, mux ? &mux->hw : NULL, mux_ops, div ? &div->hw : NULL, div_ops, gate ? &gate->hw : NULL, gate_ops,
        flags);

    return clk;
err_div:
    kfree(gate);
err_gate:
    kfree(mux);
    return ERR_PTR(-ENOMEM);
}

/**
 * @struct rockchip_clock_frac
 * @brief 分数分频时钟及其配套子时钟的容器。
 *
 * 门控与分数分频器直接内嵌，随容器一次分配；mux 用于描述分数分频器在父级
 * 多路选择器中的位置，仅在分支描述带子时钟时才启用。
 * 成员说明：
 * - clock_nb：挂在分数分频时钟上的频率变化通知块。
 * - div：内嵌的分数分频器，分子与分母各占 16 位。
 * - gate：内嵌的门控。
 * - mux：父级多路选择器的软件副本，用于在变频期间临时改选父时钟。
 * - mux_ops：访问 mux 的操作表。
 * - mux_frac_idx：分数分频器在父级 mux 中的父时钟下标，未找到时为负。
 * - rate_change_remuxed：标记变频前是否已经把 mux 临时切到分数分频器。
 * - rate_change_idx：变频前 mux 原本选中的父时钟下标，用于变频后还原。
 */
struct rockchip_clock_frac {
    struct notifier_block           clock_nb;
    struct clock_fractional_divider div;
    struct clock_gate               gate;

    struct clock_mux        mux;
    const struct clock_ops *mux_ops;
    int                     mux_frac_idx;

    bool rate_change_remuxed;
    int  rate_change_idx;
};

/**
 * @brief 由通知块反查分数分频时钟容器。
 *
 * 通知回调只能拿到内嵌通知块地址，故用 container_of 换算回外层结构。
 */
#define to_rockchip_clock_frac_nb(nb) container_of(nb, struct rockchip_clock_frac, clock_nb)

/**
 * @brief 在分数分频时钟变频期间临时切换父级多路选择器。
 *
 * 变化前事件中先读回 mux 当前父时钟下标并记下，如果不是分数分频器所在的那一路，
 * 就把 mux 切到分数分频器并置起「已重选」标记，保证变频真的作用在分数分频器上；
 * 变化后事件中若标记有效，则把 mux 还原到原来的父时钟并清标记。
 * 两个阶段都返回由错误码 0 转换出的通知结果。
 * @param[in] nb 挂在分数分频时钟上的通知块。
 * @param[in] event 通知事件类型，区分变化前与变化后。
 * @param[in] data 时钟通知数据，当前实现未使用。
 * @return 表示继续传递的通知结果。
 * @note 通知数据指针只在零恒假预处理分支内声明，随后的调试打印却仍然引用它；
 * 一旦打开调试输出编译开关，该引用会因变量未声明而编译失败；
 * 属代码现状，本批仅登记不改。
 */
static int rockchip_clock_frac_notifier_cb(struct notifier_block *nb, uint64_t event, void *data)
{
#if 0
    struct clock_notifier_data *ndata = data;
#endif
    struct rockchip_clock_frac *frac     = to_rockchip_clock_frac_nb(nb);
    struct clock_mux           *frac_mux = &frac->mux;
    int                         ret      = 0;

    pr_debug("%s: event %lu, old_rate %lu, new_rate: %lu\n", __func__, event, ndata->old_rate, ndata->new_rate);

    if (event == PRE_RATE_CHANGE) {
        frac->rate_change_idx = frac->mux_ops->get_parent(&frac_mux->hw);

        if (frac->rate_change_idx != frac->mux_frac_idx) {
            frac->mux_ops->set_parent(&frac_mux->hw, frac->mux_frac_idx);
            frac->rate_change_remuxed = 1;
        }
    } else if (event == POST_RATE_CHANGE) {
        /*
         * The POST_RATE_CHANGE notifier runs directly after the
         * divider clock is set in clock_change_rate, so we'll have
         * remuxed back to the original parent before clock_change_rate
         * reaches the mux itself.
         */
        if (frac->rate_change_remuxed) {
            frac->mux_ops->set_parent(&frac_mux->hw, frac->rate_change_idx);
            frac->rate_change_remuxed = 0;
        }
    }

    return notifier_from_errno(ret);
}

/**
 * @brief 为分数分频器挑选父频率并求出最接近的分子分母。
 *
 * 先取当前父时钟频率。名称含 uart 的时钟走特例：目标不超过 24 MHz 时直接把父频率
 * 定为 24 MHz，否则取分支描述中的父频率上限，未配置上限时用 480 MHz，然后跳到求比值。
 *
 * 其余时钟在两种情况下改从祖父时钟取频率：目标频率的 20 倍已超过父频率且父频率不能
 * 整除目标频率，或分支声明了父频率上限而当前父频率已超限。祖父时钟存在且超出上限时，
 * 先算需要几倍分频（向上取整）再据此压低父频率。若最终父频率仍不足目标频率的 20 倍，
 * 说明分数分频无法保证精度，打印告警并把分子置 0、分母置 1，退化为整数分频。
 *
 * 求比值前按「父频率除以目标频率减一」的最高有效位确定缩放量，缩放量超过分母位宽时
 * 把目标频率左移相应差值，使 rational_best_approximation 在分子分母各自位宽内不溢出，
 * 最终得到该位宽约束下最接近的分母与分子。
 * @param[in] hw 分数分频器对应的通用时钟硬件对象。
 * @param[in,out] rate 入参为目标频率，必要时被左移放大。
 * @param[out] parent_rate 输出选定的父频率。
 * @param[out] m 输出分子。
 * @param[out] n 输出分母。
 */
static void rockchip_fractional_approximation(struct clock_hw *hw, uint64_t rate, uint64_t *parent_rate, uint64_t *m, uint64_t *n)
{
    struct clock_fractional_divider *fd = to_clock_fd(hw);
    uint64_t                         p_rate, p_parent_rate;
    struct clock_hw                 *p_parent;
    uint64_t                         scale;
    uint32_t                         div;

    p_rate = clock_hw_get_rate(clock_hw_get_parent(hw));

    if (strstr(clock_hw_get_name(hw), "uart")) {
        if (rate <= 24000000) {
            *parent_rate = 24000000;
        } else {
            if (fd->max_prate) {
                *parent_rate = fd->max_prate;
            } else {
                *parent_rate = 480000000;
            }
        }

        goto frac_ration;
    }

    if (((rate * 20 > p_rate) && (p_rate % rate != 0)) || (fd->max_prate && fd->max_prate < p_rate)) {
        p_parent = clock_hw_get_parent(clock_hw_get_parent(hw));

        if (!p_parent) {
            *parent_rate = p_rate;
        } else {
            p_parent_rate = clock_hw_get_rate(p_parent);
            *parent_rate  = p_parent_rate;

            if (fd->max_prate && p_parent_rate > fd->max_prate) {
                div          = DIV_ROUND_UP(p_parent_rate, fd->max_prate);
                *parent_rate = p_parent_rate / div;
            }
        }

        if (*parent_rate < rate * 20) {
            pr_warn("%s p_rate(%ld) is low than rate(%ld)*20, use integer or half-div\n", clock_hw_get_name(hw), *parent_rate, rate);
            *m = 0;
            *n = 1;
            return;
        }
    }

frac_ration:
    /*
     * Get rate closer to *parent_rate to guarantee there is no overflow
     * for m and n. In the result it will be the nearest rate left shifted
     * by (scale - fd->nwidth) bits.
     */
    scale = fls_long(*parent_rate / rate - 1);

    if (scale > fd->nwidth) {
        rate <<= scale - fd->nwidth;
    }

    rational_best_approximation(rate, *parent_rate, GENMASK(fd->mwidth - 1, 0), GENMASK(fd->nwidth - 1, 0), m, n);
}

/**
 * @brief 注册分数分频时钟，并在需要时同步注册其父级多路选择器。
 *
 * 先校验 mux 偏移非负、子时钟类型只能是 mux，然后一次性分配容器。
 * 门控偏移非负时复用容器内的门控成员；分数分频器固定把分子放在第 16 位起的 16 位、
 * 分母放在第 0 位起的 16 位，并挂上本文件的逼近算法与父频率上限。
 * 组合注册时额外加上 CLK_SET_RATE_UNGATE，使变频过程中允许暂时打开门控。
 *
 * 若分支描述带子时钟，则先在该 mux 的父时钟名单里查找分数分频器的下标，
 * 用栈上的初始化描述把 mux 以「子时钟名字、子时钟标志加 CLK_SET_RATE_PARENT」
 * 单独注册为一个时钟并登记到查找表，最后把频率变化通知块挂到分数分频时钟上；
 * 找不到对应父时钟时只告警，不注册通知器。
 * 组合注册失败时释放容器并返回错误指针；子 mux 注册失败时仍返回已成功的分数分频时钟。
 * @param[in] ctx 时钟提供者上下文，用于登记子时钟的查找表。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] base CRU 寄存器组虚拟基地址。
 * @param[in] muxdiv_offset 分数分频器寄存器偏移，负值直接判为无效参数。
 * @param[in] div_flags 分频器标志。
 * @param[in] gate_offset 门控寄存器偏移，负值表示没有门控。
 * @param[in] gate_shift 门控位号。
 * @param[in] gate_flags 门控标志。
 * @param[in] flags 时钟整体标志。
 * @param[in] child 父级 mux 的分支描述，可为空。
 * @param[in] max_prate 父频率上限，0 表示不限制。
 * @param[in] lock 时钟共用的自旋锁。
 * @return 成功返回分数分频时钟句柄，参数非法或内存不足返回错误指针。
 */
static struct clk *rockchip_clock_register_frac_branch(
    struct rockchip_clock_provider *ctx, const char *name, const char *const *parent_names, uint8_t num_parents, void __iomem *base,
    int muxdiv_offset, uint8_t div_flags, int gate_offset, uint8_t gate_shift, uint8_t gate_flags, uint64_t flags,
    struct rockchip_clock_branch *child, uint64_t max_prate, spinlock_t *lock)
{
    struct rockchip_clock_frac      *frac;
    struct clk                      *clk;
    struct clock_gate               *gate    = NULL;
    struct clock_fractional_divider *div     = NULL;
    const struct clock_ops          *div_ops = NULL, *gate_ops = NULL;

    if (muxdiv_offset < 0) {
        return ERR_PTR(-EINVAL);
    }

    if (child && child->branch_type != branch_mux) {
        pr_err("%s: fractional child clock for %s can only be a mux\n", __func__, name);
        return ERR_PTR(-EINVAL);
    }

    frac = kzalloc(sizeof(*frac), GFP_KERNEL);

    if (!frac) {
        return ERR_PTR(-ENOMEM);
    }

    if (gate_offset >= 0) {
        gate          = &frac->gate;
        gate->flags   = gate_flags;
        gate->reg     = base + gate_offset;
        gate->bit_idx = gate_shift;
        gate->lock    = lock;
        gate_ops      = &clock_gate_ops;
    }

    div                = &frac->div;
    div->flags         = div_flags;
    div->reg           = base + muxdiv_offset;
    div->mshift        = 16;
    div->mwidth        = 16;
    div->mmask         = GENMASK(div->mwidth - 1, 0) << div->mshift;
    div->nshift        = 0;
    div->nwidth        = 16;
    div->nmask         = GENMASK(div->nwidth - 1, 0) << div->nshift;
    div->lock          = lock;
    div->approximation = rockchip_fractional_approximation;
    div->max_prate     = max_prate;
    div_ops            = &clock_fractional_divider_ops;

    clk                = clock_register_composite(
        NULL, name, parent_names, num_parents, NULL, NULL, &div->hw, div_ops, gate ? &gate->hw : NULL, gate_ops, flags | CLK_SET_RATE_UNGATE);

    if (IS_ERR(clk)) {
        kfree(frac);
        return clk;
    }

    if (child) {
        struct clock_mux      *frac_mux = &frac->mux;
        struct clock_init_data init;
        struct clk            *mux_clock;
        int                    i, ret;

        frac->mux_frac_idx = -1;

        for (i = 0; i < child->num_parents; i++) {
            if (!strcmp(name, child->parent_names[i])) {
                pr_debug("%s: found fractional parent in mux at pos %d\n", __func__, i);
                frac->mux_frac_idx = i;
                break;
            }
        }

        frac->mux_ops                = &clock_mux_ops;
        frac->clock_nb.notifier_call = rockchip_clock_frac_notifier_cb;

        frac_mux->reg                = base + child->muxdiv_offset;
        frac_mux->shift              = child->mux_shift;
        frac_mux->mask               = BIT(child->mux_width) - 1;
        frac_mux->flags              = child->mux_flags;
        frac_mux->lock               = lock;
        frac_mux->hw.init            = &init;

        init.name                    = child->name;
        init.flags                   = child->flags | CLK_SET_RATE_PARENT;
        init.ops                     = frac->mux_ops;
        init.parent_names            = child->parent_names;
        init.num_parents             = child->num_parents;

        mux_clock                    = clock_register(NULL, &frac_mux->hw);

        if (IS_ERR(mux_clock)) {
            return clk;
        }

        rockchip_clock_add_lookup(ctx, mux_clock, child->id);

        /* notifier on the fraction divider to catch rate changes */
        if (frac->mux_frac_idx >= 0) {
            ret = clock_notifier_register(clk, &frac->clock_nb);

            if (ret) {
                pr_err("%s: failed to register clock notifier for %s\n", __func__, name);
            }
        } else {
            pr_warn("%s: could not find %s as parent of %s, rate changes may not work\n", __func__, name, child->name);
        }
    }

    return clk;
}

/**
 * @brief 注册固定倍频分频时钟，可选附带门控。
 *
 * 门控偏移为 0 表示该时钟没有门控，此时直接以第一个父时钟名注册固定倍频时钟。
 * 否则先分配门控并填入偏移、位号与标志，再分配固定倍频结构记录倍频与分频系数，
 * 把两者组合注册成一个带门控的复合时钟；分配固定倍频结构失败时先释放门控。
 * 组合注册失败时释放两个结构并返回错误指针，成功时所有权移交时钟核心。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组，无门控时只取第一个。
 * @param[in] num_parents 父时钟个数。
 * @param[in] base CRU 寄存器组虚拟基地址。
 * @param[in] mult 倍频系数。
 * @param[in] div 分频系数。
 * @param[in] gate_offset 门控寄存器偏移，为 0 表示没有门控。
 * @param[in] gate_shift 门控位号。
 * @param[in] gate_flags 门控标志。
 * @param[in] flags 时钟整体标志。
 * @param[in] lock 门控使用的自旋锁。
 * @return 成功返回时钟句柄，失败返回错误指针。
 */
static struct clk *rockchip_clock_register_factor_branch(
    const char *name, const char *const *parent_names, uint8_t num_parents, void __iomem *base, uint32_t mult, uint32_t div, int gate_offset,
    uint8_t gate_shift, uint8_t gate_flags, uint64_t flags, spinlock_t *lock)
{
    struct clk                *clk;
    struct clock_gate         *gate = NULL;
    struct clock_fixed_factor *fix  = NULL;

    /* without gate, register a simple factor clock */
    if (gate_offset == 0) {
        return clock_register_fixed_factor(NULL, name, parent_names[0], flags, mult, div);
    }

    gate = kzalloc(sizeof(*gate), GFP_KERNEL);

    if (!gate) {
        return ERR_PTR(-ENOMEM);
    }

    gate->flags   = gate_flags;
    gate->reg     = base + gate_offset;
    gate->bit_idx = gate_shift;
    gate->lock    = lock;

    fix           = kzalloc(sizeof(*fix), GFP_KERNEL);

    if (!fix) {
        kfree(gate);
        return ERR_PTR(-ENOMEM);
    }

    fix->mult = mult;
    fix->div  = div;

    clk       = clock_register_composite(
        NULL, name, parent_names, num_parents, NULL, NULL, &fix->hw, &clock_fixed_factor_ops, &gate->hw, &clock_gate_ops, flags);

    if (IS_ERR(clk)) {
        kfree(fix);
        kfree(gate);
    }

    return clk;
}

/**
 * @brief 创建一片 CRU 的时钟提供者上下文。
 *
 * 先分配上下文，再按时钟总数分配时钟指针表并把每一项预置成「实体不存在」的错误指针，
 * 使尚未注册的编号也有确定语义。随后记录寄存器基地址、时钟表、设备节点，
 * 初始化共享自旋锁，并尝试按 phandle 从设备树取出 GRF 的 regmap；
 * 取不到时保留「延迟探测」错误指针，由后续访问时重试。
 * @param[in] np CRU 对应的设备节点。
 * @param[in] base CRU 寄存器组虚拟基地址。
 * @param[in] nr_clocks 该 CRU 管理的时钟个数。
 * @return 成功返回上下文指针，内存不足时打印错误并返回错误指针。
 */
struct rockchip_clock_provider *__init rockchip_clock_init(struct device_node *np, void __iomem *base, uint64_t nr_clocks)
{
    struct rockchip_clock_provider *ctx;
    struct clk                    **clock_table;
    int                             i;

    ctx = kzalloc(sizeof(struct rockchip_clock_provider), GFP_KERNEL);

    if (!ctx) {
        pr_err("%s: Could not allocate clock provider context\n", __func__);
        return ERR_PTR(-ENOMEM);
    }

    clock_table = kcalloc(nr_clocks, sizeof(struct clk *), GFP_KERNEL);

    if (!clock_table) {
        pr_err("%s: Could not allocate clock lookup table\n", __func__);
        goto err_free;
    }

    for (i = 0; i < nr_clocks; ++i) {
        clock_table[i] = ERR_PTR(-ENOENT);
    }

    ctx->reg_base             = base;
    ctx->clock_data.clks      = clock_table;
    ctx->clock_data.clock_num = nr_clocks;
    ctx->cru_node             = np;
    ctx->grf                  = ERR_PTR(-EPROBE_DEFER);
    spin_lock_init(&ctx->lock);
    ctx->grf = syscon_regmap_lookup_by_phandle(ctx->cru_node, "rockchip,grf");

    return ctx;

err_free:
    kfree(ctx);
    return ERR_PTR(-ENOMEM);
}

/**
 * @brief 把 CRU 登记为设备树中的时钟提供者。
 *
 * 以单表查询回调把上下文里的时钟表交给时钟框架，失败时打印无法登记提供者的错误。
 * 此时上下文内存仍由调用方持有，不在此释放。
 * @param[in] np CRU 对应的设备节点。
 * @param[in] ctx 已初始化好的时钟提供者上下文。
 */
void __init rockchip_clock_of_add_provider(struct device_node *np, struct rockchip_clock_provider *ctx)
{
    if (of_clock_add_provider(np, of_clock_src_onecell_get, &ctx->clock_data)) {
        pr_err("%s: could not register clk provider\n", __func__);
    }
}

/**
 * @brief 取得 CRU 关联的 GRF regmap，必要时重试查询。
 *
 * 上下文中保存的是错误指针时，说明创建阶段还没查到 GRF，这里按同样的 phandle
 * 再查一次并把结果写回上下文，实现延迟探测后的自动恢复。
 * @param[in] ctx 时钟提供者上下文。
 * @return GRF 的 regmap，查不到时仍为错误指针。
 */
struct regmap *rockchip_clock_get_grf(struct rockchip_clock_provider *ctx)
{
    if (IS_ERR(ctx->grf)) {
        ctx->grf = syscon_regmap_lookup_by_phandle(ctx->cru_node, "rockchip,grf");
    }

    return ctx->grf;
}

/**
 * @brief 把已注册时钟按编号登记进提供者的时钟表。
 *
 * 时钟表存在且编号非 0 时才写入；编号 0 被保留，不作为有效时钟索引使用。
 * @param[in] ctx 时钟提供者上下文。
 * @param[in] clk 已注册的时钟句柄。
 * @param[in] id 该时钟在设备树绑定中的编号。
 */
void rockchip_clock_add_lookup(struct rockchip_clock_provider *ctx, struct clk *clk, uint32_t id)
{
    if (ctx->clock_data.clks && id) {
        ctx->clock_data.clks[id] = clk;
    }
}

/**
 * @brief 按 SoC 的 PLL 描述表批量注册锁相环时钟。
 *
 * 逐项把类型、名称、父时钟、控制与模式寄存器偏移、锁定状态位移、频率表与标志
 * 转交给 PLL 注册函数，并把同一个 GRF 锁定偏移传给每一项。
 * 某项注册失败时只打印错误并继续处理表内其余 PLL，成功项按自身编号登记进查找表。
 * @param[in] ctx 时钟提供者上下文。
 * @param[in] list PLL 描述数组。
 * @param[in] nr_pll 数组元素个数。
 * @param[in] grf_lock_offset 锁定状态位于 GRF 时的寄存器偏移，适用于全部 PLL。
 */
void __init rockchip_clock_register_plls(struct rockchip_clock_provider *ctx, struct rockchip_pll_clock *list, uint32_t nr_pll, int grf_lock_offset)
{
    struct clk *clk;
    int         idx;

    for (idx = 0; idx < nr_pll; idx++, list++) {
        clk = rockchip_clock_register_pll(
            ctx, list->type, list->name, list->parent_names, list->num_parents, list->con_offset, grf_lock_offset, list->lock_shift,
            list->mode_offset, list->mode_shift, list->rate_table, list->flags, list->pll_flags);

        if (IS_ERR(clk)) {
            pr_err("%s: failed to register clock %s\n", __func__, list->name);
            continue;
        }

        rockchip_clock_add_lookup(ctx, clk, list->id);
    }
}

/**
 * @brief 按分支描述表批量注册 CRU 内的各类时钟。
 *
 * 逐项按分支类型分派：纯 mux、GRF 内的 mux、带表或不带表的分频器、分数分频、
 * 半整数分频、门控、复合时钟、MMC 相位时钟、反相器、固定倍频时钟各走对应的注册函数；
 * 门控分支额外加上 CLK_SET_RATE_PARENT，使改频率请求上溯父时钟。
 * 所有分支共用上下文的寄存器基地址与自旋锁。
 *
 * 分派后统一检查结果：句柄为空说明类型没有匹配到任何分支，打印未知类型错误；
 * 为错误指针说明注册失败，打印错误码；两种情况都跳到下一项继续，
 * 成功的时钟按描述中的编号登记进查找表。
 * @param[in] ctx 时钟提供者上下文。
 * @param[in] list 分支描述数组。
 * @param[in] nr_clock 数组元素个数。
 * @note DDR 时钟分支的处理语句位于零恒假预处理分支内，该类型实际不会被注册，
 * 句柄保持为空后按未知类型报错；属代码现状，本批仅登记不改。
 */
void __init rockchip_clock_register_branches(struct rockchip_clock_provider *ctx, struct rockchip_clock_branch *list, uint32_t nr_clock)
{
    struct clk *clk = NULL;
    uint32_t    idx;
    uint64_t    flags;

    for (idx = 0; idx < nr_clock; idx++, list++) {
        flags = list->flags;

        /* catch simple muxes */
        switch (list->branch_type) {
            case branch_mux:
                clk = clock_register_mux(
                    NULL, list->name, list->parent_names, list->num_parents, flags, ctx->reg_base + list->muxdiv_offset, list->mux_shift,
                    list->mux_width, list->mux_flags, &ctx->lock);
                break;

            case branch_muxgrf:
                clk = rockchip_clock_register_muxgrf(
                    list->name, list->parent_names, list->num_parents, flags, ctx->grf, list->muxdiv_offset, list->mux_shift, list->mux_width,
                    list->mux_flags);
                break;

            case branch_divider:
                if (list->div_table) {
                    clk = clock_register_divider_table(
                        NULL, list->name, list->parent_names[0], flags, ctx->reg_base + list->muxdiv_offset, list->div_shift, list->div_width,
                        list->div_flags, list->div_table, &ctx->lock);
                } else {
                    clk = clock_register_divider(
                        NULL, list->name, list->parent_names[0], flags, ctx->reg_base + list->muxdiv_offset, list->div_shift, list->div_width,
                        list->div_flags, &ctx->lock);
                }

                break;

            case branch_fraction_divider:
                clk = rockchip_clock_register_frac_branch(
                    ctx, list->name, list->parent_names, list->num_parents, ctx->reg_base, list->muxdiv_offset, list->div_flags, list->gate_offset,
                    list->gate_shift, list->gate_flags, flags, list->child, list->max_prate, &ctx->lock);
                break;

            case branch_half_divider:
                clk = rockchip_clock_register_halfdiv(
                    list->name, list->parent_names, list->num_parents, ctx->reg_base, list->muxdiv_offset, list->mux_shift, list->mux_width,
                    list->mux_flags, list->div_shift, list->div_width, list->div_flags, list->gate_offset, list->gate_shift, list->gate_flags, flags,
                    &ctx->lock);
                break;

            case branch_gate:
                flags |= CLK_SET_RATE_PARENT;

                clk = clock_register_gate(
                    NULL, list->name, list->parent_names[0], flags, ctx->reg_base + list->gate_offset, list->gate_shift, list->gate_flags,
                    &ctx->lock);
                break;

            case branch_composite:
                clk = rockchip_clock_register_branch(
                    list->name, list->parent_names, list->num_parents, ctx->reg_base, list->muxdiv_offset, list->mux_shift, list->mux_width,
                    list->mux_flags, list->div_offset, list->div_shift, list->div_width, list->div_flags, list->div_table, list->gate_offset,
                    list->gate_shift, list->gate_flags, flags, &ctx->lock);
                break;

            case branch_mmc:
                clk = rockchip_clock_register_mmc(
                    list->name, list->parent_names, list->num_parents, ctx->reg_base + list->muxdiv_offset, list->div_shift);
                break;

            case branch_inverter:
                clk = rockchip_clock_register_inverter(
                    list->name, list->parent_names, list->num_parents, ctx->reg_base + list->muxdiv_offset, list->div_shift, list->div_flags,
                    &ctx->lock);
                break;

            case branch_factor:
                clk = rockchip_clock_register_factor_branch(
                    list->name, list->parent_names, list->num_parents, ctx->reg_base, list->div_shift, list->div_width, list->gate_offset,
                    list->gate_shift, list->gate_flags, flags, &ctx->lock);
                break;

            case branch_ddrc:
#if 0
            clk = rockchip_clock_register_ddrclk(
                      list->name, list->flags,
                      list->parent_names, list->num_parents,
                      list->muxdiv_offset, list->mux_shift,
                      list->mux_width, list->div_shift,
                      list->div_width, list->div_flags,
                      ctx->reg_base);
#endif
                break;
        }

        /* none of the cases above matched */
        if (!clk) {
            pr_err("%s: unknown clock type %d\n", __func__, list->branch_type);
            continue;
        }

        if (IS_ERR(clk)) {
            pr_err("%s: failed to register clock %s: %ld\n", __func__, list->name, PTR_ERR(clk));
            continue;
        }

        rockchip_clock_add_lookup(ctx, clk, list->id);
    }
}

/**
 * @brief 注册 CPU 主频时钟并登记到查找表。
 *
 * 以提供者的寄存器基地址与自旋锁调用 CPU 时钟注册函数，把名称、父时钟、
 * 寄存器布局描述、频率表与表项个数原样转交。
 * 注册失败时打印错误码并直接返回，不做登记。
 * @param[in] ctx 时钟提供者上下文。
 * @param[in] lookup_id 该时钟在设备树绑定中的编号。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] reg_data CPU 时钟寄存器布局描述。
 * @param[in] rates 预置的频率档位表。
 * @param[in] nrates 频率档位个数。
 */
void __init rockchip_clock_register_armclk(
    struct rockchip_clock_provider *ctx, uint32_t lookup_id, const char *name, const char *const *parent_names, uint8_t num_parents,
    const struct rockchip_cpuclock_reg_data *reg_data, const struct rockchip_cpuclock_rate_table *rates, int nrates)
{
    struct clk *clk;

    clk = rockchip_clock_register_cpuclk(name, parent_names, num_parents, reg_data, rates, nrates, ctx->reg_base, &ctx->lock);

    if (IS_ERR(clk)) {
        pr_err("%s: failed to register clock %s: %ld\n", __func__, name, PTR_ERR(clk));
        return;
    }

    rockchip_clock_add_lookup(ctx, clk, lookup_id);
}

/**
 * @brief 让一批关键时钟在启动后保持使能。
 *
 * 逐个按名称在时钟框架中查找，找到即调用「准备并使能」把它打开。
 * 查找不到或使能失败都不做处理，因此该函数不保证每个名字都真的生效，
 * 只是尽力避免关键时钟被后续的自动关时钟机制关闭。
 * @param[in] clocks 时钟名称数组。
 * @param[in] nclocks 名称个数。
 */
void __init rockchip_clock_protect_critical(const char *const clocks[], int nclocks)
{
    int i;

    /* Protect the clocks that needs to stay on */
    for (i = 0; i < nclocks; i++) {
        struct clk *clk = __clock_lookup(clocks[i]);

        if (clk) {
            clock_prepare_enable(clk);
        }
    }
}

#if 0
static void __iomem *rst_base;
static uint32_t reg_restart;
static void (*cb_restart)(void);
/**
 * @brief 重启处理器回调：先调用外部回调，再向 CRU 写重启魔数。
 *
 * 若已登记回调则先执行它完成平台相关准备，随后向「基地址加重启寄存器偏移」写入
 * 固定魔数 0xfdb9 触发硬件复位，最后返回继续传递的通知结果。
 * 该函数及其依赖的静态变量整体处于零恒假预处理分支内，当前不参与编译。
 * @param[in] this 通知块自身。
 * @param[in] mode 重启模式，实现中未使用。
 * @param[in] cmd 附加命令，实现中未使用。
 * @return 若参与编译则恒返回 NOTIFY_DONE。
 */
static int rockchip_restart_notify(struct notifier_block *this,
                                   uint64_t mode, void *cmd)
{
    if (cb_restart)
        cb_restart();

    writel(0xfdb9, rst_base + reg_restart);
    return NOTIFY_DONE;
}

static struct notifier_block rockchip_restart_handler = {
    .notifier_call = rockchip_restart_notify,
    .priority = 128,
};
#endif

/**
 * @brief 注册基于 CRU 寄存器的重启处理器。
 *
 * 当前实现中函数体整体位于零恒假预处理分支内，编译后为空函数：
 * 既没有记录 CRU 基地址与重启寄存器偏移，也没有向重启框架登记处理器。
 * @param[in] ctx 时钟提供者上下文，实现中未使用。
 * @param[in] reg 触发重启的寄存器偏移，实现中未使用。
 * @param[in] cb 重启前调用的回调，实现中未使用。
 * @note 重启通知的注册被整体关闭，依赖 CRU 触发重启的路径实际不会生效；
 * 属代码现状，本批仅登记不改。
 */
void __init rockchip_register_restart_notifier(struct rockchip_clock_provider *ctx, uint32_t reg, void (*cb)(void))
{
#if 0
    int ret;

    rst_base = ctx->reg_base;
    reg_restart = reg;
    cb_restart = cb;
    ret = register_restart_handler(&rockchip_restart_handler);

    if (ret)
        pr_err("%s: cannot register restart handler, %d\n",
               __func__, ret);

#endif
}
