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
 * @file pci-ecam.h
 * @brief PCI ECAM (Enhanced Configuration Access Mechanism) support
 *
 * Derived from Linux kernel:
 * Copyright 2016 Broadcom
 * SPDX-License-Identifier: GPL-2.0
 */
#ifndef DRIVERS_PCI_ECAM_H
#define DRIVERS_PCI_ECAM_H

#include <linux/pci.h>
#include <linux/ioport.h>

/**
 * @defgroup pci_ecam PCI ECAM (增强型配置访问机制)
 * @ingroup pci
 * @brief PCI Express 增强型配置访问机制 (ECAM) 相关定义与接口
 *
 * ECAM 是 PCI Express 规范中定义的标准化配置空间访问方式，
 * 通过将整个 PCI 配置空间映射到内存地址来实现高效的配置读写。
 * ARM64 平台使用 ECAM 作为标准的 PCI 配置空间访问机制。
 *
 * 参考: PCI Express Base Specification, Revision 5.0, Version 1.0,
 *       Section 7.2.2, Table 7-1, p. 677.
 * @{
 */

/** @brief 总线号在 ECAM 地址中的位偏移 */
#define PCIE_ECAM_BUS_SHIFT                 20
/** @brief 设备号和功能号在 ECAM 地址中的位偏移 */
#define PCIE_ECAM_DEVFN_SHIFT               12

/** @brief 总线号掩码 (8位, 最多256条总线) */
#define PCIE_ECAM_BUS_MASK                  0xff
/** @brief 设备号+功能号掩码 (8位, 最多256个设备功能组合) */
#define PCIE_ECAM_DEVFN_MASK                0xff
/** @brief 寄存器偏移掩码 (12位, 限制偏移量最大为4KB) */
#define PCIE_ECAM_REG_MASK                  0xfff

/**
 * @brief 从总线号计算 ECAM 地址中的总线部分偏移
 * @param x 总线号
 * @return 总线号左移后的地址偏移值
 */
#define PCIE_ECAM_BUS(x)                    (((x) & PCIE_ECAM_BUS_MASK) << PCIE_ECAM_BUS_SHIFT)

/**
 * @brief 从设备号+功能号计算 ECAM 地址中的设备功能部分偏移
 * @param x 设备号和功能号的编码值 (devfn)
 * @return 设备功能号左移后的地址偏移值
 */
#define PCIE_ECAM_DEVFN(x)                  (((x) & PCIE_ECAM_DEVFN_MASK) << PCIE_ECAM_DEVFN_SHIFT)

/**
 * @brief 计算 ECAM 地址中的寄存器偏移部分
 * @param x 配置空间内的寄存器偏移地址
 * @return 掩码后的寄存器偏移值 (最大 0xfff)
 */
#define PCIE_ECAM_REG(x)                    ((x) & PCIE_ECAM_REG_MASK)

/**
 * @brief 计算 ECAM 配置空间的字节偏移地址
 *
 * 将总线号、设备功能号和寄存器偏移组合为完整的 ECAM 配置空间地址偏移。
 *
 * @param bus    PCI 总线号
 * @param devfn  设备号和功能号的编码值
 * @param where  配置空间内的寄存器偏移
 * @return 完整的 ECAM 配置空间字节偏移地址
 */
#define PCIE_ECAM_OFFSET(bus, devfn, where) (PCIE_ECAM_BUS(bus) | PCIE_ECAM_DEVFN(devfn) | PCIE_ECAM_REG(where))

struct pci_config_window;

/**
 * @brief PCI ECAM 操作结构体
 *
 * 封装了一个 PCI 控制器的 ECAM 相关操作，包括总线地址移位值、
 * PCI 配置空间读写操作集以及可选的初始化回调。
 */
struct pci_ecam_ops {
    /** @brief 配置窗口地址移位值，决定每个总线占用的地址空间大小 */
    unsigned int   bus_shift;
    /** @brief PCI 配置空间读写操作集 */
    struct pci_ops pci_ops;
    /** @brief ECAM 初始化回调 (可选, 为 NULL 时跳过) */
    int (*init)(struct pci_config_window *);
};

/**
 * @brief PCI ECAM 配置空间窗口结构体
 *
 * 保存 ECAM 配置空间的内存映射信息，包括物理资源范围、总线范围、
 * 地址移位参数和 ioremap 映射后的虚拟地址。
 * 对于使用 ECAM 的 PCI 控制器，此结构体通常作为 bus->sysdata 使用。
 *
 * 在 64 位系统 (如 ARM64) 上使用单一映射 (win) 覆盖整个配置空间；
 * 在 32 位系统上可使用逐总线映射 (winp)。
 */
struct pci_config_window {
    /** @brief ECAM 配置空间对应的物理内存资源 */
    struct resource            res;
    /** @brief 此 ECAM 窗口覆盖的 PCI 总线号范围 */
    struct resource            busr;
    /** @brief 地址移位值，决定每条总线占用的地址空间大小 */
    unsigned int               bus_shift;
    /** @brief 控制器私有数据指针 */
    void                      *priv;
    /** @brief 关联的 ECAM 操作集 */
    const struct pci_ecam_ops *ops;

    /** @brief ioremap 映射后的虚拟地址 */
    union {
        void __iomem  *win;  /**<  64 位系统: 单一映射覆盖整个配置空间 */
        void __iomem **winp; /**<  32 位系统: 逐总线的独立映射数组 */
    };
    /** @brief 提供 ECAM 资源的父设备 */
    struct device *parent;
};

/**
 * @brief 创建 PCI ECAM 配置空间窗口
 *
 * 分配并初始化一个 pci_config_window 结构体，对指定的物理地址范围
 * 执行 ioremap 映射，并请求内存资源。在 64 位系统上使用单一映射。
 *
 * @param dev     提供 ECAM 资源的父设备 (可为 NULL)
 * @param cfgres  ECAM 配置空间的物理地址资源范围
 * @param busr    此 ECAM 窗口覆盖的 PCI 总线号范围
 * @param ops     ECAM 操作集 (包含 bus_shift 和 pci_ops)
 * @return 成功返回 pci_config_window 指针，失败返回 ERR_PTR 编码的错误
 */
struct pci_config_window *pci_ecam_create(struct device *dev, struct resource *cfgres, struct resource *busr, const struct pci_ecam_ops *ops);

/**
 * @brief 释放 PCI ECAM 配置空间窗口
 *
 * 解除 ioremap 映射、释放内存资源并释放 pci_config_window 结构体。
 *
 * @param cfg  要释放的 ECAM 配置窗口
 */
void pci_ecam_free(struct pci_config_window *cfg);

/**
 * @brief ECAM map_bus 回调实现
 *
 * 当 bus->sysdata 为 pci_config_window 实例时，将给定的总线号、
 * 设备功能号和寄存器偏移映射为虚拟地址，供 pci_generic_config_read/write 使用。
 *
 * @param bus    PCI 总线
 * @param devfn  设备号和功能号的编码值
 * @param where  配置空间内的寄存器偏移
 * @return 成功返回映射后的虚拟地址，无效参数返回 NULL
 */
void __iomem *pci_ecam_map_bus(struct pci_bus *bus, unsigned int devfn, int where);

/** @brief 通用 ECAM 操作集 (使用标准 PCIE_ECAM_BUS_SHIFT) */
extern const struct pci_ecam_ops pci_generic_ecam_ops;

/** @} */ /* end of pci_ecam group */

#endif    /* DRIVERS_PCI_ECAM_H */
