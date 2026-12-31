/**
 * @file drivers/clk/mvebu/cp110-system-controller.c
 * @brief 中文简要说明
 */
/*
 * Marvell Armada CP110 System Controller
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
 * @file cp110-system-controller.c
 * @brief Marvell Armada CP110 系统控制器的时钟驱动。
 *
 * 以 1 吉赫兹 APLL 为根，派生 PPv2、EIP、Core、NAND 与 SDIO 五个核心时钟，
 * 再注册 32 个外设门控时钟；门控位集中在电源管理时钟门控寄存器里，
 * 各门控按芯片内部的父子关系挂到核心时钟或其它门控之下。
 */

/*
 * CP110 has 6 core clocks:
 *
 *  - APLL      (1 Ghz)
 *    - PPv2 core   (1/3 APLL)
 *    - EIP     (1/2 APLL)
 *     - Core       (1/2 EIP)
 *    - SDIO        (2/5 APLL)
 *
 *  - NAND clock, which is either:
 *    - Equal to SDIO clock
 *    - 2/5 APLL
 *
 * CP110 has 32 gatable clocks, for the various peripherals in the
 * IP. They have fairly complicated parent/child relationships.
 */

#define pr_fmt(fmt) "cp110-system-controller: " fmt

#include <linux/clk-provider.h>
#include <linux/init.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>

/**
 * @brief 电源管理时钟门控寄存器偏移，32 个门控位从最低位依次排列。
 */
#define CP110_PM_CLOCK_GATING_REG     0x220
/**
 * @brief NAND 闪存时钟控制寄存器偏移，用于选择 NAND 核心时钟源。
 */
#define CP110_NAND_FLASH_CLK_CTRL_REG 0x700
/**
 * @brief NAND 时钟选择位掩码，置位时 NAND 使用 APLL 的 2/5 频，清零时使用 core 时钟。
 */
#define NF_CLOCK_SEL_400_MASK         BIT(0)

/**
 * @brief 设备树时钟说明符的类型字段取值。
 *
 * 时钟说明符第一个参数选类型，第二个参数在对应类型内选下标。
 * - CP110_CLK_TYPE_CORE：核心时钟，下标直接索引查找表前 6 项。
 * - CP110_CLK_TYPE_GATABLE：门控时钟，下标要加上核心时钟个数再索引。
 */
enum {
    CP110_CLK_TYPE_CORE,
    CP110_CLK_TYPE_GATABLE,
};

/**
 * @brief 核心时钟个数，核心时钟占用查找表前 6 项。
 */
#define CP110_MAX_CORE_CLOCKS    6
/**
 * @brief 门控时钟个数，与门控寄存器位数一致。
 */
#define CP110_MAX_GATABLE_CLOCKS 32

/**
 * @brief 查找表总项数，等于核心时钟与门控时钟个数之和。
 */
#define CP110_CLK_NUM            (CP110_MAX_CORE_CLOCKS + CP110_MAX_GATABLE_CLOCKS)

/**
 * @brief 核心时钟下标：APLL 根时钟。
 */
#define CP110_CORE_APLL          0
/**
 * @brief 核心时钟下标：PPv2 核心时钟，等于 APLL 的三分之一。
 */
#define CP110_CORE_PPV2          1
/**
 * @brief 核心时钟下标：EIP 时钟，等于 APLL 的二分之一。
 */
#define CP110_CORE_EIP           2
/**
 * @brief 核心时钟下标：Core 时钟，等于 EIP 的二分之一。
 */
#define CP110_CORE_CORE          3
/**
 * @brief 核心时钟下标：NAND 核心时钟。
 */
#define CP110_CORE_NAND          4
/**
 * @brief 核心时钟下标：SDIO 核心时钟，等于 APLL 的 2/5 频。
 */
#define CP110_CORE_SDIO          5

/* A number of gatable clocks need special handling */
/**
 * @brief 门控位号与名字表下标：音频门控。
 */
#define CP110_GATE_AUDIO         0
/**
 * @brief 门控位号与名字表下标：通信单元门控。
 */
#define CP110_GATE_COMM_UNIT     1
/**
 * @brief 门控位号与名字表下标：NAND 门控。
 */
#define CP110_GATE_NAND          2
/**
 * @brief 门控位号与名字表下标：PPv2 门控。
 */
#define CP110_GATE_PPV2          3
/**
 * @brief 门控位号与名字表下标：SDIO 门控。
 */
#define CP110_GATE_SDIO          4
/**
 * @brief 门控位号与名字表下标：MG 域门控。
 */
#define CP110_GATE_MG            5
/**
 * @brief 门控位号与名字表下标：MG 核心门控。
 */
#define CP110_GATE_MG_CORE       6
/**
 * @brief 门控位号与名字表下标：XOR1 门控。
 */
#define CP110_GATE_XOR1          7
/**
 * @brief 门控位号与名字表下标：XOR0 门控。
 */
#define CP110_GATE_XOR0          8
/**
 * @brief 门控位号与名字表下标：GOP 显示门控。
 */
#define CP110_GATE_GOP_DP        9
/**
 * @brief 门控位号与名字表下标：PCIe x1 通道 0 门控。
 */
#define CP110_GATE_PCIE_X1_0     11
/**
 * @brief 门控位号与名字表下标：PCIe x1 通道 1 门控。
 */
#define CP110_GATE_PCIE_X1_1     12
/**
 * @brief 门控位号与名字表下标：PCIe x4 门控。
 */
#define CP110_GATE_PCIE_X4       13
/**
 * @brief 门控位号与名字表下标：PCIe 与 XOR 公共父门控。
 */
#define CP110_GATE_PCIE_XOR      14
/**
 * @brief 门控位号与名字表下标：SATA 门控。
 */
#define CP110_GATE_SATA          15
/**
 * @brief 门控位号与名字表下标：SATA 与 USB 公共父门控。
 */
#define CP110_GATE_SATA_USB      16
/**
 * @brief 门控位号与名字表下标：主门控，多数外设的父节点。
 */
#define CP110_GATE_MAIN          17
/**
 * @brief 门控位号与名字表下标：SDMMC 与 GOP 公共父门控。
 */
#define CP110_GATE_SDMMC_GOP     18
/**
 * @brief 门控位号与名字表下标：慢速 IO 门控。
 */
#define CP110_GATE_SLOW_IO       21
/**
 * @brief 门控位号与名字表下标：USB3 主机 0 门控。
 */
#define CP110_GATE_USB3H0        22
/**
 * @brief 门控位号与名字表下标：USB3 主机 1 门控。
 */
#define CP110_GATE_USB3H1        23
/**
 * @brief 门控位号与名字表下标：USB3 设备门控。
 */
#define CP110_GATE_USB3DEV       24
/**
 * @brief 门控位号与名字表下标：EIP150 门控。
 */
#define CP110_GATE_EIP150        25
/**
 * @brief 门控位号与名字表下标：EIP197 门控。
 */
#define CP110_GATE_EIP197        26

/**
 * @brief 门控时钟基础名表，下标与门控位号一致。
 *
 * 数组有空缺项，空缺下标没有对应门控时钟，探针会跳过。
 */
static const char *const gate_base_names[] = {
    [CP110_GATE_AUDIO] = "audio",     [CP110_GATE_COMM_UNIT] = "communit",   [CP110_GATE_NAND] = "nand",          [CP110_GATE_PPV2] = "ppv2",
    [CP110_GATE_SDIO] = "sdio",       [CP110_GATE_MG] = "mg-domain",         [CP110_GATE_MG_CORE] = "mg-core",    [CP110_GATE_XOR1] = "xor1",
    [CP110_GATE_XOR0] = "xor0",       [CP110_GATE_GOP_DP] = "gop-dp",        [CP110_GATE_PCIE_X1_0] = "pcie_x10", [CP110_GATE_PCIE_X1_1] = "pcie_x11",
    [CP110_GATE_PCIE_X4] = "pcie_x4", [CP110_GATE_PCIE_XOR] = "pcie-xor",    [CP110_GATE_SATA] = "sata",          [CP110_GATE_SATA_USB] = "sata-usb",
    [CP110_GATE_MAIN] = "main",       [CP110_GATE_SDMMC_GOP] = "sd-mmc-gop", [CP110_GATE_SLOW_IO] = "slow-io",    [CP110_GATE_USB3H0] = "usb3h0",
    [CP110_GATE_USB3H1] = "usb3h1",   [CP110_GATE_USB3DEV] = "usb3dev",      [CP110_GATE_EIP150] = "eip150",      [CP110_GATE_EIP197] = "eip197"};

/**
 * @struct cp110_gate_clock
 * @brief 一个门控时钟的私有数据。
 *
 * 所有门控共用同一个门控寄存器，只靠位号区分。
 * - hw：内嵌的硬件时钟句柄，注册后交给时钟框架。
 * - regmap：系统控制器寄存器映射。
 * - bit_idx：门控位号，置 1 打开时钟。
 */
struct cp110_gate_clock {
    struct clock_hw hw;
    struct regmap  *regmap;
    uint8_t         bit_idx;
};

/**
 * @brief 由硬件时钟句柄反查外层门控时钟。
 *
 * 以 hw 成员为锚点做 container_of，得到 cp110_gate_clock 指针。
 * @param hw 内嵌的硬件时钟句柄。
 * @return 外层 cp110_gate_clock 指针。
 */
#define to_cp110_gate_clock(hw) container_of(hw, struct cp110_gate_clock, hw)

/**
 * @brief 打开门控时钟。
 *
 * 在门控寄存器里把本门控对应的位同时作为掩码与值传入更新接口，即置 1；
 * 更新接口内部完成读改写，只需一次调用。
 * @param hw 待打开的时钟硬件句柄。
 * @return 恒返回 0，更新接口的返回值被忽略。
 */
static int cp110_gate_enable(struct clock_hw *hw)
{
    struct cp110_gate_clock *gate = to_cp110_gate_clock(hw);

    regmap_update_bits(gate->regmap, CP110_PM_CLOCK_GATING_REG, BIT(gate->bit_idx), BIT(gate->bit_idx));

    return 0;
}

/**
 * @brief 关闭门控时钟。
 *
 * 在门控寄存器里把本门控对应的位清零，更新接口内部完成读改写。
 * @param hw 待关闭的时钟硬件句柄。
 */
static void cp110_gate_disable(struct clock_hw *hw)
{
    struct cp110_gate_clock *gate = to_cp110_gate_clock(hw);

    regmap_update_bits(gate->regmap, CP110_PM_CLOCK_GATING_REG, BIT(gate->bit_idx), 0);
}

/**
 * @brief 查询门控时钟是否已打开。
 *
 * 读出整个门控寄存器，返回本门控位所在的位值。
 * @param hw 待查询的时钟硬件句柄。
 * @return 门控位为 1 时返回该位的权值，为 0 时返回 0。
 */
static int cp110_gate_is_enabled(struct clock_hw *hw)
{
    struct cp110_gate_clock *gate = to_cp110_gate_clock(hw);
    uint32_t                 val;

    regmap_read(gate->regmap, CP110_PM_CLOCK_GATING_REG, &val);

    return val & BIT(gate->bit_idx);
}

/**
 * @brief 门控时钟操作集，挂接打开、关闭与状态查询三个回调。
 */
static const struct clock_ops cp110_gate_ops = {
    .enable     = cp110_gate_enable,
    .disable    = cp110_gate_disable,
    .is_enabled = cp110_gate_is_enabled,
};

/**
 * @brief 注册一个门控时钟。
 *
 * 先分配私有数据并清零初始化结构，填入名字、门控操作集与唯一父时钟，
 * 再记录寄存器映射与门控位号，最后注册到时钟框架。注册失败时释放刚
 * 分配的内存并返回错误指针；成功时内存归调用方，由注销函数释放。
 * @param name 时钟名。
 * @param parent_name 父时钟名。
 * @param regmap 系统控制器寄存器映射。
 * @param bit_idx 门控位号。
 * @return 成功返回硬件时钟句柄，内存不足或注册失败返回错误指针。
 */
static struct clock_hw *cp110_register_gate(const char *name, const char *parent_name, struct regmap *regmap, uint8_t bit_idx)
{
    struct cp110_gate_clock *gate;
    struct clock_hw         *hw;
    struct clock_init_data   init;
    int                      ret;

    gate = kzalloc(sizeof(*gate), GFP_KERNEL);

    if (!gate) {
        return ERR_PTR(-ENOMEM);
    }

    memset(&init, 0, sizeof(init));

    init.name         = name;
    init.ops          = &cp110_gate_ops;
    init.parent_names = &parent_name;
    init.num_parents  = 1;

    gate->regmap      = regmap;
    gate->bit_idx     = bit_idx;
    gate->hw.init     = &init;

    hw                = &gate->hw;
    ret               = clock_hw_register(NULL, hw);

    if (ret) {
        kfree(gate);
        hw = ERR_PTR(ret);
    }

    return hw;
}

/**
 * @brief 注销门控时钟并释放私有数据。
 *
 * 先从时钟框架注销，再由硬件句柄反查外层结构并释放。
 * @param hw 待注销的硬件时钟句柄。
 */
static void cp110_unregister_gate(struct clock_hw *hw)
{
    clock_hw_unregister(hw);
    kfree(to_cp110_gate_clock(hw));
}

/**
 * @brief 设备树时钟说明符到硬件时钟句柄的解析。
 *
 * 说明符第一个参数是类型，第二个参数是类型内下标。核心类型直接用下标
 * 索引查找表；门控类型把下标加上核心时钟个数再索引。类型未知或下标
 * 越界返回 -EINVAL 编码的错误指针。
 * @param clkspec 设备树时钟说明符，携带类型与下标两个参数。
 * @param data onecell 查找表。
 * @return 对应的硬件时钟句柄，越界或类型非法时返回错误指针。
 * @note 两处上界判断都写成大于而不是大于等于，下标正好等于上限时仍会
 * 访问查找表，核心类型会取到门控项，门控类型会越界读到表尾之外。
 * 属代码现状，本批仅登记不改。
 */
static struct clock_hw *cp110_of_clock_get(struct of_phandle_args *clkspec, void *data)
{
    struct clock_hw_onecell_data *clock_data = data;
    uint32_t                      type       = clkspec->args[0];
    uint32_t                      idx        = clkspec->args[1];

    if (type == CP110_CLK_TYPE_CORE) {
        if (idx > CP110_MAX_CORE_CLOCKS) {
            return ERR_PTR(-EINVAL);
        }

        return clock_data->hws[idx];
    } else if (type == CP110_CLK_TYPE_GATABLE) {
        if (idx > CP110_MAX_GATABLE_CLOCKS) {
            return ERR_PTR(-EINVAL);
        }

        return clock_data->hws[CP110_MAX_CORE_CLOCKS + idx];
    }

    return ERR_PTR(-EINVAL);
}

#if 0
/**
 * @brief 旧实现：用内核设备树接口拼出带地址前缀的时钟名。
 *
 * 名字为空时直接返回空指针，否则读取 reg 属性翻译成物理地址再拼接；
 * 本实现处于零恒假预处理分支中，不参与编译。
 * @param dev 用于分配内存的设备。
 * @param np 系统控制器节点。
 * @param name 时钟基础名，可为空。
 * @return 新分配的字符串，名字为空或失败时返回空指针。
 */
static char *cp110_unique_name(struct device *dev, struct device_node *np,
                               const char *name)
{
    const __be32 *reg;
    uint64_t addr;

    /* Do not create a name if there is no clock */
    if (!name)
        return NULL;

    reg = of_get_property(np, "reg", NULL);
    addr = of_translate_address(np, reg);
    return devm_kasprintf(dev, GFP_KERNEL, "%llx-%s",
                          (uint64_t)addr, name);
}
#else
/**
 * @brief 用寄存器基地址加基础名拼出唯一时钟名。
 *
 * 名字为空表示该门控不存在，直接返回空指针；随后取节点第 0 个地址区，
 * 解析失败也返回空指针，成功则按「十六进制地址-基础名」格式化后由设备
 * 托管复制一份。
 * @param dev 用于分配字符串的设备。
 * @param np 系统控制器节点，提供 reg 地址。
 * @param name 时钟基础名，可为空。
 * @return 设备托管的唯一名字符串，名字为空或地址解析失败时返回空指针。
 */
static char *cp110_unique_name(struct device *dev, struct device_node *np, const char *name)
{
    int             rc;
    char            str[128];
    physical_addr_t addr;

    /* Do not create a name if there is no clock */
    if (!name) {
        return NULL;
    }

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
static int cp110_syscon_common_probe(struct platform_device *pdev,
                                     struct device_node *syscon_node)
#else
/**
 * @brief CP110 时钟的公共探针。
 *
 * 由系统控制器节点取得 regmap，读出 NAND 时钟控制寄存器以决定 NAND 核心
 * 时钟源。分配查找表并清零后，依次注册 APLL 根时钟、APLL 三分之一的
 * PPv2、二分之一的 EIP、再二分之一的 Core、按选择位决定源的 NAND、以及
 * APLL 2/5 频的 SDIO。接着为名字表里每个非空项按芯片内部父子关系选定
 * 父时钟并注册门控，最后把查找表注册为设备树时钟提供者。任一步失败都
 * 按注册顺序逆序注销已注册的时钟再返回。
 * @param dev 时钟所属设备，同时作为各内存的归属者。
 * @param syscon_node 提供 regmap 的系统控制器节点。
 * @return 成功返回 0，regmap 获取、寄存器读取、内存分配或时钟注册失败
 * 时返回对应错误码。
 */
static int cp110_syscon_common_probe(struct device *dev, struct device_node *syscon_node)
#endif
{
    struct regmap *regmap;
#if 0
    struct device *dev = &pdev->dev;
#endif
    struct device_node           *np = dev->of_node;
    const char                   *ppv2_name, *apll_name, *core_name, *eip_name, *nand_name, *sdio_name;
    struct clock_hw_onecell_data *cp110_clock_data;
    struct clock_hw              *hw, **cp110_clocks;
    uint32_t                      nand_clock_ctrl;
    int                           i, ret;
    char                         *gate_name[ARRAY_SIZE(gate_base_names)];

    regmap = syscon_node_to_regmap(syscon_node);

    if (IS_ERR(regmap)) {
        return PTR_ERR(regmap);
    }

    ret = regmap_read(regmap, CP110_NAND_FLASH_CLK_CTRL_REG, &nand_clock_ctrl);

    if (ret) {
        return ret;
    }

    cp110_clock_data = devm_kzalloc(dev, sizeof(*cp110_clock_data) + sizeof(struct clock_hw *) * CP110_CLK_NUM, GFP_KERNEL);

    if (!cp110_clock_data) {
        return -ENOMEM;
    }

    cp110_clocks          = cp110_clock_data->hws;
    cp110_clock_data->num = CP110_CLK_NUM;

    /* Register the APLL which is the root of the hw tree */
    apll_name             = cp110_unique_name(dev, syscon_node, "apll");
    hw                    = clock_hw_register_fixed_rate(NULL, apll_name, NULL, 0, 1000 * 1000 * 1000);

    if (IS_ERR(hw)) {
        ret = PTR_ERR(hw);
        goto fail_apll;
    }

    cp110_clocks[CP110_CORE_APLL] = hw;

    /* PPv2 is APLL/3 */
    ppv2_name                     = cp110_unique_name(dev, syscon_node, "ppv2-core");
    hw                            = clock_hw_register_fixed_factor(NULL, ppv2_name, apll_name, 0, 1, 3);

    if (IS_ERR(hw)) {
        ret = PTR_ERR(hw);
        goto fail_ppv2;
    }

    cp110_clocks[CP110_CORE_PPV2] = hw;

    /* EIP clock is APLL/2 */
    eip_name                      = cp110_unique_name(dev, syscon_node, "eip");
    hw                            = clock_hw_register_fixed_factor(NULL, eip_name, apll_name, 0, 1, 2);

    if (IS_ERR(hw)) {
        ret = PTR_ERR(hw);
        goto fail_eip;
    }

    cp110_clocks[CP110_CORE_EIP] = hw;

    /* Core clock is EIP/2 */
    core_name                    = cp110_unique_name(dev, syscon_node, "core");
    hw                           = clock_hw_register_fixed_factor(NULL, core_name, eip_name, 0, 1, 2);

    if (IS_ERR(hw)) {
        ret = PTR_ERR(hw);
        goto fail_core;
    }

    cp110_clocks[CP110_CORE_CORE] = hw;
    /* NAND can be either APLL/2.5 or core clock */
    nand_name                     = cp110_unique_name(dev, syscon_node, "nand-core");

    if (nand_clock_ctrl & NF_CLOCK_SEL_400_MASK) {
        hw = clock_hw_register_fixed_factor(NULL, nand_name, apll_name, 0, 2, 5);
    } else {
        hw = clock_hw_register_fixed_factor(NULL, nand_name, core_name, 0, 1, 1);
    }

    if (IS_ERR(hw)) {
        ret = PTR_ERR(hw);
        goto fail_nand;
    }

    cp110_clocks[CP110_CORE_NAND] = hw;

    /* SDIO clock is APLL/2.5 */
    sdio_name                     = cp110_unique_name(dev, syscon_node, "sdio-core");
    hw                            = clock_hw_register_fixed_factor(NULL, sdio_name, apll_name, 0, 2, 5);

    if (IS_ERR(hw)) {
        ret = PTR_ERR(hw);
        goto fail_sdio;
    }

    cp110_clocks[CP110_CORE_SDIO] = hw;

    /* create the unique name for all the gate clocks */
    for (i = 0; i < ARRAY_SIZE(gate_base_names); i++) {
        gate_name[i] = cp110_unique_name(dev, syscon_node, gate_base_names[i]);
    }

    for (i = 0; i < ARRAY_SIZE(gate_base_names); i++) {
        const char *parent;

        if (gate_name[i] == NULL) {
            continue;
        }

        switch (i) {
            case CP110_GATE_AUDIO:
            case CP110_GATE_COMM_UNIT:
            case CP110_GATE_EIP150:
            case CP110_GATE_EIP197:
            case CP110_GATE_SLOW_IO:
                parent = gate_name[CP110_GATE_MAIN];
                break;

            case CP110_GATE_MG:
                parent = gate_name[CP110_GATE_MG_CORE];
                break;

            case CP110_GATE_NAND:
                parent = nand_name;
                break;

            case CP110_GATE_PPV2:
                parent = ppv2_name;
                break;

            case CP110_GATE_SDIO:
                parent = sdio_name;
                break;

            case CP110_GATE_GOP_DP:
                parent = gate_name[CP110_GATE_SDMMC_GOP];
                break;

            case CP110_GATE_XOR1:
            case CP110_GATE_XOR0:
            case CP110_GATE_PCIE_X1_0:
            case CP110_GATE_PCIE_X1_1:
            case CP110_GATE_PCIE_X4:
                parent = gate_name[CP110_GATE_PCIE_XOR];
                break;

            case CP110_GATE_SATA:
            case CP110_GATE_USB3H0:
            case CP110_GATE_USB3H1:
            case CP110_GATE_USB3DEV:
                parent = gate_name[CP110_GATE_SATA_USB];
                break;

            default:
                parent = core_name;
                break;
        }

        hw = cp110_register_gate(gate_name[i], parent, regmap, i);

        if (IS_ERR(hw)) {
            ret = PTR_ERR(hw);
            goto fail_gate;
        }

        cp110_clocks[CP110_MAX_CORE_CLOCKS + i] = hw;
    }

    ret = of_clock_add_hw_provider(np, cp110_of_clock_get, cp110_clock_data);

    if (ret) {
        goto fail_clock_add;
    }

#if 0
    platform_set_drvdata(pdev, cp110_clocks);
#else
    platform_set_drvdata(dev, cp110_clocks);
#endif

    return 0;

fail_clock_add:
fail_gate:

    for (i = 0; i < CP110_MAX_GATABLE_CLOCKS; i++) {
        hw = cp110_clocks[CP110_MAX_CORE_CLOCKS + i];

        if (hw) {
            cp110_unregister_gate(hw);
        }
    }

    clock_hw_unregister_fixed_factor(cp110_clocks[CP110_CORE_SDIO]);
fail_sdio:
    clock_hw_unregister_fixed_factor(cp110_clocks[CP110_CORE_NAND]);
fail_nand:
    clock_hw_unregister_fixed_factor(cp110_clocks[CP110_CORE_CORE]);
fail_core:
    clock_hw_unregister_fixed_factor(cp110_clocks[CP110_CORE_EIP]);
fail_eip:
    clock_hw_unregister_fixed_factor(cp110_clocks[CP110_CORE_PPV2]);
fail_ppv2:
    clock_hw_unregister_fixed_rate(cp110_clocks[CP110_CORE_APLL]);
fail_apll:
    return ret;
}

#if 0
/**
 * @brief 旧绑定探针：平台设备时代码路径。
 *
 * 打印旧设备树绑定弃用告警后，以平台设备自身节点作为系统控制器调用
 * 公共探针；本实现处于零恒假预处理分支中，不参与编译。
 * @param pdev 平台设备。
 * @return 公共探针的返回值。
 */
static int cp110_syscon_legacy_clock_probe(struct platform_device *pdev)
{
    dev_warn(&pdev->dev, FW_WARN "Using legacy device tree binding\n");
    dev_warn(&pdev->dev, FW_WARN "Update your device tree:\n");
    dev_warn(&pdev->dev, FW_WARN
             "This binding won't be supported in future kernels\n");

    return cp110_syscon_common_probe(pdev, pdev->dev.of_node);
}

/**
 * @brief 旧绑定下纯时钟节点探针。
 *
 * 以父节点作为系统控制器调用公共探针；本实现处于零恒假预处理分支中，
 * 不参与编译。
 * @param pdev 时钟平台设备。
 * @return 公共探针的返回值。
 */
static int cp110_clock_probe(struct platform_device *pdev)
{
    return cp110_syscon_common_probe(pdev, pdev->dev.of_node->parent);
}

static const struct of_device_id cp110_syscon_legacy_of_match[] = {
    { .compatible = "marvell,cp110-system-controller0", },
    { }
};

static struct platform_driver cp110_syscon_legacy_driver = {
    .probe = cp110_syscon_legacy_clock_probe,
    .driver     = {
        .name   = "marvell-cp110-system-controller0",
        .of_match_table = cp110_syscon_legacy_of_match,
        .suppress_bind_attrs = true,
    },
};
builtin_platform_driver(cp110_syscon_legacy_driver);

static const struct of_device_id cp110_clock_of_match[] = {
    { .compatible = "marvell,cp110-clock", },
    { }
};

static struct platform_driver cp110_clock_driver = {
    .probe = cp110_clock_probe,
    .driver     = {
        .name   = "marvell-cp110-clock",
        .of_match_table = cp110_clock_of_match,
        .suppress_bind_attrs = true,
    },
};
builtin_platform_driver(cp110_clock_driver);
#else
/**
 * @brief 旧绑定探针：以设备自身节点作为系统控制器。
 *
 * 先打印三条旧设备树绑定弃用告警，再把设备自身节点传给公共探针。
 * @param dev 匹配到旧兼容串的设备。
 * @return 公共探针的返回值。
 */
static int cp110_syscon_legacy_clock_probe(vmm_device_t *dev)
{
    dev_warn(dev, FW_WARN "Using legacy device tree binding\n");
    dev_warn(dev, FW_WARN "Update your device tree:\n");
    dev_warn(dev, FW_WARN "This binding won't be supported in future kernels\n");

    return cp110_syscon_common_probe(dev, dev->of_node);
}

/**
 * @brief 纯时钟节点探针。
 *
 * 时钟节点本身不含寄存器，因此把父节点作为系统控制器传给公共探针。
 * @param dev 匹配到时钟兼容串的设备。
 * @return 公共探针的返回值。
 */
static int cp110_clock_probe(vmm_device_t *dev)
{
    return cp110_syscon_common_probe(dev, dev->of_node->parent);
}

/**
 * @brief 旧绑定的兼容串匹配表，匹配系统控制器节点。
 */
static struct vmm_device_tree_nodeid cp110_syscon_legacy_of_match[] = {
    {.compatible = "marvell,cp110-system-controller0"},
    {/* end of list */},
};

/**
 * @brief 旧绑定驱动，用系统控制器节点直接注册时钟。
 */
static vmm_driver_t cp110_syscon_legacy_driver = {
    .name        = "marvell-cp110-system-controller",
    .match_table = cp110_syscon_legacy_of_match,
    .probe       = cp110_syscon_legacy_clock_probe,
};

/**
 * @brief 新绑定的兼容串匹配表，匹配独立的时钟节点。
 */
static struct vmm_device_tree_nodeid cp110_clock_of_match[] = {
    {.compatible = "marvell,cp110-clock"},
    {/* end of list */},
};

/**
 * @brief 新绑定驱动，从父节点取寄存器映射注册时钟。
 */
static vmm_driver_t cp110_clock_driver = {
    .name        = "marvell-cp110-clock",
    .match_table = cp110_clock_of_match,
    .probe       = cp110_clock_probe,
};

/**
 * @brief 模块初始化，先后注册旧绑定与新绑定两个驱动。
 *
 * 旧绑定驱动注册失败时直接返回其错误码，不再注册新绑定驱动。
 * @return 两个驱动都注册成功返回 0，否则返回先失败者的错误码。
 */
static int __init cp110_system_controller_init(void)
{
    int ret;

    ret = vmm_device_driver_register_driver(&cp110_syscon_legacy_driver);

    if (ret) {
        return ret;
    }

    return vmm_device_driver_register_driver(&cp110_clock_driver);
}

/**
 * @brief 模块退出，按注册的逆序注销两个驱动。
 */
static void __exit cp110_system_controller_exit(void)
{
    vmm_device_driver_unregister_driver(&cp110_clock_driver);
    vmm_device_driver_unregister_driver(&cp110_syscon_legacy_driver);
}

/**
 * @brief 模块描述字符串。
 */
#define MODULE_DESC      "Marvel CP110 System Controller"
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
#define MODULE_INIT      cp110_system_controller_init
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










#define MODULE_EXIT      cp110_system_controller_exit

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
#endif
