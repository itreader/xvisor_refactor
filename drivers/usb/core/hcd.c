/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file hcd.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief source file for USB host controller driver framework
 */

#include <arch_atomic.h>
#include <drv/usb.h>
#include <drv/usb/hcd.h>
#include <libs/bitops.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>

/*
 * Protected list of usb host controllers.
 */
static DEFINE_MUTEX(usb_hcd_list_lock);
static LIST_HEAD(usb_hcd_list);
static uint32_t usb_hcd_count;

static DEFINE_SPINLOCK(hcd_root_hub_lock);

/**
 * @brief 把 URB 交给主机控制器的入队回调
 *
 * @details 先把 URB 引用计数加一（所有权移交给 HCD），再调用
 *      hcd->driver->urb_enqueue()。入队失败时重置 urb_list 并释放这一次引用，
 *      保证“要么返回错误、要么稍后回调 giveback”二者只发生其一。
 *
 * @param[in,out] urb 待提交的 URB，其 urb->dev 必须已设置。
 *
 * @return VMM_OK 表示 HCD 已接管；否则为 urb_enqueue 的错误码，此时 URB 的
 *      引用已归还。
 */

int usb_hcd_submit_urb(struct urb *urb)
{
    int             status;
    struct usb_hcd *hcd = urb->dev->hcd;

    /* increment urb's reference count as part of giving it to the HCD
     * (which will control it).  HCD guarantees that it either returns
     * an error or calls giveback(), but not both.
     */
    usb_ref_urb(urb);

    status = hcd->driver->urb_enqueue(hcd, urb);

    if (unlikely(status)) {
        INIT_LIST_HEAD(&urb->urb_list);
        usb_free_urb(urb);
    }

    return status;
}

VMM_ERR_XPORT_SYMBOL(usb_hcd_submit_urb);

/**
 * @brief 请求主机控制器撤销一个已入队的 URB
 *
 * @details 撤销前先 usb_ref_device() 固定 urb->dev，防止设备与总线在撤销过程中
 *      被释放；随后调用 hcd->driver->urb_dequeue() 并传入状态码，最后
 *      usb_dref_device() 解除固定。HCD 只有在 URB 尚未真正入队时才会失败，
 *      这类失败被视为无害。
 *
 * @param[in,out] urb 要撤销的 URB。
 * @param[in] status 传给完成回调的取消状态。
 *
 * @return VMM_OK 表示撤销请求被接受；否则为 urb_dequeue 的错误码。
 */

int usb_hcd_unlink_urb(struct urb *urb, int status)
{
    struct usb_hcd *hcd    = urb->dev->hcd;
    int             retval = VMM_OK;

    /* Prevent the device and bus from going away while
     * the unlink is carried out.  If they are already gone
     * then urb->use_count must be 0, since disconnected
     * devices can't have any active URBs.
     */
    usb_ref_device(urb->dev);

    /* The only reason an HCD might fail this call is if
     * it has not yet fully queued the urb to begin with.
     * Such failures should be harmless.
     */
    retval = hcd->driver->urb_dequeue(hcd, urb, status);

    usb_dref_device(urb->dev);

    return retval;
}

VMM_ERR_XPORT_SYMBOL(usb_hcd_unlink_urb);

/**
 * @brief URB 完成后由 HCD 交还给 USB 核心
 *
 * @details 清空 urb->hcprivate 与 urb_list，表示 HCD 不再持有该 URB；把最终
 *      status 写入 urb 后，若设置了 complete 回调则同步调用它，最后
 *      usb_free_urb() 释放 HCD 持有的那份引用（可能触发真正释放）。
 *
 * @param[in] hcd 完成该 URB 的主机控制器，本函数不使用。
 * @param[in,out] urb 已完成的 URB。
 * @param[in] status 传输结果，成功为 VMM_OK，否则为错误码。
 */

void usb_hcd_giveback_urb(struct usb_hcd *hcd, struct urb *urb, int status)
{
    urb->hcprivate = NULL;
    INIT_LIST_HEAD(&urb->urb_list);

    /* pass ownership to the completion handler */
    urb->status = status;

    if (urb->complete) {
        urb->complete(urb);
    }

    usb_free_urb(urb);
}

VMM_ERR_XPORT_SYMBOL(usb_hcd_giveback_urb);

/**
 * @brief 主机控制器的中断处理入口
 *
 * @details 先 arch_cpu_irq_save() 关本 CPU 中断，若控制器已死亡或硬件不可访问
 *      则返回 VMM_IRQ_NONE；否则调用 hcd->driver->irq()，其返回 VMM_IRQ_NONE
 *      时同样上报未处理，其余情况上报 VMM_IRQ_HANDLED。返回前恢复中断状态。
 *
 * @param[in] irq 中断号，本函数不使用（由 hcd 上下文确定）。
 * @param[in] __hcd 注册中断时传入的 struct usb_hcd 指针。
 *
 * @return VMM_IRQ_HANDLED 表示中断已被控制器处理；VMM_IRQ_NONE 表示忽略。
 */

vmm_irq_return_t usb_hcd_irq(int irq, void *__hcd)
{
    struct usb_hcd  *hcd = __hcd;
    irq_flags_t      flags;
    vmm_irq_return_t rc;

    arch_cpu_irq_save(flags);

    if (unlikely(HCD_DEAD(hcd) || !HCD_HW_ACCESSIBLE(hcd))) {
        rc = VMM_IRQ_NONE;
    } else if (hcd->driver->irq(hcd) == VMM_IRQ_NONE) {
        rc = VMM_IRQ_NONE;
    } else {
        rc = VMM_IRQ_HANDLED;
    }

    arch_cpu_irq_restore(flags);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(usb_hcd_irq);

/**
 * @brief 分配并初始化一个 USB 主机控制器对象
 *
 * @details 按 sizeof(struct usb_hcd) + driver->hcd_priv_size 一次性 zalloc，
 *      使驱动私有数据紧跟 hcd 之后；随后初始化链表头、把引用计数置 1、记录
 *      所属设备、总线名与驱动，速度取自 driver->flags 的低位掩码，产品描述
 *      缺省为 "USB Host Controller"，并初始化设备号位图及其锁。
 *
 * @param[in] driver 主机控制器驱动操作集。
 * @param[in] dev 该控制器对应的 VMM 设备。
 * @param[in] bus_name 总线名，usb_add_hcd() 用它做唯一性检查。
 *
 * @return 成功返回引用计数为 1 的 hcd；内存不足时打印错误并返回 NULL。
 */

struct usb_hcd *usb_create_hcd(const struct hc_driver *driver, vmm_device_t *dev, const char *bus_name)
{
    struct usb_hcd *hcd;

    hcd = vmm_zalloc(sizeof(*hcd) + driver->hcd_priv_size);

    if (!hcd) {
        vmm_printf("%s: hcd alloc failed\n", dev->name);
        return NULL;
    }

    INIT_LIST_HEAD(&hcd->head);
    arch_atomic_write(&hcd->refcnt, 1);
    hcd->dev          = dev;
    hcd->bus_name     = bus_name;

    hcd->driver       = driver;
    hcd->speed        = driver->flags & HCD_MASK;
    hcd->product_desc = (driver->product_desc) ? driver->product_desc : "USB Host Controller";

    INIT_SPIN_LOCK(&hcd->devicemap_lock);
    memset(&hcd->devicemap, 0, sizeof(hcd->devicemap));

    return hcd;
}

VMM_ERR_XPORT_SYMBOL(usb_create_hcd);

/**
 * @brief 为主机控制器注册中断处理函数
 *
 * @details 驱动提供 irq 回调时，用“设备名:根hub名”生成中断描述，调用
 *      vmm_host_irq_register() 注册 usb_hcd_irq，并记录 hcd->irq；注册失败打印
 *      错误并返回。驱动没有 irq 回调时不注册中断（hcd->irq 置 0），仅在配置了
 *      资源起始地址时打印一行 IO 映射信息。
 *
 * @param[in,out] hcd 目标主机控制器，成功后被写入 irq 字段。
 * @param[in] irqnum 要注册的中断号。
 * @param[in] irqflags 中断标志，本实现未使用。
 *
 * @return VMM_OK 表示注册成功或无需注册；否则为 vmm_host_irq_register() 的错误码。
 */

static int usb_hcd_request_irqs(struct usb_hcd *hcd, uint32_t irqnum, uint64_t irqflags)
{
    int rc;

    if (hcd->driver->irq) {
        vmm_snprintf(hcd->irq_descr, sizeof(hcd->irq_descr), "%s:%s", hcd->dev->name, hcd->root_hub->dev.name);
        rc = vmm_host_irq_register(irqnum, hcd->irq_descr, &usb_hcd_irq, hcd);

        if (rc != 0) {
            vmm_printf("%s: request interrupt %d failed\n", hcd->dev->name, irqnum);
            return rc;
        }

        hcd->irq = irqnum;
        vmm_printf("%s: %s 0x%08lx\n", hcd->dev->name, (hcd->driver->flags & HCD_MEMORY) ? "IO mem" : "IO base", (uint64_t)hcd->resource_addr_start);
    } else {
        hcd->irq = 0;

        if (hcd->resource_addr_start) {
            vmm_printf(
                "%s: %s 0x%08lx\n", hcd->dev->name, (hcd->driver->flags & HCD_MEMORY) ? "IO mem" : "IO base", (uint64_t)hcd->resource_addr_start);
        }
    }

    return VMM_OK;
}

/**
 * @brief 向 USB 核心注册根 hub
 *
 * @details 先把根 hub 设备状态置为 USB_STATE_ADDRESS，再在 usb_hcd_list_lock
 *      下广播 USB_DEVICE_ADD 事件；随后在 hcd_root_hub_lock 下置位
 *      rh_registered 标志。若此时控制器已被标记死亡，则调用 usb_hcd_died()
 *      就地清理。
 *
 * @param[in,out] hcd 已完成初始化的主机控制器，其 root_hub 必须已分配。
 *
 * @return 恒为 VMM_OK（清理失败也不上报）。
 *
 * @note 本函数并不调用 usb_new_device()，也不为根 hub 创建设备模型节点，
 *      与 Linux 同名函数的行为不同。
 */
static int register_root_hub(struct usb_hcd *hcd)
{
    struct usb_device *rhdev = hcd->root_hub;

    usb_set_device_state(rhdev, USB_STATE_ADDRESS);

    vmm_mutex_lock(&usb_hcd_list_lock);

    usb_notify_add_device(rhdev);

    vmm_spin_lock_irq(&hcd_root_hub_lock);
    hcd->rh_registered = 1;
    vmm_spin_unlock_irq(&hcd_root_hub_lock);

    /* Did the HC die before the root hub was registered? */
    if (HCD_DEAD(hcd)) {
        usb_hcd_died(hcd); /* This time clean up */
    }

    vmm_mutex_unlock(&usb_hcd_list_lock);

    return VMM_OK;
}

/**
 * @brief 启动主机控制器并注册其根 hub
 *
 * @details 先检查 usb_hcd_list 中是否已有同名 bus_name（重复则返回
 *      VMM_ERR_EXIST），然后分配 bus_num、把 hcd 加入全局链表；置硬件可访问
 *      标志，分配根 hub 设备并按 hcd->speed 设置根 hub 速度；置
 *      RH_RUNNING，调用驱动的 reset（一次性初始化）、按需注册中断、把状态置
 *      为 RUNNING 并调用驱动的 start，最后设置根 hub 的 bus_mA 并
 *      register_root_hub()。任一步失败都跳转到对应错误标签，撤销中断并递减
 *      根 hub 引用。
 *
 * @param[in,out] hcd 由 usb_create_hcd() 创建的控制器。
 * @param[in] irqnum 中断号，0 表示不注册中断。
 * @param[in] irqflags 中断标志，透传给 usb_hcd_request_irqs()。
 *
 * @return VMM_OK 表示控制器已启动且根 hub 注册完成；否则返回失败步骤的错误码。
 *
 * @note 属代码现状，本批仅登记不改：失败路径没有把 hcd 从 usb_hcd_list 摘除，
 *      也没有回收已分配的 bus_num 或递减 usb_hcd_count，后续同名控制器会一直
 *      收到 VMM_ERR_EXIST。
 */

int usb_add_hcd(struct usb_hcd *hcd, uint32_t irqnum, uint64_t irqflags)
{
    int                retval;
    double_list_t     *l;
    struct usb_hcd    *thcd;
    struct usb_device *rhdev;

    vmm_printf("%s: %s\n", hcd->dev->name, hcd->product_desc);

    vmm_mutex_lock(&usb_hcd_list_lock);
    list_for_each(l, &usb_hcd_list)
    {
        thcd = list_entry(l, struct usb_hcd, head);

        if (strcmp(hcd->bus_name, thcd->bus_name) == 0) {
            vmm_printf("%s: bus_name=%s alread registered\n", hcd->dev->name, hcd->bus_name);
            vmm_mutex_unlock(&usb_hcd_list_lock);
            return VMM_ERR_EXIST;
        }
    }
    hcd->bus_num = usb_hcd_count;
    usb_hcd_count++;
    list_add_tail(&hcd->head, &usb_hcd_list);
    vmm_mutex_unlock(&usb_hcd_list_lock);

    set_bit(HCD_FLAG_HW_ACCESSIBLE, &hcd->flags);

    if ((rhdev = usb_alloc_device(NULL, hcd, 0)) == NULL) {
        vmm_printf("%s: unable to allocate root hub\n", hcd->dev->name);
        retval = VMM_ERR_NOMEM;
        goto err_allocate_root_hub;
    }

    hcd->root_hub = rhdev;

    switch (hcd->speed) {
        case HCD_USB11:
            rhdev->speed = USB_SPEED_FULL;
            break;

        case HCD_USB2:
            rhdev->speed = USB_SPEED_HIGH;
            break;

        case HCD_USB3:
            rhdev->speed = USB_SPEED_SUPER;
            break;

        default:
            retval = VMM_ERR_INVALID;
            goto err_set_rh_speed;
    }

    /* HCD_FLAG_RH_RUNNING doesn't matter until the root hub is
     * registered.  But since the controller can die at any time,
     * let's initialize the flag before touching the hardware.
     */
    set_bit(HCD_FLAG_RH_RUNNING, &hcd->flags);

    /* "reset" is misnamed; its role is now one-time init. the controller
     * should already have been reset (and boot firmware kicked off etc).
     */
    if (hcd->driver->reset && (retval = hcd->driver->reset(hcd)) < 0) {
        vmm_printf("%s: can't setup\n", hcd->dev->name);
        goto err_hcd_driver_setup;
    }

    hcd->rh_pollable = 1;

    /* Enable irqs just before we start the controller */
    if (irqnum) {
        retval = usb_hcd_request_irqs(hcd, irqnum, irqflags);

        if (retval) {
            goto err_request_irq;
        }
    }

    /* Mark HCD as running */
    hcd->state = HC_STATE_RUNNING;
    retval     = hcd->driver->start(hcd);

    if (retval < 0) {
        vmm_printf("%s: startup error %d\n", hcd->dev->name, retval);
        goto err_hcd_driver_start;
    }

    /* Starting here, usbcore will pay attention to this root hub */
    rhdev->bus_mA = min(500u, hcd->power_budget);

    if ((retval = register_root_hub(hcd)) != 0) {
        goto err_register_root_hub;
    }

    vmm_printf("%s: Root Hub Device %s\n", hcd->dev->name, rhdev->dev.name);

    return VMM_OK;

err_register_root_hub:
    hcd->rh_pollable = 0;
    clear_bit(HCD_FLAG_POLL_RH, &hcd->flags);
    hcd->driver->stop(hcd);
    hcd->state = HC_STATE_HALT;
    clear_bit(HCD_FLAG_POLL_RH, &hcd->flags);
err_hcd_driver_start:

    if (hcd->irq > 0) {
        vmm_host_irq_unregister(irqnum, hcd);
    }

err_request_irq:
err_hcd_driver_setup:
err_set_rh_speed:
    usb_dref_device(hcd->root_hub);
err_allocate_root_hub:
    return retval;
}

VMM_ERR_XPORT_SYMBOL(usb_add_hcd);

/**
 * @brief 处理主机控制器异常死亡
 *
 * @details 在 hcd_root_hub_lock 下清除 RH_RUNNING 并置位 DEAD 标志；若根 hub
 *      已注册，则停止轮询、把根 hub 状态置为 NOTATTACHED、广播
 *      USB_DEVICE_REMOVE，并清空 root_hub 指针与 rh_registered 标志。
 *
 * @param[in,out] hcd 已失效的主机控制器。
 *
 * @note 本函数只清指针，不释放根 hub 设备本身，其内存依赖设备模型在 remove
 *      通知后回收。
 */

void usb_hcd_died(struct usb_hcd *hcd)
{
    irq_flags_t flags;

    vmm_printf("%s: HCD died; cleaning up\n", hcd->dev->name);

    vmm_spin_lock_irq_save(&hcd_root_hub_lock, flags);
    clear_bit(HCD_FLAG_RH_RUNNING, &hcd->flags);
    set_bit(HCD_FLAG_DEAD, &hcd->flags);

    if (hcd->rh_registered) {
        clear_bit(HCD_FLAG_POLL_RH, &hcd->flags);

        /* make hubd clean up old urbs and devices */
        usb_set_device_state(hcd->root_hub, USB_STATE_NOTATTACHED);
        usb_notify_remove_device(hcd->root_hub);
        hcd->root_hub      = NULL;
        hcd->rh_registered = 0;
    }

    vmm_spin_unlock_irq_restore(&hcd_root_hub_lock, flags);
    /* Make sure that the other roothub is also deallocated. */
}

VMM_ERR_XPORT_SYMBOL(usb_hcd_died);

/**
 * @brief 停止主机控制器并注销其根 hub
 *
 * @details 清除 RH_RUNNING；若控制器仍在运行则状态转为 QUIESCING；在
 *      hcd_root_hub_lock 下清除 rh_registered。随后在 usb_hcd_list_lock 下广播
 *      根 hub 的 USB_DEVICE_REMOVE 并清空 root_hub。停止轮询后调用驱动的
 *      stop，把状态置为 HC_STATE_HALT，最后在全局链表中摘除 hcd 并递减
 *      usb_hcd_count 以回收 bus_num。
 *
 * @param[in,out] hcd 要移除的主机控制器，调用前其 root_hub 应有效。
 */

void usb_remove_hcd(struct usb_hcd *hcd)
{
    struct usb_device *rhdev = hcd->root_hub;

    vmm_printf("%s: HCD remove, state %x\n", hcd->dev->name, hcd->state);

    clear_bit(HCD_FLAG_RH_RUNNING, &hcd->flags);

    if (HC_IS_RUNNING(hcd->state)) {
        hcd->state = HC_STATE_QUIESCING;
    }

    vmm_spin_lock_irq(&hcd_root_hub_lock);
    hcd->rh_registered = 0;
    vmm_spin_unlock_irq(&hcd_root_hub_lock);

    vmm_mutex_lock(&usb_hcd_list_lock);
    usb_notify_remove_device(rhdev);
    hcd->root_hub = NULL;
    vmm_mutex_unlock(&usb_hcd_list_lock);

    hcd->rh_pollable = 0;
    clear_bit(HCD_FLAG_POLL_RH, &hcd->flags);

    hcd->driver->stop(hcd);
    hcd->state = HC_STATE_HALT;

    /* In case the HCD restarted the timer, stop it again. */
    clear_bit(HCD_FLAG_POLL_RH, &hcd->flags);

    vmm_mutex_lock(&usb_hcd_list_lock);
    list_del(&hcd->head);
    usb_hcd_count--;
    vmm_mutex_unlock(&usb_hcd_list_lock);
}

VMM_ERR_XPORT_SYMBOL(usb_remove_hcd);

/**
 * @brief 增加主机控制器引用计数
 *
 * @details 原子加一，用于 usb_alloc_device() 等处在设备生命周期内固定 hcd；
 *      每次调用须配对一次 usb_dref_hcd()。
 *
 * @param[in,out] hcd 目标主机控制器，不能为 NULL。
 */

void usb_ref_hcd(struct usb_hcd *hcd)
{
    arch_atomic_add(&hcd->refcnt, 1);
}

VMM_ERR_XPORT_SYMBOL(usb_ref_hcd);

/**
 * @brief 减少主机控制器引用计数并在归零时释放
 *
 * @details 原子减一，仅当计数降为 0 时用 vmm_free() 归还 hcd 及其内嵌的驱动
 *      私有区；不做驱动层资源回收，调用者须先完成 stop 等清理。
 *
 * @param[in,out] hcd 目标主机控制器，不能为 NULL。
 */

void usb_dref_hcd(struct usb_hcd *hcd)
{
    if (arch_atomic_sub_return(&hcd->refcnt, 1)) {
        return;
    }

    vmm_free(hcd);
}

VMM_ERR_XPORT_SYMBOL(usb_dref_hcd);

/**
 * @brief 关闭主机控制器（用于系统关机路径）
 *
 * @details 若驱动实现了 shutdown 回调则调用之，由驱动把控制器置于安全状态；
 *      未实现时不做任何事。
 *
 * @param[in,out] hcd 目标主机控制器。
 */

void usb_hcd_shutdown(struct usb_hcd *hcd)
{
    if (hcd->driver->shutdown) {
        hcd->driver->shutdown(hcd);
    }
}

VMM_ERR_XPORT_SYMBOL(usb_hcd_shutdown);

/**
 * @brief 主机控制器子系统初始化
 *
 * @details 当前实现无事可做（全局链表与锁均为静态初始化），直接返回成功，
 *      为将来扩展预留入口。
 *
 * @return 恒为 VMM_OK。
 */

int __init usb_hcd_init(void)
{
    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










void __exit usb_hcd_exit(void) {}
