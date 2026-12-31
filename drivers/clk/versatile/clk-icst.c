/**
 * @file drivers/clk/versatile/clk-icst.c
 * @brief 中文简要说明
 */
/*
 * Driver for the ICST307 VCO clock found in the ARM Reference designs.
 * We wrap the custom interface from <asm/hardware/icst.h> into the generic
 * clock framework.
 *
 * Copyright (C) 2012 Linus Walleij
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * TODO: when all ARM reference designs are migrated to generic clocks, the
 * ICST clock code from the ARM tree should probably be merged into this
 * file.
 */

/**
 * @file clk-icst.c
 * @brief ARM 参考设计板上的 ICST307 VCO 时钟驱动
 *
 * 把 asm/hardware/icst.h 提供的 VCO 换算接口包装成通用时钟框架的
 * clock_ops，实现频率重算、取整与寄存器写入。
 */

#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/err.h>
#include <linux/io.h>

#include "clk-icst.h"

/**
 * @struct clock_icst
 * @brief ICST VCO 时钟的私有上下文
 *
 * 内嵌 clock_hw 以便由通用时钟框架反查，其余字段描述该实例的寄存器
 * 位置、参数表与最近一次计算出的频率。
 *
 * - hw：通用时钟硬件描述，必须为首成员
 * - vcoreg：VCO 控制寄存器映射地址
 * - lockreg：VCO 解锁/加锁寄存器映射地址
 * - params：从描述符克隆出的 ICST 参数表，ref 字段会被运行时更新
 * - rate：最近一次重算或设置得到的频率
 */
struct clock_icst {
    struct clock_hw     hw;
    void __iomem       *vcoreg;
    void __iomem       *lockreg;
    struct icst_params *params;
    uint64_t            rate;
};

#define to_icst(_hw) container_of(_hw, struct clock_icst, hw)

/**
 * @brief 从 VCO 寄存器解出 ICST 的 V/R/S 字段
 *
 * @details 低 9 位为 VCO 分频比 v，9..15 位为参考分频比 r，16..17 位为
 *          输出分频选择 s，其余位忽略。
 *
 * @param[in] vcoreg VCO 控制寄存器映射地址
 * @return 组装好的 ICST VCO 参数
 */
static struct icst_vco vco_get(void __iomem *vcoreg)
{
    uint32_t        val;
    struct icst_vco vco;

    val   = readl(vcoreg);
    vco.v = val & 0x1ff;
    vco.r = (val >> 9) & 0x7f;
    vco.s = (val >> 16) & 03;
    return vco;
}

/**
 * @brief 把 V/R/S 字段写入 VCO 寄存器
 *
 * @details 先读回寄存器并保留低 19 位以外的原有内容，再拼入 v、r 左移 9 位、
 *          s 左移 16 位；写前向 lockreg 写入魔数 0xa05f 解锁，写完写 0 重新加锁。
 *
 * @param[in] lockreg VCO 解锁/加锁寄存器映射地址
 * @param[in] vcoreg  VCO 控制寄存器映射地址
 * @param[in] vco     要提交的 V/R/S 参数
 */
static void vco_set(void __iomem *lockreg, void __iomem *vcoreg, struct icst_vco vco)
{
    uint32_t val;

    val = readl(vcoreg) & ~0x7ffff;
    val |= vco.v | (vco.r << 9) | (vco.s << 16);

    /* This magic unlocks the VCO so it can be controlled */
    writel(0xa05f, lockreg);
    writel(val, vcoreg);
    /* This locks the VCO again */
    writel(0, lockreg);
}

/**
 * @brief 按寄存器当前设置重算输出频率
 *
 * @details parent_rate 非 0 时先刷新参数表的参考频率；随后读取 VCO 寄存器，
 *          用 icst_hz() 换算频率并缓存到实例的 rate 字段。
 *
 * @param[in] hw          时钟硬件描述，用于反查 clock_icst
 * @param[in] parent_rate 父时钟频率；0 表示沿用参数表中的参考频率
 * @return 重算得到的频率
 */
static uint64_t icst_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_icst *icst = to_icst(hw);
    struct icst_vco    vco;

    if (parent_rate) {
        icst->params->ref = parent_rate;
    }

    vco        = vco_get(icst->vcoreg);
    icst->rate = icst_hz(icst->params, vco);
    return icst->rate;
}

/**
 * @brief 计算最接近目标频率的可实现频率
 *
 * @details 用 icst_hz_to_vco() 反解 V/R/S，再正算回频率。本实现既不读取也不
 *          更新参数表中的参考频率，prate 仅用于满足接口签名。
 *
 * @param[in] hw    时钟硬件描述
 * @param[in] rate  目标频率
 * @param[in] prate 父时钟频率，本实现未使用
 * @return 最接近的可实现频率
 */
static long icst_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct clock_icst *icst = to_icst(hw);
    struct icst_vco    vco;

    vco = icst_hz_to_vco(icst->params, rate);
    return icst_hz(icst->params, vco);
}

/**
 * @brief 设置输出频率
 *
 * @details parent_rate 非 0 时刷新参考频率；用 icst_hz_to_vco() 反解 V/R/S，
 *          缓存理论频率后经 vco_set() 解锁并写入寄存器。硬件是否接受该设置
 *          不被检查。
 *
 * @param[in] hw          时钟硬件描述
 * @param[in] rate        目标频率
 * @param[in] parent_rate 父时钟频率；0 表示沿用参数表
 * @return 恒返回 0
 */
static int icst_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_icst *icst = to_icst(hw);
    struct icst_vco    vco;

    if (parent_rate) {
        icst->params->ref = parent_rate;
    }

    vco        = icst_hz_to_vco(icst->params, rate);
    icst->rate = icst_hz(icst->params, vco);
    vco_set(icst->lockreg, icst->vcoreg, vco);
    return 0;
}

/**
 * @brief ICST VCO 时钟的操作集
 */
static const struct clock_ops icst_ops = {
    .recalc_rate = icst_recalc_rate,
    .round_rate  = icst_round_rate,
    .set_rate    = icst_set_rate,
};

/**
 * @brief 分配并注册一个 ICST VCO 时钟
 *
 * @details 先分配私有上下文，再克隆描述符中的参数表，避免多个实例共享可变的
 *          ref 字段；随后填充根时钟描述并调用 clock_register()。该函数在注册
 *          期间就把 name、ops、flags 与父时钟表复制进时钟核心，因此栈上的
 *          init 结构在返回后不再被引用。
 *
 * @param[in] dev         归属设备，可为 NULL
 * @param[in] desc        ICST 描述，含参数表与两个寄存器偏移
 * @param[in] name        时钟名
 * @param[in] parent_name 父时钟名；为 NULL 时按无父时钟的根时钟注册
 * @param[in] base        VCO 与 lock 寄存器所在块基址
 * @return 注册成功的时钟句柄；失败返回错误指针
 *
 * @note 参数表克隆失败时没有释放此前分配的 icst，存在内存泄漏。
 *       属代码现状，本批仅登记不改。
 */
struct clk *icst_clock_register(struct device *dev, const struct clock_icst_desc *desc, const char *name, const char *parent_name, void __iomem *base)
{
    struct clk            *clk;
    struct clock_icst     *icst;
    struct clock_init_data init;
    struct icst_params    *pclone;

    icst = kzalloc(sizeof(struct clock_icst), GFP_KERNEL);

    if (!icst) {
        pr_err("could not allocate ICST clock!\n");
        return ERR_PTR(-ENOMEM);
    }

    pclone = kmemdup(desc->params, sizeof(*pclone), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!pclone) {
        pr_err("could not clone ICST params\n");
        return ERR_PTR(-ENOMEM);
    }

    init.name         = name;
    init.ops          = &icst_ops;
    init.flags        = CLK_IS_ROOT;
    init.parent_names = (parent_name ? &parent_name : NULL);
    init.num_parents  = (parent_name ? 1 : 0);
    icst->hw.init     = &init;
    icst->params      = pclone;
    icst->vcoreg      = base + desc->vco_offset;
    icst->lockreg     = base + desc->lock_offset;

    clk               = clock_register(dev, &icst->hw);

    if (IS_ERR(clk)) {
        kfree(icst);
    }

    return clk;
}
