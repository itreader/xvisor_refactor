/**
 * @file drivers/clk/imx/clk-pllv1.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2015 Jean-Christophe Dubois.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 4.0.0 arch/arm/mach-imx/clk-pllv1.c
 *
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 *
 * @file clk-pllv1.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief Freescale i.MX PLLv1 function helpers
 */

#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/slab.h>

#include "clk.h"
#if 0
#include "common.h"
#include "hardware.h"
#else
#include "imx-hardware.h"
#endif

/**
 * @brief PLL v1 的寄存器位段与适用芯片
 *
 * PLL 版本 1 见于 i.MX1、i.MX21、i.MX25、i.MX27、i.MX31、i.MX35。寄存器中
 * mfi 在第 10 到 13 位，mfn 在第 0 到 9 位，mfd 在第 16 到 25 位，pd 在第
 * 26 到 29 位。mfn 在 i.MX1 与 i.MX21 上是无符号数，其余芯片按 10 位二进制
 * 补码解释（i.MX27 上第 9 位即符号位）。
 */

/**
 * @brief 小数分频字段 mfn 的位宽
 *
 * 取 10，同时决定符号位的位置与补码表示的模。
 */
#define MFN_BITS (10)
/**
 * @brief mfn 字段的符号位掩码
 *
 * 展开为 1 左移第 9 位，用于判断 mfn 是否为负。
 */
#define MFN_SIGN (BIT(MFN_BITS - 1))
/**
 * @brief mfn 字段去掉符号位后的取值掩码
 *
 * 取 0x1ff；i.MX27 上 mfn 用符号加数值表示，取绝对值时直接与它相与。
 */
#define MFN_MASK (MFN_SIGN - 1)

/**
 * @struct clock_pllv1
 * @brief PLL v1 时钟
 *
 * 只保存寄存器基址，所有倍频参数都在 recalc_rate 里现场从寄存器解析。
 * - hw：硬件时钟句柄
 * - base：PLL 寄存器基址
 */
struct clock_pllv1 {
    struct clock_hw hw;
    void __iomem   *base;
};

/**
 * @brief 由指针取回 PLL v1 对象
 *
 * @note 实体里写的成员名是 clk，而 struct clock_pllv1 只有 hw 成员，一旦该宏
 *       被实例化就会因成员不存在而编译失败。属代码现状，本批仅登记不改。
 */
#define to_clock_pllv1(clk) (container_of(clk, struct clock_pllv1, clk))

/**
 * @brief 判断 mfn 是否为负
 *
 * 先排除 i.MX1 与 i.MX21 这两款用无符号 mfn 的芯片，再看第 9 位是否置位。
 * 因此 i.MX27 及其他芯片上符号位为 1 时返回真。
 *
 * @param[in] mfn 寄存器中取出的 10 位小数分频字段
 * @return 真表示该字段按补码或符号加数值解释为负数
 */
static inline bool mfn_is_negative(uint32_t mfn)
{
    return !cpu_is_mx1() && !cpu_is_mx21() && (mfn & MFN_SIGN);
}

/**
 * @brief 由 PLL 寄存器反算输出频率
 *
 * 先读寄存器并按位段拆出 mfi（第 10 到 13 位）、mfn（第 0 到 9 位）、mfd
 * （第 16 到 25 位）与 pd（第 26 到 29 位）。mfi 小于 5 时被抬到 5。若
 * mfn 为负，i.MX27 上只取低 9 位作绝对值，其他芯片用 1024 减去 mfn 得到
 * 补码绝对值。随后按公式 2 乘父频率除以 (pd + 1) 得到 rate，再用 rate 乘
 * mfn 绝对值除以 (mfd + 1) 得到小数部分，负数时取反，最后加上 rate 乘 mfi。
 * 代码里保留了两组编译期二选一的除法写法：零恒假预处理分支用 udiv32 与
 * udiv64 代替普通除法与 do_div。
 *
 * @param[in] hw 硬件时钟句柄
 * @param[in] parent_rate 参考时钟频率（Hz）
 * @return 计算得到的 PLL 输出频率（Hz）
 */
static uint64_t clock_pllv1_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_pllv1 *pll = to_clock_pllv1(hw);
    long long           ll;
    int                 mfn_abs;
    uint32_t            mfi, mfn, mfd, pd;
    uint32_t            reg;
    uint64_t            rate;

    reg     = readl(pll->base);

    /*
     * Get the resulting clock rate from a PLL register value and the input
     * frequency. PLLs with this register layout can be found on i.MX1,
     * i.MX21, i.MX27 and i,MX31
     *
     *                  mfi + mfn / (mfd + 1)
     *  f = 2 * f_ref * --------------------
     *                        pd + 1
     */

    mfi     = (reg >> 10) & 0xf;
    mfn     = reg & 0x3ff;
    mfd     = (reg >> 16) & 0x3ff;
    pd      = (reg >> 26) & 0xf;

    mfi     = mfi <= 5 ? 5 : mfi;

    mfn_abs = mfn;

    /*
     * On all i.MXs except i.MX1 and i.MX21 mfn is a 10bit
     * 2's complements number.
     * On i.MX27 the bit 9 is the sign bit.
     */
    if (mfn_is_negative(mfn)) {
        if (cpu_is_mx27()) {
            mfn_abs = mfn & MFN_MASK;
        } else {
            mfn_abs = BIT(MFN_BITS) - mfn;
        }
    }

    rate = parent_rate * 2;
#if 0
    rate /= pd + 1;
#else
    rate = udiv32(rate, pd + 1);
#endif

    ll = (uint64_t)rate * mfn_abs;

#if 0
    do_div(ll, mfd + 1);
#else
    ll = udiv64(ll, mfd + 1);
#endif

    if (mfn_is_negative(mfn)) {
        ll = -ll;
    }

    ll = (rate * mfi) + ll;

    return ll;
}

/**
 * @brief PLL v1 对外的操作集
 *
 * 只实现频率反算；PLL v1 没有使能、关闭、设频与父源操作。
 */
static struct clock_ops clock_pllv1_ops = {
    .recalc_rate = clock_pllv1_recalc_rate,
};

/**
 * @brief 注册一个 PLL v1 时钟
 *
 * 记录寄存器基址，父名与父时钟数固定为 1，标志为 0 后交给 clock_register。
 * 内存归属：这里用 kmalloc 而非 kzalloc 分配，结构体其余字段不预先清零，
 * 但 hw 中真正被框架使用的成员都会在注册时写入；注册成功后对象归时钟框架
 * 长期持有，仅注册失败时在此 kfree。
 *
 * @param[in] name 时钟名
 * @param[in] parent 唯一父时钟名
 * @param[in] base PLL 寄存器基址
 * @return 成功返回时钟句柄；内存不足返回 ERR_PTR(-ENOMEM)，其余错误由
 *         clock_register 透传
 */
struct clk *imx_clock_pllv1(const char *name, const char *parent, void __iomem *base)
{
    struct clock_pllv1    *pll;
    struct clk            *clk;
    struct clock_init_data init;

    pll = kmalloc(sizeof(*pll), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!pll) {
        return ERR_PTR(-ENOMEM);
    }

    pll->base         = base;

    init.name         = name;
    init.ops          = &clock_pllv1_ops;
    init.flags        = 0;
    init.parent_names = &parent;
    init.num_parents  = 1;

    pll->hw.init      = &init;

    clk               = clock_register(NULL, &pll->hw);

    if (IS_ERR(clk)) {
        kfree(pll);
    }

    return clk;
}
