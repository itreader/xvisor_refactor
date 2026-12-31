/**
 * @file drivers/pinctrl/pinconf-generic.c
 * @brief 中文简要说明
 */
/*
 * Core driver for the generic pin config portions of the pin control subsystem
 *
 * Copyright (C) 2011 ST-Ericsson SA
 * Written on behalf of Linaro for ST-Ericsson
 *
 * Author: Linus Walleij <linus.walleij@linaro.org>
 *
 * License terms: GNU General Public License (GPL) version 2
 */

/**
 * @file pinconf-generic.c
 * @author Linus Walleij (linus.walleij@linaro.org)
 * @brief generic pin config（通用引脚电气配置）的编码表、设备树解析与文本输出
 *
 * @details 本文件是 Linux 同名文件的改编副本，只做三件事：
 *          一、维护通用配置的静态描述表：`conf_items`（受 `CONFIG_DEBUG_FS`
 *          控制）用 `PCONFDUMP` 为每个 `PIN_CONFIG_` 参数登记显示文本、单位串
 *          与"是否携带参数值"；`dt_params`（受 `CONFIG_OF` 控制）登记设备树
 *          属性名、对应的参数枚举与属性无取值时使用的默认值。
 *          二、把配置数组转成可读文本 dump：`pinconf_generic_dump_config()`
 *          解码单条编码，`pinconf_generic_dump_pins()` 与内部的
 *          `pinconf_generic_dump_one()` 则回读硬件，逐参数打印某引脚或某分组
 *          当前生效的配置，驱动自定义参数表 `custom_conf_items` 排在内置表之后
 *          一起输出。
 *          三、从设备树解析配置与映射：`pinconf_generic_parse_device_tree_config()`
 *          配合 `parse_device_tree_cfg()` 把节点里的 `bias-pull-up`、
 *          `drive-strength` 一类属性打包成 64 位编码数组；
 *          `pinconf_generic_device_tree_subnode_to_map()` 依据 `pins` 或 `groups`
 *          属性确定对象与映射类型，连同可选的 `function` 属性一起构造映射条目；
 *          `pinconf_generic_device_tree_node_to_map()` 递归处理节点及其子节点，
 *          `pinconf_generic_device_tree_free_map()` 负责释放。
 *          调用关系：dump 入口在 `pinconf.c`——其 `pinconf_dump_pin()` 与
 *          `pinconf_dump_group()` 无条件调用 `pinconf_generic_dump_pins()`，
 *          本文件靠 `confops` 的 `is_generic` 标志自行判断是否输出；
 *          回读配置经由 `pinconf.h` 声明、`pinconf.c` 实现的
 *          `pin_config_get_for_pin()` 与 `pin_config_group_get()`；
 *          构造映射表则调用 `pinctrl-utils.c` 的
 *          `pinctrl_utils_reserve_map()`、`pinctrl_utils_add_map_mux()`、
 *          `pinctrl_utils_add_map_configs()`、`pinctrl_utils_free_map()`；
 *          设备树入口由 `drv/pinctrl/pinconf-generic.h` 里的三个
 *          `static inline` 包装（分别指定分组、引脚与自动推断类型）供具体
 *          pinctrl 驱动的映射表转换回调调用，
 *          `pinconf_generic_parse_device_tree_config()` 也可由驱动单独调用。
 *          本文件自身的原型在 `pinconf.h`（dump 相关）与
 *          `drv/pinctrl/pinconf-generic.h`（设备树相关）。
 */

#define pr_fmt(fmt) "generic pinconfig core: " fmt

#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pinctrl/pinconf-generic.h>
#include <linux/pinctrl/pinconf.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include "core.h"
#include "pinconf.h"
#include "pinctrl-utils.h"

#ifdef CONFIG_DEBUG_FS
/** @name 通用配置参数的 debugfs 文本描述表
 *  @{
 */

/**
 * @brief 全部内置通用配置参数的显示文本与取值属性表
 *
 * @details `PCONFDUMP` 的四个实参依次是配置参数枚举、显示文本、单位串
 *          （不带单位时传空指针）与"该参数是否携带参数值"。
 *          条目顺序就是 debugfs 里的输出顺序；枚举末尾的
 *          `PIN_CONFIG_PERSIST_STATE` 没有登记条目，故不会被本表 dump 出来。
 */
static const struct pin_config_item conf_items[] = {
    PCONFDUMP(PIN_CONFIG_BIAS_BUS_HOLD, "input bias bus hold", NULL, false),
    PCONFDUMP(PIN_CONFIG_BIAS_DISABLE, "input bias disabled", NULL, false),
    PCONFDUMP(PIN_CONFIG_BIAS_HIGH_IMPEDANCE, "input bias high impedance", NULL, false),
    PCONFDUMP(PIN_CONFIG_BIAS_PULL_DOWN, "input bias pull down", NULL, false),
    PCONFDUMP(PIN_CONFIG_BIAS_PULL_PIN_DEFAULT, "input bias pull to pin specific state", NULL, false),
    PCONFDUMP(PIN_CONFIG_BIAS_PULL_UP, "input bias pull up", NULL, false),
    PCONFDUMP(PIN_CONFIG_DRIVE_OPEN_DRAIN, "output drive open drain", NULL, false),
    PCONFDUMP(PIN_CONFIG_DRIVE_OPEN_SOURCE, "output drive open source", NULL, false),
    PCONFDUMP(PIN_CONFIG_DRIVE_PUSH_PULL, "output drive push pull", NULL, false),
    PCONFDUMP(PIN_CONFIG_DRIVE_STRENGTH, "output drive strength", "mA", true),
    PCONFDUMP(PIN_CONFIG_INPUT_DEBOUNCE, "input debounce", "usec", true),
    PCONFDUMP(PIN_CONFIG_INPUT_ENABLE, "input enabled", NULL, false),
    PCONFDUMP(PIN_CONFIG_INPUT_SCHMITT, "input schmitt trigger", NULL, false),
    PCONFDUMP(PIN_CONFIG_INPUT_SCHMITT_ENABLE, "input schmitt enabled", NULL, false),
    PCONFDUMP(PIN_CONFIG_LOW_POWER_MODE, "pin low power", "mode", true),
    PCONFDUMP(PIN_CONFIG_OUTPUT_ENABLE, "output enabled", NULL, false),
    PCONFDUMP(PIN_CONFIG_OUTPUT, "pin output", "level", true),
    PCONFDUMP(PIN_CONFIG_POWER_SOURCE, "pin power source", "selector", true),
    PCONFDUMP(PIN_CONFIG_SLEEP_HARDWARE_STATE, "sleep hardware state", NULL, false),
    PCONFDUMP(PIN_CONFIG_SLEW_RATE, "slew rate", NULL, true),
    PCONFDUMP(PIN_CONFIG_SKEW_DELAY, "skew delay", NULL, true),
};

/**@}*/

/**
 * @brief 按描述表逐参数回读硬件，输出某引脚或某分组当前生效的通用配置
 *
 * @details 遍历 `items` 的前 `nitems` 项，每项先把参数枚举与 0 参数值打包成
 *          探测编码，再按 `gname` 是否为空二选一读取：非空时用
 *          `pin_config_group_get()` 按"设备名 + 分组名"读取，为空时用
 *          `pin_config_get_for_pin()` 按引脚编号读取。返回值的三种处理分支：
 *          `-EINVAL` 与 `-ENOTSUPP` 是合法情形（参数未启用 / 控制器不支持），
 *          直接跳过该项；其他非零值打印 "ERROR READING CONFIG SETTING" 加
 *          下标后继续下一项。成功读到配置时，若 `*print_sep` 非 0 先补
 *          逗号分隔，然后输出显示文本；`has_arg` 为真再追加括号内的参数值，
 *          有单位串时把单位一并打印，最后把 `*print_sep` 置 1 供后续项使用。
 *          本函数自身不取 `pctldev->mutex`，锁由 `pinconf.c` 的调用方按节点
 *          决定是否持有。
 *
 * @param[in]     pctldev    目标 pin controller 设备
 * @param[in]     s          seq_file 输出目标
 * @param[in]     gname      分组名；非空表示按分组读取，空指针表示按 `pin` 读取
 * @param[in]     pin        引脚编号，仅在 `gname` 为空时使用
 * @param[in]     items      配置项描述表首地址
 * @param[in]     nitems     描述表要遍历的条目数
 * @param[in,out] print_sep  同一行的输出状态，非 0 表示已有内容、需补逗号
 *
 * @note 形参 `pin` 在分组路径上仍被传入却不参与读取；分组路径经
 *       `pin_config_group_get()` 按名字重新查找控制器与分组序号，
 *       与调用方已持有的 `pctldev`、`gname` 上下文重复。
 *       属代码现状，本批仅登记不改。
 */
static void pinconf_generic_dump_one(
    pinctrl_device_t *pctldev, struct seq_file *s, const char *gname, unsigned pin, const struct pin_config_item *items, int nitems, int *print_sep)
{
    int i;

    for (i = 0; i < nitems; i++) {
        uint64_t config;
        int      ret;

        /* We want to check out this parameter */
        config = pinconf_to_config_packed(items[i].param, 0);

        if (gname) {
            ret = pin_config_group_get(dev_name(pctldev->dev), gname, &config);
        } else {
            ret = pin_config_get_for_pin(pctldev, pin, &config);
        }

        /* These are legal errors */
        if (ret == -EINVAL || ret == -ENOTSUPP) {
            continue;
        }

        if (ret) {
            seq_printf(s, "ERROR READING CONFIG SETTING %d ", i);
            continue;
        }

        /* comma between multiple configs */
        if (*print_sep) {
            seq_puts(s, ", ");
        }

        *print_sep = 1;
        seq_puts(s, items[i].display);

        /* Print unit if available */
        if (items[i].has_arg) {
            seq_printf(s, " (%u", pinconf_to_config_argument(config));

            if (items[i].format) {
                seq_printf(s, " %s)", items[i].format);
            } else {
                seq_puts(s, ")");
            }
        }
    }
}

/**
 * @brief 输出某个引脚或某个分组当前的通用 pin config 配置
 *
 * @details 先取 `confops` 并检查其 `is_generic` 标志：驱动没有声明使用通用接口
 *          时直接返回，这正是 `pinconf.c` 的 dump 路径可以无条件调用本函数的
 *          原因。标志为真则先遍历内置的 `conf_items` 表输出各标准参数，
 *          再在描述符同时给出 `num_custom_params` 与 `custom_conf_items` 时
 *          接着输出驱动私有参数；两次调用共享同一个 `print_sep` 状态，
 *          于是两组文本以逗号衔接在同一行里。
 *          被查询对象只需给出一个：按分组 dump 时 `gname` 传分组名，
 *          按引脚 dump 时 `gname` 传空指针、`pin` 传引脚编号。
 *
 * @param[in] pctldev 目标 pin controller 设备
 * @param[in] s       seq_file 输出目标
 * @param[in] gname   分组名；空指针表示改用 `pin` 指定的单引脚
 * @param[in] pin     引脚编号；`gname` 非空时不使用
 *
 * @note 本函数在检查 `is_generic` 前没有判断 `pctldev->desc->confops` 是否为空，
 *       描述符未配 pinconfig 回调表时会在此解引用空指针。
 *       属代码现状，本批仅登记不改。
 */
void pinconf_generic_dump_pins(pinctrl_device_t *pctldev, struct seq_file *s, const char *gname, unsigned pin)
{
    const struct pinconf_ops *ops       = pctldev->desc->confops;
    int                       print_sep = 0;

    if (!ops->is_generic) {
        return;
    }

    /* generic parameters */
    pinconf_generic_dump_one(pctldev, s, gname, pin, conf_items, ARRAY_SIZE(conf_items), &print_sep);

    /* driver-specific parameters */
    if (pctldev->desc->num_custom_params && pctldev->desc->custom_conf_items) {
        pinconf_generic_dump_one(pctldev, s, gname, pin, pctldev->desc->custom_conf_items, pctldev->desc->num_custom_params, &print_sep);
    }
}

/**
 * @brief 把一条通用配置编码展开成"显示文本: 参数值"输出
 *
 * @details 先从编码里取出参数号，在内置 `conf_items` 表里逐项比对，命中就打印
 *          该项的显示文本与十六进制参数值；随后只有描述符注册了自定义参数表时
 *          才再在 `custom_conf_items` 里按同样方式比对一次。
 *          与 `pinconf_generic_dump_pins()` 的区别是本函数只解码传进来的编码，
 *          不回读硬件；两表都没命中时不输出任何文本也不报错。
 *          由 `EXPORT_SYMBOL_GPL` 导出，供 pinctrl 驱动侧解码单条配置时使用。
 *
 * @param[in] pctldev 目标 pin controller 设备，仅用于取驱动自定义参数表
 * @param[in] s       seq_file 输出目标
 * @param[in] config  待展开的配置编码（低位为参数号、高位为参数值）
 *
 * @note 两处循环命中后都不跳出，表中存在重复参数条目时会重复输出；
 *       循环变量 `i` 为有符号 int，却与 `ARRAY_SIZE()` 的无符号结果比较。
 *       属代码现状，本批仅登记不改。
 */
void pinconf_generic_dump_config(pinctrl_device_t *pctldev, struct seq_file *s, uint64_t config)
{
    int i;

    for (i = 0; i < ARRAY_SIZE(conf_items); i++) {
        if (pinconf_to_config_param(config) != conf_items[i].param) {
            continue;
        }

        seq_printf(s, "%s: 0x%x", conf_items[i].display, pinconf_to_config_argument(config));
    }

    if (!pctldev->desc->num_custom_params || !pctldev->desc->custom_conf_items) {
        return;
    }

    for (i = 0; i < pctldev->desc->num_custom_params; i++) {
        if (pinconf_to_config_param(config) != pctldev->desc->custom_conf_items[i].param) {
            continue;
        }

        seq_printf(s, "%s: 0x%x", pctldev->desc->custom_conf_items[i].display, pinconf_to_config_argument(config));
    }
}

EXPORT_SYMBOL_GPL(pinconf_generic_dump_config);
#endif

#ifdef CONFIG_OF
/** @name 设备树通用配置属性名到配置参数的映射表
 *  @{
 */

/**
 * @brief 通用 pin config 的设备树属性描述表
 *
 * @details 每个条目三段：设备树属性名、对应的配置参数枚举、属性只写名字不写
 *          取值时使用的默认值。同一参数可由两个属性表达开关两种语义时，
 *          默认值一个填 0、一个填 1，例如 `input-disable` 与 `input-enable`
 *          都映射到 `PIN_CONFIG_INPUT_ENABLE`，只是默认值相反；
 *          `output-high`、`output-low` 与 `low-power-enable` 等条目同理。
 *          布尔型（不带 cell）属性走的正是这条默认值路径。
 *          表长即单次解析所能产出的最大配置条数，
 *          `pinconf_generic_parse_device_tree_config()` 据此预分配临时数组。
 */
static const struct pinconf_generic_params dt_params[] = {
    {"bias-bus-hold", PIN_CONFIG_BIAS_BUS_HOLD, 0},
    {"bias-disable", PIN_CONFIG_BIAS_DISABLE, 0},
    {"bias-high-impedance", PIN_CONFIG_BIAS_HIGH_IMPEDANCE, 0},
    {"bias-pull-up", PIN_CONFIG_BIAS_PULL_UP, 1},
    {"bias-pull-pin-default", PIN_CONFIG_BIAS_PULL_PIN_DEFAULT, 1},
    {"bias-pull-down", PIN_CONFIG_BIAS_PULL_DOWN, 1},
    {"drive-open-drain", PIN_CONFIG_DRIVE_OPEN_DRAIN, 0},
    {"drive-open-source", PIN_CONFIG_DRIVE_OPEN_SOURCE, 0},
    {"drive-push-pull", PIN_CONFIG_DRIVE_PUSH_PULL, 0},
    {"drive-strength", PIN_CONFIG_DRIVE_STRENGTH, 0},
    {"input-debounce", PIN_CONFIG_INPUT_DEBOUNCE, 0},
    {"input-disable", PIN_CONFIG_INPUT_ENABLE, 0},
    {"input-enable", PIN_CONFIG_INPUT_ENABLE, 1},
    {"input-schmitt", PIN_CONFIG_INPUT_SCHMITT, 0},
    {"input-schmitt-disable", PIN_CONFIG_INPUT_SCHMITT_ENABLE, 0},
    {"input-schmitt-enable", PIN_CONFIG_INPUT_SCHMITT_ENABLE, 1},
    {"low-power-disable", PIN_CONFIG_LOW_POWER_MODE, 0},
    {"low-power-enable", PIN_CONFIG_LOW_POWER_MODE, 1},
    {"output-disable", PIN_CONFIG_OUTPUT_ENABLE, 0},
    {"output-enable", PIN_CONFIG_OUTPUT_ENABLE, 1},
    {
     "output-high", PIN_CONFIG_OUTPUT,
     1, },
    {
     "output-low", PIN_CONFIG_OUTPUT,
     0, },
    {"power-source", PIN_CONFIG_POWER_SOURCE, 0},
    {"sleep-hardware-state", PIN_CONFIG_SLEEP_HARDWARE_STATE, 0},
    {"slew-rate", PIN_CONFIG_SLEW_RATE, 0},
    {"skew-delay", PIN_CONFIG_SKEW_DELAY, 0},
};

/**@}*/

/**
 * @brief 从设备树节点摘取通用配置属性，追加进配置数组
 *
 * @details 遍历 `params` 的前 `count` 项，每项用其属性名调用
 *          `of_property_read_u32()` 读取一个 32 位取值，并按返回值分三种情况：
 *          返回 `-EINVAL` 说明该属性根本不存在，跳过本项继续下一个；
 *          返回其他非零值说明属性存在但没有取值（布尔型写法），
 *          此时改用表里的 `default_value`；返回 0 则使用读到的值。
 *          确定值后调用 `pinconf_to_config_packed()` 打包成 64 位编码写进
 *          `cfg[*ncfg]`，并把 `*ncfg` 自增——即从数组当前末尾开始追加，
 *          因此本函数可以在内置表之后接着往同一缓冲区里写驱动自定义参数，
 *          前提是由调用方按"两张表的条目数之和"预留足空间。
 *          每命中一项还会输出一条 `pr_debug()` 记录属性名与取值。
 *
 * @param[in]     np      承载配置属性的设备树节点
 * @param[in]     params  属性描述表首地址
 * @param[in]     count   描述表要遍历的条目数
 * @param[out]    cfg     配置数组，从 `*ncfg` 指向的下标开始写入
 * @param[in,out] ncfg    数组已用条目数，返回时更新为追加后的条目数
 *
 * @note 除 `-EINVAL` 之外的任何读取错误都被当作"属性存在但无取值"处理并
 *       采用默认值，本函数也没有失败返回路径，调用方无法察觉属性格式损坏等
 *       异常。属代码现状，本批仅登记不改。
 */
static void parse_device_tree_cfg(struct device_node *np, const struct pinconf_generic_params *params, uint32_t count, uint64_t *cfg, uint32_t *ncfg)
{
    int i;

    for (i = 0; i < count; i++) {
        uint32_t                             val;
        int                                  ret;
        const struct pinconf_generic_params *par = &params[i];

        ret                                      = of_property_read_u32(np, par->property, &val);

        /* property not found */
        if (ret == -EINVAL) {
            continue;
        }

        /* use default value, when no value is specified */
        if (ret) {
            val = par->default_value;
        }

        pr_debug("found %s with value %u\n", par->property, val);
        cfg[*ncfg] = pinconf_to_config_packed(par->param, val);
        (*ncfg)++;
    }
}

/**
 * @brief 解析设备树节点，产出一个通用配置编码数组
 *
 * @details 流程分四步：
 *          1. 先校验 `np`，为空直接返回 `-EINVAL`，此时两个出参都不会被写；
 *          2. 按"内置 `dt_params` 表条目数 + 驱动自定义参数条目数"（后者只在
 *             `pctldev` 非空时才累加）用 `kcalloc` 分配足够容纳每种配置各一条的
 *             临时数组，分配失败返回 `-ENOMEM`；
 *          3. 先解析内置表，再在 `pctldev` 存在且描述符同时给出
 *             `num_custom_params` 与 `custom_params` 时解析驱动自定义表，
 *             两次追加都写进同一缓冲区、条目数由 `ncfg` 累加；
 *          4. 收尾分两种情况：一条配置都没解析到就把 `*configs` 置空、
 *             `*nconfigs` 置 0 并返回 0（"没有配置"不算错误）；否则用 `kmemdup`
 *             按实际条数收缩出一份精确长度的数组交给调用方，收缩失败置
 *             `ret = -ENOMEM`。临时数组统一在 `out` 标签处 `kfree`。
 *
 * @param[in]     np        含 pinconfig 属性的设备树节点
 * @param[in]     pctldev   目标 pin controller 设备，用于取驱动自定义参数表，
 *                          允许为空指针
 * @param[out]    configs   输出配置数组首地址，未解析到配置时为 NULL，
 *                          不再需要时由调用方释放
 * @param[out]    nconfigs  输出配置数组的条目数
 * @return 解析成功（包括一条配置也没解析到）返回 0；`np` 为空返回 `-EINVAL`；
 *         临时数组 `kcalloc()` 或结果数组 `kmemdup()` 失败返回 `-ENOMEM`
 *
 * @note `np` 为空的失败路径不写出参，调用方需自行给出初值；
 *       `pctldev` 非空但自定义表指针为空时，容量按内置表条数分配，
 *       与解析阶段的条件判断并不完全一致。属代码现状，本批仅登记不改。
 */
int pinconf_generic_parse_device_tree_config(struct device_node *np, pinctrl_device_t *pctldev, uint64_t **configs, uint32_t *nconfigs)
{
    uint64_t *cfg;
    uint32_t  max_cfg, ncfg = 0;
    int       ret;

    if (!np) {
        return -EINVAL;
    }

    /* allocate a temporary array big enough to hold one of each option */
    max_cfg = ARRAY_SIZE(dt_params);

    if (pctldev) {
        max_cfg += pctldev->desc->num_custom_params;
    }

    cfg = kcalloc(max_cfg, sizeof(*cfg), GFP_KERNEL);

    if (!cfg) {
        return -ENOMEM;
    }

    parse_device_tree_cfg(np, dt_params, ARRAY_SIZE(dt_params), cfg, &ncfg);

    if (pctldev && pctldev->desc->num_custom_params && pctldev->desc->custom_params) {
        parse_device_tree_cfg(np, pctldev->desc->custom_params, pctldev->desc->num_custom_params, cfg, &ncfg);
    }

    ret = 0;

    /* no configs found at all */
    if (ncfg == 0) {
        *configs  = NULL;
        *nconfigs = 0;
        goto out;
    }

    /*
     * Now limit the number of configs to the real number of
     * found properties.
     */
    *configs = kmemdup(cfg, ncfg * sizeof(uint64_t), GFP_KERNEL);

    if (!*configs) {
        ret = -ENOMEM;
        goto out;
    }

    *nconfigs = ncfg;

out:
    kfree(cfg);
    return ret;
}

/**
 * @brief 把设备树的一个 pinconfig 节点翻译成若干条映射表条目
 *
 * @details 依次完成五步：
 *          1. 确定被配置对象：先数 `pins` 属性里的字符串个数，数不到再数
 *             `groups`；两个属性都没有时返回 0 直接跳过本节点（它可能只是
 *             用来承载子节点配置）。走 `groups` 时把后续遍历的目标属性名换成
 *             groups，并在入参 `type` 为 `PIN_MAP_TYPE_INVALID` 时把类型推断成
 *             `PIN_MAP_TYPE_CONFIGS_GROUP`；走 `pins` 时同理推断为
 *             `PIN_MAP_TYPE_CONFIGS_PIN`。字符串个数即 `strings_count`。
 *          2. 读可选的 `function` 属性：缺失（`-EINVAL`）只是不生成 MUX 条目，
 *             不打印错误，其他错误才 `dev_err()`，之后一律把指针置空。
 *          3. 调 `pinconf_generic_parse_device_tree_config()` 解析本节点的
 *             配置属性，失败时打印日志并原样返回错误码。
 *          4. 预留容量：每个目标名字最多需要"MUX 一条 + CONFIGS 一条"，
 *             故 reserve 等于（有无 function）加（有无配置）之和再乘以
 *             `strings_count`，一次性交给 `pinctrl_utils_reserve_map()` 备足。
 *          5. 用 `of_property_for_each_string()` 遍历目标属性里的每个名字，
 *             先按需追加 MUX 条目、再按需追加 CONFIGS 条目（配置数组由
 *             `pinctrl_utils_add_map_configs()` 自行复制一份持有），
 *             任一步返回负值立即跳到 `exit`。
 *          `exit` 处释放本函数持有的临时配置数组并返回 `ret`，全部成功时为 0。
 *
 * @param[in]     pctldev        目标 pin controller 设备
 * @param[in]     np             待解析的 pinconfig 节点（本层或子节点）
 * @param[in,out] map            映射表指针的指针，预留阶段可能把它换成新缓冲区
 * @param[in,out] reserved_maps  映射表已预留的容量，随扩容更新
 * @param[in,out] num_maps       映射表已使用的条目数，随追加更新
 * @param[in]     type           期望的 CONFIGS 映射类型；传
 *                               `PIN_MAP_TYPE_INVALID` 表示由本函数依据节点里
 *                               出现的是 pins 还是 groups 自行推断
 * @return 追加成功返回 0；节点既无 pins 也无 groups 属性时返回 0 表示跳过；
 *         配置解析、映射表扩容或条目追加失败时返回对应的负错误码
 *
 * @note `type` 只与 `PIN_MAP_TYPE_INVALID` 比较过，传入 MUX 之类的其他类型时
 *       不做拦截，会原样写进追加的 CONFIGS 条目；遍历用的局部变量名为 group，
 *       走 pins 路径时存进去的其实是引脚名，并会被 `pinctrl_utils_add_map_mux()`
 *       写进 MUX 条目的 group 字段。属代码现状，本批仅登记不改。
 */
int pinconf_generic_device_tree_subnode_to_map(
    pinctrl_device_t *pctldev, struct device_node *np, struct pinctrl_map **map, unsigned *reserved_maps, unsigned *num_maps,
    enum pinctrl_map_type type)
{
    int              ret;
    const char      *function;
    struct device   *dev         = pctldev->dev;
    uint64_t        *configs     = NULL;
    unsigned         num_configs = 0;
    unsigned         reserve, strings_count;
    struct property *prop;
    const char      *group;
    const char      *subnode_target_type = "pins";

    ret                                  = of_property_count_strings(np, "pins");

    if (ret < 0) {
        ret = of_property_count_strings(np, "groups");

        if (ret < 0) {
            /* skip this node; may contain config child nodes */
            return 0;
        }

        if (type == PIN_MAP_TYPE_INVALID) {
            type = PIN_MAP_TYPE_CONFIGS_GROUP;
        }

        subnode_target_type = "groups";
    } else {
        if (type == PIN_MAP_TYPE_INVALID) {
            type = PIN_MAP_TYPE_CONFIGS_PIN;
        }
    }

    strings_count = ret;

    ret           = of_property_read_string(np, "function", &function);

    if (ret < 0) {
        /* EINVAL=missing, which is fine since it's optional */
        if (ret != -EINVAL) {
            dev_err(dev, "%pOF: could not parse property function\n", np);
        }

        function = NULL;
    }

    ret = pinconf_generic_parse_device_tree_config(np, pctldev, &configs, &num_configs);

    if (ret < 0) {
        dev_err(dev, "%pOF: could not parse node property\n", np);
        return ret;
    }

    reserve = 0;

    if (function != NULL) {
        reserve++;
    }

    if (num_configs) {
        reserve++;
    }

    reserve *= strings_count;

    ret = pinctrl_utils_reserve_map(pctldev, map, reserved_maps, num_maps, reserve);

    if (ret < 0) {
        goto exit;
    }

    of_property_for_each_string(np, subnode_target_type, prop, group)
    {
        if (function) {
            ret = pinctrl_utils_add_map_mux(pctldev, map, reserved_maps, num_maps, group, function);

            if (ret < 0) {
                goto exit;
            }
        }

        if (num_configs) {
            ret = pinctrl_utils_add_map_configs(pctldev, map, reserved_maps, num_maps, group, configs, num_configs, type);

            if (ret < 0) {
                goto exit;
            }
        }
    }
    ret = 0;

exit:
    kfree(configs);
    return ret;
}

EXPORT_SYMBOL_GPL(pinconf_generic_device_tree_subnode_to_map);

/**
 * @brief 把一个 pinconfig 节点及其所有可用子节点解析成整张映射表
 *
 * @details 先把出参复位——`*map` 置空、`*num_maps` 置 0，本地 `reserved_maps`
 *          从 0 起——然后对节点自身调用一次
 *          `pinconf_generic_device_tree_subnode_to_map()`，失败即跳到 `exit`；
 *          成功再用 `for_each_available_child_of_node()` 逐个遍历状态节点的
 *          可用子节点，各调用一次同一函数，三个游标（表指针、已预留容量、
 *          已用条目数）由被调方就地更新，因此子节点的条目是接在父节点后面的。
 *          任一子节点返回负值就跳到 `exit`，在那里用
 *          `pinctrl_utils_free_map()` 释放已经建好的整张表后返回该错误码；
 *          全部成功则直接返回 0。
 *
 * @param[in]     pctldev   目标 pin controller 设备
 * @param[in]     np_config 设备树里的 pinconfig 状态节点（含可选子节点）
 * @param[out]    map       输出映射表首地址，失败路径上该表已被释放
 * @param[out]    num_maps  输出映射表的条目数
 * @param[in]     type      期望的 CONFIGS 映射类型，原样转发给子节点解析函数，
 *                          传 `PIN_MAP_TYPE_INVALID` 表示按属性自行推断
 * @return 整张表构造成功返回 0；任一节点解析或追加失败返回其负错误码，
 *         此时已构造的映射表已被释放
 *
 * @note `pinctrl_utils_free_map()` 释放了 `*map` 指向的表却没有把指针置空，
 *       失败返回时 `*map` 已是悬空指针、`*num_maps` 仍保留释放前的条目数；
 *       `reserved_maps` 只是局部变量，不随出参一并回滚。
 *       属代码现状，本批仅登记不改。
 */
int pinconf_generic_device_tree_node_to_map(
    pinctrl_device_t *pctldev, struct device_node *np_config, struct pinctrl_map **map, unsigned *num_maps, enum pinctrl_map_type type)
{
    unsigned            reserved_maps;
    struct device_node *np;
    int                 ret;

    reserved_maps = 0;
    *map          = NULL;
    *num_maps     = 0;

    ret           = pinconf_generic_device_tree_subnode_to_map(pctldev, np_config, map, &reserved_maps, num_maps, type);

    if (ret < 0) {
        goto exit;
    }

    for_each_available_child_of_node(np_config, np)
    {
        ret = pinconf_generic_device_tree_subnode_to_map(pctldev, np, map, &reserved_maps, num_maps, type);

        if (ret < 0) {
            goto exit;
        }
    }
    return 0;

exit:
    pinctrl_utils_free_map(pctldev, *map, *num_maps);
    return ret;
}

EXPORT_SYMBOL_GPL(pinconf_generic_device_tree_node_to_map);

/**
 * @brief 释放由设备树解析出来的整张映射表
 *
 * @details 原样转发给 `pinctrl_utils_free_map()`：该函数先遍历条目，
 *          把每条 CONFIGS 系列条目持有的配置数组副本逐个 `kfree`，
 *          再释放表本身，正好对应
 *          `pinconf_generic_device_tree_subnode_to_map()` 追加条目时的分配方式。
 *          本函数是各 pinctrl 驱动映射表释放回调的通用实现，
 *          由 `EXPORT_SYMBOL_GPL` 导出。
 *
 * @param[in] pctldev  映射表归属的 pin controller 设备，本函数与被转发的
 *                     工具函数都不使用它
 * @param[in] map      待释放的映射表首地址
 * @param[in] num_maps 映射表的条目数
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void pinconf_generic_device_tree_free_map(pinctrl_device_t *pctldev, struct pinctrl_map *map, unsigned num_maps)
{
    pinctrl_utils_free_map(pctldev, map, num_maps);
}

EXPORT_SYMBOL_GPL(pinconf_generic_device_tree_free_map);

#endif
