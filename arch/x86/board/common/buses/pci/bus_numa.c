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
 * @file bus_numa.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under arch/x86/board/common/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 */
#include <linux/init.h>
#include <linux/numa.h>
#include <linux/pci.h>
#include <linux/range.h>

#include "bus_numa.h"

LIST_HEAD(pci_root_infos);

/**
 * @brief 在全局根复杂体链表中按总线号查找 PCI root info
 *
 * 遍历 pci_root_infos，比较每个 info 的总线号资源起始值 busn.start
 * 与给定 bus 是否相等。
 *
 * @param bus 待查找的 PCI 总线号（根总线起始号）
 * @return 找到返回对应的 pci_root_info 指针；未找到返回 NULL
 */
static struct pci_root_info *x86_find_pci_root_info(int bus)
{
    struct pci_root_info *info;

    list_for_each_entry(info, &pci_root_infos, list) if (info->busn.start == bus) return info;

    return NULL;
}

/**
 * @brief 查询指定 PCI 根总线所属的 NUMA 节点
 *
 * @param bus PCI 总线号
 * @return 该总线的 root info 已登记时返回其 node；否则返回 NUMA_NO_NODE
 */
int x86_pci_root_bus_node(int bus)
{
    struct pci_root_info *info = x86_find_pci_root_info(bus);

    if (!info) {
        return NUMA_NO_NODE;
    }

    return info->node;
}

/**
 * @brief 将指定根总线的硬件探测资源填入资源链表并插入全局资源树
 *
 * 若该总线没有登记过 root info，则退回使用默认的 ioport/iomem 资源；
 * 否则先把总线号资源（若链表中尚无 IORESOURCE_BUS 项）加入，再逐项
 * 把 info->resources 中的窗口加入链表，并按 IORESOURCE_IO 与否分别
 * 挂到 ioport_resource 或 iomem_resource 全局资源树下。
 *
 * @param bus PCI 根总线号
 * @param resources 输出参数，待填充的主机桥窗口资源链表
 */
void x86_pci_root_bus_resources(int bus, list_head_t *resources)
{
    struct pci_root_info          *info = x86_find_pci_root_info(bus);
    struct pci_root_res           *root_res;
    struct pci_host_bridge_window *window;
    bool                           found = false;

    if (!info) {
        goto default_resources;
    }

    printk(KERN_DEBUG "PCI: root bus %02x: hardware-probed resources\n", bus);

    /* already added by acpi ? */

    list_for_each_entry(window, resources, list) if (window->res->flags & IORESOURCE_BUS)
    {
        found = true;
        break;
    }

    if (!found) {
        pci_add_resource(resources, &info->busn);
    }

    list_for_each_entry(root_res, &info->resources, list)
    {
        struct resource *res;
        struct resource *root;

        res = &root_res->res;
        pci_add_resource(resources, res);

        if (res->flags & IORESOURCE_IO) {
            root = &ioport_resource;
        } else {
            root = &iomem_resource;
        }

        insert_resource(root, res);
    }
    return;

default_resources:
    /*
     * We don't have any host bridge aperture information from the
     * "native host bridge drivers," e.g., amd_bus or broadcom_bus,
     * so fall back to the defaults historically used by pci_create_bus().
     */
    printk(KERN_DEBUG "PCI: root bus %02x: using default resources\n", bus);
    pci_add_resource(resources, &ioport_resource);
    pci_add_resource(resources, &iomem_resource);
}

/**
 * @brief 分配并登记一个 PCI 根复杂体描述结构
 *
 * 清零分配 pci_root_info，以 bus_min 生成 "PCI Bus #xx" 名称，初始化
 * 总线号资源（start/end、IORESOURCE_BUS 标志）与 node、link 字段，
 * 最后挂入全局 pci_root_infos 链表尾部。
 *
 * @param bus_min 根总线号区间起始（同时用于命名与 busn.start）
 * @param bus_max 根总线号区间结束
 * @param node 该根复杂体所属 NUMA 节点
 * @param link ACPI 侧记录的设备链接（_LINK）编号
 * @return 成功返回 pci_root_info 指针；kzalloc 失败返回 NULL
 */
struct pci_root_info __init *alloc_pci_root_info(int bus_min, int bus_max, int node, int link)
{
    struct pci_root_info *info;

    info = kzalloc(sizeof(*info), GFP_KERNEL);

    if (!info) {
        return info;
    }

    sprintf(info->name, "PCI Bus #%02x", bus_min);

    INIT_LIST_HEAD(&info->resources);
    info->busn.name  = info->name;
    info->busn.start = bus_min;
    info->busn.end   = bus_max;
    info->busn.flags = IORESOURCE_BUS;
    info->node       = node;
    info->link       = link;

    list_add_tail(&info->list, &pci_root_infos);

    return info;
}

/**
 * @brief 向 root info 追加或合并一段地址资源区间
 *
 * start 大于 end 或等于 MAX_RESOURCE 时直接忽略；merge 为 0 或不与
 * 既有区间相交时，新建 pci_root_res 记录写入 start/end/flags 并挂到
 * info->resources；否则将相交或首尾相邻且标志相同的旧区间扩展为
 * 两者的并集。
 *
 * @param info 目标 PCI 根复杂体描述结构
 * @param start 新区间起始地址
 * @param end 新区间结束地址
 * @param flags 资源标志（IORESOURCE_IO/MEMORY 等），合并时要求完全相同
 * @param merge 非 0 时尝试与已有同标志区间合并，0 时直接新增
 */
void update_res(struct pci_root_info *info, resource_size_t start, resource_size_t end, uint64_t flags, int merge)
{
    struct resource     *res;
    struct pci_root_res *root_res;

    if (start > end) {
        return;
    }

    if (start == MAX_RESOURCE) {
        return;
    }

    if (!merge) {
        goto addit;
    }

    /* try to merge it with old one */
    list_for_each_entry(root_res, &info->resources, list)
    {
        resource_size_t final_start, final_end;
        resource_size_t common_start, common_end;

        res = &root_res->res;

        if (res->flags != flags) {
            continue;
        }

        common_start = max(res->start, start);
        common_end   = min(res->end, end);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (common_start > common_end + 1) {
            continue;
        }

        final_start = min(res->start, start);
        final_end   = max(res->end, end);

        res->start  = final_start;
        res->end    = final_end;
        return;
    }

addit:

    /* need to add that */
    root_res = kzalloc(sizeof(*root_res), GFP_KERNEL);

    if (!root_res) {
        return;
    }

    res        = &root_res->res;
    res->name  = info->name;
    res->flags = flags;
    res->start = start;
    res->end   = end;

    list_add_tail(&root_res->list, &info->resources);
}
