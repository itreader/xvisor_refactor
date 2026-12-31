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
 * @file bus_numa.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under arch/x86/board/common/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 */
#ifndef __BUS_NUMA_H
#define __BUS_NUMA_H

/*
 * sub bus (transparent) will use entres from 3 to store extra from
 * root, so need to make sure we have enough slot there.
 */
struct pci_root_res {
    list_head_t     list;
    struct resource res;
};

struct pci_root_info {
    list_head_t     list;
    char            name[12];
    list_head_t     resources;
    struct resource busn;
    int             node;
    int             link;
};

extern list_head_t    pci_root_infos;

/**
 * @brief 分配并登记一个 PCI 根总线信息结构
 *
 * 清零分配 pci_root_info，按 bus_min 生成名称，初始化总线号资源
 * （IORESOURCE_BUS）及节点、链路字段，并挂入全局 pci_root_infos 链表。
 *
 * @param bus_min 根桥可管理的起始总线号
 * @param bus_max 根桥可管理的结束总线号
 * @param node 该根桥所属的 NUMA 节点编号
 * @param link ACPI _PRT 中断链路号
 * @return 成功返回新分配的 pci_root_info 指针；内存分配失败返回 NULL
 */
struct pci_root_info *alloc_pci_root_info(int bus_min, int bus_max, int node, int link);

/**
 * @brief 向根桥资源链表追加或合并一段地址资源
 *
 * start > end 或 start 为 MAX_RESOURCE 时直接忽略。merge 非 0 时先在
 * 链表中寻找 flags 相同且区间相交或相邻的资源并扩展其范围；否则（或
 * 未找到可合并项）新建资源项挂入 info->resources。
 *
 * @param info 目标 PCI 根桥信息，提供资源链表与资源名称
 * @param start 资源区间起始地址
 * @param end 资源区间结束地址
 * @param flags 资源类型标志（如 IORESOURCE_MEM / IORESOURCE_IO）
 * @param merge 是否尝试与已有资源合并：非 0 尝试合并，0 直接新增
 * @note 内存分配失败时静默返回，不报错
 */
extern void           update_res(struct pci_root_info *info, resource_size_t start, resource_size_t end, uint64_t flags, int merge);
#endif
