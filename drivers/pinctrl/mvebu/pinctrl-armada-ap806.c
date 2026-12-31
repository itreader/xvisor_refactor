/**
 * @file drivers/pinctrl/mvebu/pinctrl-armada-ap806.c
 * @brief 中文简要说明
 */
/*
 * Marvell Armada ap806 pinctrl driver based on mvebu pinctrl core
 *
 * Copyright (C) 2017 Marvell
 *
 * Thomas Petazzoni <thomas.petazzoni@free-electrons.com>
 * Hanna Hawa <hannah@marvell.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

/**
 * @file pinctrl-armada-ap806.c
 * @author Thomas Petazzoni (thomas.petazzoni@free-electrons.com)
 * @author Hanna Hawa (hannah@marvell.com)
 * @brief Marvell Armada AP806 应用处理器块的引脚控制数据表与驱动注册入口
 *
 * @details 本文件基于 `pinctrl-mvebu.c` 通用框架，只描述 Armada 80x0 系列里
 *          AP806 这块应用处理器（Application Processor）复合体的 MPP 复用关系，
 *          自身不实现任何寄存器逻辑。
 *
 *          - `armada_ap806_mpp_modes` 是核心数据表，按 `MPP_MODE` 逐个列出引脚号
 *            0 到 19，每个模式下用若干 `MPP_FUNCTION` 条目编码
 *            "写入 MPP 域的取值、功能名、子信号名"，例如取值 1 对应 SDIO 总线的
 *            各信号，取值 3 对应串口、spi0 或 i2c0 的引脚；取值 0 一律是 gpio，
 *            即由通用框架在探测时识别并写入方向能力位。
 *            表中没有变体裁剪需求，故所有条目都用不带变体掩码的宏生成。
 *          - `armada_ap806_mpp_controls` 只有一项，声明 0 到 19 共 20 个引脚
 *            由同一个 regmap 读写回调管理，且不带组名，因此框架会把它们拆成
 *            每引脚一个组并自动命名为 `mpp` 加引脚号。
 *          - `armada_ap806_mpp_gpio_ranges` 给出一个覆盖这 20 个引脚的 GPIO 范围，
 *            注册后由 gpio 子系统按同一编号使用。
 *
 * @note 本文件同时保留 Linux 原版的设备树匹配表与探针函数，它们被放在零恒假
 *       预处理分支里，实际生效的是改用 Xvisor 设备模型的同名实现；
 *       `armada_ap806_mpp_modes` 是可写的静态表，模式数据本身也直接复用
 *       静态的 `armada_ap806_pinctrl_info`，故不支持重复绑定。
 *       属代码现状，本批仅登记不改。
 * @note 模式表中引脚 5 的 i2c0 子信号名写作 sdk，按同类表的命名应为 sck，
 *       该字段只用于调试展示与功能匹配的子名标注，不影响寄存器取值。
 *       属代码现状，本批仅登记不改。
 */

#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/platform_device.h>

#include "pinctrl-mvebu.h"

static struct mvebu_mpp_mode armada_ap806_mpp_modes[] = {
    MPP_MODE(0, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "clk"), MPP_FUNCTION(3, "spi0", "clk")),
    MPP_MODE(1, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "cmd"), MPP_FUNCTION(3, "spi0", "miso")),
    MPP_MODE(2, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "d0"), MPP_FUNCTION(3, "spi0", "mosi")),
    MPP_MODE(3, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "d1"), MPP_FUNCTION(3, "spi0", "cs0n")),
    MPP_MODE(4, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "d2"), MPP_FUNCTION(3, "i2c0", "sda")),
    MPP_MODE(5, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "d3"), MPP_FUNCTION(3, "i2c0", "sdk")),
    MPP_MODE(6, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "ds")),
    MPP_MODE(7, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "d4"), MPP_FUNCTION(3, "uart1", "rxd")),
    MPP_MODE(8, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "d5"), MPP_FUNCTION(3, "uart1", "txd")),
    MPP_MODE(9, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "d6"), MPP_FUNCTION(3, "spi0", "cs1n")),
    MPP_MODE(10, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "d7")),
    MPP_MODE(11, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(3, "uart0", "txd")),
    MPP_MODE(12, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(1, "sdio", "pw_off"), MPP_FUNCTION(2, "sdio", "hw_rst")),
    MPP_MODE(13, MPP_FUNCTION(0, "gpio", NULL)),
    MPP_MODE(14, MPP_FUNCTION(0, "gpio", NULL)),
    MPP_MODE(15, MPP_FUNCTION(0, "gpio", NULL)),
    MPP_MODE(16, MPP_FUNCTION(0, "gpio", NULL)),
    MPP_MODE(17, MPP_FUNCTION(0, "gpio", NULL)),
    MPP_MODE(18, MPP_FUNCTION(0, "gpio", NULL)),
    MPP_MODE(19, MPP_FUNCTION(0, "gpio", NULL), MPP_FUNCTION(3, "uart0", "rxd"), MPP_FUNCTION(4, "sdio", "pw_off")),
};

static struct mvebu_pinctrl_soc_info armada_ap806_pinctrl_info;

#if 0
static const struct of_device_id armada_ap806_pinctrl_of_match[] = {
    {
        .compatible = "marvell,ap806-pinctrl",
    },
    { },
};
#endif

static const struct mvebu_mpp_ctrl armada_ap806_mpp_controls[] = {
    MPP_FUNC_CTRL(0, 19, NULL, mvebu_regmap_mpp_ctrl),
};

static struct pinctrl_gpio_range armada_ap806_mpp_gpio_ranges[] = {
    MPP_GPIO_RANGE(0, 0, 0, 20),
};

#if 0
/**
 * @brief Linux 原版探针：按设备树匹配结果装配 AP806 的 SoC 信息并注册引脚控制
 *
 * @details 先用匹配表做设备树匹配，未匹配或没有父设备时返回 `-ENODEV`；
 *          随后复用静态的 SoC 信息结构，把变体置 0 表示 AP806 不区分修订版本，
 *          再依次填入控制项表及其条数、GPIO 范围表及其条数、模式表，
 *          其中模式条数取自唯一控制项的引脚数而非模式数组的长度。
 *          最后把结构挂到平台设备的私有数据，转由 regmap 版通用探针以父设备的
 *          syscon 区域、零偏移完成建组与注册。
 *
 * @param[in] pdev 平台设备，必须带有父设备且其设备树节点能匹配成功
 * @return 成功返回通用 regmap 探针的返回值；未匹配或无父设备返回 `-ENODEV`
 *
 * @note 本函数位于零恒假预处理分支内，编译时并不生效，仅作原版实现存档。
 *       属代码现状，本批仅登记不改。
 */
static int armada_ap806_pinctrl_probe(struct platform_device *pdev)
{
    struct mvebu_pinctrl_soc_info *soc = &armada_ap806_pinctrl_info;
    const struct of_device_id *match =
        of_match_device(armada_ap806_pinctrl_of_match, &pdev->dev);

    if (!match || !pdev->dev.parent)
        return -ENODEV;

    soc->variant = 0; /* no variants for Armada AP806 */
    soc->controls = armada_ap806_mpp_controls;
    soc->ncontrols = ARRAY_SIZE(armada_ap806_mpp_controls);
    soc->gpioranges = armada_ap806_mpp_gpio_ranges;
    soc->ngpioranges = ARRAY_SIZE(armada_ap806_mpp_gpio_ranges);
    soc->modes = armada_ap806_mpp_modes;
    soc->nmodes = armada_ap806_mpp_controls[0].npins;

    pdev->dev.platform_data = soc;

    return mvebu_pinctrl_simple_regmap_probe(pdev, pdev->dev.parent, 0);
}

static struct platform_driver armada_ap806_pinctrl_driver = {
    .driver = {
        .name = "armada-ap806-pinctrl",
        .of_match_table = of_match_ptr(armada_ap806_pinctrl_of_match),
    },
    .probe = armada_ap806_pinctrl_probe,
};

builtin_platform_driver(armada_ap806_pinctrl_driver);
#else

/**
 * @brief 生效的探针：装配 AP806 的 SoC 信息并交给通用 regmap 框架注册
 *
 * @details 直接取用静态的 SoC 信息结构（不动态分配），设备没有父节点时返回
 *          `-ENODEV`；随后把变体置 0，表示 AP806 没有需要区分的功能子集，
 *          并把本文件的控制项表与控制项数、GPIO 范围表与范围数、模式表依次填入，
 *          其中模式条数取唯一控制项所覆盖的引脚数。最后用 `dev_set_platdata()`
 *          把结构挂回设备，再调用 `mvebu_pinctrl_simple_regmap_probe()`，
 *          以父设备的 syscon regmap 和零偏移完成建组、建功能与注册。
 *
 * @param[in] dev 已匹配到本驱动的设备，必须带有父设备
 * @return 成功返回通用 regmap 探针的返回值；无父设备返回 `-ENODEV`；
 *         其内部分配失败时返回 `-ENOMEM` 或 regmap 取得失败的错误码
 *
 * @note 模式条数来自控制项的引脚数而不是模式数组的长度，两者一旦因改表而不一致
 *       就会漏挂或多挂模式；本函数也不做设备树匹配判定，完全依赖框架的匹配表
 *       保证入口正确。属代码现状，本批仅登记不改。
 */
static int armada_ap806_pinctrl_probe(vmm_device_t *dev)
{
    struct mvebu_pinctrl_soc_info *soc = &armada_ap806_pinctrl_info;

    if (!dev->parent) {
        return -ENODEV;
    }

    soc->variant     = 0; /* no variants for Armada AP806 */
    soc->controls    = armada_ap806_mpp_controls;
    soc->ncontrols   = ARRAY_SIZE(armada_ap806_mpp_controls);
    soc->gpioranges  = armada_ap806_mpp_gpio_ranges;
    soc->ngpioranges = ARRAY_SIZE(armada_ap806_mpp_gpio_ranges);
    soc->modes       = armada_ap806_mpp_modes;
    soc->nmodes      = armada_ap806_mpp_controls[0].npins;

    dev_set_platdata(dev, soc);

    return mvebu_pinctrl_simple_regmap_probe(dev, dev->parent, 0);
}

static struct vmm_device_tree_nodeid armada_ap806_pinctrl_of_match[] = {
    {.compatible = "marvell,ap806-pinctrl"},
    {/* end of list */},
};

static vmm_driver_t armada_ap806_pinctrl_driver = {
    .name        = "armada-ap806-pinctrl",
    .match_table = armada_ap806_pinctrl_of_match,
    .probe       = armada_ap806_pinctrl_probe,
};

/**
 * @brief 模块入口：把 AP806 引脚控制驱动注册进 Xvisor 的平台设备驱动模型
 *
 * @details 仅把本文件的驱动对象（含驱动名、设备树匹配表与探针函数）交给
 *          `vmm_device_driver_register_driver()`，由框架去匹配设备并回调探针。
 *          该函数由模块声明宏作为初始化钩子引用。
 *
 * @return 返回驱动注册的结果，成功为 0，失败为相应的负错误码
 */
static int __init armada_ap806_pinctrl_init(void)
{
    return vmm_device_driver_register_driver(&armada_ap806_pinctrl_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit armada_ap806_pinctrl_exit(void)
{
    vmm_device_driver_unregister_driver(&armada_ap806_pinctrl_driver);
}

#define MODULE_DESC      "Marvell Armada AP806 Pin Controller"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 1
#define MODULE_INIT      armada_ap806_pinctrl_init
#define MODULE_EXIT      armada_ap806_pinctrl_exit

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
#endif
