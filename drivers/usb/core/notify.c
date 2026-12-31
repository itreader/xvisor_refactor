/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file notify.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Implementation of usb notify APIs
 */

#include <drv/usb.h>
#include <vmm_error.h>
#include <vmm_modules.h>

static BLOCKING_NOTIFIER_CHAIN(usb_notifier_list);

/**
 * @brief 注册 USB 事件通知回调
 *
 * @details 把调用者提供的通知块挂到内部静态阻塞通知链 usb_notifier_list 上，
 *      之后 USB 设备/主机控制器的增删都会回调该通知块。注册在阻塞通知链上，
 *      回调可能在进程上下文睡眠。
 *
 * @param[in] nb 调用者分配并初始化的通知块，其回调参数为 struct usb_device *
 *      或 struct usb_hcd *，事件号见 USB_DEVICE_ADD 等宏。
 *
 * @note 底层 vmm_blocking_notifier_register() 的返回值被丢弃，注册失败不会
 *      通知调用者。
 */

void usb_register_notify(vmm_notifier_block_t *nb)
{
    vmm_blocking_notifier_register(&usb_notifier_list, nb);
}

VMM_ERR_XPORT_SYMBOL(usb_register_notify);

/**
 * @brief 注销 USB 事件通知回调
 *
 * @details 把通知块从 usb_notifier_list 上摘除，必须与 usb_register_notify()
 *      成对调用。返回后不再有新的回调进入，但正在执行的回调不会被等待。
 *
 * @param[in] nb 先前传给 usb_register_notify() 的同一通知块。
 */

void usb_unregister_notify(vmm_notifier_block_t *nb)
{
    vmm_blocking_notifier_unregister(&usb_notifier_list, nb);
}

VMM_ERR_XPORT_SYMBOL(usb_unregister_notify);

/**
 * @brief 广播“USB 设备已添加”事件
 *
 * @details 以 USB_DEVICE_ADD 事件号在 usb_notifier_list 上同步调用所有通知块。
 *      非根 hub 由 hub 驱动在枚举完成、设备及其接口都注册到设备模型之后调用；
 *      根 hub 则由 hcd.c 的 register_root_hub() 在注册时调用。
 *
 * @param[in] udev 新添加的 USB 设备。
 */

void usb_notify_add_device(struct usb_device *udev)
{
    vmm_blocking_notifier_call(&usb_notifier_list, USB_DEVICE_ADD, udev);
}

VMM_ERR_XPORT_SYMBOL(usb_notify_add_device);

/**
 * @brief 广播“USB 设备已移除”事件
 *
 * @details 以 USB_DEVICE_REMOVE 事件号在所有已注册通知块上同步回调，通常在
 *      设备从设备模型注销之前调用，通知块可据此释放与该设备相关的资源。
 *      由 hub 断开流程对非根 hub 触发，usb_hcd_died() 与 usb_remove_hcd()
 *      移除根 hub 时也会触发。
 *
 * @param[in] udev 即将移除的 USB 设备。
 */

void usb_notify_remove_device(struct usb_device *udev)
{
    vmm_blocking_notifier_call(&usb_notifier_list, USB_DEVICE_REMOVE, udev);
}

VMM_ERR_XPORT_SYMBOL(usb_notify_remove_device);

/**
 * @brief 广播“主机控制器已添加”事件
 *
 * @details 以 USB_HCD_ADD 事件号同步通知所有通知块，供外部模块感知主机控制器
 *      上线。当前代码树内没有调用者，usb_add_hcd() 也不触发该事件。
 *
 * @param[in] hcd 新添加的 USB 主机控制器。
 *
 * @note 属代码现状，本批仅登记不改：该通知在整棵代码树中从未被发出，订阅
 *      USB_HCD_ADD 的模块永远收不到事件。
 */

void usb_notify_add_hcd(struct usb_hcd *hcd)
{
    vmm_blocking_notifier_call(&usb_notifier_list, USB_HCD_ADD, hcd);
}

VMM_ERR_XPORT_SYMBOL(usb_notify_add_hcd);

/**
 * @brief 广播“主机控制器已移除”事件
 *
 * @details 以 USB_HCD_REMOVE 事件号同步通知所有通知块，供外部模块感知主机
 *      控制器下线。当前代码树内没有调用者，usb_remove_hcd() 也不触发该事件。
 *
 * @param[in] hcd 即将移除的 USB 主机控制器。
 *
 * @note 属代码现状，本批仅登记不改：该通知在整棵代码树中从未被发出，订阅
 *      USB_HCD_REMOVE 的模块永远收不到事件。
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void usb_notify_remove_hcd(struct usb_hcd *hcd)
{
    vmm_blocking_notifier_call(&usb_notifier_list, USB_HCD_REMOVE, hcd);
}

VMM_ERR_XPORT_SYMBOL(usb_notify_remove_hcd);
