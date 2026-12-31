/*
 * OF helpers for the GPIO API
 *
 * Copyright (c) 2007-2008  MontaVista Software, Inc.
 *
 * Author: Anton Vorontsov <avorontsov@ru.mvista.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <linux/device.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/gpio/consumer.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_gpio.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/slab.h>

#include "gpiolib.h"

/* Private data structure for of_gpiochip_find_and_xlate */
struct gg_data {
    enum of_gpio_flags    *flags;
    struct of_phandle_args gpiospec;

    struct gpio_desc *out_gpio;
};

/**
 * @brief 在 gpiochip_find() 遍历中匹配设备树节点并完成 xlate
 *
 * @details 作为 gpiochip_find() 的回调，对每个芯片做三项匹配：of_node 必须等于
 *      gpiospec.np、of_gpio_n_cells 必须等于描述符的 args_count、且必须实现了
 *      of_xlate。匹配成功后先按值取出 gg_data->flags 的副本传给 of_xlate（避免
 *      驱动直接改写调用者的枚举变量），再把结果写回；xlate 返回的硬件编号经
 *      gpiochip_get_desc() 转成描述符存入 gg_data->out_gpio。
 *
 * @param[in] gc 当前被遍历的 GPIO 芯片。
 * @param[in,out] data 指向 struct gg_data，输入匹配条件，输出 out_gpio。
 *
 * @return true 表示已找到并翻译成功，遍历提前结束；false 表示继续找下一个，
 *      xlate 返回负值也按“不匹配”处理。
 */
static int of_gpiochip_find_and_xlate(struct gpio_chip *gc, void *data)
{
    struct gg_data *gg_data = data;
#if 0
#else
    uint32_t flags;
#endif
    int ret;

    if ((gc->of_node != gg_data->gpiospec.np) || (gc->of_gpio_n_cells != gg_data->gpiospec.args_count) || (!gc->of_xlate)) {
        return false;
    }

#if 0
    ret = gc->of_xlate(gc, &gg_data->gpiospec, gg_data->flags);
#else
    flags = *gg_data->flags;
    ret   = gc->of_xlate(gc, &gg_data->gpiospec, &flags);

    if (gg_data->flags) {
        *gg_data->flags = (enum of_gpio_flags)flags;
    }

#endif

    if (ret < 0) {
        return false;
    }

    gg_data->out_gpio = gpiochip_get_desc(gc, ret);
    return true;
}

/**
 * @brief 从设备树属性解析第 index 个 GPIO，返回其描述符
 *
 * @details 先清零 *flags（由 of_xlate 自行回填），再用
 *      of_parse_phandle_with_args() 按 “#gpio-cells” 解析 propname 属性的第
 *      index 项；解析失败直接返回对应的 ERR_PTR。解析成功后通过
 *      gpiochip_find() 找到匹配芯片并翻译成描述符，随后 of_node_put() 释放
 *      解析时取得的节点引用。若没有芯片匹配，保持初始值
 *      ERR_PTR(-EPROBE_DEFER)，提示调用者稍后重试 probe。
 *
 * @param[in] np 拥有该 GPIO 引用的设备节点。
 * @param[in] propname 含 GPIO 说明符的属性名（如 "gpios"）。
 * @param[in] index 属性中说明符的序号，从 0 开始。
 * @param[out] flags 可选的标志输出，可为 NULL。
 *
 * @return 成功返回 GPIO 描述符；否则返回 ERR_PTR 编码的错误，
 *      常见为 -EPROBE_DEFER（芯片尚未注册）或属性解析错误。
 */
struct gpio_desc *of_get_named_gpiod_flags(struct device_node *np, const char *propname, int index, enum of_gpio_flags *flags)
{
    /* Return -EPROBE_DEFER to support probe() functions to be called
     * later when the GPIO actually becomes available
     */
    struct gg_data gg_data = {.flags = flags, .out_gpio = ERR_PTR(-EPROBE_DEFER)};
    int            ret;

    /* .of_xlate might decide to not fill in the flags, so clear it. */
    if (flags) {
        *flags = 0;
    }

    ret = of_parse_phandle_with_args(np, propname, "#gpio-cells", index, &gg_data.gpiospec);

    if (ret) {
        pr_debug(
            "%s: can't parse '%s' property of node '%s[%d]'\n",
#if 0
            __func__, propname, np->full_name, index);
#else
            __func__, propname, np->name, index);
#endif
        return ERR_PTR(ret);
    }

    gpiochip_find(&gg_data, of_gpiochip_find_and_xlate);

    of_node_put(gg_data.gpiospec.np);
    pr_debug(
        "%s: parsed '%s' property of node '%s[%d]' - status (%d)\n",
#if 0
        __func__, propname, np->full_name, index,
#else
        __func__, propname, np->name, index,
#endif
        PTR_ERR_OR_ZERO(gg_data.out_gpio));
    return gg_data.out_gpio;
}

/**
 * @brief 从设备树属性解析 GPIO 并返回其全局编号
 *
 * @details 调用 of_get_named_gpiod_flags() 拿到描述符，成功则用 desc_to_gpio()
 *      换算成全局编号；描述符为错误指针时把错误码原样返回。
 *
 * @param[in] np 拥有该 GPIO 引用的设备节点。
 * @param[in] list_name 含 GPIO 说明符的属性名。
 * @param[in] index 属性中说明符的序号。
 * @param[out] flags 可选的标志输出，可为 NULL。
 *
 * @return 成功返回全局 GPIO 编号（非负）；失败返回负的错误码。
 */

int of_get_named_gpio_flags(struct device_node *np, const char *list_name, int index, enum of_gpio_flags *flags)
{
    struct gpio_desc *desc;

    desc = of_get_named_gpiod_flags(np, list_name, index, flags);

    if (IS_ERR(desc)) {
        return PTR_ERR(desc);
    } else {
        return desc_to_gpio(desc);
    }
}

EXPORT_SYMBOL(of_get_named_gpio_flags);

/**
 * @brief 通用的一对一 GPIO 说明符翻译函数
 *
 * @details 适用于 GPIO 编号与芯片内序号一一对应的控制器。要求
 *      of_gpio_n_cells 至少为 2（即说明符含编号与标志两个 cell），否则告警并
 *      返回 -EINVAL；args_count 不足或编号不小于 ngpio 同样返回 -EINVAL。
 *      校验通过后把 args[1] 作为标志写出（flags 可为 NULL），返回 args[0]
 *      作为芯片内硬件编号。
 *
 * @param[in] gc GPIO 芯片，提供 of_gpio_n_cells 与 ngpio。
 * @param[in] gpiospec 解析出的说明符，args[0] 为编号、args[1] 为标志。
 * @param[out] flags 可选的标志输出，可为 NULL。
 *
 * @return 成功返回芯片内 GPIO 编号；参数非法返回 -EINVAL。
 */
int of_gpio_simple_xlate(struct gpio_chip *gc, const struct of_phandle_args *gpiospec, uint32_t *flags)
{
    /*
     * We're discouraging gpio_cells < 2, since that way you'll have to
     * write your own xlate function (that will have to retrive the GPIO
     * number and the flags from a single gpio cell -- this is possible,
     * but not recommended).
     */
    if (gc->of_gpio_n_cells < 2) {
        WARN_ON(1);
        return -EINVAL;
    }

    if (WARN_ON(gpiospec->args_count < gc->of_gpio_n_cells)) {
        return -EINVAL;
    }

    if (gpiospec->args[0] >= gc->ngpio) {
        return -EINVAL;
    }

    if (flags) {
        *flags = gpiospec->args[1];
    }

    return gpiospec->args[0];
}

EXPORT_SYMBOL(of_gpio_simple_xlate);

/**
 * @brief 注册一个内存映射型 GPIO 控制器
 *
 * @details 依次完成：用节点名 kstrdup 出芯片 label、of_iomap() 映射第 0 个
 *      寄存器资源、把 gc->base 置为 -1（由 gpiolib 动态分配编号区间）、调用
 *      可选的 save_regs 回调保存寄存器初值、记录 of_node，最后 gpiochip_add()
 *      注册。失败时按相反顺序 iounmap 并释放 label，然后打印错误。
 *
 * @param[in] np GPIO 控制器的设备节点。
 * @param[in,out] mm_gc 调用者已填充好 gc 回调与 save_regs 的结构，成功后被
 *      写入 regs（映射后的寄存器基址）。
 *
 * @return 0 表示注册成功；否则返回负错误码（label 分配失败为 -ENOMEM，
 *      其余为 of_iomap 或 gpiochip_add 的错误码）。
 *
 * @note 属代码现状，本批仅登记不改：若 gpiochip_add() 之前的步骤失败，
 *      函数走 err0 统一打印，但 ret 此时仍是初值 -ENOMEM 或为 0（of_iomap
 *      失败时未赋值），错误码可能与真实原因不符。
 */
int of_mm_gpiochip_add(struct device_node *np, struct of_mm_gpio_chip *mm_gc)
{
    int               ret = -ENOMEM;
    struct gpio_chip *gc  = &mm_gc->gc;

#if 0
    gc->label = kstrdup(np->full_name, GFP_KERNEL);
#else
    gc->label = kstrdup(np->name, GFP_KERNEL);
#endif

    if (!gc->label) {
        goto err0;
    }

    mm_gc->regs = of_iomap(np, 0);

    if (!mm_gc->regs) {
        goto err1;
    }

    gc->base = -1;

    if (mm_gc->save_regs) {
        mm_gc->save_regs(mm_gc);
    }

    mm_gc->gc.of_node = np;

    ret               = gpiochip_add(gc);

    if (ret) {
        goto err2;
    }

    return 0;
err2:
    iounmap(mm_gc->regs);
err1:
    kfree(gc->label);
err0:
    pr_err(
        "%s: GPIO chip registration failed with status %d\n",
#if 0
        np->full_name, ret);
#else
        np->name, ret);
#endif
    return ret;
}

EXPORT_SYMBOL(of_mm_gpiochip_add);

#ifdef CONFIG_PINCTRL
/**
 * @brief 按 "gpio-ranges" 属性为芯片建立引脚范围映射
 *
 * @details 逐个解析 "gpio-ranges" 三元组（pinctrl phandle、起始引脚、引脚数）：
 *      引脚数非 0 视为线性范围，要求同名 "gpio-ranges-group-names" 项为空串，
 *      然后 gpiochip_add_pin_range()；引脚数为 0 视为命名分组范围，要求第二个
 *      参数为 0 且 group-names 中存在非空名字，然后
 *      gpiochip_add_pingroup_range()。任一解析或注册失败即停止后续处理。
 *
 * @param[in] chip GPIO 芯片，需已设置 of_node。
 *
 * @note 属代码现状，本批仅登记不改：线性范围分支读取
 *      "gpio-ranges-group-names" 后未检查 of_property_read_string_index() 的
 *      返回值就 strlen(name)，读取失败时 name 未初始化即被使用。
 */

static void of_gpiochip_add_pin_range(struct gpio_chip *chip)
{
    struct device_node    *np = chip->of_node;
    struct of_phandle_args pinspec;
    pinctrl_device_t      *pctldev;
    int                    index = 0, ret;
    const char            *name;
    static const char      group_names_propname[] = "gpio-ranges-group-names";
    struct property       *group_names;

    if (!np) {
        return;
    }

    group_names = of_find_property(np, group_names_propname, NULL);

    for (;; index++) {
        ret = of_parse_phandle_with_fixed_args(np, "gpio-ranges", 3, index, &pinspec);

        if (ret) {
            break;
        }

        pctldev = of_pinctrl_get(pinspec.np);

        if (!pctldev) {
            break;
        }

        if (pinspec.args[2]) {
            if (group_names) {
                ret = of_property_read_string_index(np, group_names_propname, index, &name);

                if (strlen(name)) {
                    pr_err(
                        "%s: Group name of numeric GPIO ranges must be the empty string.\n",
#if 0
                        np->full_name);
#else
                        np->name);
#endif
                    break;
                }
            }

            /* npins != 0: linear range */
            ret = gpiochip_add_pin_range(chip, pinctrl_dev_get_devname(pctldev), pinspec.args[0], pinspec.args[1], pinspec.args[2]);

            if (ret) {
                break;
            }
        } else {
            /* npins == 0: special range */
            if (pinspec.args[1]) {
                pr_err(
                    "%s: Illegal gpio-range format.\n",
#if 0
                    np->full_name);
#else
                    np->name);
#endif
                break;
            }

            if (!group_names) {
                pr_err(
                    "%s: GPIO group range requested but no %s property.\n",
#if 0
                    np->full_name, group_names_propname);
#else
                    np->name, group_names_propname);
#endif
                break;
            }

            ret = of_property_read_string_index(np, group_names_propname, index, &name);

            if (ret) {
                break;
            }

            if (!strlen(name)) {
                pr_err(
                    "%s: Group name of GPIO group range cannot be the empty string.\n",
#if 0
                    np->full_name);
#else
                    np->name);
#endif
                break;
            }

            ret = gpiochip_add_pingroup_range(chip, pctldev, pinspec.args[0], name);

            if (ret) {
                break;
            }
        }
    }
}

#else

/**
 * @brief 未启用设备树时登记 GPIO 与引脚控制器映射的空实现
 *
 * @param[in] chip GPIO 芯片，未使用
 */
static void of_gpiochip_add_pin_range(struct gpio_chip *chip) {}
#endif

/**
 * @brief 把 GPIO 芯片接入设备树相关设施
 *
 * @details 芯片自身没有 of_node 但存在 parent 时，继承 parent 的 of_node；
 *      仍无 of_node 则直接返回（纯编号型芯片无需 DT 支持）。若芯片未提供
 *      of_xlate，则默认 of_gpio_n_cells 为 2 并挂上 of_gpio_simple_xlate。
 *      最后建立引脚范围映射并 of_node_get() 增加节点引用。
 *
 * @param[in,out] chip 待接入的 GPIO 芯片。
 */

void of_gpiochip_add(struct gpio_chip *chip)
{
    if ((!chip->of_node) && (chip->parent)) {
        chip->of_node = chip->parent->of_node;
    }

    if (!chip->of_node) {
        return;
    }

    if (!chip->of_xlate) {
        chip->of_gpio_n_cells = 2;
        chip->of_xlate        = of_gpio_simple_xlate;
    }

    of_gpiochip_add_pin_range(chip);
    of_node_get(chip->of_node);
}

/**
 * @brief 解除 GPIO 芯片与设备树的关联
 *
 * @details 与 of_gpiochip_add() 配对：先 gpiochip_remove_pin_ranges() 清掉
 *      所有引脚范围映射，再 of_node_put() 释放芯片持有的设备节点引用。
 *
 * @param[in,out] chip 正在注销的 GPIO 芯片。
 */

void of_gpiochip_remove(struct gpio_chip *chip)
{
    gpiochip_remove_pin_ranges(chip);
    of_node_put(chip->of_node);
}
