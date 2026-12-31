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
 * @file driver.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Implementation of usb driver APIs
 */

#include <drv/usb.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>

/**
 * @brief 在驱动动态 ID 表中查找匹配项
 *
 * @details 持有 drv->dynids.lock 遍历动态 ID 链表，对每项调用
 *      usb_match_one_id()；命中即解锁并返回该 ID 的地址，未命中返回 NULL。
 *
 * @param[in] intf 待匹配的接口。
 * @param[in] drv 目标 USB 驱动。
 *
 * @return 指向链表中匹配 ID 的指针；无匹配时为 NULL。
 *
 * @note 此处用 vmm_spin_lock() 加锁，而增删动态 ID 的路径使用
 *      vmm_spin_lock_irq_save()；若在中断上下文触发匹配，存在死锁风险。
 */

static const struct usb_device_id *usb_match_dynamic_id(struct usb_interface *intf, struct usb_driver *drv)
{
    struct usb_dynid *dynid;

    vmm_spin_lock(&drv->dynids.lock);
    list_for_each_entry(dynid, &drv->dynids.list, node)
    {
        if (usb_match_one_id(intf, &dynid->id)) {
            vmm_spin_unlock(&drv->dynids.lock);
            return &dynid->id;
        }
    }
    vmm_spin_unlock(&drv->dynids.lock);

    return NULL;
}

/**
 * @brief 按设备级字段匹配一条 usb_device_id
 *
 * @details 仅检查 match_flags 中置位的字段：idVendor、idProduct、bcdDevice
 *      的下限与上限、bDeviceClass、bDeviceSubClass、bDeviceProtocol。描述符中
 *      的 16 位字段先由小端转成 CPU 序再比较。
 *
 * @param[in] dev 待匹配的 USB 设备。
 * @param[in] id 匹配记录。
 *
 * @return 1 表示设备级字段全部匹配；0 表示不匹配。
 */
static int usb_match_device(struct usb_device *dev, const struct usb_device_id *id)
{
    if ((id->match_flags & USB_DEVICE_ID_MATCH_VENDOR) && id->idVendor != vmm_le16_to_cpu(dev->descriptor.idVendor)) {
        return 0;
    }

    if ((id->match_flags & USB_DEVICE_ID_MATCH_PRODUCT) && id->idProduct != vmm_le16_to_cpu(dev->descriptor.idProduct)) {
        return 0;
    }

    /* No need to test id->bcdDevice_lo != 0, since 0 is never
       greater than any unsigned number. */
    if ((id->match_flags & USB_DEVICE_ID_MATCH_DEVICE_LO) && (id->bcdDevice_lo > vmm_le16_to_cpu(dev->descriptor.bcdDevice))) {
        return 0;
    }

    if ((id->match_flags & USB_DEVICE_ID_MATCH_DEVICE_HI) && (id->bcdDevice_hi < vmm_le16_to_cpu(dev->descriptor.bcdDevice))) {
        return 0;
    }

    if ((id->match_flags & USB_DEVICE_ID_MATCH_DEVICE_CLASS) && (id->bDeviceClass != dev->descriptor.bDeviceClass)) {
        return 0;
    }

    if ((id->match_flags & USB_DEVICE_ID_MATCH_DEVICE_SUBCLASS) && (id->bDeviceSubClass != dev->descriptor.bDeviceSubClass)) {
        return 0;
    }

    if ((id->match_flags & USB_DEVICE_ID_MATCH_DEVICE_PROTOCOL) && (id->bDeviceProtocol != dev->descriptor.bDeviceProtocol)) {
        return 0;
    }

    return 1;
}

/**
 * @brief 按接口级字段匹配一条 usb_device_id
 *
 * @details 若设备类为 USB_CLASS_VENDOR_SPEC 且匹配记录未指定厂商 ID，则只要
 *      记录涉及接口类/子类/协议/接口号就判定不匹配，避免误绑厂商自定义设备。
 *      否则按 match_flags 逐项比较 bInterfaceClass、bInterfaceSubClass、
 *      bInterfaceProtocol、bInterfaceNumber。
 *
 * @param[in] dev 接口所属设备，用于判断设备类。
 * @param[in] intf 待匹配的接口。
 * @param[in] id 匹配记录。
 *
 * @return 1 表示接口级字段全部匹配；0 表示不匹配。
 */
static int usb_match_one_id_intf(struct usb_device *dev, struct usb_interface *intf, const struct usb_device_id *id)
{
    /* The interface class, subclass, protocol and number should never be
     * checked for a match if the device class is Vendor Specific,
     * unless the match record specifies the Vendor ID. */
    if (dev->descriptor.bDeviceClass == USB_CLASS_VENDOR_SPEC && !(id->match_flags & USB_DEVICE_ID_MATCH_VENDOR) &&
        (id->match_flags &
         (USB_DEVICE_ID_MATCH_INT_CLASS | USB_DEVICE_ID_MATCH_INT_SUBCLASS | USB_DEVICE_ID_MATCH_INT_PROTOCOL | USB_DEVICE_ID_MATCH_INT_NUMBER))) {
        return 0;
    }

    if ((id->match_flags & USB_DEVICE_ID_MATCH_INT_CLASS) && (id->bInterfaceClass != intf->desc.bInterfaceClass)) {
        return 0;
    }

    if ((id->match_flags & USB_DEVICE_ID_MATCH_INT_SUBCLASS) && (id->bInterfaceSubClass != intf->desc.bInterfaceSubClass)) {
        return 0;
    }

    if ((id->match_flags & USB_DEVICE_ID_MATCH_INT_PROTOCOL) && (id->bInterfaceProtocol != intf->desc.bInterfaceProtocol)) {
        return 0;
    }

    if ((id->match_flags & USB_DEVICE_ID_MATCH_INT_NUMBER) && (id->bInterfaceNumber != intf->desc.bInterfaceNumber)) {
        return 0;
    }

    return 1;
}

/**
 * @brief 判断一条 usb_device_id 是否匹配给定接口
 *
 * @details 先做空指针防护，然后要求设备级与接口级匹配同时成立；任一级失败即
 *      返回 FALSE。
 *
 * @param[in] intf 待匹配接口。
 * @param[in] id 匹配记录。
 *
 * @return TRUE 表示匹配；intf 或 id 为 NULL、或任一级字段不匹配时返回 FALSE。
 */

bool usb_match_one_id(struct usb_interface *intf, const struct usb_device_id *id)
{
    struct usb_device *dev;

    if (id == NULL || intf == NULL) {
        return FALSE;
    }

    dev = interface_to_usbdev(intf);

    if (!usb_match_device(dev, id)) {
        return FALSE;
    }

    return usb_match_one_id_intf(dev, intf, id);
}

VMM_ERR_XPORT_SYMBOL(usb_match_one_id);

/**
 * @brief 在静态 ID 表中查找匹配接口的条目
 *
 * @details 从 id 指向的表头开始逐项调用 usb_match_one_id()，直到遇到
 *      idVendor、idProduct、bDeviceClass、bInterfaceClass、driver_info 全为 0
 *      的终止项为止。
 *
 * @param[in] intf 待匹配接口。
 * @param[in] id ID 表首地址。
 *
 * @return 指向首个匹配表项的指针；无匹配或参数为 NULL 时返回 NULL。
 */

const struct usb_device_id *usb_match_id(struct usb_interface *intf, const struct usb_device_id *id)
{
    if (id == NULL || intf == NULL) {
        return NULL;
    }

    for (; id->idVendor || id->idProduct || id->bDeviceClass || id->bInterfaceClass || id->driver_info; id++) {
        if (usb_match_one_id(intf, id)) {
            return id;
        }
    }

    return NULL;
}

VMM_ERR_XPORT_SYMBOL(usb_match_id);

/**
 * @brief 依次用静态 ID 表与动态 ID 表匹配接口
 *
 * @details 先查 drv->id_table，未命中再查 drv->dynids 链表，两者都未命中才
 *      判定不匹配。
 *
 * @param[in] intf 待匹配接口。
 * @param[in] drv 目标 USB 驱动。
 *
 * @return 命中的 ID 指针；drv 或 intf 为 NULL、以及两张表都未命中时返回 NULL。
 */

const struct usb_device_id *usb_match_interface(struct usb_interface *intf, struct usb_driver *drv)
{
    const struct usb_device_id *id;

    if (drv == NULL || intf == NULL) {
        return NULL;
    }

    id = usb_match_id(intf, drv->id_table);

    if (id) {
        return id;
    }

    id = usb_match_dynamic_id(intf, drv);

    if (id) {
        return id;
    }

    return NULL;
}

VMM_ERR_XPORT_SYMBOL(usb_match_interface);

/**
 * @brief 向驱动动态添加一条 USB 设备匹配 ID
 *
 * @details 分配 usb_dynid，按厂商/产品号填好 id 并置
 *      USB_DEVICE_ID_MATCH_DEVICE；bInterfaceClass 非 0 时再附加接口类匹配。
 *      随后在中断安全的自旋锁保护下把节点追加到 driver->dynids 链表，最后调用
 *      vmm_device_driver_attach_driver() 触发一次重新匹配，使新 ID 立即生效。
 *
 * @param[in] driver 目标 USB 驱动，不能为 NULL。
 * @param[in] idVendor 厂商 ID。
 * @param[in] idProduct 产品 ID。
 * @param[in] bInterfaceClass 可选的接口类，0 表示不限制。
 *
 * @return 内存不足返回 VMM_ERR_NOMEM；否则返回重新匹配驱动的结果。
 */

int usb_add_dynid(struct usb_driver *driver, uint32_t idVendor, uint32_t idProduct, uint32_t bInterfaceClass)
{
    irq_flags_t       flags;
    struct usb_dynid *dynid;

    dynid = vmm_zalloc(sizeof(*dynid));

    if (!dynid) {
        return VMM_ERR_NOMEM;
    }

    INIT_LIST_HEAD(&dynid->node);
    dynid->id.idVendor    = idVendor;
    dynid->id.idProduct   = idProduct;
    dynid->id.match_flags = USB_DEVICE_ID_MATCH_DEVICE;

    if (bInterfaceClass) {
        dynid->id.bInterfaceClass = (uint8_t)bInterfaceClass;
        dynid->id.match_flags |= USB_DEVICE_ID_MATCH_INT_CLASS;
    }

    vmm_spin_lock_irq_save(&driver->dynids.lock, flags);
    list_add_tail(&dynid->node, &driver->dynids.list);
    vmm_spin_unlock_irq_restore(&driver->dynids.lock, flags);

    return vmm_device_driver_attach_driver(&driver->drv);
}

VMM_ERR_XPORT_SYMBOL(usb_add_dynid);

/**
 * @brief 从驱动动态 ID 表中删除一条匹配记录
 *
 * @details 在中断安全自旋锁保护下遍历 dynids 链表，删除首个厂商号与产品号都
 *      相同的节点并释放其内存，然后立即跳出循环（同 ID 的其余重复项不会被
 *      删除）。
 *
 * @param[in] driver 目标 USB 驱动。
 * @param[in] idVendor 厂商 ID。
 * @param[in] idProduct 产品 ID。
 *
 * @return 删除成功或未找到均返回 VMM_OK；driver 为 NULL 返回 VMM_ERR_INVALID。
 *
 * @note 删除后不会重新触发设备解绑，已由该动态 ID 绑定的接口仍保持绑定。
 */

int usb_del_dynid(struct usb_driver *driver, uint32_t idVendor, uint32_t idProduct)
{
    irq_flags_t       flags;
    struct usb_dynid *dynid, *n;

    if (!driver) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&driver->dynids.lock, flags);
    list_for_each_entry_safe(dynid, n, &driver->dynids.list, node)
    {
        struct usb_device_id *id = &dynid->id;

        if ((id->idVendor == idVendor) && (id->idProduct == idProduct)) {
            list_del(&dynid->node);
            vmm_free(dynid);
            break;
        }
    }
    vmm_spin_unlock_irq_restore(&driver->dynids.lock, flags);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(usb_del_dynid);

/**
 * @brief 复位设备前调用驱动的 pre_reset 回调
 *
 * @details 参数校验后直接转发给 drv->pre_reset(intf)，让驱动在复位前保存状态
 *      或停止传输。
 *
 * @param[in] intf 目标接口。
 * @param[in] drv 绑定的 USB 驱动。
 *
 * @return pre_reset 回调的返回值；intf 或 drv 为 NULL 返回 VMM_ERR_INVALID。
 *
 * @note 未检查 drv->pre_reset 是否为空，驱动未实现该回调时会发生空指针调用。
 */

int usb_pre_reset_driver(struct usb_interface *intf, struct usb_driver *drv)
{
    if (!intf || !drv) {
        return VMM_ERR_INVALID;
    }

    return drv->pre_reset(intf);
}

VMM_ERR_XPORT_SYMBOL(usb_pre_reset_driver);

/**
 * @brief 复位设备后调用驱动的 post_reset 回调
 *
 * @details 参数校验后直接转发给 drv->post_reset(intf)，让驱动恢复复位前的
 *      状态，与 usb_pre_reset_driver() 成对使用。
 *
 * @param[in] intf 目标接口。
 * @param[in] drv 绑定的 USB 驱动。
 *
 * @return post_reset 回调的返回值；intf 或 drv 为 NULL 返回 VMM_ERR_INVALID。
 *
 * @note 未检查 drv->post_reset 是否为空，驱动未实现该回调时会发生空指针调用。
 */

int usb_post_reset_driver(struct usb_interface *intf, struct usb_driver *drv)
{
    if (!intf || !drv) {
        return VMM_ERR_INVALID;
    }

    return drv->post_reset(intf);
}

VMM_ERR_XPORT_SYMBOL(usb_post_reset_driver);

/**
 * @brief 向 USB 总线注册一个 USB 驱动
 *
 * @details 把 drv->name 复制到通用驱动的 name 字段，设置其总线为
 *      usb_bus_type，初始化动态 ID 链表的锁与链表头，然后调用
 *      vmm_device_driver_register_driver() 完成注册并触发已有接口的匹配。
 *
 * @param[in,out] drv 待注册的 USB 驱动，需已填好 name、id_table 与 probe 等。
 *
 * @return VMM_OK 表示注册成功；drv 为 NULL 返回 VMM_ERR_INVALID；其余为设备
 *      驱动框架的错误码。
 */

int usb_register(struct usb_driver *drv)
{
    if (!drv) {
        return VMM_ERR_INVALID;
    }

    strncpy(drv->drv.name, drv->name, sizeof(drv->drv.name));
    drv->drv.bus = &usb_bus_type;

    INIT_SPIN_LOCK(&drv->dynids.lock);
    INIT_LIST_HEAD(&drv->dynids.list);

    return vmm_device_driver_register_driver(&drv->drv);
}

VMM_ERR_XPORT_SYMBOL(usb_register);

/**
 * @brief 从 USB 总线注销一个 USB 驱动
 *
 * @details 调用 vmm_device_driver_unregister_driver() 解绑并注销驱动；期间会
 *      对已绑定的接口触发 disconnect。drv 为 NULL 时静默返回。
 *
 * @param[in,out] drv 先前由 usb_register() 注册的驱动。
 */

void usb_deregister(struct usb_driver *drv)
{
    if (!drv) {
        return;
    }

    vmm_device_driver_unregister_driver(&drv->drv);
}

VMM_ERR_XPORT_SYMBOL(usb_deregister);

/**
 * @brief USB 总线的设备/驱动匹配回调
 *
 * @details 只对 usb_interface_type 类型的设备参与匹配，其他类型直接返回 0；
 *      接口设备上调用 usb_match_interface()，命中返回 1。
 *
 * @param[in] dev 待匹配的 VMM 设备。
 * @param[in] drv 待匹配的 VMM 驱动。
 *
 * @return 1 表示匹配成功；0 表示不匹配或设备类型不符。
 */

static int usb_bus_match(vmm_device_t *dev, vmm_driver_t *drv)
{
    struct usb_interface *intf;
    struct usb_driver    *udrv;

    if (dev->type != &usb_interface_type) {
        return 0;
    }

    intf = to_usb_interface(dev);
    udrv = to_usb_driver(drv);

    return usb_match_interface(intf, udrv) ? 1 : 0;
}

/**
 * @brief USB 总线的设备探测回调
 *
 * @details 仅处理 usb_interface_type 设备：从 dev->driver 取出 USB 驱动，重新
 *      做一次 ID 匹配以取得 driver_info 所需的 ID，然后调用驱动的 probe；驱动
 *      未实现 probe 时返回 VMM_ERR_NODEV。
 *
 * @param[in] dev 待探测的接口设备。
 *
 * @return VMM_OK 表示探测成功；否则为类型不符、无匹配 ID 或 probe 的错误码。
 */

static int usb_bus_probe(vmm_device_t *dev)
{
    int                         err;
    struct usb_interface       *intf;
    struct usb_driver          *udrv;
    const struct usb_device_id *id;

    if (dev->type != &usb_interface_type) {
        return VMM_ERR_NODEV;
    }

    intf = to_usb_interface(dev);
    udrv = to_usb_driver(dev->driver);

    id   = usb_match_interface(intf, udrv);

    if (!id) {
        return VMM_ERR_NODEV;
    }

    if (udrv->probe) {
        err = udrv->probe(intf, id);
    } else {
        err = VMM_ERR_NODEV;
    }

    return err;
}

/**
 * @brief USB 总线的设备移除回调
 *
 * @details 仅处理 usb_interface_type 设备，取出 USB 驱动并调用其 disconnect
 *      回调释放接口资源；驱动未实现 disconnect 时返回 VMM_ERR_NODEV。
 *
 * @param[in] dev 待移除的接口设备。
 *
 * @return VMM_OK 表示 disconnect 已调用；否则返回 VMM_ERR_NODEV。
 */

static int usb_bus_remove(vmm_device_t *dev)
{
    int                   err;
    struct usb_interface *intf;
    struct usb_driver    *udrv;

    if (dev->type != &usb_interface_type) {
        return VMM_ERR_NODEV;
    }

    intf = to_usb_interface(dev);
    udrv = to_usb_driver(dev->driver);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (udrv->disconnect) {
        udrv->disconnect(intf);
        err = VMM_OK;
    } else {
        err = VMM_ERR_NODEV;
    }

    return err;
}

vmm_bus_t usb_bus_type = {
    .name   = "usb",
    .match  = usb_bus_match,
    .probe  = usb_bus_probe,
    .remove = usb_bus_remove,
};
VMM_ERR_XPORT_SYMBOL(usb_bus_type);
