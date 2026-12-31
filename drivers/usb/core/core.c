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
 * @file core.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief main source file for USB core framework
 */

#include <drv/usb.h>
#include <drv/usb/hcd.h>
#include <vmm_error.h>
#include <vmm_modules.h>

#define MODULE_NAME      usb_core
#define MODULE_DESC      "USB Core Framework"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY USB_CORE_IPRIORITY
#define MODULE_INIT      usb_core_init
#define MODULE_EXIT      usb_core_exit

extern int  usb_hub_init(void);
extern void usb_hub_exit(void);

/**
 * @brief USB 核心框架的模块初始化入口
 *
 * @details 按固定顺序注册三层核心设施：先把 usb_bus_type 注册到 VMM 设备驱动
 *      框架，再初始化主机控制器子系统 usb_hcd_init()，最后初始化 hub 子系统
 *      usb_hub_init()。任一调用返回非零即立刻以该错误码返回，不再继续后续步骤。
 *
 * @return VMM_OK 表示三层设施全部初始化成功；否则返回首个失败步骤的错误码。
 *
 * @note 属代码现状，本批仅登记不改：usb_hcd_init() 或 usb_hub_init() 失败时
 *      没有回滚已注册的 usb_bus_type（后者也没有回滚 usb_hcd_init()），模块
 *      加载失败后总线仍会残留注册状态。
 */

static int __init usb_core_init(void)
{
    int rc;

    rc = vmm_device_driver_register_bus(&usb_bus_type);

    if (rc) {
        return rc;
    }

    rc = usb_hcd_init();

    if (rc) {
        return rc;
    }

    rc = usb_hub_init();

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief USB 核心框架的模块卸载入口
 *
 * @details 按初始化顺序的逆序释放资源：先 usb_hub_exit() 退出 hub 子系统，
 *      再 usb_hcd_exit() 退出主机控制器子系统，最后从 VMM 设备驱动框架注销
 *      usb_bus_type。各步骤均为无返回值接口，失败无法感知。
 */

static void __exit usb_core_exit(void)
{
    usb_hub_exit();

    usb_hcd_exit();

    vmm_device_driver_unregister_bus(&usb_bus_type);
}

VMM_DECLARE_MODULE2(MODULE_NAME, MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
