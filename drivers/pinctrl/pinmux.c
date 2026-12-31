/**
 * @file drivers/pinctrl/pinmux.c
 * @brief 中文简要说明
 */
/*
 * Core driver for the pin muxing portions of the pin control subsystem
 *
 * Copyright (C) 2011-2012 ST-Ericsson SA
 * Written on behalf of Linaro for ST-Ericsson
 * Based on bits of regulator core, gpio core and clk core
 *
 * Author: Linus Walleij <linus.walleij@linaro.org>
 *
 * Copyright (C) 2012 NVIDIA CORPORATION. All rights reserved.
 *
 * License terms: GNU General Public License (GPL) version 2
 */
/**
 * @file pinmux.c
 * @author Linus Walleij (linus.walleij@linaro.org)
 * @brief pinctrl 子系统引脚复用（pinmux）部分的核心驱动
 *
 * @details 本文件是 Linux drivers/pinctrl/pinmux.c 的改编副本（上游作者
 *          Linus Walleij，改编自 regulator、gpio、clk 三个核心的部分代码），
 *          承担 pinctrl 分层里 pinmux 层的职责：
 *          - 回调校验：pinmux_check_ops() 检查驱动的 struct pinmux_ops 是否
 *            提供四个必备回调，并逐一确认函数命名齐备；
 *          - 映射表条目校验：pinmux_validate_map() 检查 MUX 类条目的函数名；
 *          - 引脚按 GPIO 用途的申请与释放：pin_request()/pin_free() 维护
 *            pin_desc 的 mux_usecount、mux_owner、gpio_owner 记账与模块引用
 *            计数，pinmux_request_gpio()/pinmux_free_gpio() 与
 *            pinmux_gpio_direction() 是其对 gpiolib 的出口；
 *          - 映射展开：pinmux_func_name_to_selector()/pinmux_map_to_setting()
 *            把一条 MUX_GROUP 映射翻译成 func/group 序号组成的设置项；
 *          - 设置项生效与失效：pinmux_enable_setting()/
 *            pinmux_disable_setting()/pinmux_free_setting() 按组占用引脚、
 *            回填 desc->mux_setting 并调用驱动的 set_mux；
 *          - debugfs 展示：pinmux_functions_show()/pinmux_pins_show()/
 *            pinmux_show_map()/pinmux_show_setting()/
 *            pinmux_init_device_debugfs()（受 CONFIG_DEBUG_FS 控制）；
 *          - generic 功能表增删查改：pinmux_generic_get_function_count()、
 *            pinmux_generic_get_function_name()、
 *            pinmux_generic_get_function_groups()、
 *            pinmux_generic_get_function()、pinmux_generic_add_function()、
 *            pinmux_generic_remove_function()、
 *            pinmux_generic_free_functions()（受
 *            CONFIG_GENERIC_PINMUX_FUNCTIONS 控制），以基数树
 *            pctldev->pin_function_tree 存放 struct function_desc。
 *          与 core.c 的关系：本文件全部对外入口都由 core.c 在持有
 *          pctldev->mutex 时调用（注册校验、映射表装载、状态选择、
 *          GPIO 申请释放与 unregister 清理），只有 debugfs 的 show 回调
 *          在函数内部自行加解锁；本文件不反向调用 core.c 之外的逻辑，
 *          仅使用 pinctrl_get_group_selector() 与 pin_desc_get()。
 *          内部原型与降级空桩见 drivers/pinctrl/pinmux.h；驱动侧实现的
 *          struct pinmux_ops 与 struct function_desc 定义见
 *          include/drv/pinctrl/pinmux.h（即本文件末尾的尖括号 pinmux.h）。
 */
#define pr_fmt(fmt) "pinmux core: " fmt

#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinmux.h>
#include <linux/radix-tree.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include "core.h"

#include <pinmux.h>

/**
 * @brief 校验 pin controller 的 pinmux 回调是否齐备且函数命名完整
 *
 * @details 分两步：先看 desc->pmxops 是否存在，并要求 get_functions_count、
 *          get_function_name、get_function_groups、set_mux 四个必备回调全部
 *          提供，缺一即报 dev_err 返回 -EINVAL；随后从序号 0 走到
 *          nfuncs-1，逐个调用 get_function_name 取函数名，任一函数无名
 *          同样报 -EINVAL。由 core.c 注册流程的 pinctrl_init_controller() 调用，
 *          此时设备尚未发布给映射表消费者，函数本身不加 pctldev->mutex。
 *
 * @param[in] pctldev 待校验的 pin controller 设备，其 desc->pmxops 提供回调表
 *
 * @return 校验通过返回 0；必备回调缺失或某函数无名字时返回 -EINVAL
 */
int pinmux_check_ops(pinctrl_device_t *pctldev)
{
    const struct pinmux_ops *ops = pctldev->desc->pmxops;
    unsigned                 nfuncs;
    unsigned                 selector = 0;

    /* Check that we implement required operations */
    if (!ops || !ops->get_functions_count || !ops->get_function_name || !ops->get_function_groups || !ops->set_mux) {
        dev_err(pctldev->dev, "pinmux ops lacks necessary functions\n");
        return -EINVAL;
    }

    /* Check that all functions registered have names */
    nfuncs = ops->get_functions_count(pctldev);

    while (selector < nfuncs) {
        const char *fname = ops->get_function_name(pctldev, selector);

        if (!fname) {
            dev_err(pctldev->dev, "pinmux ops has no name for function%u\n", selector);
            return -EINVAL;
        }

        selector++;
    }

    return 0;
}

/**
 * @brief 校验映射表第 i 项 MUX 条目是否携带函数名
 *
 * @details MUX_GROUP 型映射条目的唯一强制字段是 data.mux.function；
 *          data.mux.group 允许为空，留空时由 pinmux_map_to_setting() 退化为
 *          取该函数的第一个分组。函数缺失时以 pr_err 打印条目名与下标。
 *          调用方是 core.c 的 pinctrl_register_map() 装载流程，
 *          它已按条目类型筛过，本函数不再复核类型。
 *
 * @param[in] map 映射表数组首地址
 * @param[in] i   待校验条目的下标（仅用于错误打印定位）
 *
 * @return 条目带函数名返回 0；函数名为空返回 -EINVAL
 */
int pinmux_validate_map(const struct pinctrl_map *map, int i)
{
    if (!map->data.mux.function) {
        pr_err("failed to register map %s (%d): no function given\n", map->name, i);
        return -EINVAL;
    }

    return 0;
}

/**
 * @brief 申请单个引脚归入 mux 管辖（GPIO 用途申请时登记 GPIO 占有者）
 *
 * @details 引脚占用记账的核心，流程：
 *          1. pin_desc_get() 取描述符，引脚未注册则跳 out 返回 -EINVAL；
 *          2. 占有者冲突检查——非 GPIO 申请或驱动为 strict 模式时，
 *          mux_usecount 已非零且 mux_owner 与本次 owner 不同则拒绝；
 *          GPIO 申请或 strict 模式时，gpio_owner 非空也拒绝，均返回 -EINVAL；
 *          3. GPIO 申请把 owner 写入 gpio_owner；mux 申请先递增
 *          mux_usecount，计数超过 1 说明同一 owner 已在用，直接返回 0
 *          （不再加模块引用、不再跑驱动回调），首次占用才把 mux_owner 置为 owner；
 *          4. try_module_get() 给驱动模块加一处引用，失败置 status 后跳
 *          out_free_pin；
 *          5. GPIO 申请且驱动提供 gpio_request_enable 时调用它，否则退用
 *          ops->request，两者都没有则视为默认申请成功；
 *          6. 回调失败时 module_put() 归还模块引用，out_free_pin 段把第 3 步
 *          写入的占有信息清除（gpio_owner 置空，或 mux_usecount 减回、
 *          归零时清 mux_owner），out 段统一打印错误。
 *          调用前提：pinmux_request_gpio() 与 pinmux_enable_setting() 均在
 *          core.c 持 pctldev->mutex 后进入，本函数自身不加锁。
 *
 * @param[in] pctldev    拥有该引脚的 pin controller 设备
 * @param[in] pin        引脚在本控制器编号空间中的编号
 * @param[in] owner      占有者名称串：GPIO 路径为动态拼出的「范围名:GPIO 号」，mux 路径为申请设备名
 * @param[in] gpio_range 非空表示按 GPIO 用途申请并给出所属范围；为空表示纯 mux 申请
 *
 * @return 申请成功返回 0（含同 owner 重复占用的快捷路径）；引脚未注册、被他人占有、模块引用失败或驱动回调失败返回 -EINVAL
 */
static int pin_request(pinctrl_device_t *pctldev, int pin, const char *owner, struct pinctrl_gpio_range *gpio_range)
{
    struct pin_desc         *desc;
    const struct pinmux_ops *ops    = pctldev->desc->pmxops;
    int                      status = -EINVAL;

    desc                            = pin_desc_get(pctldev, pin);

    if (desc == NULL) {
        dev_err(pctldev->dev, "pin %d is not registered so it cannot be requested\n", pin);
        goto out;
    }

    dev_dbg(pctldev->dev, "request pin %d (%s) for %s\n", pin, desc->name, owner);

    if ((!gpio_range || ops->strict) && desc->mux_usecount && strcmp(desc->mux_owner, owner)) {
        dev_err(pctldev->dev, "pin %s already requested by %s; cannot claim for %s\n", desc->name, desc->mux_owner, owner);
        goto out;
    }

    if ((gpio_range || ops->strict) && desc->gpio_owner) {
        dev_err(pctldev->dev, "pin %s already requested by %s; cannot claim for %s\n", desc->name, desc->gpio_owner, owner);
        goto out;
    }

    if (gpio_range) {
        desc->gpio_owner = owner;
    } else {
        desc->mux_usecount++;

        if (desc->mux_usecount > 1) {
            return 0;
        }

        desc->mux_owner = owner;
    }

    /* Let each pin increase references to this module */
    if (!try_module_get(pctldev->owner)) {
        dev_err(pctldev->dev, "could not increase module refcount for pin %d\n", pin);
        status = -EINVAL;
        goto out_free_pin;
    }

    /*
     * If there is no kind of request function for the pin we just assume
     * we got it by default and proceed.
     */
    if (gpio_range && ops->gpio_request_enable) {
        /* This requests and enables a single GPIO pin */
        status = ops->gpio_request_enable(pctldev, gpio_range, pin);
    } else if (ops->request) {
        status = ops->request(pctldev, pin);
    } else {
        status = 0;
    }

    if (status) {
        dev_err(pctldev->dev, "request() failed for pin %d\n", pin);
        module_put(pctldev->owner);
    }

out_free_pin:

    if (status) {
        if (gpio_range) {
            desc->gpio_owner = NULL;
        } else {
            desc->mux_usecount--;

            if (!desc->mux_usecount) {
                desc->mux_owner = NULL;
            }
        }
    }

out:

    if (status) {
        dev_err(pctldev->dev, "pin-%d (%s) status %d\n", pin, owner, status);
    }

    return status;
}

/**
 * @brief 释放单个引脚的占用，使其可被复用为其他功能
 *
 * @details mux 路径（gpio_range 为空）先以 WARN_ON 检查 mux_usecount
 *          是否已为 0（多余释放则直接返回 NULL），随后递减计数；计数仍非零
 *          说明同一 owner 还持有着该引脚，返回 NULL 且不做任何释放动作——
 *          与 pin_request() 「计数大于 1 直接成功、不加模块引用」相对称。
 *          真正释放时：GPIO 路径且驱动提供 gpio_disable_free 则调用它，
 *          否则退用 ops->free，两者都没有则视为无需动作；随后按用途摘除
 *          占有信息——GPIO 路径摘回并返回 gpio_owner，mux 路径摘回并返回
 *          mux_owner，同时把 desc->mux_setting 清空；最后无条件
 *          module_put() 归还 pin_request() 加过的模块引用。
 *          返回的旧占有者指针供调用方释放动态分配的占有者名称串
 *          （pinmux_free_gpio() 即如此使用）。
 *          调用前提与 pin_request() 相同：须在持 pctldev->mutex 时进入。
 *
 * @param[in] pctldev    拥有该引脚的 pin controller 设备
 * @param[in] pin        待释放的引脚编号
 * @param[in] gpio_range 非空表示释放按 GPIO 用途的申请（清 gpio_owner）；为空表示释放 mux 申请（递减 mux_usecount）
 *
 * @return 引脚先前的占有者指针（供调用方回收动态名称串）；引脚未注册、mux 计数已为 0 或递减后计数仍非零时返回 NULL
 */
static const char *pin_free(pinctrl_device_t *pctldev, int pin, struct pinctrl_gpio_range *gpio_range)
{
    const struct pinmux_ops *ops = pctldev->desc->pmxops;
    struct pin_desc         *desc;
    const char              *owner;

    desc = pin_desc_get(pctldev, pin);

    if (desc == NULL) {
        dev_err(pctldev->dev, "pin is not registered so it cannot be freed\n");
        return NULL;
    }

    if (!gpio_range) {
        /*
         * A pin should not be freed more times than allocated.
         */
        if (WARN_ON(!desc->mux_usecount)) {
            return NULL;
        }

        desc->mux_usecount--;

        if (desc->mux_usecount) {
            return NULL;
        }
    }

    /*
     * If there is no kind of request function for the pin we just assume
     * we got it by default and proceed.
     */
    if (gpio_range && ops->gpio_disable_free) {
        ops->gpio_disable_free(pctldev, gpio_range, pin);
    } else if (ops->free) {
        ops->free(pctldev, pin);
    }

    if (gpio_range) {
        owner            = desc->gpio_owner;
        desc->gpio_owner = NULL;
    } else {
        owner             = desc->mux_owner;
        desc->mux_owner   = NULL;
        desc->mux_setting = NULL;
    }

    module_put(pctldev->owner);

    return owner;
}

/**
 * @brief 为一根引脚按 GPIO 用途申请 pinmux，并动态拼出占有者名称
 *
 * @details 本树用 vmm_zalloc() 申请 128 字节定长缓冲、vmm_snprintf() 拼出
 *          「范围名:GPIO 号」形式的占有者串；上游 Linux 的 kasprintf() 写法
 *          保留在 `#if 0` 屏蔽分支中。随后把真正的记账与驱动回调委托给
 *          pin_request()，失败时用 kfree()（本树 shim 转发 vmm_free()）
 *          回收刚拼出的名称串。
 *          调用前提：core.c 的 pinctrl_gpio_request() 持 pctldev->mutex 后调用。
 *
 * @param[in] pctldev 受影响的 pin controller 设备
 * @param[in] range   该引脚命中的 GPIO 范围，同时用于拼占有者名
 * @param[in] pin     引脚在 pinctrl 编号空间中的编号
 * @param[in] gpio    引脚对应的 GPIO 编号，仅用于拼占有者名
 *
 * @return 0 申请成功；-EINVAL 引脚未注册、被他人占有或驱动回调失败（来自 pin_request()）
 *
 * @note 名称串分配失败由 BUG_ON() 直接宕机，其后的判空与 -ENOMEM 返回不可达；
 *       拼出的占有者名超过 128 字节时会被截断。属代码现状，本批仅登记不改。
 */
int pinmux_request_gpio(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned pin, unsigned gpio)
{
    const char *owner;
    int         ret;

    /* Conjure some name stating what chip and pin this is taken by */
#if 0
    owner = kasprintf(GFP_KERNEL, "%s:%d", range->name, gpio);
#else
    char *str = vmm_zalloc(128);
    BUG_ON(!str);
    vmm_snprintf(str, 128, "%s:%d", range->name, gpio);
    owner = str;
#endif

    if (!owner) {
        return -ENOMEM;
    }

    ret = pin_request(pctldev, pin, owner, range);

    if (ret < 0) {
        kfree(owner);
    }

    return ret;
}

/**
 * @brief 释放一根按 GPIO 用途占用的引脚并回收其动态占有者名
 *
 * @details 调 pin_free() 完成记账释放并取回先前的占有者指针，再把它交给
 *          kfree()——GPIO 路径下该串正是 pinmux_request_gpio() 用
 *          vmm_zalloc() 拼出的动态名称，pin_free() 摘回的 gpio_owner
 *          即指向它。
 *          调用前提：core.c 的 pinctrl_gpio_free() 持 pctldev->mutex 后调用。
 *
 * @param[in] pctldev 拥有该引脚的 pin controller 设备
 * @param[in] pin     待释放的引脚编号
 * @param[in] range   该引脚所属的 GPIO 范围，透传给 pin_free()
 */
void pinmux_free_gpio(pinctrl_device_t *pctldev, unsigned pin, struct pinctrl_gpio_range *range)
{
    const char *owner;

    owner = pin_free(pctldev, pin, range);
    kfree(owner);
}

/**
 * @brief 经驱动回调设置单根已复用为 GPIO 的引脚的输入/输出方向
 *
 * @details 驱动提供 ops->gpio_set_direction 时透传其返回值；未提供时
 *          不做任何硬件操作，直接按成功（0）处理。
 *          调用前提：core.c 的 pinctrl_gpio_direction() 持 pctldev->mutex 后调用。
 *
 * @param[in] pctldev 处理该引脚的 pin controller 设备
 * @param[in] range   该引脚所属的 GPIO 范围
 * @param[in] pin     本控制器中该 GPIO 引脚的编号
 * @param[in] input   为真表示设置为输入方向，为假表示输出方向
 *
 * @return 驱动 gpio_set_direction 回调的返回值；回调缺失时恒为 0
 */
int pinmux_gpio_direction(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned pin, bool input)
{
    const struct pinmux_ops *ops;
    int                      ret;

    ops = pctldev->desc->pmxops;

    if (ops->gpio_set_direction) {
        ret = ops->gpio_set_direction(pctldev, range, pin, input);
    } else {
        ret = 0;
    }

    return ret;
}

/**
 * @brief 把函数名解析为本控制器内的函数序号
 *
 * @details 从序号 0 遍历到 nfuncs-1，逐个用 ops->get_function_name 取名并
 *          strcmp 比对，命中立即返回该序号；全部不匹配时 dev_err 打印
 *          不支持并返回 -EINVAL。本函数不复核回调返回的名字是否为空，
 *          依赖注册期 pinmux_check_ops() 的校验结果。
 *
 * @param[in] pctldev  要查询的 pin controller 设备
 * @param[in] function 待查找的函数名
 *
 * @return 命中的函数序号（非负）；函数名不存在时返回 -EINVAL
 */
static int pinmux_func_name_to_selector(pinctrl_device_t *pctldev, const char *function)
{
    const struct pinmux_ops *ops      = pctldev->desc->pmxops;
    unsigned                 nfuncs   = ops->get_functions_count(pctldev);
    unsigned                 selector = 0;

    /* See if this pctldev has this function */
    while (selector < nfuncs) {
        const char *fname = ops->get_function_name(pctldev, selector);

        if (!strcmp(function, fname)) {
            return selector;
        }

        selector++;
    }

    dev_err(pctldev->dev, "function '%s' not supported\n", function);
    return -EINVAL;
}

/**
 * @brief 把一条 MUX_GROUP 映射表条目展开为一个引脚复用设置项
 *
 * @details 流程：pmxops 为空说明设备不支持 mux，报 -EINVAL；否则
 *          1. pinmux_func_name_to_selector() 把条目的函数名解析成函数
 *          序号写入 setting->data.mux.func，负值即报「映射表函数非法」并透传；
 *          2. ops->get_function_groups() 查询可承载该函数的分组名数组，
 *          返回负值透传，分组数为 0 报 -EINVAL；
 *          3. 条目指定了分组时用 match_string() 在数组中定位（未找到返回
 *          其负值），未指定则默认取数组第 0 项；
 *          4. pinctrl_get_group_selector()（core.c 提供）把分组名换算成
 *          全局分组序号写入 setting->data.mux.group，失败透传。
 *          调用前提：core.c 的 add_setting() 装配设置项时调用，
 *          设备级互斥由调用方持有。
 *
 * @param[in]     map     待展开的映射表条目，其 data.mux.function 已由 pinmux_validate_map() 保证非空
 * @param[in,out] setting 输出设置项：输入时 pctldev 字段指明目标设备，返回时填入 func 与 group 两个序号
 *
 * @return 展开成功返回 0；设备不支持 mux、函数名非法、函数无分组时返回 -EINVAL；其余情况透传 get_function_groups()、match_string() 或 pinctrl_get_group_selector() 的负错误码
 *
 * @note 末步分组序号查询失败的错误打印使用 map->data.mux.group，而条目允许不填分组（该字段为空），此时打印参数为空指针。属代码现状，本批仅登记不改。
 */
int pinmux_map_to_setting(const struct pinctrl_map *map, struct pinctrl_setting *setting)
{
    pinctrl_device_t        *pctldev = setting->pctldev;
    const struct pinmux_ops *pmxops  = pctldev->desc->pmxops;
    char const *const       *groups;
    unsigned                 num_groups;
    int                      ret;
    const char              *group;

    if (!pmxops) {
        dev_err(pctldev->dev, "does not support mux function\n");
        return -EINVAL;
    }

    ret = pinmux_func_name_to_selector(pctldev, map->data.mux.function);

    if (ret < 0) {
        dev_err(pctldev->dev, "invalid function %s in map table\n", map->data.mux.function);
        return ret;
    }

    setting->data.mux.func = ret;

    ret                    = pmxops->get_function_groups(pctldev, setting->data.mux.func, &groups, &num_groups);

    if (ret < 0) {
        dev_err(pctldev->dev, "can't query groups for function %s\n", map->data.mux.function);
        return ret;
    }

    if (!num_groups) {
        dev_err(pctldev->dev, "function %s can't be selected on any group\n", map->data.mux.function);
        return -EINVAL;
    }

    if (map->data.mux.group) {
        group = map->data.mux.group;
        ret   = match_string(groups, num_groups, group);

        if (ret < 0) {
            dev_err(pctldev->dev, "invalid group \"%s\" for function \"%s\"\n", group, map->data.mux.function);
            return ret;
        }
    } else {
        group = groups[0];
    }

    ret = pinctrl_get_group_selector(pctldev, group);

    if (ret < 0) {
        dev_err(pctldev->dev, "invalid group %s in map table\n", map->data.mux.group);
        return ret;
    }

    setting->data.mux.group = ret;

    return 0;
}

/**
 * @brief 释放设置项的动态资源（mux 类型当前无资源可放，空实现）
 *
 * @details mux 设置项只含 func 与 group 两个序号字段，均由
 *          pinmux_map_to_setting() 就地填写，没有需要回收的动态内存；
 *          保留空函数体是为了配合 core.c 的 pinctrl_free_setting()
 *          对所有类型设置项的统一释放接口形状。
 *
 * @param[in] setting 待释放的设置项，当前未使用
 */
void pinmux_free_setting(const struct pinctrl_setting *setting)
{
    /* This function is currently unused */
}

/**
 * @brief 启用一个 mux 设置项：逐脚占用分组内引脚，再写一次 set_mux
 *
 * @details 流程：
 *          1. pctlops->get_group_pins 存在时取目标分组引脚数组；取回非 0
 *          只降级为 dev_warn 并把引脚数按 0 处理（原注释说明这些引脚信息
 *          仅影响调试展示），此时后续两个循环都不执行，但仍会直接调用
 *          set_mux 完成整组切换；
 *          2. 第一循环逐脚调 pin_request()（gpio_range 为空，即纯 mux
 *          申请，占有者取 setting->dev_name），任一脚失败跳 err_pin_request，
 *          用 while (--i >= 0) 只回滚失败下标之前申请成功的引脚；
 *          3. 第二循环把每脚的 desc->mux_setting 指向本设置项的 mux 数据，
 *          取不到描述符仅告警并跳过；
 *          4. ops->set_mux() 真正写硬件，失败跳 err_set_mux 清掉已登记的
 *          mux_setting 指针，再落入 err_pin_request 回滚占用。
 *          模块引用计数由 pin_request()/pin_free() 内部的
 *          try_module_get()/module_put() 成对处理。
 *          调用前提：core.c 的 pinctrl_commit_state() 持 pctldev->mutex 后调用。
 *
 * @param[in] setting 待启用的设置项，其 pctldev 指明控制器，dev_name 作为占有者，data.mux 提供 func/group 序号
 *
 * @return 成功返回 0；某脚申请失败返回 pin_request() 的 -EINVAL；set_mux 硬件配置失败透传其返回值
 */
int pinmux_enable_setting(const struct pinctrl_setting *setting)
{
    pinctrl_device_t         *pctldev  = setting->pctldev;
    const struct pinctrl_ops *pctlops  = pctldev->desc->pctlops;
    const struct pinmux_ops  *ops      = pctldev->desc->pmxops;
    int                       ret      = 0;
    const unsigned           *pins     = NULL;
    unsigned                  num_pins = 0;
    int                       i;
    struct pin_desc          *desc;

    if (pctlops->get_group_pins) {
        ret = pctlops->get_group_pins(pctldev, setting->data.mux.group, &pins, &num_pins);
    }

    if (ret) {
        const char *gname;

        /* errors only affect debug data, so just warn */
        gname = pctlops->get_group_name(pctldev, setting->data.mux.group);
        dev_warn(pctldev->dev, "could not get pins for group %s\n", gname);
        num_pins = 0;
    }

    /* Try to allocate all pins in this group, one by one */
    for (i = 0; i < num_pins; i++) {
        ret = pin_request(pctldev, pins[i], setting->dev_name, NULL);

        if (ret) {
            const char *gname;
            const char *pname;

            desc  = pin_desc_get(pctldev, pins[i]);
            pname = desc ? desc->name : "non-existing";
            gname = pctlops->get_group_name(pctldev, setting->data.mux.group);
            dev_err(
                pctldev->dev,
                "could not request pin %d (%s) from group %s "
                " on device %s\n",
                pins[i], pname, gname, pinctrl_dev_get_name(pctldev));
            goto err_pin_request;
        }
    }

    /* Now that we have acquired the pins, encode the mux setting */
    for (i = 0; i < num_pins; i++) {
        desc = pin_desc_get(pctldev, pins[i]);

        if (desc == NULL) {
            dev_warn(pctldev->dev, "could not get pin desc for pin %d\n", pins[i]);
            continue;
        }

        desc->mux_setting = &(setting->data.mux);
    }

    ret = ops->set_mux(pctldev, setting->data.mux.func, setting->data.mux.group);

    if (ret) {
        goto err_set_mux;
    }

    return 0;

err_set_mux:

    for (i = 0; i < num_pins; i++) {
        desc = pin_desc_get(pctldev, pins[i]);

        if (desc) {
            desc->mux_setting = NULL;
        }
    }

err_pin_request:

    /* On error release all taken pins */
    while (--i >= 0) {
        pin_free(pctldev, pins[i], NULL);
    }

    return ret;
}

/**
 * @brief 停用一个 mux 设置项：只释放仍指向本设置项的引脚占用
 *
 * @details 流程与 pinmux_enable_setting() 前半段一致：先经
 *          pctlops->get_group_pins 取分组引脚数组，失败降级为告警并按
 *          0 脚处理；随后遍历各脚，仅当 desc->mux_setting 恰等于本设置项
 *          的 mux 数据地址时才调 pin_free() 归还占用（mux 路径，递减
 *          mux_usecount、清占有者与模块引用）；指向其他设置项的引脚打
 *          dev_warn 跳过，避免破坏后来者的占用。
 *          本函数只改 pin_desc 记账，不调用任何 ops 回调、不写硬件寄存器；
 *          pin_free() 返回的旧占有者指针被忽略。
 *          调用前提：core.c 的 pinctrl_commit_state() 与
 *          pinctrl_free_setting() 持 pctldev->mutex 后调用。
 *
 * @param[in] setting 待停用的设置项，提供 pctldev 与 data.mux 的分组序号
 */
void pinmux_disable_setting(const struct pinctrl_setting *setting)
{
    pinctrl_device_t         *pctldev  = setting->pctldev;
    const struct pinctrl_ops *pctlops  = pctldev->desc->pctlops;
    int                       ret      = 0;
    const unsigned           *pins     = NULL;
    unsigned                  num_pins = 0;
    int                       i;
    struct pin_desc          *desc;

    if (pctlops->get_group_pins) {
        ret = pctlops->get_group_pins(pctldev, setting->data.mux.group, &pins, &num_pins);
    }

    if (ret) {
        const char *gname;

        /* errors only affect debug data, so just warn */
        gname = pctlops->get_group_name(pctldev, setting->data.mux.group);
        dev_warn(pctldev->dev, "could not get pins for group %s\n", gname);
        num_pins = 0;
    }

    /* Flag the descs that no setting is active */
    for (i = 0; i < num_pins; i++) {
        desc = pin_desc_get(pctldev, pins[i]);

        if (desc == NULL) {
            dev_warn(pctldev->dev, "could not get pin desc for pin %d\n", pins[i]);
            continue;
        }

        if (desc->mux_setting == &(setting->data.mux)) {
            pin_free(pctldev, pins[i], NULL);
        } else {
            const char *gname;

            gname = pctlops->get_group_name(pctldev, setting->data.mux.group);
            dev_warn(
                pctldev->dev,
                "not freeing pin %d (%s) as part of "
                "deactivating group %s - it is already "
                "used for some other setting",
                pins[i], desc->name, gname);
        }
    }
}

#ifdef CONFIG_DEBUG_FS

/**
 * @brief debugfs 生成回调：打印本控制器的全部函数及其分组清单
 *
 * @details 由 core.c 经 pinmux-functions 节点的 seq_file 调入。pmxops 为空
 *          直接返回；否则自行加锁 pctldev->mutex，从序号 0 遍历到
 *          nfuncs-1，对每个函数调 get_function_groups：查询失败打印
 *          「COULD NOT GET GROUPS」行后继续下一个；成功则打印函数名与
 *          分组名数组的全部成员，最后解锁。
 *
 * @param[in]     s    seq_file 输出流，其 private 字段为本节点的 pctldev
 * @param[in]     what seq_file 迭代上下文，当前未使用
 *
 * @return 恒返回 0（分组查询失败只反映在输出内容里，不作为错误上抛）
 */
static int pinmux_functions_show(struct seq_file *s, void *what)
{
    pinctrl_device_t        *pctldev = s->private;
    const struct pinmux_ops *pmxops  = pctldev->desc->pmxops;
    unsigned                 nfuncs;
    unsigned                 func_selector = 0;

    if (!pmxops) {
        return 0;
    }

    mutex_lock(&pctldev->mutex);
    nfuncs = pmxops->get_functions_count(pctldev);

    while (func_selector < nfuncs) {
        const char        *func = pmxops->get_function_name(pctldev, func_selector);
        const char *const *groups;
        unsigned           num_groups;
        int                ret;
        int                i;

        ret = pmxops->get_function_groups(pctldev, func_selector, &groups, &num_groups);

        if (ret) {
            seq_printf(s, "function %s: COULD NOT GET GROUPS\n", func);
            func_selector++;
            continue;
        }

        seq_printf(s, "function: %s, groups = [ ", func);

        for (i = 0; i < num_groups; i++) {
            seq_printf(s, "%s ", groups[i]);
        }

        seq_puts(s, "]\n");

        func_selector++;
    }

    mutex_unlock(&pctldev->mutex);

    return 0;
}

/**
 * @brief debugfs 生成回调：打印每根引脚的 mux 占有情况与当前设置
 *
 * @details pmxops 为空直接返回。先输出表头说明：strict 模式格式为
 *          「引脚 (名字): 占有者 (strict) 是否常驻」，非 strict 模式为
 *          「引脚 (名字): mux 占有者 gpio 占有者 是否常驻」。随后自行加锁
 *          pctldev->mutex，按 desc->pins 数组逐脚 pin_desc_get() 取描述符，
 *          取不到跳过；mux_owner 等于本控制器自身设备名的标记为常驻占用
 *          （HOG）。strict 模式区分 mux 占有、GPIO 占有、无人认领三种
 *          输出；非 strict 模式把 mux_owner 与 gpio_owner 并排打印，空项
 *          以「UNCLAIMED」占位。最后若该脚登记了 mux_setting，再按其
 *          func/group 序号经 get_function_name 与 get_group_name 补打
 *          功能名与分组名，输出完毕解锁。
 *
 * @param[in]     s    seq_file 输出流，其 private 字段为本节点的 pctldev
 * @param[in]     what seq_file 迭代上下文，当前未使用
 *
 * @return 恒返回 0
 */
static int pinmux_pins_show(struct seq_file *s, void *what)
{
    pinctrl_device_t         *pctldev = s->private;
    const struct pinctrl_ops *pctlops = pctldev->desc->pctlops;
    const struct pinmux_ops  *pmxops  = pctldev->desc->pmxops;
    unsigned                  i, pin;

    if (!pmxops) {
        return 0;
    }

    seq_puts(s, "Pinmux settings per pin\n");

    if (pmxops->strict) {
        seq_puts(s, "Format: pin (name): mux_owner|gpio_owner (strict) hog?\n");
    } else {
        seq_puts(s, "Format: pin (name): mux_owner gpio_owner hog?\n");
    }

    mutex_lock(&pctldev->mutex);

    /* The pin number can be retrived from the pin controller descriptor */
    for (i = 0; i < pctldev->desc->npins; i++) {
        struct pin_desc *desc;
        bool             is_hog = false;

        pin                     = pctldev->desc->pins[i].number;
        desc                    = pin_desc_get(pctldev, pin);

        /* Skip if we cannot search the pin */
        if (desc == NULL) {
            continue;
        }

        if (desc->mux_owner && !strcmp(desc->mux_owner, pinctrl_dev_get_name(pctldev))) {
            is_hog = true;
        }

        if (pmxops->strict) {
            if (desc->mux_owner) {
                seq_printf(s, "pin %d (%s): device %s%s", pin, desc->name, desc->mux_owner, is_hog ? " (HOG)" : "");
            } else if (desc->gpio_owner) {
                seq_printf(s, "pin %d (%s): GPIO %s", pin, desc->name, desc->gpio_owner);
            } else {
                seq_printf(s, "pin %d (%s): UNCLAIMED", pin, desc->name);
            }
        } else {
            /* For non-strict controllers */
            seq_printf(
                s, "pin %d (%s): %s %s%s", pin, desc->name, desc->mux_owner ? desc->mux_owner : "(MUX UNCLAIMED)",
                desc->gpio_owner ? desc->gpio_owner : "(GPIO UNCLAIMED)", is_hog ? " (HOG)" : "");
        }

        /* If mux: print function+group claiming the pin */
        if (desc->mux_setting) {
            seq_printf(
                s, " function %s group %s\n", pmxops->get_function_name(pctldev, desc->mux_setting->func),
                pctlops->get_group_name(pctldev, desc->mux_setting->group));
        } else {
            seq_putc(s, '\n');
        }
    }

    mutex_unlock(&pctldev->mutex);

    return 0;
}

/**
 * @brief debugfs 展示：按 mux 视角打印一条映射表条目的目标分组与函数
 *
 * @details 由 core.c 的 pinctrl_maps_show() 在遍历映射表条目时调入，
 *          打印 data.mux.group 与 data.mux.function 两行；条目允许
 *          不指定分组，此时 group 行打印 default 占位文本。
 *
 * @param[in] s   seq_file 输出流
 * @param[in] map 待展示的映射表条目（MUX_GROUP 类型）
 */
void pinmux_show_map(struct seq_file *s, const struct pinctrl_map *map)
{
    seq_printf(s, "group %s\nfunction %s\n", map->data.mux.group ? map->data.mux.group : "(default)", map->data.mux.function);
}

/**
 * @brief debugfs 展示：按 mux 视角打印一个设置项的分组与函数（名称并列序号）
 *
 * @details 由 core.c 的 pinctrl_show() 遍历各句柄的设置项时调入，经
 *          pctlops->get_group_name 与 pmxops->get_function_name 把
 *          data.mux 中的 group、func 序号还原成名字后一并输出。
 *          本函数不对这两个回调做判空，前提是驱动已通过注册期校验。
 *
 * @param[in] s       seq_file 输出流
 * @param[in] setting 待展示的设置项，提供 pctldev 与 data.mux 的 func/group 序号
 */
void pinmux_show_setting(struct seq_file *s, const struct pinctrl_setting *setting)
{
    pinctrl_device_t         *pctldev = setting->pctldev;
    const struct pinmux_ops  *pmxops  = pctldev->desc->pmxops;
    const struct pinctrl_ops *pctlops = pctldev->desc->pctlops;

    seq_printf(
        s, "group: %s (%u) function: %s (%u)\n", pctlops->get_group_name(pctldev, setting->data.mux.group), setting->data.mux.group,
        pmxops->get_function_name(pctldev, setting->data.mux.func), setting->data.mux.func);
}

/**
 * @brief pinmux-functions 节点的 open 处理：建立 seq_file 并绑定生成回调
 *
 * @details 调 single_open() 把 pinmux_functions_show() 挂为该文件的生成
 *          函数，inode->i_private（debugfs_create_file() 时登记的 pctldev）
 *          作为其私有数据。
 *
 * @param[in] inode debugfs 节点 inode，其 i_private 指向本设备的 pctldev
 * @param[in] file  被打开的文件，single_open() 在其 private_data 挂载 seq_file
 *
 * @return 透传 single_open() 的返回值：成功 0，内部分配 seq_file 失败为负错误码
 */
static int pinmux_functions_open(struct inode *inode, struct file *file)
{
    return single_open(file, pinmux_functions_show, inode->i_private);
}

/**
 * @brief pinmux-pins 节点的 open 处理：建立 seq_file 并绑定生成回调
 *
 * @details 调 single_open() 把 pinmux_pins_show() 挂为该文件的生成函数，
 *          inode->i_private（登记为 pctldev）作为其私有数据。
 *
 * @param[in] inode debugfs 节点 inode，其 i_private 指向本设备的 pctldev
 * @param[in] file  被打开的文件，single_open() 在其 private_data 挂载 seq_file
 *
 * @return 透传 single_open() 的返回值：成功 0，内部分配 seq_file 失败为负错误码
 */
static int pinmux_pins_open(struct inode *inode, struct file *file)
{
    return single_open(file, pinmux_pins_show, inode->i_private);
}

/**
 * @brief pinmux-functions 节点的只读文件操作表（仅读路径）
 *
 * - open：pinmux_functions_open()，建立 seq_file
 * - read：seq_read()，按 single 模式读出
 * - llseek：seq_lseek()，seq_file 通用定位
 * - release：single_release()，释放 single_open 的资源
 */
static const struct file_operations pinmux_functions_ops = {
    .open    = pinmux_functions_open,
    .read    = seq_read,
    .llseek  = seq_lseek,
    .release = single_release,
};

/**
 * @brief pinmux-pins 节点的只读文件操作表（仅读路径）
 *
 * - open：pinmux_pins_open()，建立 seq_file
 * - read：seq_read()，按 single 模式读出
 * - llseek：seq_lseek()，seq_file 通用定位
 * - release：single_release()，释放 single_open 的资源
 */
static const struct file_operations pinmux_pins_ops = {
    .open    = pinmux_pins_open,
    .read    = seq_read,
    .llseek  = seq_lseek,
    .release = single_release,
};

/**
 * @brief 在设备 debugfs 目录下创建两个 pinmux 只读展示节点
 *
 * @details 由 core.c 的 pinctrl_init_device_debugfs()（仅当驱动提供了
 *          pmxops）调用，创建
 *          pinmux-functions（函数与分组对照，经 pinmux_functions_ops）与
 *          pinmux-pins（逐脚占用情况，经 pinmux_pins_ops）两个常规文件，
 *          权限 S_IFREG | S_IRUGO（所有人只读），私有数据登记为 pctldev
 *          供 open 回调经 i_private 取回。
 *
 * @param[in] devroot 本设备的 debugfs 目录 dentry
 * @param[in] pctldev 要挂为两个节点私有数据的 pin controller 设备
 */
void pinmux_init_device_debugfs(struct dentry *devroot, pinctrl_device_t *pctldev)
{
    debugfs_create_file("pinmux-functions", S_IFREG | S_IRUGO, devroot, pctldev, &pinmux_functions_ops);
    debugfs_create_file("pinmux-pins", S_IFREG | S_IRUGO, devroot, pctldev, &pinmux_pins_ops);
}

#endif /* CONFIG_DEBUG_FS */

#ifdef CONFIG_GENERIC_PINMUX_FUNCTIONS

/**
 * @brief generic 功能表：返回已注册功能个数
 *
 * @details 直接读取 pctldev->num_functions；该计数由
 *          pinmux_generic_add_function() 递增、
 *          pinmux_generic_remove_function() 递减、
 *          pinmux_generic_free_functions() 清零。本函数自身不加锁，
 *          互斥由安装为 pinmux_ops 回调后的调用方（core.c 一侧）保证。
 *
 * @param[in] pctldev pin controller 设备
 *
 * @return 当前登记在基数树 pin_function_tree 中的功能个数
 */
int pinmux_generic_get_function_count(pinctrl_device_t *pctldev)
{
    return pctldev->num_functions;
}

EXPORT_SYMBOL_GPL(pinmux_generic_get_function_count);

/**
 * @brief generic 功能表：按功能序号取函数名
 *
 * @details 用 radix_tree_lookup() 在 pctldev->pin_function_tree 中以
 *          selector 为键取 struct function_desc，命中返回其 name 指针，
 *          未命中（序号未注册或已删除）返回 NULL，不打印错误。
 *
 * @param[in] pctldev  pin controller 设备
 * @param[in] selector 功能序号（基数树的键）
 *
 * @return 函数名字符串；序号查不到时返回 NULL
 */
const char *pinmux_generic_get_function_name(pinctrl_device_t *pctldev, uint32_t selector)
{
    struct function_desc *function;

    function = radix_tree_lookup(&pctldev->pin_function_tree, selector);

    if (!function) {
        return NULL;
    }

    return function->name;
}

EXPORT_SYMBOL_GPL(pinmux_generic_get_function_name);

/**
 * @brief generic 功能表：按功能序号取分组名数组及其个数
 *
 * @details radix_tree_lookup() 取描述符，查不到时 dev_err 报错并返回
 *          -EINVAL；命中则把登记时的 group_names 与 num_group_names 分别
 *          写入两个出参。数组本体是驱动调用 pinmux_generic_add_function()
 *          时传入的静态表，调用方拿到的是只读视图。
 *
 * @param[in]     pctldev    pin controller 设备
 * @param[in]     selector   功能序号（基数树的键）
 * @param[out]    groups     返回分组名指针数组的首地址
 * @param[out]    num_groups 返回分组名的个数
 *
 * @return 成功返回 0；序号查不到时返回 -EINVAL
 */
int pinmux_generic_get_function_groups(pinctrl_device_t *pctldev, uint32_t selector, const char *const **groups, unsigned *const num_groups)
{
    struct function_desc *function;

    function = radix_tree_lookup(&pctldev->pin_function_tree, selector);

    if (!function) {
        dev_err(pctldev->dev, "%s could not find function%i\n", __func__, selector);
        return -EINVAL;
    }

    *groups     = function->group_names;
    *num_groups = function->num_group_names;

    return 0;
}

EXPORT_SYMBOL_GPL(pinmux_generic_get_function_groups);

/**
 * @brief generic 功能表：按功能序号取函数描述符本体
 *
 * @details radix_tree_lookup() 直接返回树上的 struct function_desc 节点，
 *          供驱动访问 name、group_names、num_group_names 与 data 全部字段；
 *          描述符内存归 devm 生命周期管理，所有权仍在设备一侧，
 *          调用方不得自行释放。
 *
 * @param[in] pctldev  pin controller 设备
 * @param[in] selector 功能序号（基数树的键）
 *
 * @return 函数描述符指针；序号查不到时返回 NULL
 */
struct function_desc *pinmux_generic_get_function(pinctrl_device_t *pctldev, uint32_t selector)
{
    struct function_desc *function;

    function = radix_tree_lookup(&pctldev->pin_function_tree, selector);

    if (!function) {
        return NULL;
    }

    return function;
}

EXPORT_SYMBOL_GPL(pinmux_generic_get_function);

/**
 * @brief generic 功能表：追加登记一个功能并以其当前个数为键插入基数树
 *
 * @details devm_kzalloc() 从设备 pctldev->dev 上分配 function_desc
 *          （随设备注销自动回收），失败返回 -ENOMEM；name、groups、data
 *          按指针浅拷贝登记，字符串与数组本身必须由调用方保证寿命不短于
 *          设备。插入键取 pctldev->num_functions 的当前值（即末尾追加），
 *          插入后计数加一。互斥由调用方（驱动的 probe/注册路径）保证。
 *
 * @param[in] pctldev    pin controller 设备
 * @param[in] name       函数名
 * @param[in] groups     该函数可选用的分组名数组
 * @param[in] num_groups 分组名数组的项数
 * @param[in] data       pin controller 驱动私有数据，原样存入描述符 data 字段
 *
 * @return 成功返回 0；描述符分配失败返回 -ENOMEM
 *
 * @note radix_tree_insert() 的返回值未被检查，插入失败时计数仍会加一。
 *       属代码现状，本批仅登记不改。
 */
int pinmux_generic_add_function(pinctrl_device_t *pctldev, const char *name, const char **groups, const uint32_t num_groups, void *data)
{
    struct function_desc *function;

    function = devm_kzalloc(pctldev->dev, sizeof(*function), GFP_KERNEL);

    if (!function) {
        return -ENOMEM;
    }

    function->name            = name;
    function->group_names     = groups;
    function->num_group_names = num_groups;
    function->data            = data;

    radix_tree_insert(&pctldev->pin_function_tree, pctldev->num_functions, function);

    pctldev->num_functions++;

    return 0;
}

EXPORT_SYMBOL_GPL(pinmux_generic_add_function);

/**
 * @brief generic 功能表：移除指定序号的功能并释放其描述符
 *
 * @details radix_tree_lookup() 查找，查不到返回 -ENOENT；命中则
 *          radix_tree_delete() 摘除节点，再 devm_kfree() 归还
 *          pinmux_generic_add_function() 用 devm_kzalloc() 分配的
 *          function_desc（提前脱离 devm 自动回收，转为立即释放），
 *          最后计数减一。如原注释所述：调用方须自行负责加锁。
 *
 * @param[in] pctldev  pin controller 设备
 * @param[in] selector 待移除的功能序号（基数树的键）
 *
 * @return 成功返回 0；序号查不到时返回 -ENOENT
 *
 * @note num_functions 按「个数」递减，而树上键保持原序号，删除非末尾键后
 *       键空间出现空洞，后续 add 以当前计数为键可能撞上仍在树上的旧键。
 *       属代码现状，本批仅登记不改。
 */
int pinmux_generic_remove_function(pinctrl_device_t *pctldev, uint32_t selector)
{
    struct function_desc *function;

    function = radix_tree_lookup(&pctldev->pin_function_tree, selector);

    if (!function) {
        return -ENOENT;
    }

    radix_tree_delete(&pctldev->pin_function_tree, selector);
    devm_kfree(pctldev->dev, function);

    pctldev->num_functions--;

    return 0;
}

EXPORT_SYMBOL_GPL(pinmux_generic_remove_function);

/**
 * @brief generic 功能表：清空基数树中的全部功能节点
 *
 * @details 用 radix_tree_for_each_slot 从下标 0 起遍历
 *          pctldev->pin_function_tree 的每个槽位并逐个 radix_tree_delete()
 *          摘除，最后把 num_functions 清零。描述符由
 *          pinmux_generic_add_function() 的 devm_kzalloc() 分配，
 *          随设备注销自动回收，故此处不单独释放（原注释保留该说明）。
 *          如原注释所述：调用方须自行负责加锁。由 core.c 的
 *          pinctrl_unregister() 在设备注销时调用。
 *
 * @param[in] pctldev pin controller 设备
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void pinmux_generic_free_functions(pinctrl_device_t *pctldev)
{
    struct radix_tree_iter iter;
    void __rcu           **slot;

    radix_tree_for_each_slot(slot, &pctldev->pin_function_tree, &iter, 0) radix_tree_delete(&pctldev->pin_function_tree, iter.index);

    pctldev->num_functions = 0;
}

#endif /* CONFIG_GENERIC_PINMUX_FUNCTIONS */
