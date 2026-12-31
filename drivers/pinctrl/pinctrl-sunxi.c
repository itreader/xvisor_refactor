/**
 * @file drivers/pinctrl/pinctrl-sunxi.c
 * @brief 中文简要说明
 */
/*
 * Allwinner A1X SoCs pinctrl driver.
 *
 * Copyright (C) 2012 Maxime Ripard
 *
 * Maxime Ripard <maxime.ripard@free-electrons.com>
 *
 * This file is licensed under the terms of the GNU General Public
 * License version 2.  This program is licensed "as is" without any
 * warranty of any kind, whether express or implied.
 */

/**
 * @file pinctrl-sunxi.c
 * @brief Allwinner sunXi 系列 SoC 的 PIO 控制器驱动实现
 *
 * 本文件把内核 pin control 框架与 sunXi PIO 寄存器块对接起来，具体负责：
 * - pinctrl_ops：引脚分组计数、取名、取成员，以及从设备树节点解析出 mux 与 config
 *   两类映射（allwinner/function、allwinner/pins、allwinner/drive、allwinner/pull）；
 * - pinmux_ops：功能表查询、set_mux 与 GPIO 方向切换，最终都落到对 mux 寄存器
 *   4 位字段做读改写；
 * - pinconf_ops：驱动强度与上下拉的配置写入与缓存；
 * - gpio_chip 回调：引脚申请与释放、输入输出方向、电平读取与置位；
 * - 中断：级联处理程序按状态寄存器逐位分发到虚拟中断号，mask/unmask/mask_ack
 *   操作使能位，set_type 写触发类型字段，并向宿主登记 irqchip 与中断域起点；
 * - probe 流程：映射寄存器、由静态描述表构建分组与功能表、注册 pinctrl 与 gpiochip、
 *   取时钟、逐个中断号绑定 chip 与处理程序。
 *
 * @note 文件里保留了大量零恒假预处理分支承载原始 Linux 实现，实际编译的是
 *       vmm_device_t 与 irq_start 形式的分支；属代码现状，本批仅登记不改。
 */

#include <linux/clk.h>
#include <linux/gpio.h>
#include <linux/io.h>
#include <linux/irq_domain.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_device.h>
#include <linux/of_irq.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinconf-generic.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/pinctrl/pinmux.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include "core.h"
#include "pinctrl-sunxi-pins.h"
#include "pinctrl-sunxi.h"

#define DRV_NAME         "sunxi-pinctrl"
#define DRV_VERSION      "1.02"

#define MODULE_DESC      "Allwinner A10 pinctrl driver"
#define MODULE_AUTHOR    "Pranav Sawargaonkar"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (2)
#define MODULE_INIT      sunxi_pinctrl_driver_init
#define MODULE_EXIT      sunxi_pinctrl_driver_exit

/**
 * @brief 按分组名在运行期分组表中查找分组
 *
 * 从 0 到 ngroups 逐个用 strcmp 比较分组名，命中即返回，不做排序或哈希加速。
 *
 * @param[in] pctl  sunXi PIO 控制器实例
 * @param[in] group 待查找的分组名，通常与引脚名相同
 *
 * @return 命中的分组对象指针；未找到返回 NULL
 */
static struct sunxi_pinctrl_group *sunxi_pinctrl_find_group_by_name(struct sunxi_pinctrl *pctl, const char *group)
{
    int i;

    for (i = 0; i < pctl->ngroups; i++) {
        struct sunxi_pinctrl_group *grp = pctl->groups + i;

        if (!strcmp(grp->name, group)) {
            return grp;
        }
    }

    return NULL;
}

/**
 * @brief 按功能名在运行期功能表中查找功能
 *
 * 功能表由 sunxi_pinctrl_build_state() 去重后填充，数组中 name 为空的项视为结束标记，
 * 因此循环可能在未到 nfunctions 时提前跳出。
 *
 * @param[in] pctl 控制器实例，提供功能表首地址与功能数量
 * @param[in] name 待查找的功能名，例如 gpio_in 或 uart
 *
 * @return 命中的功能对象指针；未找到或遇到空项返回 NULL
 */
static struct sunxi_pinctrl_function *sunxi_pinctrl_find_function_by_name(struct sunxi_pinctrl *pctl, const char *name)
{
    struct sunxi_pinctrl_function *func = pctl->functions;
    int                            i;

    for (i = 0; i < pctl->nfunctions; i++) {
        if (!func[i].name) {
            break;
        }

        if (!strcmp(func[i].name, name)) {
            return func + i;
        }
    }

    return NULL;
}

/**
 * @brief 按引脚名在静态描述表中查找该引脚的某个功能项
 *
 * 外层遍历 desc 的每个引脚，名字相同后再沿该引脚以空项结尾的功能链逐项 strcmp。
 * 引脚名与分组名在本驱动中是一致的，因此也可用于校验分组是否支持某功能。
 *
 * @param[in] pctl      控制器实例，提供静态引脚描述表
 * @param[in] pin_name  引脚名，例如 PA0
 * @param[in] func_name 功能名，例如 gpio_in、uart、irq
 *
 * @return 命中的描述功能项指针；引脚或功能不存在返回 NULL
 */
static struct sunxi_desc_function *sunxi_pinctrl_desc_find_function_by_name(struct sunxi_pinctrl *pctl, const char *pin_name, const char *func_name)
{
    int i;

    for (i = 0; i < pctl->desc->npins; i++) {
        const struct sunxi_desc_pin *pin = pctl->desc->pins + i;

        if (!strcmp(pin->pin.name, pin_name)) {
            struct sunxi_desc_function *func = pin->functions;

            while (func->name) {
                if (!strcmp(func->name, func_name)) {
                    return func;
                }

                func++;
            }
        }
    }

    return NULL;
}

/**
 * @brief 按全局引脚编号在静态描述表中查找该引脚的某个功能项
 *
 * 与按名字查找的差别只在第一层比较：这里用 pin.number 与传入编号做整数相等判断，
 * 找到后同样沿以空项结尾的功能链按功能名逐个 strcmp。
 *
 * @param[in] pctl      控制器实例，提供静态引脚描述表
 * @param[in] pin_num   全局引脚编号
 * @param[in] func_name 功能名，例如 gpio_out 或 irq
 *
 * @return 命中的描述功能项指针；未找到返回 NULL
 */
static struct sunxi_desc_function *sunxi_pinctrl_desc_find_function_by_pin(struct sunxi_pinctrl *pctl, const uint16_t pin_num, const char *func_name)
{
    int i;

    for (i = 0; i < pctl->desc->npins; i++) {
        const struct sunxi_desc_pin *pin = pctl->desc->pins + i;

        if (pin->pin.number == pin_num) {
            struct sunxi_desc_function *func = pin->functions;

            while (func->name) {
                if (!strcmp(func->name, func_name)) {
                    return func;
                }

                func++;
            }
        }
    }

    return NULL;
}

/**
 * @brief pinctrl_ops 回调：返回本控制器的引脚分组总数
 *
 * @param[in] pctldev pin controller 句柄，从中取回驱动私有数据
 *
 * @return 分组数量 ngroups
 */
static int sunxi_pctrl_get_groups_count(pinctrl_device_t *pctldev)
{
    struct sunxi_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);

    return pctl->ngroups;
}

/**
 * @brief pinctrl_ops 回调：返回第 group 个分组的名称
 *
 * 直接取 groups 数组下标项的 name 字段，未对 group 与 ngroups 做边界校验，
 * 越界下标会直接读越界内存。
 *
 * @param[in] pctldev pin controller 句柄
 * @param[in] group   分组索引
 *
 * @return 分组名字符串指针
 *
 * @note 缺少索引合法性检查，由上层保证 group 小于分组总数；属代码现状，本批仅登记不改。
 */
static const char *sunxi_pctrl_get_group_name(pinctrl_device_t *pctldev, unsigned group)
{
    struct sunxi_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);

    return pctl->groups[group].name;
}

/**
 * @brief pinctrl_ops 回调：返回第 group 个分组的成员引脚
 *
 * sunXi 每个分组只含一个引脚，因此把分组内 pin 字段的地址直接交给调用方，
 * 并把引脚个数固定写成 1。
 *
 * @param[in]     pctldev  pin controller 句柄
 * @param[in]     group    分组索引
 * @param[out]    pins     输出引脚编号所在地址
 * @param[out]    num_pins 输出引脚个数，恒为 1
 *
 * @return 恒为 0，本回调不会失败
 *
 * @note 返回的是分组结构体内部字段的地址而非独立数组，上层若按多元素读取会读到
 *       结构体之外的内存；属代码现状，本批仅登记不改。
 */
static int sunxi_pctrl_get_group_pins(pinctrl_device_t *pctldev, unsigned group, const unsigned **pins, unsigned *num_pins)
{
    struct sunxi_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);

    *pins                      = (unsigned *)&pctl->groups[group].pin;
    *num_pins                  = 1;

    return 0;
}

/**
 * @brief pinctrl_ops 回调：把一个设备树配置节点翻译成 pin map 数组
 *
 * 流程：先读出必填的 allwinner,function 字符串，缺失即打印错误并返回 EINVAL；
 * 再按 allwinner,pins 的字符串个数乘 2 估算映射条目数并一次性 kmalloc，随后逐个
 * 处理引脚分组名。每个有效分组会写入一对条目：先是 mux 分组映射，携带分组名与
 * 功能名；后是该分组的 config 条目，其 configlen 取决于节点里是否存在
 * allwinner,drive 与 allwinner,pull 两个属性（各计 1）。drive 值按 val 加 1 再乘
 * 10 折算成 mA 驱动强度打包；pull 值 1 打包为上拉、2 打包为下拉。分组名在描述表
 * 里找不到、或该分组不支持请求的功能时，仅打印错误并跳过这一对条目。
 *
 * @param[in]     pctldev  pin controller 句柄
 * @param[in]     node     待解析的设备树配置节点
 * @param[out]    map      输出分配到的 pin map 数组首地址
 * @param[out]    num_maps 输出映射条目总数
 *
 * @return 成功返回 0；缺少功能属性返回 -EINVAL；pins 属性缺失或计数为负返回
 *         -EINVAL；映射数组分配失败返回 -ENOMEM
 *
 * @note 配置值数组用 kzalloc 单独分配，只交由 free_map 释放，分配失败没有判空便
 *       直接向返回的指针写入打包值；两个驱动属性都不存在时分配长度为零；
 *       属代码现状，本批仅登记不改。
 * @note 被跳过的分组会使实际写入条数少于 nmaps，结尾仍把 num_maps 设为 nmaps，
 *       尾部条目保持未初始化内容；pull 值既不是 1 也不是 2 时还会打包
 *       PIN_CONFIG_END 这一非法配置项；两处校验均未按错误路径返回，
 *       属代码现状，本批仅登记不改。
 */
static int sunxi_pctrl_device_tree_node_to_map(pinctrl_device_t *pctldev, struct device_node *node, struct pinctrl_map **map, unsigned *num_maps)
{
    struct sunxi_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);
    uint64_t             *pinconfig;
    struct property      *prop;
    const char           *function;
    const char           *group;
    int                   ret, nmaps, i = 0;
    uint32_t              val;

    *map      = NULL;
    *num_maps = 0;

    ret       = of_property_read_string(node, "allwinner,function", &function);

    if (ret) {
        dev_err(pctl->dev, "missing allwinner,function property in node %s\n", node->name);
        return -EINVAL;
    }

    nmaps = of_property_count_strings(node, "allwinner,pins") * 2;

    if (nmaps < 0) {
        dev_err(pctl->dev, "missing allwinner,pins property in node %s\n", node->name);
        return -EINVAL;
    }

    *map = kmalloc(nmaps * sizeof(struct pinctrl_map), GFP_KERNEL);

    if (!*map) {
        return -ENOMEM;
    }

    of_property_for_each_string(node, "allwinner,pins", prop, group)
    {
        struct sunxi_pinctrl_group *grp = sunxi_pinctrl_find_group_by_name(pctl, group);
        int                         j = 0, configlen = 0;

        if (!grp) {
            dev_err(pctl->dev, "unknown pin %s\n", group);
            continue;
        }

        if (!sunxi_pinctrl_desc_find_function_by_name(pctl, grp->name, function)) {
            dev_err(pctl->dev, "unsupported function %s on pin %s", function, group);
            continue;
        }

        (*map)[i].type              = PIN_MAP_TYPE_MUX_GROUP;
        (*map)[i].data.mux.group    = group;
        (*map)[i].data.mux.function = function;

        i++;

        (*map)[i].type                      = PIN_MAP_TYPE_CONFIGS_GROUP;
        (*map)[i].data.configs.group_or_pin = group;

        if (of_find_property(node, "allwinner,drive", NULL)) {
            configlen++;
        }

        if (of_find_property(node, "allwinner,pull", NULL)) {
            configlen++;
        }

        pinconfig = kzalloc(configlen * sizeof(*pinconfig), GFP_KERNEL);

        if (!of_property_read_u32(node, "allwinner,drive", &val)) {
            uint16_t strength = (val + 1) * 10;
            pinconfig[j++]    = pinconf_to_config_packed(PIN_CONFIG_DRIVE_STRENGTH, strength);
        }

        if (!of_property_read_u32(node, "allwinner,pull", &val)) {
            enum pin_config_param pull = PIN_CONFIG_END;

            if (val == 1) {
                pull = PIN_CONFIG_BIAS_PULL_UP;
            } else if (val == 2) {
                pull = PIN_CONFIG_BIAS_PULL_DOWN;
            }

            pinconfig[j++] = pinconf_to_config_packed(pull, 0);
        }

        (*map)[i].data.configs.configs     = pinconfig;
        (*map)[i].data.configs.num_configs = configlen;

        i++;
    }

    *num_maps = nmaps;

    return 0;
}

/**
 * @brief pinctrl_ops 回调：释放由设备树解析出来的 pin map 数组
 *
 * 先遍历所有条目，对 config 分组类型释放其挂载的配置值数组，最后释放映射数组本身。
 *
 * @param[in] pctldev  pin controller 句柄，本回调未使用
 * @param[in] map      待释放的 pin map 数组首地址
 * @param[in] num_maps 数组条目数，决定遍历上界
 */
static void sunxi_pctrl_device_tree_free_map(pinctrl_device_t *pctldev, struct pinctrl_map *map, unsigned num_maps)
{
    int i;

    for (i = 0; i < num_maps; i++) {
        if (map[i].type == PIN_MAP_TYPE_CONFIGS_GROUP) {
            kfree(map[i].data.configs.configs);
        }
    }

    kfree(map);
}

static const struct pinctrl_ops sunxi_pctrl_ops = {
    .dt_node_to_map   = sunxi_pctrl_device_tree_node_to_map,
    .dt_free_map      = sunxi_pctrl_device_tree_free_map,
    .get_groups_count = sunxi_pctrl_get_groups_count,
    .get_group_name   = sunxi_pctrl_get_group_name,
    .get_group_pins   = sunxi_pctrl_get_group_pins,
};

/**
 * @brief pinconf_ops 回调：读出某个分组缓存的 pin config 值
 *
 * 本驱动不把配置读回寄存器，只返回 sunxi_pconf_group_set() 写入时缓存的那一个
 * 64 位打包值。
 *
 * @param[in]     pctldev pin controller 句柄
 * @param[in]     group   分组索引，直接用于数组下标
 * @param[out]    config  输出缓存的配置值
 *
 * @return 恒为 0，本回调不会失败
 */
static int sunxi_pconf_group_get(pinctrl_device_t *pctldev, unsigned group, uint64_t *config)
{
    struct sunxi_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);

    *config                    = pctl->groups[group].config;

    return 0;
}

/**
 * @brief pinconf_ops 回调：把一组 pin config 配置写入分组的寄存器并缓存
 *
 * 全程持有控制器的自旋锁并屏蔽中断，逐个解包配置项：
 * - 驱动强度：参数超过 40 时先解锁再返回 EINVAL；否则按每 10mA 一档折算成 2 位档位，
 *   对驱动档位寄存器做读改写，只替换该引脚的 2 位字段；
 * - 上拉：对上下拉寄存器做读改写，把该引脚字段写成 1；
 * - 下拉：同上，字段写成 2；
 * - 其余配置项被默认分支忽略，只走缓存赋值。
 * 每处理完一项都会把该项覆盖写入分组的 config 字段。
 *
 * @param[in] pctldev     pin controller 句柄
 * @param[in] group       分组索引，同时决定寄存器中的引脚位置
 * @param[in] configs     打包后的配置值数组
 * @param[in] num_configs 配置数组的条目数
 *
 * @return 成功返回 0；驱动强度超过 40 返回 -EINVAL
 *
 * @note 折算公式为档位等于强度除以 10 再减 1，因此传入 0 到 9 这样的过小强度会
 *       让无符号档位下溢成极大值；config 字段只保留最后处理的那一项，多个配置
 *       无法全部回读；被忽略的配置项同样会被写进缓存，会让 group_get 报告一个
 *       实际未生效的配置；以上均属代码现状，本批仅登记不改。
 */
static int sunxi_pconf_group_set(pinctrl_device_t *pctldev, unsigned group, uint64_t *configs, unsigned num_configs)
{
    struct sunxi_pinctrl       *pctl = pinctrl_dev_get_drvdata(pctldev);
    struct sunxi_pinctrl_group *g    = &pctl->groups[group];
    uint64_t                    flags;
    uint32_t                    val, mask;
    uint16_t                    strength;
    uint8_t                     dlevel;
    int                         i;

    spin_lock_irq_save(&pctl->lock, flags);

    for (i = 0; i < num_configs; i++) {
        switch (pinconf_to_config_param(configs[i])) {
            case PIN_CONFIG_DRIVE_STRENGTH:
                strength = pinconf_to_config_argument(configs[i]);

                if (strength > 40) {
                    spin_unlock_irq_restore(&pctl->lock, flags);
                    return -EINVAL;
                }

                /*
                 * We convert from mA to what the register expects:
                 *   0: 10mA
                 *   1: 20mA
                 *   2: 30mA
                 *   3: 40mA
                 */
                dlevel = strength / 10 - 1;
                val    = readl(pctl->membase + sunxi_dlevel_reg(g->pin));
                mask   = DLEVEL_PINS_MASK << sunxi_dlevel_offset(g->pin);
                writel((val & ~mask) | dlevel << sunxi_dlevel_offset(g->pin), pctl->membase + sunxi_dlevel_reg(g->pin));
                break;

            case PIN_CONFIG_BIAS_PULL_UP:
                val  = readl(pctl->membase + sunxi_pull_reg(g->pin));
                mask = PULL_PINS_MASK << sunxi_pull_offset(g->pin);
                writel((val & ~mask) | 1 << sunxi_pull_offset(g->pin), pctl->membase + sunxi_pull_reg(g->pin));
                break;

            case PIN_CONFIG_BIAS_PULL_DOWN:
                val  = readl(pctl->membase + sunxi_pull_reg(g->pin));
                mask = PULL_PINS_MASK << sunxi_pull_offset(g->pin);
                writel((val & ~mask) | 2 << sunxi_pull_offset(g->pin), pctl->membase + sunxi_pull_reg(g->pin));
                break;

            default:
                break;
        }

        /* cache the config value */
        g->config = configs[i];
    } /* for each config */

    spin_unlock_irq_restore(&pctl->lock, flags);

    return 0;
}

static const struct pinconf_ops sunxi_pconf_ops = {
    .pin_config_group_get = sunxi_pconf_group_get,
    .pin_config_group_set = sunxi_pconf_group_set,
};

/**
 * @brief pinmux_ops 回调：返回本控制器的 mux 功能个数
 *
 * @param[in] pctldev pin controller 句柄
 *
 * @return 去重后的功能数量 nfunctions
 */
static int sunxi_pmx_get_funcs_cnt(pinctrl_device_t *pctldev)
{
    struct sunxi_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);

    return pctl->nfunctions;
}

/**
 * @brief pinmux_ops 回调：返回第 function 个功能的名字
 *
 * @param[in] pctldev  pin controller 句柄
 * @param[in] function 功能索引，直接用作数组下标，未做上界校验
 *
 * @return 功能名字符串指针
 */
static const char *sunxi_pmx_get_func_name(pinctrl_device_t *pctldev, unsigned function)
{
    struct sunxi_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);

    return pctl->functions[function].name;
}

/**
 * @brief pinmux_ops 回调：返回某个功能关联的引脚分组名列表
 *
 * 把功能项里的分组名数组指针与个数直接交给上层，数组内容由
 * sunxi_pinctrl_build_state() 在构建阶段按引脚描述表填充。
 *
 * @param[in]     pctldev     pin controller 句柄
 * @param[in]     function    功能索引
 * @param[out]    groups      输出分组名指针数组的首地址
 * @param[out]    num_groups  输出该功能包含的分组个数
 *
 * @return 恒为 0，本回调不会失败
 */
static int sunxi_pmx_get_func_groups(pinctrl_device_t *pctldev, unsigned function, const char *const **groups, unsigned *const num_groups)
{
    struct sunxi_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);

    *groups                    = pctl->functions[function].groups;
    *num_groups                = pctl->functions[function].ngroups;

    return 0;
}

/**
 * @brief 把某个引脚的 mux 字段直接写成指定值
 *
 * 在持锁保护下对 mux 寄存器做读改写：先读出整字，按引脚在 bank 内的位置算出 4 位
 * 字段的掩码与偏移，清掉旧值后写入新配置，其余引脚的字段保持不变。
 *
 * @param[in] pctldev pin controller 句柄
 * @param[in] pin     全局引脚编号，决定寄存器偏移与位偏移
 * @param[in] config  写入该引脚的 4 位 mux 功能值
 */
static void sunxi_pmx_set(pinctrl_device_t *pctldev, unsigned pin, uint8_t config)
{
    struct sunxi_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);
    uint64_t              flags;
    uint32_t              val, mask;

    spin_lock_irq_save(&pctl->lock, flags);

    val  = readl(pctl->membase + sunxi_mux_reg(pin));
    mask = MUX_PINS_MASK << sunxi_mux_offset(pin);
    writel((val & ~mask) | config << sunxi_mux_offset(pin), pctl->membase + sunxi_mux_reg(pin));

    spin_unlock_irq_restore(&pctl->lock, flags);
}

/**
 * @brief pinmux_ops 回调：把某个分组切到指定功能
 *
 * 先用分组名与功能名在静态描述表里查该引脚支持的功能项，查不到说明该组合非法，
 * 直接返回 EINVAL；查到后把该项记录的 mux 值交给 sunxi_pmx_set() 写寄存器。
 *
 * @param[in] pctldev  pin controller 句柄
 * @param[in] function 功能索引
 * @param[in] group    分组索引
 *
 * @return 成功返回 0；引脚不支持该功能返回 -EINVAL
 */
static int sunxi_pmx_set_mux(pinctrl_device_t *pctldev, unsigned function, unsigned group)
{
    struct sunxi_pinctrl          *pctl = pinctrl_dev_get_drvdata(pctldev);
    struct sunxi_pinctrl_group    *g    = pctl->groups + group;
    struct sunxi_pinctrl_function *func = pctl->functions + function;
    struct sunxi_desc_function    *desc = sunxi_pinctrl_desc_find_function_by_name(pctl, g->name, func->name);

    if (!desc) {
        return -EINVAL;
    }

    sunxi_pmx_set(pctldev, g->pin, desc->muxval);

    return 0;
}

/**
 * @brief pinmux_ops 回调：把某个 GPIO 引脚切到输入或输出功能
 *
 * 按 input 标志选出 gpio_in 或 gpio_out 功能名，以引脚偏移在静态描述表里查对应
 * 功能项；这里假定 gpio_chip 内的偏移与全局引脚号一致，因为本驱动把 chip 的起始
 * 号设为 0 并按引脚号一比一登记 range。查到后把其 mux 值写入寄存器。
 *
 * @param[in] pctldev pin controller 句柄
 * @param[in] range   gpio_chip 所属的引脚范围，本回调未使用
 * @param[in] offset  gpio_chip 内的引脚偏移，同时当作全局引脚号使用
 * @param[in] input   为真表示切为输入方向，为假表示切为输出方向
 *
 * @return 成功返回 0；该引脚没有对应方向功能返回 -EINVAL
 */
static int sunxi_pmx_gpio_set_direction(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned offset, bool input)
{
    struct sunxi_pinctrl       *pctl = pinctrl_dev_get_drvdata(pctldev);
    struct sunxi_desc_function *desc;
    const char                 *func;

    if (input) {
        func = "gpio_in";
    } else {
        func = "gpio_out";
    }

    desc = sunxi_pinctrl_desc_find_function_by_pin(pctl, offset, func);

    if (!desc) {
        return -EINVAL;
    }

    sunxi_pmx_set(pctldev, offset, desc->muxval);

    return 0;
}

static const struct pinmux_ops sunxi_pmx_ops = {
    .get_functions_count = sunxi_pmx_get_funcs_cnt,
    .get_function_name   = sunxi_pmx_get_func_name,
    .get_function_groups = sunxi_pmx_get_func_groups,
    .set_mux             = sunxi_pmx_set_mux,
    .gpio_set_direction  = sunxi_pmx_gpio_set_direction,
};

static struct pinctrl_desc sunxi_pctrl_desc = {
    .confops = &sunxi_pconf_ops,
    .pctlops = &sunxi_pctrl_ops,
    .pmxops  = &sunxi_pmx_ops,
};

/**
 * @brief gpio_chip 回调：申请一个 GPIO 引脚
 *
 * 把 chip 起始号加上引脚偏移换算成全局引脚号后转交 pinctrl 框架，从而阻止该引脚
 * 被 mux 功能占用。
 *
 * @param[in] chip   本控制器登记的 gpio_chip
 * @param[in] offset chip 内的引脚偏移
 *
 * @return 返回 pinctrl_gpio_request() 的结果，失败时为负错误码
 */
static int sunxi_pinctrl_gpio_request(struct gpio_chip *chip, unsigned offset)
{
    return pinctrl_gpio_request(chip->base + offset);
}

/**
 * @brief gpio_chip 回调：释放此前申请的 GPIO 引脚
 *
 * 同样按 chip 起始号加偏移还原全局引脚号，再调用框架的释放接口。
 *
 * @param[in] chip   本控制器登记的 gpio_chip
 * @param[in] offset chip 内的引脚偏移
 */
static void sunxi_pinctrl_gpio_free(struct gpio_chip *chip, unsigned offset)
{
    pinctrl_gpio_free(chip->base + offset);
}

/**
 * @brief gpio_chip 回调：把引脚设为输入方向
 *
 * 不直接操作寄存器，而是带全局引脚号调用框架的输入方向接口，由 pinmux_ops 的
 * gpio_set_direction 完成 mux 位段改写。
 *
 * @param[in] chip   本控制器登记的 gpio_chip
 * @param[in] offset chip 内的引脚偏移
 *
 * @return 返回框架接口的结果，失败时为负错误码
 */
static int sunxi_pinctrl_gpio_direction_input(struct gpio_chip *chip, unsigned offset)
{
    return pinctrl_gpio_direction_input(chip->base + offset);
}

/**
 * @brief gpio_chip 回调：读取某个引脚当前的输入电平
 *
 * 私有数据从 chip 的父设备取得，随后用引脚偏移算出 data 段寄存器地址与位偏移，
 * 读整字后右移位偏移并按每位引脚掩码取出 1 位。
 *
 * @param[in] chip   本控制器登记的 gpio_chip
 * @param[in] offset chip 内的引脚偏移，同时当作全局引脚号使用
 *
 * @return 该引脚电平位，取值 0 或 1
 *
 * @note 读取路径不加自旋锁，也不校验引脚是否已设为输入方向；属代码现状，
 *       本批仅登记不改。
 */
static int sunxi_pinctrl_gpio_get(struct gpio_chip *chip, unsigned offset)
{
    struct sunxi_pinctrl *pctl = dev_get_drvdata(chip->parent);

    uint32_t reg               = sunxi_data_reg(offset);
    uint8_t  index             = sunxi_data_offset(offset);
    uint32_t val               = (readl(pctl->membase + reg) >> index) & DATA_PINS_MASK;

    return val;
}

/**
 * @brief gpio_chip 回调：把引脚设为输出方向
 *
 * 只带全局引脚号调用框架的输出方向接口，由 pinmux_ops 完成 mux 位段切到 gpio_out，
 * 传入的初值参数在本实现里被完全忽略。
 *
 * @param[in] chip   本控制器登记的 gpio_chip
 * @param[in] offset chip 内的引脚偏移
 * @param[in] value  期望的输出初值电平，本回调未使用
 *
 * @return 返回框架接口的结果，失败时为负错误码
 *
 * @note 原始 Linux 语义要求切换方向前先写入电平，这里丢弃 value 会让引脚在切为
 *       输出的瞬间保持寄存器里的旧电平；属代码现状，本批仅登记不改。
 */
static int sunxi_pinctrl_gpio_direction_output(struct gpio_chip *chip, unsigned offset, int value)
{
    return pinctrl_gpio_direction_output(chip->base + offset);
}

/**
 * @brief gpio_chip 回调：设置某个输出引脚的电平
 *
 * 在持锁并屏蔽中断的情况下对 data 段寄存器做读改写：按引脚偏移得到对应位，
 * value 非零时置位、为零时清位，其余引脚的位保持不变，最后整字写回。
 *
 * @param[in] chip   本控制器登记的 gpio_chip
 * @param[in] offset chip 内的引脚偏移，同时当作全局引脚号使用
 * @param[in] value  目标电平，非零写高电平，零写低电平
 *
 * @note 不校验引脚当前方向，也不检查该位是否属于本控制器登记的引脚范围；
 *       属代码现状，本批仅登记不改。
 */
static void sunxi_pinctrl_gpio_set(struct gpio_chip *chip, unsigned offset, int value)
{
    struct sunxi_pinctrl *pctl  = dev_get_drvdata(chip->parent);
    uint32_t              reg   = sunxi_data_reg(offset);
    uint8_t               index = sunxi_data_offset(offset);
    uint64_t              flags;
    uint32_t              regval;

    spin_lock_irq_save(&pctl->lock, flags);

    regval = readl(pctl->membase + reg);

    if (value) {
        regval |= BIT(index);
    } else {
        regval &= ~(BIT(index));
    }

    writel(regval, pctl->membase + reg);

    spin_unlock_irq_restore(&pctl->lock, flags);
}

/**
 * @brief gpio_chip 回调：把设备树里的三元 GPIO 引用翻译成引脚编号
 *
 * 按每 bank 32 个引脚的布局，用第一个参数表示 bank 序号、第二个参数表示 bank 内
 * 序号算出全局引脚号，超出本 chip 覆盖范围时返回 EINVAL；第三个参数当作 flags
 * 原样透出。
 *
 * @param[in]     gc        本控制器登记的 gpio_chip
 * @param[in]     gpiospec  设备树 phandle 参数，共三元
 * @param[out]    flags     可为空；非空时写入设备树给出的第三个参数
 *
 * @return 换算得到的全局引脚编号；越界时返回 -EINVAL
 *
 * @note 越界判断用的是大于而不是大于等于，编号恰好等于起始号加引脚总数的值会被
 *       当成合法引脚；也没有校验参数个数是否等于 of_gpio_n_cells；
 *       属代码现状，本批仅登记不改。
 */
static int sunxi_pinctrl_gpio_of_xlate(struct gpio_chip *gc, const struct of_phandle_args *gpiospec, uint32_t *flags)
{
    int pin, base;

    base = PINS_PER_BANK * gpiospec->args[0];
    pin  = base + gpiospec->args[1];

    if (pin > (gc->base + gc->ngpio)) {
        return -EINVAL;
    }

    if (flags) {
        *flags = gpiospec->args[2];
    }

    return pin;
}

/**
 * @brief gpio_chip 回调：把某个 GPIO 引脚映射成虚拟中断号
 *
 * 先判断偏移是否落在 chip 的引脚总数内，再按引脚号在描述表里查名为 irq 的功能项；
 * 查不到说明该引脚没有中断能力。通过后把引脚偏移记录到按中断序号索引的
 * irq_array 表里，供 unmask 时反查并切换 mux，最后返回控制器起始中断号加上该
 * 功能项记录的中断序号。函数体内保留了走中断域查找的零恒假分支，实际编译的是
 * 起始号相加这一条路径。
 *
 * @param[in] chip   本控制器登记的 gpio_chip
 * @param[in] offset chip 内的引脚偏移，同时当作全局引脚号使用
 *
 * @return 该引脚对应的虚拟中断号；偏移越界返回 -ENXIO；引脚无 irq 功能返回 -EINVAL
 *
 * @note irq_array 的下标直接取自描述表的 8 位中断序号，长度固定为 32，表格若写出
 *       不小于 32 的序号就会越界；同一序号被第二个引脚复用时旧记录会被覆盖；
 *       属代码现状，本批仅登记不改。
 */
static int sunxi_pinctrl_gpio_to_irq(struct gpio_chip *chip, unsigned offset)
{
    struct sunxi_pinctrl       *pctl = dev_get_drvdata(chip->parent);
    struct sunxi_desc_function *desc;

    if (offset >= chip->ngpio) {
        return -ENXIO;
    }

    desc = sunxi_pinctrl_desc_find_function_by_pin(pctl, offset, "irq");

    if (!desc) {
        return -EINVAL;
    }

    pctl->irq_array[desc->irqnum] = offset;

    dev_dbg(chip->parent, "%s: request IRQ for GPIO %d, return %d\n", chip->label, offset + chip->base, desc->irqnum);

#if 0
    return irq_find_mapping(pctl->domain, desc->irqnum);
#else
    return desc->irqnum + pctl->irq_start;
#endif
}

static struct gpio_chip sunxi_pinctrl_gpio_chip = {
#if 0
    .owner          = THIS_MODULE,
#endif
    .request          = sunxi_pinctrl_gpio_request,
    .free             = sunxi_pinctrl_gpio_free,
    .direction_input  = sunxi_pinctrl_gpio_direction_input,
    .direction_output = sunxi_pinctrl_gpio_direction_output,
    .get              = sunxi_pinctrl_gpio_get,
    .set              = sunxi_pinctrl_gpio_set,
    .of_xlate         = sunxi_pinctrl_gpio_of_xlate,
    .to_irq           = sunxi_pinctrl_gpio_to_irq,
    .of_gpio_n_cells  = 3,
    .can_sleep        = 0,
};

/**
 * @brief irq_chip 回调：配置某个引脚中断的触发类型
 *
 * 私有数据从 irq_data 的 chip data 取得，寄存器位置由虚拟中断号减去控制器起始号
 * 得到中断序号后算出；先把框架的触发类型翻译成硬件编码的上升沿、下降沿、双沿、
 * 高电平、低电平五种模式之一，无法识别的类型在加锁之前直接返回 EINVAL；随后持锁
 * 对触发类型配置寄存器做读改写并写回。函数体的寄存器定位部分保留了使用硬件中断
 * 号字段的零恒假分支，实际编译的是减法形式。
 *
 * @param[in] d    中断数据，含虚拟中断号与 chip data
 * @param[in] type 框架请求的触发类型标志
 *
 * @return 成功返回 0；触发类型不受支持返回 -EINVAL
 *
 * @note 清字段的掩码没有按位偏移左移，只清掉了寄存器最低的 4 位；对偏移不为 0 的
 *       中断，旧的触发类型字段没有被清除，新值是与旧值按位或后写回的，因而只有
 *       第一个中断能被正确改写；属代码现状，本批仅登记不改。
 */
static int sunxi_pinctrl_irq_set_type(
    struct irq_data *d,
#if 0
    uint32_t type)
#else
    uint32_t type)
#endif
{
    struct sunxi_pinctrl *pctl = irq_data_get_irq_chip_data(d);
#if 0
    uint32_t reg = sunxi_irq_cfg_reg(d->hw_irq_num);
    uint8_t index = sunxi_irq_cfg_offset(d->hw_irq_num);
#else
    uint32_t reg   = sunxi_irq_cfg_reg(d->num - pctl->irq_start);
    uint8_t  index = sunxi_irq_cfg_offset(d->num - pctl->irq_start);
#endif
    uint64_t flags;
    uint32_t regval;
    uint8_t  mode;

    switch (type) {
        case IRQ_TYPE_EDGE_RISING:
            mode = IRQ_EDGE_RISING;
            break;

        case IRQ_TYPE_EDGE_FALLING:
            mode = IRQ_EDGE_FALLING;
            break;

        case IRQ_TYPE_EDGE_BOTH:
            mode = IRQ_EDGE_BOTH;
            break;

        case IRQ_TYPE_LEVEL_HIGH:
            mode = IRQ_LEVEL_HIGH;
            break;

        case IRQ_TYPE_LEVEL_LOW:
            mode = IRQ_LEVEL_LOW;
            break;

        default:
            return -EINVAL;
    }

    spin_lock_irq_save(&pctl->lock, flags);

    regval = readl(pctl->membase + reg);
    regval &= ~IRQ_CFG_IRQ_MASK;
    writel(regval | (mode << index), pctl->membase + reg);

    spin_unlock_irq_restore(&pctl->lock, flags);

    return 0;
}

/**
 * @brief irq_chip 回调：屏蔽引脚中断并同时清除其中断挂起状态
 *
 * 由虚拟中断号减去控制器起始号得到中断序号，分别算出使能控制寄存器与状态寄存器的
 * 地址和位偏移；在持锁并屏蔽中断的情况下先读改写控制寄存器把该位清零完成屏蔽，
 * 随后向状态寄存器对应位写 1 依靠写 1 清零语义撤销已经挂起的中断，最后解锁。
 * 函数体保留了使用硬件中断号字段的零恒假分支。
 *
 * @param[in] d 中断数据，含虚拟中断号与 chip data
 */
static void sunxi_pinctrl_irq_mask_ack(struct irq_data *d)
{
    struct sunxi_pinctrl *pctl = irq_data_get_irq_chip_data(d);
#if 0
    uint32_t ctrl_reg = sunxi_irq_ctrl_reg(d->hw_irq_num);
    uint8_t ctrl_idx = sunxi_irq_ctrl_offset(d->hw_irq_num);
    uint32_t status_reg = sunxi_irq_status_reg(d->hw_irq_num);
    uint8_t status_idx = sunxi_irq_status_offset(d->hw_irq_num);
#else
    uint32_t ctrl_reg   = sunxi_irq_ctrl_reg(d->num - pctl->irq_start);
    uint8_t  ctrl_idx   = sunxi_irq_ctrl_offset(d->num - pctl->irq_start);
    uint32_t status_reg = sunxi_irq_status_reg(d->num - pctl->irq_start);
    uint8_t  status_idx = sunxi_irq_status_offset(d->num - pctl->irq_start);
#endif

    uint64_t flags;
    uint32_t val;

    spin_lock_irq_save(&pctl->lock, flags);

    /* Mask the IRQ */
    val = readl(pctl->membase + ctrl_reg);
    writel(val & ~(1 << ctrl_idx), pctl->membase + ctrl_reg);

    /* Clear the IRQ */
    writel(1 << status_idx, pctl->membase + status_reg);

    spin_unlock_irq_restore(&pctl->lock, flags);
}

/**
 * @brief irq_chip 回调：仅屏蔽引脚中断的使能位
 *
 * 与 mask_ack 相同的寄存器定位方式，但只做屏蔽不做清挂起：持锁读出中断控制寄存器，
 * 把对应位清零后整字写回。函数体保留了使用硬件中断号字段的零恒假分支。
 *
 * @param[in] d 中断数据，含虚拟中断号与 chip data
 */
static void sunxi_pinctrl_irq_mask(struct irq_data *d)
{
    struct sunxi_pinctrl *pctl = irq_data_get_irq_chip_data(d);
#if 0
    uint32_t reg = sunxi_irq_ctrl_reg(d->hw_irq_num);
    uint8_t idx = sunxi_irq_ctrl_offset(d->hw_irq_num);
#else
    uint32_t reg = sunxi_irq_ctrl_reg(d->num - pctl->irq_start);
    uint8_t  idx = sunxi_irq_ctrl_offset(d->num - pctl->irq_start);
#endif

    uint64_t flags;
    uint32_t val;

    spin_lock_irq_save(&pctl->lock, flags);

    /* Mask the IRQ */
    val = readl(pctl->membase + reg);
    writel(val & ~(1 << idx), pctl->membase + reg);

    spin_unlock_irq_restore(&pctl->lock, flags);
}

/**
 * @brief irq_chip 回调：解除引脚中断屏蔽，并把引脚复用切到中断功能
 *
 * 先用虚拟中断号减去起始号作为下标，在 irq_array 里取回登记过的引脚偏移，据此在
 * 描述表中查名为 irq 的功能项；随后在本回调的锁范围之外调用 sunxi_pmx_set()，
 * 由它自行加锁把该引脚的 mux 字段改成中断功能值。之后再持锁读出中断控制寄存器，
 * 把对应使能位置 1 后整字写回。
 * 定位与查表路径都保留了使用硬件中断号字段的零恒假分支。
 *
 * @param[in] d 中断数据，含虚拟中断号与 chip data
 *
 * @note 查询到的功能项指针没有做判空，若该中断序号此前未经 gpio 转中断接口登记，
 *       irq_array 里的默认值会让查表返回空指针并在取 mux 值时解引用空指针；
 *       属代码现状，本批仅登记不改。
 * @note 切换 mux 与置使能位分属两次独立加锁，二者不是原子操作；属代码现状，
 *       本批仅登记不改。
 */
static void sunxi_pinctrl_irq_unmask(struct irq_data *d)
{
    struct sunxi_pinctrl       *pctl = irq_data_get_irq_chip_data(d);
    struct sunxi_desc_function *func;
#if 0
    uint32_t reg = sunxi_irq_ctrl_reg(d->hw_irq_num);
    uint8_t idx = sunxi_irq_ctrl_offset(d->hw_irq_num);
#else
    uint32_t reg = sunxi_irq_ctrl_reg(d->num - pctl->irq_start);
    uint8_t  idx = sunxi_irq_ctrl_offset(d->num - pctl->irq_start);
#endif

    uint64_t flags;
    uint32_t val;

    func = sunxi_pinctrl_desc_find_function_by_pin(
        pctl,
#if 0
               pctl->irq_array[d->hw_irq_num],
#else
        pctl->irq_array[d->num - pctl->irq_start],
#endif
        "irq");

    /* Change muxing to INT mode */
#if 0
    sunxi_pmx_set(pctl->pctl_dev, pctl->irq_array[d->hw_irq_num], func->muxval);
#else
    sunxi_pmx_set(pctl->pctl_dev, pctl->irq_array[d->num - pctl->irq_start], func->muxval);
#endif

    spin_lock_irq_save(&pctl->lock, flags);

    /* Unmask the IRQ */
    val = readl(pctl->membase + reg);
    writel(val | (1 << idx), pctl->membase + reg);

    spin_unlock_irq_restore(&pctl->lock, flags);
}

static struct irq_chip sunxi_pinctrl_irq_chip = {
#if 1
    .name = "SUNXI-PINCTRL",
#endif
    .irq_mask     = sunxi_pinctrl_irq_mask,
    .irq_mask_ack = sunxi_pinctrl_irq_mask_ack,
    .irq_unmask   = sunxi_pinctrl_irq_unmask,
    .irq_set_type = sunxi_pinctrl_irq_set_type,
};

/**
 * @brief 级联中断处理程序：把控制器状态寄存器里的挂起位分发到各虚拟中断
 *
 * 回调第二个参数实为注册时透传的控制器实例指针。读出全局中断状态寄存器后立刻把
 * 同一份值写回，依靠写 1 清零一次撤销所有已置位的中断；若读到的值非零，则按位
 * 逐个扫描到 SUNXI_IRQ_NUMBER 为止，把每个置位的序号加上控制器起始中断号得到
 * 虚拟中断号并触发对应的通用中断执行流程。函数体保留了走 Linux 中断域分发与
 * handler data 取参的零恒假分支。
 *
 * @param[in] irq  框架传入的中断号，本实现未使用
 * @param[in] desc 实际承载控制器实例的指针
 *
 * @return 恒为 VMM_IRQ_HANDLED，表示中断已被处理
 *
 * @note 读状态与写回清挂起之间不加锁，这期间新置位的中断不会在本次分发，只能依赖
 *       父级中断再次触发；位图参数直接取一个 64 位局部变量的地址，依赖其与无符号
 *       长整型数组的布局兼容；属代码现状，本批仅登记不改。
 */
#if 0
static void sunxi_pinctrl_irq_handler(unsigned irq, struct irq_desc *desc)
#else
static vmm_irq_return_t sunxi_pinctrl_irq_handler(int irq, void *desc)
#endif
{
#if 0
    struct sunxi_pinctrl *pctl = irq_get_handler_data(irq);
#else
    struct sunxi_pinctrl *pctl = desc;
#endif
    const uint64_t reg = readl(pctl->membase + IRQ_STATUS_REG);

    /* Clear all interrupts */
    writel(reg, pctl->membase + IRQ_STATUS_REG);

    if (reg) {
        int irqoffset;

        for_each_set_bit(irqoffset, &reg, SUNXI_IRQ_NUMBER)
        {
#if 0
            int pin_irq = irq_find_mapping(pctl->domain, irqoffset);
            generic_handle_irq(pin_irq);
#else
            int pin_irq = irqoffset + pctl->irq_start;
            vmm_host_generic_irq_exec(pin_irq);
#endif
        }
    }

    return VMM_IRQ_HANDLED;
}

static struct of_device_id sunxi_pinctrl_match[] = {
    {.compatible = "allwinner,sun4i-a10-pinctrl", .data = (void *)&sun4i_a10_pinctrl_data},
    {.compatible = "allwinner,sun5i-a10s-pinctrl", .data = (void *)&sun5i_a10s_pinctrl_data},
    {.compatible = "allwinner,sun5i-a13-pinctrl", .data = (void *)&sun5i_a13_pinctrl_data},
    {.compatible = "allwinner,sun6i-a31-pinctrl", .data = (void *)&sun6i_a31_pinctrl_data},
    {.compatible = "allwinner,sun7i-a20-pinctrl", .data = (void *)&sun7i_a20_pinctrl_data},
    {}
};
MODULE_DEVICE_TABLE(of, sunxi_pinctrl_match);

/**
 * @brief 把一个功能名登记到运行期功能表，已存在则只累加分组计数
 *
 * 沿功能表逐项比较名字，遇到名字为空的首个空闲项即停下：同名已存在时把该项的
 * ngroups 自增并返回已存在错误码；否则在空闲项写入名字、把 ngroups 置 1，
 * 并把控制器的 nfunctions 自增。
 *
 * @param[in] pctl 控制器实例，功能表已由构建流程预先按引脚数零初始化分配
 * @param[in] name 要登记的功能名，直接作为指针保存，不复制内容
 *
 * @return 新登记成功返回 0；功能名已存在返回 -EEXIST
 *
 * @note 假定表中一定有以空名结尾的空闲项，若去重后的功能数超过分配的引脚数就会
 *       越界写入；调用方忽略返回的已存在错误码，只依赖其副作用计数；
 *       属代码现状，本批仅登记不改。
 */
static int sunxi_pinctrl_add_function(struct sunxi_pinctrl *pctl, const char *name)
{
    struct sunxi_pinctrl_function *func = pctl->functions;

    while (func->name) {
        /* function already there */
        if (strcmp(func->name, name) == 0) {
            func->ngroups++;
            return -EEXIST;
        }

        func++;
    }

    func->name    = name;
    func->ngroups = 1;

    pctl->nfunctions++;

    return 0;
}

/**
 * @brief 由静态引脚描述表构建运行期的分组表与功能表
 *
 * 分三步：第一步把分组数取为引脚数并按每引脚一组的规则逐项填入分组名与引脚号，
 * 分配失败返回 ENOMEM；第二步遍历所有引脚的所有功能名调用 add_function 做去重
 * 计数，得到功能总数后把功能表按实际条目数收缩；第三步再次遍历描述表，为每个
 * 功能按需分配分组名指针数组，并用逐个跳过已写项的方式把引脚名追加进去。
 * 函数签名保留了 platform_device 形式的零恒假分支，实际编译的是 vmm_device 形式。
 *
 * @param[in] pdev 平台设备，其驱动私有数据里已放好控制器实例，分配也基于该设备
 *
 * @return 成功返回 0；分组表或功能表或其分组名数组分配失败返回 -ENOMEM；
 *         第二遍回填时按名字找不到已计数的功能返回 -EINVAL
 *
 * @note 功能表先用设备生命周期分配得到，随后又被按实际功能数收缩重分配，两种
 *       分配器混用会让原始内存仍被设备回收登记、而新指针不再受生命周期管理；
 *       收缩重分配的返回值也没有判空便直接继续使用；第二遍回填对每个引脚都要
 *       从头扫描分组名数组，整体是平方量级的开销；以上均属代码现状，本批仅登记不改。
 */
#if 0
static int sunxi_pinctrl_build_state(struct platform_device *pdev)
#else
static int sunxi_pinctrl_build_state(vmm_device_t *pdev)
#endif
{
    struct sunxi_pinctrl *pctl = platform_get_drvdata(pdev);
    int                   i;

    pctl->ngroups = pctl->desc->npins;

    /* Allocate groups */
#if 0
    pctl->groups = devm_kzalloc(&pdev->dev,
#else
    pctl->groups = devm_kzalloc(
        pdev,
#endif
        pctl->ngroups * sizeof(*pctl->groups), GFP_KERNEL);

    if (!pctl->groups) {
        return -ENOMEM;
    }

    for (i = 0; i < pctl->desc->npins; i++) {
        const struct sunxi_desc_pin *pin   = pctl->desc->pins + i;
        struct sunxi_pinctrl_group  *group = pctl->groups + i;

        group->name                        = pin->pin.name;
        group->pin                         = pin->pin.number;
    }

    /*
     * We suppose that we won't have any more functions than pins,
     * we'll reallocate that later anyway
     */
#if 0
    pctl->functions = devm_kzalloc(&pdev->dev,
#else
    pctl->functions = devm_kzalloc(
        pdev,
#endif
        pctl->desc->npins * sizeof(*pctl->functions), GFP_KERNEL);

    if (!pctl->functions) {
        return -ENOMEM;
    }

    /* Count functions and their associated groups */
    for (i = 0; i < pctl->desc->npins; i++) {
        const struct sunxi_desc_pin *pin  = pctl->desc->pins + i;
        struct sunxi_desc_function  *func = pin->functions;

        while (func->name) {
            sunxi_pinctrl_add_function(pctl, func->name);
            func++;
        }
    }

    pctl->functions = krealloc(pctl->functions, pctl->nfunctions * sizeof(*pctl->functions), GFP_KERNEL);

    for (i = 0; i < pctl->desc->npins; i++) {
        const struct sunxi_desc_pin *pin  = pctl->desc->pins + i;
        struct sunxi_desc_function  *func = pin->functions;

        while (func->name) {
            struct sunxi_pinctrl_function *func_item;
            const char                   **func_grp;

            func_item = sunxi_pinctrl_find_function_by_name(pctl, func->name);

            if (!func_item) {
                return -EINVAL;
            }

            if (!func_item->groups) {
#if 0
                func_item->groups =
                    devm_kzalloc(&pdev->dev,
                                 func_item->ngroups * sizeof(*func_item->groups),
                                 GFP_KERNEL);
#else
                func_item->groups = devm_kzalloc(pdev, func_item->ngroups * sizeof(*func_item->groups), GFP_KERNEL);
#endif

                if (!func_item->groups) {
                    return -ENOMEM;
                }
            }

            func_grp = func_item->groups;

            while (*func_grp) {
                func_grp++;
            }

            *func_grp = pin->pin.name;
            func++;
        }
    }

    return 0;
}

/**
 * @brief 平台设备探测入口：映射寄存器、注册 pin controller、gpiochip 与中断级联
 *
 * 依次完成：匹配设备树节点 id，取不到返回 ENODEV；分配并挂好控制器私有数据、
 * 初始化自旋锁；把第一组寄存器映射到 membase，失败返回 ENOMEM；从匹配项取出本
 * SoC 的引脚描述表；构建分组与功能表，失败打印错误并原样返回；把描述表里的引脚
 * 描述复制到独立数组并填入全局的 pinctrl 描述结构后注册 pin controller，注册不
 * 成功返回 EINVAL；随后配置 gpio_chip 的总数（末引脚号按每 bank 引脚数向上取整）、
 * 标签、父设备与起始号并加入 gpiochip，再为每个引脚登记一条一引脚的 gpio 范围；
 * 取时钟并准备使能；解析第一根中断线，为 0 则返回 EINVAL；最后读取设备树里的
 * irq_start 属性（缺省取 512）作为虚拟中断号基址，把静态 irq chip 与级联处理
 * 程序注册到宿主，并为每个控制器内中断号绑定 chip、私有数据与电平处理流程。
 * 函数签名保留了 platform_device 形式的零恒假分支。
 *
 * @param[in] pdev 匹配到本驱动的平台设备，其 of_node 提供寄存器与中断信息
 *
 * @return 成功返回 0；失败返回 ENODEV、ENOMEM、EINVAL 或构建阶段透传的错误码
 *
 * @note 错误回退只覆盖 gpiochip 与 pinctrl 两级标签，寄存器映射与宿主中断注册
 *       都没有对应的撤销；宿主中断注册失败时直接触发断言崩溃而不是返回错误；
 *       时钟准备使能的返回值被忽略；chip 指针先做过一次独立分配、随即又被静态
 *       对象地址覆盖，令前一块内存失去引用；填充的是文件级全局 pinctrl 描述
 *       结构，故第二个同类实例会覆盖第一个实例的名字与引脚数组；描述表里的
 *       gpio 范围字段全程未被使用；以上均属代码现状，本批仅登记不改。
 */
#if 0
static int sunxi_pinctrl_probe(struct platform_device *pdev)
#else
static int sunxi_pinctrl_probe(vmm_device_t *pdev)
#endif
{
    const struct vmm_device_tree_nodeid *devid;
    struct device_node                  *node = pdev->of_node;
#if 0
    const struct of_device_id *device;
#endif
    struct pinctrl_pin_desc *pins;
    struct sunxi_pinctrl    *pctl;
    int                      i, ret, last_pin;
    struct clk              *clk;

    devid = vmm_platform_match_nodeid(pdev);

    if (!devid) {
        return -ENODEV;
    }

    pctl = devm_kzalloc(pdev, sizeof(*pctl), GFP_KERNEL);

    if (!pctl) {
        return -ENOMEM;
    }

    platform_set_drvdata(pdev, pctl);

    spin_lock_init(&pctl->lock);

    pctl->membase = of_iomap(node, 0);

    if (!pctl->membase) {
        return -ENOMEM;
    }

#if 0
    device = of_match_device(sunxi_pinctrl_match, &pdev->dev);

    if (!device)
        return -ENODEV;

    pctl->desc = (struct sunxi_pinctrl_desc *)device->data;
#else
    pctl->desc = (struct sunxi_pinctrl_desc *)devid->data;
#endif

    ret = sunxi_pinctrl_build_state(pdev);

    if (ret) {
        dev_err(pdev, "dt probe failed: %d\n", ret);
        return ret;
    }

    pins = devm_kzalloc(pdev, pctl->desc->npins * sizeof(*pins), GFP_KERNEL);

    if (!pins) {
        return -ENOMEM;
    }

    for (i = 0; i < pctl->desc->npins; i++) {
        pins[i] = pctl->desc->pins[i].pin;
    }

    sunxi_pctrl_desc.name  = dev_name(pdev);
    sunxi_pctrl_desc.owner = THIS_MODULE;
    sunxi_pctrl_desc.pins  = pins;
    sunxi_pctrl_desc.npins = pctl->desc->npins;
    pctl->dev              = pdev;
    pctl->pctl_dev         = pinctrl_register(&sunxi_pctrl_desc, pdev, pctl);

    if (!pctl->pctl_dev) {
        dev_err(pdev, "couldn't register pinctrl driver\n");
        return -EINVAL;
    }

    pctl->chip = devm_kzalloc(pdev, sizeof(*pctl->chip), GFP_KERNEL);

    if (!pctl->chip) {
        ret = -ENOMEM;
        goto pinctrl_error;
    }

    last_pin           = pctl->desc->pins[pctl->desc->npins - 1].pin.number;
    pctl->chip         = &sunxi_pinctrl_gpio_chip;
    pctl->chip->ngpio  = round_up(last_pin, PINS_PER_BANK);
    pctl->chip->label  = dev_name(pdev);
    pctl->chip->parent = pdev;
    pctl->chip->base   = 0;

    ret                = gpiochip_add(pctl->chip);

    if (ret) {
        goto pinctrl_error;
    }

    for (i = 0; i < pctl->desc->npins; i++) {
        const struct sunxi_desc_pin *pin = pctl->desc->pins + i;

        ret                              = gpiochip_add_pin_range(pctl->chip, dev_name(pdev), pin->pin.number, pin->pin.number, 1);

        if (ret) {
            goto gpiochip_error;
        }
    }

    clk = devm_clock_get(pdev, NULL);

    if (IS_ERR(clk)) {
        ret = PTR_ERR(clk);
        goto gpiochip_error;
    }

    clock_prepare_enable(clk);

    pctl->irq = irq_of_parse_and_map(node, 0);

    if (!pctl->irq) {
        ret = -EINVAL;
        goto gpiochip_error;
    }

#if 0
    pctl->domain = irq_domain_add_linear(node, SUNXI_IRQ_NUMBER,
                                         &irq_domain_simple_ops, NULL);

    if (!pctl->domain) {
        dev_err(pdev, "Couldn't register IRQ domain\n");
        ret = -ENOMEM;
        goto gpiochip_error;
    }

    for (i = 0; i < SUNXI_IRQ_NUMBER; i++) {
        int irqno = irq_create_mapping(pctl->domain, i);

        irq_set_chip_and_handler(irqno, &sunxi_pinctrl_irq_chip,
                                 handle_simple_irq);
        irq_set_chip_data(irqno, pctl);
    };

    irq_set_chained_handler(pctl->irq, sunxi_pinctrl_irq_handler);

    irq_set_handler_data(pctl->irq, pctl);

#else
    if (vmm_device_tree_read_u32(node, "irq_start", &pctl->irq_start)) {
        pctl->irq_start = 512;
    }

    pctl->irq_chip = &sunxi_pinctrl_irq_chip;

    if (vmm_host_irq_register(pctl->irq, pctl->irq_chip->name, sunxi_pinctrl_irq_handler, pctl)) {
        BUG();
    }

    for (i = 0; i < SUNXI_IRQ_NUMBER; i++) {
        vmm_host_irq_set_chip(pctl->irq_start + i, pctl->irq_chip);
        vmm_host_irq_set_chip_data(pctl->irq_start + i, pctl);
        vmm_host_irq_set_handler(pctl->irq_start + i, vmm_handle_level_irq);
    };

#endif

    dev_info(pdev, "initialized sunXi PIO driver\n");

    return 0;

gpiochip_error:
    gpiochip_remove(pctl->chip);

pinctrl_error:
    pinctrl_unregister(pctl->pctl_dev);

    return ret;
}

#if 0
static struct platform_driver sunxi_pinctrl_driver = {
    .probe = sunxi_pinctrl_probe,
    .driver = {
        .name = "sunxi-pinctrl",
        .owner = THIS_MODULE,
        .of_match_table = sunxi_pinctrl_match,
    },
};
module_platform_driver(sunxi_pinctrl_driver);

MODULE_AUTHOR("Maxime Ripard <maxime.ripard@free-electrons.com");
MODULE_DESCRIPTION("Allwinner A1X pinctrl driver");
MODULE_LICENSE("GPL");
#else

static vmm_driver_t sunxi_pinctrl_driver = {
    .probe       = sunxi_pinctrl_probe,
    .name        = "sunxi-pinctrl",
    .match_table = sunxi_pinctrl_match,
};

/**
 * @brief 模块初始化入口：把 sunxi pinctrl 驱动注册到 vmm 设备框架
 *
 * 由文件顶部的模块声明宏作为 init 回调引用，注册成功后框架会按匹配表探测设备。
 *
 * @return 返回驱动注册的结果，0 表示成功
 */
static int __init sunxi_pinctrl_driver_init(void)
{
    return vmm_device_driver_register_driver(&sunxi_pinctrl_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit sunxi_pinctrl_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&sunxi_pinctrl_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);

#endif
