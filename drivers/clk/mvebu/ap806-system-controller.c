/**
 * @file drivers/clk/mvebu/ap806-system-controller.c
 * @brief 中文简要说明
 */
/*
 * Marvell Armada AP806 System Controller
 *
 * Copyright (C) 2016 Marvell
 *
 * Thomas Petazzoni <thomas.petazzoni@free-electrons.com>
 *
 * This file is licensed under the terms of the GNU General Public
 * License version 2.  This program is licensed "as is" without any
 * warranty of any kind, whether express or implied.
 */

/**
 * @file ap806-system-controller.c
 * @brief Marvell Armada AP806 系统控制器的定频时钟驱动。
 *
 * 从系统控制器的样品配置寄存器读出 CPU 集群频率档位，注册两个 CPU 集群
 * 定频时钟、一个 1200 兆赫兹基准时钟，以及由基准时钟分频得到的 MSS 与
 * SDIO 定比时钟，最后把时钟数组注册成设备树提供者。
 */
#define pr_fmt(fmt) "ap806-system-controller: " fmt

#include <linux/clk-provider.h>
#include <linux/init.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

/**
 * @brief 样品配置寄存器的偏移，频率模式字段位于其中。
 */
#define AP806_SAR_REG               0x400
/**
 * @brief 频率模式字段的掩码，取寄存器低 5 位。
 */
#define AP806_SAR_CLKFREQ_MODE_MASK 0x1f

/**
 * @brief 本驱动注册的时钟个数，同时是查找表与句柄数组的长度。
 */
#define AP806_CLK_NUM               5

/**
 * @brief 时钟句柄数组，注册结果按固定下标存放，同时充当 onecell 查找表存储。
 */
static struct clk *ap806_clocks[AP806_CLK_NUM];

/**
 * @brief onecell 查找表描述，clks 指向句柄数组，clock_num 固定为时钟个数。
 */
static struct clock_onecell_data ap806_clock_data = {
    .clks      = ap806_clocks,
    .clock_num = AP806_CLK_NUM,
};

#if 0
/**
 * @brief 旧实现：用内核设备树接口拼出带地址前缀的时钟名。
 *
 * 读取节点的 reg 属性并翻译成物理地址，再与名字拼成唯一字符串；本实现
 * 处于零恒假预处理分支中，不参与编译。
 * @param dev 用于分配内存的设备。
 * @param np 系统控制器节点。
 * @param name 时钟基础名。
 * @return 新分配的字符串，失败时返回空指针。
 */
static char *ap806_unique_name(struct device *dev, struct device_node *np,
                               char *name)
{
    const __be32 *reg;
    uint64_t addr;

    reg = of_get_property(np, "reg", NULL);
    addr = of_translate_address(np, reg);
    return devm_kasprintf(dev, GFP_KERNEL, "%llx-%s",
                          (uint64_t)addr, name);
}
#else
/**
 * @brief 用寄存器基地址加基础名拼出唯一时钟名。
 *
 * 先取节点的第 0 个地址区得到物理地址，取不到就返回空指针；成功则按
 * 「十六进制地址-基础名」格式写入栈上缓冲区，再复制一份由设备托管。
 * @param dev 用于分配字符串的设备。
 * @param np 系统控制器节点，提供 reg 地址。
 * @param name 时钟基础名。
 * @return 设备托管的唯一名字符串，地址解析失败时返回空指针。
 */
static char *ap806_unique_name(struct device *dev, struct device_node *np, char *name)
{
    int             rc;
    char            str[128];
    physical_addr_t addr;

    rc = vmm_device_tree_regaddr(np, &addr, 0);

    if (rc) {
        return NULL;
    }

    vmm_snprintf(str, sizeof(str), "%" PRIPADDR "-%s", addr, name);
    return vmm_devm_strdup(dev, str);
}
#endif

#if 0
/**
 * @brief 旧签名版本：以平台设备加系统控制器节点调用公共探针。
 *
 * 本实现处于零恒假预处理分支中，不参与编译。
 * @param pdev 平台设备，函数内再从它取出所属设备。
 * @param syscon_node 系统控制器节点。
 * @return 公共探针的返回值。
 */
static int ap806_syscon_common_probe(struct platform_device *pdev,
                                     struct device_node *syscon_node)
#else
/**
 * @brief AP806 时钟的公共探针。
 *
 * 由系统控制器节点取得 regmap，读出样品配置寄存器并取低 5 位作为频率
 * 模式，按档位表换算成兆赫兹后转成赫兹，档位非法返回 -EINVAL。随后依次
 * 注册两个 CPU 集群定频时钟、1200 兆赫兹基准时钟，以及基准时钟除以 6 的
 * MSS 时钟、除以 3 的 SDIO 时钟；任一注册失败都按已注册的层级逐级回退
 * 注销，最后把时钟数组注册为设备树提供者。
 * @param dev 时钟所属设备，同时作为名字与时钟内存的归属者。
 * @param syscon_node 提供 regmap 的系统控制器节点。
 * @return 成功返回 0；regmap 获取、寄存器读取或时钟注册失败时返回对应
 * 错误码，频率模式非法返回 -EINVAL。
 * @note 时钟提供者被连续注册了两次，第一次的返回值被丢弃，失败时还会
 * 在未确认提供者注册结果的情况下重复添加。
 * 属代码现状，本批仅登记不改。
 */
static int ap806_syscon_common_probe(struct device *dev, struct device_node *syscon_node)
#endif
{
    uint32_t    freq_mode, cpuclock_freq;
    const char *name, *fixedclock_name;
#if 0
    struct device *dev = &pdev->dev;
#endif
    struct device_node *np = dev->of_node;
    struct regmap      *regmap;
    uint32_t            reg;
    int                 ret;

    regmap = syscon_node_to_regmap(syscon_node);

    if (IS_ERR(regmap)) {
        dev_err(dev, "cannot get regmap\n");
        return PTR_ERR(regmap);
    }

    ret = regmap_read(regmap, AP806_SAR_REG, &reg);

    if (ret) {
        dev_err(dev, "cannot read from regmap\n");
        return ret;
    }

    freq_mode = reg & AP806_SAR_CLKFREQ_MODE_MASK;

    switch (freq_mode) {
        case 0x0:
        case 0x1:
            cpuclock_freq = 2000;
            break;

        case 0x6:
        case 0x7:
            cpuclock_freq = 1800;
            break;

        case 0x4:
        case 0xB:
        case 0xD:
            cpuclock_freq = 1600;
            break;

        case 0x1a:
            cpuclock_freq = 1400;
            break;

        case 0x14:
        case 0x17:
            cpuclock_freq = 1300;
            break;

        case 0x19:
            cpuclock_freq = 1200;
            break;

        case 0x13:
        case 0x1d:
            cpuclock_freq = 1000;
            break;

        case 0x1c:
            cpuclock_freq = 800;
            break;

        case 0x1b:
            cpuclock_freq = 600;
            break;

        default:
            dev_err(dev, "invalid SAR value\n");
            return -EINVAL;
    }

    /* Convert to hertz */
    cpuclock_freq *= 1000 * 1000;

    /* CPU clocks depend on the Sample At Reset configuration */
    name            = ap806_unique_name(dev, syscon_node, "cpu-cluster-0");
    ap806_clocks[0] = clock_register_fixed_rate(dev, name, NULL, 0, cpuclock_freq);

    if (IS_ERR(ap806_clocks[0])) {
        ret = PTR_ERR(ap806_clocks[0]);
        goto fail0;
    }

    name            = ap806_unique_name(dev, syscon_node, "cpu-cluster-1");
    ap806_clocks[1] = clock_register_fixed_rate(dev, name, NULL, 0, cpuclock_freq);

    if (IS_ERR(ap806_clocks[1])) {
        ret = PTR_ERR(ap806_clocks[1]);
        goto fail1;
    }

    /* Fixed clock is always 1200 Mhz */
    fixedclock_name = ap806_unique_name(dev, syscon_node, "fixed");
    ap806_clocks[2] = clock_register_fixed_rate(dev, fixedclock_name, NULL, 0, 1200 * 1000 * 1000);

    if (IS_ERR(ap806_clocks[2])) {
        ret = PTR_ERR(ap806_clocks[2]);
        goto fail2;
    }

    /* MSS Clock is fixed clock divided by 6 */
    name            = ap806_unique_name(dev, syscon_node, "mss");
    ap806_clocks[3] = clock_register_fixed_factor(NULL, name, fixedclock_name, 0, 1, 6);

    if (IS_ERR(ap806_clocks[3])) {
        ret = PTR_ERR(ap806_clocks[3]);
        goto fail3;
    }

    /* SDIO(/eMMC) Clock is fixed clock divided by 3 */
    name            = ap806_unique_name(dev, syscon_node, "sdio");
    ap806_clocks[4] = clock_register_fixed_factor(NULL, name, fixedclock_name, 0, 1, 3);

    if (IS_ERR(ap806_clocks[4])) {
        ret = PTR_ERR(ap806_clocks[4]);
        goto fail4;
    }

    of_clock_add_provider(np, of_clock_src_onecell_get, &ap806_clock_data);
    ret = of_clock_add_provider(np, of_clock_src_onecell_get, &ap806_clock_data);

    if (ret) {
        goto fail_clock_add;
    }

    return 0;

fail_clock_add:
    clock_unregister_fixed_factor(ap806_clocks[4]);
fail4:
    clock_unregister_fixed_factor(ap806_clocks[3]);
fail3:
    clock_unregister_fixed_rate(ap806_clocks[2]);
fail2:
    clock_unregister_fixed_rate(ap806_clocks[1]);
fail1:
    clock_unregister_fixed_rate(ap806_clocks[0]);
fail0:
    return ret;
}

#if 0
/**
 * @brief 旧绑定探针：平台设备时代码路径。
 *
 * 打印三条旧设备树绑定弃用告警，然后以平台设备自身节点作为系统控制器
 * 调用公共探针；本实现处于零恒假预处理分支中，不参与编译。
 * @param pdev 平台设备。
 * @return 公共探针的返回值。
 */
static int ap806_syscon_legacy_probe(struct platform_device *pdev)
{
    dev_warn(&pdev->dev, FW_WARN "Using legacy device tree binding\n");
    dev_warn(&pdev->dev, FW_WARN "Update your device tree:\n");
    dev_warn(&pdev->dev, FW_WARN
             "This binding won't be supported in future kernel\n");

    return ap806_syscon_common_probe(pdev, pdev->dev.of_node);

}

/**
 * @brief 旧绑定下纯时钟节点探针。
 *
 * 以父节点作为系统控制器调用公共探针；本实现处于零恒假预处理分支中，
 * 不参与编译。
 * @param pdev 时钟平台设备。
 * @return 公共探针的返回值。
 */
static int ap806_clock_probe(struct platform_device *pdev)
{
    return ap806_syscon_common_probe(pdev, pdev->dev.of_node->parent);
}


static const struct of_device_id ap806_syscon_legacy_of_match[] = {
    { .compatible = "marvell,ap806-system-controller", },
    { }
};

static struct platform_driver ap806_syscon_legacy_driver = {
    .probe = ap806_syscon_legacy_probe,
    .driver     = {
        .name   = "marvell-ap806-system-controller",
        .of_match_table = ap806_syscon_legacy_of_match,
        .suppress_bind_attrs = true,
    },
};
builtin_platform_driver(ap806_syscon_legacy_driver);

static const struct of_device_id ap806_clock_of_match[] = {
    { .compatible = "marvell,ap806-clock", },
    { }
};

static struct platform_driver ap806_clock_driver = {
    .probe = ap806_clock_probe,
    .driver     = {
        .name   = "marvell-ap806-clock",
        .of_match_table = ap806_clock_of_match,
        .suppress_bind_attrs = true,
    },
};
builtin_platform_driver(ap806_clock_driver);
#else
/**
 * @brief 旧绑定探针：以设备自身节点作为系统控制器。
 *
 * 先打印三条旧设备树绑定弃用告警，再把设备自身节点传给公共探针，
 * 适用于系统控制器与时钟合一的旧节点。
 * @param dev 匹配到旧兼容串的设备。
 * @return 公共探针的返回值。
 */
static int ap806_syscon_legacy_probe(vmm_device_t *dev)
{
    dev_warn(dev, FW_WARN "Using legacy device tree binding\n");
    dev_warn(dev, FW_WARN "Update your device tree:\n");
    dev_warn(dev, FW_WARN "This binding won't be supported in future kernel\n");

    return ap806_syscon_common_probe(dev, dev->of_node);
}

/**
 * @brief 纯时钟节点探针。
 *
 * 时钟节点本身不含寄存器，因此把父节点作为系统控制器传给公共探针。
 * @param dev 匹配到时钟兼容串的设备。
 * @return 公共探针的返回值。
 */
static int ap806_clock_probe(vmm_device_t *dev)
{
    return ap806_syscon_common_probe(dev, dev->of_node->parent);
}

/**
 * @brief 旧绑定的兼容串匹配表，只匹配系统控制器节点。
 */
static struct vmm_device_tree_nodeid ap806_syscon_legacy_of_match[] = {
    {.compatible = "marvell,ap806-system-controller"},
    {/* end of list */},
};

/**
 * @brief 旧绑定驱动，用系统控制器节点直接注册时钟。
 */
static vmm_driver_t ap806_syscon_legacy_driver = {
    .name        = "marvell-ap806-system-controller",
    .match_table = ap806_syscon_legacy_of_match,
    .probe       = ap806_syscon_legacy_probe,
};

/**
 * @brief 新绑定的兼容串匹配表，匹配独立的时钟节点。
 */
static struct vmm_device_tree_nodeid ap806_clock_of_match[] = {
    {.compatible = "marvell,ap806-clock"},
    {/* end of list */},
};

/**
 * @brief 新绑定驱动，从父节点取寄存器映射注册时钟。
 */
static vmm_driver_t ap806_clock_driver = {
    .name        = "marvell-ap806-clock",
    .match_table = ap806_clock_of_match,
    .probe       = ap806_clock_probe,
};

/**
 * @brief 模块初始化，先后注册旧绑定与新绑定两个驱动。
 *
 * 旧绑定驱动注册失败时直接返回其错误码，不再注册新绑定驱动。
 * @return 两个驱动都注册成功返回 0，否则返回先失败者的错误码。
 */
static int __init ap806_system_controller_init(void)
{
    int ret;

    ret = vmm_device_driver_register_driver(&ap806_syscon_legacy_driver);

    if (ret) {
        return ret;
    }

    return vmm_device_driver_register_driver(&ap806_clock_driver);
}

/**
 * @brief 模块退出，按注册的逆序注销两个驱动。
 */
static void __exit ap806_system_controller_exit(void)
{
    vmm_device_driver_unregister_driver(&ap806_clock_driver);
    vmm_device_driver_unregister_driver(&ap806_syscon_legacy_driver);
}

/**
 * @brief 模块描述字符串。
 */
#define MODULE_DESC      "Marvel AP806 System Controller"
/**
 * @brief 模块作者字符串。
 */
#define MODULE_AUTHOR    "Anup Patel"
/**
 * @brief 模块许可证标识。
 */
#define MODULE_LICENSE   "GPL"
/**
 * @brief 模块初始化优先级。
 */
#define MODULE_IPRIORITY 1
/**
 * @brief 模块初始化入口函数名。
 */
#define MODULE_INIT      ap806_system_controller_init
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










#define MODULE_EXIT      ap806_system_controller_exit

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
#endif
