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
 * @file bus.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  drivers/pci/bus.c
 *
 * From setup-res.c, by:
 *  Dave Rusling (david.rusling@reo.mts.dec.com)
 *  David Mosberger (davidm@cs.arizona.edu)
 *  David Miller (davem@redhat.com)
 *  Ivan Kokshaysky (ink@jurassic.park.msu.ru)
 */
#include <linux/errno.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>

#include "pci.h"

/**
 * @brief 向 host bridge 窗口链表追加一个资源窗口
 *
 * @details 分配窗口包装结构，记录资源指针与 CPU/总线地址偏移，再挂到链表
 *          尾部；分配失败时只打印错误，调用方无法感知。
 *
 * @param[in] resources 窗口链表头
 * @param[in] res       窗口资源
 * @param[in] offset    该窗口的地址偏移
 */
void pci_add_resource_offset(list_head_t *resources, struct resource *res, resource_size_t offset)
{
    struct pci_host_bridge_window *window;

    window = kzalloc(sizeof(struct pci_host_bridge_window), GFP_KERNEL);

    if (!window) {
        printk(KERN_ERR "PCI: can't add host bridge window %pR\n", res);
        return;
    }

    window->res    = res;
    window->offset = offset;
    list_add_tail(&window->list, resources);
}

EXPORT_SYMBOL(pci_add_resource_offset);

/**
 * @brief 追加一个偏移为 0 的 host bridge 窗口
 *
 * @param[in] resources 窗口链表头
 * @param[in] res       窗口资源
 */
void pci_add_resource(list_head_t *resources, struct resource *res)
{
    pci_add_resource_offset(resources, res, 0);
}

EXPORT_SYMBOL(pci_add_resource);

/**
 * @brief 释放窗口链表中的所有包装结构
 *
 * @details 逐个摘链并释放 pci_host_bridge_window，但不会释放窗口指向的
 *          resource 本身。
 *
 * @param[in] resources 窗口链表头
 */
void pci_free_resource_list(list_head_t *resources)
{
    struct pci_host_bridge_window *window, *tmp;

    list_for_each_entry_safe(window, tmp, resources, list)
    {
        list_del(&window->list);
        kfree(window);
    }
}

EXPORT_SYMBOL(pci_free_resource_list);

/**
 * @brief 把额外资源登记到总线上
 *
 * @details 分配总线资源包装结构，记录资源与标志后追加到 bus->resources；
 *          分配失败时打印错误并返回。
 *
 * @param[in] bus   目标总线
 * @param[in] res   资源
 * @param[in] flags 资源标志
 */
void pci_bus_add_resource(struct pci_bus *bus, struct resource *res, uint32_t flags)
{
    struct pci_bus_resource *bus_res;

    bus_res = kzalloc(sizeof(struct pci_bus_resource), GFP_KERNEL);

    if (!bus_res) {
        dev_err(&bus->dev, "can't add %pR resource\n", res);
        return;
    }

    bus_res->res   = res;
    bus_res->flags = flags;
    list_add_tail(&bus_res->list, &bus->resources);
}

/**
 * @brief 按序号取总线的资源
 *
 * @details 前几个序号映射到 bus->resource 固定槽位，超出部分在
 *          bus->resources 链表中顺序查找。
 *
 * @param[in] bus 目标总线
 * @param[in] n   资源序号
 * @return 对应资源；序号越界返回 NULL
 *
 * @note 序号为负时不会走链表分支，会直接用负下标访问固定槽位数组。
 *       属代码现状，本批仅登记不改。
 */
struct resource *pci_bus_resource_n(const struct pci_bus *bus, int n)
{
    struct pci_bus_resource *bus_res;

    if (n < PCI_BRIDGE_RESOURCE_NUM) {
        return bus->resource[n];
    }

    n -= PCI_BRIDGE_RESOURCE_NUM;
    list_for_each_entry(bus_res, &bus->resources, list)
    {
        if (n-- == 0) {
            return bus_res->res;
        }
    }
    return NULL;
}

EXPORT_SYMBOL_GPL(pci_bus_resource_n);

/**
 * @brief 清空总线的全部资源登记
 *
 * @details 固定槽位只置 NULL，不释放资源；链表中的包装结构逐个摘链释放。
 *
 * @param[in] bus 目标总线
 */
void pci_bus_remove_resources(struct pci_bus *bus)
{
    int                      i;
    struct pci_bus_resource *bus_res, *tmp;

    for (i = 0; i < PCI_BRIDGE_RESOURCE_NUM; i++) {
        bus->resource[i] = NULL;
    }

    list_for_each_entry_safe(bus_res, tmp, &bus->resources, list)
    {
        list_del(&bus_res->list);
        kfree(bus_res);
    }
}

static struct pci_bus_region pci_32_bit = {0, 0xffffffffULL};
#ifdef CONFIG_ARCH_DMA_ADDR_T_64BIT
static struct pci_bus_region pci_64_bit = {0, (dma_addr_t)0xffffffffffffffffULL};
static struct pci_bus_region pci_high   = {(dma_addr_t)0x100000000ULL, (dma_addr_t)0xffffffffffffffffULL};
#endif

/**
 * @brief 按总线地址区域裁剪一个 CPU 地址资源。
 *
 * res 里存的是 CPU 地址，先换算成 bus 上的总线地址，再把区间起止夹到
 * region 之内，从而控制我们分配出去的总线地址（例如要求资源能被 32 位
 * BAR 映射）。夹完后若区间变空（end 小于 start），把 res->end 置成
 * start 减 1 表示空区间，否则把裁剪结果换算回 CPU 地址写回 res。
 *
 * @param[in] bus 资源所在总线，用于双向地址换算
 * @param[in,out] res 待裁剪的资源，就地更新
 * @param[in] region 允许的总线地址区域
 */
static void pci_clip_resource_to_region(struct pci_bus *bus, struct resource *res, struct pci_bus_region *region)
{
    struct pci_bus_region r;

    pcibios_resource_to_bus(bus, &r, res);

    if (r.start < region->start) {
        r.start = region->start;
    }

    if (r.end > region->end) {
        r.end = region->end;
    }

    if (r.end < r.start) {
        res->end = res->start - 1;
    } else {
        pcibios_bus_to_resource(bus, res, &r);
    }
}

/**
 * @brief 在限定总线地址区域内为资源寻找可用窗口
 *
 * @details 遍历总线的全部资源，按类型掩码与预取属性筛选候选窗口；把候选
 *          裁剪到允许区域后，用其起点覆盖 min、终点作为上界，调用
 *          allocate_resource 尝试分配，任一候选成功即返回。
 *
 * @param[in] bus         目标总线
 * @param[in] res         待分配资源
 * @param[in] size        资源大小
 * @param[in] align       对齐要求
 * @param[in] min         最小地址
 * @param[in] type_mask   资源类型掩码
 * @param[in] alignf      可选的对齐回调
 * @param[in] alignf_data 对齐回调私有数据
 * @param[in] region      允许的总线地址区域
 * @return 0 表示分配成功；所有候选都失败返回 -ENOMEM
 */
static int pci_bus_alloc_from_region(
    struct pci_bus *bus, struct resource *res, resource_size_t size, resource_size_t align, resource_size_t min, uint64_t type_mask,
    resource_size_t (*alignf)(void *, const struct resource *, resource_size_t, resource_size_t), void *alignf_data, struct pci_bus_region *region)
{
    int              i, ret;
    struct resource *r, avail;
    resource_size_t  max;

    type_mask |= IORESOURCE_TYPE_BITS;

    pci_bus_for_each_resource(bus, r, i)
    {
        if (!r) {
            continue;
        }

        /* type_mask must match */
        if ((res->flags ^ r->flags) & type_mask) {
            continue;
        }

        /* We cannot allocate a non-prefetching resource
           from a pre-fetching area */
        if ((r->flags & IORESOURCE_PREFETCH) && !(res->flags & IORESOURCE_PREFETCH)) {
            continue;
        }

        avail = *r;
        pci_clip_resource_to_region(bus, &avail, region);

        /*
         * "min" is typically PCIBIOS_MIN_IO or PCIBIOS_MIN_MEM to
         * protect badly documented motherboard resources, but if
         * this is an already-configured bridge window, its start
         * overrides "min".
         */
        if (avail.start) {
            min = avail.start;
        }

        max = avail.end;

        /* Ok, try it out.. */
        ret = allocate_resource(r, res, size, min, max, align, alignf, alignf_data);

        if (ret == 0) {
            return 0;
        }
    }
    return -ENOMEM;
}

/**
 * @brief 为设备资源在父总线上分配地址窗口
 *
 * @details 支持 64 位 DMA 地址时，64 位内存资源先尝试高地址区，再退回
 *          64 位全区间；其余资源都在 32 位总线地址区内分配。
 *
 * @param[in] bus         目标总线
 * @param[in] res         待分配资源
 * @param[in] size        资源大小
 * @param[in] align       对齐要求
 * @param[in] min         最小地址
 * @param[in] type_mask   资源类型掩码
 * @param[in] alignf      可选的对齐回调
 * @param[in] alignf_data 对齐回调私有数据
 * @return 0 表示分配成功；否则返回负错误码
 */
int pci_bus_alloc_resource(
    struct pci_bus *bus, struct resource *res, resource_size_t size, resource_size_t align, resource_size_t min, uint64_t type_mask,
    resource_size_t (*alignf)(void *, const struct resource *, resource_size_t, resource_size_t), void *alignf_data)
{
#ifdef CONFIG_ARCH_DMA_ADDR_T_64BIT
    int rc;

    if (res->flags & IORESOURCE_MEM_64) {
        rc = pci_bus_alloc_from_region(bus, res, size, align, min, type_mask, alignf, alignf_data, &pci_high);

        if (rc == 0) {
            return 0;
        }

        return pci_bus_alloc_from_region(bus, res, size, align, min, type_mask, alignf, alignf_data, &pci_64_bit);
    }

#endif

    return pci_bus_alloc_from_region(bus, res, size, align, min, type_mask, alignf, alignf_data, &pci_32_bit);
}

EXPORT_SYMBOL(pci_bus_alloc_resource);

/**
 * @brief 平台相关的总线资源普查钩子
 *
 * @details 默认弱实现为空，架构或板级代码可覆盖。
 *
 * @param[in] bus 目标总线（默认实现未使用）
 */
void __weak pcibios_resource_survey_bus(struct pci_bus *bus) {}

/**
 * @brief 把单个设备接入驱动模型
 *
 * @details 先执行 final fixup 与 procfs 登记，再置 match_driver 并尝试
 *          绑定驱动；无论绑定是否成功都标记 is_added。
 *
 * @param[in] dev 目标设备
 *
 * @note device_attach 返回负值只触发 WARN，设备仍被标记为已添加。
 *       属代码现状，本批仅登记不改。
 */
void pci_bus_add_device(struct pci_dev *dev)
{
    int retval;

    /*
     * Can not put in pci_device_add yet because resources
     * are not assigned yet for some devices.
     */
    pci_fixup_device(pci_fixup_final, dev);
    pci_proc_attach_device(dev);

    dev->match_driver = true;
    retval            = device_attach(&dev->dev);
    WARN_ON(retval < 0);

    dev->is_added = 1;
}

EXPORT_SYMBOL_GPL(pci_bus_add_device);

/**
 * @brief 递归接入总线及其下级总线上的所有设备
 *
 * @details 第一遍跳过已添加的设备逐个接入；第二遍用 BUG_ON 断言全部已
 *          添加，再对每个桥的下级总线递归调用。
 *
 * @param[in] bus 起始总线
 */
void pci_bus_add_devices(const struct pci_bus *bus)
{
    struct pci_dev *dev;
    struct pci_bus *child;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        /* Skip already-added devices */
        if (dev->is_added) {
            continue;
        }

        pci_bus_add_device(dev);
    }

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        BUG_ON(!dev->is_added);
        child = dev->subordinate;

        if (child) {
            pci_bus_add_devices(child);
        }
    }
}

EXPORT_SYMBOL(pci_bus_add_devices);

/**
 * @brief 深度优先遍历总线及其所有下级设备
 *
 * @details 在 pci_bus_sem 读锁保护下手工维护遍历栈：先访问当前总线设备，
 *          遇到桥则下钻到其 subordinate 总线，回溯时通过桥的 bus_list
 *          继续；回调返回非 0 时提前结束。
 *
 * @param[in] top      起始总线
 * @param[in] cb       设备回调
 * @param[in] userdata 传给回调的私有数据
 *
 * @note 回调在读锁持有期间执行，不能睡眠，也不能触发需要写锁的设备
 *       增删。属代码现状，本批仅登记不改。
 */
void pci_walk_bus(struct pci_bus *top, int (*cb)(struct pci_dev *, void *), void *userdata)
{
    struct pci_dev *dev;
    struct pci_bus *bus;
    list_head_t    *next;
    int             retval;

    bus = top;
    down_read(&pci_bus_sem);
    next = top->devices.next;

    for (;;) {
        if (next == &bus->devices) {
            /* end of this bus, go up or finish */
            if (bus == top) {
                break;
            }

            next = bus->self->bus_list.next;
            bus  = bus->self->bus;
            continue;
        }

        dev = list_entry(next, struct pci_dev, bus_list);

        if (dev->subordinate) {
            /* this is a pci-pci bridge, do its devices next */
            next = dev->subordinate->devices.next;
            bus  = dev->subordinate;
        } else {
            next = dev->bus_list.next;
        }

        retval = cb(dev, userdata);

        if (retval) {
            break;
        }
    }

    up_read(&pci_bus_sem);
}

EXPORT_SYMBOL_GPL(pci_walk_bus);

/**
 * @brief 增加总线的设备引用计数
 *
 * @param[in] bus 目标总线，可为 NULL
 * @return 传入的总线指针
 */
struct pci_bus *pci_bus_get(struct pci_bus *bus)
{
    if (bus) {
        get_device(&bus->dev);
    }

    return bus;
}

EXPORT_SYMBOL(pci_bus_get);

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










void pci_bus_put(struct pci_bus *bus)
{
    if (bus) {
        put_device(&bus->dev);
    }
}

EXPORT_SYMBOL(pci_bus_put);
