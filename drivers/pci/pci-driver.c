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
 * @file pci-driver.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief PCI 驱动注册、设备匹配绑定与电源管理回调
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 * drivers/pci/pci-driver.c
 *
 * (C) Copyright 2002-2004, 2007 Greg Kroah-Hartman <greg@kroah.com>
 * (C) Copyright 2007 Novell Inc.
 *
 * Released under the GPL v2 only.
 *
 */

#include <linux/device.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/pm_runtime.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include "pci.h"

#define MODULE_NAME      pci_core
#define MODULE_DESC      "PCI Host Core Framework"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY PCI_CORE_IPRIORITY
#define MODULE_INIT      pci_core_init
#define MODULE_EXIT      pci_core_exit

/**
 * @struct pci_dynid
 * @brief 驱动动态设备 ID 的链表节点
 *
 * - node：链表节点
 * - id：动态添加的设备 ID
 */
struct pci_dynid {
    list_head_t          node;
    struct pci_device_id id;
};

/**
 * @brief 为驱动动态添加一个设备 ID 并重新探测
 *
 * @details 分配并填充动态 ID 节点，挂入驱动的动态 ID 链表后调用
 *          driver_attach 让驱动重新尝试绑定现有设备。
 *
 * @param[in] drv         目标驱动，调用前必须已注册
 * @param[in] vendor      厂商 ID
 * @param[in] devid       设备 ID
 * @param[in] subvendor   子系统厂商 ID
 * @param[in] subdevice   子系统设备 ID
 * @param[in] class       设备类
 * @param[in] class_mask  设备类掩码
 * @param[in] driver_data 驱动私有数据
 * @return 0 表示成功；否则返回负错误码
 */
int pci_add_dynid(
    struct pci_driver *drv, uint32_t vendor, uint32_t devid, uint32_t subvendor, uint32_t subdevice, uint32_t class, uint32_t class_mask,
    uint64_t driver_data)
{
    struct pci_dynid *dynid;

    dynid = kzalloc(sizeof(*dynid), GFP_KERNEL);

    if (!dynid) {
        return -ENOMEM;
    }

    dynid->id.vendor      = vendor;

    dynid->id.devid       = devid;
    dynid->id.subvendor   = subvendor;
    dynid->id.subdevice   = subdevice;
    dynid->id.class       = class;
    dynid->id.class_mask  = class_mask;
    dynid->id.driver_data = driver_data;

    spin_lock(&drv->dynids.lock);
    list_add_tail(&dynid->node, &drv->dynids.list);
    spin_unlock(&drv->dynids.lock);

    return driver_attach(&drv->driver);
}

EXPORT_SYMBOL_GPL(pci_add_dynid);

/**
 * @brief 释放驱动的全部动态设备 ID
 *
 * @details 在自旋锁保护下逐个摘链并释放节点。
 *
 * @param[in] drv 目标驱动
 */
static void pci_free_dynids(struct pci_driver *drv)
{
    struct pci_dynid *dynid, *n;

    spin_lock(&drv->dynids.lock);
    list_for_each_entry_safe(dynid, n, &drv->dynids.list, node)
    {
        list_del(&dynid->node);
        kfree(dynid);
    }
    spin_unlock(&drv->dynids.lock);
}

/**
 * @brief 在静态设备 ID 表中查找匹配项
 *
 * @details 逐个比较表中的 ID，以全 0 条目作为结束标志；不含驱动后来动态
 *          添加的 ID。
 *
 * @param[in] ids 设备 ID 表
 * @param[in] dev 待匹配设备
 * @return 命中的 ID 表项；未命中返回 NULL
 */
const struct pci_device_id *pci_match_id(const struct pci_device_id *ids, struct pci_dev *dev)
{
    if (ids) {
        while (ids->vendor || ids->subvendor || ids->class_mask) {
            if (pci_match_one_device(ids, dev)) {
                return ids;
            }

            ids++;
        }
    }

    return NULL;
}

EXPORT_SYMBOL(pci_match_id);

static const struct pci_device_id pci_device_id_any = {
    .vendor    = PCI_ANY_ID,
    .devid     = PCI_ANY_ID,
    .subvendor = PCI_ANY_ID,
    .subdevice = PCI_ANY_ID,
};

/**
 * @brief 判断驱动是否支持指定设备并返回命中的 ID
 *
 * @details 若设备设置了 driver_override，则只允许名称相同的驱动。匹配时
 *          先查动态 ID 链表，再查静态 ID 表；仅由 driver_override 命中时
 *          返回通配 ID。
 *
 * @param[in] drv 目标驱动
 * @param[in] dev 待匹配设备
 * @return 命中的设备 ID；不匹配返回 NULL
 */
static const struct pci_device_id *pci_match_device(struct pci_driver *drv, struct pci_dev *dev)
{
    struct pci_dynid           *dynid;
    const struct pci_device_id *found_id = NULL;

    /* When driver_override is set, only bind to the matching driver */
    if (dev->driver_override && strcmp(dev->driver_override, drv->name)) {
        return NULL;
    }

    /* Look at the dynamic ids first, before the static ones */
    spin_lock(&drv->dynids.lock);
    list_for_each_entry(dynid, &drv->dynids.list, node)
    {
        if (pci_match_one_device(&dynid->id, dev)) {
            found_id = &dynid->id;
            break;
        }
    }
    spin_unlock(&drv->dynids.lock);

    if (!found_id) {
        found_id = pci_match_id(drv->id_table, dev);
    }

    /* driver_override will always match, send a dummy id */
    if (!found_id && dev->driver_override) {
        found_id = &pci_device_id_any;
    }

    return found_id;
}

/**
 * @struct drv_dev_and_id
 * @brief probe 工作项的参数打包
 *
 * - drv：目标驱动
 * - dev：目标设备
 * - id：匹配到的设备 ID
 */
struct drv_dev_and_id {
    struct pci_driver          *drv;
    struct pci_dev             *dev;
    const struct pci_device_id *id;
};

/**
 * @brief 在指定 CPU 上执行驱动的 probe 回调
 *
 * @details 先获取运行时 PM 引用并把设备绑定到驱动，再调用驱动 probe。
 *          返回负值时清空绑定并释放 PM 引用；返回正值视为成功但打印告警，
 *          避免把错误码当成功继续使用。
 *
 * @param[in] _ddi 打包的驱动、设备与 ID 参数
 * @return probe 的错误码；成功返回 0
 */
static long local_pci_probe(void *_ddi)
{
    struct drv_dev_and_id *ddi     = _ddi;
    struct pci_dev        *pci_dev = ddi->dev;
    struct pci_driver     *pci_drv = ddi->drv;
    vmm_device_t          *dev     = &pci_dev->dev;
    int                    rc;

    /*
     * Unbound PCI devices are always put in D0, regardless of
     * runtime PM status.  During probe, the device is set to
     * active and the usage count is incremented.  If the driver
     * supports runtime PM, it should call pm_runtime_put_noidle()
     * in its probe routine and pm_runtime_get_noresume() in its
     * remove routine.
     */
    pm_runtime_get_sync(dev);
    pci_dev->driver = pci_drv;
    rc              = pci_drv->probe(pci_dev, ddi->id);

    if (!rc) {
        return rc;
    }

    if (rc < 0) {
        pci_dev->driver = NULL;
        pm_runtime_put_sync(dev);
        return rc;
    }

    /*
     * Probe function should return < 0 for failure, 0 for success
     * Treat values > 0 as success, but warn.
     */
    dev_warn(dev, "Driver probe function unexpectedly returned %d\n", rc);
    return 0;
}

/**
 * @brief 在设备所属 NUMA 节点的 CPU 上调用 probe
 *
 * @details 多处理器配置下，若设备节点与当前节点不同，选取该节点上的任一
 *          在线 CPU 通过 work_on_cpu 执行 probe；否则直接在当前上下文执行。
 *
 * @param[in] drv 目标驱动
 * @param[in] dev 目标设备
 * @param[in] id  命中的设备 ID
 * @return probe 的错误码；成功返回 0
 */
static int pci_call_probe(struct pci_driver *drv, struct pci_dev *dev, const struct pci_device_id *id)
{
    int                   error;
    struct drv_dev_and_id ddi = {drv, dev, id};

#ifdef CONFIG_SMP
    int node;
    /*
     * Execute driver initialization on node where the device is
     * attached.  This way the driver likely allocates its local memory
     * on the right node.
     */
    node = dev_to_node(&dev->dev);

    /*
     * On NUMA systems, we are likely to call a PF probe function using
     * work_on_cpu().  If that probe calls pci_enable_sriov() (which
     * adds the VF devices via pci_bus_add_device()), we may re-enter
     * this function to call the VF probe function.  Calling
     * work_on_cpu() again will cause a lockdep warning.  Since VFs are
     * always on the same node as the PF, we can work around this by
     * avoiding work_on_cpu() when we're already on the correct node.
     *
     * Preemption is enabled, so it's theoretically unsafe to use
     * numa_node_id(), but even if we run the probe function on the
     * wrong node, it should be functionally correct.
     */
    if (node >= 0 && node != numa_node_id()) {
        int cpu;

        get_online_cpus();
        cpu = cpumask_any_and(cpumask_of_node(node), cpu_online_mask);

        if (cpu < nr_cpu_ids) {
            error = work_on_cpu(cpu, local_pci_probe, &ddi);
        } else {
            error = local_pci_probe(&ddi);
        }

        put_online_cpus();
    } else {
        error = local_pci_probe(&ddi);
    }

#else
    error = local_pci_probe(&ddi);
#endif

    return error;
}

/**
 * @brief 尝试让驱动认领设备
 *
 * @details 设备尚未绑定驱动且驱动提供 probe 时，先匹配设备 ID；命中后调用
 *          实际 probe，成功后把结果归零。
 *
 * @param[in] drv     目标驱动
 * @param[in] pci_dev 目标设备
 * @return 0 表示认领成功；否则返回负错误码
 */
static int __pci_device_probe(struct pci_driver *drv, struct pci_dev *pci_dev)
{
    const struct pci_device_id *id;
    int                         error = 0;

    if (!pci_dev->driver && drv->probe) {
        error = -ENODEV;

        id    = pci_match_device(drv, pci_dev);

        if (id) {
            error = pci_call_probe(drv, pci_dev, id);
        }

        if (error >= 0) {
            error = 0;
        }
    }

    return error;
}

/**
 * @brief 设备模型的总线 probe 回调
 *
 * @details 取出驱动与设备，增加设备引用后调用 __pci_device_probe；失败时
 *          释放刚增加的引用。
 *
 * @param[in] dev 目标设备
 * @return probe 的错误码；成功返回 0
 */
static int pci_device_probe(struct device *dev)
{
    int                error = 0;
    struct pci_driver *drv;
    struct pci_dev    *pci_dev;

    drv     = to_pci_driver(dev->driver);
    pci_dev = to_pci_dev(dev);
    pci_dev_get(pci_dev);
    error = __pci_device_probe(drv, pci_dev);

    if (error) {
        pci_dev_put(pci_dev);
    }

    return error;
}

/**
 * @brief 设备模型的总线 remove 回调
 *
 * @details 已绑定驱动时调用其 remove 回调并清空绑定；随后撤销 probe 时建立
 *          的运行时 PM 引用，把仍处于 D0 的状态改为 UNKNOWN，最后释放设备
 *          引用。
 *
 * @param[in] dev 目标设备
 * @return 恒返回 0
 */
static int pci_device_remove(struct device *dev)
{
    struct pci_dev    *pci_dev = to_pci_dev(dev);
    struct pci_driver *drv     = pci_dev->driver;

    if (drv) {
        if (drv->remove) {
            pm_runtime_get_sync(dev);
            drv->remove(pci_dev);
            pm_runtime_put_noidle(dev);
        }

        pci_dev->driver = NULL;
    }

    /* Undo the runtime PM settings in local_pci_probe() */
    pm_runtime_put_sync(dev);

    /*
     * If the device is still on, set the power state as "unknown",
     * since it might change by the next time we load the driver.
     */
    if (pci_dev->current_state == PCI_D0) {
        pci_dev->current_state = PCI_UNKNOWN;
    }

    /*
     * We would love to complain here if pci_dev->is_enabled is set, that
     * the driver should have called pci_disable_device(), but the
     * unfortunate fact is there are too many odd BIOS and bridge setups
     * that don't like drivers doing that all of the time.
     * Oh well, we can dream of sane hardware when we sleep, no matter how
     * horrible the crap we have to deal with is when we are awake...
     */

    pci_dev_put(pci_dev);
    return 0;
}

/**
 * @brief 设备模型的总线 shutdown 回调
 *
 * @details 先恢复运行时 PM，再调用驱动的 shutdown 回调，最后关闭设备的
 *          MSI 与 MSI-X 中断。
 *
 * @param[in] dev 目标设备
 */
static void pci_device_shutdown(vmm_device_t *dev)
{
    struct pci_dev    *pci_dev = to_pci_dev(dev);
    struct pci_driver *drv     = pci_dev->driver;

    pm_runtime_resume(dev);

    if (drv && drv->shutdown) {
        drv->shutdown(pci_dev);
    }

    pci_msi_shutdown(pci_dev);
    pci_msix_shutdown(pci_dev);
}

#ifdef CONFIG_PM

/* Auxiliary functions used for system resume and run-time resume. */

/**
 * @brief 恢复设备的标准配置空间
 *
 * @details 把电源状态标记为未知后重新查询；仍不处于 D0 时先把设备置为
 *          D0，失败则返回；最后从保存的配置快照恢复。
 *
 * @param[in] pci_dev 目标设备
 * @return 0 表示成功；上电失败时返回错误码
 */
static int pci_restore_standard_config(struct pci_dev *pci_dev)
{
    pci_update_current_state(pci_dev, PCI_UNKNOWN);

    if (pci_dev->current_state != PCI_D0) {
        int error = pci_set_power_state(pci_dev, PCI_D0);

        if (error) {
            return error;
        }
    }

    pci_restore_state(pci_dev);
    return 0;
}

#endif

#ifdef CONFIG_PM_SLEEP

/**
 * @brief 唤醒早期阶段的默认恢复动作
 *
 * @details 依次上电、恢复配置快照并执行 resume_early 阶段的固件 fixup。
 *
 * @param[in] pci_dev 目标设备
 */
static void pci_pm_default_resume_early(struct pci_dev *pci_dev)
{
    pci_power_up(pci_dev);
    pci_restore_state(pci_dev);
    pci_fixup_device(pci_fixup_resume_early, pci_dev);
}

/**
 * @brief 把设备的电源状态标记为未知
 *
 * @details 只有当前处于 D0 时才改为 UNKNOWN，因为挂起期间固件可能已经
 *          改变了设备状态。
 *
 * @param[in,out] pci_dev 目标设备
 */
static void pci_pm_set_unknown_state(struct pci_dev *pci_dev)
{
    /*
     * mark its power state as "unknown", since we don't know if
     * e.g. the BIOS will change its device state when we suspend.
     */
    if (pci_dev->current_state == PCI_D0) {
        pci_dev->current_state = PCI_UNKNOWN;
    }
}

/**
 * @brief 重新使能设备并恢复总线主控
 *
 * @details 先重新使能设备；若挂起前设备是总线主控，再恢复其总线主控
 *          能力。返回重新使能的结果。
 *
 * @param[in] pci_dev 目标设备
 * @return 重新使能的错误码；成功返回 0
 */
static int pci_pm_reenable_device(struct pci_dev *pci_dev)
{
    int retval;

    /* if the device was enabled before suspend, reenable */
    retval = pci_reenable_device(pci_dev);

    /*
     * if the device was busmaster before the suspend, make it busmaster
     * again
     */
    if (pci_dev->is_busmaster) {
        pci_set_master(pci_dev);
    }

    return retval;
}

/**
 * @brief 旧式电源管理的挂起回调
 *
 * @details 驱动提供 suspend 时调用它并上报结果；成功但驱动既未保存状态、
 *          又把设备留在 D0 与 UNKNOWN 之外时发出告警。最后执行 suspend
 *          阶段的固件 fixup。
 *
 * @param[in] dev   目标设备
 * @param[in] state 目标电源状态
 * @return 0 表示成功；否则返回驱动错误码
 */
static int pci_legacy_suspend(struct device *dev, pm_message_t state)
{
    struct pci_dev    *pci_dev = to_pci_dev(dev);
    struct pci_driver *drv     = pci_dev->driver;

    if (drv && drv->suspend) {
        pci_power_t prev = pci_dev->current_state;
        int         error;

        error = drv->suspend(pci_dev, state);
        suspend_report_result(drv->suspend, error);

        if (error) {
            return error;
        }

        if (!pci_dev->state_saved && pci_dev->current_state != PCI_D0 && pci_dev->current_state != PCI_UNKNOWN) {
            WARN_ONCE(pci_dev->current_state != prev, "PCI PM: Device state not saved by %pF\n", drv->suspend);
        }
    }

    pci_fixup_device(pci_fixup_suspend, pci_dev);

    return 0;
}

/**
 * @brief 旧式电源管理的 late 挂起回调
 *
 * @details 调用驱动的 suspend_late 并上报结果；状态未保存时先保存配置，再把
 *          电源状态标记为未知；最后执行 suspend_late 阶段的固件 fixup。
 *
 * @param[in] dev   目标设备
 * @param[in] state 目标电源状态
 * @return 0 表示成功；否则返回驱动错误码
 */
static int pci_legacy_suspend_late(struct device *dev, pm_message_t state)
{
    struct pci_dev    *pci_dev = to_pci_dev(dev);
    struct pci_driver *drv     = pci_dev->driver;

    if (drv && drv->suspend_late) {
        pci_power_t prev = pci_dev->current_state;
        int         error;

        error = drv->suspend_late(pci_dev, state);
        suspend_report_result(drv->suspend_late, error);

        if (error) {
            return error;
        }

        if (!pci_dev->state_saved && pci_dev->current_state != PCI_D0 && pci_dev->current_state != PCI_UNKNOWN) {
            WARN_ONCE(pci_dev->current_state != prev, "PCI PM: Device state not saved by %pF\n", drv->suspend_late);
            goto Fixup;
        }
    }

    if (!pci_dev->state_saved) {
        pci_save_state(pci_dev);
    }

    pci_pm_set_unknown_state(pci_dev);

Fixup:
    pci_fixup_device(pci_fixup_suspend_late, pci_dev);

    return 0;
}

/**
 * @brief 旧式电源管理的 early 恢复回调
 *
 * @details 驱动提供 resume_early 时调用它，否则直接成功。
 *
 * @param[in] dev 目标设备
 * @return 驱动返回值；未提供回调返回 0
 */
static int pci_legacy_resume_early(struct device *dev)
{
    struct pci_dev    *pci_dev = to_pci_dev(dev);
    struct pci_driver *drv     = pci_dev->driver;

    return drv && drv->resume_early ? drv->resume_early(pci_dev) : 0;
}

/**
 * @brief 旧式电源管理的恢复回调
 *
 * @details 先执行 resume 阶段的固件 fixup；驱动提供 resume 时调用它，否则
 *          走默认的重新使能与总线主控恢复。
 *
 * @param[in] dev 目标设备
 * @return 驱动或默认恢复流程的返回值
 */
static int pci_legacy_resume(struct device *dev)
{
    struct pci_dev    *pci_dev = to_pci_dev(dev);
    struct pci_driver *drv     = pci_dev->driver;

    pci_fixup_device(pci_fixup_resume, pci_dev);

    return drv && drv->resume ? drv->resume(pci_dev) : pci_pm_reenable_device(pci_dev);
}

/* Auxiliary functions used by the new power management framework */

/**
 * @brief 新式电源管理的默认恢复动作
 *
 * @details 执行 resume 阶段的固件 fixup；非桥设备同时关闭唤醒使能。
 *
 * @param[in] pci_dev 目标设备
 */
static void pci_pm_default_resume(struct pci_dev *pci_dev)
{
    pci_fixup_device(pci_fixup_resume, pci_dev);

    if (!pci_has_subordinate(pci_dev)) {
        pci_enable_wake(pci_dev, PCI_D0, false);
    }
}

/**
 * @brief 新式电源管理的默认挂起动作
 *
 * @details 对非桥设备禁用已经使能的设备。
 *
 * @param[in] pci_dev 目标设备
 */
static void pci_pm_default_suspend(struct pci_dev *pci_dev)
{
    /* Disable non-bridge devices without PM support */
    if (!pci_has_subordinate(pci_dev)) {
        pci_disable_enabled_device(pci_dev);
    }
}

/**
 * @brief 判断驱动是否使用旧式电源管理回调
 *
 * @details 驱动设置了任一旧式回调即视为支持；若驱动同时提供新式 PM 操作，
 *          打印一次告警，因为两种框架不应混用。
 *
 * @param[in] pci_dev 目标设备
 * @return true 表示使用旧式 PM；否则返回 false
 */
static bool pci_has_legacy_pm_support(struct pci_dev *pci_dev)
{
    struct pci_driver *drv = pci_dev->driver;
    bool               ret = drv && (drv->suspend || drv->suspend_late || drv->resume || drv->resume_early);

    /*
     * Legacy PM support is used by default, so warn if the new framework is
     * supported as well.  Drivers are supposed to support either the
     * former, or the latter, but not both at the same time.
     */
    WARN(ret && drv->driver.pm, "driver %s device %04x:%04x\n", drv->name, pci_dev->vendor, pci_dev->device);

    return ret;
}

/* New power management framework */

/**
 * @brief 新式电源管理的 prepare 回调
 *
 * @details 设备设置了 ignore_children 时先恢复其运行时 PM，避免子设备在
 *          后续挂起阶段无法处理；随后调用驱动注册的 prepare。
 *
 * @param[in] dev 目标设备
 * @return 驱动返回值；成功返回 0
 */
static int pci_pm_prepare(struct device *dev)
{
    struct device_driver *drv   = dev->driver;
    int                   error = 0;

    /*
     * Devices having power.ignore_children set may still be necessary for
     * suspending their children in the next phase of device suspend.
     */
    if (dev->power.ignore_children) {
        pm_runtime_resume(dev);
    }

    if (drv && drv->pm && drv->pm->prepare) {
        error = drv->pm->prepare(dev);
    }

    return error;
}

#else /* !CONFIG_PM_SLEEP */

#define pci_pm_prepare NULL

#endif /* !CONFIG_PM_SLEEP */

#ifdef CONFIG_SUSPEND

/**
 * @brief 新式电源管理的挂起回调
 *
 * @details 使用旧式 PM 的驱动转交 pci_legacy_suspend；没有 PM 操作时走默认
 *          挂起。否则先恢复运行时 PM、清除状态保存标志，调用驱动 suspend
 *          并校验状态是否被保存，最后执行 suspend 阶段的固件 fixup。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回驱动错误码
 */
static int pci_pm_suspend(struct device *dev)
{
    struct pci_dev          *pci_dev = to_pci_dev(dev);
    const struct dev_pm_ops *pm      = dev->driver ? dev->driver->pm : NULL;

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_suspend(dev, PMSG_SUSPEND);
    }

    if (!pm) {
        pci_pm_default_suspend(pci_dev);
        goto Fixup;
    }

    /*
     * PCI devices suspended at run time need to be resumed at this point,
     * because in general it is necessary to reconfigure them for system
     * suspend.  Namely, if the device is supposed to wake up the system
     * from the sleep state, we may need to reconfigure it for this purpose.
     * In turn, if the device is not supposed to wake up the system from the
     * sleep state, we'll have to prevent it from signaling wake-up.
     */
    pm_runtime_resume(dev);

    pci_dev->state_saved = false;

    if (pm->suspend) {
        pci_power_t prev = pci_dev->current_state;
        int         error;

        error = pm->suspend(dev);
        suspend_report_result(pm->suspend, error);

        if (error) {
            return error;
        }

        if (!pci_dev->state_saved && pci_dev->current_state != PCI_D0 && pci_dev->current_state != PCI_UNKNOWN) {
            WARN_ONCE(pci_dev->current_state != prev, "PCI PM: State of device not saved by %pF\n", pm->suspend);
        }
    }

Fixup:
    pci_fixup_device(pci_fixup_suspend, pci_dev);

    return 0;
}

/**
 * @brief 新式电源管理的 late 挂起回调
 *
 * @details 旧式驱动转交 pci_legacy_suspend_late；没有 PM 操作时只保存配置。
 *          否则调用驱动 suspend_noirq，必要时保存配置并为非桥设备准备睡眠，
 *          标记状态未知；对 EHCI 控制器额外清零 COMMAND 寄存器以规避固件
 *          缺陷，最后执行 suspend_late 阶段的固件 fixup。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回驱动错误码
 */
static int pci_pm_suspend_noirq(struct device *dev)
{
    struct pci_dev          *pci_dev = to_pci_dev(dev);
    const struct dev_pm_ops *pm      = dev->driver ? dev->driver->pm : NULL;

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_suspend_late(dev, PMSG_SUSPEND);
    }

    if (!pm) {
        pci_save_state(pci_dev);
        goto Fixup;
    }

    if (pm->suspend_noirq) {
        pci_power_t prev = pci_dev->current_state;
        int         error;

        error = pm->suspend_noirq(dev);
        suspend_report_result(pm->suspend_noirq, error);

        if (error) {
            return error;
        }

        if (!pci_dev->state_saved && pci_dev->current_state != PCI_D0 && pci_dev->current_state != PCI_UNKNOWN) {
            WARN_ONCE(pci_dev->current_state != prev, "PCI PM: State of device not saved by %pF\n", pm->suspend_noirq);
            goto Fixup;
        }
    }

    if (!pci_dev->state_saved) {
        pci_save_state(pci_dev);

        if (!pci_has_subordinate(pci_dev)) {
            pci_prepare_to_sleep(pci_dev);
        }
    }

    pci_pm_set_unknown_state(pci_dev);

    /*
     * Some BIOSes from ASUS have a bug: If a USB EHCI host controller's
     * PCI COMMAND register isn't 0, the BIOS assumes that the controller
     * hasn't been quiesced and tries to turn it off.  If the controller
     * is already in D3, this can hang or cause memory corruption.
     *
     * Since the value of the COMMAND register doesn't matter once the
     * device has been suspended, we can safely set it to 0 here.
     */
    if (pci_dev->class == PCI_CLASS_SERIAL_USB_EHCI) {
        pci_write_config_word(pci_dev, PCI_COMMAND, 0);
    }

Fixup:
    pci_fixup_device(pci_fixup_suspend_late, pci_dev);

    return 0;
}

/**
 * @brief 新式电源管理的 early 恢复回调
 *
 * @details 先执行默认 early 恢复；旧式驱动转交 pci_legacy_resume_early，
 *          否则调用驱动的 resume_noirq。
 *
 * @param[in] dev 目标设备
 * @return 驱动返回值；成功返回 0
 */
static int pci_pm_resume_noirq(struct device *dev)
{
    struct pci_dev       *pci_dev = to_pci_dev(dev);
    struct device_driver *drv     = dev->driver;
    int                   error   = 0;

    pci_pm_default_resume_early(pci_dev);

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_resume_early(dev);
    }

    if (drv && drv->pm && drv->pm->resume_noirq) {
        error = drv->pm->resume_noirq(dev);
    }

    return error;
}

/**
 * @brief 新式电源管理的恢复回调
 *
 * @details 挂起错误路径下可能尚未恢复标准配置，因此先按 state_saved 决定
 *          是否恢复；旧式驱动转交 pci_legacy_resume。其余先执行默认恢复，
 *          有 PM 操作时调用驱动 resume，否则重新使能设备。
 *
 * @param[in] dev 目标设备
 * @return 驱动返回值；成功返回 0
 */
static int pci_pm_resume(struct device *dev)
{
    struct pci_dev          *pci_dev = to_pci_dev(dev);
    const struct dev_pm_ops *pm      = dev->driver ? dev->driver->pm : NULL;
    int                      error   = 0;

    /*
     * This is necessary for the suspend error path in which resume is
     * called without restoring the standard config registers of the device.
     */
    if (pci_dev->state_saved) {
        pci_restore_standard_config(pci_dev);
    }

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_resume(dev);
    }

    pci_pm_default_resume(pci_dev);

    if (pm) {
        if (pm->resume) {
            error = pm->resume(dev);
        }
    } else {
        pci_pm_reenable_device(pci_dev);
    }

    return error;
}

#else /* !CONFIG_SUSPEND */

#define pci_pm_suspend       NULL
#define pci_pm_suspend_noirq NULL
#define pci_pm_resume        NULL
#define pci_pm_resume_noirq  NULL

#endif /* !CONFIG_SUSPEND */

#ifdef CONFIG_HIBERNATE_CALLBACKS

/*
 * pcibios_pm_ops - provide arch-specific hooks when a PCI device is doing
 * a hibernate transition
 */
struct dev_pm_ops __weak pcibios_pm_ops;

/**
 * @brief 休眠冻结阶段的挂起回调
 *
 * @details 旧式驱动转交 pci_legacy_suspend；没有 PM 操作时走默认挂起。否则
 *          恢复运行时 PM、清除状态保存标志并调用驱动 freeze，最后执行平台
 *          注册的 freeze 钩子。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回错误码
 */
static int pci_pm_freeze(vmm_device_t *dev)
{
    struct pci_dev          *pci_dev = to_pci_dev(dev);
    const struct dev_pm_ops *pm      = dev->driver ? dev->driver->pm : NULL;

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_suspend(dev, PMSG_FREEZE);
    }

    if (!pm) {
        pci_pm_default_suspend(pci_dev);
        return 0;
    }

    /*
     * This used to be done in pci_pm_prepare() for all devices and some
     * drivers may depend on it, so do it here.  Ideally, runtime-suspended
     * devices should not be touched during freeze/thaw transitions,
     * however.
     */
    pm_runtime_resume(dev);

    pci_dev->state_saved = false;

    if (pm->freeze) {
        int error;

        error = pm->freeze(dev);
        suspend_report_result(pm->freeze, error);

        if (error) {
            return error;
        }
    }

    if (pcibios_pm_ops.freeze) {
        return pcibios_pm_ops.freeze(dev);
    }

    return 0;
}

/**
 * @brief 休眠冻结阶段的 late 挂起回调
 *
 * @details 旧式驱动转交 pci_legacy_suspend_late；否则调用 freeze_noirq、
 *          保存配置、标记状态未知，最后执行平台钩子。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回错误码
 */
static int pci_pm_freeze_noirq(vmm_device_t *dev)
{
    struct pci_dev *pci_dev = to_pci_dev(dev);
    vmm_driver_t   *drv     = dev->driver;

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_suspend_late(dev, PMSG_FREEZE);
    }

    if (drv && drv->pm && drv->pm->freeze_noirq) {
        int error;

        error = drv->pm->freeze_noirq(dev);
        suspend_report_result(drv->pm->freeze_noirq, error);

        if (error) {
            return error;
        }
    }

    if (!pci_dev->state_saved) {
        pci_save_state(pci_dev);
    }

    pci_pm_set_unknown_state(pci_dev);

    if (pcibios_pm_ops.freeze_noirq) {
        return pcibios_pm_ops.freeze_noirq(dev);
    }

    return 0;
}

/**
 * @brief 休眠解冻阶段的 early 恢复回调
 *
 * @details 先执行平台 thaw_noirq 钩子；旧式驱动转交
 *          pci_legacy_resume_early；否则把电源状态更新为 D0 后调用驱动的
 *          thaw_noirq。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回错误码
 */
static int pci_pm_thaw_noirq(vmm_device_t *dev)
{
    struct pci_dev *pci_dev = to_pci_dev(dev);
    vmm_driver_t   *drv     = dev->driver;
    int             error   = 0;

    if (pcibios_pm_ops.thaw_noirq) {
        error = pcibios_pm_ops.thaw_noirq(dev);

        if (error) {
            return error;
        }
    }

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_resume_early(dev);
    }

    pci_update_current_state(pci_dev, PCI_D0);

    if (drv && drv->pm && drv->pm->thaw_noirq) {
        error = drv->pm->thaw_noirq(dev);
    }

    return error;
}

/**
 * @brief 休眠解冻阶段的恢复回调
 *
 * @details 先执行平台 thaw 钩子；旧式驱动转交 pci_legacy_resume；否则调用
 *          驱动 thaw，没有 PM 操作时重新使能设备。最后清除状态保存标志。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回错误码
 */
static int pci_pm_thaw(vmm_device_t *dev)
{
    struct pci_dev          *pci_dev = to_pci_dev(dev);
    const struct dev_pm_ops *pm      = dev->driver ? dev->driver->pm : NULL;
    int                      error   = 0;

    if (pcibios_pm_ops.thaw) {
        error = pcibios_pm_ops.thaw(dev);

        if (error) {
            return error;
        }
    }

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_resume(dev);
    }

    if (pm) {
        if (pm->thaw) {
            error = pm->thaw(dev);
        }
    } else {
        pci_pm_reenable_device(pci_dev);
    }

    pci_dev->state_saved = false;

    return error;
}

/**
 * @brief 休眠关机阶段的挂起回调
 *
 * @details 旧式驱动以 HIBERNATE 消息转交 pci_legacy_suspend；没有 PM 操作
 *          时走默认挂起。否则恢复运行时 PM、清除状态保存标志并调用驱动
 *          poweroff，之后执行固件 fixup 与平台 poweroff 钩子。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回错误码
 */
static int pci_pm_poweroff(vmm_device_t *dev)
{
    struct pci_dev          *pci_dev = to_pci_dev(dev);
    const struct dev_pm_ops *pm      = dev->driver ? dev->driver->pm : NULL;

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_suspend(dev, PMSG_HIBERNATE);
    }

    if (!pm) {
        pci_pm_default_suspend(pci_dev);
        goto Fixup;
    }

    /* The reason to do that is the same as in pci_pm_suspend(). */
    pm_runtime_resume(dev);

    pci_dev->state_saved = false;

    if (pm->poweroff) {
        int error;

        error = pm->poweroff(dev);
        suspend_report_result(pm->poweroff, error);

        if (error) {
            return error;
        }
    }

Fixup:
    pci_fixup_device(pci_fixup_suspend, pci_dev);

    if (pcibios_pm_ops.poweroff) {
        return pcibios_pm_ops.poweroff(dev);
    }

    return 0;
}

/**
 * @brief 休眠关机阶段的 late 挂起回调
 *
 * @details 旧式驱动转交 pci_legacy_suspend_late；没有驱动 PM 操作时只执行
 *          固件 fixup。否则调用 poweroff_noirq，必要时为非桥设备准备睡眠，
 *          对 EHCI 控制器清零 COMMAND 寄存器，最后执行固件 fixup 与平台
 *          钩子。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回错误码
 */
static int pci_pm_poweroff_noirq(vmm_device_t *dev)
{
    struct pci_dev *pci_dev = to_pci_dev(dev);
    vmm_driver_t   *drv     = dev->driver;

    if (pci_has_legacy_pm_support(to_pci_dev(dev))) {
        return pci_legacy_suspend_late(dev, PMSG_HIBERNATE);
    }

    if (!drv || !drv->pm) {
        pci_fixup_device(pci_fixup_suspend_late, pci_dev);
        return 0;
    }

    if (drv->pm->poweroff_noirq) {
        int error;

        error = drv->pm->poweroff_noirq(dev);
        suspend_report_result(drv->pm->poweroff_noirq, error);

        if (error) {
            return error;
        }
    }

    if (!pci_dev->state_saved && !pci_has_subordinate(pci_dev)) {
        pci_prepare_to_sleep(pci_dev);
    }

    /*
     * The reason for doing this here is the same as for the analogous code
     * in pci_pm_suspend_noirq().
     */
    if (pci_dev->class == PCI_CLASS_SERIAL_USB_EHCI) {
        pci_write_config_word(pci_dev, PCI_COMMAND, 0);
    }

    pci_fixup_device(pci_fixup_suspend_late, pci_dev);

    if (pcibios_pm_ops.poweroff_noirq) {
        return pcibios_pm_ops.poweroff_noirq(dev);
    }

    return 0;
}

/**
 * @brief 休眠恢复阶段的 early 恢复回调
 *
 * @details 先执行平台 restore_noirq 钩子，再执行默认 early 恢复；旧式驱动
 *          转交 pci_legacy_resume_early，否则调用驱动的 restore_noirq。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回错误码
 */
static int pci_pm_restore_noirq(vmm_device_t *dev)
{
    struct pci_dev *pci_dev = to_pci_dev(dev);
    vmm_driver_t   *drv     = dev->driver;
    int             error   = 0;

    if (pcibios_pm_ops.restore_noirq) {
        error = pcibios_pm_ops.restore_noirq(dev);

        if (error) {
            return error;
        }
    }

    pci_pm_default_resume_early(pci_dev);

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_resume_early(dev);
    }

    if (drv && drv->pm && drv->pm->restore_noirq) {
        error = drv->pm->restore_noirq(dev);
    }

    return error;
}

/**
 * @brief 休眠恢复阶段的恢复回调
 *
 * @details 先执行平台 restore 钩子；必要时恢复标准配置；旧式驱动转交
 *          pci_legacy_resume。其余执行默认恢复，有 PM 操作时调用驱动
 *          restore，否则重新使能设备。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回错误码
 */
static int pci_pm_restore(vmm_device_t *dev)
{
    struct pci_dev          *pci_dev = to_pci_dev(dev);
    const struct dev_pm_ops *pm      = dev->driver ? dev->driver->pm : NULL;
    int                      error   = 0;

    if (pcibios_pm_ops.restore) {
        error = pcibios_pm_ops.restore(dev);

        if (error) {
            return error;
        }
    }

    /*
     * This is necessary for the hibernation error path in which restore is
     * called without restoring the standard config registers of the device.
     */
    if (pci_dev->state_saved) {
        pci_restore_standard_config(pci_dev);
    }

    if (pci_has_legacy_pm_support(pci_dev)) {
        return pci_legacy_resume(dev);
    }

    pci_pm_default_resume(pci_dev);

    if (pm) {
        if (pm->restore) {
            error = pm->restore(dev);
        }
    } else {
        pci_pm_reenable_device(pci_dev);
    }

    return error;
}

#else /* !CONFIG_HIBERNATE_CALLBACKS */

#define pci_pm_freeze         NULL
#define pci_pm_freeze_noirq   NULL
#define pci_pm_thaw           NULL
#define pci_pm_thaw_noirq     NULL
#define pci_pm_poweroff       NULL
#define pci_pm_poweroff_noirq NULL
#define pci_pm_restore        NULL
#define pci_pm_restore_noirq  NULL

#endif /* !CONFIG_HIBERNATE_CALLBACKS */

#ifdef CONFIG_PM

/**
 * @brief 运行时挂起回调
 *
 * @details 未绑定驱动的设备保持 D0，直接成功；驱动未提供回调时返回
 *          -ENOSYS。否则清除状态保存标志与 no_d3cold，调用驱动
 *          runtime_suspend；不允许 D3cold 时置 no_d3cold；最后按需保存配置
 *          并完成运行时挂起。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；否则返回错误码
 */
static int pci_pm_runtime_suspend(struct device *dev)
{
    struct pci_dev          *pci_dev = to_pci_dev(dev);
    const struct dev_pm_ops *pm      = dev->driver ? dev->driver->pm : NULL;
    pci_power_t              prev    = pci_dev->current_state;
    int                      error;

    /*
     * If pci_dev->driver is not set (unbound), the device should
     * always remain in D0 regardless of the runtime PM status
     */
    if (!pci_dev->driver) {
        return 0;
    }

    if (!pm || !pm->runtime_suspend) {
        return -ENOSYS;
    }

    pci_dev->state_saved = false;
    pci_dev->no_d3cold   = false;
    error                = pm->runtime_suspend(dev);
    suspend_report_result(pm->runtime_suspend, error);

    if (error) {
        return error;
    }

    if (!pci_dev->d3cold_allowed) {
        pci_dev->no_d3cold = true;
    }

    pci_fixup_device(pci_fixup_suspend, pci_dev);

    if (!pci_dev->state_saved && pci_dev->current_state != PCI_D0 && pci_dev->current_state != PCI_UNKNOWN) {
        WARN_ONCE(pci_dev->current_state != prev, "PCI PM: State of device not saved by %pF\n", pm->runtime_suspend);
        return 0;
    }

    if (!pci_dev->state_saved) {
        pci_save_state(pci_dev);
        pci_finish_runtime_suspend(pci_dev);
    }

    return 0;
}

/**
 * @brief 运行时恢复回调
 *
 * @details 未绑定驱动或未提供回调时分别直接成功或返回 -ENOSYS。否则恢复
 *          标准配置、执行 resume_early 与 resume 阶段的固件 fixup、使能
 *          唤醒，调用驱动 runtime_resume，并清除 runtime_d3cold 标志。
 *
 * @param[in] dev 目标设备
 * @return 驱动返回值；成功返回 0
 */
static int pci_pm_runtime_resume(struct device *dev)
{
    int                      rc;
    struct pci_dev          *pci_dev = to_pci_dev(dev);
    const struct dev_pm_ops *pm      = dev->driver ? dev->driver->pm : NULL;

    /*
     * If pci_dev->driver is not set (unbound), the device should
     * always remain in D0 regardless of the runtime PM status
     */
    if (!pci_dev->driver) {
        return 0;
    }

    if (!pm || !pm->runtime_resume) {
        return -ENOSYS;
    }

    pci_restore_standard_config(pci_dev);
    pci_fixup_device(pci_fixup_resume_early, pci_dev);
    __pci_enable_wake(pci_dev, PCI_D0, true, false);
    pci_fixup_device(pci_fixup_resume, pci_dev);

    rc                      = pm->runtime_resume(dev);

    pci_dev->runtime_d3cold = false;

    return rc;
}

/**
 * @brief 运行时空闲回调
 *
 * @details 未绑定驱动时直接成功；没有 PM 操作时返回 -ENOSYS；否则调用驱动
 *          的 runtime_idle。
 *
 * @param[in] dev 目标设备
 * @return 驱动返回值或错误码
 */
static int pci_pm_runtime_idle(struct device *dev)
{
    struct pci_dev          *pci_dev = to_pci_dev(dev);
    const struct dev_pm_ops *pm      = dev->driver ? dev->driver->pm : NULL;
    int                      ret     = 0;

    /*
     * If pci_dev->driver is not set (unbound), the device should
     * always remain in D0 regardless of the runtime PM status
     */
    if (!pci_dev->driver) {
        return 0;
    }

    if (!pm) {
        return -ENOSYS;
    }

    if (pm->runtime_idle) {
        ret = pm->runtime_idle(dev);
    }

    return ret;
}

static const struct dev_pm_ops pci_dev_pm_ops = {
    .prepare         = pci_pm_prepare,
    .suspend         = pci_pm_suspend,
    .resume          = pci_pm_resume,
    .freeze          = pci_pm_freeze,
    .thaw            = pci_pm_thaw,
    .poweroff        = pci_pm_poweroff,
    .restore         = pci_pm_restore,
    .suspend_noirq   = pci_pm_suspend_noirq,
    .resume_noirq    = pci_pm_resume_noirq,
    .freeze_noirq    = pci_pm_freeze_noirq,
    .thaw_noirq      = pci_pm_thaw_noirq,
    .poweroff_noirq  = pci_pm_poweroff_noirq,
    .restore_noirq   = pci_pm_restore_noirq,
    .runtime_suspend = pci_pm_runtime_suspend,
    .runtime_resume  = pci_pm_runtime_resume,
    .runtime_idle    = pci_pm_runtime_idle,
};

#define PCI_PM_OPS_PTR (&pci_dev_pm_ops)

#else /* !CONFIG_PM */

#define pci_pm_runtime_suspend NULL
#define pci_pm_runtime_resume  NULL
#define pci_pm_runtime_idle    NULL

#define PCI_PM_OPS_PTR         NULL

#endif /* !CONFIG_PM */

/**
 * @brief 注册 PCI 驱动
 *
 * @details 初始化驱动的公共字段：复制名称、设置所属总线、初始化动态 ID
 *          链表，然后交给驱动模型注册。即使注册时没有认领任何设备，只要
 *          注册成功驱动就保持注册状态。
 *
 * @param[in] drv 待注册的驱动
 * @return 0 表示成功；否则返回负错误码
 */
int __pci_register_driver(struct pci_driver *drv)
{
    /* initialize common driver fields */
    memcpy(drv->driver.name, drv->name, sizeof(drv->driver.name));
    drv->driver.bus = &pci_bus_type;

    spin_lock_init(&drv->dynids.lock);
    INIT_LIST_HEAD(&drv->dynids.list);

    /* register with core */
    return driver_register(&drv->driver);
}

EXPORT_SYMBOL(__pci_register_driver);

/**
 * @brief 注销 PCI 驱动
 *
 * @details 先从驱动模型注销，使每个受管设备经过 remove 回调并变为无驱动
 *          状态，然后释放该驱动的动态设备 ID 链表。
 *
 * @param[in] drv 待注销的驱动
 */
void pci_unregister_driver(struct pci_driver *drv)
{
    driver_unregister(&drv->driver);
    pci_free_dynids(drv);
}

EXPORT_SYMBOL(pci_unregister_driver);

static struct pci_driver pci_compat_driver = {.name = "compat"};

/**
 * @brief 查询设备当前使用的驱动
 *
 * @details 设备已绑定驱动时直接返回；未绑定但存在被占用的 BAR 资源时返回
 *          内置的兼容占位驱动，表示资源已由固件或旧式配置占用。
 *
 * @param[in] dev 目标设备
 * @return 驱动指针；无驱动且无占用资源时返回 NULL
 */
struct pci_driver *pci_dev_driver(const struct pci_dev *dev)
{
    if (dev->driver) {
        return dev->driver;
    } else {
        int i;

        for (i = 0; i <= PCI_ROM_RESOURCE; i++) {
            if (dev->resource[i].flags & IORESOURCE_BUSY) {
                return &pci_compat_driver;
            }
        }
    }

    return NULL;
}

EXPORT_SYMBOL(pci_dev_driver);

/**
 * @brief 总线匹配回调
 *
 * @details 设备未开启驱动匹配时直接返回不匹配；否则按设备 ID 判断驱动是否
 *          支持该设备。
 *
 * @param[in] dev 目标设备
 * @param[in] drv 候选驱动
 * @return 1 表示匹配；0 表示不匹配
 */
static int pci_bus_match(vmm_device_t *dev, vmm_driver_t *drv)
{
    struct pci_dev             *pci_dev = to_pci_dev(dev);
    struct pci_driver          *pci_drv;
    const struct pci_device_id *found_id;

    if (!pci_dev->match_driver) {
        return 0;
    }

    pci_drv  = to_pci_driver(drv);
    found_id = pci_match_device(pci_drv, pci_dev);

    if (found_id) {
        return 1;
    }

    return 0;
}

/**
 * @brief 增加 PCI 设备的引用计数
 *
 * @details 每个存活引用都应计数；设备指针为空时直接返回。驱动通常应在
 *          probe 中记录引用，并在 disconnect 时用 pci_dev_put 释放。
 *
 * @param[in] dev 目标设备，可为 NULL
 * @return 传入的设备指针
 */
struct pci_dev *pci_dev_get(struct pci_dev *dev)
{
    if (dev) {
        get_device(&dev->dev);
    }

    return dev;
}

EXPORT_SYMBOL(pci_dev_get);

/**
 * @brief 释放 PCI 设备的一次引用
 *
 * @details 设备指针为空时直接返回；最后一个引用释放时由设备模型回收设备
 *          内存。
 *
 * @param[in] dev 目标设备，可为 NULL
 */
void pci_dev_put(struct pci_dev *dev)
{
    if (dev) {
        put_device(&dev->dev);
    }
}

EXPORT_SYMBOL(pci_dev_put);

#if 0
/**
 * @brief 为 PCI 设备填充 uevent 环境变量
 *
 * @details 依次加入设备类、厂商与设备 ID、子系统 ID、槽位名以及 MODALIAS
 *          别名；任一变量写入失败都返回 -ENOMEM。
 *
 * @param[in] dev 目标设备
 * @param[in] env uevent 环境变量集合
 * @return 0 表示成功；-ENODEV 表示设备为空；-ENOMEM 表示写入失败
 *
 * @note 该实现位于零恒假分支，当前不参与编译。
 */
static int pci_uevent(struct device *dev, struct kobj_uevent_env *env)
{
    struct pci_dev *pdev;

    if (!dev)
        return -ENODEV;

    pdev = to_pci_dev(dev);

    if (add_uevent_var(env, "PCI_CLASS=%04X", pdev->class))
        return -ENOMEM;

    if (add_uevent_var(env, "PCI_ID=%04X:%04X", pdev->vendor, pdev->device))
        return -ENOMEM;

    if (add_uevent_var(env, "PCI_SUBSYS_ID=%04X:%04X", pdev->subsystem_vendor,
                       pdev->subsystem_device))
        return -ENOMEM;

    if (add_uevent_var(env, "PCI_SLOT_NAME=%s", pci_name(pdev)))
        return -ENOMEM;

    if (add_uevent_var(env, "MODALIAS=pci:v%08Xd%08Xsv%08Xsd%08Xbc%02Xsc%02Xi%02x",
                       pdev->vendor, pdev->device,
                       pdev->subsystem_vendor, pdev->subsystem_device,
                       (uint8_t)(pdev->class >> 16), (uint8_t)(pdev->class >> 8),
                       (uint8_t)(pdev->class)))
        return -ENOMEM;

    return 0;
}
#endif

/**
 * @brief pci 总线设备类的释放回调
 *
 * @details 递减宿主桥引用，清空总线的资源登记，释放总线的设备树节点，
 *          最后释放总线结构本身。
 *
 * @param[in] dev 待释放的总线设备
 */
static void release_pcibus_dev(vmm_device_t *dev)
{
    struct pci_bus *pci_bus = to_pci_bus(dev);

    put_device(pci_bus->bridge);
    pci_bus_remove_resources(pci_bus);
    pci_release_bus_of_node(pci_bus);
    kfree(pci_bus);
}

struct bus_type pci_bus_type = {
    .name  = "pci",
    .match = pci_bus_match,
#if 0
    .uevent     = pci_uevent,
#endif
    .probe    = pci_device_probe,
    .remove   = pci_device_remove,
    .shutdown = pci_device_shutdown,
#if 0
    .dev_groups = pci_dev_groups,
    .bus_groups = pci_bus_groups,
    .drv_groups = pci_drv_groups,
    .pm     = PCI_PM_OPS_PTR,
#endif
};
EXPORT_SYMBOL(pci_bus_type);

vmm_class_t pcibus_class = {
    .name    = "pci_bus",
    .release = &release_pcibus_dev,
};

/**
 * @brief PCI 核心模块初始化
 *
 * @details 注册 pci 总线类型，再注册 pci_bus 设备类；总线注册失败直接返回，
 *          类注册失败则回滚总线注册。
 *
 * @return 0 表示成功；否则返回注册错误码
 *
 * @note 类注册成功时也会继续落入 _error 标签，导致刚注册的总线被注销，而
 *       设备类仍保持注册。属代码现状，本批仅登记不改。
 */
static int __init pci_core_init(void)
{
    int rc = VMM_OK;

    if ((rc = bus_register(&pci_bus_type)) != VMM_OK) {
        return rc;
    }

    if ((rc = class_register(&pcibus_class)) != VMM_OK) {
        goto _error;
    }

_error:
    bus_unregister(&pci_bus_type);

    return rc;
}

/**
 * @brief PCI 核心模块退出
 *
 * @details 注销 pci 总线类型。
 *
 * @note 初始化时注册的 pcibus_class 没有在此注销。属代码现状，本批仅登记
 *       不改。
 */
static void __exit pci_core_exit(void)
{
    bus_unregister(&pci_bus_type);
}

VMM_DECLARE_MODULE2(MODULE_NAME, MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
