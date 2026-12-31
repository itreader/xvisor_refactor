/**
 * @file drivers/clk/rockchip/clk-mmc-phase.c
 * @brief 中文简要说明
 */
/*
 * Copyright 2014 Google, Inc
 * Author: Alexandru M Stan <amstan@chromium.org>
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
 * @file clk-mmc-phase.c
 * @brief Rockchip MMC 控制器采样时钟的相位调节。
 *
 * 该时钟在父频率上固定二分频，额外提供一个以 90 度为步进、
 * 再叠加精细延时（以父时钟周期为单位的 delay number）构成的可调相位，
 * 供 MMC 主机在调优过程中改变采样点。频率一旦下降，已调好的相位会失效，
 * 因此注册一个时钟频率变化通知器，在变速率前后保存并恢复相位。
 */
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include "clk.h"

/**
 * @struct rockchip_mmc_clock
 * @brief MMC 相位时钟的私有数据。
 *
 * 成员说明：
 * - hw：内嵌的通用时钟硬件对象。
 * - reg：相位控制寄存器虚拟地址。
 * - id：保留的标识字段，注册路径未赋值，当前实现中不参与任何运算。
 * - shift：相位位段在寄存器中的起始位，对应 HIWORD_UPDATE 的位移。
 * - cached_phase：变速率前缓存的相位角，供变速率后恢复。
 * - clock_rate_change_nb：挂在时钟频率变化链上的通知块。
 */
struct rockchip_mmc_clock {
    struct clock_hw       hw;
    void __iomem         *reg;
    int                   id;
    int                   shift;
    int                   cached_phase;
    struct notifier_block clock_rate_change_nb;
};

/**
 * @brief 由通用时钟硬件对象反查 MMC 相位时钟私有数据。
 *
 * 宏展开为 container_of 调用，返回 rockchip_mmc_clock 指针。
 */
#define to_mmc_clock(_hw)     container_of(_hw, struct rockchip_mmc_clock, hw)

/**
 * @brief MMC 相位时钟相对父时钟的固定分频比。
 *
 * 取值为 2，即输出频率为父频率的二分之一。
 */
#define RK3288_MMC_CLKGEN_DIV 2

/**
 * @brief 计算 MMC 相位时钟的输出频率。
 *
 * 该时钟没有可编程分频，固定把父频率除以 2。
 * @param[in] hw 相位时钟对应的通用时钟硬件对象。
 * @param[in] parent_rate 父时钟频率。
 * @return 父频率的二分之一。
 */
static uint64_t rockchip_mmc_recalc(struct clock_hw *hw, uint64_t parent_rate)
{
    return parent_rate / RK3288_MMC_CLKGEN_DIV;
}

/**
 * @brief MMC 相位寄存器的位段定义。
 *
 * 位段说明：
 * - ROCKCHIP_MMC_DELAY_SEL：第 10 位，置 1 表示启用精细延时，即 delay number 有效。
 * - ROCKCHIP_MMC_DEGREE_MASK：低 2 位，90 度的整数倍，取值 0 到 3 对应 0 到 270 度。
 * - ROCKCHIP_MMC_DELAYNUM_OFFSET：delay number 位段在寄存器中的起始位，值为 2。
 * - ROCKCHIP_MMC_DELAYNUM_MASK：8 位 delay number 左移 2 位后的掩码，即第 2 到第 9 位。
 */
#define ROCKCHIP_MMC_DELAY_SEL          BIT(10)
#define ROCKCHIP_MMC_DEGREE_MASK        0x3
#define ROCKCHIP_MMC_DELAYNUM_OFFSET    2
#define ROCKCHIP_MMC_DELAYNUM_MASK      (0xff << ROCKCHIP_MMC_DELAYNUM_OFFSET)

/**
 * @brief 时间换算常量：每秒钟的皮秒数与单个 delay number 折算的皮秒数。
 *
 * 取值说明：
 * - PSECS_PER_SEC：每秒钟 10 的 12 次方皮秒，写作带 LL 后缀的长整型常量以避免 32 位溢出；
 * 当前实现只把等价常数直接写进延时表达式，该宏本身未被引用。
 * - ROCKCHIP_MMC_DELAY_ELEMENT_PSEC：每个精细延时按 60 皮秒做线性近似。
 * 硬件实际每级落在 44 到 77 皮秒之间，故换算相位可能相差数十度，只能作为调优初值。
 */
#define PSECS_PER_SEC                   1000000000000LL

/*
 * Each fine delay is between 44ps-77ps. Assume each fine delay is 60ps to
 * simplify calculations. So 45degs could be anywhere between 33deg and 57.8deg.
 */
#define ROCKCHIP_MMC_DELAY_ELEMENT_PSEC 60

/**
 * @brief 读取 MMC 相位时钟当前的相位角。
 *
 * 先取自身输出频率，为 0 说明时钟未就绪或父时钟缺失，打印调试信息并返回无效参数。
 * 随后读出寄存器并按 shift 右移，用低 2 位乘以 90 得到粗相位；若第 10 位置位，
 * 再取出 delay number 并按「皮秒斜率乘以频率（以兆赫计）」算出每单位 delay 的角度，
 * 把 delay 数与它的乘积除以 10000 后四舍五入累加到粗相位上。最后对 360 取模。
 * @param[in] hw 相位时钟对应的通用时钟硬件对象。
 * @return 0 到 359 的相位角，频率非法时返回负的错误码。
 */
static int rockchip_mmc_get_phase(struct clock_hw *hw)
{
    struct rockchip_mmc_clock *mmc_clock = to_mmc_clock(hw);
    uint64_t                   rate      = clock_get_rate(hw->clk);
    uint32_t                   raw_value;
    uint16_t                   degrees;
    uint32_t                   delay_num = 0;

    /* See the comment for rockchip_mmc_set_phase below */
    if (!rate) {
        printk(KERN_DEBUG "%s: invalid clk rate\n", __func__);
        return -EINVAL;
    }

    raw_value = readl(mmc_clock->reg) >> (mmc_clock->shift);

    degrees   = (raw_value & ROCKCHIP_MMC_DEGREE_MASK) * 90;

    if (raw_value & ROCKCHIP_MMC_DELAY_SEL) {
        /* degrees/delaynum * 10000 */
        uint64_t factor = (ROCKCHIP_MMC_DELAY_ELEMENT_PSEC / 10) * 36 * (rate / 1000000);

        delay_num       = (raw_value & ROCKCHIP_MMC_DELAYNUM_MASK);
        delay_num >>= ROCKCHIP_MMC_DELAYNUM_OFFSET;
        degrees += DIV_ROUND_CLOSEST(delay_num * factor, 10000);
    }

    return degrees % 360;
}

/**
 * @brief 设置 MMC 相位时钟的相位角。
 *
 * 先取自身输出频率，为 0 时打印错误并返回无效参数，因为精细延时依赖频率换算。
 * 把目标角度拆成 90 度的整数倍与不足 90 度的余数两部分：整数倍直接写进低 2 位；
 * 余数按「1 千万乘以余数再除以（频率千赫乘以 36 乘以每单位皮秒数除以 10）」四舍五入
 * 折算成 delay number，并钳在 255 以内，非零时同时置起延时使能位。
 * 三者合并成 11 位数据，用 HIWORD_UPDATE 连同高 16 位写使能一次写入寄存器，
 * 最后打印调试信息并回读相位。
 * @param[in] hw 相位时钟对应的通用时钟硬件对象。
 * @param[in] degrees 目标相位角，超出 0 到 359 时由写入的位段自然截断。
 * @return 设置成功返回 0，频率非法返回负的错误码。
 */
static int rockchip_mmc_set_phase(struct clock_hw *hw, int degrees)
{
    struct rockchip_mmc_clock *mmc_clock = to_mmc_clock(hw);
    uint64_t                   rate      = clock_get_rate(hw->clk);
    uint8_t                    nineties, remainder;
    uint8_t                    delay_num;
    uint32_t                   raw_value;
    uint32_t                   delay;

    /*
     * The below calculation is based on the output clock from
     * MMC host to the card, which expects the phase clock inherits
     * the clock rate from its parent, namely the output clock
     * provider of MMC host. However, things may go wrong if
     * (1) It is orphan.
     * (2) It is assigned to the wrong parent.
     *
     * This check help debug the case (1), which seems to be the
     * most likely problem we often face and which makes it difficult
     * for people to debug unstable mmc tuning results.
     */
    if (!rate) {
        pr_err("%s: invalid clk rate\n", __func__);
        return -EINVAL;
    }

    nineties  = degrees / 90;
    remainder = (degrees % 90);

    /*
     * Due to the inexact nature of the "fine" delay, we might
     * actually go non-monotonic.  We don't go _too_ monotonic
     * though, so we should be OK.  Here are options of how we may
     * work:
     *
     * Ideally we end up with:
     *   1.0, 2.0, ..., 69.0, 70.0, ...,  89.0, 90.0
     *
     * On one extreme (if delay is actually 44ps):
     *   .73, 1.5, ..., 50.6, 51.3, ...,  65.3, 90.0
     * The other (if delay is actually 77ps):
     *   1.3, 2.6, ..., 88.6. 89.8, ..., 114.0, 90
     *
     * It's possible we might make a delay that is up to 25
     * degrees off from what we think we're making.  That's OK
     * though because we should be REALLY far from any bad range.
     */

    /*
     * Convert to delay; do a little extra work to make sure we
     * don't overflow 32-bit / 64-bit numbers.
     */
    delay     = 10000000; /* PSECS_PER_SEC / 10000 / 10 */
    delay *= remainder;
    delay     = DIV_ROUND_CLOSEST(delay, (rate / 1000) * 36 * (ROCKCHIP_MMC_DELAY_ELEMENT_PSEC / 10));

    delay_num = (uint8_t)min_t(uint32_t, delay, 255);

    raw_value = delay_num ? ROCKCHIP_MMC_DELAY_SEL : 0;
    raw_value |= delay_num << ROCKCHIP_MMC_DELAYNUM_OFFSET;
    raw_value |= nineties;
    writel(HIWORD_UPDATE(raw_value, 0x07ff, mmc_clock->shift), mmc_clock->reg);

    pr_debug(
        "%s->set_phase(%d) delay_nums=%u reg[0x%p]=0x%03x actual_degrees=%d\n", clock_hw_get_name(hw), degrees, delay_num, mmc_clock->reg,
        raw_value >> (mmc_clock->shift), rockchip_mmc_get_phase(hw));

    return 0;
}

static const struct clock_ops rockchip_mmc_clock_ops = {
    .recalc_rate = rockchip_mmc_recalc,
    .get_phase   = rockchip_mmc_get_phase,
    .set_phase   = rockchip_mmc_set_phase,
};

/**
 * @brief 由通知块反查 MMC 相位时钟私有数据。
 *
 * 通知回调只能拿到内嵌的通知块地址，故用 container_of 换算回外层结构。
 */
#define to_rockchip_mmc_clock(x) container_of(x, struct rockchip_mmc_clock, clock_rate_change_nb)

/**
 * @brief 响应该时钟的频率变化，在降频后恢复此前调好的相位。
 *
 * MMC 主机依据该时钟采样输入数据，调优得到的采样相位在频率变化后会失效。
 * 回调先比较通知数据中的新旧频率：新频率不低于旧频率时直接返回，
 * 因为只有降频才会破坏相位；降频时在变化前置阶段读回并缓存当前相位，
 * 在变化后置阶段把缓存的相位写回，缓存值为无效标记时不恢复。
 * 无论哪个阶段都返回「已处理完毕」的通知结果。
 * @param[in] nb 挂在频率变化链上的通知块，指向私有数据中的成员。
 * @param[in] event 通知事件类型，区分变化前与变化后两个阶段。
 * @param[in] data 指向时钟通知数据的指针，含新旧频率。
 * @return 恒返回 NOTIFY_DONE。
 */
static int rockchip_mmc_clock_rate_notify(struct notifier_block *nb, uint64_t event, void *data)
{
    struct rockchip_mmc_clock  *mmc_clock = to_rockchip_mmc_clock(nb);
    struct clock_notifier_data *ndata     = data;

    /*
     * rockchip_mmc_clock is mostly used by mmc controllers to sample
     * the intput data, which expects the fixed phase after the tuning
     * process. However if the clock rate is changed, the phase is stale
     * and may break the data sampling. So here we try to restore the phase
     * for that case.
     */
    if (ndata->old_rate <= ndata->new_rate) {
        return NOTIFY_DONE;
    }

    if (event == PRE_RATE_CHANGE) {
        mmc_clock->cached_phase = rockchip_mmc_get_phase(&mmc_clock->hw);
    } else if (mmc_clock->cached_phase != -EINVAL && event == POST_RATE_CHANGE) {
        rockchip_mmc_set_phase(&mmc_clock->hw, mmc_clock->cached_phase);
    }

    return NOTIFY_DONE;
}

/**
 * @brief 注册一个 MMC 相位时钟并挂上频率变化通知器。
 *
 * 先为私有数据分配内存，失败返回空指针；在栈上的初始化描述里填好名称、父时钟与回调表，
 * 记录寄存器地址与相位位段位移后调用 clock_register 注册。注册成功后填入通知回调并
 * 把通知块挂到该时钟上。任一步失败都回退：通知注册失败先注销时钟再释放私有数据，
 * 时钟注册失败直接释放私有数据，最终以错误码构造错误指针返回。
 * @param[in] name 时钟名称，注册期间被复制。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] reg 相位控制寄存器虚拟地址。
 * @param[in] shift 相位位段起始位。
 * @return 成功返回时钟句柄，失败返回空指针或错误指针。
 * @note 私有数据用 kmalloc 而非清零分配，cached_phase 在首次收到变化前事件之前
 * 处于未初始化状态，若此时先收到变化后事件会按未初始化值恢复相位；
 * 属代码现状，本批仅登记不改。
 */
struct clk *rockchip_clock_register_mmc(const char *name, const char *const *parent_names, uint8_t num_parents, void __iomem *reg, int shift)
{
    struct clock_init_data     init;
    struct rockchip_mmc_clock *mmc_clock;
    struct clk                *clk;
    int                        ret;

    mmc_clock = kmalloc(sizeof(*mmc_clock), GFP_KERNEL);

    if (!mmc_clock) {
        return NULL;
    }

    init.name          = name;
    init.flags         = 0;
    init.num_parents   = num_parents;
    init.parent_names  = parent_names;
    init.ops           = &rockchip_mmc_clock_ops;

    mmc_clock->hw.init = &init;
    mmc_clock->reg     = reg;
    mmc_clock->shift   = shift;

    clk                = clock_register(NULL, &mmc_clock->hw);

    if (IS_ERR(clk)) {
        ret = PTR_ERR(clk);
        goto err_register;
    }

    mmc_clock->clock_rate_change_nb.notifier_call = &rockchip_mmc_clock_rate_notify;
    ret                                           = clock_notifier_register(clk, &mmc_clock->clock_rate_change_nb);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ret) {
        goto err_notifier;
    }

    return clk;
err_notifier:
    clock_unregister(clk);
err_register:
    kfree(mmc_clock);
    return ERR_PTR(ret);
}
