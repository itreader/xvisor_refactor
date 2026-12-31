/**
 * @file drivers/clk/rockchip/clk-cpu.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2014 MundoReader S.L.
 * Author: Heiko Stuebner <heiko@sntech.de>
 *
 * based on clk/samsung/clk-cpu.c
 * Copyright (c) 2014 Samsung Electronics Co., Ltd.
 * Author: Thomas Abraham <thomas.ab@samsung.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * A CPU clock is defined as a clock supplied to a CPU or a group of CPUs.
 * The CPU clock is typically derived from a hierarchy of clock
 * blocks which includes mux and divider blocks. There are a number of other
 * auxiliary clocks supplied to the CPU domain such as the debug blocks and AXI
 * clock for CPU domain. The rates of these auxiliary clocks are related to the
 * CPU clock rate and this relation is usually specified in the hardware manual
 * of the SoC or supplied after the SoC characterization.
 *
 * The below implementation of the CPU clock allows the rate changes of the CPU
 * clock and the corresponding rate changes of the auxillary clocks of the CPU
 * domain. The platform clock driver provides a clock register configuration
 * for each configurable rate which is then used to program the clock hardware
 * registers to acheive a fast co-oridinated rate change for all the CPU domain
 * clocks.
 *
 * On a rate change request for the CPU clock, the rate change is propagated
 * upto the PLL supplying the clock to the CPU domain clock blocks. While the
 * CPU domain PLL is reconfigured, the CPU domain clocks are driven using an
 * alternate clock source. If required, the alternate clock source is divided
 * down in order to keep the output clock rate within the previous OPP limits.
 */

/**
 * @file clk-cpu.c
 * @brief Rockchip CPU 主频时钟，支持在备用父时钟上安全变频。
 *
 * CPU 时钟由主父时钟（通常是 APLL）与备用父时钟（通常是 GPLL 或 24 MHz 晶振）经
 * 一个多路选择器和一级核心分频器供给。改变主父时钟频率时，先切到备用父时钟并
 * 视情况给核心分频器加压以压低频率，等主父时钟稳定后再切回主路并恢复分频设置，
 * 从而保证变频过程中 CPU 频率不超过原工作点。每个目标频率对应的分频寄存器值
 * 来自 SoC 提供的频率表。
 */
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/slab.h>
#include "clk.h"

/**
 * @struct rockchip_cpuclk
 * @brief CPU 主频时钟的私有数据。
 *
 * 内嵌时钟硬件对象与 mux 软件副本，同时持有备用父时钟、频率表与寄存器布局，
 * 并挂一个通知块到主父时钟上以便在其变频时介入。
 * 成员说明：
 * - hw：内嵌的通用时钟硬件对象。
 * - pll_hw：主父时钟（PLL）的通用硬件对象，用于开启或关闭升压恢复逻辑。
 * - cpu_mux：CPU 时钟自身多路选择器的软件副本。
 * - cpu_mux_ops：访问该 mux 的操作表。
 * - alt_parent：变频期间使用的备用父时钟句柄。
 * - reg_base：CRU 寄存器组虚拟基地址。
 * - clock_nb：挂在主父时钟上的频率变化通知块。
 * - rate_count：频率表中的档位数量。
 * - rate_table：频率档位表副本，注册时按档位数深拷贝，与调用方数组解耦。
 * - reg_data：CPU 时钟的寄存器偏移与位段描述。
 * - lock：保护核心分频器与 mux 读改写的自旋锁，由提供者传入。
 */
struct rockchip_cpuclk {
    struct clock_hw  hw;
    struct clock_hw *pll_hw;

    struct clock_mux        cpu_mux;
    const struct clock_ops *cpu_mux_ops;

    struct clk                              *alt_parent;
    void __iomem                            *reg_base;
    struct notifier_block                    clock_nb;
    uint32_t                                 rate_count;
    struct rockchip_cpuclock_rate_table     *rate_table;
    const struct rockchip_cpuclock_reg_data *reg_data;
    spinlock_t                              *lock;
};

/**
 * @brief 由通用时钟硬件对象反查 CPU 时钟私有数据。
 *
 * 宏展开为 container_of 调用，返回 rockchip_cpuclk 指针。
 */
#define to_rockchip_cpuclock_hw(hw) container_of(hw, struct rockchip_cpuclk, hw)
/**
 * @brief 由通知块反查 CPU 时钟私有数据。
 *
 * 通知回调只持有内嵌通知块地址，故用 container_of 换算回外层结构。
 */
#define to_rockchip_cpuclock_nb(nb) container_of(nb, struct rockchip_cpuclk, clock_nb)

/**
 * @brief 在频率表中查找与给定频率完全相等的档位。
 *
 * 从表头开始线性扫描，逐个比较档位的父频率字段，命中即返回该档位地址；
 * 不做四舍五入也不找最接近项，找不到返回空指针。
 * @param[in] cpuclk CPU 时钟私有数据，提供频率表与档位数。
 * @param[in] rate 目标频率。
 * @return 命中的档位指针，未命中返回空指针。
 */
static const struct rockchip_cpuclock_rate_table *rockchip_get_cpuclock_settings(struct rockchip_cpuclk *cpuclk, uint64_t rate)
{
    const struct rockchip_cpuclock_rate_table *rate_table = cpuclk->rate_table;
    int                                        i;

    for (i = 0; i < cpuclk->rate_count; i++) {
        if (rate == rate_table[i].prate) {
            return &rate_table[i];
        }
    }

    return NULL;
}

/**
 * @brief 按核心分频寄存器反算 CPU 时钟当前频率。
 *
 * 以宽松读方式取出核心配置寄存器，右移分频位段起始位后与掩码相与得到分频值，
 * 该值从 0 开始计数，故实际分频比为「值加一」，输出频率为父频率除以该分频比。
 * @param[in] hw CPU 时钟对应的通用时钟硬件对象。
 * @param[in] parent_rate 当前父时钟频率。
 * @return 反算出的 CPU 时钟频率。
 */
static uint64_t rockchip_cpuclock_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct rockchip_cpuclk                  *cpuclk   = to_rockchip_cpuclock_hw(hw);
    const struct rockchip_cpuclock_reg_data *reg_data = cpuclk->reg_data;
    uint32_t                                 clksel0  = readl_relaxed(cpuclk->reg_base + reg_data->core_reg);

    clksel0 >>= reg_data->div_core_shift;
    clksel0 &= reg_data->div_core_mask;
    return parent_rate / (clksel0 + 1);
}

static const struct clock_ops rockchip_cpuclock_ops = {
    .recalc_rate = rockchip_cpuclock_recalc_rate,
};

/**
 * @brief 把某个频率档位附带的分频寄存器值写进硬件。
 *
 * 备用父时钟此刻已生效，因此可以放心改写各级分频。逐个遍历档位中的寄存器值条目，
 * 偏移为 0 的条目视为占位而跳过，其余直接按「基地址加偏移」写入。
 * @param[in] cpuclk CPU 时钟私有数据，提供寄存器基地址。
 * @param[in] rate 目标频率档位，其中的寄存器值条目会被依次写入。
 */
static void rockchip_cpuclock_set_dividers(struct rockchip_cpuclk *cpuclk, const struct rockchip_cpuclock_rate_table *rate)
{
    int i;

    /* alternate parent is active now. set the dividers */
    for (i = 0; i < ARRAY_SIZE(rate->divs); i++) {
        const struct rockchip_cpuclock_clocksel *clksel = &rate->divs[i];

        if (!clksel->reg) {
            continue;
        }

        pr_debug("%s: setting reg 0x%x to 0x%x\n", __func__, clksel->reg, clksel->val);
        writel(clksel->val, cpuclk->reg_base + clksel->reg);
    }
}

/**
 * @brief 主父时钟变频前：切到备用父时钟并压低核心频率。
 *
 * 先在频率表中查新频率对应的档位，查不到说明是不支持的频率，打印错误并返回无效参数。
 * 随后开启主 PLL 的低频恢复逻辑，读取备用父时钟频率，并在关中断的自旋锁内操作寄存器。
 *
 * 若备用时钟快于原工作频率，需要先给核心分频器加压：分频值取「备用频率除以原频率」
 * 向上取整再减一，超过掩码时打印告警并钳到掩码值，然后用高 16 位写使能方式写入
 * 核心分频位段。接着把核心分频信息登记给升压逻辑，最后同样以高 16 位写使能方式
 * 把 mux 切到备用父时钟。
 * @param[in] cpuclk CPU 时钟私有数据。
 * @param[in] ndata 时钟通知数据，提供新旧频率。
 * @return 成功返回 0，频率不受支持返回负的错误码。
 * @note 频率表指针在函数开头查出后未被使用，实际分频值全部由现算结果决定；
 * 属代码现状，本批仅登记不改。
 */
static int rockchip_cpuclock_pre_rate_change(struct rockchip_cpuclk *cpuclk, struct clock_notifier_data *ndata)
{
    const struct rockchip_cpuclock_reg_data   *reg_data = cpuclk->reg_data;
    const struct rockchip_cpuclock_rate_table *rate;
    uint64_t                                   alt_prate, alt_div;
    uint64_t                                   flags;

    /* check validity of the new rate */
    rate = rockchip_get_cpuclock_settings(cpuclk, ndata->new_rate);

    if (!rate) {
        pr_err("%s: Invalid rate : %lu for cpuclk\n", __func__, ndata->new_rate);
        return -EINVAL;
    }

    rockchip_boost_enable_recovery_sw_low(cpuclk->pll_hw);

    alt_prate = clock_get_rate(cpuclk->alt_parent);

    spin_lock_irq_save(cpuclk->lock, flags);

    /*
     * If the old parent clock speed is less than the clock speed
     * of the alternate parent, then it should be ensured that at no point
     * the armclk speed is more than the old_rate until the dividers are
     * set.
     */
    if (alt_prate > ndata->old_rate) {
        /* calculate dividers */
        alt_div = DIV_ROUND_UP(alt_prate, ndata->old_rate) - 1;

        if (alt_div > reg_data->div_core_mask) {
            pr_warn("%s: limiting alt-divider %lu to %d\n", __func__, alt_div, reg_data->div_core_mask);
            alt_div = reg_data->div_core_mask;
        }

        pr_debug("%s: setting div %lu as alt-rate %lu > old-rate %lu\n", __func__, alt_div, alt_prate, ndata->old_rate);

        /* add dividers */
        writel(HIWORD_UPDATE(alt_div, reg_data->div_core_mask, reg_data->div_core_shift), cpuclk->reg_base + reg_data->core_reg);
    }

    rockchip_boost_add_core_div(cpuclk->pll_hw, alt_prate);

    /* select alternate parent */
    writel(HIWORD_UPDATE(reg_data->mux_core_alt, reg_data->mux_core_mask, reg_data->mux_core_shift), cpuclk->reg_base + reg_data->core_reg);

    spin_unlock_irq_restore(cpuclk->lock, flags);
    return 0;
}

/**
 * @brief 主父时钟变频后：切回主父时钟并恢复分频设置。
 *
 * 先查新频率对应的档位，查不到打印错误并返回无效参数。随后在关中断的自旋锁内：
 * 升频时先把档位的分频寄存器值写好，再以高 16 位写使能方式把 mux 切回主父时钟，
 * 并把核心分频器清零；降频时则在清零之后才写入档位分频值。
 * 最后关闭主 PLL 的低频恢复逻辑并解锁。
 * @param[in] cpuclk CPU 时钟私有数据。
 * @param[in] ndata 时钟通知数据，提供新旧频率。
 * @return 成功返回 0，频率不受支持返回负的错误码。
 */
static int rockchip_cpuclock_post_rate_change(struct rockchip_cpuclk *cpuclk, struct clock_notifier_data *ndata)
{
    const struct rockchip_cpuclock_reg_data   *reg_data = cpuclk->reg_data;
    const struct rockchip_cpuclock_rate_table *rate;
    uint64_t                                   flags;

    rate = rockchip_get_cpuclock_settings(cpuclk, ndata->new_rate);

    if (!rate) {
        pr_err("%s: Invalid rate : %lu for cpuclk\n", __func__, ndata->new_rate);
        return -EINVAL;
    }

    spin_lock_irq_save(cpuclk->lock, flags);

    if (ndata->old_rate < ndata->new_rate) {
        rockchip_cpuclock_set_dividers(cpuclk, rate);
    }

    /* re-mux to primary parent  */
    writel(HIWORD_UPDATE(reg_data->mux_core_main, reg_data->mux_core_mask, reg_data->mux_core_shift), cpuclk->reg_base + reg_data->core_reg);

    /* remove dividers */
    writel(HIWORD_UPDATE(0, reg_data->div_core_mask, reg_data->div_core_shift), cpuclk->reg_base + reg_data->core_reg);

    if (ndata->old_rate > ndata->new_rate) {
        rockchip_cpuclock_set_dividers(cpuclk, rate);
    }

    rockchip_boost_disable_recovery_sw(cpuclk->pll_hw);

    spin_unlock_irq_restore(cpuclk->lock, flags);
    return 0;
}

/**
 * @brief 主父时钟频率变化的分派入口。
 *
 * 打印事件与新老频率后，变化前事件交给前处理函数、变化后事件交给后处理函数，
 * 其它事件不做处理。最终把处理结果按负错误码转成通知返回值，
 * 使处理失败时能够中断整个变频流程。
 * @param[in] nb 挂在主父时钟上的通知块。
 * @param[in] event 通知事件类型。
 * @param[in] data 指向时钟通知数据的指针。
 * @return 由处理结果转换出的通知返回值。
 */
static int rockchip_cpuclock_notifier_cb(struct notifier_block *nb, uint64_t event, void *data)
{
    struct clock_notifier_data *ndata  = data;
    struct rockchip_cpuclk     *cpuclk = to_rockchip_cpuclock_nb(nb);
    int                         ret    = 0;

    pr_debug("%s: event %lu, old_rate %lu, new_rate: %lu\n", __func__, event, ndata->old_rate, ndata->new_rate);

    if (event == PRE_RATE_CHANGE) {
        ret = rockchip_cpuclock_pre_rate_change(cpuclk, ndata);
    } else if (event == POST_RATE_CHANGE) {
        ret = rockchip_cpuclock_post_rate_change(cpuclk, ndata);
    }

    return notifier_from_errno(ret);
}

/**
 * @brief 注册 CPU 主频时钟并挂接变频所需的时钟与通知器。
 *
 * 先要求至少两个父时钟，否则无法提供备用时钟而直接返回无效参数。分配私有数据后，
 * 用栈上的初始化描述把 CPU 时钟声明为只认主父时钟一路的时钟：
 * 有频率表时允许改频率向上传递，同时禁止核心自动改选父时钟并强制不缓存频率，
 * 保证每次反算都读硬件。
 *
 * 若布局描述给出主 PLL 名称，则按名称查找该时钟并取其硬件对象初始化升压逻辑；
 * 再按布局描述中的备用父时钟下标从入参数组查名、查找并上电该时钟；
 * 最后查出主父时钟并把通知块挂上去，使主父时钟变频时能介入。
 * 有频率表时按档位数深拷贝一份表，避免调用方数组被释放后失效。
 *
 * 全部就绪后注册时钟本身。任何一步失败都按标签逐级回退：注销通知器、
 * 释放频率表副本与私有数据，最终以错误码构造错误指针返回。
 * @param[in] name 时钟名称。
 * @param[in] parent_names 父时钟名字数组，下标含义由布局描述给出。
 * @param[in] num_parents 父时钟个数，至少为 2。
 * @param[in] reg_data CPU 时钟寄存器布局描述。
 * @param[in] rates 频率档位表，注册时被深拷贝。
 * @param[in] nrates 档位个数，为 0 表示不支持变频。
 * @param[in] reg_base CRU 寄存器组虚拟基地址。
 * @param[in] lock 保护寄存器操作的自旋锁。
 * @return 成功返回 CPU 时钟句柄，失败返回错误指针。
 * @note 备用父时钟上电成功后，若后续查找或注册失败，清理路径只释放内存，
 * 没有关闭该时钟，使能计数会泄漏；属代码现状，本批仅登记不改。
 */
struct clk *rockchip_clock_register_cpuclk(
    const char *name, const char *const *parent_names, uint8_t num_parents, const struct rockchip_cpuclock_reg_data *reg_data,
    const struct rockchip_cpuclock_rate_table *rates, int nrates, void __iomem *reg_base, spinlock_t *lock)
{
    struct rockchip_cpuclk *cpuclk;
    struct clock_init_data  init;
    struct clk             *clk, *cclk, *pll_clock;
    int                     ret;

    if (num_parents < 2) {
        pr_err("%s: needs at least two parent clocks\n", __func__);
        return ERR_PTR(-EINVAL);
    }

    cpuclk = kzalloc(sizeof(*cpuclk), GFP_KERNEL);

    if (!cpuclk) {
        return ERR_PTR(-ENOMEM);
    }

    init.name         = name;
    init.parent_names = &parent_names[reg_data->mux_core_main];
    init.num_parents  = 1;
    init.ops          = &rockchip_cpuclock_ops;

    /* only allow rate changes when we have a rate table */
    init.flags        = (nrates > 0) ? CLK_SET_RATE_PARENT : 0;

    /* disallow automatic parent changes by ccf */
    init.flags |= CLK_SET_RATE_NO_REPARENT;

    init.flags |= CLK_GET_RATE_NOCACHE;

    cpuclk->reg_base               = reg_base;
    cpuclk->lock                   = lock;
    cpuclk->reg_data               = reg_data;
    cpuclk->clock_nb.notifier_call = rockchip_cpuclock_notifier_cb;
    cpuclk->hw.init                = &init;

    if (reg_data->pll_name) {
        pll_clock = __clock_lookup(reg_data->pll_name);

        if (!pll_clock) {
            pr_err("%s: could not lookup pll clock: (%s)\n", __func__, reg_data->pll_name);
            ret = -EINVAL;
            goto free_cpuclk;
        }

        cpuclk->pll_hw = __clock_get_hw(pll_clock);
        rockchip_boost_init(cpuclk->pll_hw);
    }

    cpuclk->alt_parent = __clock_lookup(parent_names[reg_data->mux_core_alt]);

    if (!cpuclk->alt_parent) {
        pr_err("%s: could not lookup alternate parent: (%d)\n", __func__, reg_data->mux_core_alt);
        ret = -EINVAL;
        goto free_cpuclk;
    }

    ret = clock_prepare_enable(cpuclk->alt_parent);

    if (ret) {
        pr_err("%s: could not enable alternate parent\n", __func__);
        goto free_cpuclk;
    }

    clk = __clock_lookup(parent_names[reg_data->mux_core_main]);

    if (!clk) {
        pr_err("%s: could not lookup parent clock: (%d) %s\n", __func__, reg_data->mux_core_main, parent_names[reg_data->mux_core_main]);
        ret = -EINVAL;
        goto free_cpuclk;
    }

    ret = clock_notifier_register(clk, &cpuclk->clock_nb);

    if (ret) {
        pr_err("%s: failed to register clock notifier for %s\n", __func__, name);
        goto free_cpuclk;
    }

    if (nrates > 0) {
        cpuclk->rate_count = nrates;
        cpuclk->rate_table = kmemdup(rates, sizeof(*rates) * nrates, GFP_KERNEL);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!cpuclk->rate_table) {
            pr_err("%s: could not allocate memory for cpuclk rates\n", __func__);
            ret = -ENOMEM;
            goto unregister_notifier;
        }
    }

    cclk = clock_register(NULL, &cpuclk->hw);

    if (IS_ERR(cclk)) {
        pr_err("%s: could not register cpuclk %s\n", __func__, name);
        ret = PTR_ERR(cclk);
        goto free_rate_table;
    }

    return cclk;

free_rate_table:
    kfree(cpuclk->rate_table);
unregister_notifier:
    clock_notifier_unregister(clk, &cpuclk->clock_nb);
free_cpuclk:
    kfree(cpuclk);
    return ERR_PTR(ret);
}
