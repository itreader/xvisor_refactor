/**
 * @file drivers/clk/rockchip/clk-muxgrf.c
 * @brief 中文简要说明
 */
/*
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

/**
 * @file clk-muxgrf.c
 * @brief 位于 GRF（通用寄存器文件）中的时钟源选择器。
 *
 * 与 CRU 内的 mux 不同，这类选择器的控制位落在 syscon/GRF 地址空间，
 * 因此通过 regmap 访问，支持普通读改写与「高 16 位写使能掩码」两种写入方式。
 */
#include <linux/bitops.h>
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include "clk.h"

/**
 * @struct rockchip_muxgrf_clock
 * @brief GRF 时钟选择器的私有数据。
 *
 * 成员说明：
 * - hw：内嵌的通用时钟硬件对象，注册后由时钟核心持有。
 * - regmap：指向 GRF 的 regmap，所有读写都经它完成。
 * - reg：选择器所在寄存器的相对偏移。
 * - shift：选择位段在寄存器中的起始位。
 * - width：选择位段的宽度，可表示的父时钟数为其 2 的幂。
 * - flags：布局标志，仅使用 CLK_MUX_HIWORD_MASK 一位。
 */
struct rockchip_muxgrf_clock {
    struct clock_hw hw;
    struct regmap  *regmap;
    uint32_t        reg;
    uint32_t        shift;
    uint32_t        width;
    int             flags;
};

/**
 * @brief 由通用时钟硬件对象反查 GRF 选择器私有数据。
 *
 * 宏展开为 container_of 调用，参数为时钟硬件指针，返回 rockchip_muxgrf_clock 指针。
 */
#define to_muxgrf_clock(_hw) container_of(_hw, struct rockchip_muxgrf_clock, hw)

/**
 * @brief 读取 GRF 选择器当前选中的父时钟下标。
 *
 * 经 regmap 读出整个寄存器，把值右移 shift 位后用「宽度减一至零」的掩码截取，
 * 结果直接作为父时钟下标返回。
 * @param[in] hw 选择器对应的通用时钟硬件对象。
 * @return 当前父时钟下标，取值范围由位段宽度决定。
 * @note regmap_read 的返回值未被检查，读失败时局部变量 val 未初始化即参与移位，
 * 将返回随机下标；属代码现状，本批仅登记不改。
 */
static uint8_t rockchip_muxgrf_get_parent(struct clock_hw *hw)
{
    struct rockchip_muxgrf_clock *mux  = to_muxgrf_clock(hw);
    uint32_t                      mask = GENMASK(mux->width - 1, 0);
    uint32_t                      val;

    regmap_read(mux->regmap, mux->reg, &val);

    val >>= mux->shift;
    val &= mask;

    return val;
}

/**
 * @brief 把 GRF 选择器切换到指定父时钟。
 *
 * 先把下标左移 shift 位对齐到目标位段，并按「shift 加宽度减一，下界为 shift」构造位段掩码。
 * 带 CLK_MUX_HIWORD_MASK 标志时，把掩码整体再左移 16 位作为写使能，与数据合成一次 regmap 写；
 * 否则调用 regmap_update_bits 做读改写，只改动该位段。
 * @param[in] hw 选择器对应的通用时钟硬件对象。
 * @param[in] index 目标父时钟下标，必须能放进宽度所限的位段。
 * @return 底层 regmap 写操作的返回码，0 表示成功。
 */
static int rockchip_muxgrf_set_parent(struct clock_hw *hw, uint8_t index)
{
    struct rockchip_muxgrf_clock *mux  = to_muxgrf_clock(hw);
    uint32_t                      mask = GENMASK(mux->width + mux->shift - 1, mux->shift);
    uint32_t                      val;

    val = index;
    val <<= mux->shift;

    if (mux->flags & CLK_MUX_HIWORD_MASK) {
        return regmap_write(mux->regmap, mux->reg, val | (mask << 16));
    } else {
        return regmap_update_bits(mux->regmap, mux->reg, mask, val);
    }
}

static const struct clock_ops rockchip_muxgrf_clock_ops = {
    .get_parent     = rockchip_muxgrf_get_parent,
    .set_parent     = rockchip_muxgrf_set_parent,
    .determine_rate = __clock_mux_determine_rate,
};

/**
 * @brief 注册一个位于 GRF 中的时钟选择器。
 *
 * 先校验传入的 regmap 是否为错误指针，是则打印错误并返回不支持错误码；
 * 再为私有数据分配内存，分配失败返回内存不足错误码。随后在栈上的初始化描述中填好名称、
 * 标志、父时钟名字数组与回调表，把它的地址连同寄存器偏移、位段参数一起存入私有数据，
 * 交给 clock_register 注册。注册失败时释放私有数据并返回错误指针，成功则返回时钟句柄。
 *
 * 初始化描述是栈上临时对象，仅在注册期间被时钟核心读取，注册成功后不再访问；
 * 父时钟名字数组由核心自行复制，调用方无需保持其生命周期。
 * @param[in] name 时钟名称，注册期间被复制。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] flags 时钟标志，直接写入初始化描述。
 * @param[in] regmap GRF 的 regmap，不得为错误指针。
 * @param[in] reg 选择器寄存器偏移。
 * @param[in] shift 选择位段起始位。
 * @param[in] width 选择位段宽度。
 * @param[in] mux_flags 选择器布局标志，带 CLK_MUX_HIWORD_MASK 时使用高 16 位写使能。
 * @return 成功返回时钟句柄，失败返回错误指针。
 */
struct clk *rockchip_clock_register_muxgrf(
    const char *name, const char *const *parent_names, uint8_t num_parents, int flags, struct regmap *regmap, int reg, int shift, int width,
    int mux_flags)
{
    struct rockchip_muxgrf_clock *muxgrf_clock;
    struct clock_init_data        init;
    struct clk                   *clk;

    if (IS_ERR(regmap)) {
        pr_err("%s: regmap not available\n", __func__);
        return ERR_PTR(-ENOTSUPP);
    }

    muxgrf_clock = kmalloc(sizeof(*muxgrf_clock), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!muxgrf_clock) {
        return ERR_PTR(-ENOMEM);
    }

    init.name             = name;
    init.flags            = flags;
    init.num_parents      = num_parents;
    init.parent_names     = parent_names;
    init.ops              = &rockchip_muxgrf_clock_ops;

    muxgrf_clock->hw.init = &init;
    muxgrf_clock->regmap  = regmap;
    muxgrf_clock->reg     = reg;
    muxgrf_clock->shift   = shift;
    muxgrf_clock->width   = width;
    muxgrf_clock->flags   = mux_flags;

    clk                   = clock_register(NULL, &muxgrf_clock->hw);

    if (IS_ERR(clk)) {
        kfree(muxgrf_clock);
    }

    return clk;
}
