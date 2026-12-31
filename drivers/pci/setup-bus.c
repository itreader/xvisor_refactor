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
 * @file setup-bus.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief PCI 桥窗口尺寸计算、资源分配与桥寄存器写回
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  drivers/pci/setup-bus.c
 *
 * Extruded from code written by
 *      Dave Rusling (david.rusling@reo.mts.dec.com)
 *      David Mosberger (davidm@cs.arizona.edu)
 *  David Miller (davem@redhat.com)
 *
 * Support routines for initializing a PCI subsystem.
 */

/*
 * Nov 2000, Ivan Kokshaysky <ink@jurassic.park.msu.ru>
 *       PCI-PCI bridges cleanup, sorted resource allocation.
 * Feb 2002, Ivan Kokshaysky <ink@jurassic.park.msu.ru>
 *       Converted to allocation in 3 passes, which gives
 *       tighter packing. Prefetchable range support.
 */

#include <asm-generic/pci-bridge.h>
#include <linux/cache.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include "pci.h"

uint32_t pci_flags;

/**
 * @struct pci_dev_resource
 * @brief 资源分配过程中的跟踪节点
 *
 * @details 记录资源、所属设备以及分配前的区间与标志快照，并携带可选的
 *          扩展大小与最小对齐，供排序、重分配和失败回滚共用。
 *
 * - list：链表节点
 * - res：被跟踪的资源
 * - dev：资源所属设备
 * - start：快照起点
 * - end：快照终点
 * - add_size：可选的扩展大小
 * - min_align：最小对齐
 * - flags：快照标志
 */
struct pci_dev_resource {
    list_head_t      list;
    struct resource *res;
    struct pci_dev  *dev;
    resource_size_t  start;
    resource_size_t  end;
    resource_size_t  add_size;
    resource_size_t  min_align;
    uint64_t         flags;
};

/**
 * @brief 释放资源跟踪链表中的全部节点
 *
 * @details 逐个摘链并释放 pci_dev_resource 包装结构，不触碰其指向的
 *          resource 与 pci_dev。
 *
 * @param[in] head 链表头
 */
static void free_list(list_head_t *head)
{
    struct pci_dev_resource *dev_res, *tmp;

    list_for_each_entry_safe(dev_res, tmp, head, list)
    {
        list_del(&dev_res->list);
        kfree(dev_res);
    }
}

/**
 * @brief 新建资源跟踪节点并插入链表
 *
 * @details 分配并填充分配前的区间、标志快照以及可选的扩展大小与最小对齐，
 *          以头插法加入链表；分配失败时打印告警并返回 -ENOMEM。
 *
 * @param[in] head      链表头
 * @param[in] dev       资源所属设备
 * @param[in] res       被跟踪的资源
 * @param[in] add_size  可选的扩展大小
 * @param[in] min_align 最小对齐
 * @return 0 表示成功；-ENOMEM 表示内存分配失败
 */
static int add_to_list(list_head_t *head, struct pci_dev *dev, struct resource *res, resource_size_t add_size, resource_size_t min_align)
{
    struct pci_dev_resource *tmp;

    tmp = kzalloc(sizeof(*tmp), GFP_KERNEL);

    if (!tmp) {
        pr_warn("add_to_list: kmalloc() failed!\n");
        return -ENOMEM;
    }

    tmp->res       = res;
    tmp->dev       = dev;
    tmp->start     = res->start;
    tmp->end       = res->end;
    tmp->flags     = res->flags;
    tmp->add_size  = add_size;
    tmp->min_align = min_align;

    list_add(&tmp->list, head);

    return 0;
}

/**
 * @brief 从跟踪链表中删除指定资源的节点
 *
 * @details 按 resource 指针精确匹配，找到后摘链并释放节点。
 *
 * @param[in] head 链表头
 * @param[in] res  目标资源
 */
static void remove_from_list(list_head_t *head, struct resource *res)
{
    struct pci_dev_resource *dev_res, *tmp;

    list_for_each_entry_safe(dev_res, tmp, head, list)
    {
        if (dev_res->res == res) {
            list_del(&dev_res->list);
            kfree(dev_res);
            break;
        }
    }
}

/**
 * @brief 查询指定资源的扩展大小
 *
 * @details 在跟踪链表中按 resource 指针查找节点，命中时打印调试信息并返回
 *          其 add_size。
 *
 * @param[in] head 链表头
 * @param[in] res  目标资源
 * @return 扩展大小；未找到返回 0
 */
static resource_size_t get_res_add_size(list_head_t *head, struct resource *res)
{
    struct pci_dev_resource *dev_res;

    list_for_each_entry(dev_res, head, list)
    {
        if (dev_res->res == res) {
            int idx = res - &dev_res->dev->resource[0];

            dev_printk(
                KERN_DEBUG, &dev_res->dev->dev, "res[%d]=%pR get_res_add_size add_size %llx\n", idx, dev_res->res, (uint64_t)dev_res->add_size);

            return dev_res->add_size;
        }
    }

    return 0;
}

/**
 * @brief 把设备中待分配的资源按对齐要求插入排序链表
 *
 * @details 跳过固定不可移动、未实现以及已经挂接父资源的 BAR；对齐为 0 的
 *          资源打印告警后跳过。其余资源按对齐值从大到小插入链表，便于后续
 *          大对齐资源优先获得地址。
 *
 * @param[in] dev  目标设备
 * @param[in] head 排序链表头
 */
static void pdev_sort_resources(struct pci_dev *dev, list_head_t *head)
{
    int i;

    for (i = 0; i < PCI_NUM_RESOURCES; i++) {
        struct resource         *r;
        struct pci_dev_resource *dev_res, *tmp;
        resource_size_t          r_align;
        list_head_t             *n;

        r = &dev->resource[i];

        if (r->flags & IORESOURCE_PCI_FIXED) {
            continue;
        }

        if (!(r->flags) || r->parent) {
            continue;
        }

        r_align = pci_resource_alignment(dev, r);

        if (!r_align) {
            dev_warn(&dev->dev, "BAR %d: %pR has bogus alignment\n", i, r);
            continue;
        }

        tmp = kzalloc(sizeof(*tmp), GFP_KERNEL);

        if (!tmp) {
            vmm_panic("pdev_sort_resources(): kmalloc() failed!\n");
        }

        tmp->res = r;
        tmp->dev = dev;

        /* fallback is smallest one or list is empty*/
        n        = head;
        list_for_each_entry(dev_res, head, list)
        {
            resource_size_t align;

            align = pci_resource_alignment(dev_res->dev, dev_res->res);

            if (r_align > align) {
                n = &dev_res->list;
                break;
            }
        }
        /* Insert it just before n*/
        list_add_tail(&tmp->list, n);
    }
}

/**
 * @brief 过滤设备后对其资源做排序
 *
 * @details 跳过无类设备与宿主桥；对固件已经使能 IO 或内存译码的
 *          system PIC 也直接跳过，其余设备交给 pdev_sort_resources。
 *
 * @param[in] dev  目标设备
 * @param[in] head 排序链表头
 */
static void __dev_sort_resources(struct pci_dev *dev, list_head_t *head)
{
    uint16_t class = dev->class >> 8;

    /* Don't touch classless devices or host bridges or ioapics.  */
    if (class == PCI_CLASS_NOT_DEFINED || class == PCI_CLASS_BRIDGE_HOST) {
        return;
    }

    /* Don't touch ioapic devices already enabled by firmware */
    if (class == PCI_CLASS_SYSTEM_PIC) {
        uint16_t command;
        pci_read_config_word(dev, PCI_COMMAND, &command);

        if (command & (PCI_COMMAND_IO | PCI_COMMAND_MEMORY)) {
            return;
        }
    }

    pdev_sort_resources(dev, head);
}

/**
 * @brief 清空资源描述
 *
 * @details 把 start、end 与 flags 都置为 0，表示该资源未分配。
 *
 * @param[in,out] res 目标资源
 */
static inline void reset_resource(struct resource *res)
{
    res->start = 0;
    res->end   = 0;
    res->flags = 0;
}

/**
 * @brief 为跟踪列表中的资源补充分配扩展大小
 *
 * @details 遍历 realloc_head，跳过已重置以及不在 head 中的资源；原大小为 0
 *          时直接按扩展大小分配，否则调用 pci_reassign_resource 扩展。无论
 *          成败，处理完的节点都会摘链释放。
 *
 * @param[in] realloc_head 需要扩展的资源列表
 * @param[in] head         已分配资源列表
 */
static void reassign_resources_sorted(list_head_t *realloc_head, list_head_t *head)
{
    struct resource         *res;
    struct pci_dev_resource *add_res, *tmp;
    struct pci_dev_resource *dev_res;
    resource_size_t          add_size;
    int                      idx;

    list_for_each_entry_safe(add_res, tmp, realloc_head, list)
    {
        bool found_match = false;

        res              = add_res->res;

        /* skip resource that has been reset */
        if (!res->flags) {
            goto out;
        }

        /* skip this resource if not found in head list */
        list_for_each_entry(dev_res, head, list)
        {
            if (dev_res->res == res) {
                found_match = true;
                break;
            }
        }

        if (!found_match) { /* just skip */
            continue;
        }

        idx      = res - &add_res->dev->resource[0];
        add_size = add_res->add_size;

        if (!resource_size(res)) {
            res->start = add_res->start;
            res->end   = res->start + add_size - 1;

            if (pci_assign_resource(add_res->dev, idx)) {
                reset_resource(res);
            }
        } else {
            resource_size_t align = add_res->min_align;
            res->flags |= add_res->flags & (IORESOURCE_STARTALIGN | IORESOURCE_SIZEALIGN);

            if (pci_reassign_resource(add_res->dev, idx, add_size, align)) {
                dev_printk(KERN_DEBUG, &add_res->dev->dev, "failed to add %llx res[%d]=%pR\n", (uint64_t)add_size, idx, res);
            }
        }

    out:
        list_del(&add_res->list);
        kfree(add_res);
    }
}

/**
 * @brief 逐个分配列表中的资源请求
 *
 * @details 对每个有有效大小的资源调用 pci_assign_resource；失败时，除未使能
 *          的 ROM 之外都登记到 fail_head，并重置该资源。
 *
 * @param[in] head      待分配资源列表
 * @param[in] fail_head 失败资源登记链表，可为 NULL
 */
static void assign_requested_resources_sorted(list_head_t *head, list_head_t *fail_head)
{
    struct resource         *res;
    struct pci_dev_resource *dev_res;
    int                      idx;

    list_for_each_entry(dev_res, head, list)
    {
        res = dev_res->res;
        idx = res - &dev_res->dev->resource[0];

        if (resource_size(res) && pci_assign_resource(dev_res->dev, idx)) {
            if (fail_head) {
                /*
                 * if the failed res is for ROM BAR, and it will
                 * be enabled later, don't add it to the list
                 */
                if (!((idx == PCI_ROM_RESOURCE) && (!(res->flags & IORESOURCE_ROM_ENABLE)))) {
                    add_to_list(fail_head, dev_res->dev, res, 0 /* don't care */, 0 /* don't care */);
                }
            }

            reset_resource(res);
        }
    }
}

/**
 * @brief 汇总失败资源的类型位
 *
 * @details 把所有失败资源标志中的 IO、内存与预取位或在一起，供判断哪些
 *          已分配资源需要回滚。
 *
 * @param[in] fail_head 失败资源链表
 * @return 类型掩码
 */
static uint64_t pci_fail_res_type_mask(list_head_t *fail_head)
{
    struct pci_dev_resource *fail_res;
    uint64_t                 mask = 0;

    /* check failed type */
    list_for_each_entry(fail_res, fail_head, list) mask |= fail_res->flags;

    /*
     * one pref failed resource will set IORESOURCE_MEM,
     * as we can allocate pref in non-pref range.
     * Will release all assigned non-pref sibling resources
     * according to that bit.
     */
    return mask & (IORESOURCE_IO | IORESOURCE_MEM | IORESOURCE_PREFETCH);
}

/**
 * @brief 判断已分配资源是否需要为失败请求让路
 *
 * @details IO 资源只在存在 IO 失败时释放；预取资源在存在预取失败，或存在
 *          内存失败且其父窗口非预取时释放；普通内存资源在存在内存失败时
 *          释放。
 *
 * @param[in] mask 失败类型掩码
 * @param[in] res  已分配资源，调用前必须已挂接父资源
 * @return true 表示需要释放；否则返回 false
 */
static bool pci_need_to_release(uint64_t mask, struct resource *res)
{
    if (res->flags & IORESOURCE_IO) {
        return !!(mask & IORESOURCE_IO);
    }

    /* check pref at first */
    if (res->flags & IORESOURCE_PREFETCH) {
        if (mask & IORESOURCE_PREFETCH) {
            return true;
        }
        /* count pref if its parent is non-pref */
        else if ((mask & IORESOURCE_MEM) && !(res->parent->flags & IORESOURCE_PREFETCH)) {
            return true;
        } else {
            return false;
        }
    }

    if (res->flags & IORESOURCE_MEM) {
        return !!(mask & IORESOURCE_MEM);
    }

    return false; /* should not get here */
}

/**
 * @brief 按可选扩展与必须满足两阶段分配资源
 *
 * @details 先备份 head 中资源的区间与标志，尝试把 add_size 并入后一次性
 *          分配；全部成功则直接清理返回。否则按失败类型挑出需要回滚的已
 *          分配资源，释放并恢复备份后，再分配必须满足的请求，最后尝试满足
 *          可选的扩展请求。
 *
 * @param[in] head         待分配资源列表
 * @param[in] realloc_head 可选扩展请求列表，可为 NULL
 * @param[in] fail_head    失败资源登记链表，可为 NULL
 */
static void __assign_resources_sorted(list_head_t *head, list_head_t *realloc_head, list_head_t *fail_head)
{
    /*
     * Should not assign requested resources at first.
     *   they could be adjacent, so later reassign can not reallocate
     *   them one by one in parent resource window.
     * Try to assign requested + add_size at beginning
     *  if could do that, could get out early.
     *  if could not do that, we still try to assign requested at first,
     *    then try to reassign add_size for some resources.
     *
     * Separate three resource type checking if we need to release
     * assigned resource after requested + add_size try.
     *  1. if there is io port assign fail, will release assigned
     *     io port.
     *  2. if there is pref mmio assign fail, release assigned
     *     pref mmio.
     *     if assigned pref mmio's parent is non-pref mmio and there
     *     is non-pref mmio assign fail, will release that assigned
     *     pref mmio.
     *  3. if there is non-pref mmio assign fail or pref mmio
     *     assigned fail, will release assigned non-pref mmio.
     */
    LIST_HEAD(save_head);
    LIST_HEAD(local_fail_head);
    struct pci_dev_resource *save_res;
    struct pci_dev_resource *dev_res, *tmp_res;
    uint64_t                 fail_type;

    /* Check if optional add_size is there */
    if (!realloc_head || list_empty(realloc_head)) {
        goto requested_and_reassign;
    }

    /* Save original start, end, flags etc at first */
    list_for_each_entry(dev_res, head, list)
    {
        if (add_to_list(&save_head, dev_res->dev, dev_res->res, 0, 0)) {
            free_list(&save_head);
            goto requested_and_reassign;
        }
    }

    /* Update res in head list with add_size in realloc_head list */
    list_for_each_entry(dev_res, head, list) dev_res->res->end += get_res_add_size(realloc_head, dev_res->res);

    /* Try updated head list with add_size added */
    assign_requested_resources_sorted(head, &local_fail_head);

    /* all assigned with add_size ? */
    if (list_empty(&local_fail_head)) {
        /* Remove head list from realloc_head list */
        list_for_each_entry(dev_res, head, list) remove_from_list(realloc_head, dev_res->res);
        free_list(&save_head);
        free_list(head);
        return;
    }

    /* check failed type */
    fail_type = pci_fail_res_type_mask(&local_fail_head);
    /* remove not need to be released assigned res from head list etc */

    list_for_each_entry_safe(dev_res, tmp_res, head, list) if (dev_res->res->parent && !pci_need_to_release(fail_type, dev_res->res))
    {
        /* remove it from realloc_head list */
        remove_from_list(realloc_head, dev_res->res);
        remove_from_list(&save_head, dev_res->res);
        list_del(&dev_res->list);
        kfree(dev_res);
    }

    free_list(&local_fail_head);
    /* Release assigned resource */

    list_for_each_entry(dev_res, head, list) if (dev_res->res->parent) release_resource(dev_res->res);

    /* Restore start/end/flags from saved list */
    list_for_each_entry(save_res, &save_head, list)
    {
        struct resource *res = save_res->res;

        res->start           = save_res->start;
        res->end             = save_res->end;
        res->flags           = save_res->flags;
    }
    free_list(&save_head);

requested_and_reassign:
    /* Satisfy the must-have resource requests */
    assign_requested_resources_sorted(head, fail_head);

    /* Try to satisfy any additional optional resource
        requests */
    if (realloc_head) {
        reassign_resources_sorted(realloc_head, head);
    }

    free_list(head);
}

/**
 * @brief 对单个设备执行排序与两阶段资源分配
 *
 * @details 用临时链表收集设备资源，排序后交给 __assign_resources_sorted。
 *
 * @param[in] dev       目标设备
 * @param[in] add_head  可选扩展请求列表
 * @param[in] fail_head 失败资源登记链表
 */
static void pdev_assign_resources_sorted(struct pci_dev *dev, list_head_t *add_head, list_head_t *fail_head)
{
    LIST_HEAD(head);

    __dev_sort_resources(dev, &head);
    __assign_resources_sorted(&head, add_head, fail_head);
}

/**
 * @brief 对总线上所有设备执行排序与两阶段资源分配
 *
 * @details 依次把总线各班设备中待分配的资源排入临时链表，再统一交给
 *          __assign_resources_sorted，使大对齐资源先获得地址。
 *
 * @param[in] bus          目标总线
 * @param[in] realloc_head 可选扩展请求列表
 * @param[in] fail_head    失败资源登记链表
 */
static void pbus_assign_resources_sorted(const struct pci_bus *bus, list_head_t *realloc_head, list_head_t *fail_head)
{
    struct pci_dev *dev;
    LIST_HEAD(head);

    list_for_each_entry(dev, &bus->devices, bus_list) __dev_sort_resources(dev, &head);

    __assign_resources_sorted(&head, realloc_head, fail_head);
}

/**
 * @brief 把 CardBus 桥的四个窗口写回配置寄存器
 *
 * @details 依次处理两个 IO 窗口与两个内存窗口：地址换算成总线地址后，把
 *          start 写入 base、end 写入 limit；标志不匹配的窗口跳过。
 *
 * @param[in] bus CardBus 桥的下级总线
 */
void pci_setup_cardbus(struct pci_bus *bus)
{
    struct pci_dev       *bridge = bus->self;
    struct resource      *res;
    struct pci_bus_region region;

    dev_info(&bridge->dev, "CardBus bridge to %pR\n", &bus->busn_res);

    res = bus->resource[0];
    pcibios_resource_to_bus(bridge->bus, &region, res);

    if (res->flags & IORESOURCE_IO) {
        /*
         * The IO resource is allocated a range twice as large as it
         * would normally need.  This allows us to set both IO regs.
         */
        dev_info(&bridge->dev, "  bridge window %pR\n", res);
        pci_write_config_dword(bridge, PCI_CB_IO_BASE_0, region.start);
        pci_write_config_dword(bridge, PCI_CB_IO_LIMIT_0, region.end);
    }

    res = bus->resource[1];
    pcibios_resource_to_bus(bridge->bus, &region, res);

    if (res->flags & IORESOURCE_IO) {
        dev_info(&bridge->dev, "  bridge window %pR\n", res);
        pci_write_config_dword(bridge, PCI_CB_IO_BASE_1, region.start);
        pci_write_config_dword(bridge, PCI_CB_IO_LIMIT_1, region.end);
    }

    res = bus->resource[2];
    pcibios_resource_to_bus(bridge->bus, &region, res);

    if (res->flags & IORESOURCE_MEM) {
        dev_info(&bridge->dev, "  bridge window %pR\n", res);
        pci_write_config_dword(bridge, PCI_CB_MEMORY_BASE_0, region.start);
        pci_write_config_dword(bridge, PCI_CB_MEMORY_LIMIT_0, region.end);
    }

    res = bus->resource[3];
    pcibios_resource_to_bus(bridge->bus, &region, res);

    if (res->flags & IORESOURCE_MEM) {
        dev_info(&bridge->dev, "  bridge window %pR\n", res);
        pci_write_config_dword(bridge, PCI_CB_MEMORY_BASE_1, region.start);
        pci_write_config_dword(bridge, PCI_CB_MEMORY_LIMIT_1, region.end);
    }
}

EXPORT_SYMBOL(pci_setup_cardbus);

/**
 * @brief 把总线 IO 窗口写入桥的 IO base/limit 寄存器
 *
 * @details 有 IO 窗口时把总线地址换算后分别写入低 16 位与高 16 位；无窗口
 *          时写 0x00f0 关闭窗口并清零高位。更新前先把高位临时写为 0xffff
 *          关闭区间，避免两次写之间出现非法中间地址。
 *
 * @param[in] bus 目标桥的下级总线
 */
static void pci_setup_bridge_io(struct pci_bus *bus)
{
    struct pci_dev       *bridge = bus->self;
    struct resource      *res;
    struct pci_bus_region region;
    uint64_t              io_mask;
    uint8_t               io_base_lo, io_limit_lo;
    uint16_t              l;
    uint32_t              io_upper16;

    io_mask = PCI_IO_RANGE_MASK;

    if (bridge->io_window_1k) {
        io_mask = PCI_IO_1K_RANGE_MASK;
    }

    /* Set up the top and bottom of the PCI I/O segment for this bus. */
    res = bus->resource[0];
    pcibios_resource_to_bus(bridge->bus, &region, res);

    if (res->flags & IORESOURCE_IO) {
        pci_read_config_word(bridge, PCI_IO_BASE, &l);
        io_base_lo  = (region.start >> 8) & io_mask;
        io_limit_lo = (region.end >> 8) & io_mask;
        l           = ((uint16_t)io_limit_lo << 8) | io_base_lo;
        /* Set up upper 16 bits of I/O base/limit. */
        io_upper16  = (region.end & 0xffff0000) | (region.start >> 16);
        dev_info(&bridge->dev, "  bridge window %pR\n", res);
    } else {
        /* Clear upper 16 bits of I/O base/limit. */
        io_upper16 = 0;
        l          = 0x00f0;
    }

    /* Temporarily disable the I/O range before updating PCI_IO_BASE. */
    pci_write_config_dword(bridge, PCI_IO_BASE_UPPER16, 0x0000ffff);
    /* Update lower 16 bits of I/O base/limit. */
    pci_write_config_word(bridge, PCI_IO_BASE, l);
    /* Update upper 16 bits of I/O base/limit. */
    pci_write_config_dword(bridge, PCI_IO_BASE_UPPER16, io_upper16);
}

/**
 * @brief 把总线非预取内存窗口写入桥寄存器
 *
 * @details 有窗口时按 4KiB 粒度把起止地址拼接后写入 MEMORY_BASE；无窗口
 *          时写入 0x0000fff0 关闭窗口。
 *
 * @param[in] bus 目标桥的下级总线
 */
static void pci_setup_bridge_mmio(struct pci_bus *bus)
{
    struct pci_dev       *bridge = bus->self;
    struct resource      *res;
    struct pci_bus_region region;
    uint32_t              l;

    /* Set up the top and bottom of the PCI Memory segment for this bus. */
    res = bus->resource[1];
    pcibios_resource_to_bus(bridge->bus, &region, res);

    if (res->flags & IORESOURCE_MEM) {
        l = (region.start >> 16) & 0xfff0;
        l |= region.end & 0xfff00000;
        dev_info(&bridge->dev, "  bridge window %pR\n", res);
    } else {
        l = 0x0000fff0;
    }

    pci_write_config_dword(bridge, PCI_MEMORY_BASE, l);
}

/**
 * @brief 把总线预取内存窗口写入桥寄存器
 *
 * @details 先清零预取 limit 高位以临时关闭窗口；有窗口时按 4KiB 粒度写入
 *          base/limit，64 位窗口还会写入高 32 位；无窗口时写空窗口值。
 *
 * @param[in] bus 目标桥的下级总线
 */
static void pci_setup_bridge_mmio_pref(struct pci_bus *bus)
{
    struct pci_dev       *bridge = bus->self;
    struct resource      *res;
    struct pci_bus_region region;
    uint32_t              l, bu, lu;

    /* Clear out the upper 32 bits of PREF limit.
       If PCI_PREF_BASE_UPPER32 was non-zero, this temporarily
       disables PREF range, which is ok. */
    pci_write_config_dword(bridge, PCI_PREF_LIMIT_UPPER32, 0);

    /* Set up PREF base/limit. */
    bu = lu = 0;
    res     = bus->resource[2];
    pcibios_resource_to_bus(bridge->bus, &region, res);

    if (res->flags & IORESOURCE_PREFETCH) {
        l = (region.start >> 16) & 0xfff0;
        l |= region.end & 0xfff00000;

        if (res->flags & IORESOURCE_MEM_64) {
            bu = upper_32_bits(region.start);
            lu = upper_32_bits(region.end);
        }

        dev_info(&bridge->dev, "  bridge window %pR\n", res);
    } else {
        l = 0x0000fff0;
    }

    pci_write_config_dword(bridge, PCI_PREF_MEMORY_BASE, l);

    /* Set the upper 32 bits of PREF base & limit. */
    pci_write_config_dword(bridge, PCI_PREF_BASE_UPPER32, bu);
    pci_write_config_dword(bridge, PCI_PREF_LIMIT_UPPER32, lu);
}

/**
 * @brief 按类型位设置桥窗口并写入桥控制寄存器
 *
 * @details 依次按 IO、内存、预取位调用对应的窗口设置函数，最后把总线的
 *          bridge_ctl 写入桥控制寄存器。
 *
 * @param[in] bus  目标桥的下级总线
 * @param[in] type 需要设置的窗口类型位
 */
static void __pci_setup_bridge(struct pci_bus *bus, uint64_t type)
{
    struct pci_dev *bridge = bus->self;

    dev_info(&bridge->dev, "PCI bridge to %pR\n", &bus->busn_res);

    if (type & IORESOURCE_IO) {
        pci_setup_bridge_io(bus);
    }

    if (type & IORESOURCE_MEM) {
        pci_setup_bridge_mmio(bus);
    }

    if (type & IORESOURCE_PREFETCH) {
        pci_setup_bridge_mmio_pref(bus);
    }

    pci_write_config_word(bridge, PCI_BRIDGE_CONTROL, bus->bridge_ctl);
}

/**
 * @brief 设置桥的全部三类窗口
 *
 * @details 以 IO、内存、预取三类标志调用 __pci_setup_bridge。
 *
 * @param[in] bus 目标桥的下级总线
 */
void pci_setup_bridge(struct pci_bus *bus)
{
    uint64_t type = IORESOURCE_IO | IORESOURCE_MEM | IORESOURCE_PREFETCH;

    __pci_setup_bridge(bus, type);
}

/**
 * @brief 探测桥支持哪些窗口并置位对应的资源标志
 *
 * @details 非预取内存窗口始终置位。IO 与预取窗口通过向 base 寄存器写入
 *          试探值再读回判断是否可写：读回非 0 说明硬件支持。预取窗口还
 *          会检查 64 位类型位，并在识别到 DEC 21050 pass 2 勘误时跳过
 *          预取探测。
 *
 * @param[in] bus 目标桥的下级总线
 */
static void pci_bridge_check_ranges(struct pci_bus *bus)
{
    uint16_t         io;
    uint32_t         pmem;
    struct pci_dev  *bridge = bus->self;
    struct resource *b_res;

    b_res = &bridge->resource[PCI_BRIDGE_RESOURCES];
    b_res[1].flags |= IORESOURCE_MEM;

    pci_read_config_word(bridge, PCI_IO_BASE, &io);

    if (!io) {
        pci_write_config_word(bridge, PCI_IO_BASE, 0xe0f0);
        pci_read_config_word(bridge, PCI_IO_BASE, &io);
        pci_write_config_word(bridge, PCI_IO_BASE, 0x0);
    }

    if (io) {
        b_res[0].flags |= IORESOURCE_IO;
    }

    /*  DECchip 21050 pass 2 errata: the bridge may miss an address
        disconnect boundary by one PCI data phase.
        Workaround: do not use prefetching on this device. */
    if (bridge->vendor == PCI_VENDOR_ID_DEC && bridge->devid == 0x0001) {
        return;
    }

    pci_read_config_dword(bridge, PCI_PREF_MEMORY_BASE, &pmem);

    if (!pmem) {
        pci_write_config_dword(bridge, PCI_PREF_MEMORY_BASE, 0xffe0fff0);
        pci_read_config_dword(bridge, PCI_PREF_MEMORY_BASE, &pmem);
        pci_write_config_dword(bridge, PCI_PREF_MEMORY_BASE, 0x0);
    }

    if (pmem) {
        b_res[2].flags |= IORESOURCE_MEM | IORESOURCE_PREFETCH;

        if ((pmem & PCI_PREF_RANGE_TYPE_MASK) == PCI_PREF_RANGE_TYPE_64) {
            b_res[2].flags |= IORESOURCE_MEM_64;
            b_res[2].flags |= PCI_PREF_RANGE_TYPE_64;
        }
    }

    /* double check if bridge does support 64 bit pref */
    if (b_res[2].flags & IORESOURCE_MEM_64) {
        uint32_t mem_base_hi, tmp;
        pci_read_config_dword(bridge, PCI_PREF_BASE_UPPER32, &mem_base_hi);
        pci_write_config_dword(bridge, PCI_PREF_BASE_UPPER32, 0xffffffff);
        pci_read_config_dword(bridge, PCI_PREF_BASE_UPPER32, &tmp);

        if (!tmp) {
            b_res[2].flags &= ~IORESOURCE_MEM_64;
        }

        pci_write_config_dword(bridge, PCI_PREF_BASE_UPPER32, mem_base_hi);
    }
}

/**
 * @brief 查找指定类型且尚未分配的总线资源
 *
 * @details 遍历总线的全部资源，跳过全局 ioport/iomem 根，返回第一个类型
 *          匹配且没有父资源（即尚未分配）的窗口。
 *
 * @param[in] bus       目标总线
 * @param[in] type_mask 参与比较的类型掩码
 * @param[in] type      期望的类型位
 * @return 空闲窗口；没有则返回 NULL
 */
static struct resource *find_free_bus_resource(struct pci_bus *bus, uint64_t type_mask, uint64_t type)
{
    int              i;
    struct resource *r;

    pci_bus_for_each_resource(bus, r, i)
    {
        if (r == &ioport_resource || r == &iomem_resource) {
            continue;
        }

        if (r && (r->flags & type_mask) == type && !r->parent) {
            return r;
        }
    }
    return NULL;
}

/**
 * @brief 计算 IO 窗口所需大小
 *
 * @details 先保证不小于 min_size；原大小为 1 时视为未分配；在 ISA 或 EISA
 *          配置下把大于 256 字节的部分按 1:4 折算；加上 size1 后按 align
 *          对齐，且结果不小于原大小。
 *
 * @param[in] size     小于 1KiB 的资源总大小
 * @param[in] min_size 最小窗口大小
 * @param[in] size1    大于等于 1KiB 的资源总大小
 * @param[in] old_size 窗口原有大小
 * @param[in] align    对齐要求
 * @return 计算后的窗口大小
 */
static resource_size_t calculate_iosize(
    resource_size_t size, resource_size_t min_size, resource_size_t size1, resource_size_t old_size, resource_size_t align)
{
    if (size < min_size) {
        size = min_size;
    }

    if (old_size == 1) {
        old_size = 0;
    }

    /* To be fixed in 2.5: we should have sort of HAVE_ISA
       flag in the struct pci_bus. */
#if defined(CONFIG_ISA) || defined(CONFIG_EISA)
    size = (size & 0xff) + ((size & ~0xffUL) << 2);
#endif
    size = ALIGN(size + size1, align);

    if (size < old_size) {
        size = old_size;
    }

    return size;
}

/**
 * @brief 计算内存窗口所需大小
 *
 * @details 先保证不小于 min_size；原大小为 1 时视为未分配，结果不小于原
 *          大小；最后把 size 与 size1 相加后按 align 对齐。
 *
 * @param[in] size     资源总大小
 * @param[in] min_size 最小窗口大小
 * @param[in] size1    额外大小
 * @param[in] old_size 窗口原有大小
 * @param[in] align    对齐要求
 * @return 计算后的窗口大小
 */
static resource_size_t calculate_memsize(
    resource_size_t size, resource_size_t min_size, resource_size_t size1, resource_size_t old_size, resource_size_t align)
{
    if (size < min_size) {
        size = min_size;
    }

    if (old_size == 1) {
        old_size = 0;
    }

    if (size < old_size) {
        size = old_size;
    }

    size = ALIGN(size + size1, align);
    return size;
}

/**
 * @brief 平台钩子：返回桥窗口的最小对齐
 *
 * @details 默认弱实现返回 1，架构或板级代码可覆盖。
 *
 * @param[in] bus  目标总线（默认实现未使用）
 * @param[in] type 窗口类型（默认实现未使用）
 * @return 对齐值，默认 1
 */
resource_size_t __weak pcibios_window_alignment(struct pci_bus *bus, uint64_t type)
{
    return 1;
}

#define PCI_P2P_DEFAULT_MEM_ALIGN   0x100000 /* 1MiB */
#define PCI_P2P_DEFAULT_IO_ALIGN    0x1000   /* 4KiB */
#define PCI_P2P_DEFAULT_IO_ALIGN_1K 0x400    /* 1KiB */

/**
 * @brief 计算桥窗口的默认对齐
 *
 * @details 内存窗口取 1 MiB；IO 窗口取 4 KiB，桥支持 1 KiB 扩展时取 1 KiB；
 *          最后与平台钩子返回值取较大者。
 *
 * @param[in] bus  目标总线
 * @param[in] type 窗口类型
 * @return 对齐值
 */
static resource_size_t window_alignment(struct pci_bus *bus, uint64_t type)
{
    resource_size_t align = 1, arch_align;

    if (type & IORESOURCE_MEM) {
        align = PCI_P2P_DEFAULT_MEM_ALIGN;
    } else if (type & IORESOURCE_IO) {
        /*
         * Per spec, I/O windows are 4K-aligned, but some
         * bridges have an extension to support 1K alignment.
         */
        if (bus->self->io_window_1k) {
            align = PCI_P2P_DEFAULT_IO_ALIGN_1K;
        } else {
            align = PCI_P2P_DEFAULT_IO_ALIGN;
        }
    }

    arch_align = pcibios_window_alignment(bus, type);
    return max(align, arch_align);
}

/**
 * @brief 计算总线 IO 窗口大小并登记可选扩展
 *
 * @details 没有空闲 IO 窗口时直接返回；统计未分配 IO 资源，小于 1KiB 的
 *          计入 size、其余计入 size1，同时提高最小对齐；据此计算窗口大小
 *          并设置 STARTALIGN 区间。窗口为空时清标志，可按需关闭桥窗口；
 *          有额外需求时把差额加入 realloc_head。
 *
 * @param[in] bus          目标总线
 * @param[in] min_size     最小窗口大小
 * @param[in] add_size     可选附加大小
 * @param[in] realloc_head 可选扩展登记链表
 */
static void pbus_size_io(struct pci_bus *bus, resource_size_t min_size, resource_size_t add_size, list_head_t *realloc_head)
{
    struct pci_dev  *dev;
    struct resource *b_res = find_free_bus_resource(bus, IORESOURCE_IO, IORESOURCE_IO);
    resource_size_t  size = 0, size0 = 0, size1 = 0;
    resource_size_t  children_add_size = 0;
    resource_size_t  min_align, align;

    if (!b_res) {
        return;
    }

    min_align = window_alignment(bus, IORESOURCE_IO);
    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        int i;

        for (i = 0; i < PCI_NUM_RESOURCES; i++) {
            struct resource *r = &dev->resource[i];
            uint64_t         r_size;

            if (r->parent || !(r->flags & IORESOURCE_IO)) {
                continue;
            }

            r_size = resource_size(r);

            if (r_size < 0x400) {
                /* Might be re-aligned for ISA */
                size += r_size;
            } else {
                size1 += r_size;
            }

            align = pci_resource_alignment(dev, r);

            if (align > min_align) {
                min_align = align;
            }

            if (realloc_head) {
                children_add_size += get_res_add_size(realloc_head, r);
            }
        }
    }

    size0 = calculate_iosize(size, min_size, size1, resource_size(b_res), min_align);

    if (children_add_size > add_size) {
        add_size = children_add_size;
    }

    size1 =
        (!realloc_head || (realloc_head && !add_size)) ? size0 : calculate_iosize(size, min_size, add_size + size1, resource_size(b_res), min_align);

    if (!size0 && !size1) {
        if (b_res->start || b_res->end) {
            dev_info(&bus->self->dev, "disabling bridge window %pR to %pR (unused)\n", b_res, &bus->busn_res);
        }

        b_res->flags = 0;
        return;
    }

    b_res->start = min_align;
    b_res->end   = b_res->start + size0 - 1;
    b_res->flags |= IORESOURCE_STARTALIGN;

    if (size1 > size0 && realloc_head) {
        add_to_list(realloc_head, bus->self, b_res, size1 - size0, min_align);
        dev_printk(KERN_DEBUG, &bus->self->dev, "bridge window %pR to %pR add_size %llx\n", b_res, &bus->busn_res, (uint64_t)size1 - size0);
    }
}

/**
 * @brief 由各阶尺寸统计推导内存窗口最小对齐
 *
 * @details 从 1 MiB 起逐阶累加各级资源尺寸，按累加结果能否落入上一阶对齐
 *          来抬升最小对齐，最终返回可容纳全部资源且满足各资源对齐的窗口
 *          对齐值。
 *
 * @param[in] aligns    各阶对齐对应的资源尺寸统计
 * @param[in] max_order 最高阶
 * @return 最小对齐
 */
static inline resource_size_t calculate_mem_align(resource_size_t *aligns, int max_order)
{
    resource_size_t align     = 0;
    resource_size_t min_align = 0;
    int             order;

    for (order = 0; order <= max_order; order++) {
        resource_size_t align1 = 1;

        align1 <<= (order + 20);

        if (!align) {
            min_align = align1;
        } else if (ALIGN(align + min_align, min_align) < align1) {
            min_align = align1 >> 1;
        }

        align += aligns[order];
    }

    return min_align;
}

/**
 * @brief 计算总线内存窗口大小并登记可选扩展
 *
 * @details 没有匹配类型的空闲窗口时返回 -ENOSPC；统计类型匹配且未分配的
 *          资源，SR-IOV 资源直接放入 realloc_head；按阶累计尺寸并计算对齐，
 *          设置 STARTALIGN 区间，有额外需求时登记差额。
 *
 * @param[in] bus          目标总线
 * @param[in] mask         资源标志比较掩码
 * @param[in] type         主匹配类型
 * @param[in] type2        次匹配类型
 * @param[in] type3        第三匹配类型
 * @param[in] min_size     最小窗口大小
 * @param[in] add_size     可选附加大小
 * @param[in] realloc_head 可选扩展登记链表
 * @return 0 表示成功；-ENOSPC 表示没有可用的空闲窗口
 */
static int pbus_size_mem(
    struct pci_bus *bus, uint64_t mask, uint64_t type, uint64_t type2, uint64_t type3, resource_size_t min_size, resource_size_t add_size,
    list_head_t *realloc_head)
{
    struct pci_dev  *dev;
    resource_size_t  min_align, align, size, size0, size1;
    resource_size_t  aligns[18]; /* Alignments from 1Mb to 128Gb */
    int              order, max_order;
    struct resource *b_res             = find_free_bus_resource(bus, mask | IORESOURCE_PREFETCH, type);
    resource_size_t  children_add_size = 0;

    if (!b_res) {
        return -ENOSPC;
    }

    memset(aligns, 0, sizeof(aligns));
    max_order = 0;
    size      = 0;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        int i;

        for (i = 0; i < PCI_NUM_RESOURCES; i++) {
            struct resource *r = &dev->resource[i];
            resource_size_t  r_size;

            if (r->parent || ((r->flags & mask) != type && (r->flags & mask) != type2 && (r->flags & mask) != type3)) {
                continue;
            }

            r_size = resource_size(r);
#ifdef CONFIG_PCI_IOV

            /* put SRIOV requested res to the optional list */
            if (realloc_head && i >= PCI_IOV_RESOURCES && i <= PCI_IOV_RESOURCE_END) {
                r->end = r->start - 1;
                add_to_list(realloc_head, dev, r, r_size, 0 /* don't care */);
                children_add_size += r_size;
                continue;
            }

#endif
            /*
             * aligns[0] is for 1MB (since bridge memory
             * windows are always at least 1MB aligned), so
             * keep "order" from being negative for smaller
             * resources.
             */
            align = pci_resource_alignment(dev, r);
            order = __ffs(align) - 20;

            if (order < 0) {
                order = 0;
            }

            if (order >= ARRAY_SIZE(aligns)) {
                dev_warn(&dev->dev, "disabling BAR %d: %pR (bad alignment %#llx)\n", i, r, (uint64_t)align);
                r->flags = 0;
                continue;
            }

            size += r_size;

            /* Exclude ranges with size > align from
               calculation of the alignment. */
            if (r_size == align) {
                aligns[order] += align;
            }

            if (order > max_order) {
                max_order = order;
            }

            if (realloc_head) {
                children_add_size += get_res_add_size(realloc_head, r);
            }
        }
    }

    min_align = calculate_mem_align(aligns, max_order);
    min_align = max(min_align, window_alignment(bus, b_res->flags));
    size0     = calculate_memsize(size, min_size, 0, resource_size(b_res), min_align);

    if (children_add_size > add_size) {
        add_size = children_add_size;
    }

    size1 = (!realloc_head || (realloc_head && !add_size)) ? size0 : calculate_memsize(size, min_size, add_size, resource_size(b_res), min_align);

    if (!size0 && !size1) {
        if (b_res->start || b_res->end) {
            dev_info(&bus->self->dev, "disabling bridge window %pR to %pR (unused)\n", b_res, &bus->busn_res);
        }

        b_res->flags = 0;
        return 0;
    }

    b_res->start = min_align;
    b_res->end   = size0 + min_align - 1;
    b_res->flags |= IORESOURCE_STARTALIGN;

    if (size1 > size0 && realloc_head) {
        add_to_list(realloc_head, bus->self, b_res, size1 - size0, min_align);
        dev_printk(KERN_DEBUG, &bus->self->dev, "bridge window %pR to %pR add_size %llx\n", b_res, &bus->busn_res, (uint64_t)size1 - size0);
    }

    return 0;
}

/**
 * @brief 返回 CardBus 资源的固定对齐
 *
 * @details IO 与内存资源分别返回对应的固定窗口大小，其他类型返回 0。
 *
 * @param[in] res 目标资源
 * @return 对齐值；类型不匹配返回 0
 */
uint64_t pci_cardbus_resource_alignment(struct resource *res)
{
    if (res->flags & IORESOURCE_IO) {
        return pci_cardbus_io_size;
    }

    if (res->flags & IORESOURCE_MEM) {
        return pci_cardbus_mem_size;
    }

    return 0;
}

/**
 * @brief 为 CardBus 桥预留四个窗口的尺寸
 *
 * @details 已挂接父资源的窗口跳过；两个 IO 窗口各预留固定大小；内存窗口
 *          在桥支持预取时拆分为一个预取窗口和一个非预取窗口，否则为非预取
 *          窗口预留双倍大小。提供 realloc_head 时同时登记可选扩展。
 *
 * @param[in] bus          目标总线
 * @param[in] realloc_head 可选扩展登记链表
 */
static void pci_bus_size_cardbus(struct pci_bus *bus, list_head_t *realloc_head)
{
    struct pci_dev  *bridge       = bus->self;
    struct resource *b_res        = &bridge->resource[PCI_BRIDGE_RESOURCES];
    resource_size_t  b_res_3_size = pci_cardbus_mem_size * 2;
    uint16_t         ctrl;

    if (b_res[0].parent) {
        goto handle_b_res_1;
    }

    /*
     * Reserve some resources for CardBus.  We reserve
     * a fixed amount of bus space for CardBus bridges.
     */
    b_res[0].start = pci_cardbus_io_size;
    b_res[0].end   = b_res[0].start + pci_cardbus_io_size - 1;
    b_res[0].flags |= IORESOURCE_IO | IORESOURCE_STARTALIGN;

    if (realloc_head) {
        b_res[0].end -= pci_cardbus_io_size;
        add_to_list(realloc_head, bridge, b_res, pci_cardbus_io_size, pci_cardbus_io_size);
    }

handle_b_res_1:

    if (b_res[1].parent) {
        goto handle_b_res_2;
    }

    b_res[1].start = pci_cardbus_io_size;
    b_res[1].end   = b_res[1].start + pci_cardbus_io_size - 1;
    b_res[1].flags |= IORESOURCE_IO | IORESOURCE_STARTALIGN;

    if (realloc_head) {
        b_res[1].end -= pci_cardbus_io_size;
        add_to_list(realloc_head, bridge, b_res + 1, pci_cardbus_io_size, pci_cardbus_io_size);
    }

handle_b_res_2:
    /* MEM1 must not be pref mmio */
    pci_read_config_word(bridge, PCI_CB_BRIDGE_CONTROL, &ctrl);

    if (ctrl & PCI_CB_BRIDGE_CTL_PREFETCH_MEM1) {
        ctrl &= ~PCI_CB_BRIDGE_CTL_PREFETCH_MEM1;
        pci_write_config_word(bridge, PCI_CB_BRIDGE_CONTROL, ctrl);
        pci_read_config_word(bridge, PCI_CB_BRIDGE_CONTROL, &ctrl);
    }

    /*
     * Check whether prefetchable memory is supported
     * by this bridge.
     */
    pci_read_config_word(bridge, PCI_CB_BRIDGE_CONTROL, &ctrl);

    if (!(ctrl & PCI_CB_BRIDGE_CTL_PREFETCH_MEM0)) {
        ctrl |= PCI_CB_BRIDGE_CTL_PREFETCH_MEM0;
        pci_write_config_word(bridge, PCI_CB_BRIDGE_CONTROL, ctrl);
        pci_read_config_word(bridge, PCI_CB_BRIDGE_CONTROL, &ctrl);
    }

    if (b_res[2].parent) {
        goto handle_b_res_3;
    }

    /*
     * If we have prefetchable memory support, allocate
     * two regions.  Otherwise, allocate one region of
     * twice the size.
     */
    if (ctrl & PCI_CB_BRIDGE_CTL_PREFETCH_MEM0) {
        b_res[2].start = pci_cardbus_mem_size;
        b_res[2].end   = b_res[2].start + pci_cardbus_mem_size - 1;
        b_res[2].flags |= IORESOURCE_MEM | IORESOURCE_PREFETCH | IORESOURCE_STARTALIGN;

        if (realloc_head) {
            b_res[2].end -= pci_cardbus_mem_size;
            add_to_list(realloc_head, bridge, b_res + 2, pci_cardbus_mem_size, pci_cardbus_mem_size);
        }

        /* reduce that to half */
        b_res_3_size = pci_cardbus_mem_size;
    }

handle_b_res_3:

    if (b_res[3].parent) {
        goto handle_done;
    }

    b_res[3].start = pci_cardbus_mem_size;
    b_res[3].end   = b_res[3].start + b_res_3_size - 1;
    b_res[3].flags |= IORESOURCE_MEM | IORESOURCE_STARTALIGN;

    if (realloc_head) {
        b_res[3].end -= b_res_3_size;
        add_to_list(realloc_head, bridge, b_res + 3, b_res_3_size, pci_cardbus_mem_size);
    }

handle_done:;
}

/**
 * @brief 深度优先计算整棵总线树的窗口尺寸
 *
 * @details 先递归处理下级桥：CardBus 走固定尺寸预留，PCI 桥继续下钻。根
 *          总线到此返回；其余总线先探测桥支持的窗口，再按 64 位预取、
 *          32 位预取、非预取三级策略计算 IO 与内存窗口大小，热插拔桥还会
 *          追加预留。
 *
 * @param[in] bus          起始总线
 * @param[in] realloc_head 可选扩展登记链表，可为 NULL
 */
void __pci_bus_size_bridges(struct pci_bus *bus, list_head_t *realloc_head)
{
    struct pci_dev  *dev;
    uint64_t         mask, prefmask, type2 = 0, type3 = 0;
    resource_size_t  additional_mem_size = 0, additional_io_size = 0;
    struct resource *b_res;
    int              ret;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        struct pci_bus *b = dev->subordinate;

        if (!b) {
            continue;
        }

        switch (dev->class >> 8) {
            case PCI_CLASS_BRIDGE_CARDBUS:
                pci_bus_size_cardbus(b, realloc_head);
                break;

            case PCI_CLASS_BRIDGE_PCI:
            default:
                __pci_bus_size_bridges(b, realloc_head);
                break;
        }
    }

    /* The root bus? */
    if (pci_is_root_bus(bus)) {
        return;
    }

    switch (bus->self->class >> 8) {
        case PCI_CLASS_BRIDGE_CARDBUS:
            /* don't size cardbuses yet. */
            break;

        case PCI_CLASS_BRIDGE_PCI:
            pci_bridge_check_ranges(bus);

            if (bus->self->is_hotplug_bridge) {
                additional_io_size  = pci_hotplug_io_size;
                additional_mem_size = pci_hotplug_mem_size;
            }

        /* Fall through */
        default:
            pbus_size_io(bus, realloc_head ? 0 : additional_io_size, additional_io_size, realloc_head);

            /*
             * If there's a 64-bit prefetchable MMIO window, compute
             * the size required to put all 64-bit prefetchable
             * resources in it.
             */
            b_res    = &bus->self->resource[PCI_BRIDGE_RESOURCES];
            mask     = IORESOURCE_MEM;
            prefmask = IORESOURCE_MEM | IORESOURCE_PREFETCH;

            if (b_res[2].flags & IORESOURCE_MEM_64) {
                prefmask |= IORESOURCE_MEM_64;
                ret = pbus_size_mem(
                    bus, prefmask, prefmask, prefmask, prefmask, realloc_head ? 0 : additional_mem_size, additional_mem_size, realloc_head);

                /*
                 * If successful, all non-prefetchable resources
                 * and any 32-bit prefetchable resources will go in
                 * the non-prefetchable window.
                 */
                if (ret == 0) {
                    mask  = prefmask;
                    type2 = prefmask & ~IORESOURCE_MEM_64;
                    type3 = prefmask & ~IORESOURCE_PREFETCH;
                }
            }

            /*
             * If there is no 64-bit prefetchable window, compute the
             * size required to put all prefetchable resources in the
             * 32-bit prefetchable window (if there is one).
             */
            if (!type2) {
                prefmask &= ~IORESOURCE_MEM_64;
                ret = pbus_size_mem(
                    bus, prefmask, prefmask, prefmask, prefmask, realloc_head ? 0 : additional_mem_size, additional_mem_size, realloc_head);

                /*
                 * If successful, only non-prefetchable resources
                 * will go in the non-prefetchable window.
                 */
                if (ret == 0) {
                    mask = prefmask;
                } else {
                    additional_mem_size += additional_mem_size;
                }

                type2 = type3 = IORESOURCE_MEM;
            }

            /*
             * Compute the size required to put everything else in the
             * non-prefetchable window.  This includes:
             *
             *   - all non-prefetchable resources
             *   - 32-bit prefetchable resources if there's a 64-bit
             *     prefetchable window or no prefetchable window at all
             *   - 64-bit prefetchable resources if there's no
             *     prefetchable window at all
             *
             * Note that the strategy in __pci_assign_resource() must
             * match that used here.  Specifically, we cannot put a
             * 32-bit prefetchable resource in a 64-bit prefetchable
             * window.
             */
            pbus_size_mem(bus, mask, IORESOURCE_MEM, type2, type3, realloc_head ? 0 : additional_mem_size, additional_mem_size, realloc_head);
            break;
    }
}

/**
 * @brief 计算总线树的窗口尺寸
 *
 * @details 不登记可选扩展的入口，内部调用 __pci_bus_size_bridges。
 *
 * @param[in] bus 起始总线
 */
void pci_bus_size_bridges(struct pci_bus *bus)
{
    __pci_bus_size_bridges(bus, NULL);
}

EXPORT_SYMBOL(pci_bus_size_bridges);

/**
 * @brief 深度优先分配总线树资源并写回桥窗口
 *
 * @details 先分配本总线上的设备资源，再对每座桥递归分配其下级总线，最后
 *          按桥类型调用 pci_setup_bridge 或 pci_setup_cardbus 写回窗口；
 *          其他类型只打印提示。
 *
 * @param[in] bus          起始总线
 * @param[in] realloc_head 可选扩展请求列表，可为 NULL
 * @param[in] fail_head    失败资源登记链表，可为 NULL
 */
void __pci_bus_assign_resources(const struct pci_bus *bus, list_head_t *realloc_head, list_head_t *fail_head)
{
    struct pci_bus *b;
    struct pci_dev *dev;

    pbus_assign_resources_sorted(bus, realloc_head, fail_head);

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        b = dev->subordinate;

        if (!b) {
            continue;
        }

        __pci_bus_assign_resources(b, realloc_head, fail_head);

        switch (dev->class >> 8) {
            case PCI_CLASS_BRIDGE_PCI:
                if (!pci_is_enabled(dev)) {
                    pci_setup_bridge(b);
                }

                break;

            case PCI_CLASS_BRIDGE_CARDBUS:
                pci_setup_cardbus(b);
                break;

            default:
                dev_info(&dev->dev, "not setting up bridge for bus %04x:%02x\n", pci_domain_nr(b), b->number);
                break;
        }
    }
}

/**
 * @brief 分配总线树资源并写回桥窗口
 *
 * @details 不带可选扩展与失败登记链表的入口。
 *
 * @param[in] bus 起始总线
 */
void pci_bus_assign_resources(const struct pci_bus *bus)
{
    __pci_bus_assign_resources(bus, NULL, NULL);
}

EXPORT_SYMBOL(pci_bus_assign_resources);

/**
 * @brief 分配桥自身资源后递归分配其下级总线
 *
 * @details 先分配桥设备的 BAR 资源；桥没有下级总线时返回；否则递归分配
 *          下级总线，并按其类型写回 PCI 或 CardBus 窗口。
 *
 * @param[in] bridge    桥设备
 * @param[in] add_head  可选扩展请求列表
 * @param[in] fail_head 失败资源登记链表
 */
static void __pci_bridge_assign_resources(const struct pci_dev *bridge, list_head_t *add_head, list_head_t *fail_head)
{
    struct pci_bus *b;

    pdev_assign_resources_sorted((struct pci_dev *)bridge, add_head, fail_head);

    b = bridge->subordinate;

    if (!b) {
        return;
    }

    __pci_bus_assign_resources(b, add_head, fail_head);

    switch (bridge->class >> 8) {
        case PCI_CLASS_BRIDGE_PCI:
            pci_setup_bridge(b);
            break;

        case PCI_CLASS_BRIDGE_CARDBUS:
            pci_setup_cardbus(b);
            break;

        default:
            dev_info(&bridge->dev, "not setting up bridge for bus %04x:%02x\n", pci_domain_nr(b), b->number);
            break;
    }
}

/**
 * @brief 释放桥的某个窗口及其子资源
 *
 * @details 按失败类型选择窗口：IO 对应窗口 0，非预取内存对应窗口 1，
 *          预取或 64 位预取对应窗口 2；未挂接父资源时直接返回。释放前先
 *          递归释放子资源，成功后保留窗口大小并调用 __pci_setup_bridge
 *          关闭该窗口，最后恢复原标志供后续复用。
 *
 * @param[in] bus  目标桥的下级总线
 * @param[in] type 触发释放的失败类型
 */
static void pci_bridge_release_resources(struct pci_bus *bus, uint64_t type)
{
    struct pci_dev  *dev = bus->self;
    struct resource *r;
    uint64_t         type_mask = IORESOURCE_IO | IORESOURCE_MEM | IORESOURCE_PREFETCH | IORESOURCE_MEM_64;
    unsigned         old_flags = 0;
    struct resource *b_res;
    int              idx = 1;

    b_res                = &dev->resource[PCI_BRIDGE_RESOURCES];

    /*
     *     1. if there is io port assign fail, will release bridge
     *    io port.
     *     2. if there is non pref mmio assign fail, release bridge
     *    nonpref mmio.
     *     3. if there is 64bit pref mmio assign fail, and bridge pref
     *    is 64bit, release bridge pref mmio.
     *     4. if there is pref mmio assign fail, and bridge pref is
     *    32bit mmio, release bridge pref mmio
     *     5. if there is pref mmio assign fail, and bridge pref is not
     *    assigned, release bridge nonpref mmio.
     */
    if (type & IORESOURCE_IO) {
        idx = 0;
    } else if (!(type & IORESOURCE_PREFETCH)) {
        idx = 1;
    } else if ((type & IORESOURCE_MEM_64) && (b_res[2].flags & IORESOURCE_MEM_64)) {
        idx = 2;
    } else if (!(b_res[2].flags & IORESOURCE_MEM_64) && (b_res[2].flags & IORESOURCE_PREFETCH)) {
        idx = 2;
    } else {
        idx = 1;
    }

    r = &b_res[idx];

    if (!r->parent) {
        return;
    }

    /*
     * if there are children under that, we should release them
     *  all
     */
    release_child_resources(r);

    if (!release_resource(r)) {
        type = old_flags = r->flags & type_mask;
        dev_printk(KERN_DEBUG, &dev->dev, "resource %d %pR released\n", PCI_BRIDGE_RESOURCES + idx, r);
        /* keep the old size */
        r->end   = resource_size(r) - 1;
        r->start = 0;
        r->flags = 0;

        /* avoiding touch the one without PREF */
        if (type & IORESOURCE_PREFETCH) {
            type = IORESOURCE_PREFETCH;
        }

        __pci_setup_bridge(bus, type);
        /* for next child res under same bridge */
        r->flags = old_flags;
    }
}

enum release_type {
    leaf_only,
    whole_subtree,
};

/**
 * @brief 自底向上释放可重分配的桥窗口
 *
 * @details 先递归处理下级 PCI 桥，并把当前总线标记为非叶子；随后仅对
 *          非根总线上的 PCI 桥生效：whole_subtree 模式释放整棵子树，
 *          leaf_only 模式只释放没有下级桥的叶子桥窗口。
 *
 * @param[in] bus      起始总线
 * @param[in] type     触发释放的失败类型
 * @param[in] rel_type 释放范围
 */
static void pci_bus_release_bridge_resources(struct pci_bus *bus, uint64_t type, enum release_type rel_type)
{
    struct pci_dev *dev;
    bool            is_leaf_bridge = true;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        struct pci_bus *b = dev->subordinate;

        if (!b) {
            continue;
        }

        is_leaf_bridge = false;

        if ((dev->class >> 8) != PCI_CLASS_BRIDGE_PCI) {
            continue;
        }

        if (rel_type == whole_subtree) {
            pci_bus_release_bridge_resources(b, type, whole_subtree);
        }
    }

    if (pci_is_root_bus(bus)) {
        return;
    }

    if ((bus->self->class >> 8) != PCI_CLASS_BRIDGE_PCI) {
        return;
    }

    if ((rel_type == whole_subtree) || is_leaf_bridge) {
        pci_bridge_release_resources(bus, type);
    }
}

/**
 * @brief 打印总线上已分配的资源
 *
 * @details 跳过空资源、end 为 0 与标志为空的条目，其余按序号打印区间。
 *
 * @param[in] bus 目标总线
 */
static void pci_bus_dump_res(struct pci_bus *bus)
{
    struct resource *res;
    int              i;

    pci_bus_for_each_resource(bus, res, i)
    {
        if (!res || !res->end || !res->flags) {
            continue;
        }

        dev_printk(KERN_DEBUG, &bus->dev, "resource %d %pR\n", i, res);
    }
}

/**
 * @brief 递归打印整棵总线树的资源分布
 *
 * @details 先打印当前总线，再对每座桥递归打印其下级总线。
 *
 * @param[in] bus 起始总线
 */
static void pci_bus_dump_resources(struct pci_bus *bus)
{
    struct pci_bus *b;
    struct pci_dev *dev;

    pci_bus_dump_res(bus);

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        b = dev->subordinate;

        if (!b) {
            continue;
        }

        pci_bus_dump_resources(b);
    }
}

/**
 * @brief 计算总线子树的最大深度
 *
 * @details 递归求各子总线深度，取最大值加一；叶子总线返回 0。
 *
 * @param[in] bus 起始总线
 * @return 以边数计的最大深度
 */
static int pci_bus_get_depth(struct pci_bus *bus)
{
    int             depth = 0;
    struct pci_bus *child_bus;

    list_for_each_entry(child_bus, &bus->children, node)
    {
        int ret;

        ret = pci_bus_get_depth(child_bus);

        if (ret + 1 > depth) {
            depth = ret + 1;
        }
    }

    return depth;
}

/*
 * -1: undefined, will auto detect later
 *  0: disabled by user
 *  1: disabled by auto detect
 *  2: enabled by user
 *  3: enabled by auto detect
 */
enum enable_type {
    undefined = -1,
    user_disabled,
    auto_disabled,
    user_enabled,
    auto_enabled,
};

static enum enable_type pci_realloc_enable = undefined;

/**
 * @brief 解析资源重分配的启动参数
 *
 * @details 识别 off 与 on 两种取值，分别记为用户禁用与用户启用；其他取值
 *          保持未定义状态，由后续自动检测决定。
 *
 * @param[in] str 参数字符串
 */
void __init pci_realloc_get_opt(char *str)
{
    if (!strncmp(str, "off", 3)) {
        pci_realloc_enable = user_disabled;
    } else if (!strncmp(str, "on", 2)) {
        pci_realloc_enable = user_enabled;
    }
}

/**
 * @brief 判断资源重分配是否已启用
 *
 * @details 启用状态达到用户启用或自动启用时返回真。
 *
 * @param[in] enable 当前启用状态
 * @return true 表示已启用；否则返回 false
 */
static bool pci_realloc_enabled(enum enable_type enable)
{
    return enable >= user_enabled;
}

#if defined(CONFIG_PCI_IOV) && defined(CONFIG_PCI_REALLOC_ENABLE_AUTO)
/**
 * @brief pci_walk_bus 回调：检查 SR-IOV 资源是否未分配
 *
 * @details 逐个检查设备的 SR-IOV 资源，标志为空表示根本未实现，跳过；
 *          只要有一个资源换算后的总线地址为 0，就置位输出标志并返回 1
 *          以提前终止遍历。
 *
 * @param[in]  dev  目标设备
 * @param[out] data bool 型标志指针
 * @return 发现未分配资源返回 1；否则返回 0
 */
static int iov_resources_unassigned(struct pci_dev *dev, void *data)
{
    int   i;
    bool *unassigned = data;

    for (i = PCI_IOV_RESOURCES; i <= PCI_IOV_RESOURCE_END; i++) {
        struct resource      *r = &dev->resource[i];
        struct pci_bus_region region;

        /* Not assigned or rejected by kernel? */
        if (!r->flags) {
            continue;
        }

        pcibios_resource_to_bus(dev->bus, &region, r);

        if (!region.start) {
            *unassigned = true;
            return 1; /* return early from pci_walk_bus() */
        }
    }

    return 0;
}

/**
 * @brief 检测是否需要自动启用资源重分配
 *
 * @details 已显式配置过时直接沿用；否则遍历起始总线下的设备，只要存在
 *          总线地址为 0 的 SR-IOV 资源，就返回 auto_enabled。
 *
 * @param[in] bus          起始总线
 * @param[in] enable_local 当前启用状态
 * @return 更新后的启用状态
 */
static enum enable_type pci_realloc_detect(struct pci_bus *bus, enum enable_type enable_local)
{
    bool unassigned = false;

    if (enable_local != undefined) {
        return enable_local;
    }

    pci_walk_bus(bus, iov_resources_unassigned, &unassigned);

    if (unassigned) {
        return auto_enabled;
    }

    return enable_local;
}
#else
/**
 * @brief 自动检测不可用时的退化实现
 *
 * @details 未编译 IOV 或自动重分配检测时，直接沿用传入的启用状态。
 *
 * @param[in] bus          起始总线（未使用）
 * @param[in] enable_local 当前启用状态
 * @return 原样返回 enable_local
 */
static enum enable_type pci_realloc_detect(struct pci_bus *bus, enum enable_type enable_local)
{
    return enable_local;
}
#endif

/**
 * @brief 为根总线下的未分配资源做多轮分配尝试
 *
 * @details 首次尝试不动桥窗口；若存在失败资源，则释放叶子桥窗口、恢复
 *          失败资源快照后重试，后续轮次逐步扩大释放范围，直到成功、达到
 *          最大尝试次数或遍历完总线深度。最后一轮把可选扩展列表当作必须
 *          满足的资源一起分配，结束后打印各总线资源分布。
 *
 * @param[in] bus 根总线
 */
void pci_assign_unassigned_root_bus_resources(struct pci_bus *bus)
{
    LIST_HEAD(realloc_head); /* list of resources that
                    want additional resources */
    list_head_t      *add_list    = NULL;
    int               tried_times = 0;
    enum release_type rel_type    = leaf_only;
    LIST_HEAD(fail_head);
    struct pci_dev_resource *fail_res;
    uint64_t                 type_mask   = IORESOURCE_IO | IORESOURCE_MEM | IORESOURCE_PREFETCH | IORESOURCE_MEM_64;
    int                      pci_try_num = 1;
    enum enable_type         enable_local;

    /* don't realloc if asked to do so */
    enable_local = pci_realloc_detect(bus, pci_realloc_enable);

    if (pci_realloc_enabled(enable_local)) {
        int max_depth = pci_bus_get_depth(bus);

        pci_try_num   = max_depth + 1;
        dev_printk(KERN_DEBUG, &bus->dev, "max bus depth: %d pci_try_num: %d\n", max_depth, pci_try_num);
    }

again:

    /*
     * last try will use add_list, otherwise will try good to have as
     * must have, so can realloc parent bridge resource
     */
    if (tried_times + 1 == pci_try_num) {
        add_list = &realloc_head;
    }

    /* Depth first, calculate sizes and alignments of all
       subordinate buses. */
    __pci_bus_size_bridges(bus, add_list);

    /* Depth last, allocate resources and update the hardware. */
    __pci_bus_assign_resources(bus, add_list, &fail_head);

    if (add_list) {
        BUG_ON(!list_empty(add_list));
    }

    tried_times++;

    /* any device complain? */
    if (list_empty(&fail_head)) {
        goto dump;
    }

    if (tried_times >= pci_try_num) {
        if (enable_local == undefined) {
            dev_info(&bus->dev, "Some PCI device resources are unassigned, try booting with pci=realloc\n");
        } else if (enable_local == auto_enabled) {
            dev_info(&bus->dev, "Automatically enabled pci realloc, if you have problem, try booting with pci=realloc=off\n");
        }

        free_list(&fail_head);
        goto dump;
    }

    dev_printk(KERN_DEBUG, &bus->dev, "No. %d try to assign unassigned res\n", tried_times + 1);

    /* third times and later will not check if it is leaf */
    if ((tried_times + 1) > 2) {
        rel_type = whole_subtree;
    }

    /*
     * Try to release leaf bridge's resources that doesn't fit resource of
     * child device under that bridge
     */
    list_for_each_entry(fail_res, &fail_head, list) pci_bus_release_bridge_resources(fail_res->dev->bus, fail_res->flags & type_mask, rel_type);

    /* restore size and flags */
    list_for_each_entry(fail_res, &fail_head, list)
    {
        struct resource *res = fail_res->res;

        res->start           = fail_res->start;
        res->end             = fail_res->end;
        res->flags           = fail_res->flags;

        if (fail_res->dev->subordinate) {
            res->flags = 0;
        }
    }
    free_list(&fail_head);

    goto again;

dump:
    /* dump the resource on buses */
    pci_bus_dump_resources(bus);
}

/**
 * @brief 为所有根总线分配未分配资源
 *
 * @details 遍历全局根总线链表，逐个执行多轮资源分配。
 */
void __init pci_assign_unassigned_resources(void)
{
    struct pci_bus *root_bus;

    list_for_each_entry(root_bus, &pci_root_buses, node) pci_assign_unassigned_root_bus_resources(root_bus);
}

/**
 * @brief 为指定桥的下级总线分配资源
 *
 * @details 最多尝试两轮：先计算尺寸并分配；失败时释放整棵子树的桥窗口、
 *          恢复失败资源快照后重试。结束后重新使能桥并设置总线主控。
 *
 * @param[in] bridge 目标桥设备
 */
void pci_assign_unassigned_bridge_resources(struct pci_dev *bridge)
{
    struct pci_bus *parent = bridge->subordinate;
    LIST_HEAD(add_list); /* list of resources that
                    want additional resources */
    int tried_times = 0;
    LIST_HEAD(fail_head);
    struct pci_dev_resource *fail_res;
    int                      retval;
    uint64_t                 type_mask = IORESOURCE_IO | IORESOURCE_MEM | IORESOURCE_PREFETCH | IORESOURCE_MEM_64;

again:
    __pci_bus_size_bridges(parent, &add_list);
    __pci_bridge_assign_resources(bridge, &add_list, &fail_head);
    BUG_ON(!list_empty(&add_list));
    tried_times++;

    if (list_empty(&fail_head)) {
        goto enable_all;
    }

    if (tried_times >= 2) {
        /* still fail, don't need to try more */
        free_list(&fail_head);
        goto enable_all;
    }

    printk(KERN_DEBUG "PCI: No. %d try to assign unassigned res\n", tried_times + 1);

    /*
     * Try to release leaf bridge's resources that doesn't fit resource of
     * child device under that bridge
     */
    list_for_each_entry(fail_res, &fail_head, list) pci_bus_release_bridge_resources(fail_res->dev->bus, fail_res->flags & type_mask, whole_subtree);

    /* restore size and flags */
    list_for_each_entry(fail_res, &fail_head, list)
    {
        struct resource *res = fail_res->res;

        res->start           = fail_res->start;
        res->end             = fail_res->end;
        res->flags           = fail_res->flags;

        if (fail_res->dev->subordinate) {
            res->flags = 0;
        }
    }
    free_list(&fail_head);

    goto again;

enable_all:
    retval = pci_reenable_device(bridge);

    if (retval) {
        dev_err(&bridge->dev, "Error reenabling bridge (%d)\n", retval);
    }

    pci_set_master(bridge);
}

EXPORT_SYMBOL_GPL(pci_assign_unassigned_bridge_resources);

/**
 * @brief 为总线上的桥及其总线分配资源
 *
 * @details 在读锁保护下遍历总线的桥设备，为其下级总线计算尺寸并登记可选
 *          扩展；释放读锁后统一分配本总线资源。
 *
 * @param[in] bus 目标总线
 */
void pci_assign_unassigned_bus_resources(struct pci_bus *bus)
{
    struct pci_dev *dev;
    LIST_HEAD(add_list); /* list of resources that
                    want additional resources */

    down_read(&pci_bus_sem);

    list_for_each_entry(dev, &bus->devices, bus_list) if (pci_is_bridge(dev) && pci_has_subordinate(dev))
        __pci_bus_size_bridges(dev->subordinate, &add_list);

    up_read(&pci_bus_sem);
    __pci_bus_assign_resources(bus, &add_list, NULL);
    BUG_ON(!list_empty(&add_list));
}
