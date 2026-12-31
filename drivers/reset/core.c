/*
 * Copyright 2013 Philipp Zabel, Pengutronix
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * @file core.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Reset Controller framework
 */

#include <linux/device.h>
#include <linux/err.h>
#include <linux/export.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/reset-controller.h>
#include <linux/reset.h>
#include <linux/slab.h>

static DEFINE_MUTEX(reset_controller_list_mutex);
static LIST_HEAD(reset_controller_list);

/**
 * @brief 复位控制句柄
 *
 * @details rcdev 指向该句柄所属的复位控制器，dev 记录使用该句柄的设备，
 *          id 为该控制器内的复位线号。
 */
struct reset_control {
    struct reset_controller_dev *rcdev;
    struct device               *dev;
    uint32_t                     id;
};

/**
 * @brief 复位控制器的默认设备树译码函数
 *
 * @details 适用于复位线号与设备树参数一一对应且无空洞的控制器：先校验
 *          phandle 参数个数等于控制器的 of_reset_n_cells（不等时触发
 *          WARN_ON），再校验参数值小于复位线总数。
 *
 * @param[in] rcdev 复位控制器
 * @param[in] reset_spec 设备树中解析出的 phandle 参数
 *
 * @return 复位线号（即 args[0]）；参数个数不符或线号越界返回 -EINVAL
 */
static int of_reset_simple_xlate(struct reset_controller_dev *rcdev, const struct of_phandle_args *reset_spec)
{
    if (WARN_ON(reset_spec->args_count != rcdev->of_reset_n_cells)) {
        return -EINVAL;
    }

    if (reset_spec->args[0] >= rcdev->nr_resets) {
        return -EINVAL;
    }

    return reset_spec->args[0];
}

EXPORT_SYMBOL_GPL(of_reset_simple_xlate);

/**
 * @brief 注册一个复位控制器
 *
 * @details 控制器未提供 of_xlate 时，填入默认的 of_reset_simple_xlate 并把
 *          of_reset_n_cells 置为 1；随后在互斥锁保护下把控制器加入全局
 *          控制器链表。
 *
 * @param[in] rcdev 已完成初始化（ops、nr_resets、node 等）的控制器
 *
 * @return 恒为 0
 */
int reset_controller_register(struct reset_controller_dev *rcdev)
{
    if (!rcdev->of_xlate) {
        rcdev->of_reset_n_cells = 1;
        rcdev->of_xlate         = of_reset_simple_xlate;
    }

    mutex_lock(&reset_controller_list_mutex);
    list_add(&rcdev->list, &reset_controller_list);
    mutex_unlock(&reset_controller_list_mutex);

    return 0;
}

EXPORT_SYMBOL_GPL(reset_controller_register);

/**
 * @brief 注销一个复位控制器
 *
 * @details 在互斥锁保护下把控制器从全局控制器链表中摘除；不释放控制器本身，
 *          该内存由控制器驱动负责。
 *
 * @param[in] rcdev 已注册的复位控制器
 */
void reset_controller_unregister(struct reset_controller_dev *rcdev)
{
    mutex_lock(&reset_controller_list_mutex);
    list_del(&rcdev->list);
    mutex_unlock(&reset_controller_list_mutex);
}

EXPORT_SYMBOL_GPL(reset_controller_unregister);

/**
 * @brief 触发一次复位
 *
 * @details 直接调用所属控制器的 reset 操作，把控制器指针与复位线号传下去。
 *
 * @param[in] rstc 复位控制句柄，须为 reset_control_get 成功返回的有效指针
 *
 * @return 控制器 reset 操作的返回值；控制器未实现该操作时返回 -ENOSYS
 */
int reset_control_reset(struct reset_control *rstc)
{
    if (rstc->rcdev->ops->reset) {
        return rstc->rcdev->ops->reset(rstc->rcdev, rstc->id);
    }

    return -ENOSYS;
}

EXPORT_SYMBOL_GPL(reset_control_reset);

/**
 * @brief 拉低（置为有效）复位线
 *
 * @details 调用所属控制器的 assert 操作，使受控设备保持复位状态。
 *
 * @param[in] rstc 复位控制句柄，须为有效指针
 *
 * @return 控制器 assert 操作的返回值；控制器未实现该操作时返回 -ENOSYS
 */
int reset_control_assert(struct reset_control *rstc)
{
    if (rstc->rcdev->ops->assert) {
        return rstc->rcdev->ops->assert(rstc->rcdev, rstc->id);
    }

    return -ENOSYS;
}

EXPORT_SYMBOL_GPL(reset_control_assert);

/**
 * @brief 释放（置为无效）复位线
 *
 * @details 调用所属控制器的 deassert 操作，使受控设备脱离复位状态。
 *
 * @param[in] rstc 复位控制句柄，须为有效指针
 *
 * @return 控制器 deassert 操作的返回值；控制器未实现该操作时返回 -ENOSYS
 */
int reset_control_deassert(struct reset_control *rstc)
{
    if (rstc->rcdev->ops->deassert) {
        return rstc->rcdev->ops->deassert(rstc->rcdev, rstc->id);
    }

    return -ENOSYS;
}

EXPORT_SYMBOL_GPL(reset_control_deassert);

/**
 * @brief 按设备树节点获取复位控制句柄
 *
 * @details 若给出 id，先在 reset-names 属性中查出对应下标；再按 "resets" 与
 *          "#reset-cells" 解析 phandle 参数。随后在互斥锁保护下查找 node 相同
 *          的已注册控制器，释放 args 的节点引用、调用控制器的 of_xlate 把
 *          参数译码为复位线号，最后分配并初始化 reset_control（仅填 rcdev
 *          与 id，dev 字段留空）。
 *
 * @param[in] node 使用复位线的设备节点
 * @param[in] id 复位线名称，为 NULL 时使用第 0 个 resets 条目
 *
 * @return 成功返回新建的句柄；失败返回 ERR_PTR，-EPROBE_DEFER 表示控制器
 *         尚未注册，-ENOMEM 表示内存不足，其余为 phandle 解析或译码错误
 */
struct reset_control *of_reset_control_get(struct device_node *node, const char *id)
{
    struct reset_control        *rstc = ERR_PTR(-EPROBE_DEFER);
    struct reset_controller_dev *r, *rcdev;
    struct of_phandle_args       args;
    int                          index = 0;
    int                          rstc_id;
    int                          ret;

    if (id) {
        index = of_property_match_string(node, "reset-names", id);
    }

    ret = of_parse_phandle_with_args(node, "resets", "#reset-cells", index, &args);

    if (ret) {
        return ERR_PTR(ret);
    }

    mutex_lock(&reset_controller_list_mutex);
    rcdev = NULL;
    list_for_each_entry(r, &reset_controller_list, list)
    {
        if (args.np == r->node) {
            rcdev = r;
            break;
        }
    }
    of_node_put(args.np);

    if (!rcdev) {
        mutex_unlock(&reset_controller_list_mutex);
        return ERR_PTR(-EPROBE_DEFER);
    }

    rstc_id = rcdev->of_xlate(rcdev, &args);

    if (rstc_id < 0) {
        mutex_unlock(&reset_controller_list_mutex);
        return ERR_PTR(rstc_id);
    }

#if 0
    try_module_get(rcdev->owner);
#endif
    mutex_unlock(&reset_controller_list_mutex);

    rstc = kzalloc(sizeof(*rstc), GFP_KERNEL);

    if (!rstc) {
#if 0
        module_put(rcdev->owner);
#endif
        return ERR_PTR(-ENOMEM);
    }

    rstc->rcdev = rcdev;
    rstc->id    = rstc_id;

    return rstc;
}

EXPORT_SYMBOL_GPL(of_reset_control_get);

/**
 * @brief 按设备获取复位控制句柄
 *
 * @details 以 dev->of_node 转调 of_reset_control_get()，成功时额外把 dev
 *          记录到句柄中，便于资源管理接口使用。
 *
 * @param[in] dev 使用复位线的设备，不可为 NULL
 * @param[in] id 复位线名称，可为 NULL
 *
 * @return 成功返回复位控制句柄；dev 为 NULL 时返回 ERR_PTR(-EINVAL)，其他
 *         失败返回 ERR_PTR（含义同 of_reset_control_get）
 */
struct reset_control *reset_control_get(struct device *dev, const char *id)
{
    struct reset_control *rstc;

    if (!dev) {
        return ERR_PTR(-EINVAL);
    }

    rstc = of_reset_control_get(dev->of_node, id);

    if (!IS_ERR(rstc)) {
        rstc->dev = dev;
    }

    return rstc;
}

EXPORT_SYMBOL_GPL(reset_control_get);

/**
 * @brief 释放复位控制句柄
 *
 * @details 释放 reset_control_get() 分配的句柄内存；传入 ERR_PTR 时直接
 *          返回，因此可与错误检查配合重复调用。
 *
 * @param[in] rstc 待释放的句柄，可为 ERR_PTR
 */

void reset_control_put(struct reset_control *rstc)
{
    if (IS_ERR(rstc)) {
        return;
    }

#if 0
    module_put(rstc->rcdev->owner);
#endif
    kfree(rstc);
}

EXPORT_SYMBOL_GPL(reset_control_put);

/**
 * @brief 受管复位控制句柄的释放回调
 *
 * @details 由设备资源框架在驱动分离时调用，取出资源中保存的句柄并交给
 *          reset_control_put() 释放。
 *
 * @param[in] dev 资源所属设备（实现中未使用）
 * @param[in] res 指向 struct reset_control 指针的资源内存
 */

static void devm_reset_control_release(struct device *dev, void *res)
{
    reset_control_put(*(struct reset_control **)res);
}

/**
 * @brief 获取与设备生命周期绑定的复位控制句柄
 *
 * @details 先分配一块保存句柄指针的设备资源，再调用 reset_control_get()；
 *          成功时把句柄存入资源并注册到设备，失败时释放资源。驱动分离时由
 *          devm_reset_control_release() 自动释放句柄。
 *
 * @param[in] dev 使用复位线的设备
 * @param[in] id 复位线名称，可为 NULL
 *
 * @return 成功返回复位控制句柄；资源分配失败返回 ERR_PTR(-ENOMEM)，其他
 *         失败返回 ERR_PTR（含义同 reset_control_get）
 */
struct reset_control *devm_reset_control_get(struct device *dev, const char *id)
{
    struct reset_control **ptr, *rstc;

    ptr = device_resource_alloc(devm_reset_control_release, sizeof(*ptr), GFP_KERNEL);

    if (!ptr) {
        return ERR_PTR(-ENOMEM);
    }

    rstc = reset_control_get(dev, id);

    if (!IS_ERR(rstc)) {
        *ptr = rstc;
        device_resource_add(dev, ptr);
    } else {
        device_resource_free(ptr);
    }

    return rstc;
}

EXPORT_SYMBOL_GPL(devm_reset_control_get);

/**
 * @brief 对设备执行一次复位
 *
 * @details 获取设备的第 0 条复位线并触发复位，随后立即释放句柄，适用于只有
 *          一条专用复位线的设备。
 *
 * @param[in] dev 待复位的设备
 *
 * @return 0 表示复位成功；否则为获取句柄或执行复位返回的错误码
 */
int device_reset(struct device *dev)
{
    struct reset_control *rstc;
    int                   ret;

    rstc = reset_control_get(dev, NULL);

    if (IS_ERR(rstc)) {
        return PTR_ERR(rstc);
    }

    ret = reset_control_reset(rstc);

    reset_control_put(rstc);

    return ret;
}

EXPORT_SYMBOL_GPL(device_reset);

VMM_DECLARE_MODULE2(reset, "Reset controller support", "Jimmy Durand Wesolowski", "GPL", RESET_CONTROLLER_IPRIORITY, NULL, NULL);
