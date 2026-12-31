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
 * @file pci-arm.h
 * @brief ARM/ARM64 PCI 架构支持头文件
 *
 * 声明 ARM/ARM64 架构特定的 PCI 操作、总线和初始化函数。
 * ARM64 平台上 PCI 配置空间访问通过 ECAM 机制实现。
 */

#ifndef _ARCH_ARM_PCI_H
#define _ARCH_ARM_PCI_H

#include <linux/types.h>

struct pci_bus;
struct pci_dev;

/**
 * @brief ARM PCI 根总线操作集
 *
 * 定义 ARM 平台 PCI 根总线的配置空间读写操作。
 */
extern struct pci_ops pci_root_ops;

/**
 * @brief 扫描 PCI 根总线
 *
 * 在 ARM64 上，此函数通常在主机控制器驱动设置 ECAM 窗口后调用，
 * 创建并扫描指定总线号的 PCI 根总线。
 *
 * @param busnum  要扫描的 PCI 总线号
 * @return 成功返回 pci_bus 指针，失败返回 NULL
 */
struct pci_bus *pcibios_scan_root(int busnum);

/**
 * @brief ARM PCI 子系统初始化
 *
 * 执行 ARM 架构特定的 PCI 初始化操作，包括资源调查和分配。
 * 在 ARM64 上，主要的初始化工作由 ECAM 主机控制器驱动完成。
 *
 * @return 成功返回 0，失败返回负数错误码
 */
int __init pcibios_init(void);

/**
 * @brief ARM PCI 资源调查
 *
 * 遍历所有根总线，分配和声明 PCI 设备所需的内存和 I/O 资源。
 */
void __init pcibios_resource_survey(void);

#endif /* _ARCH_ARM_PCI_H */
