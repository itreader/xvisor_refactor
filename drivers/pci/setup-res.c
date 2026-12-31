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
 * @file setup-res.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief PCI 设备资源分配、占用与 BAR 写回
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  drivers/pci/setup-res.c
 *
 * Extruded from code written by
 *      Dave Rusling (david.rusling@reo.mts.dec.com)
 *      David Mosberger (davidm@cs.arizona.edu)
 *  David Miller (davem@redhat.com)
 *
 * Support routines for initializing a PCI subsystem.
 */

/* fixed for multiple pci buses, 1999 Andrea Arcangeli <andrea@suse.de> */

/*
 * Nov 2000, Ivan Kokshaysky <ink@jurassic.park.msu.ru>
 *       Resource sorting
 */

#include <linux/cache.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include "pci.h"

/**
 * @brief 把资源的新地址写回设备的 BAR 寄存器
 *
 * @details 跳过未实现（flags 为空）、未分配（IORESOURCE_UNSET）与固定
 *          不可移动（IORESOURCE_PCI_FIXED）的资源。把 CPU 地址换算成
 *          总线地址并与 BAR 标志位合并后写入；ROM BAR 仅在
 *          IORESOURCE_ROM_ENABLE 置位时才写入并使能。64 位内存 BAR 写入
 *          期间临时关闭 MEMORY 译码，写完回读校验并打印错误。
 *
 * @param[in] dev   目标设备
 * @param[in] resno 资源序号
 */
void pci_update_resource(struct pci_dev *dev, int resno)
{
    struct pci_bus_region region;
    bool                  disable;
    uint16_t              cmd;
    uint32_t new, check, mask;
    int               reg;
    enum pci_bar_type type;
    struct resource  *res = dev->resource + resno;

    /*
     * Ignore resources for unimplemented BARs and unused resource slots
     * for 64 bit BARs.
     */
    if (!res->flags) {
        return;
    }

    if (res->flags & IORESOURCE_UNSET) {
        return;
    }

    /*
     * Ignore non-moveable resources.  This might be legacy resources for
     * which no functional BAR register exists or another important
     * system resource we shouldn't move around.
     */
    if (res->flags & IORESOURCE_PCI_FIXED) {
        return;
    }

    pcibios_resource_to_bus(dev->bus, &region, res);

    new = region.start | (res->flags & PCI_REGION_FLAG_MASK);

    if (res->flags & IORESOURCE_IO) {
        mask = (uint32_t)PCI_BASE_ADDRESS_IO_MASK;
    } else {
        mask = (uint32_t)PCI_BASE_ADDRESS_MEM_MASK;
    }

    reg = pci_resource_bar(dev, resno, &type);

    if (!reg) {
        return;
    }

    if (type != pci_bar_unknown) {
        if (!(res->flags & IORESOURCE_ROM_ENABLE)) {
            return;
        }

        new |= PCI_ROM_ADDRESS_ENABLE;
    }

    /*
     * We can't update a 64-bit BAR atomically, so when possible,
     * disable decoding so that a half-updated BAR won't conflict
     * with another device.
     */
    disable = (res->flags & IORESOURCE_MEM_64) && !dev->mmio_always_on;

    if (disable) {
        pci_read_config_word(dev, PCI_COMMAND, &cmd);
        pci_write_config_word(dev, PCI_COMMAND, cmd & ~PCI_COMMAND_MEMORY);
    }

    pci_write_config_dword(dev, reg, new);
    pci_read_config_dword(dev, reg, &check);

    if ((new ^ check) & mask) {
        dev_err(&dev->dev, "BAR %d: error updating (%#08x != %#08x)\n", resno, new, check);
    }

    if (res->flags & IORESOURCE_MEM_64) {
        new = region.start >> 16 >> 16;
        pci_write_config_dword(dev, reg + 4, new);
        pci_read_config_dword(dev, reg + 4, &check);

        if (check != new) {
            dev_err(&dev->dev, "BAR %d: error updating (high %#08x != %#08x)\n", resno, new, check);
        }
    }

    if (disable) {
        pci_write_config_word(dev, PCI_COMMAND, cmd);
    }
}

/**
 * @brief 为设备的某个资源占用父资源树中的区间
 *
 * @details 未分配地址的资源直接返回 -EINVAL；找到兼容的父资源后调用
 *          request_resource_conflict 占用区间，冲突时打印对端资源名并返回
 *          -EBUSY。
 *
 * @param[in] dev      目标设备
 * @param[in] resource 资源序号
 * @return 0 表示成功；-EINVAL 表示无地址或无兼容窗口；-EBUSY 表示冲突
 */
int pci_claim_resource(struct pci_dev *dev, int resource)
{
    struct resource *res = &dev->resource[resource];
    struct resource *root, *conflict;

    if (res->flags & IORESOURCE_UNSET) {
        dev_info(&dev->dev, "can't claim BAR %d %pR: no address assigned\n", resource, res);
        return -EINVAL;
    }

    root = pci_find_parent_resource(dev, res);

    if (!root) {
        dev_info(&dev->dev, "can't claim BAR %d %pR: no compatible bridge window\n", resource, res);
        return -EINVAL;
    }

    conflict = request_resource_conflict(root, res);

    if (conflict) {
        dev_info(&dev->dev, "can't claim BAR %d %pR: address conflict with %s %pR\n", resource, res, conflict->name, conflict);
        return -EBUSY;
    }

    return 0;
}

EXPORT_SYMBOL(pci_claim_resource);

/**
 * @brief 把 PCI 桥的内存窗口置为空窗口
 *
 * @details 把 MMIO Base/Limit 写成 0x0000fff0，可预取 Base/Limit 也写成
 *          空窗口形式，并清零可预取 Limit 高位、置位可预取 Base 高位。
 *
 * @param[in] dev 目标桥设备
 */
void pci_disable_bridge_window(struct pci_dev *dev)
{
    dev_info(&dev->dev, "disabling bridge mem windows\n");

    /* MMIO Base/Limit */
    pci_write_config_dword(dev, PCI_MEMORY_BASE, 0x0000fff0);

    /* Prefetchable MMIO Base/Limit */
    pci_write_config_dword(dev, PCI_PREF_LIMIT_UPPER32, 0);
    pci_write_config_dword(dev, PCI_PREF_MEMORY_BASE, 0x0000fff0);
    pci_write_config_dword(dev, PCI_PREF_BASE_UPPER32, 0xffffffff);
}

/**
 * @brief 平台钩子：查询固件为设备保存的原始 BAR 地址
 *
 * @details 默认弱实现恒返回 0，表示没有可用记录；架构代码可覆盖本函数以
 *          实现固件地址恢复。
 *
 * @param[in] dev 目标设备（默认实现未使用）
 * @param[in] idx 资源序号（默认实现未使用）
 * @return 固件地址；0 表示不可用
 */
resource_size_t __weak pcibios_retrieve_fw_addr(struct pci_dev *dev, int idx)
{
    return 0;
}

/**
 * @brief 退回使用固件分配的 BAR 地址
 *
 * @details 向平台查询原始地址，无记录则返回 -ENOMEM；把资源区间临时改为
 *          以固件地址开头的 size 大小区间，查找父资源（找不到时按 IO/内存
 *          退回根资源）并尝试占用，冲突时恢复原区间并返回 -EBUSY。
 *
 * @param[in,out] res   待恢复的资源
 * @param[in]     dev   目标设备
 * @param[in]     resno 资源序号
 * @param[in]     size  资源大小
 * @return 0 表示占用成功；否则返回负错误码
 */
static int pci_revert_fw_address(struct resource *res, struct pci_dev *dev, int resno, resource_size_t size)
{
    struct resource *root, *conflict;
    resource_size_t  fw_addr, start, end;

    fw_addr = pcibios_retrieve_fw_addr(dev, resno);

    if (!fw_addr) {
        return -ENOMEM;
    }

    start      = res->start;
    end        = res->end;
    res->start = fw_addr;
    res->end   = res->start + size - 1;

    root       = pci_find_parent_resource(dev, res);

    if (!root) {
        if (res->flags & IORESOURCE_IO) {
            root = &ioport_resource;
        } else {
            root = &iomem_resource;
        }
    }

    dev_info(&dev->dev, "BAR %d: trying firmware assignment %pR\n", resno, res);
    conflict = request_resource_conflict(root, res);

    if (conflict) {
        dev_info(&dev->dev, "BAR %d: %pR conflicts with %s %pR\n", resno, res, conflict->name, conflict);
        res->start = start;
        res->end   = end;
        return -EBUSY;
    }

    return 0;
}

/**
 * @brief 在总线上按多级优先级为资源尝试分配地址
 *
 * @details 依次尝试：与资源类型完全匹配（含预取与 64 位属性）的窗口；
 *          若资源本身是 64 位可预取，再尝试仅要求预取的窗口；最后对带
 *          预取或 64 位标志的资源放宽到任意窗口。任一次成功即返回。
 *
 * @param[in] bus   目标总线
 * @param[in] dev   目标设备
 * @param[in] resno 资源序号
 * @param[in] size  资源大小
 * @param[in] align 对齐要求
 * @return 0 表示成功；否则返回最后一次分配的错误码
 */
static int __pci_assign_resource(struct pci_bus *bus, struct pci_dev *dev, int resno, resource_size_t size, resource_size_t align)
{
    struct resource *res = dev->resource + resno;
    resource_size_t  min;
    int              ret;

    min = (res->flags & IORESOURCE_IO) ? PCIBIOS_MIN_IO : PCIBIOS_MIN_MEM;

    /*
     * First, try exact prefetching match.  Even if a 64-bit
     * prefetchable bridge window is below 4GB, we can't put a 32-bit
     * prefetchable resource in it because pbus_size_mem() assumes a
     * 64-bit window will contain no 32-bit resources.  If we assign
     * things differently than they were sized, not everything will fit.
     */
    ret = pci_bus_alloc_resource(bus, res, size, align, min, IORESOURCE_PREFETCH | IORESOURCE_MEM_64, pcibios_align_resource, dev);

    if (ret == 0) {
        return 0;
    }

    /*
     * If the prefetchable window is only 32 bits wide, we can put
     * 64-bit prefetchable resources in it.
     */
    if ((res->flags & (IORESOURCE_PREFETCH | IORESOURCE_MEM_64)) == (IORESOURCE_PREFETCH | IORESOURCE_MEM_64)) {
        ret = pci_bus_alloc_resource(bus, res, size, align, min, IORESOURCE_PREFETCH, pcibios_align_resource, dev);

        if (ret == 0) {
            return 0;
        }
    }

    /*
     * If we didn't find a better match, we can put any memory resource
     * in a non-prefetchable window.  If this resource is 32 bits and
     * non-prefetchable, the first call already tried the only possibility
     * so we don't need to try again.
     */
    if (res->flags & (IORESOURCE_PREFETCH | IORESOURCE_MEM_64)) {
        ret = pci_bus_alloc_resource(bus, res, size, align, min, 0, pcibios_align_resource, dev);
    }

    return ret;
}

/**
 * @brief 沿透明桥向上逐级尝试分配资源
 *
 * @details 先在设备所在总线分配；失败且当前总线之后是透明桥时上移到父
 *          总线重试，直到成功或遇到不透明桥、根总线。
 *
 * @param[in] dev       目标设备
 * @param[in] resno     资源序号
 * @param[in] size      资源大小
 * @param[in] min_align 最小对齐
 * @return 0 表示成功；否则返回最后一次分配的错误码
 */
static int _pci_assign_resource(struct pci_dev *dev, int resno, resource_size_t size, resource_size_t min_align)
{
    struct pci_bus *bus;
    int             ret;

    bus = dev->bus;

    while ((ret = __pci_assign_resource(bus, dev, resno, size, min_align))) {
        if (!bus->parent || !bus->self->transparent) {
            break;
        }

        bus = bus->parent;
    }

    return ret;
}

/**
 * @brief 为设备资源分配地址并写回 BAR
 *
 * @details 先置 IORESOURCE_UNSET 并计算对齐，对齐为 0 时报错；按大小调用
 *          _pci_assign_resource 分配，失败时退回固件地址；成功后清除
 *          UNSET/STARTALIGN 标志，普通 BAR 立即写回硬件。
 *
 * @param[in] dev   目标设备
 * @param[in] resno 资源序号
 * @return 0 表示成功；否则返回负错误码
 */
int pci_assign_resource(struct pci_dev *dev, int resno)
{
    struct resource *res = dev->resource + resno;
    resource_size_t  align, size;
    int              ret;

    res->flags |= IORESOURCE_UNSET;
    align = pci_resource_alignment(dev, res);

    if (!align) {
        dev_info(&dev->dev, "BAR %d: can't assign %pR (bogus alignment)\n", resno, res);
        return -EINVAL;
    }

    size = resource_size(res);
    ret  = _pci_assign_resource(dev, resno, size, align);

    /*
     * If we failed to assign anything, let's try the address
     * where firmware left it.  That at least has a chance of
     * working, which is better than just leaving it disabled.
     */
    if (ret < 0) {
        dev_info(&dev->dev, "BAR %d: no space for %pR\n", resno, res);
        ret = pci_revert_fw_address(res, dev, resno, size);
    }

    if (ret < 0) {
        dev_info(&dev->dev, "BAR %d: failed to assign %pR\n", resno, res);
        return ret;
    }

    res->flags &= ~IORESOURCE_UNSET;
    res->flags &= ~IORESOURCE_STARTALIGN;
    dev_info(&dev->dev, "BAR %d: assigned %pR\n", resno, res);

    if (resno < PCI_BRIDGE_RESOURCES) {
        pci_update_resource(dev, resno);
    }

    return 0;
}

EXPORT_SYMBOL(pci_assign_resource);

/**
 * @brief 扩大已分配资源并重新分配地址
 *
 * @details 记录原标志并置 UNSET；未挂入资源树的资源直接报错返回；以
 *          "原大小 + addsize" 为新大小按 min_align 重新分配，失败时恢复
 *          原标志；成功后清除 UNSET/STARTALIGN 并写回 BAR。
 *
 * @param[in] dev       目标设备
 * @param[in] resno     资源序号
 * @param[in] addsize   需要增加的大小
 * @param[in] min_align 最小对齐
 * @return 0 表示成功；否则返回负错误码
 *
 * @note 置 UNSET 发生在 parent 判空之前，提前返回时没有恢复 res->flags，
 *       UNSET 标记会残留在资源上。属代码现状，本批仅登记不改。
 */
int pci_reassign_resource(struct pci_dev *dev, int resno, resource_size_t addsize, resource_size_t min_align)
{
    struct resource *res = dev->resource + resno;
    uint64_t         flags;
    resource_size_t  new_size;
    int              ret;

    flags = res->flags;
    res->flags |= IORESOURCE_UNSET;

    if (!res->parent) {
        dev_info(&dev->dev, "BAR %d: can't reassign an unassigned resource %pR\n", resno, res);
        return -EINVAL;
    }

    /* already aligned with min_align */
    new_size = resource_size(res) + addsize;
    ret      = _pci_assign_resource(dev, resno, new_size, min_align);

    if (ret) {
        res->flags = flags;
        dev_info(&dev->dev, "BAR %d: %pR (failed to expand by %#llx)\n", resno, res, (uint64_t)addsize);
        return ret;
    }

    res->flags &= ~IORESOURCE_UNSET;
    res->flags &= ~IORESOURCE_STARTALIGN;
    dev_info(&dev->dev, "BAR %d: reassigned %pR (expanded by %#llx)\n", resno, res, (uint64_t)addsize);

    if (resno < PCI_BRIDGE_RESOURCES) {
        pci_update_resource(dev, resno);
    }

    return 0;
}

/**
 * @brief 按掩码为设备打开 IO 与 MEMORY 译码
 *
 * @details 只处理掩码选中的、带 IO 或 MEM 标志的资源；ROM 资源还需已
 *          使能；未分配（UNSET）或未占用（无 parent）的资源会报错并返回
 *          -EINVAL；其余资源按类型置位 COMMAND 寄存器，最后仅在 COMMAND
 *          有变化时写回。
 *
 * @param[in] dev  目标设备
 * @param[in] mask 资源位掩码，bit i 对应资源 i
 * @return 0 表示成功；-EINVAL 表示存在未分配或未占用的资源
 */
int pci_enable_resources(struct pci_dev *dev, int mask)
{
    uint16_t         cmd, old_cmd;
    int              i;
    struct resource *r;

    pci_read_config_word(dev, PCI_COMMAND, &cmd);
    old_cmd = cmd;

    for (i = 0; i < PCI_NUM_RESOURCES; i++) {
        if (!(mask & (1 << i))) {
            continue;
        }

        r = &dev->resource[i];

        if (!(r->flags & (IORESOURCE_IO | IORESOURCE_MEM))) {
            continue;
        }

        if ((i == PCI_ROM_RESOURCE) && (!(r->flags & IORESOURCE_ROM_ENABLE))) {
            continue;
        }

        if (r->flags & IORESOURCE_UNSET) {
            dev_err(&dev->dev, "can't enable device: BAR %d %pR not assigned\n", i, r);
            return -EINVAL;
        }

        if (!r->parent) {
            dev_err(&dev->dev, "can't enable device: BAR %d %pR not claimed\n", i, r);
            return -EINVAL;
        }

        if (r->flags & IORESOURCE_IO) {
            cmd |= PCI_COMMAND_IO;
        }

        if (r->flags & IORESOURCE_MEM) {
            cmd |= PCI_COMMAND_MEMORY;
        }
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (cmd != old_cmd) {
        dev_info(&dev->dev, "enabling device (%04x -> %04x)\n", old_cmd, cmd);
        pci_write_config_word(dev, PCI_COMMAND, cmd);
    }

    return 0;
}
