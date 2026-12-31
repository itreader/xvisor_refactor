/**
 * Copyright (c) 2016 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file vmm_platform.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 平台总线（Platform Bus）实现
 */

#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_msi.h>
#include <vmm_platform.h>

/**
 * @brief          绑定设备的引脚控制（弱定义，可被架构/pinctrl 框架覆盖）
 *
 * @param[in]      dev 设备指针（未使用）
 *
 * @return         恒为 VMM_OK
 *
 * @note           默认实现不做任何处理，实际实现由 pinctrl 框架提供
 */
int __weak vmm_platform_pinctrl_bind(vmm_device_t *dev)
{
    /* 此处不做任何处理 */
    /* 实际实现由 pinctrl 框架提供 */
    return VMM_OK;
}

/**
 * @brief          初始化设备的引脚控制（弱定义，可被架构/pinctrl 框架覆盖）
 *
 * @param[in]      dev 设备指针（未使用）
 *
 * @return         恒为 VMM_OK
 *
 * @note           默认实现不做任何处理，实际实现由 pinctrl 框架提供
 */
int __weak vmm_platform_pinctrl_init(vmm_device_t *dev)
{
    /* 此处不做任何处理 */
    /* 实际实现由 pinctrl 框架提供 */
    return VMM_OK;
}

/**
 * @brief          查找设备的平台 MSI 域
 *
 * @param[in]      dev 设备指针
 * @param[in]      np  设备树节点指针
 *
 * @return         MSI 域指针；未找到返回 NULL
 *
 * @note           先尝试简单的 "msi-parent" 属性（单个 phandle），
 *                 再逐个尝试带参数的 msi-parent 列表
 */
static vmm_msi_domain_t *platform_get_msi_domain(vmm_device_t *dev, vmm_device_tree_node_t *np)
{
    int                                 index = 0;
    vmm_msi_domain_t                   *d     = NULL;
    vmm_device_tree_node_t             *msi_np;
    struct vmm_device_tree_phandle_args args;

    if (!dev) {
        return NULL;
    }

    /* 尝试单个 msi-parent 属性的形式 */
    msi_np = vmm_device_tree_parse_phandle(np, "msi-parent", 0);

    if (msi_np != NULL) {
        if (!vmm_device_tree_getattr(msi_np, "#msi-cells")) {
            d = vmm_msi_find_domain(msi_np, VMM_MSI_DOMAIN_PLATFORM);
        }

        vmm_device_tree_dref_node(msi_np);

        if (d != NULL) {
            return d;
        }
    }

    /* 尝试带参数的复杂 msi-parent 形式 */
    while (!vmm_device_tree_parse_phandle_with_args(np, "msi-parent", "#msi-cells", index, &args)) {
        d = vmm_msi_find_domain(args.np, VMM_MSI_DOMAIN_PLATFORM);
        vmm_device_tree_dref_node(args.np);

        if (d != NULL) {
            return d;
        }

        index++;
    }

    return NULL;
}

/**
 * @brief          根据设备树配置设备的 MSI 域
 *
 * @param[in]      dev 设备指针
 *
 * @note           设备树未提供 MSI 域时将设备 MSI 域置为 NULL
 */
static void platform_msi_configure(vmm_device_t *dev)
{
    vmm_device_driver_set_msi_domain(dev, platform_get_msi_domain(dev, dev->of_node));
}

/**
 * @brief          匹配平台总线上的设备与驱动
 *
 * @param[in]      dev 设备指针
 * @param[in]      drv 驱动指针
 *
 * @return         1 表示匹配成功，0 表示不匹配
 *
 * @note           设备树节点不可用或与父设备共用节点时视为不匹配
 */
static int platform_bus_match(vmm_device_t *dev, vmm_driver_t *drv)
{
    const struct vmm_device_tree_nodeid *match;

    if (!dev || !dev->of_node || !drv || !drv->match_table) {
        return 0;
    }

    if (!vmm_device_tree_is_available(dev->of_node)) {
        return 0;
    }

    if (dev->parent && (dev->of_node == dev->parent->of_node)) {
        return 0;
    }

    match = vmm_device_tree_match_node(drv->match_table, dev->of_node);

    if (!match) {
        return 0;
    }

    return 1;
}

/**
 * @brief          探测平台总线上的设备
 *
 * @param[in]      dev 设备指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数无效；
 *                 其它为驱动 probe 回调的错误码
 *
 * @note           先执行引脚控制绑定；若返回 VMM_ERR_PROBE_DEFER
 *                 则延迟探测，不调用驱动 probe 回调
 */
static int platform_bus_probe(vmm_device_t *dev)
{
    int           rc;
    vmm_driver_t *drv;

    if (!dev || !dev->of_node || !dev->driver) {
        return VMM_ERR_FAIL;
    }

    drv = dev->driver;

    if (!drv->match_table) {
        return VMM_ERR_FAIL;
    }

    rc = vmm_platform_pinctrl_bind(dev);

    if (rc == VMM_ERR_PROBE_DEFER) {
        return rc;
    }

    rc = drv->probe(dev);

    vmm_platform_pinctrl_init(dev);

    return rc;
}

/**
 * @brief          移除平台总线上的设备
 *
 * @param[in]      dev 设备指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数无效；
 *                 其它为驱动 remove 回调的错误码
 */
static int platform_bus_remove(vmm_device_t *dev)
{
    vmm_driver_t *drv;

    if (!dev || !dev->of_node || !dev->driver) {
        return VMM_ERR_FAIL;
    }

    drv = dev->driver;

    return drv->remove(dev);
}

/**
 * @brief          释放平台设备资源
 *
 * @param[in]      dev 待释放的设备指针
 *
 * @note           释放设备树节点引用并归还设备内存
 */
static void platform_device_release(vmm_device_t *dev)
{
    vmm_device_tree_dref_node(dev->of_node);
    dev->of_node = NULL;
    vmm_free(dev);
}

/**
 * @brief 平台设备探测顺序枚举，定义各类型设备的探测优先级
 */
enum platform_probe_order {
    PLATFORM_PROBE_ORDER_IRQCHIP = 0, /**< 中断控制器类设备，最先探测 */
    PLATFORM_PROBE_ORDER_MISC,        /**< 其它杂类设备 */
    PLATFORM_PROBE_ORDER_MAX          /**< 枚举上界（非实际顺序） */
};

/**
 * @brief          获取设备树节点的探测顺序
 *
 * @param[in]      node 设备树节点指针
 *
 * @return         探测顺序枚举值
 *
 * @note           含 "interrupt-controller" 属性的节点最先探测，其余按杂类处理
 */
static enum platform_probe_order platform_get_probe_order(vmm_device_tree_node_t *node)
{
    enum platform_probe_order ret = PLATFORM_PROBE_ORDER_MISC;

    if (vmm_device_tree_getattr(node, VMM_DEVICE_TREE_INTERRUPT_CNTRL_ATTR_NAME) != NULL) {
        ret = PLATFORM_PROBE_ORDER_IRQCHIP;
    }

    return ret;
}

/**
 * @brief          探测设备树节点并创建平台设备
 *
 * @param[in]      node   设备树节点指针
 * @param[in]      parent 父设备指针（可为 NULL）
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示节点为空；
 *                 VMM_ERR_NOMEM 表示内存分配失败；VMM_ERR_OVERFLOW 表示名字过长
 *
 * @note           按探测顺序（先中断控制器后杂类设备）递归探测子节点
 */
static int platform_probe(vmm_device_tree_node_t *node, vmm_device_t *parent)
{
    int                     rc;
    int                     order;
    vmm_device_t           *dev;
    vmm_device_tree_node_t *child;

    if (!node) {
        return VMM_ERR_FAIL;
    }

    dev = vmm_zalloc(sizeof(vmm_device_t));

    if (!dev) {
        return VMM_ERR_NOMEM;
    }

    vmm_device_driver_initialize_device(dev);

    if (strlcpy(dev->name, node->name, sizeof(dev->name)) >= sizeof(dev->name)) {
        vmm_free(dev);
        return VMM_ERR_OVERFLOW;
    }

    vmm_device_tree_ref_node(node);
    dev->of_node = node;
    dev->parent  = parent;
    dev->bus     = &platform_bus;
    dev->release = platform_device_release;
    dev->private = NULL;

    platform_msi_configure(dev);

    rc = vmm_device_driver_register_device(dev);

    if (rc != 0) {
        vmm_free(dev);
        return rc;
    }

    for (order = 0; order < PLATFORM_PROBE_ORDER_MAX; order++) {
        vmm_device_tree_for_each_child(child, node)
        {
            if (platform_get_probe_order(child) != order) {
                continue;
            }

            platform_probe(child, dev);
        }
    }

    return VMM_OK;
}

/** @brief 平台总线实例 */
vmm_bus_t platform_bus = {
    .name   = "platform",
    .match  = platform_bus_match,
    .probe  = platform_bus_probe,
    .remove = platform_bus_remove,
};

/**
 * @brief          获取平台设备匹配的设备树节点 ID
 *
 * @param[in]      dev 设备指针
 *
 * @return         匹配的节点 ID 指针；不匹配或非平台设备时返回 NULL
 */
const struct vmm_device_tree_nodeid *vmm_platform_match_nodeid(vmm_device_t *dev)
{
    if (!dev || !dev->of_node || !dev->driver || !dev->driver->match_table || (dev->bus != &platform_bus)) {
        return NULL;
    }

    return vmm_device_tree_match_node(dev->driver->match_table, dev->of_node);
}

/**
 * @brief          在平台总线上按设备树节点查找设备
 *
 * @param[in]      np 设备树节点指针
 *
 * @return         设备指针；未找到返回 NULL
 */
vmm_device_t *vmm_platform_find_device_by_node(vmm_device_tree_node_t *np)
{
    return vmm_device_driver_bus_find_device_by_node(&platform_bus, NULL, np);
}

/**
 * @brief          以平台设备形式探测指定设备树节点（含子节点）
 *
 * @param[in]      node 设备树节点指针
 *
 * @return         VMM_OK 表示成功；否则返回错误码
 */
int vmm_platform_probe(vmm_device_tree_node_t *node)
{
    return platform_probe(node, NULL);
}
