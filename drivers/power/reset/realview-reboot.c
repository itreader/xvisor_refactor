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
 * @file realview-reboot.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM Realview reboot driver
 */

#include <vmm_compiler.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_main.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#include <linux/realview.h>

#define MODULE_DESC      "ARM Realview Reboot Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      realview_reboot_init
#define MODULE_EXIT      realview_reboot_exit

/**
 * @brief Realview 平台系统复位回调
 *
 * @details 直接转调板级 MFD 提供的 realview_system_reset()，由系统寄存器
 *          完成实际的复位序列；本函数自身不访问任何寄存器。
 *
 * @return VMM_OK 表示复位命令已写入；VMM_ERR_NODEV 表示系统寄存器尚未映射
 */

static int realview_reset(void)
{
    return realview_system_reset();
}

/**
 * @brief Realview reboot 驱动探测
 *
 * @details 仅把 realview_reset() 注册为系统复位回调，不申请内存、不解析
 *          设备树属性，随即返回成功。
 *
 * @param[in] dev 匹配到的设备实例（实现中未使用）
 *
 * @return 恒为 VMM_OK
 */

static int __init realview_reboot_driver_probe(vmm_device_t *dev)
{
    /* Register reset & shutdown callbacks */
    vmm_register_system_reset(realview_reset);

    return VMM_OK;
}

/**
 * @brief Realview reboot 驱动移除
 *
 * @details 空实现。探测阶段注册的复位回调在此处未清除，由于
 *          realview_system_reset() 会校验寄存器基址，移除后触发复位只会
 *          返回 VMM_ERR_NODEV。
 *
 * @param[in] dev 待移除的设备实例（实现中未使用）
 *
 * @return 恒为 VMM_OK
 */

static int __exit realview_reboot_driver_remove(vmm_device_t *dev)
{
    /* Nothing to do here. */
    return VMM_OK;
}

static struct vmm_device_tree_nodeid realview_reboot_devid_table[] = {
    {.compatible = "arm,realview-reboot"},
    {/* end of list */},
};

static vmm_driver_t realview_reboot_driver = {
    .name        = "realview-reboot",
    .match_table = realview_reboot_devid_table,
    .probe       = realview_reboot_driver_probe,
    .remove      = realview_reboot_driver_remove,
};

/**
 * @brief Realview reboot 驱动模块初始化
 *
 * @details 向设备驱动框架注册 realview_reboot_driver，由框架在匹配到
 *          "arm,realview-reboot" 节点时回调 probe。
 *
 * @return VMM_OK 表示注册成功；否则为驱动框架返回的错误码
 */

static int __init realview_reboot_init(void)
{
    return vmm_device_driver_register_driver(&realview_reboot_driver);
}

/**
 * @brief Realview reboot 驱动模块卸载
 *
 * @details 从设备驱动框架注销 realview_reboot_driver。
 */

static void __exit realview_reboot_exit(void)
{
    vmm_device_driver_unregister_driver(&realview_reboot_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
