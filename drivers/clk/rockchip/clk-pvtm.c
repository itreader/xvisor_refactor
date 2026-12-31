// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2018 Fuzhou Rockchip Electronics Co., Ltd
 */

/**
 * @file clk-pvtm.c
 * @brief Rockchip PVTM（工艺电压温度监视）时钟驱动。
 *
 * 该驱动用 24 MHz 参考时钟在固定时间窗口内给 PVTM 振荡器计数，
 * 先测出计数再反算分频值写入 GRF，使 PVTM 输出一个标称频率的时钟，
 * 并把该时钟注册成根时钟供其它模块引用。寄存器访问全部经由父节点的 regmap。
 */
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/string.h>

#define CLK_SEL_EXTERNAL_32K    0
/**
 * @brief PVTM 时钟源选择取值。
 *
 * 取值说明：
 * - CLK_SEL_EXTERNAL_32K：选择外部 32 kHz 晶振作为参考。
 * - CLK_SEL_INTERNAL_PVTM：选择内部 PVTM 振荡器，驱动在初始化时即切到该源。
 */
#define CLK_SEL_INTERNAL_PVTM   1

/**
 * @brief 构造带高 16 位写使能掩码的寄存器值。
 *
 * 低半部把数据 v 左移 off 位对齐到目标位段，高半部把掩码 msk 左移「16 加 off」位，
 * 使硬件只更新被掩码覆盖的位。宏参数无括号保护，且整体缺少外层括号，
 * 作为更大表达式的一部分时需自行补括号。
 */
#define wr_msk_bit(v, off, msk) ((v) << (off) | (msk << (16 + (off))))

struct rockchip_clock_pvtm;

/**
 * @struct rockchip_clock_pvtm_info
 * @brief 某一 SoC 上 PVTM 的寄存器布局与操作集。
 *
 * 成员说明：
 * - con：控制寄存器偏移，低 2 位为启动与清零命令，分频值位于 div_shift 起始的位段。
 * - sta：状态寄存器偏移，第 0 位为测量完成标志，偏移加 4 处为计数值。
 * - sel_con：时钟源选择寄存器偏移。
 * - sel_shift：时钟源选择位在 sel_con 中的起始位。
 * - sel_value：切到内部 PVTM 时写入的选择值。
 * - sel_mask：时钟源选择位段的掩码。
 * - div_shift：分频值在 con 中的起始位。
 * - div_mask：分频值位段掩码，同时是分频值的上限。
 * - get_value：按给定微秒窗口测量一次计数值。
 * - init_freq：按测量结果计算并写入分频值，再使能振荡器与时钟源。
 * - sel_enable：把时钟源切到内部 PVTM 的回调。
 */
struct rockchip_clock_pvtm_info {
    uint32_t con;
    uint32_t sta;
    uint32_t sel_con;
    uint32_t sel_shift;
    uint32_t sel_value;
    uint32_t sel_mask;
    uint32_t div_shift;
    uint32_t div_mask;

    uint32_t (*get_value)(struct rockchip_clock_pvtm *pvtm, uint32_t time_us);
    int (*init_freq)(struct rockchip_clock_pvtm *pvtm);
    int (*sel_enable)(struct rockchip_clock_pvtm *pvtm);
};

/**
 * @struct rockchip_clock_pvtm
 * @brief PVTM 驱动实例的运行时数据。
 *
 * 成员说明：
 * - info：指向该 SoC 的寄存器布局与操作集，由设备匹配表给出。
 * - grf：父节点 syscon 的 regmap，所有寄存器读写经它进行。
 * - pvtm_clock：驱动从设备树取得的 PVTM 核心时钟，探测时使能、移除时关闭。
 * - clk：注册成功后得到的对外时钟句柄。
 * - rate：目标输出频率，取自设备树 pvtm-rate 属性，缺省为 32768。
 */
struct rockchip_clock_pvtm {
    const struct rockchip_clock_pvtm_info *info;
    struct regmap                         *grf;
    struct clk                            *pvtm_clock;
    struct clk                            *clk;
    uint64_t                               rate;
};

/**
 * @brief 返回 PVTM 时钟的标称频率。
 *
 * 该时钟为根时钟，硬件上没有可反算的分频信息，故固定返回 32768 赫兹，
 * 与设备树缺省的目标频率一致，忽略传入的父频率。
 * @param[in] hw 该时钟对应的通用时钟硬件对象，实现中未使用。
 * @param[in] parent_rate 父时钟频率，实现中未使用。
 * @return 固定返回 32768。
 */
static uint64_t xin32k_pvtm_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    return 32768;
}

static const struct clock_ops xin32k_pvtm = {
    .recalc_rate = xin32k_pvtm_recalc_rate,
};

/**
 * @brief 按微秒数执行一段延时，长短延时采用不同策略。
 *
 * 先把微秒拆成毫秒与不足一毫秒的余数：毫秒数不足 20 时并入微秒一起做忙等，
 * 否则用毫秒级睡眠让出处理器。最终微秒数不小于 10 时用带上下限的睡眠，
 * 否则用忙等，以减少短延时对调度器的打扰。
 * @param[in] delay 需要延时的微秒数。
 */
static void rockchip_clock_pvtm_delay(uint32_t delay)
{
    uint32_t ms = delay / 1000;
    uint32_t us = delay % 1000;

    if (ms > 0) {
        if (ms < 20) {
            us += ms * 1000;
        } else {
            msleep(ms);
        }
    }

    if (us >= 10) {
        usleep_range(us, us + 100);
    } else {
        udelay(us);
    }
}

/**
 * @brief 把 PVTM 时钟源切换到内部振荡器。
 *
 * 用布局描述里的寄存器偏移、位移、取值与掩码拼出带高 16 位写使能的字，
 * 经 regmap 一次写入选择寄存器。写入失败时打印寄存器写失败信息。
 * @param[in] pvtm PVTM 驱动实例，提供 regmap 与布局描述。
 * @return 底层 regmap 写操作的返回码，0 表示成功。
 */
static int rockchip_clock_sel_internal_pvtm(struct rockchip_clock_pvtm *pvtm)
{
    int ret = 0;

    ret     = regmap_write(pvtm->grf, pvtm->info->sel_con, wr_msk_bit(pvtm->info->sel_value, pvtm->info->sel_shift, pvtm->info->sel_mask));

    if (ret != 0) {
        pr_err("%s: fail to write register\n", __func__);
    }

    return ret;
}

/* get pmu pvtm value */
/**
 * @brief 在指定时间窗口内给 PVTM 振荡器计数。
 *
 * 24 MHz 参考时钟下一个计数正好是一微秒，故窗口计数等于微秒数乘以 24，
 * 先写入控制寄存器偏移加 4 处的窗口计数值，再往控制寄存器低 2 位写 3 启动测量，
 * 并按窗口时长延时。随后最多轮询 100 次状态寄存器第 0 位，每次间隔 4 微秒；
 * 标志置起后读偏移加 4 处的计数值，超时则打印超时信息并把结果置 0。
 * 最后往控制寄存器低 2 位写 0 结束本次测量，返回计数值。
 * @param[in] pvtm PVTM 驱动实例，提供 regmap 与布局描述。
 * @param[in] time_us 测量窗口长度，单位微秒。
 * @return 窗口内累计的计数值，超时或读失败时为 0。
 * @note 轮询写成「后递减判断」，计数到 0 退出循环时变量会回绕成极大值，
 * 使循环后的判断恒为真，超时分支永远走不到，读到的可能是尚未更新的计数值；
 * 属代码现状，本批仅登记不改。
 */
static uint32_t rockchip_clock_pvtm_get_value(struct rockchip_clock_pvtm *pvtm, uint32_t time_us)
{
    const struct rockchip_clock_pvtm_info *info = pvtm->info;
    uint32_t                               val = 0, sta = 0;
    uint32_t                               clock_cnt, check_cnt;

    /* 24m clk ,24cnt=1us */
    clock_cnt = time_us * 24;

    regmap_write(pvtm->grf, info->con + 0x4, clock_cnt);
    regmap_write(pvtm->grf, info->con, wr_msk_bit(3, 0, 0x3));

    rockchip_clock_pvtm_delay(time_us);

    check_cnt = 100;

    while (check_cnt--) {
        regmap_read(pvtm->grf, info->sta, &sta);

        if (sta & 0x1) {
            break;
        }

        udelay(4);
    }

    if (check_cnt) {
        regmap_read(pvtm->grf, info->sta + 0x4, &val);
    } else {
        pr_err("%s: wait pvtm_done timeout!\n", __func__);
        val = 0;
    }

    regmap_write(pvtm->grf, info->con, wr_msk_bit(0, 0, 0x3));

    return val;
}

/**
 * @brief 依据测量结果标定 PVTM 分频值并启用振荡器。
 *
 * 用 1000 微秒窗口测一次计数值，再按「1000 乘以计数值除以目标频率」向上取整求分频值
 * （目标频率以千赫计），超过位段上限时打印越界信息并改用上限值。随后把分频值写入
 * 控制寄存器的分频位段，再往第 1 位写 1 使能振荡器，最后调用布局描述里的回调把
 * 时钟源切到内部 PVTM。任一次寄存器写失败都跳到统一出口，出口处打印失败信息。
 * @param[in] pvtm PVTM 驱动实例，rate 字段提供目标频率。
 * @return 成功返回 0，寄存器写失败返回底层错误码。
 */
static int rockchip_clock_pvtm_init_freq(struct rockchip_clock_pvtm *pvtm)
{
    uint32_t pvtm_cnt = 0;
    uint32_t div, time_us;
    int      ret = 0;

    time_us      = 1000;
    pvtm_cnt     = pvtm->info->get_value(pvtm, time_us);
    pr_debug("get pvtm_cnt = %d\n", pvtm_cnt);

    /* set pvtm_div to get rate */
    div = DIV_ROUND_UP(1000 * pvtm_cnt, pvtm->rate);

    if (div > pvtm->info->div_mask) {
        pr_err("pvtm_div out of bounary! set max instead\n");
        div = pvtm->info->div_mask;
    }

    pr_debug("set div %d, rate %luKHZ\n", div, pvtm->rate);
    ret = regmap_write(pvtm->grf, pvtm->info->con, wr_msk_bit(div, pvtm->info->div_shift, pvtm->info->div_mask));

    if (ret != 0) {
        goto out;
    }

    /* pmu pvtm oscilator enable */
    ret = regmap_write(pvtm->grf, pvtm->info->con, wr_msk_bit(1, 1, 0x1));

    if (ret != 0) {
        goto out;
    }

    ret = pvtm->info->sel_enable(pvtm);
out:

    if (ret != 0) {
        pr_err("%s: fail to write register\n", __func__);
    }

    return ret;
}

/**
 * @brief 标定 PVTM 并把对外时钟注册到时钟框架。
 *
 * 先用布局描述里的初始化回调完成标定。随后在栈上的初始化描述里把该时钟声明为根时钟，
 * 无父时钟，名称初值取 xin32k_pvtm、回调表取固定频率实现；再用设备托管内存分配
 * 一个通用时钟硬件对象，把初始化描述的地址交给它。设备树若提供 clock-output-names
 * 属性，则用其中第一项覆盖时钟名。之后交给设备托管注册接口注册，
 * 失败时返回其错误码，成功时把时钟登记为设备节点的时钟提供者。
 *
 * 时钟硬件对象由设备托管分配，随设备释放；初始化描述是栈上临时对象，仅注册期间被读取。
 * @param[in] dev 所属设备，用于托管内存分配与时钟注册。
 * @param[in] pvtm PVTM 驱动实例，注册结果写回其 clk 字段。
 * @return 成功返回 0，分配或注册失败返回负的错误码。
 * @note 标定回调的返回值被忽略，即使分频值写入失败也照常注册时钟，
 * 对外仍报告固定的 32768 赫兹；属代码现状，本批仅登记不改。
 */
static int clock_pvtm_regitstor(struct device *dev, struct rockchip_clock_pvtm *pvtm)
{
    struct clock_init_data init = {};
    struct clock_hw       *clock_hw;

    /* Init the xin32k_pvtm */
    pvtm->info->init_freq(pvtm);

    init.flags        = CLK_IS_ROOT;
    init.parent_names = NULL;
    init.num_parents  = 0;
    init.name         = "xin32k_pvtm";
    init.ops          = &xin32k_pvtm;

    clock_hw          = devm_kzalloc(dev, sizeof(*clock_hw), GFP_KERNEL);

    if (!clock_hw) {
        return -ENOMEM;
    }

    clock_hw->init = &init;

    /* optional override of the clockname */
    of_property_read_string_index(dev->of_node, "clock-output-names", 0, &init.name);
    pvtm->clk = devm_clock_register(dev, clock_hw);

    if (IS_ERR(pvtm->clk)) {
        return PTR_ERR(pvtm->clk);
    }

    return of_clock_add_provider(dev->of_node, of_clock_src_simple_get, pvtm->clk);
}

/**
 * @brief RK3368 的 PVTM 寄存器布局与回调绑定。
 *
 * 控制寄存器在 0x180、状态寄存器在 0x190，时钟源选择寄存器在 0x100 的第 6 位，
 * 分频值位于控制寄存器第 2 位起的 6 位位段，上限为 63。
 */
static const struct rockchip_clock_pvtm_info rk3368_pvtm_data = {
    .con        = 0x180,
    .sta        = 0x190,
    .sel_con    = 0x100,
    .sel_shift  = 6,
    .sel_value  = CLK_SEL_INTERNAL_PVTM,
    .sel_mask   = 0x1,
    .div_shift  = 2,
    .div_mask   = 0x3f,

    .sel_enable = rockchip_clock_sel_internal_pvtm,
    .get_value  = rockchip_clock_pvtm_get_value,
    .init_freq  = rockchip_clock_pvtm_init_freq,
};
MODULE_DEVICE_TABLE(of, rockchip_clock_pvtm_match);

static const struct of_device_id rockchip_clock_pvtm_match[] = {
    {
     .compatible = "rockchip,rk3368-pvtm-clock",
     .data       = (void *)&rk3368_pvtm_data,
     },
};

/**
 * @brief PVTM 平台设备的探测流程。
 *
 * 先用设备托管内存分配实例，再按设备节点在匹配表中查出布局描述，查不到或描述为空
 * 即返回相应错误。父节点必须是带设备节点的 syscon，否则返回无效参数；
 * 由父节点取得 regmap 失败则把错误码上抛。目标频率优先取 pvtm-rate 属性，
 * 缺失时用 32768。随后取得名为 pvtm_pmu_clock 的核心时钟并使其上电：
 * 延迟探测错误不打印日志直接返回，其它错误打印后返回；使能成功后才把实例挂到
 * 平台设备上并注册对外时钟，注册失败时关闭已使能的核心时钟再返回。
 * @param[in] pdev 平台设备，其父节点为提供寄存器的 syscon。
 * @return 成功返回 0，失败返回负的错误码。
 */
static int rockchip_clock_pvtm_probe(struct platform_device *pdev)
{
    struct device              *dev = &pdev->dev;
    struct device_node         *np  = pdev->dev.of_node;
    const struct of_device_id  *match;
    struct rockchip_clock_pvtm *pvtm;
    int                         error;
    uint32_t                    rate;

    pvtm = devm_kzalloc(dev, sizeof(*pvtm), GFP_KERNEL);

    if (!pvtm) {
        return -ENOMEM;
    }

    match = of_match_node(rockchip_clock_pvtm_match, np);

    if (!match) {
        return -ENXIO;
    }

    pvtm->info = (const struct rockchip_clock_pvtm_info *)match->data;

    if (!pvtm->info) {
        return -EINVAL;
    }

    if (!dev->parent || !dev->parent->of_node) {
        return -EINVAL;
    }

    pvtm->grf = syscon_node_to_regmap(dev->parent->of_node);

    if (IS_ERR(pvtm->grf)) {
        return PTR_ERR(pvtm->grf);
    }

    if (!of_property_read_u32(np, "pvtm-rate", &rate)) {
        pvtm->rate = rate;
    } else {
        pvtm->rate = 32768;
    }

    pvtm->pvtm_clock = devm_clock_get(&pdev->dev, "pvtm_pmu_clock");

    if (IS_ERR(pvtm->pvtm_clock)) {
        error = PTR_ERR(pvtm->pvtm_clock);

        if (error != -EPROBE_DEFER) {
            dev_err(&pdev->dev, "failed to get pvtm core clock: %d\n", error);
        }

        goto out_probe;
    }

    error = clock_prepare_enable(pvtm->pvtm_clock);

    if (error) {
        dev_err(&pdev->dev, "failed to enable the clock: %d\n", error);
        goto out_probe;
    }

    platform_set_drvdata(pdev, pvtm);

    error = clock_pvtm_regitstor(&pdev->dev, pvtm);

    if (error) {
        dev_err(&pdev->dev, "failed to registor clock: %d\n", error);
        goto out_clock_put;
    }

    return error;

out_clock_put:
    clock_disable_unprepare(pvtm->pvtm_clock);
out_probe:
    return error;
}

/**
 * @brief 移除 PVTM 平台设备时的清理。
 *
 * 先从设备节点注销时钟提供者，再关闭并释放探测时使能的 PVTM 核心时钟。
 * 实例本身由设备托管内存分配，随设备销毁，这里无需释放。
 * @param[in] pdev 平台设备。
 * @return 恒返回 0。
 */
static int rockchip_clock_pvtm_remove(struct platform_device *pdev)
{
    struct rockchip_clock_pvtm *pvtm = platform_get_drvdata(pdev);
    struct device_node         *np   = pdev->dev.of_node;

    of_clock_del_provider(np);
    clock_disable_unprepare(pvtm->pvtm_clock);

    return 0;
}

static struct platform_driver rockchip_clock_pvtm_driver = {
    .driver =
        {
                 .name           = "rockchip-clcok-pvtm",
                 .of_match_table = rockchip_clock_pvtm_match,
                 },
    .probe  = rockchip_clock_pvtm_probe,
    .remove = rockchip_clock_pvtm_remove,
};

module_platform_driver(rockchip_clock_pvtm_driver);

MODULE_DESCRIPTION("Rockchip Clock Pvtm Driver");
MODULE_LICENSE("GPL v2");
