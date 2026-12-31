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
 * @file search.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief PCI 总线与设备的查找遍历
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *  PCI searching functions.
 *
 *  Copyright (C) 1993 -- 1997 Drew Eckhardt, Frederic Potter,
 *                  David Mosberger-Tang
 *  Copyright (C) 1997 -- 2000 Martin Mares <mj@ucw.cz>
 *  Copyright (C) 2003 -- 2004 Greg Kroah-Hartman <greg@kroah.com>
 */

#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include "pci.h"

DEFINE_RWSEM(pci_bus_sem);
EXPORT_SYMBOL_GPL(pci_bus_sem);

/**
 * @brief 遍历设备的全部 DMA 别名并逐个回调
 *
 * @details 先以设备自身的总线号与 devfn 回调一次；若设备带有 DMA 别名
 *          devfn 标志，再以别名回调一次。随后沿 parent 逐级向上，跳过
 *          虚拟总线，并针对 PCIe 根端口/上游/下游端口、PCI 桥、
 *          PCIe-PCIe 桥与普通桥分别选择合适的别名标识符调用回调。
 *
 * @param[in] pdev 起始的下游设备
 * @param[in] fn   别名回调，返回非 0 时终止遍历
 * @param[in] data 传给回调的私有数据
 * @return 回调最后一次的返回值；正常走完返回 0
 *
 * @note PCI_EXP_TYPE_PCI_BRIDGE 与 PCI_DEVICE_FLAG_PCIE_BRIDGE_ALIAS 分支
 *       直接解引用 tmp->subordinate，桥尚未配置下级总线时会访问空指针。
 *       属代码现状，本批仅登记不改。
 */
int pci_for_each_dma_alias(struct pci_dev *pdev, int (*fn)(struct pci_dev *pdev, uint16_t alias, void *data), void *data)
{
    struct pci_bus *bus;
    int             ret;

    ret = fn(pdev, PCI_DEVID(pdev->bus->number, pdev->devfn), data);

    if (ret) {
        return ret;
    }

    /*
     * If the device is broken and uses an alias requester ID for
     * DMA, iterate over that too.
     */
    if (unlikely(pdev->dev_flags & PCI_DEVICE_FLAGS_DMA_ALIAS_DEVFN)) {
        ret = fn(pdev, PCI_DEVID(pdev->bus->number, pdev->dma_alias_devfn), data);

        if (ret) {
            return ret;
        }
    }

    for (bus = pdev->bus; !pci_is_root_bus(bus); bus = bus->parent) {
        struct pci_dev *tmp;

        /* Skip virtual buses */
        if (!bus->self) {
            continue;
        }

        tmp = bus->self;

        /*
         * PCIe-to-PCI/X bridges alias transactions from downstream
         * devices using the subordinate bus number (PCI Express to
         * PCI/PCI-X Bridge Spec, rev 1.0, sec 2.3).  For all cases
         * where the upstream bus is PCI/X we alias to the bridge
         * (there are various conditions in the previous reference
         * where the bridge may take ownership of transactions, even
         * when the secondary interface is PCI-X).
         */
        if (pci_is_pcie(tmp)) {
            switch (pci_pcie_type(tmp)) {
                case PCI_EXP_TYPE_ROOT_PORT:
                case PCI_EXP_TYPE_UPSTREAM:
                case PCI_EXP_TYPE_DOWNSTREAM:
                    continue;

                case PCI_EXP_TYPE_PCI_BRIDGE:
                    ret = fn(tmp, PCI_DEVID(tmp->subordinate->number, PCI_DEVFN(0, 0)), data);

                    if (ret) {
                        return ret;
                    }

                    continue;

                case PCI_EXP_TYPE_PCIE_BRIDGE:
                    ret = fn(tmp, PCI_DEVID(tmp->bus->number, tmp->devfn), data);

                    if (ret) {
                        return ret;
                    }

                    continue;
                default:
                    break;
            }
        } else {
            if (tmp->dev_flags & PCI_DEVICE_FLAG_PCIE_BRIDGE_ALIAS) {
                ret = fn(tmp, PCI_DEVID(tmp->subordinate->number, PCI_DEVFN(0, 0)), data);
            } else {
                ret = fn(tmp, PCI_DEVID(tmp->bus->number, tmp->devfn), data);
            }

            if (ret) {
                return ret;
            }
        }
    }

    return ret;
}

/**
 * @brief 在总线子树中递归查找指定总线号
 *
 * @details 先比较当前总线号，再从 children 链表逐个子总线递归，找到即返回。
 *
 * @param[in] bus   子树根总线
 * @param[in] busnr 目标总线号
 * @return 命中的总线；未找到返回 NULL
 */
static struct pci_bus *pci_do_find_bus(struct pci_bus *bus, unsigned char busnr)
{
    struct pci_bus *child;
    struct pci_bus *tmp;

    if (bus->number == busnr) {
        return bus;
    }

    list_for_each_entry(tmp, &bus->children, node)
    {
        child = pci_do_find_bus(tmp, busnr);

        if (child) {
            return child;
        }
    }
    return NULL;
}

/**
 * @brief 按域号与总线号查找 PCI 总线
 *
 * @details 遍历全局根总线链表，跳过域号不匹配的根总线，再在其子树中
 *          递归查找总线号。
 *
 * @param[in] domain 目标 PCI 域
 * @param[in] busnr  目标总线号
 * @return 命中的总线；未找到返回 NULL
 */
struct pci_bus *pci_find_bus(int domain, int busnr)
{
    struct pci_bus *bus = NULL;
    struct pci_bus *tmp_bus;

    while ((bus = pci_find_next_bus(bus)) != NULL) {
        if (pci_domain_nr(bus) != domain) {
            continue;
        }

        tmp_bus = pci_do_find_bus(bus, busnr);

        if (tmp_bus) {
            return tmp_bus;
        }
    }

    return NULL;
}

EXPORT_SYMBOL(pci_find_bus);

/**
 * @brief 继续遍历全局根总线链表
 *
 * @param[in] from 上次返回的总线，NULL 表示从链表头开始
 * @return 下一个根总线；到达链表尾返回 NULL
 *
 * @note 本函数不能在中断上下文调用。
 */
struct pci_bus *pci_find_next_bus(const struct pci_bus *from)
{
    list_head_t    *n;
    struct pci_bus *b = NULL;

    WARN_ON(in_interrupt());
    down_read(&pci_bus_sem);
    n = from ? from->node.next : pci_root_buses.next;

    if (n != &pci_root_buses) {
        b = list_entry(n, struct pci_bus, node);
    }

    up_read(&pci_bus_sem);
    return b;
}

EXPORT_SYMBOL(pci_find_next_bus);

/**
 * @brief 按总线与 devfn 查找 PCI 设备
 *
 * @details 在总线的 devices 链表中按 devfn 精确匹配；命中后增加设备引用
 *          计数，调用方需要用 pci_dev_put 释放。
 *
 * @param[in] bus   目标总线
 * @param[in] devfn 槽位与功能号编码
 * @return 命中的设备；未找到返回 NULL
 *
 * @note 本函数不能在中断上下文调用。
 */
struct pci_dev *pci_get_slot(struct pci_bus *bus, uint32_t devfn)
{
    struct pci_dev *dev;

    WARN_ON(in_interrupt());
    down_read(&pci_bus_sem);

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        if (dev->devfn == devfn) {
            goto out;
        }
    }

    dev = NULL;
out:
    pci_dev_get(dev);
    up_read(&pci_bus_sem);
    return dev;
}

EXPORT_SYMBOL(pci_get_slot);

/**
 * @brief 按域、总线与 devfn 查找 PCI 设备
 *
 * @details 用 for_each_pci_dev 遍历全局设备，首个域号、总线号与 devfn
 *          全部匹配者即返回；返回时携带设备引用，调用方需要 pci_dev_put。
 *
 * @param[in] domain 目标 PCI 域
 * @param[in] bus    目标总线号
 * @param[in] devfn  槽位与功能号编码
 * @return 命中的设备；未找到返回 NULL
 */
struct pci_dev *pci_get_domain_bus_and_slot(int domain, uint32_t bus, uint32_t devfn)
{
    struct pci_dev *dev = NULL;

    for_each_pci_dev(dev)
    {
        if (pci_domain_nr(dev->bus) == domain && (dev->bus->number == bus && dev->devfn == devfn)) {
            return dev;
        }
    }
    return NULL;
}

EXPORT_SYMBOL(pci_get_domain_bus_and_slot);

/**
 * @brief bus_find_device 的设备匹配回调
 *
 * @param[in] dev  待匹配的设备
 * @param[in] data pci_device_id 指针
 * @return 匹配返回 1；否则返回 0
 */
static int match_pci_dev_by_id(struct device *dev, void *data)
{
    struct pci_dev       *pdev = to_pci_dev(dev);
    struct pci_device_id *id   = data;

    if (pci_match_one_device(id, pdev)) {
        return 1;
    }

    return 0;
}

/**
 * @brief 按设备 ID 在全局设备列表中查找 PCI 设备
 *
 * @details 把 from 转换成起始 device 后交给 bus_find_device 遍历
 *          pci_bus_type 总线，以 match_pci_dev_by_id 匹配；命中时返回的
 *          设备已持有新引用，无论是否命中都会释放 from 的引用。
 *
 * @param[in] id   匹配用的设备 ID
 * @param[in] from 上次找到的设备，NULL 表示从头开始
 * @return 命中的设备；未命中返回 NULL
 */
static struct pci_dev *pci_get_dev_by_id(const struct pci_device_id *id, struct pci_dev *from)
{
    struct device  *dev;
    struct device  *dev_start = NULL;
    struct pci_dev *pdev      = NULL;

    WARN_ON(in_interrupt());

    if (from) {
        dev_start = &from->dev;
    }

    dev = bus_find_device(&pci_bus_type, dev_start, (void *)id, match_pci_dev_by_id);

    if (dev) {
        pdev = to_pci_dev(dev);
    }

    pci_dev_put(from);
    return pdev;
}

/**
 * @brief 按厂商、设备与子系统 ID 查找 PCI 设备
 *
 * @details 组装 pci_device_id 后交给 pci_get_dev_by_id 搜索；返回的设备
 *          携带新引用，from 的引用在搜索过程中被释放。
 *
 * @param[in] vendor    厂商 ID 或 PCI_ANY_ID
 * @param[in] device    设备 ID 或 PCI_ANY_ID
 * @param[in] ss_vendor 子系统厂商 ID 或 PCI_ANY_ID
 * @param[in] ss_device 子系统设备 ID 或 PCI_ANY_ID
 * @param[in] from      上次找到的设备，NULL 表示从头开始
 * @return 命中的设备；未找到返回 NULL
 */
struct pci_dev *pci_get_subsys(uint32_t vendor, uint32_t device, uint32_t ss_vendor, uint32_t ss_device, struct pci_dev *from)
{
    struct pci_device_id id = {
        .vendor    = vendor,
        .devid     = device,
        .subvendor = ss_vendor,
        .subdevice = ss_device,
    };

    return pci_get_dev_by_id(&id, from);
}

EXPORT_SYMBOL(pci_get_subsys);

/**
 * @brief 按厂商与设备 ID 查找 PCI 设备
 *
 * @details 子系统 ID 通配，其余参数转交 pci_get_subsys。
 *
 * @param[in] vendor 厂商 ID 或 PCI_ANY_ID
 * @param[in] device 设备 ID 或 PCI_ANY_ID
 * @param[in] from   上次找到的设备，NULL 表示从头开始
 * @return 命中的设备；未找到返回 NULL
 */
struct pci_dev *pci_get_device(uint32_t vendor, uint32_t device, struct pci_dev *from)
{
    return pci_get_subsys(vendor, device, PCI_ANY_ID, PCI_ANY_ID, from);
}

EXPORT_SYMBOL(pci_get_device);

/**
 * @brief 按设备类查找 PCI 设备
 *
 * @details 类掩码取 PCI_ANY_ID，要求设备类完全相等，其余 ID 通配后交给
 *          pci_get_dev_by_id 搜索。
 *
 * @param[in] class 目标设备类编码
 * @param[in] from  上次找到的设备，NULL 表示从头开始
 * @return 命中的设备；未找到返回 NULL
 */
struct pci_dev *pci_get_class(uint32_t class, struct pci_dev *from)
{
    struct pci_device_id id = {
        .vendor     = PCI_ANY_ID,
        .devid      = PCI_ANY_ID,
        .subvendor  = PCI_ANY_ID,
        .subdevice  = PCI_ANY_ID,
        .class_mask = PCI_ANY_ID,
        .class      = class,
    };

    return pci_get_dev_by_id(&id, from);
}

EXPORT_SYMBOL(pci_get_class);

/**
 * @brief 判断 ID 列表中是否有设备在位
 *
 * @details 逐个 ID 在全局设备列表中搜索，命中即释放引用并返回 1；列表以
 *          vendor、subvendor、class_mask 全为 0 的条目终止。
 *
 * @param[in] ids 以全 0 条目结尾的设备 ID 数组
 * @return 存在匹配设备返回 1；否则返回 0
 *
 * @note 只反映查询瞬间的状态，返回后设备可能已被移除。
 */
int pci_dev_present(const struct pci_device_id *ids)
{
    struct pci_dev *found = NULL;

    WARN_ON(in_interrupt());

    while (ids->vendor || ids->subvendor || ids->class_mask) {
        found = pci_get_dev_by_id(ids, NULL);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (found) {
            pci_dev_put(found);
            return 1;
        }

        ids++;
    }

    return 0;
}

EXPORT_SYMBOL(pci_dev_present);
