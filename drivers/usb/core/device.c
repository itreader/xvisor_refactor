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
 * @file device.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Implementation of usb device APIs
 */

#include <drv/usb.h>
#include <drv/usb/hcd.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_timer.h>

/* Protect struct usb_device->state and ->children members */
static DEFINE_SPINLOCK(device_state_lock);

/**
 * @brief 读取 USB 设备的当前连接状态
 *
 * @details 在 device_state_lock 保护下读取 udev->state，保证读到的状态不会被
 *      usb_set_device_state() 并发修改，返回前已释放锁。
 *
 * @param[in] udev 目标 USB 设备，不能为 NULL。
 *
 * @return 设备的枚举状态（USB_STATE_NOTATTACHED 等）。
 */

enum usb_device_state usb_get_device_state(struct usb_device *udev)
{
    irq_flags_t           flags;
    enum usb_device_state ret;

    vmm_spin_lock_irq_save(&device_state_lock, flags);
    ret = udev->state;
    vmm_spin_unlock_irq_restore(&device_state_lock, flags);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(usb_get_device_state);

/**
 * @brief 递归地把设备及其所有子设备标记为未连接
 *
 * @details 先持有 udev->children_lock 遍历全部 maxchild 个端口，对每个非空子
 *      设备释放锁后递归处理（避免持锁递归），随后重新加锁继续。子设备处理完
 *      后，若本设备正处于挂起态，则把挂起期间累计的 active_duration 扣回，最后
 *      把状态置为 USB_STATE_NOTATTACHED。调用者必须已持有 device_state_lock。
 *
 * @param[in,out] udev 起始设备，其整棵子树都会被标记。
 */

static void recursively_mark_NOTATTACHED(struct usb_device *udev)
{
    int         i;
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&udev->children_lock, flags);

    for (i = 0; i < udev->maxchild; ++i) {
        if (!udev->children[i]) {
            continue;
        }

        vmm_spin_unlock_irq_restore(&udev->children_lock, flags);
        recursively_mark_NOTATTACHED(udev->children[i]);
        vmm_spin_lock_irq_save(&udev->children_lock, flags);
    }

    vmm_spin_unlock_irq_restore(&udev->children_lock, flags);

    if (udev->state == USB_STATE_SUSPENDED) {
        udev->active_duration -= vmm_timer_timestamp();
    }

    udev->state = USB_STATE_NOTATTACHED;
}

/**
 * @brief 更新 USB 设备状态并维护挂起时长统计
 *
 * @details 在 device_state_lock 保护下分三种情况：设备已处于 NOTATTACHED 时
 *      忽略任何更新（已断开的设备不能复活）；新状态不是 NOTATTACHED 时，若
 *      在挂起与唤醒之间切换则相应用 vmm_timer_timestamp() 累加/扣减
 *      active_duration，然后写入新状态；新状态是 NOTATTACHED 时改为调用
 *      recursively_mark_NOTATTACHED()，把整棵子树一并标记。
 *
 * @param[in,out] udev 目标设备。
 * @param[in] new_state 期望的新状态。
 */

void usb_set_device_state(struct usb_device *udev, enum usb_device_state new_state)
{
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&device_state_lock, flags);

    if (udev->state == USB_STATE_NOTATTACHED) {
        ; /* do nothing */
    } else if (new_state != USB_STATE_NOTATTACHED) {
        if (udev->state == USB_STATE_SUSPENDED && new_state != USB_STATE_SUSPENDED) {
            udev->active_duration -= vmm_timer_timestamp();
        } else if (new_state == USB_STATE_SUSPENDED && udev->state != USB_STATE_SUSPENDED) {
            udev->active_duration += vmm_timer_timestamp();
        }

        udev->state = new_state;
    } else {
        recursively_mark_NOTATTACHED(udev);
    }

    vmm_spin_unlock_irq_restore(&device_state_lock, flags);
}

VMM_ERR_XPORT_SYMBOL(usb_set_device_state);

/**
 * @brief usb_device 设备类型的 release 回调
 *
 * @details 在设备模型引用计数归零时释放 USB 设备：先在 devicemap_lock 下清除
 *      HCD 设备号位图中的对应位；若有父设备，再在 parent->children_lock 下把
 *      父设备 children[portnum] 槽位置空；随后对非根 hub 调用 HCD 的
 *      free_dev() 释放控制器侧资源，usb_dref_hcd() 递减 HCD 引用计数，最后
 *      把设备内存归还 VMM 堆。
 *
 * @param[in] ddev 内嵌于 struct usb_device 的通用设备对象。
 */

static void usb_release_device(vmm_device_t *ddev)
{
    irq_flags_t        flags;
    struct usb_device *dev    = to_usb_device(ddev);
    struct usb_device *parent = (ddev->parent) ? to_usb_device(ddev->parent) : NULL;

    /* Update HCD device number bitmap */
    vmm_spin_lock_irq_save(&dev->hcd->devicemap_lock, flags);
    __clear_bit(dev->devnum - 1, dev->hcd->devicemap);
    vmm_spin_unlock_irq_restore(&dev->hcd->devicemap_lock, flags);

    /* Update parent device */
    if (parent) {
        vmm_spin_lock_irq_save(&parent->children_lock, flags);
        parent->children[dev->portnum] = NULL;
        vmm_spin_unlock_irq_restore(&parent->children_lock, flags);
    }

    /* Root hubs aren't true devices, so free HCD resources */
    if (dev->hcd->driver->free_dev && parent) {
        dev->hcd->driver->free_dev(dev->hcd, dev);
    }

    /* Destroy HCD this will reduce HCD referenece count */
    usb_dref_hcd(dev->hcd);

    /* Release memory of the usb device */
    vmm_free(dev);
}

/**
 * @brief usb_interface 设备类型的 release 回调
 *
 * @details 接口设备没有独立分配的资源，其生命周期完全依附于父 USB 设备，
 *      由父设备释放时一并回收，因此这里刻意什么都不做。
 *
 * @param[in] ddev 内嵌于 struct usb_interface 的通用设备对象，未使用。
 */

static void usb_release_interface(vmm_device_t *ddev)
{
    /* Nothing to do here because usb interface device will
     * be released automatically when parent usb device is
     * released.
     */
}

struct vmm_device_type usb_device_type = {
    .name    = "usb_device",
    .release = usb_release_device,
};
VMM_ERR_XPORT_SYMBOL(usb_device_type);

struct vmm_device_type usb_interface_type = {
    .name    = "usb_interface",
    .release = usb_release_interface,
};
VMM_ERR_XPORT_SYMBOL(usb_interface_type);

/**
 * @brief 分配并初始化一个 USB 设备对象
 *
 * @details 先做冲突检查（端口号必须小于 USB_MAXCHILDREN，且父设备该端口未被
 *      占用），再 vmm_zalloc() 出设备并初始化其设备模型上下文（总线为
 *      usb_bus_type、类型为 usb_device_type、禁用自动 probe），递增 HCD 引用
 *      计数；对非根设备调用 HCD 的 alloc_dev()，失败则回滚。随后把状态置为
 *      NOTATTACHED，根设备 devpath 记为 "0" 且名字为 "usb<总线号>"，子设备按
 *      父 devpath 拼接、按 level 与 port 计算 route 串，并登记到父设备
 *      children[port]。最后在 HCD 设备号位图中分配一个空位，devnum 从 1 开始。
 *
 * @param[in] parent 父 hub 设备；为 NULL 表示创建根 hub 设备。
 * @param[in] hcd 所属主机控制器。
 * @param[in] port 在父 hub 上的端口号（根 hub 调用时忽略）。
 *
 * @return 成功返回初始化好的设备（devnum 非 0）；端口冲突、内存不足、
 *      alloc_dev 失败或设备号耗尽时返回 NULL，已获取的资源均已回滚。
 *
 * @note 属代码现状，本批仅登记不改：设备号耗尽时只 usb_dref_hcd() 并
 *      vmm_free()，没有清除此前写入的 parent->children[port]，父设备中会残留
 *      指向已释放内存的指针。
 */

struct usb_device *usb_alloc_device(struct usb_device *parent, struct usb_hcd *hcd, unsigned port)
{
    int                i;
    irq_flags_t        flags;
    struct usb_device *dev;

    /* Sanity checks */
    if (parent) {
        if (USB_MAXCHILDREN <= port) {
            return NULL;
        }

        vmm_spin_lock_irq_save(&parent->children_lock, flags);

        if (parent->children[port]) {
            vmm_spin_unlock_irq_restore(&parent->children_lock, flags);
            return NULL;
        }

        vmm_spin_unlock_irq_restore(&parent->children_lock, flags);
    }

    /* Alloc new device */
    dev = vmm_zalloc(sizeof(*dev));

    if (!dev) {
        return NULL;
    }

    /* Set parent usb device pointer */
    dev->parent = parent;

    /* Initialize devdrv context */
    vmm_device_driver_initialize_device(&dev->dev);
    dev->dev.autoprobe_disabled = TRUE;
    dev->dev.parent             = (parent) ? &parent->dev : NULL;
    dev->dev.bus                = &usb_bus_type;
    dev->dev.type               = &usb_device_type;

    /* Increment reference count of HCD */
    usb_ref_hcd(hcd);

    /* Root hubs aren't true devices, so don't allocate HCD resources */
    if (hcd->driver->alloc_dev && parent && !hcd->driver->alloc_dev(hcd, dev)) {
        usb_dref_hcd(hcd);
        vmm_free(dev);
        return NULL;
    }

    /* Update device state */
    dev->state = USB_STATE_NOTATTACHED;

    /* Update device name, devpath, route, and level */
    if (unlikely(!parent)) {
        dev->devpath[0] = '0';
        dev->route      = 0;
        dev->level      = 0;
        vmm_snprintf(dev->dev.name, sizeof(dev->dev.name), "usb%d", hcd->bus_num);
    } else {
        if (parent->level == 0) {
            /* Root hub port is not counted in route string
             * because it is always zero.
             */
            vmm_snprintf(dev->devpath, sizeof(dev->devpath), "%d", port);
        } else {
            vmm_snprintf(dev->devpath, sizeof(dev->devpath), "%s.%d", parent->devpath, port);
        }

        /* Route string assumes hubs have less than 16 ports */
        if (port < 15) {
            dev->route = parent->route + (port << (parent->level * 4));
        } else {
            dev->route = parent->route + (15 << (parent->level * 4));
        }

        dev->level = parent->level + 1;
        vmm_snprintf(dev->dev.name, sizeof(dev->dev.name), "usb%d-%s", hcd->bus_num, dev->devpath);
        /* FIXME: hub driver sets up TT records */
        /* Update parent device */
        vmm_spin_lock_irq_save(&parent->children_lock, flags);
        parent->children[port] = dev;
        vmm_spin_unlock_irq_restore(&parent->children_lock, flags);
    }

    /* Update rest of the device fields */
    dev->portnum  = port;
    dev->hcd      = hcd;
    dev->maxchild = 0;
    INIT_SPIN_LOCK(&dev->children_lock);

    for (i = 0; i < USB_MAXCHILDREN; i++) {
        dev->children[i] = NULL;
    }

    /* Assign device number based on HCD device bitmap
     * Note: Device number starts from 1.
     * Note: Device number 0 is default device.
     */
    vmm_spin_lock_irq_save(&hcd->devicemap_lock, flags);
    dev->devnum = 0;

    for (i = 0; i < USB_MAX_DEVICE; i++) {
        if (!test_bit(i, hcd->devicemap)) {
            __set_bit(i, hcd->devicemap);
            dev->devnum = i + 1;
            break;
        }
    }

    i = dev->devnum;
    vmm_spin_unlock_irq_restore(&hcd->devicemap_lock, flags);

    if (i == 0) {
        usb_dref_hcd(hcd);
        vmm_free(dev);
        return NULL;
    }

    return dev;
}

VMM_ERR_XPORT_SYMBOL(usb_alloc_device);

/**
 * @brief 增加 USB 设备引用计数
 *
 * @details 转发给设备模型 vmm_device_driver_ref_device()，用于在异步操作期间
 *      保证设备不被释放；每次调用须配对一次 usb_dref_device()。
 *
 * @param[in,out] dev 目标设备；为 NULL 时静默返回。
 */

void usb_ref_device(struct usb_device *dev)
{
    if (dev) {
        vmm_device_driver_ref_device(&dev->dev);
    }
}

VMM_ERR_XPORT_SYMBOL(usb_ref_device);

/**
 * @brief 减少 USB 设备引用计数
 *
 * @details 转发给设备模型 vmm_device_driver_dref_device()，计数归零时由设备
 *      模型回调 usb_release_device() 真正释放资源。
 *
 * @param[in,out] dev 目标设备；为 NULL 时静默返回。
 */

void usb_dref_device(struct usb_device *dev)
{
    if (dev) {
        vmm_device_driver_dref_device(&dev->dev);
    }
}

VMM_ERR_XPORT_SYMBOL(usb_dref_device);

/**
 * @brief 按端口号查找 hub 下的子设备
 *
 * @details 校验端口号在 1..maxchild 范围内后，在 children_lock 保护下读取
 *      hdev->children[port1 - 1]。
 *
 * @param[in] hdev 父 hub 设备。
 * @param[in] port1 1 起始的端口号。
 *
 * @return 该端口上的子设备；端口非法或端口为空时返回 NULL。
 *
 * @note 属代码现状，本批仅登记不改：usb_alloc_device() 与 hub 驱动都以 port
 *      直接作为下标写入 children[port]，本函数却读取 children[port1 - 1]，
 *      两者错位一格，查到的可能不是对应端口的设备。
 */

struct usb_device *usb_find_child(struct usb_device *hdev, int port1)
{
    irq_flags_t        flags;
    struct usb_device *ret;

    if (!hdev || port1 < 1 || port1 > hdev->maxchild) {
        return NULL;
    }

    vmm_spin_lock_irq_save(&hdev->children_lock, flags);
    ret = hdev->children[port1 - 1];
    vmm_spin_unlock_irq_restore(&hdev->children_lock, flags);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(usb_find_child);

/**
 * @brief 查找设备所连接的高速（USB 2.0）hub 地址与端口
 *
 * @details 从 dev 沿 parent 链向上走，跳过非高速设备，找到第一个高速父设备时
 *      取其 devnum 作 hub 地址、取子设备 portnum 作端口，然后停止。若一路走到
 *      根都没有高速父设备，两个输出均保持 0。
 *
 * @param[in] dev 起始设备。
 * @param[out] hub_addr 输出高速 hub 的设备地址，0 表示未找到。
 * @param[out] hub_port 输出该 hub 上的端口号，0 表示未找到。
 *
 * @return VMM_OK 表示查询完成（未找到 hub 也返回成功）；dev 或任一输出指针为
 *      NULL 时返回 VMM_ERR_INVALID。
 *
 * @note 属代码现状，本批仅登记不改：文件末尾导出的是未定义的符号
 *      usb_get_parent_address_port，而本函数自身未被导出，模块方式编译会失败。
 */

int usb_get_usb2_hub_address_port(struct usb_device *dev, uint8_t *hub_addr, uint8_t *hub_port)
{
    uint8_t haddr = 0, hport = 0;

    if (!dev || !hub_addr || !hub_port) {
        return VMM_ERR_INVALID;
    }

    while (dev->parent != NULL) {
        if (dev->parent->speed != USB_SPEED_HIGH) {
            dev = dev->parent;
        } else {
            haddr = dev->parent->devnum;
            hport = dev->portnum;
            break;
        }
    }

    if (hub_addr) {
        *hub_addr = haddr;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (hub_port) {
        *hub_port = hport;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(usb_get_parent_address_port);
