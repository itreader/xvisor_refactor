/**
 * Copyright (c) 2014 Himanshu Chauhan.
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
 * @file pci.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * Only the required structures have been taken from Linux.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 */
#ifndef __ASM_PCI_H
#define __ASM_PCI_H

#include <arch_pci.h>
#include <vmm_types.h>

/** @brief PCI BIOS 最小 I/O 端口地址，架构特定实现提供具体值 */
#define PCIBIOS_MIN_IO  (pci_io_start)
/** @brief PCI BIOS 最小内存地址，架构特定实现提供具体值 */
#define PCIBIOS_MIN_MEM (pci_mem_start)

/**
 * @brief PCI 系统数据
 *
 * 存储每个 PCI 域的系统特定信息。此结构体作为 PCI 子系统的
 * 架构相关数据容器，不同架构可包含不同的扩展字段。
 */
struct pci_sysdata {
    int domain; /**<  PCI 域号 */
    int node;   /**<  NUMA 节点号 */
#if 0
    struct acpi_device *companion;  /**<  ACPI 伴侣设备 (预留) */
#endif
#ifdef CONFIG_X86_64
    void *iommu; /**<  IOMMU 私有数据 (仅 x86_64) */
#endif
#ifdef CONFIG_ARMV8
    void *cfg;   /**<  ECAM 配置窗口指针 (仅 ARM64，指向 struct pci_config_window) */
#endif
};

#ifdef CONFIG_X86
/**
 * @brief x86 BIOS 设置数据结构体 (占位)
 *
 * x86 架构上 BIOS 传递的附加设置数据容器。
 * 当前为空结构体占位符。
 */
struct setup_data {
};

/**
 * @brief x86 PCI 设置 ROM 结构体
 *
 * 描述通过 BIOS 设置数据传递的 PCI Option ROM 信息，
 * 包括设备标识、地址空间和 PCI 定位信息。
 */
struct pci_setup_rom {
    struct setup_data data;       /**<  设置数据基类 */
    uint16_t          vendor;     /**<  PCI 厂商 ID */
    uint16_t          devid;      /**<  PCI 设备 ID */
    uint64_t          pcilen;     /**<  ROM 数据长度 */
    uint64_t          segment;    /**<  PCI 段号 */
    uint64_t          bus;        /**<  PCI 总线号 */
    uint64_t          device;     /**<  PCI 设备号 */
    uint64_t          function;   /**<  PCI 功能号 */
    uint8_t           romdata[0]; /**<  ROM 数据起始位置 (可变长) */
};

/** @brief PCI IRQ 路由控制变量，用于控制 PCI IRQ 分配策略 */
extern int pci_routeirq;
#endif /* CONFIG_X86 */

#endif /* __ASM_PCI_H */
