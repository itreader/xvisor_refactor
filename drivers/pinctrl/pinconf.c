/**
 * @file drivers/pinctrl/pinconf.c
 * @brief 中文简要说明
 */
/*
 * Core driver for the pin config portions of the pin control subsystem
 *
 * Copyright (C) 2011 ST-Ericsson SA
 * Written on behalf of Linaro for ST-Ericsson
 *
 * Author: Linus Walleij <linus.walleij@linaro.org>
 *
 * License terms: GNU General Public License (GPL) version 2
 */
/**
 * @file pinconf.c
 * @author Linus Walleij (linus.walleij@linaro.org)
 * @brief pin control 子系统中 pin config（引脚电气配置）部分的核心实现
 *
 * @details 本文件是 Linux 同名文件的改编副本，承担 pinconfig 层的四类工作：
 *          一、回调校验：`pinconf_check_ops()` 要求驱动至少提供
 *          `pin_config_set` 或 `pin_config_group_set` 之一，否则整个
 *          pin controller 注册失败。
 *          二、CONFIGS 映射条目的校验与展开：`pinconf_validate_map()` 确认条目
 *          给出了被配置对象的名字与非空的配置数组；`pinconf_map_to_setting()`
 *          把条目里的引脚名或分组名翻译成引脚编号/分组序号后连同配置数组
 *          一起填进设置项；`pinconf_apply_setting()` 按设置项类型逐条调用驱动
 *          回调把配置写入硬件；`pinconf_free_setting()` 是配套的释放钩子；
 *          `pinconf_set_config()` 与 `pin_config_get_for_pin()`、
 *          `pin_config_group_get()` 分别提供单引脚下发一组配置与按引脚/按分组
 *          读回配置的通用入口。
 *          三、debugfs 调试接口（整段受 `CONFIG_DEBUG_FS` 控制）：
 *          `pinconf_show_map()` 与 `pinconf_show_setting()` 把一条映射/一个
 *          设置项以文本形式输出；`pinconf-pins`、`pinconf-groups` 两个只读
 *          节点按引脚、按分组 dump 当前生效的配置；`pinconf-config` 节点
 *          接受 "modify" 写命令改写既有映射条目里的配置值，并可读回最后一次
 *          写入的 dev/state/pin 组合对应的配置。
 *          四、generic pin config 的解析与 dump 位于 `pinconf-generic.c`，
 *          本文件只在 dump 路径上调用其 `pinconf_generic_dump_pins()`，
 *          自身不含通用配置编码表。
 *          与 `core.c` 的调用关系：`core.c` 注册设备时调用
 *          `pinconf_check_ops()`，登记映射表时调用 `pinconf_validate_map()`，
 *          展开与生效状态时调用 `pinconf_map_to_setting()`、
 *          `pinconf_apply_setting()`、`pinconf_free_setting()`，
 *          `pinctrl_gpio_set_config()` 之类的单引脚配置入口调用
 *          `pinconf_set_config()`，debugfs 初始化时调用
 *          `pinconf_init_device_debugfs()`，并在映射表/设置项的输出节点里调用
 *          `pinconf_show_map()`、`pinconf_show_setting()`。
 *          反向依赖 `core.c` 提供的 `get_pinctrl_dev_from_devname()`、
 *          `pin_get_from_name()`、`pinctrl_get_group_selector()`、
 *          `pin_desc_get()` 与全局锁 `pinctrl_maps_mutex`；
 *          本文件各原型及 `CONFIG_PINCONF` 关闭时的空桩见 `pinconf.h`。
 */
#define pr_fmt(fmt) "pinconfig core: " fmt

#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinconf.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "core.h"

#include <pinconf.h>

/**
 * @brief 校验本 pin controller 的 pinconfig 回调是否具备最低能力
 *
 * @details 只检查一项硬性能力：既没有 `pin_config_set` 也没有
 *          `pin_config_group_set`，意味着根本无法把任何配置写进硬件，
 *          于是用 `dev_err()` 打印 "pinconf has to be able to set a pins config"
 *          并返回 `-EINVAL`；除此之外不再检查读取类与调试类回调，
 *          因此校验通过后仍可能无法读回或 dump 配置。
 *          由 `core.c` 在注册 pin controller 的流程中调用，此时设备尚未对外
 *          可见，调用路径不持有 `pctldev->mutex`；函数要求
 *          `pctldev->desc` 及其 `confops` 字段已经就绪。
 *
 * @param[in] pctldev 待校验的 pin controller 设备
 * @return 回调满足最低要求返回 0；无法设置任何引脚配置返回 `-EINVAL`
 *
 * @note 函数体直接取 `pctldev->desc->confops` 后便解引用，自身不判空；
 *       `core.c` 的注册流程只在 `pctldesc->confops` 非空时才调用本函数。
 *       属代码现状，本批仅登记不改。
 */
int pinconf_check_ops(pinctrl_device_t *pctldev)
{
    const struct pinconf_ops *ops = pctldev->desc->confops;

    /* We have to be able to config the pins in SOME way */
    if (!ops->pin_config_set && !ops->pin_config_group_set) {
        dev_err(pctldev->dev, "pinconf has to be able to set a pins config\n");
        return -EINVAL;
    }

    return 0;
}

/**
 * @brief 校验映射表里一条 CONFIGS 系列条目是否字段齐备
 *
 * @details 两项校验有固定先后顺序：先看 `data.configs.group_or_pin`，
 *          为空说明没给出被配置引脚或分组的名字，用 `pr_err()` 打印
 *          "failed to register map %s (%d): no group/pin given" 后返回 `-EINVAL`；
 *          再看配置数组的条数与首地址，任一为 0 或 NULL 时打印
 *          "failed to register map %s (%d): no configs given" 后返回 `-EINVAL`。
 *          两项都通过才返回 0。本函数不读 `map->type`，也不检查数组长度是否
 *          与硬件能力匹配，类型筛选由 `core.c` 的登记流程完成——它只在
 *          `PIN_MAP_TYPE_CONFIGS_PIN`、`PIN_MAP_TYPE_CONFIGS_GROUP` 两个分支
 *          调用本函数，且不持有任何 pinctrl 锁。
 *
 * @param[in] map 待校验的映射条目（读取其 name 与 data.configs 三个字段）
 * @param[in] i   该条目在整张映射表中的下标，仅用于错误日志定位
 * @return 条目字段齐备返回 0；缺少对象名或缺少配置数组返回 `-EINVAL`
 */
int pinconf_validate_map(const struct pinctrl_map *map, int i)
{
    if (!map->data.configs.group_or_pin) {
        pr_err("failed to register map %s (%d): no group/pin given\n", map->name, i);
        return -EINVAL;
    }

    if (!map->data.configs.num_configs || !map->data.configs.configs) {
        pr_err("failed to register map %s (%d): no configs given\n", map->name, i);
        return -EINVAL;
    }

    return 0;
}

/**
 * @brief 读取单个引脚当前的一条配置编码
 *
 * @details 先取 `pctldev->desc->confops`：`confops` 为空或没实现
 *          `pin_config_get` 时，用 `dev_dbg()` 说明驱动缺少读配置回调并返回
 *          `-ENOTSUPP`（语义是"本控制器不提供该能力"，与驱动报给调用方的
 *          `-EINVAL`"参数存在但未启用"相区别）；否则把请求原样转发给驱动
 *          回调，返回值就是回调的返回值。
 *          按回调约定，`config` 由调用方先填入待查询的参数编码（参数值位为 0），
 *          驱动成功时改写为该引脚当前生效的完整编码。
 *
 * @param[in]     pctldev 目标 pin controller 设备
 * @param[in]     pin     引脚编号
 * @param[in,out] config  入参为待查询的配置编码，成功时被改写为读回的编码
 * @return 读取成功返回 0；驱动未提供 `pin_config_get` 回调返回 `-ENOTSUPP`；
 *         其余返回值来自被转发的驱动回调
 *
 * @note 本函数不取 `pctldev->mutex`，也不校验 `pin` 是否落在
 *       `pctldev->desc->npins` 范围内，二者均由调用方保证。
 *       属代码现状，本批仅登记不改。
 */
int pin_config_get_for_pin(pinctrl_device_t *pctldev, unsigned pin, uint64_t *config)
{
    const struct pinconf_ops *ops = pctldev->desc->confops;

    if (!ops || !ops->pin_config_get) {
        dev_dbg(pctldev->dev, "cannot get pin configuration, .pin_config_get missing in driver\n");
        return -ENOTSUPP;
    }

    return ops->pin_config_get(pctldev, pin, config);
}

/**
 * @brief 按设备名与分组名读取一个 pin 分组当前生效的配置编码
 *
 * @details 分四步，锁的获取紧跟在查表之后：
 *          1. 用 `get_pinctrl_dev_from_devname()` 按设备名查 pin controller，
 *             查不到时直接把 `ret` 置为 `-EINVAL` 返回，此时尚未加锁；
 *          2. `mutex_lock()` 取得 `pctldev->mutex`，之后的所有失败分支统一
 *             跳到 `unlock` 标签释放；
 *          3. 依次校验 `confops` 及其 `pin_config_group_get` 回调存在
 *             （缺失时 `dev_dbg()` 说明并置 `ret = -ENOTSUPP`）、再用
 *             `pinctrl_get_group_selector()` 把分组名换成序号（返回负值时
 *             原样作为 `ret`）；
 *          4. 一切就绪才把读取动作转发给驱动回调，其返回值即本函数的 `ret`。
 *
 * @param[in]     dev_name  拥有该分组的设备名字符串
 * @param[in]     pin_group 分组名字符串
 * @param[in,out] config    入参为待查询的配置编码，成功时被驱动改写为读回的编码
 * @return 读取成功返回 0（即驱动回调的返回值）；按设备名找不到 pin controller
 *         返回 `-EINVAL`；驱动未实现 `pin_config_group_get` 回调返回 `-ENOTSUPP`；
 *         分组名解析失败返回 `pinctrl_get_group_selector()` 的负错误码
 *
 * @note `get_pinctrl_dev_from_devname()` 内部只用全局设备链表锁做一次性查表，
 *       返回的指针不带引用计数，因此从查表成功到本函数加
 *       `pctldev->mutex` 之间没有生命周期保证。属代码现状，本批仅登记不改。
 */
int pin_config_group_get(const char *dev_name, const char *pin_group, uint64_t *config)
{
    pinctrl_device_t         *pctldev;
    const struct pinconf_ops *ops;
    int                       selector, ret;

    pctldev = get_pinctrl_dev_from_devname(dev_name);

    if (!pctldev) {
        ret = -EINVAL;
        return ret;
    }

    mutex_lock(&pctldev->mutex);

    ops = pctldev->desc->confops;

    if (!ops || !ops->pin_config_group_get) {
        dev_dbg(pctldev->dev, "cannot get configuration for pin group, missing group config get function in driver\n");
        ret = -ENOTSUPP;
        goto unlock;
    }

    selector = pinctrl_get_group_selector(pctldev, pin_group);

    if (selector < 0) {
        ret = selector;
        goto unlock;
    }

    ret = ops->pin_config_group_get(pctldev, selector, config);

unlock:
    mutex_unlock(&pctldev->mutex);
    return ret;
}

/**
 * @brief 把一条 CONFIGS 映射条目展开成可执行的配置设置项
 *
 * @details 名字到编号的翻译按 `setting->type` 分两条路径，二者结构对称：
 *          `PIN_MAP_TYPE_CONFIGS_PIN` 用 `pin_get_from_name()` 把条目里的引脚名
 *          换成引脚编号，`PIN_MAP_TYPE_CONFIGS_GROUP` 用
 *          `pinctrl_get_group_selector()` 把分组名换成分组序号；任一翻译返回
 *          负值时先 `dev_err()` 报出无法映射的对象名，随后原样返回该负值，
 *          此时设置项的载荷字段一个都不会被写。
 *          翻译成功后把编号存入 `setting->data.configs.group_or_pin`，
 *          并在 `switch` 之后统一拷贝条目的 `num_configs` 与 `configs`，
 *          使设置项与映射条目指向同一份配置数组。
 *          其他映射类型（MUX、DUMMY 等）不属于 pinconfig，落到 `default`
 *          分支返回 `-EINVAL`。
 *          本函数由 `core.c` 在把映射表展开成状态设置项时调用，调用方已填好
 *          `setting->type` 与 `setting->pctldev`，持有的是 `pinctrl_maps_mutex`
 *          而非 `pctldev->mutex`。
 *
 * @param[in]     map     待展开的 CONFIGS 映射条目
 * @param[in,out] setting 输出的配置设置项；其 `pctldev` 与 `type` 由调用方给定，
 *                        本函数写入 `data.configs` 三个字段
 * @return 展开成功返回 0；引脚名或分组名解析失败返回
 *         `pin_get_from_name()`/`pinctrl_get_group_selector()` 的负错误码；
 *         映射类型不是 CONFIGS 系列返回 `-EINVAL`
 *
 * @note 配置数组只做指针拷贝、不做复制，设置项的生命周期因此不得超过所属
 *       映射表；局部变量 `pin` 在分组分支里存放的其实是分组序号。
 *       属代码现状，本批仅登记不改。
 */
int pinconf_map_to_setting(const struct pinctrl_map *map, struct pinctrl_setting *setting)
{
    pinctrl_device_t *pctldev = setting->pctldev;
    int               pin;

    switch (setting->type) {
        case PIN_MAP_TYPE_CONFIGS_PIN:
            pin = pin_get_from_name(pctldev, map->data.configs.group_or_pin);

            if (pin < 0) {
                dev_err(pctldev->dev, "could not map pin config for \"%s\"", map->data.configs.group_or_pin);
                return pin;
            }

            setting->data.configs.group_or_pin = pin;
            break;

        case PIN_MAP_TYPE_CONFIGS_GROUP:
            pin = pinctrl_get_group_selector(pctldev, map->data.configs.group_or_pin);

            if (pin < 0) {
                dev_err(pctldev->dev, "could not map group config for \"%s\"", map->data.configs.group_or_pin);
                return pin;
            }

            setting->data.configs.group_or_pin = pin;
            break;

        default:
            return -EINVAL;
    }

    setting->data.configs.num_configs = map->data.configs.num_configs;
    setting->data.configs.configs     = map->data.configs.configs;

    return 0;
}

/**
 * @brief 释放配置设置项占用的动态资源——本实现为空函数
 *
 * @details pinconfig 层不拥有配置数组：`pinconf_map_to_setting()` 只是把映射条目
 *          里的 `configs` 指针借给设置项，从未分配或复制过任何内存，
 *          所以 `core.c` 丢弃设置项时无需回滚。本函数因此保留为占位钩子，
 *          存在的原因是 `core.c` 对 mux 与 config 两类设置项走同一套
 *          "展开—应用—失败即释放"的流程，需要一个与
 *          `pinmux_free_setting()` 对称的入口。
 *
 * @param[in] setting 待释放的配置设置项，本函数不使用
 */
void pinconf_free_setting(const struct pinctrl_setting *setting) {}

/**
 * @brief 把一个配置设置项整组写入硬件
 *
 * @details 校验顺序是"先表后回调再分派"：
 *          1. `pctldev->desc->confops` 为空时 `dev_err()` 报 "missing confops"
 *             并返回 `-EINVAL`（此时连表都没有，谈不上类型分派）；
 *          2. `PIN_MAP_TYPE_CONFIGS_PIN` 分支要求 `pin_config_set` 存在，
 *             缺失报 "missing pin_config_set op" 并返回 `-EINVAL`，否则把
 *             引脚编号与整组配置一起交给回调，回调返回负值时报
 *             "pin_config_set op failed for pin %d" 并原样返回该负值；
 *          3. `PIN_MAP_TYPE_CONFIGS_GROUP` 分支完全对称，用的是
 *             `pin_config_group_set` 与分组序号，失败日志为
 *             "pin_config_group_set op failed for group %d"；
 *          4. 其他类型落到 `default` 返回 `-EINVAL`。
 *          两条正常分支都是"整组一次下发"：本函数不逐条遍历 `configs`，
 *          逐条编程由驱动回调自行完成；回调一旦报错，本函数也不尝试撤销
 *          此前已经生效的配置。
 *          由 `core.c` 切换引脚状态时按设置项链表逐个调用。
 *
 * @param[in] setting 待应用的配置设置项，读取其 `type`、`pctldev` 与
 *                    `data.configs` 载荷
 * @return 整组配置下发成功返回 0；缺少 `confops` 或对应设置回调、
 *         映射类型不属于 CONFIGS 系列均返回 `-EINVAL`；
 *         驱动回调报错时返回回调的负错误码
 *
 * @note 本函数自身不取 `pctldev->mutex`，对同一引脚并发写入的串行化完全
 *       依赖调用方。属代码现状，本批仅登记不改。
 */
int pinconf_apply_setting(const struct pinctrl_setting *setting)
{
    pinctrl_device_t         *pctldev = setting->pctldev;
    const struct pinconf_ops *ops     = pctldev->desc->confops;
    int                       ret;

    if (!ops) {
        dev_err(pctldev->dev, "missing confops\n");
        return -EINVAL;
    }

    switch (setting->type) {
        case PIN_MAP_TYPE_CONFIGS_PIN:
            if (!ops->pin_config_set) {
                dev_err(pctldev->dev, "missing pin_config_set op\n");
                return -EINVAL;
            }

            ret = ops->pin_config_set(pctldev, setting->data.configs.group_or_pin, setting->data.configs.configs, setting->data.configs.num_configs);

            if (ret < 0) {
                dev_err(pctldev->dev, "pin_config_set op failed for pin %d\n", setting->data.configs.group_or_pin);
                return ret;
            }

            break;

        case PIN_MAP_TYPE_CONFIGS_GROUP:
            if (!ops->pin_config_group_set) {
                dev_err(pctldev->dev, "missing pin_config_group_set op\n");
                return -EINVAL;
            }

            ret = ops->pin_config_group_set(
                pctldev, setting->data.configs.group_or_pin, setting->data.configs.configs, setting->data.configs.num_configs);

            if (ret < 0) {
                dev_err(pctldev->dev, "pin_config_group_set op failed for group %d\n", setting->data.configs.group_or_pin);
                return ret;
            }

            break;

        default:
            return -EINVAL;
    }

    return 0;
}

/**
 * @brief 对单个引脚直接下发一组配置，供 gpio 等子系统调用
 *
 * @details 取 `confops` 后只做一次能力判断：表为空或没有 `pin_config_set`
 *          回调时**静默**返回 `-ENOTSUPP`（不打印任何日志），否则把引脚编号与
 *          整组配置原样转发给回调并返回其结果。与 `pinconf_apply_setting()`
 *          的差别在于不做映射类型分派、也不打印失败原因，调用方需自行区分
 *          "驱动不支持"与"驱动写入失败"。
 *          `core.c` 的 `pinctrl_gpio_set_config()` 在持有 `pctldev->mutex` 的
 *          代码段里调用本函数；本函数自身不取锁、不校验 `pin` 的取值范围。
 *
 * @param[in] pctldev  目标 pin controller 设备
 * @param[in] pin      被配置的引脚编号
 * @param[in] configs  待写入的配置编码数组，回调不复制也不释放
 * @param[in] nconfigs 配置数组的元素个数
 * @return 下发成功返回 0（即驱动回调的返回值）；驱动未实现 `pin_config_set`
 *         回调返回 `-ENOTSUPP`；其余错误码来自被转发的驱动回调
 */
int pinconf_set_config(pinctrl_device_t *pctldev, unsigned pin, uint64_t *configs, size_t nconfigs)
{
    const struct pinconf_ops *ops;

    ops = pctldev->desc->confops;

    if (!ops || !ops->pin_config_set) {
        return -ENOTSUPP;
    }

    return ops->pin_config_set(pctldev, pin, configs, nconfigs);
}

#ifdef CONFIG_DEBUG_FS

/**
 * @brief 把一段配置编码数组逐条输出为文本，每条占一行
 *
 * @details 先决定用哪个驱动表：`pctldev` 非空时取其 `desc->confops`，
 *          为空时把 `confops` 置空——允许在找不到对应控制器的情况下仍把
 *          映射条目里的原始编码打印出来。随后遍历数组，每条先输出
 *          "config " 前缀，再分两路：驱动实现了 `pin_config_config_dbg_show`
 *          就调用它把编码解码成有意义的文本，否则退化为按 8 位十六进制
 *          原样打印编码值，最后各补一个换行。
 *          本函数是 pinconf 各 dump 路径共用的输出单元，被
 *          `pinconf_show_map()`、`pinconf_show_setting()` 与
 *          `pinconf_dbg_config_print()` 三处复用，自身不取任何锁。
 *
 * @param[in] s           seq_file 输出目标
 * @param[in] pctldev     配置所属的 pin controller，允许为空指针
 * @param[in] configs     配置编码数组
 * @param[in] num_configs 配置数组的元素个数
 *
 * @note 循环变量 `i` 是有符号 int，却与无符号的 `num_configs` 直接比较；
 *       回退分支用长整型格式打印 64 位编码。属代码现状，本批仅登记不改。
 */
static void pinconf_show_config(struct seq_file *s, pinctrl_device_t *pctldev, uint64_t *configs, unsigned num_configs)
{
    const struct pinconf_ops *confops;
    int                       i;

    if (pctldev) {
        confops = pctldev->desc->confops;
    } else {
        confops = NULL;
    }

    for (i = 0; i < num_configs; i++) {
        seq_puts(s, "config ");

        if (confops && confops->pin_config_config_dbg_show) {
            confops->pin_config_config_dbg_show(pctldev, s, configs[i]);
        } else {
            seq_printf(s, "%08lx", configs[i]);
        }

        seq_putc(s, '\n');
    }
}

/**
 * @brief 在 debugfs 里输出一条 CONFIGS 映射条目的内容
 *
 * @details 先用 `get_pinctrl_dev_from_devname()` 按 `ctrl_dev_name` 找到负责该
 *          条目的 pin controller（只用于取 `confops`，查不到也不报错）；
 *          再按 `map->type` 打印对象前缀——`PIN_MAP_TYPE_CONFIGS_PIN` 打
 *          "pin "，`PIN_MAP_TYPE_CONFIGS_GROUP` 打 "group "，其他类型不加前缀；
 *          紧接着单独一行输出对象名（此处直接打印字符串形式的名，不做名字到
 *          编号的翻译）；最后调用 `pinconf_show_config()` 输出该条目的全部
 *          配置编码。由 `core.c` 的 `pinctrl_maps_show()` 在遍历映射表时对
 *          CONFIGS 条目调用。
 *
 * @param[in] s   seq_file 输出目标
 * @param[in] map 待输出的映射条目
 */
void pinconf_show_map(struct seq_file *s, const struct pinctrl_map *map)
{
    pinctrl_device_t *pctldev;

    pctldev = get_pinctrl_dev_from_devname(map->ctrl_dev_name);

    switch (map->type) {
        case PIN_MAP_TYPE_CONFIGS_PIN:
            seq_puts(s, "pin ");
            break;

        case PIN_MAP_TYPE_CONFIGS_GROUP:
            seq_puts(s, "group ");
            break;

        default:
            break;
    }

    seq_printf(s, "%s\n", map->data.configs.group_or_pin);

    pinconf_show_config(s, pctldev, map->data.configs.configs, map->data.configs.num_configs);
}

/**
 * @brief 在 debugfs 里输出一个已生效配置设置项的内容
 *
 * @details 与 `pinconf_show_map()` 的差别在于这里打印的是**编号**而不是名字，
 *          因为设置项已由 `pinconf_map_to_setting()` 翻译过：
 *          `PIN_MAP_TYPE_CONFIGS_PIN` 分支用 `pin_desc_get()` 取引脚描述符，
 *          输出 "pin 名字 (编号)"；`PIN_MAP_TYPE_CONFIGS_GROUP` 分支用
 *          `pctlops->get_group_name()` 把分组序号换回名字，输出
 *          "group 名字 (序号)"；其他类型只跳过前缀输出。
 *          之后同样交给 `pinconf_show_config()` 打印配置数组，
 *          并保留上游的 FIXME：真正应该 dump 的是控制器读回的当前硬件值，
 *          而这里输出的仍是映射表里请求的配置。
 *          由 `core.c` 的 `pinctrl_show()` 在遍历各状态设置项时调用，
 *          调用路径不持 `pctldev->mutex`。
 *
 * @param[in] s       seq_file 输出目标
 * @param[in] setting 待输出的配置设置项
 *
 * @note 引脚分支解引用 `pin_desc_get()` 的返回值前没有判空，而该接口在引脚
 *       不存在时确实会返回空指针；分组分支同样直接使用 `desc->pctlops`。
 *       属代码现状，本批仅登记不改。
 */
void pinconf_show_setting(struct seq_file *s, const struct pinctrl_setting *setting)
{
    pinctrl_device_t         *pctldev = setting->pctldev;
    const struct pinctrl_ops *pctlops = pctldev->desc->pctlops;
    struct pin_desc          *desc;

    switch (setting->type) {
        case PIN_MAP_TYPE_CONFIGS_PIN:
            desc = pin_desc_get(setting->pctldev, setting->data.configs.group_or_pin);
            seq_printf(s, "pin %s (%d)", desc->name, setting->data.configs.group_or_pin);
            break;

        case PIN_MAP_TYPE_CONFIGS_GROUP:
            seq_printf(s, "group %s (%d)", pctlops->get_group_name(pctldev, setting->data.configs.group_or_pin), setting->data.configs.group_or_pin);
            break;

        default:
            break;
    }

    /*
     * FIXME: We should really get the pin controller to dump the config
     * values, so they can be decoded to something meaningful.
     */
    pinconf_show_config(s, pctldev, setting->data.configs.configs, setting->data.configs.num_configs);
}

/**
 * @brief dump 单个引脚当前的配置：通用配置文本加驱动自定义文本
 *
 * @details 两段输出接在同一行后面。先调 `pinconf_generic_dump_pins()` 走
 *          generic pin config 的 dump——`gname` 传空指针即表示按引脚而不是
 *          按分组查询，`pin` 给出引脚编号；驱动没有启用通用接口时该调用在
 *          被调方内部直接返回，故对非通用控制器是无操作。随后若驱动实现了
 *          `pin_config_dbg_show`，再追加一段驱动自定义的每引脚说明。
 *          本函数只在 debugfs 的 `pinconf-pins` 节点遍历引脚时被调用，
 *          调用方 `pinconf_pins_show()` 已持有 `pctldev->mutex`。
 *
 * @param[in] pctldev 目标 pin controller 设备
 * @param[in] s       seq_file 输出目标
 * @param[in] pin     被 dump 的引脚编号
 */
static void pinconf_dump_pin(pinctrl_device_t *pctldev, struct seq_file *s, int pin)
{
    const struct pinconf_ops *ops = pctldev->desc->confops;

    /* no-op when not using generic pin config */
    pinconf_generic_dump_pins(pctldev, s, NULL, pin);

    if (ops && ops->pin_config_dbg_show) {
        ops->pin_config_dbg_show(pctldev, s, pin);
    }
}

/**
 * @brief 生成 debugfs 只读节点 pinconf-pins 的内容：逐引脚 dump 配置
 *
 * @details 先输出两行表头，说明每行格式是"引脚编号 (引脚名): 配置列表"；
 *          随后取 `pctldev->mutex`，遍历描述符里的全部引脚——引脚编号取自
 *          `desc->pins[i].number`，引脚名经 `pin_desc_get()` 查引脚描述符基数树，
 *          查不到就跳过该引脚继续下一个；能查到的打印
 *          "pin 编号 (名字): "，再由 `pinconf_dump_pin()` 追加通用配置与驱动
 *          自定义文本，最后补一个换行。遍历完成后释放锁。
 *          本函数是 `single_open()` 注册的 show 回调，`pctldev` 来自
 *          `s->private`，即 `pinconf_init_device_debugfs()` 创建节点时传入的
 *          设备指针；单个引脚 dump 失败不会改变返回值。
 *
 * @param[in] s    seq_file 输出目标，其 private 字段是本节点对应的 pin controller
 * @param[in] what 单序列迭代机制传入的位置游标，本函数不使用
 * @return 恒返回 0
 *
 * @note 形参 `what` 未被使用；循环内 `i`、`pin` 均声明为无符号却用 `%d`
 *       打印。属代码现状，本批仅登记不改。
 */
static int pinconf_pins_show(struct seq_file *s, void *what)
{
    pinctrl_device_t *pctldev = s->private;
    unsigned          i, pin;

    seq_puts(s, "Pin config settings per pin\n");
    seq_puts(s, "Format: pin (name): configs\n");

    mutex_lock(&pctldev->mutex);

    /* The pin number can be retrived from the pin controller descriptor */
    for (i = 0; i < pctldev->desc->npins; i++) {
        struct pin_desc *desc;

        pin  = pctldev->desc->pins[i].number;
        desc = pin_desc_get(pctldev, pin);

        /* Skip if we cannot search the pin */
        if (!desc) {
            continue;
        }

        seq_printf(s, "pin %d (%s): ", pin, desc->name);

        pinconf_dump_pin(pctldev, s, pin);
        seq_putc(s, '\n');
    }

    mutex_unlock(&pctldev->mutex);

    return 0;
}

/**
 * @brief dump 一个 pin 分组当前的配置：通用配置文本加驱动自定义文本
 *
 * @details 与 `pinconf_dump_pin()` 对称，只是查询对象换成分组：
 *          `pinconf_generic_dump_pins()` 的 `gname` 传入分组名、`pin` 传 0，
 *          被调方因此走 `pin_config_group_get()` 这条按名字查询的路径；
 *          通用接口未启用时该调用是无操作。随后若驱动实现了
 *          `pin_config_group_dbg_show`，再追加一段以分组序号为参数的
 *          驱动自定义文本。
 *          注意本函数的调用方 `pinconf_groups_show()` 并不持锁。
 *
 * @param[in] pctldev  目标 pin controller 设备
 * @param[in] s        seq_file 输出目标
 * @param[in] selector 分组序号
 * @param[in] gname    分组名，由调用方先从 `get_group_name()` 取得后复用
 */
static void pinconf_dump_group(pinctrl_device_t *pctldev, struct seq_file *s, unsigned selector, const char *gname)
{
    const struct pinconf_ops *ops = pctldev->desc->confops;

    /* no-op when not using generic pin config */
    pinconf_generic_dump_pins(pctldev, s, gname, 0);

    if (ops && ops->pin_config_group_dbg_show) {
        ops->pin_config_group_dbg_show(pctldev, s, selector);
    }
}

/**
 * @brief 生成 debugfs 只读节点 pinconf-groups 的内容：逐分组 dump 配置
 *
 * @details 先用 `pctlops->get_groups_count()` 取分组总数，输出两行表头，
 *          再从序号 0 开始逐个递增遍历：每个分组先经 `get_group_name()`
 *          拿到名字，打印"序号 (名字): "，随后由 `pinconf_dump_group()`
 *          追加通用配置文本与驱动自定义文本，最后补一个换行。
 *          分组总数为 0 时循环体一次也不执行，只留下表头。
 *          与逐引脚版本不同，本函数**不取** `pctldev->mutex`，
 *          dump 期间分组表与硬件配置可能正被其他路径修改。
 *
 * @param[in] s    seq_file 输出目标，其 private 字段是本节点对应的 pin controller
 * @param[in] what 单序列迭代机制传入的位置游标，本函数不使用
 * @return 恒返回 0
 *
 * @note 形参 `what` 未被使用；本函数与 `pinconf_pins_show()` 的加锁策略不一致，
 *       读分组配置时未持 `pctldev->mutex`。属代码现状，本批仅登记不改。
 */
static int pinconf_groups_show(struct seq_file *s, void *what)
{
    pinctrl_device_t         *pctldev  = s->private;
    const struct pinctrl_ops *pctlops  = pctldev->desc->pctlops;
    unsigned                  ngroups  = pctlops->get_groups_count(pctldev);
    unsigned                  selector = 0;

    seq_puts(s, "Pin config settings per pin group\n");
    seq_puts(s, "Format: group (name): configs\n");

    while (selector < ngroups) {
        const char *gname = pctlops->get_group_name(pctldev, selector);

        seq_printf(s, "%u (%s): ", selector, gname);
        pinconf_dump_group(pctldev, s, selector, gname);
        seq_putc(s, '\n');
        selector++;
    }

    return 0;
}

/**
 * @brief pinconf-pins 节点的 open 回调：绑定逐引脚展示函数
 *
 * @details 调 `single_open()` 把本文件的 `pinconf_pins_show()` 登记为 seq_file
 *          的展示函数，并把 inode 的 `i_private` 原样传下去——该字段是
 *          `pinconf_init_device_debugfs()` 用 `debugfs_create_file()` 建节点时
 *          存入的 pin controller 指针，读取节点时即从 `s->private` 取回。
 *
 * @param[in] inode 被打开的 debugfs 节点 inode
 * @param[in] file  打开后的文件句柄，由 `single_open()` 填充其 private
 * @return 成功返回 0；`single_open()` 分配 seq_file 失败时返回其负错误码
 */
static int pinconf_pins_open(struct inode *inode, struct file *file)
{
    return single_open(file, pinconf_pins_show, inode->i_private);
}

/**
 * @brief pinconf-groups 节点的 open 回调：绑定逐分组展示函数
 *
 * @details 与 `pinconf_pins_open()` 完全同构，只是展示函数换成
 *          `pinconf_groups_show()`，`i_private` 里带的仍是本设备对应的
 *          pin controller 指针。
 *
 * @param[in] inode 被打开的 debugfs 节点 inode
 * @param[in] file  打开后的文件句柄，由 `single_open()` 填充其 private
 * @return 成功返回 0；`single_open()` 分配 seq_file 失败时返回其负错误码
 */
static int pinconf_groups_open(struct inode *inode, struct file *file)
{
    return single_open(file, pinconf_groups_show, inode->i_private);
}

/** @brief pinconf-pins 节点的文件操作表：只读，逐引脚 dump 当前配置 */
static const struct file_operations pinconf_pins_ops = {
    .open    = pinconf_pins_open,   /**< 绑定 `pinconf_pins_show()` */
    .read    = seq_read,            /**< 由 seq_file 通用读流程分页输出 */
    .llseek  = seq_lseek,           /**< seq_file 通用定位 */
    .release = single_release,      /**< 释放 `single_open()` 分配的 seq_file */
};

/** @brief pinconf-groups 节点的文件操作表：只读，逐分组 dump 当前配置 */
static const struct file_operations pinconf_groups_ops = {
    .open    = pinconf_groups_open, /**< 绑定 `pinconf_groups_show()` */
    .read    = seq_read,            /**< 由 seq_file 通用读流程分页输出 */
    .llseek  = seq_lseek,           /**< seq_file 通用定位 */
    .release = single_release,      /**< 释放 `single_open()` 分配的 seq_file */
};

/** @brief pinconf-config 节点各文本字段（设备名、状态名、引脚名、配置串）的
 *         最大字符数，不含结束符 */
#define MAX_NAME_LEN 15

/**
 * @brief pinconf-config 调试节点的读写上下文
 *
 * @details 成员含义：
 *          - map_type：本次写入指定的映射类型，决定改引脚配置还是分组配置
 *          - dev_name：目标设备名，与映射条目的 dev_name 逐字比较
 *          - state_name：目标状态名，与映射条目的 name 逐字比较
 *          - pin_name：目标引脚或分组名，与条目的 group_or_pin 逐字比较
 */
struct dbg_cfg {
    enum pinctrl_map_type map_type;             /**< 待匹配的映射类型 */
    char                  dev_name[MAX_NAME_LEN + 1]; /**< 待匹配的设备名 */
    char                  state_name[MAX_NAME_LEN + 1]; /**< 待匹配的状态名 */
    char                  pin_name[MAX_NAME_LEN + 1]; /**< 待匹配的引脚或分组名 */
};

/**
 * @brief pinconf-config 节点的最后一次写入上下文，全局唯一实例
 *
 * @details 保留成全局变量的目的是让写入与读取共用同一组筛选条件：
 *          写路径把解析出来的映射类型、设备名、状态名、引脚名存进本结构，
 *          读路径再按完全相同的四个字段回查映射表，从而在写完 pinconf-config
 *          之后立刻读出同一份配置、检查配置是否与预期一致。
 *
 * @note 两条路径对字段的读写只被 `pinctrl_maps_mutex` 部分覆盖——写路径是在
 *       加锁之前填充字段的，因此本结构自身没有并发保护。
 *       属代码现状，本批仅登记不改。
 */
static struct dbg_cfg pinconf_dbg_conf;

/**
 * @brief 生成 pinconf-config 节点的读内容：回显最后一次写入所命中条目的配置
 *
 * @details 取 `pinctrl_maps_mutex` 后用 `for_each_maps()` 遍历全局映射表，
 *          按固定顺序做四道筛选：映射类型必须与 `dbg->map_type` 相同、
 *          条目的 dev_name 与 `dbg->dev_name` 相同、条目的 name（状态名）与
 *          `dbg->state_name` 相同，最后比较条目的 group_or_pin 与
 *          `dbg->pin_name`，相等即认定找到目标并跳出循环。
 *          没找到时输出 "No config found for dev/state/pin, expected:" 以及
 *          三个搜索条件，并提示改用 "modify config_pin ..." 的写格式；
 *          找到时按条目的 ctrl_dev_name 取回 pin controller，打印一行归属说明，
 *          再交给 `pinconf_show_config()` 输出该条目的全部配置编码。
 *          两条路径都从 `exit` 标签释放锁后返回 0——查不到只体现为输出文本，
 *          不作为错误返回。
 *
 * @param[in] s 单序列输出的 seq_file 目标
 * @param[in] d 单序列迭代机制传入的位置游标，本函数不使用
 * @return 恒返回 0
 *
 * @note 形参 `d` 未被使用；命中条目后 `get_pinctrl_dev_from_devname()` 的返回值
 *       未判空便传给 `pinconf_show_config()`，空指针的情况由后者内部处理。
 *       属代码现状，本批仅登记不改。
 */
static int pinconf_dbg_config_print(struct seq_file *s, void *d)
{
    struct pinctrl_maps      *maps_node;
    const struct pinctrl_map *map;
    const struct pinctrl_map *found = NULL;
    pinctrl_device_t         *pctldev;
    struct dbg_cfg           *dbg = &pinconf_dbg_conf;
    int                       i;

    mutex_lock(&pinctrl_maps_mutex);

    /* Parse the pinctrl map and look for the elected pin/state */
    for_each_maps(maps_node, i, map)
    {
        if (map->type != dbg->map_type) {
            continue;
        }

        if (strcmp(map->dev_name, dbg->dev_name)) {
            continue;
        }

        if (strcmp(map->name, dbg->state_name)) {
            continue;
        }

        if (!strcmp(map->data.configs.group_or_pin, dbg->pin_name)) {
            /* We found the right pin */
            found = map;
            break;
        }
    }

    if (!found) {
        seq_printf(s, "No config found for dev/state/pin, expected:\n");
        seq_printf(s, "Searched dev:%s\n", dbg->dev_name);
        seq_printf(s, "Searched state:%s\n", dbg->state_name);
        seq_printf(s, "Searched pin:%s\n", dbg->pin_name);
        seq_printf(
            s, "Use: modify config_pin <devname> "
               "<state> <pinname> <value>\n");
        goto exit;
    }

    pctldev = get_pinctrl_dev_from_devname(found->ctrl_dev_name);
    seq_printf(s, "Dev %s has config of %s in state %s:\n", dbg->dev_name, dbg->pin_name, dbg->state_name);
    pinconf_show_config(s, pctldev, found->data.configs.configs, found->data.configs.num_configs);

exit:
    mutex_unlock(&pinctrl_maps_mutex);

    return 0;
}

/**
 * @brief 处理 pinconf-config 节点的写请求，改写命中的映射条目配置
 *
 * @details 命令串是以空格分隔的六个字段：固定串 modify、配置类型、设备名、
 *          状态名、引脚或分组名、新配置值。整体流程分三段：
 *          一、取回并解析用户串：先用 `min()` 把长度截到缓冲区上限再做
 *             `copy_from_user()`，拷贝失败返回 `-EFAULT`，随后手工补上结束符；
 *             接着依次 `strsep()` 取出六个字段，每段都先判空再校验——
 *             首段必须逐字等于 modify；第二段只接受 config_pin 与 config_group，
 *             据此设置 `dbg->map_type`，其他值返回 `-EINVAL`；设备名、状态名、
 *             引脚名三段各自要求长度小于 `MAX_NAME_LEN`，通过后用
 *             `strncpy()` 存进全局 `pinconf_dbg_conf`；最后一段新配置值同样
 *             做长度校验，但只存进局部缓冲 `config`。这一段不持任何锁。
 *          二、查表：取 `pinctrl_maps_mutex` 后用 `for_each_maps()` 遍历映射表，
 *             依次比较 dev_name、`dbg->map_type`、状态名，最后比较
 *             group_or_pin，全部相等即认定命中并跳出；一条都没命中时把
 *             `-EINVAL` 赋给 `count` 再跳到 `exit`。
 *          三、改写：按命中条目的 ctrl_dev_name 取回 pin controller 并取其
 *             `confops`（设备为空则表指针保持为空），只有驱动实现了
 *             `pin_config_dbg_parse_modify` 才逐项调用它，把 `config` 文本
 *             解析后写回该条目的配置数组；驱动未实现该回调时静默跳过、
 *             仍按成功返回。最后经 `exit` 释放锁并返回 `count`。
 *
 * @param[in]     file     被写入的 debugfs 文件句柄，本函数不使用
 * @param[in]     user_buf 用户空间命令串的首地址
 * @param[in,out] count    用户串长度，成功时即为已处理字节数，失败时被改写为
 *                         错误码后返回
 * @param[in,out] ppos     文件读写位置，本函数不使用
 * @return 成功返回写入的字节数（即入参 `count`）；`copy_from_user()` 失败返回
 *         `-EFAULT`；命令格式、字段长度或配置类型不合法返回 `-EINVAL`；
 *         映射表中没有匹配条目时返回代表 `-EINVAL` 的值
 *
 * @note 形参 `file` 与 `ppos` 未被使用；`count` 是无符号 `size_t`，未命中条目时
 *       把负错误码赋给它再按 `ssize_t` 返回；解析字段在锁区之外、查表改写在
 *       锁区之内，两次并发写入之间没有互斥；改写经由
 *       `const struct pinctrl_map_configs` 指针取到配置数组地址后交给会写入
 *       内容的回调，动的是全局映射表里条目的配置数组，此后所有基于该条目的
 *       状态切换都会用到新值。属代码现状，本批仅登记不改。
 */
static ssize_t pinconf_dbg_config_write(struct file *file, const char __user *user_buf, size_t count, loff_t *ppos)
{
    struct pinctrl_maps              *maps_node;
    const struct pinctrl_map         *map;
    const struct pinctrl_map         *found = NULL;
    pinctrl_device_t                 *pctldev;
    const struct pinconf_ops         *confops = NULL;
    struct dbg_cfg                   *dbg     = &pinconf_dbg_conf;
    const struct pinctrl_map_configs *configs;
    char                              config[MAX_NAME_LEN + 1];
    char                              buf[128];
    char                             *b = &buf[0];
    int                               buf_size;
    char                             *token;
    int                               i;

    /* Get userspace string and assure termination */
    buf_size = min(count, sizeof(buf) - 1);

    if (copy_from_user(buf, user_buf, buf_size)) {
        return -EFAULT;
    }

    buf[buf_size] = 0;

    /*
     * need to parse entry and extract parameters:
     * modify configs_pin devicename state pinname newvalue
     */

    /* Get arg: 'modify' */
    token         = strsep(&b, " ");

    if (!token) {
        return -EINVAL;
    }

    if (strcmp(token, "modify")) {
        return -EINVAL;
    }

    /*
     * Get arg type: "config_pin" and "config_group"
     *                types are supported so far
     */
    token = strsep(&b, " ");

    if (!token) {
        return -EINVAL;
    }

    if (!strcmp(token, "config_pin")) {
        dbg->map_type = PIN_MAP_TYPE_CONFIGS_PIN;
    } else if (!strcmp(token, "config_group")) {
        dbg->map_type = PIN_MAP_TYPE_CONFIGS_GROUP;
    } else {
        return -EINVAL;
    }

    /* get arg 'device_name' */
    token = strsep(&b, " ");

    if (!token) {
        return -EINVAL;
    }

    if (strlen(token) >= MAX_NAME_LEN) {
        return -EINVAL;
    }

    strncpy(dbg->dev_name, token, MAX_NAME_LEN);

    /* get arg 'state_name' */
    token = strsep(&b, " ");

    if (!token) {
        return -EINVAL;
    }

    if (strlen(token) >= MAX_NAME_LEN) {
        return -EINVAL;
    }

    strncpy(dbg->state_name, token, MAX_NAME_LEN);

    /* get arg 'pin_name' */
    token = strsep(&b, " ");

    if (!token) {
        return -EINVAL;
    }

    if (strlen(token) >= MAX_NAME_LEN) {
        return -EINVAL;
    }

    strncpy(dbg->pin_name, token, MAX_NAME_LEN);

    /* get new_value of config' */
    token = strsep(&b, " ");

    if (!token) {
        return -EINVAL;
    }

    if (strlen(token) >= MAX_NAME_LEN) {
        return -EINVAL;
    }

    strncpy(config, token, MAX_NAME_LEN);

    mutex_lock(&pinctrl_maps_mutex);

    /* Parse the pinctrl map and look for the selected dev/state/pin */
    for_each_maps(maps_node, i, map)
    {
        if (strcmp(map->dev_name, dbg->dev_name)) {
            continue;
        }

        if (map->type != dbg->map_type) {
            continue;
        }

        if (strcmp(map->name, dbg->state_name)) {
            continue;
        }

        /*  we found the right pin / state, so overwrite config */
        if (!strcmp(map->data.configs.group_or_pin, dbg->pin_name)) {
            found = map;
            break;
        }
    }

    if (!found) {
        count = -EINVAL;
        goto exit;
    }

    pctldev = get_pinctrl_dev_from_devname(found->ctrl_dev_name);

    if (pctldev) {
        confops = pctldev->desc->confops;
    }

    if (confops && confops->pin_config_dbg_parse_modify) {
        configs = &found->data.configs;

        for (i = 0; i < configs->num_configs; i++) {
            confops->pin_config_dbg_parse_modify(pctldev, config, &configs->configs[i]);
        }
    }

exit:
    mutex_unlock(&pinctrl_maps_mutex);

    return count;
}

/**
 * @brief pinconf-config 节点的 open 回调：绑定配置回显函数
 *
 * @details 用 `single_open()` 把展示函数设为 `pinconf_dbg_config_print()`，
 *          `i_private` 里带的仍是建节点时传入的 pin controller 指针；
 *          写请求则由同一张文件操作表里的 `pinconf_dbg_config_write()` 处理。
 *
 * @param[in] inode 被打开的 debugfs 节点 inode
 * @param[in] file  打开后的文件句柄，由 `single_open()` 填充其 private
 * @return 成功返回 0；`single_open()` 分配 seq_file 失败时返回其负错误码
 */
static int pinconf_dbg_config_open(struct inode *inode, struct file *file)
{
    return single_open(file, pinconf_dbg_config_print, inode->i_private);
}

/** @brief pinconf-config 节点的文件操作表：可读回最后写入的配置，也可写入修改命令 */
static const struct file_operations pinconf_dbg_pinconfig_fops = {
    .open    = pinconf_dbg_config_open,   /**< 绑定配置回显函数 */
    .write   = pinconf_dbg_config_write,  /**< 解析并执行 modify 写命令 */
    .read    = seq_read,                  /**< 由 seq_file 通用读流程分页输出 */
    .llseek  = seq_lseek,                 /**< seq_file 通用定位 */
    .release = single_release,            /**< 释放 `single_open()` 分配的 seq_file */
    .owner   = THIS_MODULE,               /**< 模块归属，防止使用时模块被卸载 */
};

/**
 * @brief 在本设备的 debugfs 目录下创建三个 pinconf 调试节点
 *
 * @details 由 `core.c` 的 `pinctrl_init_device_debugfs()` 在设备调试目录建好后
 *          调用，三个节点都挂在 `devroot` 下、都把 `pctldev` 存进 inode 的
 *          private 字段供 open 回调取回：
 *          `pinconf-pins` 与 `pinconf-groups` 是只读节点（权限
 *          `S_IFREG | S_IRUGO`），分别按引脚、按分组 dump 当前配置；
 *          `pinconf-config` 额外允许属主与属组写（`S_IRUGO | S_IWUSR | S_IWGRP`），
 *          用于下发 modify 命令改写映射条目里的配置。
 *          `debugfs_create_file()` 的返回值在本文件中一律不检查，
 *          debugfs 未启用或创建失败时后续读写自然失败。
 *
 * @param[in] devroot 本设备在 debugfs 下的目录 dentry
 * @param[in] pctldev 该目录对应的 pin controller 设备
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void pinconf_init_device_debugfs(struct dentry *devroot, pinctrl_device_t *pctldev)
{
    debugfs_create_file("pinconf-pins", S_IFREG | S_IRUGO, devroot, pctldev, &pinconf_pins_ops);
    debugfs_create_file("pinconf-groups", S_IFREG | S_IRUGO, devroot, pctldev, &pinconf_groups_ops);
    debugfs_create_file("pinconf-config", (S_IRUGO | S_IWUSR | S_IWGRP), devroot, pctldev, &pinconf_dbg_pinconfig_fops);
}

#endif
