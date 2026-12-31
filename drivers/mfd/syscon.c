/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file syscon.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief System Control Driver
 *
 * The source has been largely adapted from Linux
 * drivers/mfd/syscon.c
 *
 * System Control Driver
 *
 * Copyright (C) 2012 Freescale Semiconductor, Inc.
 * Copyright (C) 2012 Linaro Ltd.
 *
 * Author: Dong Aisheng <dong.aisheng@linaro.org>
 *
 * The original code is licensed under the GPL.
 */

#include <drv/mfd/syscon.h>
#include <drv/regmap.h>
#include <libs/list.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_platform.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "System Control Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      syscon_init
#define MODULE_EXIT      syscon_exit

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

static vmm_driver_t syscon_driver;

static DEFINE_SPINLOCK(syscon_list_slock);
static LIST_HEAD(syscon_list);

struct syscon {
    vmm_device_tree_node_t *np;
    struct regmap          *regmap;
    void                   *base;
    double_list_t           list;
};

static const struct regmap_config syscon_regmap_config = {
    .reg_bits   = 32,
    .val_bits   = 32,
    .reg_stride = 4,
};

/**
 * @brief 为设备树节点创建并注册 syscon 及其 regmap
 *
 * @details 实现要点：
 *          - 分配 struct syscon，增加节点引用计数并初始化链表节点；
 *          - 读取第 0 个寄存器区域的物理地址与长度，并把该区域映射到虚拟地址；
 *          - 依据 big-endian/little-endian/native-endian 属性设置访问字节序；
 *          - 读取 reg-io-width（缺省 4 字节），据此设置 reg_stride、val_bits
 *            与 max_register（区域长度减去一个访问宽度）；
 *          - 调用 regmap_init_mmio() 建立 regmap，成功后把 syscon 挂入全局
 *            syscon_list（关中断自旋锁保护）并打印注册日志；
 *          - 任一失败点都按逆序释放节点引用、内存与寄存器映射，
 *            以错误指针形式返回错误码。
 *
 * @param[in] np syscon 对应的设备树节点
 *
 * @return 成功返回 syscon 指针，失败返回错误指针（需用 VMM_IS_ERR 判断）
 */

static struct syscon *of_syscon_register(vmm_device_tree_node_t *np)
{
    int                  ret;
    irq_flags_t          flags;
    struct syscon       *syscon;
    struct regmap_config syscon_config = syscon_regmap_config;
    physical_addr_t      pa;
    physical_size_t      size;
    virtual_addr_t       va;
    uint32_t             reg_io_width;

    syscon = vmm_zalloc(sizeof(*syscon));

    if (!syscon) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    vmm_device_tree_ref_node(np);
    syscon->np = np;
    INIT_LIST_HEAD(&syscon->list);

    ret = vmm_device_tree_regaddr(np, &pa, 0);

    if (ret) {
        vmm_lerror(np->name, "failed to get register space address\n");
        vmm_device_tree_dref_node(np);
        vmm_free(syscon);
        return VMM_ERR_RR_PTR(ret);
    }

    ret = vmm_device_tree_regsize(np, &size, 0);

    if (ret) {
        vmm_lerror(np->name, "failed to get register space size\n");
        vmm_device_tree_dref_node(np);
        vmm_free(syscon);
        return VMM_ERR_RR_PTR(ret);
    }

    ret = vmm_device_tree_request_regmap(np, &va, 0, "syscon");

    if (ret) {
        vmm_lerror(np->name, "failed to map register space\n");
        vmm_device_tree_dref_node(np);
        vmm_free(syscon);
        return VMM_ERR_RR_PTR(ret);
    }

    syscon->base = (void *)va;

    /* Parse the device's DT node for an endianness specification */
    if (vmm_device_tree_getattr(np, "big-endian")) {
        syscon_config.val_format_endian = REGMAP_ENDIAN_BIG;
    } else if (vmm_device_tree_getattr(np, "little-endian")) {
        syscon_config.val_format_endian = REGMAP_ENDIAN_LITTLE;
    } else if (vmm_device_tree_getattr(np, "native-endian")) {
        syscon_config.val_format_endian = REGMAP_ENDIAN_NATIVE;
    }

    /*
     * search for reg-io-width property in DT. If it is not provided,
     * default to 4 bytes. regmap_init_mmio will return an error if values
     * are invalid so there is no need to check them here.
     */
    ret = vmm_device_tree_read_u32(np, "reg-io-width", &reg_io_width);

    if (ret) {
        reg_io_width = 4;
    }

    syscon_config.reg_stride   = reg_io_width;
    syscon_config.val_bits     = reg_io_width * 8;
    syscon_config.max_register = size - reg_io_width;

    syscon->regmap             = regmap_init_mmio(NULL, syscon->base, &syscon_config);

    if (VMM_IS_ERR(syscon->regmap)) {
        vmm_lerror(np->name, "regmap init failed\n");
        vmm_device_tree_regunmap_release(np, va, 0);
        vmm_device_tree_dref_node(np);
        vmm_free(syscon);
        return VMM_ERR_RR_CAST(syscon->regmap);
    }

    vmm_spin_lock_irq_save(&syscon_list_slock, flags);
    list_add_tail(&syscon->list, &syscon_list);
    vmm_spin_unlock_irq_restore(&syscon_list_slock, flags);

    vmm_linfo(np->name, "regmap @ 0x%" PRIPADDR " registered\n", pa);

    return syscon;
}

/**
 * @brief 注销 syscon 并释放全部资源
 *
 * @details 在自旋锁（关中断）保护下把 syscon 从全局链表摘除，然后释放 regmap、
 *          解除寄存器映射、减少节点引用计数并释放结构本身。
 *
 * @param[in] syscon 待注销的 syscon，为 NULL 时直接返回
 */

static void of_syscon_unregister(struct syscon *syscon)
{
    irq_flags_t flags;

    if (!syscon) {
        return;
    }

    vmm_spin_lock_irq_save(&syscon_list_slock, flags);
    list_del(&syscon->list);
    vmm_spin_unlock_irq_restore(&syscon_list_slock, flags);

    regmap_exit(syscon->regmap);

    vmm_device_tree_regunmap_release(syscon->np, (virtual_addr_t)syscon->base, 0);

    vmm_device_tree_dref_node(syscon->np);

    vmm_free(syscon);
}

/**
 * @brief 按设备树节点取得（必要时创建）syscon
 *
 * @details 在自旋锁保护下遍历 syscon_list 查找 np 相同的条目；
 *          未找到时调用 of_syscon_register() 新建一个。
 *
 * @param[in] np syscon 对应的设备树节点
 *
 * @return 成功返回 syscon 指针，失败返回错误指针
 *
 * @note 查找与插入不在同一临界区内，并发调用同一节点可能产生重复条目。
 */

static struct syscon *node_to_syscon(vmm_device_tree_node_t *np)
{
    irq_flags_t    flags;
    struct syscon *entry, *syscon = NULL;

    vmm_spin_lock_irq_save(&syscon_list_slock, flags);

    list_for_each_entry(entry, &syscon_list, list) if (entry->np == np)
    {
        syscon = entry;
        break;
    }

    vmm_spin_unlock_irq_restore(&syscon_list_slock, flags);

    if (!syscon) {
        syscon = of_syscon_register(np);
    }

    return syscon;
}

/**
 * @brief 取得设备树节点对应的 syscon regmap
 *
 * @details 通过 node_to_syscon() 获取（或创建）syscon，然后返回其 regmap；
 *          syscon 获取失败时把错误指针原样返回。
 *
 * @param[in] np syscon 对应的设备树节点
 *
 * @return 成功返回 regmap 指针，失败返回错误指针
 */

struct regmap *syscon_node_to_regmap(vmm_device_tree_node_t *np)
{
    struct syscon *syscon = node_to_syscon(np);

    if (VMM_IS_ERR(syscon)) {
        return VMM_ERR_RR_CAST(syscon);
    }

    return syscon->regmap;
}

VMM_ERR_XPORT_SYMBOL(syscon_node_to_regmap);

/**
 * @brief 按 compatible 字符串查找 syscon regmap
 *
 * @details 在设备树中查找 compatible 匹配的节点，取得其 regmap 后释放查找
 *          得到的节点引用。
 *
 * @param[in] s compatible 字符串
 *
 * @return 成功返回 regmap，找不到节点返回 VMM_ERR_NODEV 错误指针，
 *         其他失败返回对应错误指针
 */

struct regmap *syscon_regmap_lookup_by_compatible(const char *s)
{
    vmm_device_tree_node_t *syscon_np;
    struct regmap          *regmap;

    syscon_np = vmm_device_tree_find_compatible(NULL, NULL, s);

    if (!syscon_np) {
        return VMM_ERR_RR_PTR(VMM_ERR_NODEV);
    }

    regmap = syscon_node_to_regmap(syscon_np);
    vmm_device_tree_dref_node(syscon_np);

    return regmap;
}

VMM_ERR_XPORT_SYMBOL(syscon_regmap_lookup_by_compatible);

/**
 * @brief 判断设备名是否匹配且由 syscon 驱动绑定
 *
 * @details 用于平台总线设备遍历：要求 dev->name 与 data 字符串相同，
 *          且 dev->driver 就是 syscon_driver。
 *
 * @param[in] dev 待检查的设备
 * @param[in] data 期望的设备名（const char *）
 *
 * @return 非 0 表示匹配，0 表示不匹配
 */

static int syscon_match_pdevname(vmm_device_t *dev, void *data)
{
    return !strcmp(dev->name, (const char *)data) && (dev->driver == &syscon_driver);
}

/**
 * @brief 按平台设备名查找 syscon regmap
 *
 * @details 在 platform_bus 上按名称查找已由 syscon 驱动绑定的设备，
 *          然后返回其驱动私有数据（struct syscon）中的 regmap。
 *
 * @param[in] s 平台设备名
 *
 * @return 成功返回 regmap；设备未找到时返回 VMM_ERR_PROBE_DEFER 错误指针，
 *         便于调用者稍后重试
 */

struct regmap *syscon_regmap_lookup_by_pdevname(const char *s)
{
    vmm_device_t  *dev;
    struct syscon *syscon;

    dev = vmm_device_driver_bus_find_device(&platform_bus, NULL, (void *)s, syscon_match_pdevname);

    if (!dev) {
        return VMM_ERR_RR_PTR(VMM_ERR_PROBE_DEFER);
    }

    syscon = vmm_device_driver_get_data(dev);

    return syscon->regmap;
}

VMM_ERR_XPORT_SYMBOL(syscon_regmap_lookup_by_pdevname);

/**
 * @brief 按 phandle 属性（或节点自身）查找 syscon regmap
 *
 * @details property 非空时解析 np 中该属性的第 0 个 phandle 得到目标节点，
 *          否则直接使用 np；随后取得目标节点的 regmap 并释放节点引用。
 *
 * @param[in] np 引用 syscon 的设备树节点
 * @param[in] property phandle 属性名，可为 NULL
 *
 * @return 成功返回 regmap，解析不到节点返回 VMM_ERR_NODEV 错误指针
 */

struct regmap *syscon_regmap_lookup_by_phandle(vmm_device_tree_node_t *np, const char *property)
{
    vmm_device_tree_node_t *syscon_np;
    struct regmap          *regmap;

    if (property) {
        syscon_np = vmm_device_tree_parse_phandle(np, property, 0);
    } else {
        syscon_np = np;
    }

    if (!syscon_np) {
        return VMM_ERR_RR_PTR(VMM_ERR_NODEV);
    }

    regmap = syscon_node_to_regmap(syscon_np);
    vmm_device_tree_dref_node(syscon_np);

    return regmap;
}

VMM_ERR_XPORT_SYMBOL(syscon_regmap_lookup_by_phandle);

/**
 * @brief syscon 驱动探测
 *
 * @details 为设备的设备树节点获取（或创建）syscon，并把 syscon 指针
 *          保存为设备驱动私有数据，供 remove 使用。
 *
 * @param[in] dev 匹配 "syscon" 的设备
 *
 * @return VMM_OK 表示成功，否则为 node_to_syscon 返回的错误码
 */

static int syscon_probe(vmm_device_t *dev)
{
    struct syscon *syscon = node_to_syscon(dev->of_node);

    if (VMM_IS_ERR(syscon)) {
        return VMM_PTR_ERR(syscon);
    }

    vmm_device_driver_set_data(dev, syscon);

    return VMM_OK;
}

/**
 * @brief syscon 驱动移除
 *
 * @details 取出驱动私有数据并调用 of_syscon_unregister() 释放该 syscon。
 *
 * @param[in] dev 待移除的设备
 *
 * @return 始终返回 VMM_OK
 */

static int syscon_remove(vmm_device_t *dev)
{
    struct syscon *syscon = vmm_device_driver_get_data(dev);

    of_syscon_unregister(syscon);

    return VMM_OK;
}

static const struct vmm_device_tree_nodeid syscon_match[] = {
    {
     .compatible = "syscon",
     },
    {},
};

static vmm_driver_t syscon_driver = {
    .name        = "syscon",
    .match_table = syscon_match,
    .probe       = syscon_probe,
    .remove      = syscon_remove,
};

/**
 * @brief syscon 驱动模块初始化
 *
 * @details 向设备驱动框架注册 syscon_driver，匹配 compatible 为 "syscon" 的节点。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init syscon_init(void)
{
    return vmm_device_driver_register_driver(&syscon_driver);
}

/**
 * @brief syscon 驱动模块卸载
 *
 * @details 从设备驱动框架注销 syscon_driver，触发已绑定设备的 remove。
 */

static void __exit syscon_exit(void)
{
    vmm_device_driver_unregister_driver(&syscon_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
