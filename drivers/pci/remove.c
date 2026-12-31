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
 * @file remove.c
 * @brief PCI 设备与总线的停止、移除流程实现
 *
 * 提供两套深度优先路径：停止路径解绑驱动并退出 ASPM 链路，移除路径注销
 * 下级总线、释放资源并递减设备引用计数；另外导出根总线与宿主桥的拆除
 * 入口，以及带扫描互斥锁的移除封装。
 *
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 */
#include <linux/module.h>
#include <linux/pci.h>
#ifdef CONFIG_PCIEASPM
#include <linux/pci-aspm.h>
#endif
#include "pci.h"

/**
 * @brief 释放 PCI 设备占用的 ROM 映射与资源树条目
 *
 * @details 先调用 pci_cleanup_rom() 撤销 ROM 的地址映射；然后遍历设备的
 *          PCI_NUM_RESOURCES 个 resource 槽位，只对已经挂入资源树
 *          （成员 parent 非空）的条目调用 release_resource() 将其从树中
 *          摘除，未分配或未挂接的槽位直接跳过。resource 数组本身与
 *          pci_dev 结构都不在本函数中释放。
 *
 * @param[in] dev 待释放资源的 PCI 设备
 */
static void pci_free_resources(struct pci_dev *dev)
{
    int i;

    pci_cleanup_rom(dev);

    for (i = 0; i < PCI_NUM_RESOURCES; i++) {
        struct resource *res = dev->resource + i;

        if (res->parent) {
            release_resource(res);
        }
    }
}

/**
 * @brief 停止单个 PCI 设备：关闭 PME、解绑驱动并退出 ASPM 链路
 *
 * @details 开启 CONFIG_PCI_PM 时先把该设备的 PME 唤醒能力置为关闭。仅当
 *          dev->is_added 为真（设备已经注册进驱动模型）时才摘除 proc 项、
 *          调用 device_release_driver() 触发驱动的 remove 回调，并立刻把
 *          is_added 清零，使重复调用不会二次解绑。最后在 CONFIG_PCIEASPM
 *          下，若设备挂在某条总线之后（bus->self 非空），调用
 *          pcie_aspm_exit_link_state() 退出该链路的 ASPM 配置。
 *
 * @param[in] dev 要停止的 PCI 设备
 */
static void pci_stop_dev(struct pci_dev *dev)
{
#ifdef CONFIG_PCI_PM
    pci_pme_active(dev, false);
#endif

    if (dev->is_added) {
        pci_proc_detach_device(dev);
        device_release_driver(&dev->dev);
        dev->is_added = 0;
    }

#ifdef CONFIG_PCIEASPM

    if (dev->bus->self) {
        pcie_aspm_exit_link_state(dev);
    }

#endif
}

/**
 * @brief 从设备模型与总线链表中彻底注销 PCI 设备并释放其资源
 *
 * @details 先用 device_del() 把设备从设备模型与 sysfs 中摘除；再在
 *          pci_bus_sem 写锁保护下把 dev->bus_list 从所属总线链表删除，
 *          随后释放写锁；接着调用 pci_free_resources() 回收 ROM 映射与
 *          resource 树条目；最后 put_device() 递减引用计数，计数归零时由
 *          设备模型的 release 回调回收 pci_dev 内存。本函数自身不直接
 *          kfree 设备结构。
 *
 * @param[in] dev 要销毁的 PCI 设备
 */
static void pci_destroy_dev(struct pci_dev *dev)
{
    device_del(&dev->dev);

    down_write(&pci_bus_sem);
    list_del(&dev->bus_list);
    up_write(&pci_bus_sem);

    pci_free_resources(dev);
    put_device(&dev->dev);
}

/**
 * @brief 注销一条 PCI 总线并归还其预留的总线号区间
 *
 * @details 顺序固定：摘除 proc 目录项；在 pci_bus_sem 写锁内把 bus->node
 *          从全局根总线链表删除，并调用 pci_bus_release_busn_res() 释放
 *          该总线预留的总线号资源，然后释放写锁；接着清理 legacy proc
 *          文件、调用平台钩子 pcibios_remove_bus()，最后
 *          device_unregister() 注销总线设备，总线内存由 pcibus_class 的
 *          release 回调负责最终释放。
 *
 * @param[in] bus 要移除的 PCI 总线
 */
void pci_remove_bus(struct pci_bus *bus)
{
    pci_proc_detach_bus(bus);

    down_write(&pci_bus_sem);
    list_del(&bus->node);
    pci_bus_release_busn_res(bus);
    up_write(&pci_bus_sem);
    pci_remove_legacy_files(bus);
    pcibios_remove_bus(bus);
    device_unregister(&bus->dev);
}

EXPORT_SYMBOL(pci_remove_bus);

/**
 * @brief 递归停止 PCI 设备及其全部下游子设备
 *
 * @details 若设备带有下级总线（dev->subordinate 非空），用
 *          list_for_each_entry_safe_reverse() 逆序遍历该总线的 devices
 *          链表并对每个子设备递归调用本函数。逆序是刻意的：停止 SR-IOV
 *          PF 会连带删除其 VF 并改动同一链表，正序迭代会失效。子树处理
 *          完毕后，才对设备本身调用 pci_stop_dev()。
 *
 * @param[in] dev 子树的根设备
 */
static void pci_stop_bus_device(struct pci_dev *dev)
{
    struct pci_bus *bus = dev->subordinate;
    struct pci_dev *child, *tmp;

    /*
     * Stopping an SR-IOV PF device removes all the associated VFs,
     * which will update the bus->devices list and confuse the
     * iterator.  Therefore, iterate in reverse so we remove the VFs
     * first, then the PF.
     */
    if (bus) {
        list_for_each_entry_safe_reverse(child, tmp, &bus->devices, bus_list) pci_stop_bus_device(child);
    }

    pci_stop_dev(dev);
}

/**
 * @brief 递归移除 PCI 设备子树并销毁设备对象
 *
 * @details 与停止流程不同，这里对下级总线上的设备做正向安全遍历
 *          （list_for_each_entry_safe）并逐个递归移除；随后
 *          pci_remove_bus() 注销下级总线，并把 dev->subordinate 置空；
 *          最后 pci_destroy_dev() 把设备本身从总线链表与设备模型中摘除并
 *          递减引用计数。整体是深度优先、先子后父。
 *
 * @param[in] dev 子树的根设备
 */
static void pci_remove_bus_device(struct pci_dev *dev)
{
    struct pci_bus *bus = dev->subordinate;
    struct pci_dev *child, *tmp;

    if (bus) {
        list_for_each_entry_safe(child, tmp, &bus->devices, bus_list) pci_remove_bus_device(child);

        pci_remove_bus(bus);
        dev->subordinate = NULL;
    }

    pci_destroy_dev(dev);
}

/**
 * @brief 先停止再移除一个 PCI 设备及其全部子设备
 *
 * @details 分两阶段：pci_stop_bus_device() 深度优先地解绑驱动、退出 ASPM
 *          链路；pci_remove_bus_device() 再深度优先地注销下级总线、释放
 *          资源并递减引用计数。本函数不持有 pci_rescan_remove 锁，需要
 *          互斥保护的调用者应改用带 locked 后缀的版本。
 *
 * @param[in] dev 要移除的设备
 */
void pci_stop_and_remove_bus_device(struct pci_dev *dev)
{
    pci_stop_bus_device(dev);
    pci_remove_bus_device(dev);
}

EXPORT_SYMBOL(pci_stop_and_remove_bus_device);

/**
 * @brief 持有扫描/移除互斥锁时移除设备子树
 *
 * @details 先 pci_lock_rescan_remove() 获取 PCI 重新扫描与移除共用的互斥
 *          锁，调用 pci_stop_and_remove_bus_device() 完成停止与移除，最后
 *          pci_unlock_rescan_remove() 释放锁。用于与热插拔扫描路径互斥。
 *
 * @param[in] dev 要移除的设备
 */
void pci_stop_and_remove_bus_device_locked(struct pci_dev *dev)
{
    pci_lock_rescan_remove();
    pci_stop_and_remove_bus_device(dev);
    pci_unlock_rescan_remove();
}

EXPORT_SYMBOL_GPL(pci_stop_and_remove_bus_device_locked);

/**
 * @brief 停止根总线上的全部设备以及宿主桥驱动
 *
 * @details 非根总线直接返回、不做任何事。否则先把 bus->bridge 转成
 *          pci_host_bridge，用 list_for_each_entry_safe_reverse() 逆序遍历
 *          根总线的 devices 链表，对每个设备调用 pci_stop_bus_device()，
 *          最后 device_release_driver() 解绑宿主桥自身的驱动。注意这里
 *          是逆序停止，与移除路径的正序相反。
 *
 * @param[in] bus 根总线
 */
void pci_stop_root_bus(struct pci_bus *bus)
{
    struct pci_dev         *child, *tmp;
    struct pci_host_bridge *host_bridge;

    if (!pci_is_root_bus(bus)) {
        return;
    }

    host_bridge = to_pci_host_bridge(bus->bridge);
    list_for_each_entry_safe_reverse(child, tmp, &bus->devices, bus_list) pci_stop_bus_device(child);

    /* stop the host bridge */
    device_release_driver(&host_bridge->dev);
}

/**
 * @brief 移除根总线上的全部设备、总线本身以及宿主桥
 *
 * @details 非根总线直接返回。否则取 bus->bridge 对应的 pci_host_bridge，
 *          用 list_for_each_entry_safe() 正向遍历根总线的 devices 链表并
 *          递归调用 pci_remove_bus_device()；随后 pci_remove_bus() 注销
 *          总线，把 host_bridge->bus 置空，最后 device_unregister() 注销
 *          宿主桥设备，由平台侧注册的 release 回调释放宿主桥结构。
 *
 * @param[in] bus 根总线
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void pci_remove_root_bus(struct pci_bus *bus)
{
    struct pci_dev         *child, *tmp;
    struct pci_host_bridge *host_bridge;

    if (!pci_is_root_bus(bus)) {
        return;
    }

    host_bridge = to_pci_host_bridge(bus->bridge);
    list_for_each_entry_safe(child, tmp, &bus->devices, bus_list) pci_remove_bus_device(child);
    pci_remove_bus(bus);
    host_bridge->bus = NULL;

    /* remove the host bridge */
    device_unregister(&host_bridge->dev);
}
