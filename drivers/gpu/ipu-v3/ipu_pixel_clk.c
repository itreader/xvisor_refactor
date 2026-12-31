/**
 * @file drivers/gpu/ipu-v3/ipu_pixel_clk.c
 * @brief 中文简要说明
 */
/*
 * Copyright 2008-2014 Freescale Semiconductor, Inc. All Rights Reserved.
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 *
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 *
 * @file ipu_pixel_clock.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief IPU pixel clock implementation
 *
 * @ingroup IPU
 */

#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <video/ipu-v3.h>

#include "ipu_prv.h"
#include "ipu_regs.h"

/*
 * muxd clock implementation
 */
struct clock_di_mux {
    struct clock_hw hw;
    uint8_t         ipu_id;
    uint8_t         di_id;
    uint8_t         flags;
    uint8_t         index;
};

#define to_clock_di_mux(_hw) container_of(_hw, struct clock_di_mux, hw)

/**
 * @brief 设置 DI 像素时钟多路选择器的父时钟源
 *
 * @details 读出该 DI 的 DI_GENERAL 寄存器，按 index 改写 DI_GEN_DI_CLK_EXT 位：
 *          index 为 0 时清除该位（选用 ipu1_clock/ipu2_clock 内部时钟），非 0 时
 *          置位（选用外部 DI 时钟），随后写回寄存器并把 index 记录到 mux->index，
 *          供 @c _ipu_pixel_clock_get_parent 回读。写操作不经过 _ipu_get/_ipu_put。
 *
 * @param[in] hw 多路选择器对应的硬件时钟对象
 * @param[in] index 父时钟索引，0 表示内部时钟，其余值均视为外部时钟
 *
 * @return 恒为 0
 */

static int _ipu_pixel_clock_set_parent(struct clock_hw *hw, uint8_t index)
{
    struct clock_di_mux *mux = to_clock_di_mux(hw);
    struct ipu_soc      *ipu = ipu_get_soc(mux->ipu_id);
    uint32_t             di_gen;

    di_gen = ipu_di_read(ipu, mux->di_id, DI_GENERAL);

    if (index == 0) {
        /* ipu1_clock or ipu2_clock internal clk */
        di_gen &= ~DI_GEN_DI_CLK_EXT;
    } else {
        di_gen |= DI_GEN_DI_CLK_EXT;
    }

    ipu_di_write(ipu, mux->di_id, di_gen, DI_GENERAL);
    mux->index = index;
    pr_debug("ipu_pixel_clock: di_clock_ext:0x%x, di_gen reg:0x%x.\n", !(di_gen & DI_GEN_DI_CLK_EXT), di_gen);
    return 0;
}

/**
 * @brief 查询 DI 像素时钟多路选择器当前选中的父时钟
 *
 * @details 直接返回注册后由 @c _ipu_pixel_clock_set_parent 记录的索引缓存，
 *          不回读 DI_GENERAL 寄存器，因此结果反映的是最近一次软件设置值。
 *
 * @param[in] hw 多路选择器对应的硬件时钟对象
 *
 * @return 当前父时钟索引
 */

static uint8_t _ipu_pixel_clock_get_parent(struct clock_hw *hw)
{
    struct clock_di_mux *mux = to_clock_di_mux(hw);

    return mux->index;
}

const struct clock_ops clock_mux_di_ops = {
    .get_parent = _ipu_pixel_clock_get_parent,
    .set_parent = _ipu_pixel_clock_set_parent,
};

/**
 * @brief 注册 DI 像素时钟的多路选择器时钟
 *
 * @details 分配 clock_di_mux 容器，用入参填充局部 clock_init_data（名称、操作集、
 *          标志、父名表），记录 ipu/di 编号，并在框架标志上追加 CLK_SET_RATE_PARENT，
 *          然后调用 clock_register 完成注册。注册失败时释放容器并原样返回错误指针。
 *
 * @param[in] dev 发起注册的设备
 * @param[in] name 时钟名
 * @param[in] parent_names 候选父时钟名数组
 * @param[in] num_parents 候选父时钟个数
 * @param[in] flags 框架级时钟标志
 * @param[in] ipu_id 所属 IPU 编号
 * @param[in] di_id 所属 DI 编号
 * @param[in] clock_mux_flags 多路选择器私有标志，与 CLK_SET_RATE_PARENT 相或后保存
 *
 * @return 成功返回时钟句柄；内存不足返回 ERR_PTR(-ENOMEM)，注册失败返回底层错误指针
 *
 * @note init 是栈上的局部 clock_init_data，其地址被存进 mux->hw.init，而
 *       clock_register 只保存 hw 指针而不复制 init，函数返回后该指针悬空。
 *       属代码现状，本批仅登记不改。
 */

struct clk *clock_register_mux_pix_clock(
    struct device *dev, const char *name, const char **parent_names, uint8_t num_parents, uint64_t flags, uint8_t ipu_id, uint8_t di_id,
    uint8_t clock_mux_flags)
{
    struct clock_di_mux   *mux;
    struct clk            *clk;
    struct clock_init_data init;

    mux = kzalloc(sizeof(struct clock_di_mux), GFP_KERNEL);

    if (!mux) {
        return ERR_PTR(-ENOMEM);
    }

    init.name         = name;
    init.ops          = &clock_mux_di_ops;
    init.flags        = flags;
    init.parent_names = parent_names;
    init.num_parents  = num_parents;

    mux->ipu_id       = ipu_id;
    mux->di_id        = di_id;
    mux->flags        = clock_mux_flags | CLK_SET_RATE_PARENT;
    mux->hw.init      = &init;

    clk               = clock_register(dev, &mux->hw);

    if (IS_ERR(clk)) {
        kfree(mux);
    }

    return clk;
}

/*
 * Gated clock implementation
 */
struct clock_di_div {
    struct clock_hw hw;
    uint8_t         ipu_id;
    uint8_t         di_id;
    uint8_t         flags;
};

#define to_clock_di_div(_hw) container_of(_hw, struct clock_di_div, hw)

/**
 * @brief 根据 DI_BS_CLKGEN0 分频值反算像素时钟频率
 *
 * @details 以父频率的 16 倍为分子（小数分频占 4 位），除以寄存器中的分频值得到
 *          实际频率；分频值为 0 时直接返回 0 以避免除零。读寄存器前后分别用
 *          _ipu_get/_ipu_put 打开并关闭 IPU 时钟。
 *
 * @param[in] hw 分频器对应的硬件时钟对象
 * @param[in] parent_rate 父时钟频率
 *
 * @return 反算出的像素时钟频率；分频值为 0 时返回 0
 */

static uint64_t _ipu_pixel_clock_div_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_di_div *di_div = to_clock_di_div(hw);
    struct ipu_soc      *ipu    = ipu_get_soc(di_div->ipu_id);
    uint32_t             div;
    uint64_t             final_rate = (uint64_t)parent_rate * 16;

    _ipu_get(ipu);
    div = ipu_di_read(ipu, di_div->di_id, DI_BS_CLKGEN0);
    _ipu_put(ipu);
    pr_debug("ipu_di%d read BS_CLKGEN0 div:%d, final_rate:%lld, prate:%ld\n", di_div->di_id, div, final_rate, parent_rate);

    if (div == 0) {
        return 0;
    }

    final_rate = udiv64(final_rate, div);

    return (uint64_t)final_rate;
}

/**
 * @brief 计算最接近目标频率的 DI 像素时钟分频值
 *
 * @details 以父频率的 16 倍除以目标频率得到含 4 位小数的分频值，余数超过目标频率
 *          一半时向上取整；分频值低于 0x10 时钳制为 0x10（最小分频为 1）；若高位
 *          超出 0xFEF 范围则按 8 取整，否则在低 4 位为 0xC 时进位到下一个整数分频，
 *          最后用父频率的 16 倍除以分频值得到实际频率。
 *
 * @param[in] hw 硬件时钟对象，本函数未使用
 * @param[in] rate 目标像素时钟频率
 * @param[in] parent_clock_rate 父时钟频率，函数内会乘以 16 转为 4 位小数的定点数
 *
 * @return 分频后可达到的像素时钟频率
 */

static long _ipu_pixel_clock_div_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *parent_clock_rate)
{
    uint64_t div, final_rate;
    uint64_t remainder;
    uint64_t parent_rate = (uint64_t)(*parent_clock_rate) * 16;

    /*
     * Calculate divider
     * Fractional part is 4 bits,
     * so simply multiply by 2^4 to get fractional part.
     */
    div                  = parent_rate;
    div                  = do_udiv64(div, rate, &remainder);

    /* Round the divider value */
    if (remainder > (rate / 2)) {
        div++;
    }

    if (div < 0x10) { /* Min DI disp clock divider is 1 */
        div = 0x10;
    }

    if (div & ~0xFEF) {
        div &= 0xFF8;
    } else {
        /* Round up divider if it gets us closer to desired pix clk */
        if ((div & 0xC) == 0xC) {
            div += 0x10;
            div &= ~0xF;
        }
    }

    final_rate = parent_rate;
    final_rate = udiv64(final_rate, div);

    return final_rate;
}

/**
 * @brief 把 DI 像素时钟分频值写入硬件
 *
 * @details 按与 round_rate 相同的方式（父频率乘 16、四舍五入、低 4 位为 0xC 时进位）
 *          算出分频值；分频值超过 0x1000 时打印错误日志但仍继续写寄存器。随后把分频值
 *          写入 DI_BS_CLKGEN0，并把分频值整数部分（div/16）左移 16 位写入
 *          DI_BS_CLKGEN1 的 bit16 起始字段，作为像素时钟的高/低电平时间（下降沿时间
 *          取半个周期）。写操作由 _ipu_get/_ipu_put 包裹。
 *
 * @param[in] hw 分频器对应的硬件时钟对象
 * @param[in] rate 目标像素时钟频率
 * @param[in] parent_clock_rate 父时钟频率
 *
 * @return 恒为 0
 *
 * @note 分频值溢出（大于 0x1000）时只打印错误日志，既不截断也不返回错误码，调用者
 *       仍会看到成功；且此处未像 round_rate 那样把分频值下限钳制到 0x10。
 *       属代码现状，本批仅登记不改。
 */

static int _ipu_pixel_clock_div_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_clock_rate)
{
    struct clock_di_div *di_div = to_clock_di_div(hw);
    struct ipu_soc      *ipu    = ipu_get_soc(di_div->ipu_id);
    uint64_t             div, parent_rate;
    uint64_t             remainder;

    parent_rate = (uint64_t)parent_clock_rate * 16;
    div         = parent_rate;
    div         = do_udiv64(div, rate, &remainder);

    /* Round the divider value */
    if (remainder > (rate / 2)) {
        div++;
    }

    /* Round up divider if it gets us closer to desired pix clk */
    if ((div & 0xC) == 0xC) {
        div += 0x10;
        div &= ~0xF;
    }

    if (div > 0x1000) {
        pr_err("Overflow, di:%d, DI_BS_CLKGEN0 div:0x%x\n", di_div->di_id, (uint32_t)div);
    }

    _ipu_get(ipu);
    ipu_di_write(ipu, di_div->di_id, (uint32_t)div, DI_BS_CLKGEN0);

    /* Setup pixel clock timing */
    /* FIXME: needs to be more flexible */
    /* Down time is half of period */
    ipu_di_write(ipu, di_div->di_id, ((uint32_t)div / 16) << 16, DI_BS_CLKGEN1);
    _ipu_put(ipu);

    return 0;
}

static struct clock_ops clock_div_ops = {
    .recalc_rate = _ipu_pixel_clock_div_recalc_rate,
    .round_rate  = _ipu_pixel_clock_div_round_rate,
    .set_rate    = _ipu_pixel_clock_div_set_rate,
};

/**
 * @brief 注册 DI 像素时钟的分频器时钟
 *
 * @details 分配 clock_di_div 容器，记录 ipu/di 编号，用入参填充局部 clock_init_data
 *          （父名可为空，为空时父时钟个数记为 0），在框架标志上追加
 *          CLK_SET_RATE_PARENT 后调用 clock_register 注册。
 *
 * @param[in] dev 发起注册的设备
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，可为 NULL
 * @param[in] flags 框架级时钟标志
 * @param[in] ipu_id 所属 IPU 编号
 * @param[in] di_id 所属 DI 编号
 * @param[in] clock_div_flags 分频器私有标志
 *
 * @return 成功返回时钟句柄；内存不足返回 ERR_PTR(-ENOMEM)，注册失败返回底层错误指针
 *
 * @note 注册失败分支调用的是 kfree(clk) 而非 kfree(di_div)：既把错误指针当有效地址
 *       释放，又泄漏了已分配的 di_div 容器。属代码现状，本批仅登记不改。
 */

struct clk *clock_register_div_pix_clock(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, uint8_t ipu_id, uint8_t di_id, uint8_t clock_div_flags)
{
    struct clock_di_div   *di_div;
    struct clk            *clk;
    struct clock_init_data init;

    di_div = kzalloc(sizeof(struct clock_di_div), GFP_KERNEL);

    if (!di_div) {
        return ERR_PTR(-ENOMEM);
    }

    /* struct clock_di_div assignments */
    di_div->ipu_id    = ipu_id;
    di_div->di_id     = di_id;
    di_div->flags     = clock_div_flags;

    init.name         = name;
    init.ops          = &clock_div_ops;
    init.flags        = flags | CLK_SET_RATE_PARENT;
    init.parent_names = parent_name ? &parent_name : NULL;
    init.num_parents  = parent_name ? 1 : 0;

    di_div->hw.init   = &init;

    clk               = clock_register(dev, &di_div->hw);

    if (IS_ERR(clk)) {
        kfree(clk);
    }

    return clk;
}

/*
 * Gated clock implementation
 */
struct clock_di_gate {
    struct clock_hw hw;
    uint8_t         ipu_id;
    uint8_t         di_id;
    uint8_t         flags;
};

#define to_clock_di_gate(_hw) container_of(_hw, struct clock_di_gate, hw)

/**
 * @brief 放开指定 DI 的像素计数器
 *
 * @details 读出 IPU_DISP_GEN 寄存器，按 di_id 置位 DI0_COUNTER_RELEASE 或
 *          DI1_COUNTER_RELEASE 后写回，使该 DI 的显示计数器开始运行。
 *
 * @param[in] hw 门控时钟对应的硬件时钟对象
 *
 * @return 恒为 0
 */

static int _ipu_pixel_clock_enable(struct clock_hw *hw)
{
    struct clock_di_gate *gate = to_clock_di_gate(hw);
    struct ipu_soc       *ipu  = ipu_get_soc(gate->ipu_id);
    uint32_t              disp_gen;

    disp_gen = ipu_cm_read(ipu, IPU_DISP_GEN);
    disp_gen |= gate->di_id ? DI1_COUNTER_RELEASE : DI0_COUNTER_RELEASE;
    ipu_cm_write(ipu, disp_gen, IPU_DISP_GEN);

    return 0;
}

/**
 * @brief 停止指定 DI 的像素计数器
 *
 * @details 读出 IPU_DISP_GEN 寄存器，按 di_id 清除 DI0_COUNTER_RELEASE 或
 *          DI1_COUNTER_RELEASE 后写回，与 @c _ipu_pixel_clock_enable 互为逆操作。
 *
 * @param[in] hw 门控时钟对应的硬件时钟对象
 */

static void _ipu_pixel_clock_disable(struct clock_hw *hw)
{
    struct clock_di_gate *gate = to_clock_di_gate(hw);
    struct ipu_soc       *ipu  = ipu_get_soc(gate->ipu_id);
    uint32_t              disp_gen;

    disp_gen = ipu_cm_read(ipu, IPU_DISP_GEN);
    disp_gen &= gate->di_id ? ~DI1_COUNTER_RELEASE : ~DI0_COUNTER_RELEASE;
    ipu_cm_write(ipu, disp_gen, IPU_DISP_GEN);
}

static struct clock_ops clock_gate_di_ops = {
    .enable  = _ipu_pixel_clock_enable,
    .disable = _ipu_pixel_clock_disable,
};

/**
 * @brief 注册 DI 像素时钟的门控时钟
 *
 * @details 分配 clock_di_gate 容器，记录 ipu/di 编号，用入参填充局部 clock_init_data
 *          （父名可为空，为空时父时钟个数记为 0），在框架标志上追加
 *          CLK_SET_RATE_PARENT 后调用 clock_register 注册。
 *
 * @param[in] dev 发起注册的设备
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，可为 NULL
 * @param[in] flags 框架级时钟标志
 * @param[in] ipu_id 所属 IPU 编号
 * @param[in] di_id 所属 DI 编号
 * @param[in] clock_gate_flags 门控私有标志
 *
 * @return 成功返回时钟句柄；内存不足返回 ERR_PTR(-ENOMEM)，注册失败返回底层错误指针
 *
 * @note 与同文件的 mux/div 注册函数不同，这里在 clock_register 失败时未释放已分配的
 *       gate 容器，存在内存泄漏；init 同为栈上局部变量，注册后其地址悬空。
 *       属代码现状，本批仅登记不改。
 */

struct clk *clock_register_gate_pix_clock(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, uint8_t ipu_id, uint8_t di_id, uint8_t clock_gate_flags)
{
    struct clock_di_gate  *gate;
    struct clk            *clk;
    struct clock_init_data init;

    gate = kzalloc(sizeof(struct clock_di_gate), GFP_KERNEL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!gate) {
        return ERR_PTR(-ENOMEM);
    }

    gate->ipu_id      = ipu_id;
    gate->di_id       = di_id;
    gate->flags       = clock_gate_flags;

    init.name         = name;
    init.ops          = &clock_gate_di_ops;
    init.flags        = flags | CLK_SET_RATE_PARENT;
    init.parent_names = parent_name ? &parent_name : NULL;
    init.num_parents  = parent_name ? 1 : 0;

    gate->hw.init     = &init;

    clk               = clock_register(dev, &gate->hw);

    return clk;
}
