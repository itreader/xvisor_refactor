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
 * @file pci-common.c
 * @brief ARM/ARM64 PCI architecture support
 *
 * Provides the architecture-specific PCI hooks for ARM/ARM64 platforms.
 * On ARM64, PCI config space access uses ECAM (Enhanced Configuration
 * Access Mechanism) via memory-mapped I/O, not x86-style I/O ports.
 *
 * Derived from Linux kernel:
 * Code borrowed from powerpc/kernel/pci-common.c
 * Copyright (C) 2003 Anton Blanchard <anton@au.ibm.com>, IBM
 * Copyright (C) 2014 ARM Ltd.
 */

#include <linux/errno.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/slab.h>

#include "pci-arm.h"

/**
 * @brief ARM 平台默认 PCI I/O 端口起始地址
 *
 * 可通过板级特定代码或设备树解析覆盖。
 */
physical_addr_t pci_io_start  = 0x1000ull;

/**
 * @brief ARM 平台默认 PCI 内存空间起始地址
 *
 * 0x40000000 是典型的 ARM PCI 内存基址。
 * 可通过板级特定代码或设备树解析覆盖。
 */
physical_addr_t pci_mem_start = 0x40000000ull;

/**
 * @brief ARM64 平台 PCI 配置空间原始读取
 *
 * 委托给总线特定的操作集 (通常为 ECAM) 执行配置空间读取。
 * 类似于 Linux ARM64 的实现，原始访问通过 pci_bus ops 完成。
 *
 * @param domain PCI 域号
 * @param bus    PCI 总线号
 * @param devfn  设备号和功能号的编码值
 * @param reg    配置空间内的寄存器偏移
 * @param len    读取长度 (1/2/4 字节)
 * @param val    输出参数，存储读取到的值
 * @return PCIBIOS_SUCCESSFUL 成功, PCIBIOS_DEVICE_NOT_FOUND 总线未找到
 */
int raw_pci_read(uint32_t domain, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t *val)
{
    struct pci_bus *b = pci_find_bus(domain, bus);

    if (!b) {
        return PCIBIOS_DEVICE_NOT_FOUND;
    }

    return b->ops->read(b, devfn, reg, len, val);
}

/**
 * @brief ARM64 平台 PCI 配置空间原始写入
 *
 * 委托给总线特定的操作集 (通常为 ECAM) 执行配置空间写入。
 *
 * @param domain PCI 域号
 * @param bus    PCI 总线号
 * @param devfn  设备号和功能号的编码值
 * @param reg    配置空间内的寄存器偏移
 * @param len    写入长度 (1/2/4 字节)
 * @param val    要写入的值
 * @return PCIBIOS_SUCCESSFUL 成功, PCIBIOS_DEVICE_NOT_FOUND 总线未找到
 */
int raw_pci_write(uint32_t domain, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t val)
{
    struct pci_bus *b = pci_find_bus(domain, bus);

    if (!b) {
        return PCIBIOS_DEVICE_NOT_FOUND;
    }

    return b->ops->write(b, devfn, reg, len, val);
}

/**
 * @brief PCI 总线架构特定修复
 *
 * 在每条总线探测后、检查其子设备之前调用。
 * ARM64 上读取桥接器基址并执行最小修复。
 *
 * @param bus  PCI 总线
 */
void pcibios_fixup_bus(struct pci_bus *bus)
{
    pci_read_bridge_bases(bus);
}

/**
 * @brief 检查是否应重新分配所有 PCI 总线号
 *
 * ARM64 上始终返回 1，因为固件通常不会完成完整的总线分配。
 *
 * @return 始终返回 1 (重新分配所有总线号)
 */
uint32_t pcibios_assign_all_busses(void)
{
    return 1;
}

/**
 * @brief PCI 资源对齐
 *
 * ARM 上 I/O 资源没有 x86 的约束 (无 ISA 镜像问题)，
 * 内存资源按正常方式对齐。
 *
 * @param data   调用者数据
 * @param res    资源
 * @param size   资源大小
 * @param align  对齐要求
 * @return 对齐后的起始地址
 */
resource_size_t pcibios_align_resource(void *data, const struct resource *res, resource_size_t size, resource_size_t align)
{
    resource_size_t start = res->start;

    if (res->flags & IORESOURCE_IO) {
        /* ARM I/O 空间是内存映射的，无需特殊对齐 */
    }

    return start;
}

/**
 * @brief 启用 PCI 设备
 *
 * ARM64 上仅启用资源，IRQ 路由通常由设备树描述的
 * 中断控制器 (GIC) 处理。
 *
 * @param dev   PCI 设备
 * @param mask  要启用的 BAR 资源掩码
 * @return 成功返回 0，失败返回负数错误码
 */
int pcibios_enable_device(struct pci_dev *dev, int mask)
{
    int err;

    if ((err = pci_enable_resources(dev, mask)) < 0) {
        return err;
    }

    return 0;
}

/**
 * @brief 禁用 PCI 设备
 *
 * ARM64 上通常为空操作，IRQ 管理由中断控制器处理。
 *
 * @param dev  PCI 设备
 */
void pcibios_disable_device(struct pci_dev *dev)
{
    /* ARM64 上无需额外操作 */
}

void pcibios_allocate_bus_resources(struct pci_bus *bus);

/**
 * @brief PCI 资源调查
 *
 * 遍历所有根总线并分配资源。
 */
void __init pcibios_resource_survey(void)
{
    struct pci_bus *bus;

    list_for_each_entry(bus, &pci_root_buses, node)
    {
        pcibios_allocate_bus_resources(bus);
    }
}

/**
 * @brief ARM 架构特定的 PCI 初始化
 *
 * ARM64 上主要的初始化工作由 ECAM 主机控制器驱动完成，
 * 此函数执行剩余的 PCI 子系统初始化。
 *
 * @return 始终返回 0 (成功)
 */
int __init pcibios_init(void)
{
    pcibios_resource_survey();
    return 0;
}

/**
 * @brief 分配 PCI 桥接器窗口资源
 *
 * 遍历桥接器资源窗口 (PCI_BRIDGE_RESOURCES 到 PCI_NUM_RESOURCES)，
 * 为每个未分配的资源请求分配。
 *
 * @param dev  PCI 桥接器设备
 */
static void pcibios_allocate_bridge_resources(struct pci_dev *dev)
{
    int              idx;
    struct resource *r;

    for (idx = PCI_BRIDGE_RESOURCES; idx < PCI_NUM_RESOURCES; idx++) {
        r = &dev->resource[idx];

        if (!r->flags) {
            continue;
        }

        if (r->parent) { /* 已分配，跳过 */
            continue;
        }

        if (!r->start || pci_claim_resource(dev, idx) < 0) {
            r->start = r->end = 0;
            r->flags          = 0;
        }
    }
}

/**
 * @brief 递归分配 PCI 总线资源
 *
 * 先分配当前总线的桥接器资源，然后递归处理子总线。
 *
 * @param bus  PCI 总线
 */
void pcibios_allocate_bus_resources(struct pci_bus *bus)
{
    struct pci_bus *child;

    if (bus->self) {
        pcibios_allocate_bridge_resources(bus->self);
    }

    list_for_each_entry(child, &bus->children, node) pcibios_allocate_bus_resources(child);
}

/**
 * @brief 扫描 PCI 根总线
 *
 * ARM64 上，此函数通常在主机控制器驱动设置 ECAM 窗口后调用。
 *
 * @param busnum  要扫描的总线号
 * @return 成功返回 pci_bus 指针，失败返回 NULL
 */
struct pci_bus *pcibios_scan_root(int busnum)
{
    struct pci_bus *bus;
    LIST_HEAD(resources);

    printk(KERN_DEBUG "PCI: Probing PCI hardware (bus %02x)\n", busnum);

    bus = pci_scan_root_bus(NULL, busnum, &pci_root_ops, NULL, &resources);
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!bus) {
        pci_free_resource_list(&resources);
    }

    return bus;
}
