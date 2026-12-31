/**
 * @file drivers/pwm/pwm-imx.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * for Xvisor.
 *
 * simple driver for PWM (Pulse Width Modulator) controller
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Derived from pxa PWM driver by eric miao <eric.miao@marvell.com>
 *
 * @file pwm-imx.c
 * @author Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * @brief simple driver for PWM (Pulse Width Modulator) controller
 */

#include <linux/clk.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/pwm.h>
#include <linux/slab.h>

#define MODULE_DESC               "i.MX PWM controller"
#define MODULE_AUTHOR             "Jimmy Durand Wesolowski"
#define MODULE_LICENSE            "GPL"
#define MODULE_IPRIORITY          (PWM_IPRIORITY + 1)
#define MODULE_INIT               imx_pwm_init
#define MODULE_EXIT               imx_pwm_exit

/* i.MX1 and i.MX21 share the same PWM function block: */

#define MX1_PWMC                  0x00 /* PWM Control Register */
#define MX1_PWMS                  0x04 /* PWM Sample Register */
#define MX1_PWMP                  0x08 /* PWM Period Register */

#define MX1_PWMC_EN               (1 << 4)

/* i.MX27, i.MX31, i.MX35 share the same PWM function block: */

#define MX3_PWMCR                 0x00 /* PWM Control Register */
#define MX3_PWMSAR                0x0C /* PWM Sample Register */
#define MX3_PWMPR                 0x10 /* PWM Period Register */
#define MX3_PWMCR_PRESCALER(x)    (((x - 1) & 0xFFF) << 4)
#define MX3_PWMCR_DOZEEN          (1 << 24)
#define MX3_PWMCR_WAITEN          (1 << 23)
#define MX3_PWMCR_DBGEN           (1 << 22)
#define MX3_PWMCR_CLKSRC_IPG_HIGH (2 << 16)
#define MX3_PWMCR_CLKSRC_IPG      (1 << 16)
#define MX3_PWMCR_EN              (1 << 0)

struct imx_chip {
    struct clk *clock_per;
    struct clk *clock_ipg;

    void __iomem *mmio_base;

    struct pwm_chip chip;

    int (*config)(struct pwm_chip *chip, struct pwm_device *pwm, int duty_ns, int period_ns);
    void (*set_enable)(struct pwm_chip *chip, bool enable);
};

#define to_imx_chip(chip) container_of(chip, struct imx_chip, chip)

/**
 * @brief i.MX1/21 版 PWM 的占空比配置
 *
 * @details 读取 MX1_PWMP 得到引导程序预先设定的周期计数值 max，按
 *          max * duty_ns / period_ns 算出高电平计数 p，把 max - p 写入采样
 *          寄存器 MX1_PWMS。本版本不重新配置预分频与时钟源，完全依赖
 *          bootloader 已配置好的时基，只调整占空比比例（对 LCD 背光调光足够）。
 *
 * @param[in] chip PWM 控制器
 * @param[in] pwm 目标 PWM 通道（实现中未使用）
 * @param[in] duty_ns 期望的高电平时间，单位纳秒
 * @param[in] period_ns 期望的周期，单位纳秒，不可为 0
 *
 * @return 恒为 0
 */

static int imx_pwm_config_v1(struct pwm_chip *chip, struct pwm_device *pwm, int duty_ns, int period_ns)
{
    struct imx_chip *imx = to_imx_chip(chip);

    /*
     * The PWM subsystem allows for exact frequencies. However,
     * I cannot connect a scope on my device to the PWM line and
     * thus cannot provide the program the PWM controller
     * exactly. Instead, I'm relying on the fact that the
     * Bootloader (u-boot or WinCE+haret) has programmed the PWM
     * function group already. So I'll just modify the PWM sample
     * register to follow the ratio of duty_ns vs. period_ns
     * accordingly.
     *
     * This is good enough for programming the brightness of
     * the LCD backlight.
     *
     * The real implementation would divide PERCLK[0] first by
     * both the prescaler (/1 .. /128) and then by CLKSEL
     * (/2 .. /16).
     */
    uint32_t max         = readl(imx->mmio_base + MX1_PWMP);
    uint32_t p           = udiv32(max * duty_ns, period_ns);
    writel(max - p, imx->mmio_base + MX1_PWMS);

    return 0;
}

/**
 * @brief i.MX1/21 版 PWM 的使能控制
 *
 * @details 读改写 MX1_PWMC 的 EN 位：enable 为真时置位，否则清零。
 *
 * @param[in] chip PWM 控制器
 * @param[in] enable true 表示使能输出，false 表示关闭输出
 */

static void imx_pwm_set_enable_v1(struct pwm_chip *chip, bool enable)
{
    struct imx_chip *imx = to_imx_chip(chip);
    uint32_t         val;

    val = readl(imx->mmio_base + MX1_PWMC);

    if (enable) {
        val |= MX1_PWMC_EN;
    } else {
        val &= ~MX1_PWMC_EN;
    }

    writel(val, imx->mmio_base + MX1_PWMC);
}

/**
 * @brief i.MX27 及以后版本 PWM 的周期与占空比配置
 *
 * @details 以 per 时钟频率乘以 period_ns 再除以 10^9 得到周期计数；预分频取
 *          周期计数 / 0x10000 + 1，周期计数再除以预分频并减 2（硬件实际周期
 *          为 PWMPR 值加 2）；占空计数按周期计数乘以 duty_ns / period_ns 得到。
 *          随后依次写采样寄存器 PWMSAR、周期寄存器 PWMPR 和控制寄存器
 *          PWMCR（预分频、DOZEEN/WAITEN/DBGEN、IPG_HIGH 时钟源），若该通道
 *          处于已使能状态则同时置 EN 位，保证改配置时输出不中断。
 *
 * @param[in] chip PWM 控制器
 * @param[in] pwm 目标 PWM 通道，用于判断是否已使能
 * @param[in] duty_ns 期望的高电平时间，单位纳秒
 * @param[in] period_ns 期望的周期，单位纳秒，不可为 0
 *
 * @return 恒为 0
 */

static int imx_pwm_config_v2(struct pwm_chip *chip, struct pwm_device *pwm, int duty_ns, int period_ns)
{
    struct imx_chip *imx = to_imx_chip(chip);
    uint64_t         c;
    uint64_t         period_cycles, duty_cycles, prescale;
    uint32_t         cr;

    c             = clock_get_rate(imx->clock_per);
    c             = c * period_ns;
    c             = udiv64(c, 1000000000);
    period_cycles = c;

    prescale      = period_cycles / 0x10000 + 1;

    period_cycles = udiv32(period_cycles, prescale);
    c             = (uint64_t)period_cycles * duty_ns;
    c             = udiv64(c, period_ns);
    duty_cycles   = c;

    /*
     * according to imx pwm RM, the real period value should be
     * PERIOD value in PWMPR plus 2.
     */
    if (period_cycles > 2) {
        period_cycles -= 2;
    } else {
        period_cycles = 0;
    }

    writel(duty_cycles, imx->mmio_base + MX3_PWMSAR);
    writel(period_cycles, imx->mmio_base + MX3_PWMPR);

    cr = MX3_PWMCR_PRESCALER(prescale) | MX3_PWMCR_DOZEEN | MX3_PWMCR_WAITEN | MX3_PWMCR_DBGEN | MX3_PWMCR_CLKSRC_IPG_HIGH;

    if (test_bit(PWMF_ENABLED, &pwm->flags)) {
        cr |= MX3_PWMCR_EN;
    }

    writel(cr, imx->mmio_base + MX3_PWMCR);

    return 0;
}

/**
 * @brief i.MX27 及以后版本 PWM 的使能控制
 *
 * @details 读改写 MX3_PWMCR 的 EN 位：enable 为真时置位，否则清零，其他配置
 *          位保持不变。
 *
 * @param[in] chip PWM 控制器
 * @param[in] enable true 表示使能输出，false 表示关闭输出
 */

static void imx_pwm_set_enable_v2(struct pwm_chip *chip, bool enable)
{
    struct imx_chip *imx = to_imx_chip(chip);
    uint32_t         val;

    val = readl(imx->mmio_base + MX3_PWMCR);

    if (enable) {
        val |= MX3_PWMCR_EN;
    } else {
        val &= ~MX3_PWMCR_EN;
    }

    writel(val, imx->mmio_base + MX3_PWMCR);
}

/**
 * @brief PWM 配置入口
 *
 * @details 先使能 ipg 时钟，再转调芯片版本相关的 config 回调；失败时直接返回
 *          错误码。函数没有关闭 ipg 时钟，时钟在本次配置后保持开启。
 *
 * @param[in] chip PWM 控制器
 * @param[in] pwm 目标 PWM 通道
 * @param[in] duty_ns 期望的高电平时间，单位纳秒
 * @param[in] period_ns 期望的周期，单位纳秒
 *
 * @return 0 表示配置成功；否则为 ipg 时钟使能或底层 config 回调的错误码
 *
 * @note 与时钟使能配对的 clock_disable_unprepare() 被注释掉，每配置一次就
 *       多一次未配对的使能，属代码现状，本批仅登记不改。
 */

static int imx_pwm_config(struct pwm_chip *chip, struct pwm_device *pwm, int duty_ns, int period_ns)
{
    struct imx_chip *imx = to_imx_chip(chip);
    int              ret;

    ret = clock_prepare_enable(imx->clock_ipg);

    if (ret) {
        return ret;
    }

    ret = imx->config(chip, pwm, duty_ns, period_ns);

    /* clock_disable_unprepare(imx->clock_ipg); */

    return ret;
}

/**
 * @brief 使能 PWM 输出
 *
 * @details 先使能 per 时钟，再调用芯片版本相关的 set_enable 回调置 EN 位。
 *
 * @param[in] chip PWM 控制器
 * @param[in] pwm 目标 PWM 通道（实现中未使用）
 *
 * @return 0 表示成功；否则为 per 时钟使能返回的错误码
 */

static int imx_pwm_enable(struct pwm_chip *chip, struct pwm_device *pwm)
{
    struct imx_chip *imx = to_imx_chip(chip);
    int              ret;

    ret = clock_prepare_enable(imx->clock_per);

    if (ret) {
        return ret;
    }

    imx->set_enable(chip, true);

    return 0;
}

/**
 * @brief 关闭 PWM 输出
 *
 * @details 调用芯片版本相关的 set_enable 回调清 EN 位；per 时钟不在此处关闭。
 *
 * @param[in] chip PWM 控制器
 * @param[in] pwm 目标 PWM 通道（实现中未使用）
 *
 * @note 与 imx_pwm_enable() 中时钟使能配对的 clock_disable_unprepare() 被
 *       注释掉，属代码现状，本批仅登记不改。
 */

static void imx_pwm_disable(struct pwm_chip *chip, struct pwm_device *pwm)
{
    struct imx_chip *imx = to_imx_chip(chip);

    imx->set_enable(chip, false);

    /* clock_disable_unprepare(imx->clock_per); */
}

static struct pwm_ops imx_pwm_ops = {
    .enable  = imx_pwm_enable,
    .disable = imx_pwm_disable,
    .config  = imx_pwm_config,
};

struct imx_pwm_data {
    int (*config)(struct pwm_chip *chip, struct pwm_device *pwm, int duty_ns, int period_ns);
    void (*set_enable)(struct pwm_chip *chip, bool enable);
};

static struct imx_pwm_data imx_pwm_data_v1 = {
    .config     = imx_pwm_config_v1,
    .set_enable = imx_pwm_set_enable_v1,
};

static struct imx_pwm_data imx_pwm_data_v2 = {
    .config     = imx_pwm_config_v2,
    .set_enable = imx_pwm_set_enable_v2,
};

static const struct of_device_id imx_pwm_device_tree_ids[] = {
    {
     .compatible = "fsl,imx1-pwm",
     .data       = &imx_pwm_data_v1,
     },
    {
     .compatible = "fsl,imx27-pwm",
     .data       = &imx_pwm_data_v2,
     },
    {/* sentinel */}
};

/**
 * @brief i.MX PWM 控制器驱动探测
 *
 * @details 按设备节点匹配 nodeid 取出芯片版本数据；分配并清零 imx_chip；
 *          取得 per 与 ipg 两个时钟；填写 pwm_chip 的操作集、设备、动态编号
 *          （base 为 -1）与 1 个通道；映射第 0 个寄存器区间；按版本数据填好
 *          config 与 set_enable 回调；最后调用 pwmchip_add() 注册 PWM 芯片并
 *          把实例保存为驱动私有数据。
 *
 * @param[in] dev 匹配到的设备实例
 *
 * @return 0 表示注册成功；-ENODEV 表示节点未匹配；-ENOMEM 表示内存不足；
 *         其他为取时钟、寄存器映射或 pwmchip_add 返回的错误码
 */

static int imx_pwm_probe(vmm_device_t *dev)
{
    const struct vmm_device_tree_nodeid *nodeid;
    const struct imx_pwm_data           *data = NULL;
    struct imx_chip                     *imx;
    int                                  ret = 0;

    nodeid                                   = vmm_platform_match_nodeid(dev);

    if (!nodeid) {
        return -ENODEV;
    }

    imx = devm_kzalloc(dev, sizeof(*imx), GFP_KERNEL);

    if (imx == NULL) {
        return -ENOMEM;
    }

    imx->clock_per = devm_clock_get(dev, "per");

    if (IS_ERR(imx->clock_per)) {
        dev_err(dev, "getting per clock failed with %ld\n", PTR_ERR(imx->clock_per));
        return PTR_ERR(imx->clock_per);
    }

    imx->clock_ipg = devm_clock_get(dev, "ipg");

    if (IS_ERR(imx->clock_ipg)) {
        dev_err(dev, "getting ipg clock failed with %ld\n", PTR_ERR(imx->clock_ipg));
        return PTR_ERR(imx->clock_ipg);
    }

    imx->chip.ops  = &imx_pwm_ops;
    imx->chip.dev  = dev;
    imx->chip.base = -1;
    imx->chip.npwm = 1;

    ret            = vmm_device_tree_request_regmap(dev->of_node, (virtual_addr_t *)&imx->mmio_base, 0, "i.MX PWM");

    if (ret) {
        return ret;
    }

    data            = nodeid->data;
    imx->config     = data->config;
    imx->set_enable = data->set_enable;

    ret             = pwmchip_add(&imx->chip);

    if (ret < 0) {
        return ret;
    }

    vmm_device_driver_set_data(dev, imx);

    return 0;
}

/**
 * @brief i.MX PWM 控制器驱动移除
 *
 * @details 取出驱动私有数据并调用 pwmchip_remove() 注销 PWM 芯片。
 *
 * @param[in] dev 待移除的设备实例
 *
 * @return 0 表示成功；-ENODEV 表示私有数据为空；其他为 pwmchip_remove 的
 *         返回值
 */

static int imx_pwm_remove(vmm_device_t *dev)
{
    struct imx_chip *imx;

    imx = vmm_device_driver_get_data(dev);

    if (imx == NULL) {
        return -ENODEV;
    }

    return pwmchip_remove(&imx->chip);
}

static vmm_driver_t imx_pwm_driver = {
    .name        = "imx-pwm",
    .match_table = imx_pwm_device_tree_ids,
    .probe       = imx_pwm_probe,
    .remove      = imx_pwm_remove,
};

#if 0
static struct platform_driver imx_pwm_driver = {
    .driver     = {
        .name   = "imx-pwm",
        .owner = THIS_MODULE,
        .of_match_table = imx_pwm_device_tree_ids,
    },
    .probe      = imx_pwm_probe,
    .remove     = imx_pwm_remove,
};

module_platform_driver(imx_pwm_driver);

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("Sascha Hauer <s.hauer@pengutronix.de>");
#endif

/**
 * @brief i.MX PWM 驱动模块初始化
 *
 * @details 向设备驱动框架注册 imx_pwm_driver，匹配 "fsl,imx1-pwm" 与
 *          "fsl,imx27-pwm" 节点。
 *
 * @return VMM_OK 表示注册成功；否则为驱动框架返回的错误码
 */

static int __init imx_pwm_init(void)
{
    return vmm_device_driver_register_driver(&imx_pwm_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit imx_pwm_exit(void)
{
    vmm_device_driver_unregister_driver(&imx_pwm_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
