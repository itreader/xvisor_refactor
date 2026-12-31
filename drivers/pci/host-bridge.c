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
 * @file host-bridge.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief PCI host bridge 的根总线查找与地址空间换算
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 * host bridge related code
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>

#include "pci.h"

/**
 * @brief 沿父链找到根总线
 *
 * @param[in] bus 起始总线
 * @return 最顶层的根总线
 */
static struct pci_bus *find_pci_root_bus(struct pci_bus *bus)
{
    while (bus->parent) {
        bus = bus->parent;
    }

    return bus;
}

/**
 * @brief 取得总线所属的 host bridge
 *
 * @details 先找到根总线，再把根总线的 bridge 字段转换为 pci_host_bridge。
 *
 * @param[in] bus 任意层次的总线
 * @return 对应的 host bridge
 */
static struct pci_host_bridge *find_pci_host_bridge(struct pci_bus *bus)
{
    struct pci_bus *root_bus = find_pci_root_bus(bus);

    return to_pci_host_bridge(root_bus->bridge);
}

/**
 * @brief 设置 host bridge 的释放回调与私有数据
 *
 * @param[in] bridge       host bridge
 * @param[in] release_fn   销毁时调用的回调，可为 NULL
 * @param[in] release_data 传给回调的私有数据
 */
void pci_set_host_bridge_release(struct pci_host_bridge *bridge, void (*release_fn)(struct pci_host_bridge *), void *release_data)
{
    bridge->release_fn   = release_fn;
    bridge->release_data = release_data;
}

/**
 * @brief 把 CPU 物理地址资源换算为 PCI 总线地址区间
 *
 * @details 在 host bridge 的窗口链表中查找第一个完全包含该资源的窗口，
 *          用其偏移量做减法；没有匹配窗口时偏移按 0 处理。
 *
 * @param[in]  bus    资源所属总线
 * @param[out] region 换算得到的总线地址区间
 * @param[in]  res    CPU 侧资源
 *
 * @note 未匹配到窗口时静默按偏移 0 返回，调用方无法得知换算是否有效。
 *       属代码现状，本批仅登记不改。
 */
void pcibios_resource_to_bus(struct pci_bus *bus, struct pci_bus_region *region, struct resource *res)
{
    struct pci_host_bridge        *bridge = find_pci_host_bridge(bus);
    struct pci_host_bridge_window *window;
    resource_size_t                offset = 0;

    list_for_each_entry(window, &bridge->windows, list)
    {
        if (resource_contains(window->res, res)) {
            offset = window->offset;
            break;
        }
    }

    region->start = res->start - offset;
    region->end   = res->end - offset;
}

EXPORT_SYMBOL(pcibios_resource_to_bus);

/**
 * @brief 判断一个总线区间是否完全包含另一个区间
 *
 * @param[in] region1 外层区间
 * @param[in] region2 内层区间
 * @return 完全包含时返回 true
 */
static bool region_contains(struct pci_bus_region *region1, struct pci_bus_region *region2)
{
    return region1->start <= region2->start && region1->end >= region2->end;
}

/**
 * @brief 把 PCI 总线地址区间换算回 CPU 物理地址资源
 *
 * @details 遍历 host bridge 窗口，只考虑资源类型相同的窗口，把窗口本身
 *          换算成总线区间后判断是否包含目标区间，命中则加回窗口偏移。
 *
 * @param[in]     bus    资源所属总线
 * @param[in,out] res    CPU 侧资源，起止地址被就地改写
 * @param[in]     region 总线地址区间
 *
 * @note 没有命中任何窗口时偏移按 0 处理，换算结果未做有效性校验。
 *       属代码现状，本批仅登记不改。
 */
void pcibios_bus_to_resource(struct pci_bus *bus, struct resource *res, struct pci_bus_region *region)
{
    struct pci_host_bridge        *bridge = find_pci_host_bridge(bus);
    struct pci_host_bridge_window *window;
    resource_size_t                offset = 0;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









list_for_each_entry(window, &bridge->windows, list)
    {
        struct pci_bus_region bus_region;

        if (resource_type(res) != resource_type(window->res)) {
            continue;
        }

        bus_region.start = window->res->start - window->offset;
        bus_region.end   = window->res->end - window->offset;

        if (region_contains(&bus_region, region)) {
            offset = window->offset;
            break;
        }
    }

    res->start = region->start + offset;
    res->end   = region->end + offset;
}

EXPORT_SYMBOL(pcibios_bus_to_resource);
