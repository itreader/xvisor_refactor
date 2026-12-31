/**
 * Copyright (c) 2024 Xvisor Project.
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
 * @file arm64-pci-host-generic.c
 * @brief Generic PCI host controller driver for ARM64 platforms
 *
 * Simple, generic PCI host controller driver targeting firmware-initialised
 * systems and virtual machines (e.g. the PCI emulation provided by kvmtool).
 *
 * Derived from Linux kernel:
 * Copyright (C) 2014 ARM Limited
 * Author: Will Deacon <will.deacon@arm.com>
 * SPDX-License-Identifier: GPL-2.0
 */

#include <linux/device.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/pci-ecam.h>
#include <linux/slab.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>

/** @brief 模块描述 */
#define MODULE_DESC      "ARM64 Generic PCI Host Controller"
/** @brief 模块作者 */
#define MODULE_AUTHOR    "Xvisor Project"
/** @brief 模块许可证 */
#define MODULE_LICENSE   "GPL"
/** @brief 模块初始化优先级 (PCI 主机控制器优先级) */
#define MODULE_IPRIORITY (PCI_HOST_CONTROLLER_IPRIORITY)
/** @brief 模块初始化函数 */
#define MODULE_INIT      arm64_pci_host_init
/** @brief 模块退出函数 */
#define MODULE_EXIT      arm64_pci_host_exit

/**
 * @brief 探测设备树中的单个 PCI 主机控制器节点
 *
 * 从设备树节点读取 ECAM 配置信息并初始化 PCI 主机控制器:
 *  1. 读取 "reg" 属性获取 ECAM 寄存器基地址和大小
 *  2. 读取 "bus-range" 属性获取总线号范围 (默认 0-255)
 *  3. 创建 ECAM 配置空间窗口
 *  4. 扫描 PCI 根总线并添加设备
 *
 * @param node  设备树节点
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static int __init arm64_pci_host_probe_node(vmm_device_tree_node_t *node)
{
    struct pci_config_window *cfg;
    struct pci_bus           *bus;
    struct resource           cfgres;
    struct resource           busr;
    physical_addr_t           reg_addr;
    physical_size_t           reg_size;
    uint32_t                  bus_range[2];
    int                       rc;
    LIST_HEAD(resources);

    if (!node) {
        return VMM_ERR_NOT_FOUND;
    }

    /* 从 "reg" 属性读取 ECAM 寄存器基地址 */
    rc = vmm_device_tree_regaddr(node, &reg_addr, 0);
    if (rc) {
        printk(KERN_ERR "PCI: missing or malformed \"reg\" property\n");
        return VMM_ERR_INVALID;
    }

    rc = vmm_device_tree_regsize(node, &reg_size, 0);
    if (rc) {
        printk(KERN_ERR "PCI: missing or malformed \"reg\" property (size)\n");
        return VMM_ERR_INVALID;
    }

    /* 从 "bus-range" 属性读取总线范围，默认 0-255 */
    bus_range[0] = 0;
    bus_range[1] = 255;
    vmm_device_tree_read_u32_array(node, "bus-range", bus_range, 2);

    /* 设置 ECAM 配置空间资源 */
    memset(&cfgres, 0, sizeof(cfgres));
    cfgres.start = reg_addr;
    cfgres.end   = reg_addr + reg_size - 1;
    cfgres.flags = IORESOURCE_MEM;
    cfgres.name  = "PCI ECAM";

    /* 设置总线范围资源 */
    memset(&busr, 0, sizeof(busr));
    busr.start = bus_range[0];
    busr.end   = bus_range[1];
    busr.flags = IORESOURCE_BUS;

    /* 创建 ECAM 配置空间窗口 */
    cfg        = pci_ecam_create(NULL, &cfgres, &busr, &pci_generic_ecam_ops);
    if (IS_ERR(cfg)) {
        printk(KERN_ERR "PCI: failed to create ECAM window\n");
        return PTR_ERR(cfg);
    }

    /* 从设备树 "ranges" 属性添加总线内存资源 */
    /* 为简化实现，扫描总线时不预先填充资源，
     * PCI 核心会处理 BAR 分配。
     */

    /* 扫描 PCI 根总线 */
    bus = pci_scan_root_bus(NULL, bus_range[0], (struct pci_ops *)&pci_generic_ecam_ops.pci_ops, cfg, &resources);
    if (!bus) {
        printk(KERN_ERR "PCI: failed to scan root bus\n");
        pci_ecam_free(cfg);
        pci_free_resource_list(&resources);
        return VMM_ERR_INVALID;
    }

    bus->sysdata = cfg;

    /* 添加总线上的设备 */
    pci_bus_add_devices(bus);

    printk(KERN_INFO "PCI: ARM64 generic host controller probed (bus %u-%u)\n", (unsigned)bus_range[0], (unsigned)bus_range[1]);

    return VMM_OK;
}

/**
 * @brief ARM64 通用 PCI 主机控制器探测函数
 *
 * 在设备树中搜索 PCI 主机控制器节点。查找与常见 ECAM 兼容字符串
 * 匹配的节点:
 *   - "pci-host-ecam-generic": PCIe ECAM 标准兼容
 *   - "pci-host-cam-generic":  传统 CAM 兼容
 *   - "arm,vexpress-v2p-ca15": ARM Versatile Express
 *
 * @param dev  xvisor 设备 (当前未使用)
 * @return 始终返回 VMM_OK
 */
static int arm64_pci_host_probe(vmm_device_t *dev)
{
    vmm_device_tree_node_t *node        = NULL;
    int                     found       = 0;

    static const char *compat_strings[] = {"pci-host-ecam-generic", "pci-host-cam-generic", "arm,vexpress-v2p-ca15", NULL};

    for (int i = 0; compat_strings[i]; i++) {
        node = NULL;
        while ((node = vmm_device_tree_find_compatible(node, "pci", compat_strings[i])) != NULL) {
            arm64_pci_host_probe_node(node);
            vmm_device_tree_dref_node(node);
            found = 1;
        }
    }

    /* 回退: 使用设备 ID 匹配表查找 */
    if (!found) {
        node = vmm_device_tree_find_matching(NULL, arm64_pci_host_devid_table);
        while (node) {
            arm64_pci_host_probe_node(node);
            vmm_device_tree_dref_node(node);
            node = vmm_device_tree_find_matching(node, arm64_pci_host_devid_table);
        }
    }

    return VMM_OK;
}

/** @brief ARM64 PCI 主机控制器设备 ID 匹配表 */
static struct vmm_device_tree_nodeid arm64_pci_host_devid_table[] = {
    {.type = "pci", .compatible = "pci-host-ecam-generic"},
    {.type = "pci", .compatible = "pci-host-cam-generic"},
    {/* end of list */},
};

/** @brief ARM64 PCI 主机控制器驱动实例 */
static vmm_driver_t arm64_pci_host_driver = {
    .name        = "arm64_pci_host_generic",
    .match_table = arm64_pci_host_devid_table,
    .probe       = arm64_pci_host_probe,
};

/** @brief 模块初始化: 注册 ARM64 PCI 主机控制器驱动 */
static int __init arm64_pci_host_init(void)
{
    return vmm_device_driver_register_driver(&arm64_pci_host_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit arm64_pci_host_exit(void)
{
    vmm_device_driver_unregister_driver(&arm64_pci_host_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
