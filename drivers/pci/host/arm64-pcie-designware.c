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
 * @file arm64-pcie-designware.c
 * @brief ARM64 DesignWare PCIe 主机控制器驱动
 *
 * 基于 Synopsys DesignWare PCIe IP 的 ARM64 主机控制器平台驱动。
 * 适用于 RK3399、Marvell Armada 8K 等使用 DWC PCIe IP 的 SoC。
 *
 * 参考 Linux 内核:
 *   drivers/pci/controller/dwc/pcie-designware-plat.c
 *   Copyright (C) 2015-2016 Synopsys, Inc.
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
#include <vmm_host_io.h>
#include <vmm_modules.h>

#include "pcie-designware.h"

/** @brief 模块描述 */
#define MODULE_DESC      "ARM64 DesignWare PCIe Host Controller"
/** @brief 模块作者 */
#define MODULE_AUTHOR    "Xvisor Project"
/** @brief 模块许可证 */
#define MODULE_LICENSE   "GPL"
/** @brief 模块初始化优先级 (PCI 主机控制器优先级) */
#define MODULE_IPRIORITY (PCI_HOST_CONTROLLER_IPRIORITY)
/** @brief 模块初始化函数 */
#define MODULE_INIT      arm64_pcie_dw_init
/** @brief 模块退出函数 */
#define MODULE_EXIT      arm64_pcie_dw_exit

/**
 * @brief DWC PCIe 平台私有数据
 *
 * 保存从设备树解析出的资源和 DWC PCIe 控制器实例。
 */
struct arm64_dw_pcie {
    struct dw_pcie  pci;       /**< DWC PCIe 实例 */
    physical_addr_t dbi_phys;  /**< DBI 寄存器物理基地址 */
    physical_size_t dbi_size;  /**< DBI 寄存器区域大小 */
    physical_addr_t cfg_phys;  /**< 配置空间物理基地址 */
    physical_size_t cfg_size;  /**< 配置空间区域大小 */
    int             irq;       /**< 中断号 */
    int             num_lanes; /**< 链路宽度 */
    int             link_gen;  /**< 链路速率代数 */
};

/**
 * @brief 从设备树 "ranges" 属性解析 PCI 地址空间
 *
 * 解析标准 PCI ranges 属性，提取 I/O 和 MEM 地址转换信息。
 * ranges 格式: <pci_flags pci_addr cpu_addr size>
 *
 * @param node       设备树节点
 * @param io_start   [out] I/O 空间起始地址
 * @param mem_start  [out] MEM 空间起始地址
 */
static void arm64_pcie_dw_parse_ranges(vmm_device_tree_node_t *node, physical_addr_t *io_start, physical_addr_t *mem_start)
{
    u32 ranges[14];
    int rc;

    /* 默认值 */
    *io_start  = 0x1000;
    *mem_start = 0x40000000;

    /* 尝试读取 ranges 属性 (7 个 u32: 1个标准 PCI ranges entry) */
    rc         = vmm_device_tree_read_u32_array(node, "ranges", ranges, 7);
    if (rc) {
        return;
    }

    /* ranges[0] = flags, ranges[1..2] = pci_addr, ranges[3..4] = cpu_addr,
     * ranges[5..6] = size */
    if (ranges[0] == 0x81000000) {
        /* I/O space */
        *io_start = ((physical_addr_t)ranges[3] << 32) | ranges[4];
    } else if (ranges[0] == 0x82000000) {
        /* Non-prefetchable MEM */
        *mem_start = ((physical_addr_t)ranges[3] << 32) | ranges[4];
    }
}

/**
 * @brief 探测设备树中的单个 DWC PCIe 节点
 *
 * 从设备树节点读取 DWC PCIe 控制器的配置并初始化:
 *  1. 读取 "reg" 属性获取 DBI 寄存器基地址
 *  2. 读取 "bus-range" 获取总线号范围
 *  3. 初始化 DWC PCIe 结构体并调用 dw_pcie_host_init()
 *  4. 创建 ECAM 配置空间窗口
 *  5. 扫描 PCI 根总线
 *
 * @param node  设备树节点
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static int __init arm64_pcie_dw_probe_node(vmm_device_tree_node_t *node)
{
    struct arm64_dw_pcie     *adwp;
    struct pci_config_window *cfg;
    struct pci_bus           *bus;
    struct resource           cfgres;
    struct resource           busr;
    physical_addr_t           reg_addr, reg_size;
    physical_addr_t           io_start, mem_start;
    uint32_t                  bus_range[2];
    uint32_t                  num_lanes = 1;
    uint32_t                  link_gen  = 0;
    int                       rc;
    LIST_HEAD(resources);

    if (!node) {
        return VMM_ERR_NOT_FOUND;
    }

    /* 分配平台私有数据 */
    adwp = vmm_zalloc(sizeof(*adwp));
    if (!adwp) {
        return VMM_ERR_NO_MEMORY;
    }

    /* 从 "reg" 属性读取 DBI 寄存器基地址 */
    rc = vmm_device_tree_regaddr(node, &reg_addr, 0);
    if (rc) {
        printk(KERN_ERR "DWC PCIe: missing \"reg\" property\n");
        vmm_free(adwp);
        return VMM_ERR_INVALID;
    }

    rc = vmm_device_tree_regsize(node, &reg_size, 0);
    if (rc) {
        printk(KERN_ERR "DWC PCIe: missing \"reg\" size\n");
        vmm_free(adwp);
        return VMM_ERR_INVALID;
    }

    adwp->dbi_phys     = reg_addr;
    adwp->dbi_size     = reg_size;

    /* 映射 DBI 寄存器空间 */
    adwp->pci.dbi_base = vmm_ioremap(reg_addr, reg_size);
    if (!adwp->pci.dbi_base) {
        printk(KERN_ERR "DWC PCIe: failed to map DBI 0x%llx\n", (unsigned long long)reg_addr);
        vmm_free(adwp);
        return VMM_ERR_IO;
    }
    adwp->pci.dbi_phys_addr = reg_addr;

    /* 读取 ATU 基地址 (默认在 DBI 之后) */
    adwp->pci.atu_base      = adwp->pci.dbi_base + DEFAULT_DBI_ATU_OFFSET;
    adwp->pci.atu_size      = SZ_4K;

    /* 从 "bus-range" 属性读取总线范围 */
    bus_range[0]            = 0;
    bus_range[1]            = 255;
    vmm_device_tree_read_u32_array(node, "bus-range", bus_range, 2);

    /* 读取 "num-lanes" */
    vmm_device_tree_read_u32(node, "num-lanes", &num_lanes);

    /* 读取 "max-link-speed" (可选) */
    vmm_device_tree_read_u32(node, "max-link-speed", &link_gen);

    /* 初始化 DWC PCIe 实例 */
    adwp->pci.num_lanes      = num_lanes;
    adwp->pci.max_link_speed = link_gen;
    adwp->pp.num_lanes       = num_lanes;
    adwp->pp.link_gen        = link_gen;

    /* 解析 ranges */
    arm64_pcie_dw_parse_ranges(node, &io_start, &mem_start);

    /* 初始化 DWC PCIe 主机控制器 */
    rc = dw_pcie_host_init(&adwp->pp);
    if (rc) {
        printk(KERN_ERR "DWC PCIe: host init failed (%d)\n", rc);
        vmm_iounmap(adwp->pci.dbi_base);
        vmm_free(adwp);
        return rc;
    }

    /* 设置 ECAM 配置空间资源 */
    memset(&cfgres, 0, sizeof(cfgres));
    cfgres.start = reg_addr;
    cfgres.end   = reg_addr + reg_size - 1;
    cfgres.flags = IORESOURCE_MEM;
    cfgres.name  = "PCIe ECAM";

    /* 设置总线范围资源 */
    memset(&busr, 0, sizeof(busr));
    busr.start = bus_range[0];
    busr.end   = bus_range[1];
    busr.flags = IORESOURCE_BUS;

    /* 创建 ECAM 配置空间窗口 */
    cfg        = pci_ecam_create(NULL, &cfgres, &busr, &pci_generic_ecam_ops);
    if (IS_ERR(cfg)) {
        printk(KERN_ERR "DWC PCIe: failed to create ECAM\n");
        vmm_iounmap(adwp->pci.dbi_base);
        vmm_free(adwp);
        return PTR_ERR(cfg);
    }

    /* 扫描 PCI 根总线 */
    bus = pci_scan_root_bus(NULL, bus_range[0], (struct pci_ops *)&pci_generic_ecam_ops.pci_ops, cfg, &resources);
    if (!bus) {
        printk(KERN_ERR "DWC PCIe: failed to scan root bus\n");
        pci_ecam_free(cfg);
        pci_free_resource_list(&resources);
        vmm_iounmap(adwp->pci.dbi_base);
        vmm_free(adwp);
        return VMM_ERR_INVALID;
    }

    bus->sysdata = cfg;

    /* 添加总线上的设备 */
    pci_bus_add_devices(bus);

    printk(KERN_INFO "DWC PCIe: probed (bus %u-%u, lanes=%u, gen=%u)\n", (unsigned)bus_range[0], (unsigned)bus_range[1], num_lanes, link_gen);

    return VMM_OK;
}

/**
 * @brief ARM64 DWC PCIe 主机控制器探测函数
 *
 * 在设备树中搜索 DWC PCIe 兼容节点并初始化。
 * 支持的兼容字符串:
 *   - "snps,dw-pcie"         — 标准 DWC PCIe RC
 *   - "marvell,armada8k-pcie" — Marvell Armada 8K
 *   - "rockchip,rk3399-pcie" — Rockchip RK3399
 *
 * @param dev  xvisor 设备 (当前未使用)
 * @return 始终返回 VMM_OK
 */
static int arm64_pcie_dw_probe(vmm_device_t *dev)
{
    vmm_device_tree_node_t *node        = NULL;
    int                     found       = 0;

    static const char *compat_strings[] = {"snps,dw-pcie", "marvell,armada8k-pcie", "rockchip,rk3399-pcie", NULL};

    for (int i = 0; compat_strings[i]; i++) {
        node = NULL;
        while ((node = vmm_device_tree_find_compatible(node, "pci", compat_strings[i])) != NULL) {
            arm64_pcie_dw_probe_node(node);
            vmm_device_tree_dref_node(node);
            found = 1;
        }
    }

    /* 回退: 使用设备 ID 匹配表查找 */
    if (!found) {
        node = vmm_device_tree_find_matching(NULL, arm64_pcie_dw_devid_table);
        while (node) {
            arm64_pcie_dw_probe_node(node);
            vmm_device_tree_dref_node(node);
            node = vmm_device_tree_find_matching(node, arm64_pcie_dw_devid_table);
        }
    }

    return VMM_OK;
}

/** @brief ARM64 DWC PCIe 设备 ID 匹配表 */
static struct vmm_device_tree_nodeid arm64_pcie_dw_devid_table[] = {
    {.type = "pci", .compatible = "snps,dw-pcie"},
    {.type = "pci", .compatible = "marvell,armada8k-pcie"},
    {.type = "pci", .compatible = "rockchip,rk3399-pcie"},
    {/* end of list */},
};

/** @brief ARM64 DWC PCIe 驱动实例 */
static vmm_driver_t arm64_pcie_dw_driver = {
    .name        = "arm64_pcie_designware",
    .match_table = arm64_pcie_dw_devid_table,
    .probe       = arm64_pcie_dw_probe,
};

/** @brief 模块初始化: 注册 ARM64 DWC PCIe 驱动 */
static int __init arm64_pcie_dw_init(void)
{
    return vmm_device_driver_register_driver(&arm64_pcie_dw_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit arm64_pcie_dw_exit(void)
{
    vmm_device_driver_unregister_driver(&arm64_pcie_dw_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
