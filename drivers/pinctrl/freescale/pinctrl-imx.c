/**
 * @file drivers/pinctrl/freescale/pinctrl-imx.c
 * @brief 中文简要说明
 */
/*
 * Core driver for the imx pin controller
 *
 * Copyright (C) 2012 Freescale Semiconductor, Inc.
 * Copyright (C) 2012 Linaro Ltd.
 *
 * Author: Dong Aisheng <dong.aisheng@linaro.org>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

/**
 * @file pinctrl-imx.c
 * @brief i.MX 系列 SoC 引脚控制器的与型号无关的核心实现
 *
 * 本文件向上为 pinctrl、pinmux、pinconf 三个子系统提供 imx_pctrl_ops、
 * imx_pmx_ops、imx_pinconf_ops 三组回调，向下由各 SoC 驱动（例如
 * pinctrl-imx6q.c、pinctrl-imx25.c）通过 imx_pinctrl_soc_info 结构提供焊盘
 * 名称表、焊盘总数和行为标志，本身不含任何具体型号的焊盘数据。
 *
 * IOMUXC 寄存器布局约定：每个焊盘通常拥有独立的 mux（复用）寄存器与 pad
 * （配置）寄存器，两类寄存器在 IOMUXC 地址段内按 4 字节步长连续排布，因此
 * 焊盘序号可由寄存器偏移除以 4 反推，这一换算在
 * imx_pinctrl_parse_groups 解析设备树偏移时完成。开启 SHARE_MUX_CONF_REG
 * 标志的型号把两类信息合并进同一个 32 位寄存器：bit 22 至 bit 20 是 3 位
 * 复用模式域，低 16 位是 pad 配置域，读写时必须做读改写以保留另一半位段。
 * 寄存器窗口的虚拟地址由 vmm_device_tree_request_regmap 依据设备树 reg
 * 属性的第 0 个区间映射得到，释放时用 vmm_device_tree_regunmap_release。
 *
 * 设备树绑定格式：控制器节点的每个子节点表示一个复用功能，功能节点的每个
 * 子节点表示一个引脚组，组节点用 fsl,pins 属性描述成员。fsl,pins 是一串
 * 大端 32 位单元，普通型号每个焊盘占 6 个单元共 24 字节，依次为 mux 寄存器
 * 偏移、配置寄存器偏移、选择输入寄存器偏移、复用模式值、选择输入值、pad
 * 配置值；共享寄存器型号省略配置偏移，只占 5 个单元共 20 字节。pad 配置值
 * 的最高位表示该焊盘无需配置，置位时不会生成配置映射；bit 30 表示 SION，
 * 解析时会被搬移到 mux 寄存器专用的 IOMUXC_CONFIG_SION 位。
 *
 * 复用与通用输入的互斥：本核心只提供引脚组与配置的寄存器读写，既没有注册自身的
 * 引脚到通用输入编号范围，也没有提供把引脚号换算成通用输入号的实现，因此复用切换
 * 与通用输入占用之间的互斥完全依赖 pinctrl 核心对每个焊盘描述符的申请与释放状态，
 * 驱动在切换复用时不再检查该焊盘是否已被其他所有者占用。
 */

#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinconf.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/pinctrl/pinmux.h>
#include <linux/slab.h>

#include "../core.h"
#include "pinctrl-imx.h"

/* The bits in CONFIG cell defined in binding doc*/
#define IMX_NO_PAD_CTL 0x80000000 /* no pin config need */
#define IMX_PAD_SION   0x40000000 /* set SION */

/**
 * @brief i.MX pinctrl 核心驱动的运行时私有数据
 *
 * - dev：指向挂载本驱动的设备的指针，同时用于调试与错误打印
 * - pctl：pinctrl_register 返回的 pinctrl 设备句柄，注销时使用
 * - base：控制器寄存器窗口映射到虚拟地址空间后的基址
 * - info：指向所属 SoC 的静态描述表与解析结果
 */
struct imx_pinctrl {
    struct device                     *dev;
    pinctrl_device_t                  *pctl;
    void __iomem                      *base;
    const struct imx_pinctrl_soc_info *info;
};

/**
 * @brief 在 SoC 描述表的引脚组数组中按名称线性查找引脚组
 * @param[in] info 指向本 SoC 引脚信息的常量结构，提供 groups 数组与 ngroups 数量
 * @param[in] name 待查找的引脚组名称，通常取自设备树节点名，需与组名完全一致
 * @return 命中时返回该引脚组的常量指针；遍历结束仍未命中时返回 NULL
 */
static inline const struct imx_pin_group *imx_pinctrl_find_group_by_name(const struct imx_pinctrl_soc_info *info, const char *name)
{
    const struct imx_pin_group *grp = NULL;
    int                         i;

    for (i = 0; i < info->ngroups; i++) {
        if (!strcmp(info->groups[i].name, name)) {
            grp = &info->groups[i];
            break;
        }
    }

    return grp;
}

/**
 * @brief pinctrl 回调：返回本控制器可枚举的引脚组总数
 * @param[in] pctldev pinctrl 设备句柄，其 drvdata 保存 imx_pinctrl 私有数据
 * @return SoC 描述表中的 ngroups 字段，即设备树里所有功能下引脚组的合计数量
 */
static int imx_get_groups_count(pinctrl_device_t *pctldev)
{
    struct imx_pinctrl                *ipctl = pinctrl_dev_get_drvdata(pctldev);
    const struct imx_pinctrl_soc_info *info  = ipctl->info;

    return info->ngroups;
}

/**
 * @brief pinctrl 回调：返回指定序号引脚组的名称字符串
 * @param[in] pctldev pinctrl 设备句柄
 * @param[in] selector 引脚组序号，由上层根据 get_groups_count 的返回值枚举
 * @return 指向 groups 表中该组 name 字段的常量指针，字符串本身由设备树节点名提供
 * @note 本函数不校验 selector 是否小于 ngroups，越界序号会直接读越 groups 数组，
 *       正确性完全依赖 pinctrl 核心的调用约定，属代码现状，本批仅登记不改。
 */
static const char *imx_get_group_name(pinctrl_device_t *pctldev, unsigned selector)
{
    struct imx_pinctrl                *ipctl = pinctrl_dev_get_drvdata(pctldev);
    const struct imx_pinctrl_soc_info *info  = ipctl->info;

    return info->groups[selector].name;
}

/**
 * @brief pinctrl 回调：导出指定引脚组包含的焊盘序号数组及其长度
 * @param[in] pctldev pinctrl 设备句柄
 * @param[in] selector 引脚组序号
 * @param[out] pins 输出参数，成功时写入该组 pin_ids 数组的首地址，失败时不写
 * @param[out] npins 输出参数，成功时写入该组的焊盘个数，失败时不写
 * @return 序号不小于 ngroups 时返回 -EINVAL；否则返回 0
 * @note pctldev 经私有数据取得 info 后即被使用，两个输出指针本身未判空，
 *       调用方必须保证它们有效，属代码现状，本批仅登记不改。
 */
static int imx_get_group_pins(pinctrl_device_t *pctldev, unsigned selector, const unsigned **pins, unsigned *npins)
{
    struct imx_pinctrl                *ipctl = pinctrl_dev_get_drvdata(pctldev);
    const struct imx_pinctrl_soc_info *info  = ipctl->info;

    if (selector >= info->ngroups) {
        return -EINVAL;
    }

    *pins  = info->groups[selector].pin_ids;
    *npins = info->groups[selector].npins;

    return 0;
}

/**
 * @brief pinctrl 回调：把一个设备树引脚组节点翻译成 pinctrl 映射表
 * @param[in] pctldev pinctrl 设备句柄，同时用于调试打印和取焊盘名
 * @param[in] np 描述某个引脚组的设备树节点，节点名即组名，其父节点名即功能名
 * @param[out] map 输出参数，写入新分配的映射表首地址
 * @param[out] num_maps 输出参数，写入映射条目数
 * @return 成功返回 0；找不到同名组或节点没有父节点返回 -EINVAL；内存不足返回 -ENOMEM
 *
 * 实现流程：先按节点名找到对应的组；再统计组内需要写配置的焊盘数量，判据是
 * 配置值没有置位表示无需配置的 IMX_NO_PAD_CTL 位，条目数等于该数量加一条复用
 * 映射；随后一次性分配映射数组，第 0 项填成 PIN_MAP_TYPE_MUX_GROUP，功能名取父
 * 节点名、组名取本节点名；其余项从第 1 项起依次填 PIN_MAP_TYPE_CONFIGS_PIN，
 * 目标名用 pin_get_name 按焊盘号查询，配置指针直接指向组内 imx_pin 的 config
 * 字段，条目数固定为 1。父节点取到并用完即释放引用。
 * @note 配置映射直接引用驱动内部的 config 字段而非独立副本，其有效期依赖 devm
 *       管理的组内存不被释放；映射数组用 kmalloc 而非 devm 分配，必须由上层
 *       显式调用本驱动的 dt_free_map 才不泄漏；输出参数在取父节点之前就已写入，
 *       而父节点缺失时又把该数组释放并把错误码返回，遗留的 map 指针成为悬空值，
 *       属代码现状，本批仅登记不改。
 */
static int imx_device_tree_node_to_map(pinctrl_device_t *pctldev, struct device_node *np, struct pinctrl_map **map, unsigned *num_maps)
{
    struct imx_pinctrl                *ipctl = pinctrl_dev_get_drvdata(pctldev);
    const struct imx_pinctrl_soc_info *info  = ipctl->info;
    const struct imx_pin_group        *grp;
    struct pinctrl_map                *new_map;
    struct device_node                *parent;
    int                                map_num = 1;
    int                                i, j;

    /*
     * first find the group of this node and check if we need create
     * config maps for pins
     */
    grp = imx_pinctrl_find_group_by_name(info, np->name);

    if (!grp) {
        dev_err(info->dev, "unable to find group for node %s\n", np->name);
        return -EINVAL;
    }

    for (i = 0; i < grp->npins; i++) {
        if (!(grp->pins[i].config & IMX_NO_PAD_CTL)) {
            map_num++;
        }
    }

    new_map = kmalloc(sizeof(struct pinctrl_map) * map_num, GFP_KERNEL);

    if (!new_map) {
        return -ENOMEM;
    }

    *map      = new_map;
    *num_maps = map_num;

    /* create mux map */
    parent    = of_get_parent(np);

    if (!parent) {
        kfree(new_map);
        return -EINVAL;
    }

    new_map[0].type              = PIN_MAP_TYPE_MUX_GROUP;
    new_map[0].data.mux.function = parent->name;
    new_map[0].data.mux.group    = np->name;
    of_node_put(parent);

    /* create config map */
    new_map++;

    for (i = j = 0; i < grp->npins; i++) {
        if (!(grp->pins[i].config & IMX_NO_PAD_CTL)) {
            new_map[j].type                      = PIN_MAP_TYPE_CONFIGS_PIN;
            new_map[j].data.configs.group_or_pin = pin_get_name(pctldev, grp->pins[i].pin);
            new_map[j].data.configs.configs      = &grp->pins[i].config;
            new_map[j].data.configs.num_configs  = 1;
            j++;
        }
    }

    dev_dbg(pctldev->dev, "maps: function %s group %s num %d\n", (*map)->data.mux.function, (*map)->data.mux.group, map_num);

    return 0;
}

/**
 * @brief pinctrl 回调：释放 dt_node_to_map 分配的映射表
 * @param[in] pctldev pinctrl 设备句柄，本实现未使用
 * @param[in] map 指向待释放的映射表首地址，必须是最初分配返回的那一个指针
 * @param[in] num_maps 映射条目数，本实现未使用
 *
 * 映射表在 dt_node_to_map 中作为一整块数组分配，因此只需释放数组首地址；
 * 配置条目引用的是驱动内部的 config 字段，本身不属于该数组，无需逐项释放。
 */
static void imx_device_tree_free_map(pinctrl_device_t *pctldev, struct pinctrl_map *map, unsigned num_maps)
{
    kfree(map);
}

/**
 * @brief 提供给 pinctrl 核心的引脚组枚举与设备树映射回调集合
 *
 * 组数量、组名、组成员由静态描述表读出，设备树节点到映射的转换与释放由本驱动完成。
 */
static const struct pinctrl_ops imx_pctrl_ops = {
    .get_groups_count = imx_get_groups_count,
    .get_group_name   = imx_get_group_name,
    .get_group_pins   = imx_get_group_pins,
    .dt_node_to_map   = imx_device_tree_node_to_map,
    .dt_free_map      = imx_device_tree_free_map,

};

/**
 * @brief pinmux 回调：把某功能下整组焊盘切换到目标复用模式并设置选择输入
 * @param[in] pctldev pinctrl 设备句柄，其 drvdata 提供寄存器基址与 SoC 信息
 * @param[in] selector 功能序号，仅用于调试打印功能名，寄存器值来自组内各焊盘
 * @param[in] group 引脚组序号，组内每个焊盘的 mux_mode 与 input_val 由设备树解析得到
 * @return 全部焊盘配置成功返回 0；某个焊盘没有有效 mux 寄存器时返回 -EINVAL
 *
 * 对组内每个焊盘依次执行：用 imx_pin 的 pin 字段作为焊盘号取出 pin_reg；若未开启
 * ZERO_OFFSET_VALID 标志且 mux 偏移为 0，则认为该焊盘不支持复用并报错返回。写
 * mux 时区分两种布局：开启 SHARE_MUX_CONF_REG 的型号先读回该寄存器，清掉 bit 22
 * 至 bit 20 的 3 位模式域后把 mux_mode 左移 20 位合并写入，从而保留低 16 位的
 * pad 配置；否则把 mux_mode 作为整字直接写入 mux 寄存器。
 * 接着处理数据输入选择：若 input_val 的最高字节等于 0xff，说明这是一个变通编码，
 * 低 8 位是选择值、次低 8 位是位段宽度、再上 8 位是位段偏移，此时 input_reg 指向
 * 的其实是某个通用功能寄存器而非标准选择输入寄存器，按宽度算出掩码后读改写该寄存器；
 * 否则 input_reg 非 0 时按常规方式把 input_val 整字写入选择输入寄存器，偏移为 0 的
 * 寄存器不可能是常规选择输入寄存器，故直接跳过。
 * @note 焊盘号取自设备树解析结果，未经上界校验即用于索引 pin_regs 数组；组内前序
 *       焊盘已经落盘的写入在遇到后续焊盘报错时不会回滚，硬件处于部分切换状态；
 *       共享寄存器分支的调试打印声称写入值为 mux_mode，实际写入的是读改写后的整
 *       个寄存器值；对复用位段的掩码写死为 3 位左移 20，没有使用头文件里的
 *       IMX_MUX_MASK；全流程无自旋锁保护，并发切换同一寄存器的不同位段可能丢写，
 *       属代码现状，本批仅登记不改。
 */
static int imx_pmx_set_mux(pinctrl_device_t *pctldev, unsigned selector, unsigned group)
{
    struct imx_pinctrl                *ipctl = pinctrl_dev_get_drvdata(pctldev);
    const struct imx_pinctrl_soc_info *info  = ipctl->info;
    const struct imx_pin_reg          *pin_reg;
    uint32_t                           npins, pin_id;
    int                                i;
    struct imx_pin_group              *grp;

    /*
     * Configure the mux mode for each pin in the group for a specific
     * function.
     */
    grp   = &info->groups[group];
    npins = grp->npins;

    dev_dbg(ipctl->dev, "enable function %s group %s\n", info->functions[selector].name, grp->name);

    for (i = 0; i < npins; i++) {
        struct imx_pin *pin = &grp->pins[i];
        pin_id              = pin->pin;
        pin_reg             = &info->pin_regs[pin_id];

        if (!(info->flags & ZERO_OFFSET_VALID) && !pin_reg->mux_reg) {
            dev_err(ipctl->dev, "Pin(%s) does not support mux function\n", info->pins[pin_id].name);
            return -EINVAL;
        }

        if (info->flags & SHARE_MUX_CONF_REG) {
            uint32_t reg;
            reg = readl(ipctl->base + pin_reg->mux_reg);
            reg &= ~(0x7 << 20);
            reg |= (pin->mux_mode << 20);
            writel(reg, ipctl->base + pin_reg->mux_reg);
        } else {
            writel(pin->mux_mode, ipctl->base + pin_reg->mux_reg);
        }

        dev_dbg(ipctl->dev, "write: offset 0x%x val 0x%x\n", pin_reg->mux_reg, pin->mux_mode);

        /*
         * If the select input value begins with 0xff, it's a quirky
         * select input and the value should be interpreted as below.
         *     31     23      15      7        0
         *     | 0xff | shift | width | select |
         * It's used to work around the problem that the select
         * input for some pin is not implemented in the select
         * input register but in some general purpose register.
         * We encode the select input value, width and shift of
         * the bit field into input_val cell of pin function ID
         * in device tree, and then decode them here for setting
         * up the select input bits in general purpose register.
         */
        if (pin->input_val >> 24 == 0xff) {
            uint32_t val    = pin->input_val;
            uint8_t  select = val & 0xff;
            uint8_t  width  = (val >> 8) & 0xff;
            uint8_t  shift  = (val >> 16) & 0xff;
            uint32_t mask   = ((1 << width) - 1) << shift;
            /*
             * The input_reg[i] here is actually some IOMUXC general
             * purpose register, not regular select input register.
             */
            val             = readl(ipctl->base + pin->input_reg);
            val &= ~mask;
            val |= select << shift;
            writel(val, ipctl->base + pin->input_reg);
        } else if (pin->input_reg) {
            /*
             * Regular select input register can never be at offset
             * 0, and we only print register value for regular case.
             */
            writel(pin->input_val, ipctl->base + pin->input_reg);
            dev_dbg(ipctl->dev, "==>select_input: offset 0x%x val 0x%x\n", pin->input_reg, pin->input_val);
        }
    }

    return 0;
}

/**
 * @brief pinmux 回调：返回本控制器的复用功能总数
 * @param[in] pctldev pinctrl 设备句柄
 * @return SoC 信息里的 nfunctions 字段，等于设备树控制器节点的子节点个数
 */
static int imx_pmx_get_funcs_count(pinctrl_device_t *pctldev)
{
    struct imx_pinctrl                *ipctl = pinctrl_dev_get_drvdata(pctldev);
    const struct imx_pinctrl_soc_info *info  = ipctl->info;

    return info->nfunctions;
}

/**
 * @brief pinmux 回调：返回指定序号复用功能的名称
 * @param[in] pctldev pinctrl 设备句柄
 * @param[in] selector 功能序号，由上层在 get_funcs_count 范围内枚举
 * @return 指向 functions 表中该功能 name 字段的常量指针，即设备树功能节点名
 * @note 未校验 selector 上界，越界序号会直接读越 functions 数组，属代码现状，本批仅登记不改。
 */
static const char *imx_pmx_get_func_name(pinctrl_device_t *pctldev, unsigned selector)
{
    struct imx_pinctrl                *ipctl = pinctrl_dev_get_drvdata(pctldev);
    const struct imx_pinctrl_soc_info *info  = ipctl->info;

    return info->functions[selector].name;
}

/**
 * @brief pinmux 回调：导出指定复用功能所拥有的引脚组名列表
 * @param[in] pctldev pinctrl 设备句柄
 * @param[in] selector 功能序号
 * @param[out] groups 输出参数，写入该功能的组名指针数组首地址，元素为设备树组节点名
 * @param[out] num_groups 输出参数，写入数组元素个数，即功能节点下的子节点数
 * @return 恒返回 0，本实现不做任何错误检查
 * @note 两个输出指针未判空即解引用，selector 也未做上界校验，功能存在但组名为空
 *       时同样返回成功，属代码现状，本批仅登记不改。
 */
static int imx_pmx_get_groups(pinctrl_device_t *pctldev, unsigned selector, const char *const **groups, unsigned *const num_groups)
{
    struct imx_pinctrl                *ipctl = pinctrl_dev_get_drvdata(pctldev);
    const struct imx_pinctrl_soc_info *info  = ipctl->info;

    *groups                                  = info->functions[selector].groups;
    *num_groups                              = info->functions[selector].num_groups;

    return 0;
}

/**
 * @brief 提供给 pinmux 核心的功能枚举与切换回调集合
 *
 * 功能与组的枚举走静态表，真正的寄存器写操作集中在设置复用这一个回调里。
 */
static const struct pinmux_ops imx_pmx_ops = {
    .get_functions_count = imx_pmx_get_funcs_count,
    .get_function_name   = imx_pmx_get_func_name,
    .get_function_groups = imx_pmx_get_groups,
    .set_mux             = imx_pmx_set_mux,
};

/**
 * @brief pinconf 回调：读回单个焊盘的 pad 配置寄存器原始值
 * @param[in] pctldev pinctrl 设备句柄，其 drvdata 提供寄存器基址与 SoC 信息
 * @param[in] pin_id 焊盘序号，用于取出对应的配置寄存器偏移
 * @param[out] config 输出参数，写入读到的配置值
 * @return 成功返回 0；焊盘没有有效配置寄存器时返回 -EINVAL
 *
 * 未开启 ZERO_OFFSET_VALID 且配置偏移为 0 视为该焊盘不支持配置。共享 mux 与配置
 * 寄存器的型号只保留读回值的低 16 位，把高位的复用模式域屏蔽掉。
 * @note 返回的是寄存器原值，未按 pinconf 的打包格式编码配置类型与参数域，上层若按
 *       打包格式解析将取不到配置类型；pin_id 在判空之前就已用于索引 pin_regs 与
 *       pins 数组且无上界校验；整个读取过程不加锁，与其他上下文的读改写可能交错，
 *       属代码现状，本批仅登记不改。
 */
static int imx_pinconf_get(pinctrl_device_t *pctldev, unsigned pin_id, uint64_t *config)
{
    struct imx_pinctrl                *ipctl   = pinctrl_dev_get_drvdata(pctldev);
    const struct imx_pinctrl_soc_info *info    = ipctl->info;
    const struct imx_pin_reg          *pin_reg = &info->pin_regs[pin_id];

    if (!(info->flags & ZERO_OFFSET_VALID) && !pin_reg->conf_reg) {
        dev_err(info->dev, "Pin(%s) does not support config function\n", info->pins[pin_id].name);
        return -EINVAL;
    }

    *config = readl(ipctl->base + pin_reg->conf_reg);

    if (info->flags & SHARE_MUX_CONF_REG) {
        *config &= 0xffff;
    }

    return 0;
}

/**
 * @brief pinconf 回调：把一组配置值依次写入单个焊盘的 pad 配置寄存器
 * @param[in] pctldev pinctrl 设备句柄
 * @param[in] pin_id 焊盘序号，用于定位配置寄存器偏移并打印调试名
 * @param[in] configs 指向待写入的配置值数组，元素为设备树 fsl,pins 解出的 pad 值
 * @param[in] num_configs 数组元素个数，决定写寄存器的次数
 * @return 焊盘没有有效配置寄存器时返回 -EINVAL，否则恒返回 0
 *
 * 逐元素处理数组：共享 mux 与配置寄存器的型号先读回原值，只清掉低 16 位再并入新的
 * 配置值，从而保留 bit 22 至 bit 20 的复用模式域；其余型号把配置值整字写入配置寄存器。
 * 每次写入后打印偏移与数值便于比对设备树。
 * @note 传入的是 64 位配置值而寄存器只有 32 位，高 32 位在写入时被静默截断；数组中
 *       多个配置项依次覆盖同一寄存器的低位，实际只有最后一项生效；循环变量为有符号
 *       整型而与无符号的条目数比较；读改写全程无锁，属代码现状，本批仅登记不改。
 */
static int imx_pinconf_set(pinctrl_device_t *pctldev, unsigned pin_id, uint64_t *configs, unsigned num_configs)
{
    struct imx_pinctrl                *ipctl   = pinctrl_dev_get_drvdata(pctldev);
    const struct imx_pinctrl_soc_info *info    = ipctl->info;
    const struct imx_pin_reg          *pin_reg = &info->pin_regs[pin_id];
    int                                i;

    if (!(info->flags & ZERO_OFFSET_VALID) && !pin_reg->conf_reg) {
        dev_err(info->dev, "Pin(%s) does not support config function\n", info->pins[pin_id].name);
        return -EINVAL;
    }

    dev_dbg(ipctl->dev, "pinconf set pin %s\n", info->pins[pin_id].name);

    for (i = 0; i < num_configs; i++) {
        if (info->flags & SHARE_MUX_CONF_REG) {
            uint32_t reg;
            reg = readl(ipctl->base + pin_reg->conf_reg);
            reg &= ~0xffff;
            reg |= configs[i];
            writel(reg, ipctl->base + pin_reg->conf_reg);
        } else {
            writel(configs[i], ipctl->base + pin_reg->conf_reg);
        }

        dev_dbg(ipctl->dev, "write: offset 0x%x val 0x%lx\n", pin_reg->conf_reg, configs[i]);
    } /* for each config */

    return 0;
}

/**
 * @brief 提供给 pinconf 核心的单焊盘配置读写回调集合
 *
 * 只提供按焊盘取与设配置两个入口，不支持按组配置或通用参数编解码。
 */
static const struct pinconf_ops imx_pinconf_ops = {
    .pin_config_get = imx_pinconf_get,
    .pin_config_set = imx_pinconf_set,
};

/**
 * @brief 注册到 pinctrl 核心的描述符模板
 *
 * 三组回调在编译期固定，名字、焊盘表与数量在每次探入时用 SoC 描述表的内容填充。
 * @note 该对象是可变全局单例，被每次探入覆盖，不能同时服务两个控制器实例，
 *       属代码现状，本批仅登记不改。
 */
static struct pinctrl_desc imx_pinctrl_desc = {
    .pctlops = &imx_pctrl_ops,
    .pmxops  = &imx_pmx_ops,
    .confops = &imx_pinconf_ops,
};

/*
 * fsl,pins 中每个焊盘的单元排布：普通型号依次是 mux 寄存器偏移、配置寄存器
 * 偏移、选择输入寄存器偏移、复用模式、选择输入值、pad 配置值，共 6 个 32 位
 * 单元即 24 字节；共享 mux 与配置寄存器的型号省掉配置偏移，只剩 5 个单元即
 * 20 字节。原注释把前 5 个单元笼统称为功能标识，未区分寄存器偏移与取值，
 * 这里按解析函数的实际读取顺序更正。
 */
#define FSL_PIN_SIZE       24
#define SHARE_FSL_PIN_SIZE 20

/**
 * @brief 解析单个设备树组节点的 fsl,pins 属性，填充一个引脚组
 * @param[in] np 组节点，节点名作为组名，属性 fsl,pins 提供焊盘描述串
 * @param[out] grp 指向 functions 之外预分配的组结构，本函数写入名称、成员数与两个数组
 * @param[in,out] info SoC 信息，提供 dev 指针、行为标志，并被回填 pin_regs 寄存器映射
 * @param[in] index 组在所属功能内的序号，仅用于调试打印
 * @return 成功返回 0；缺少或长度非法的 fsl,pins 属性返回 -EINVAL；内存不足返回 -ENOMEM
 *
 * 先按是否共享 mux 与配置寄存器选择每个焊盘的字节步长（普通型号 24 字节，共享型号
 * 20 字节），组名直接取节点名。读出 fsl,pins 属性后用 do_udiv32 求属性长度对步长的
 * 商与余数，商即焊盘数，长度为零或存在余数都判定属性非法。随后按 devm 方式分配
 * imx_pin 数组与焊盘号数组，逐个焊盘把大端单元转成主机序解析：第 1 个单元是 mux
 * 寄存器偏移，共享型号下它同时充当配置偏移，否则第 2 个单元是配置偏移；焊盘号由
 * 非零的 mux 偏移除以 4 得到，否则由配置偏移除以 4 得到，并把两个偏移写回 info 的
 * pin_regs 表；其后三个单元依次是选择输入寄存器偏移、复用模式、选择输入值；最后
 * 一个单元是 pad 配置值，若其中置位了 SION 标志就把该位换算成 mux 寄存器专用的
 * IOMUXC_CONFIG_SION 位并入复用模式，而保存到配置字段时再把 SION 位清掉。
 * @note 本函数带副作用：把偏移写进全局 pin_regs 表，重复解析同一组会覆盖既有映射，
 *       而设备树未提到的焊盘其偏移保持为零；do_udiv32 的返回码被有意忽略，只依据
 *       商与余数判错；焊盘号来自设备树偏移除法，未校验是否小于 npins 便索引
 *       pin_regs；调试打印用循环下标去取 info->pins 的名字而不是用解析出的焊盘号，
 *       两者一般不等，且格式串缺少换行、以有符号形式打印无符号的复用模式；组内成员
 *       数没有上限约束，属代码现状，本批仅登记不改。
 */
static int imx_pinctrl_parse_groups(struct device_node *np, struct imx_pin_group *grp, struct imx_pinctrl_soc_info *info, uint32_t index)
{
    int           size, pin_size;
    const __be32 *list;
    int           i;
    uint32_t      config;
    uint32_t      r   = 0;
    uint32_t      mod = 0;

    dev_dbg(info->dev, "group(%d): %s\n", index, np->name);

    if (info->flags & SHARE_MUX_CONF_REG) {
        pin_size = SHARE_FSL_PIN_SIZE;
    } else {
        pin_size = FSL_PIN_SIZE;
    }

    /* Initialise group */
    grp->name = np->name;

    /*
     * 绑定格式为 fsl,pins 属性内依次排列的功能标识单元与配置单元，
     * 此处先做合法性检查并算出焊盘个数
     */
    list      = of_get_property(np, "fsl,pins", &size);

    if (!list) {
        dev_err(info->dev, "no fsl,pins property in node %s\n", np->name);
        return -EINVAL;
    }

    r = do_udiv32(size, pin_size, &mod);

    /* we do not check return since it's safe node passed down */
    if (!size || mod) {
        dev_err(info->dev, "Invalid fsl,pins property in node %s\n", np->name);
        return -EINVAL;
    }

    grp->npins   = r;
    grp->pins    = devm_kzalloc(info->dev, grp->npins * sizeof(struct imx_pin), GFP_KERNEL);
    grp->pin_ids = devm_kzalloc(info->dev, grp->npins * sizeof(uint32_t), GFP_KERNEL);

    if (!grp->pins || !grp->pin_ids) {
        return -ENOMEM;
    }

    for (i = 0; i < grp->npins; i++) {
        uint32_t            mux_reg = be32_to_cpu(*list++);
        uint32_t            conf_reg;
        uint32_t            pin_id;
        struct imx_pin_reg *pin_reg;
        struct imx_pin     *pin = &grp->pins[i];

        if (info->flags & SHARE_MUX_CONF_REG) {
            conf_reg = mux_reg;
        } else {
            conf_reg = be32_to_cpu(*list++);
        }

        pin_id            = mux_reg ? mux_reg / 4 : conf_reg / 4;
        pin_reg           = &info->pin_regs[pin_id];
        pin->pin          = pin_id;
        grp->pin_ids[i]   = pin_id;
        pin_reg->mux_reg  = mux_reg;
        pin_reg->conf_reg = conf_reg;
        pin->input_reg    = be32_to_cpu(*list++);
        pin->mux_mode     = be32_to_cpu(*list++);
        pin->input_val    = be32_to_cpu(*list++);

        /* SION bit is in mux register */
        config            = be32_to_cpu(*list++);

        if (config & IMX_PAD_SION) {
            pin->mux_mode |= IOMUXC_CONFIG_SION;
        }

        pin->config = config & ~IMX_PAD_SION;

        dev_dbg(info->dev, "%s: %d 0x%08lx", info->pins[i].name, pin->mux_mode, pin->config);
    }

    return 0;
}

/**
 * @brief 解析一个设备树功能节点，填充功能名与其下所有引脚组
 * @param[in] np 功能节点，节点名作为功能名，其子节点逐个作为引脚组
 * @param[in,out] info SoC 信息，functions 数组的第 index 项被写入，groups 数组由内部游标推进
 * @param[in] index 功能在 info 的 functions 数组中的下标
 * @return 功能节点没有子节点时返回 -EINVAL，否则返回 0
 *
 * 先把组名指针数组的长度设为子节点个数并按 devm 分配，随后第二次遍历子节点：把子
 * 节点名登记为组名，从静态游标处取得 info 的 groups 数组中的下一个空槽，调用
 * imx_pinctrl_parse_groups 解析该组的 fsl,pins 内容。
 * @note 组槽位游标 static 变量只增不清零，同一次运行内多次调用本函数会继续累加，
 *       驱动重复 probe 或卸载再加载时会把组解析结果写到 groups 数组之外；分配出的
 *       组名指针数组未判空即写入；内层组解析的返回码被丢弃，解析失败的组仍占掉一个
 *       槽位并留下全零内容；条目数为无符号类型却用小于等于零判断空组，属代码现状，本批仅登记不改。
 */
static int imx_pinctrl_parse_functions(struct device_node *np, struct imx_pinctrl_soc_info *info, uint32_t index)
{
    struct device_node   *child;
    struct imx_pmx_func  *func;
    struct imx_pin_group *grp;
    static uint32_t       grp_index;
    uint32_t              i = 0;

    dev_dbg(info->dev, "parse function(%d): %s\n", index, np->name);

    func             = &info->functions[index];

    /* Initialise function */
    func->name       = np->name;

    func->num_groups = 0;
    for_each_child_of_node(np, child)
    {
        ++func->num_groups;
    }

    if (func->num_groups <= 0) {
        dev_err(info->dev, "no groups defined in %s\n", np->name);
        return -EINVAL;
    }

    func->groups = devm_kzalloc(info->dev, func->num_groups * sizeof(char *), GFP_KERNEL);

    for_each_child_of_node(np, child)
    {
        func->groups[i] = child->name;
        grp             = &info->groups[grp_index++];
        imx_pinctrl_parse_groups(child, grp, info, i++);
    }

    return 0;
}

/**
 * @brief 从设备树构建整张功能表与组表
 * @param[in] dev 平台设备，其设备树节点是 IOMUXC 控制器节点
 * @param[out] info 待填充的 SoC 信息，写入 functions 与 groups 两块 devm 数组及其数量
 * @return 成功返回 0；没有设备树节点返回 -ENODEV；无功能或无组返回 -EINVAL；内存不足返回 -ENOMEM
 *
 * 控制器节点的每个子节点是一个功能，功能的每个子节点是一个组。实现分三步：统计功能
 * 数并分配 imx_pmx_func 数组；再嵌套统计所有组数并分配 imx_pin_group 数组，使各功能
 * 共享同一块组池；最后逐个功能调用 imx_pinctrl_parse_functions 完成解析。
 * @note 分配出的组数组在组数为零时按零长度申请，是否得到可用指针取决于分配器对零
 *       长度的处理，此处未做额外判断；功能解析循环里忽略
 *       imx_pinctrl_parse_functions 的返回码，任何组解析失败都会静默继续；
 *       功能数与组数需要两次遍历才能确定，遍历期间假设设备树保持不变；无符号计数
 *       用小于等于零判空，属代码现状，本批仅登记不改。
 */
static int imx_pinctrl_probe_dt(vmm_device_t *dev, struct imx_pinctrl_soc_info *info)
{
    struct device_node *np = dev->of_node;
    struct device_node *child;
    struct device_node *grandchild;
    uint32_t            nfuncs = 0;
    uint32_t            i      = 0;

    if (!np) {
        return -ENODEV;
    }

    for_each_child_of_node(np, child)
    {
        ++nfuncs;
    }

    if (nfuncs <= 0) {
        dev_err(dev, "no functions defined\n");
        return -EINVAL;
    }

    info->nfunctions = nfuncs;
    info->functions  = devm_kzalloc(dev, nfuncs * sizeof(struct imx_pmx_func), GFP_KERNEL);

    if (!info->functions) {
        return -ENOMEM;
    }

    info->ngroups = 0;
    for_each_child_of_node(np, child)
    {
        for_each_child_of_node(child, grandchild)
        {
            ++info->ngroups;
        }
    }
    info->groups = devm_kzalloc(dev, info->ngroups * sizeof(struct imx_pin_group), GFP_KERNEL);

    if (!info->groups) {
        return -ENOMEM;
    }

    for_each_child_of_node(np, child) imx_pinctrl_parse_functions(child, info, i++);

    return 0;
}

/**
 * @brief 各 SoC 驱动共用的 pinctrl 探入入口，建立运行时实例并注册到 pinctrl 核心
 * @param[in] dev 匹配到 IOMUXC 控制器的平台设备，其设备树节点提供寄存器区间与功能表
 * @param[in,out] info 由 SoC 驱动填好焊盘名称表的静态描述结构，本函数回填 dev、
 *                     pin_regs 以及解析出的功能与组，并在成功时交给私有数据长期持有
 * @return 成功返回 0；描述表缺少焊盘表或数量返回 -EINVAL；内存不足返回 -ENOMEM；
 *         寄存器映射失败返回 VMM_ERR_NODATA；设备树解析或注册失败返回对应错误码
 *
 * 依次完成：校验焊盘名称表非空且数量非零，并把平台设备记入 info 的 dev 字段供后续
 * 打印；分配私有数据；按焊盘数分配寄存器映射表，供解析设备树时回填每个焊盘的 mux
 * 与配置偏移；用 reg 属性第 0 个区间建立寄存器窗口映射；把描述符的名字、焊盘表和
 * 数量填进文件级的 pinctrl 描述结构；再调用设备树解析构建功能与组，失败时解除映射
 * 后返回；最后把实例挂到 drvdata 并注册 pinctrl 设备，注册失败同样解除映射。
 * @note 复用的 pinctrl 描述符是文件级可变全局对象，两个控制器实例先后探入时后一次
 *       会覆盖前一次的名字与焊盘表；寄存器映射失败返回框架错误码，而其他失败返回
 *       标准负 errno，两套错误码混用；成功路径没有将 info 内容副本化，多次探入同一
 *       份静态描述结构会让 pin_regs 与功能表累积污染；描述符的模块所有者字段未设置，
 *       属代码现状，本批仅登记不改。
 */
int imx_pinctrl_probe(vmm_device_t *dev, struct imx_pinctrl_soc_info *info)
{
    struct imx_pinctrl *ipctl;
    int                 ret;

    if (!info || !info->pins || !info->npins) {
        dev_err(dev, "wrong pinctrl info\n");
        return -EINVAL;
    }

    info->dev = dev;

    /* Create state holders etc for this driver */
    ipctl     = devm_kzalloc(dev, sizeof(*ipctl), GFP_KERNEL);

    if (!ipctl) {
        return -ENOMEM;
    }

    info->pin_regs = devm_kzalloc(dev, sizeof(*info->pin_regs) * info->npins, GFP_KERNEL);

    if (!info->pin_regs) {
        return -ENOMEM;
    }

    ret = vmm_device_tree_request_regmap(dev->of_node, (virtual_addr_t *)&ipctl->base, 0, "i.MX Pinctrl");

    if (VMM_OK != ret) {
        dev_err(dev, "fail to map registers\n");
        return VMM_ERR_NODATA;
    }

    imx_pinctrl_desc.name  = dev_name(dev);
    imx_pinctrl_desc.pins  = info->pins;
    imx_pinctrl_desc.npins = info->npins;

    ret                    = imx_pinctrl_probe_dt(dev, info);

    if (ret) {
        dev_err(dev, "fail to probe dt properties\n");
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)ipctl->base, 0);
        return ret;
    }

    ipctl->info = info;
    ipctl->dev  = info->dev;
    platform_set_drvdata(dev, ipctl);
    ipctl->pctl = pinctrl_register(&imx_pinctrl_desc, dev, ipctl);

    if (!ipctl->pctl) {
        dev_err(dev, "could not register IMX pinctrl driver\n");
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)ipctl->base, 0);
        return -EINVAL;
    }

    dev_info(dev, "initialized IMX pinctrl driver\n");

    return 0;
}

/**
 * @brief 移除已注册的 i.MX pinctrl 实例并释放寄存器映射
 * @param[in] dev 正在卸载的平台设备，drvdata 中保存探入时建立的私有数据
 * @return 恒返回 0，向设备模型报告移除总是成功
 *
 * 先从 drvdata 取回私有数据，注销 pinctrl 设备使核心不再回调本驱动，再按与探入时
 * 相同的区间编号解除寄存器窗口映射并归还资源。功能表、组表与寄存器映射表由 devm
 * 机制在设备释放时回收，本函数不显式处理。
 * @note 未判空取回的私有数据，探入失败但移除流程仍被调用时会解引用空指针；注销后
 *       立即解除映射，若核心仍有迟到的回调会访问已解除映射的地址，属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int imx_pinctrl_remove(vmm_device_t *dev)
{
    struct imx_pinctrl *ipctl = platform_get_drvdata(dev);

    pinctrl_unregister(ipctl->pctl);
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)ipctl->base, 0);

    return 0;
}
