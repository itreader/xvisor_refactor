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
 * @file ecam.c
 * @brief PCI ECAM (Enhanced Configuration Access Mechanism) support
 *
 * Derived from Linux kernel:
 * Copyright 2016 Broadcom
 * SPDX-License-Identifier: GPL-2.0
 */

#include <linux/device.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/pci-ecam.h>
#include <linux/slab.h>

/**
 * @brief 通用 PCI 配置空间读取 (基于 map_bus 回调)
 *
 * 通过 map_bus 回调将总线/设备/寄存器映射为虚拟地址，
 * 然后执行 MMIO 读取。支持 1/2/4 字节读取。
 *
 * @param bus    PCI 总线
 * @param devfn  设备号和功能号的编码值
 * @param where  配置空间内的寄存器偏移
 * @param size   读取大小 (1=字节, 2=字, 4=双字)
 * @param val    输出参数，存储读取到的值
 * @return PCIBIOS_SUCCESSFUL 成功, PCIBIOS_DEVICE_NOT_FOUND 设备未找到,
 *         PCIBIOS_BAD_REGISTER_NUMBER 无效寄存器大小
 */
int pci_generic_config_read(struct pci_bus *bus, uint32_t devfn, int where, int size, uint32_t *val)
{
    void __iomem *addr;

    if (!bus->ops->map_bus) {
        return PCIBIOS_DEVICE_NOT_FOUND;
    }

    addr = bus->ops->map_bus(bus, devfn, where);
    if (!addr) {
        return PCIBIOS_DEVICE_NOT_FOUND;
    }

    switch (size) {
        case 1:
            *val = readb(addr);
            break;
        case 2:
            *val = readw(addr);
            break;
        case 4:
            *val = readl(addr);
            break;
        default:
            *val = ~0;
            return PCIBIOS_BAD_REGISTER_NUMBER;
    }

    return PCIBIOS_SUCCESSFUL;
}

EXPORT_SYMBOL(pci_generic_config_read);

/**
 * @brief 通用 PCI 配置空间写入 (基于 map_bus 回调)
 *
 * 通过 map_bus 回调将总线/设备/寄存器映射为虚拟地址，
 * 然后执行 MMIO 写入。支持 1/2/4 字节写入。
 *
 * @param bus    PCI 总线
 * @param devfn  设备号和功能号的编码值
 * @param where  配置空间内的寄存器偏移
 * @param size   写入大小 (1=字节, 2=字, 4=双字)
 * @param val    要写入的值
 * @return PCIBIOS_SUCCESSFUL 成功, PCIBIOS_DEVICE_NOT_FOUND 设备未找到,
 *         PCIBIOS_BAD_REGISTER_NUMBER 无效寄存器大小
 */
int pci_generic_config_write(struct pci_bus *bus, uint32_t devfn, int where, int size, uint32_t val)
{
    void __iomem *addr;

    if (!bus->ops->map_bus) {
        return PCIBIOS_DEVICE_NOT_FOUND;
    }

    addr = bus->ops->map_bus(bus, devfn, where);
    if (!addr) {
        return PCIBIOS_DEVICE_NOT_FOUND;
    }

    switch (size) {
        case 1:
            writeb(val, addr);
            break;
        case 2:
            writew(val, addr);
            break;
        case 4:
            writel(val, addr);
            break;
        default:
            return PCIBIOS_BAD_REGISTER_NUMBER;
    }

    return PCIBIOS_SUCCESSFUL;
}

EXPORT_SYMBOL(pci_generic_config_write);

/**
 * @brief 创建 PCI ECAM 配置空间窗口
 *
 * 执行以下操作:
 *  1. 分配 pci_config_window 结构体
 *  2. 验证总线范围和资源大小
 *  3. 请求并保留 ECAM 内存资源区域
 *  4. 在 64 位系统上使用单一 ioremap 映射整个配置空间
 *  5. 调用可选的初始化回调
 *
 * @param dev     父设备 (可为 NULL)
 * @param cfgres  ECAM 物理地址资源范围
 * @param busr    PCI 总线号范围
 * @param ops     ECAM 操作集
 * @return 成功返回 pci_config_window 指针，失败返回 ERR_PTR 错误
 */
struct pci_config_window *pci_ecam_create(struct device *dev, struct resource *cfgres, struct resource *busr, const struct pci_ecam_ops *ops)
{
    unsigned int              bus_shift = ops->bus_shift;
    struct pci_config_window *cfg;
    unsigned int              bus_range, bus_range_max, bsz;
    struct resource          *conflict;
    int                       err;

    if (busr->start > busr->end) {
        return ERR_PTR(-EINVAL);
    }

    cfg = kzalloc(sizeof(*cfg), GFP_KERNEL);
    if (!cfg) {
        return ERR_PTR(-ENOMEM);
    }

    /* ECAM 兼容平台可不提供 bus_shift，使用默认值 */
    if (!bus_shift) {
        bus_shift = PCIE_ECAM_BUS_SHIFT;
    }

    cfg->parent     = dev;
    cfg->ops        = ops;
    cfg->busr.start = busr->start;
    cfg->busr.end   = busr->end;
    cfg->busr.flags = IORESOURCE_BUS;
    cfg->bus_shift  = bus_shift;
    bus_range       = resource_size(&cfg->busr);
    bus_range_max   = resource_size(cfgres) >> bus_shift;
    if (bus_range > bus_range_max) {
        bus_range     = bus_range_max;
        cfg->busr.end = cfg->busr.start + bus_range - 1;
        printk(
            KERN_WARNING "PCI: ECAM area %pR can only accommodate bus range %u-%u (reduced from %u-%u desired)\n", cfgres, (unsigned)cfg->busr.start,
            (unsigned)cfg->busr.end, (unsigned)busr->start, (unsigned)busr->end);
    }
    bsz            = 1 << bus_shift;

    cfg->res.start = cfgres->start;
    cfg->res.end   = cfgres->end;
    cfg->res.flags = IORESOURCE_MEM | IORESOURCE_BUSY;
    cfg->res.name  = "PCI ECAM";

    conflict       = request_resource_conflict(&iomem_resource, &cfg->res);
    if (conflict) {
        err = -EBUSY;
        printk(KERN_ERR "PCI: can't claim ECAM area %pR: address conflict with %s %pR\n", &cfg->res, conflict->name, conflict);
        goto err_exit;
    }

    /*
     * 在 64 位系统 (如 ARM64) 上，虚拟地址空间充足，
     * 使用单一 ioremap 映射整个配置空间。
     */
    cfg->win = ioremap(cfgres->start, (uint64_t)bus_range * bsz);
    if (!cfg->win) {
        printk(KERN_ERR "PCI: ECAM ioremap failed\n");
        err = -ENOMEM;
        goto err_exit;
    }

    if (ops->init) {
        err = ops->init(cfg);
        if (err) {
            goto err_exit;
        }
    }

    printk(
        KERN_INFO "PCI: ECAM at 0x%llx-0x%llx for bus %u-%u\n", (unsigned long long)cfg->res.start, (unsigned long long)cfg->res.end,
        (unsigned)cfg->busr.start, (unsigned)cfg->busr.end);

    return cfg;

err_exit:
    pci_ecam_free(cfg);
    return ERR_PTR(err);
}

EXPORT_SYMBOL(pci_ecam_create);

/**
 * @brief 释放 PCI ECAM 配置空间窗口
 *
 * 解除 ioremap 映射，释放内存资源，并释放结构体内存。
 *
 * @param cfg 要释放的 ECAM 配置窗口
 */
void pci_ecam_free(struct pci_config_window *cfg)
{
    if (cfg->win) {
        iounmap(cfg->win);
    }
    if (cfg->res.parent) {
        release_resource(&cfg->res);
    }
    kfree(cfg);
}

EXPORT_SYMBOL(pci_ecam_free);

/**
 * @brief ECAM 总线添加回调 (64位系统上为空操作)
 *
 * 在 64 位系统上使用单一映射，不需要为每条总线单独映射。
 *
 * @param bus PCI 总线
 * @return 始终返回 0 (成功)
 */
static int pci_ecam_add_bus(struct pci_bus *bus)
{
    /* 64 位系统使用单一映射，无需额外操作 */
    return 0;
}

/**
 * @brief ECAM 总线移除回调 (64位系统上为空操作)
 * @param bus PCI 总线
 */
static void pci_ecam_remove_bus(struct pci_bus *bus)
{
    /* 64 位系统使用单一映射，无需额外操作 */
}

/**
 * @brief ECAM map_bus 回调实现
 *
 * 将指定的总线号、设备功能号和寄存器偏移映射到 ECAM 配置窗口
 * 内的虚拟地址。此函数作为 pci_ops->map_bus 回调使用，
 * 供 pci_generic_config_read/write 调用。
 *
 * @param bus    PCI 总线 (bus->sysdata 应为 pci_config_window)
 * @param devfn  设备号和功能号的编码值
 * @param where  配置空间内的寄存器偏移
 * @return 成功返回映射后的虚拟地址，无效参数返回 NULL
 */
void __iomem *pci_ecam_map_bus(struct pci_bus *bus, unsigned int devfn, int where)
{
    struct pci_config_window *cfg         = bus->sysdata;
    unsigned int              bus_shift   = cfg->ops->bus_shift;
    unsigned int              devfn_shift = cfg->ops->bus_shift - 8;
    unsigned int              busn        = bus->number;
    void __iomem             *base;
    uint32_t                  bus_offset, devfn_offset;

    if (busn < cfg->busr.start || busn > cfg->busr.end) {
        return NULL;
    }

    busn -= cfg->busr.start;
    base = cfg->win;

    if (cfg->ops->bus_shift) {
        bus_offset   = (busn & PCIE_ECAM_BUS_MASK) << bus_shift;
        devfn_offset = (devfn & PCIE_ECAM_DEVFN_MASK) << devfn_shift;
        where &= PCIE_ECAM_REG_MASK;

        return base + (bus_offset | devfn_offset | where);
    }

    return base + PCIE_ECAM_OFFSET(busn, devfn, where);
}

EXPORT_SYMBOL(pci_ecam_map_bus);

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










const struct pci_ecam_ops pci_generic_ecam_ops = {
    .pci_ops = {
                .add_bus    = pci_ecam_add_bus,
                .remove_bus = pci_ecam_remove_bus,
                .map_bus    = pci_ecam_map_bus,
                .read       = pci_generic_config_read,
                .write      = pci_generic_config_write,
                }
};
EXPORT_SYMBOL(pci_generic_ecam_ops);
