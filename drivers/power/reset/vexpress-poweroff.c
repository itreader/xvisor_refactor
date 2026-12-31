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
 * @file vexpress-poweroff.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM Versatile Express power-off/reboot driver
 */

#include <vmm_compiler.h>
#include <vmm_delay.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_main.h>
#include <vmm_modules.h>
#include <vmm_platform.h>
#include <vmm_stdio.h>

#include <linux/vexpress.h>

#define MODULE_DESC      "ARM Versatile Express Power-off/Reboot Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      vexpress_poweroff_init
#define MODULE_EXIT      vexpress_poweroff_exit

enum vexpress_reset_func {
    FUNC_RESET,
    FUNC_SHUTDOWN,
    FUNC_REBOOT
};

static struct vexpress_config_func *reboot_func;
static struct vexpress_config_func *shutdown_func;

/**
 * @brief Versatile Express 系统复位回调
 *
 * @details 若探测阶段已取得复位配置接口，则向其写入 0 触发板级复位，随后
 *          延时 1 秒等待复位生效；未取得接口时不执行任何动作。
 *
 * @return VMM_OK 表示写配置接口成功；VMM_ERR_FAIL 表示接口不存在或写入失败
 */

static int vexpress_reset(void)
{
    int err = VMM_ERR_FAIL;

    if (reboot_func) {
        err = vexpress_config_write(reboot_func, 0, 0);
        vmm_mdelay(1000);
    }

    return err;
}

/**
 * @brief Versatile Express 系统关机回调
 *
 * @details 若探测阶段已取得关机配置接口，则向其写入 0 触发板级关机，随后
 *          延时 1 秒等待关机生效；未取得接口时不执行任何动作。
 *
 * @return VMM_OK 表示写配置接口成功；VMM_ERR_FAIL 表示接口不存在或写入失败
 */

static int vexpress_shutdown(void)
{
    int err = VMM_ERR_FAIL;

    if (shutdown_func) {
        err = vexpress_config_write(shutdown_func, 0, 0);
        vmm_mdelay(1000);
    }

    return err;
}

/**
 * @brief Versatile Express 关机/复位驱动探测
 *
 * @details 从匹配的 nodeid 的 data 字段取出功能类型：关机类型取得关机配置
 *          接口并注册关机回调；复位与重启类型取得复位配置接口并注册复位
 *          回调。两台机器的配置接口分别保存在 shutdown_func 与 reboot_func
 *          两个全局变量中。
 *
 * @param[in] dev 匹配到的设备实例，用于按节点获取配置接口
 *
 * @return VMM_OK 表示注册成功；VMM_ERR_NODEV 表示节点未匹配或配置接口获取
 *         失败
 */

static int __init vexpress_poweroff_driver_probe(vmm_device_t *dev)
{
    enum vexpress_reset_func             func;
    const struct vmm_device_tree_nodeid *devid;

    devid = vmm_platform_match_nodeid(dev);

    if (!devid) {
        return VMM_ERR_NODEV;
    }

    func = (enum vexpress_reset_func)devid->data;

    switch (func) {
        case FUNC_SHUTDOWN:
            shutdown_func = vexpress_config_func_get_by_node(dev->of_node);

            if (!shutdown_func) {
                return VMM_ERR_NODEV;
            }

            vmm_register_system_shutdown(vexpress_shutdown);
            break;

        case FUNC_RESET:
        case FUNC_REBOOT:
            reboot_func = vexpress_config_func_get_by_node(dev->of_node);

            if (!reboot_func) {
                return VMM_ERR_NODEV;
            }

            vmm_register_system_reset(vexpress_reset);
            break;
        default:
            break;
    };

    return VMM_OK;
}

/**
 * @brief Versatile Express 关机/复位驱动移除
 *
 * @details 空实现：不释放配置接口，也不反注册已注册的复位/关机回调。
 *
 * @param[in] dev 待移除的设备实例（实现中未使用）
 *
 * @return 恒为 VMM_OK
 */

static int __exit vexpress_poweroff_driver_remove(vmm_device_t *dev)
{
    /* Nothing to do here. */
    return VMM_OK;
}

static struct vmm_device_tree_nodeid vexpress_poweroff_devid_table[] = {
    {.compatible = "arm,vexpress-reset", .data = (void *)FUNC_RESET},
    {.compatible = "arm,vexpress-reboot", .data = (void *)FUNC_REBOOT},
    {.compatible = "arm,vexpress-shutdown", .data = (void *)FUNC_SHUTDOWN},
    {/* end of list */},
};

static vmm_driver_t vexpress_poweroff_driver = {
    .name        = "vexpress-poweroff",
    .match_table = vexpress_poweroff_devid_table,
    .probe       = vexpress_poweroff_driver_probe,
    .remove      = vexpress_poweroff_driver_remove,
};

/**
 * @brief Versatile Express 关机/复位驱动模块初始化
 *
 * @details 向设备驱动框架注册 vexpress_poweroff_driver。
 *
 * @return VMM_OK 表示注册成功；否则为驱动框架返回的错误码
 */

static int __init vexpress_poweroff_init(void)
{
    return vmm_device_driver_register_driver(&vexpress_poweroff_driver);
}

/**
 * @brief Versatile Express 关机/复位驱动模块卸载
 *
 * @details 从设备驱动框架注销 vexpress_poweroff_driver。
 */

static void __exit vexpress_poweroff_exit(void)
{
    vmm_device_driver_unregister_driver(&vexpress_poweroff_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
