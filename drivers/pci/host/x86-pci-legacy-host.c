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
 * @file x86-legacy-controller.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief Wrapper for doing x86 legacy init for enumeration.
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

/** @brief x86传统PCI控制器模块描述 */
#define MODULE_DESC      "x86 Legacy PCI Controller"
/** @brief 模块作者 */
#define MODULE_AUTHOR    "Himanshu Chauhan"
/** @brief 模块许可证 */
#define MODULE_LICENSE   "GPL"
/** @brief 模块优先级，使用PCI主机控制器优先级 */
#define MODULE_IPRIORITY (PCI_HOST_CONTROLLER_IPRIORITY)
/** @brief 模块初始化函数 */
#define MODULE_INIT      x86_legacy_init
/** @brief 模块退出函数 */
#define MODULE_EXIT      x86_legacy_exit

/** @brief 架构相关PCI初始化函数（外部声明） */
extern void pci_arch_init(void);
/** @brief PCI子系统初始化函数（外部声明） */
extern void pci_subsys_init(void);

/**
 * @brief x86传统PCI控制器探测函数
 * @param dev 设备指针
 * @return VMM_OK 成功
 *
 * 初始化PCI子系统并完成传统PCI总线的枚举。
 */
static int x86_legacy_probe(vmm_device_t *dev)
{
    pci_subsys_init();

    return VMM_OK;
}

/** @brief x86传统PCI控制器设备树匹配表 */
static struct vmm_device_tree_nodeid x86_legacy_pci_controller_devid_table[] = {
    {.type = "pci", .compatible = "x86-legacy"},
    {/* end of list */},
};

/** @brief x86传统PCI主机控制器驱动实例 */
static vmm_driver_t x86_pci_legacy_driver = {
    .name        = "x86_pci_legacy_host",
    .match_table = x86_legacy_pci_controller_devid_table,
    .probe       = x86_legacy_probe,
};

/**
 * @brief x86传统PCI控制器模块初始化
 * @return VMM_OK 成功，其他值表示失败
 *
 * 执行架构级PCI初始化并注册x86传统PCI驱动。
 */
static int __init x86_legacy_init(void)
{
    pci_arch_init();

    return vmm_device_driver_register_driver(&x86_pci_legacy_driver);
}

/**
 * @brief x86传统PCI控制器模块退出
 *
 * 注销x86传统PCI驱动。
 */
static void __exit x86_legacy_exit(void)
{
    vmm_device_driver_unregister_driver(&x86_pci_legacy_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
