/**
 * @file drivers/clk/imx/clk-pfd.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 arch/arm/mach-imx/clk-pfd.c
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
 * @file clk-pfd.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Freescale i.MX "pfd" clock function helpers
 */

#include <imx-common.h>
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/slab.h>
#include "clk.h"

/**
 * @struct clock_pfd
 * @brief i.MX6 系列的分频小数 PLL（PFD）时钟
 *
 * 一个 PFD 寄存器里按字节塞了四路 PFD，idx 指定本对象对应哪一路；每组
 * 寄存器另有偏移 0x4、0x8、0xc 的置位、清位、翻转别名。
 * - hw：硬件时钟句柄
 * - reg：PFD 组寄存器基址
 * - idx：本对象在寄存器中的字节序号，取值 0 到 3
 */
struct clock_pfd {
    struct clock_hw hw;
    void __iomem   *reg;
    uint8_t         idx;
};

#define to_clock_pfd(_hw) container_of(_hw, struct clock_pfd, hw)

/**
 * @brief PFD 寄存器的置位别名偏移
 *
 * 每个 PFD 组占四个字节，组内按字节编码一路 PFD；写该偏移即置位对应字节。
 */
#define SET               0x4
/**
 * @brief PFD 寄存器的清位别名偏移
 *
 * 与置位别名配合使用：往清位别名写 1 可清零对应位，且不会影响同组的其他位。
 */
#define CLR               0x8
/**
 * @brief PFD 寄存器的翻转别名偏移
 *
 * 写 1 翻转对应位；本文件的使能与关闭只用置位与清位两个别名。
 */
#define OTG               0xc

/**
 * @brief 使能一路 PFD
 *
 * 往清位别名写 1 左移 ((idx + 1) 乘 8 再减 1) 位，即清掉该字节的最高位
 * （第 7 位是门控位，清零表示使能）。用 writel_relaxed 写，不加锁也不读回。
 *
 * @param[in] hw 硬件时钟句柄
 * @return 恒为 0
 */
static int clock_pfd_enable(struct clock_hw *hw)
{
    struct clock_pfd *pfd = to_clock_pfd(hw);

    writel_relaxed(1 << ((pfd->idx + 1) * 8 - 1), pfd->reg + CLR);

    return 0;
}

/**
 * @brief 关闭一路 PFD
 *
 * 往置位别名写同样的位掩码，把该字节的第 7 位置 1，即关掉这一路 PFD。
 *
 * @param[in] hw 硬件时钟句柄
 */
static void clock_pfd_disable(struct clock_hw *hw)
{
    struct clock_pfd *pfd = to_clock_pfd(hw);

    writel_relaxed(1 << ((pfd->idx + 1) * 8 - 1), pfd->reg + SET);
}

/**
 * @brief 按分数字段换算 PFD 输出频率
 *
 * 从寄存器第 idx 乘 8 位起取低 6 位作为分频因子 frac，输出频率按
 * 父频率乘 18 再除以 frac 计算，除法用 do_div 就地求商。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] parent_rate 父时钟频率（Hz）
 * @return PFD 输出频率（Hz）
 *
 * @note 分频因子直接取自硬件，取到 0 时 do_div 会以零为除数。
 *       属代码现状，本批仅登记不改。
 */
static uint64_t clock_pfd_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_pfd *pfd  = to_clock_pfd(hw);
    uint64_t          tmp  = parent_rate;
    uint8_t           frac = (readl_relaxed(pfd->reg) >> (pfd->idx * 8)) & 0x3f;

    tmp *= 18;
    do_div(tmp, frac);

    return tmp;
}

/**
 * @brief 为期望频率挑选分频因子
 *
 * 先按四舍五入求因子：父频率乘 18 加上目标频率的一半，再除以目标频率，
 * 商截断进 8 位变量。因子被钳在 12 到 35 之间，然后用钳后的因子重新算
 * 父频率乘 18 除以因子，作为可实现的频率返回；不回写 prate，因为父时钟
 * 不变。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 期望输出频率（Hz）
 * @param[in] prate 指向父频率（Hz），本函数只读不改
 * @return 钳位因子后能实现的输出频率（Hz）
 */
static long clock_pfd_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    uint64_t tmp = *prate;
    uint8_t  frac;

    tmp = tmp * 18 + rate / 2;
    do_div(tmp, rate);
    frac = tmp;

    if (frac < 12) {
        frac = 12;
    } else if (frac > 35) {
        frac = 35;
    }

    tmp = *prate;
    tmp *= 18;
    do_div(tmp, frac);

    return tmp;
}

/**
 * @brief 写入分频因子
 *
 * 与取整路径相同的公式算出因子并钳在 12 到 35 之间，然后先把该字节的 6 位
 * 因子字段整体清掉（往清位别名写 0x3f 左移 idx 乘 8 位），再往置位别名写
 * 新因子。两次都是 writel_relaxed，不加锁。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] rate 目标输出频率（Hz）
 * @param[in] parent_rate 父时钟频率（Hz）
 * @return 恒为 0
 */
static int clock_pfd_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_pfd *pfd = to_clock_pfd(hw);
    uint64_t          tmp = parent_rate;
    uint8_t           frac;

    tmp = tmp * 18 + rate / 2;
    do_div(tmp, rate);
    frac = tmp;

    if (frac < 12) {
        frac = 12;
    } else if (frac > 35) {
        frac = 35;
    }

    writel_relaxed(0x3f << (pfd->idx * 8), pfd->reg + CLR);
    writel_relaxed(frac << (pfd->idx * 8), pfd->reg + SET);

    return 0;
}

/**
 * @brief PFD 时钟对外的操作集
 *
 * 使能、关闭与三项频率操作齐全；父源固定，没有取父与设父操作。
 */
static const struct clock_ops clock_pfd_ops = {
    .enable      = clock_pfd_enable,
    .disable     = clock_pfd_disable,
    .recalc_rate = clock_pfd_recalc_rate,
    .round_rate  = clock_pfd_round_rate,
    .set_rate    = clock_pfd_set_rate,
};

/**
 * @brief 注册一路 i.MX PFD 时钟
 *
 * 记录寄存器基址与字节序号，父名与父时钟数固定为 1 后交给 clock_register。
 * 内存归属：kzalloc 得到的 pfd 结构注册成功后由时钟框架长期持有，只有注册
 * 失败时才在此 kfree；init 为栈上临时结构，其内容会被复制。
 *
 * @param[in] name 时钟名
 * @param[in] parent_name 唯一父时钟名
 * @param[in] reg PFD 组寄存器基址
 * @param[in] idx 本路 PFD 在寄存器中的字节序号
 * @return 成功返回时钟句柄；内存不足返回 ERR_PTR(-ENOMEM)，其余错误由
 *         clock_register 透传
 */
struct clk *imx_clock_pfd(const char *name, const char *parent_name, void __iomem *reg, uint8_t idx)
{
    struct clock_pfd      *pfd;
    struct clk            *clk;
    struct clock_init_data init;

    pfd = kzalloc(sizeof(*pfd), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!pfd) {
        return ERR_PTR(-ENOMEM);
    }

    pfd->reg          = reg;
    pfd->idx          = idx;

    init.name         = name;
    init.ops          = &clock_pfd_ops;
    init.flags        = 0;
    init.parent_names = &parent_name;
    init.num_parents  = 1;

    pfd->hw.init      = &init;

    clk               = clock_register(NULL, &pfd->hw);

    if (IS_ERR(clk)) {
        kfree(pfd);
    }

    return clk;
}
