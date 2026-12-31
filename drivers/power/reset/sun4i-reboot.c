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
 * @file sun4i-reboot.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Allwinner Sun4i reboot driver
 */

#include <vmm_compiler.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_main.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Allwinner Sun4i Reboot Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      sun4i_reboot_init
#define MODULE_EXIT      sun4i_reboot_exit

/* AW watchdog registers offsets */
#define AW_WDT_REG_CTRL  (0x0000)
#define AW_WDT_REG_MODE  (0x0004)

/* AW watchdog modes */
#define WDT_MODE_ENABLE  (1 << 0)
#define WDT_MODE_RESET   (1 << 1)

static virtual_addr_t aw_base = 0;

/**
 * @brief 通过 Allwinner 看门狗强制复位 SoC
 *
 * @details 先向看门狗模式寄存器写 0 关闭看门狗，再写入
 *          WDT_MODE_RESET | WDT_MODE_ENABLE 使其进入复位模式。寄存器基址
 *          由 probe 阶段映射，未映射（aw_base 为 0）时直接失败。函数不写
 *          控制寄存器、也不等待看门狗超时，写入后立即返回，真正的复位由
 *          硬件稍后完成。
 *
 * @return VMM_OK 表示复位已触发；VMM_ERR_FAIL 表示寄存器尚未映射
 */

static int aw_timer_force_reset(void)
{
    uint32_t mode;

    if (!aw_base) {
        return VMM_ERR_FAIL;
    }

    /* Clear & disable watchdog */
    vmm_writel(0, (void *)(aw_base + AW_WDT_REG_MODE));

    /* Force reset by configuring watchdog with minimum interval */
    mode = WDT_MODE_RESET | WDT_MODE_ENABLE;
    vmm_writel(mode, (void *)(aw_base + AW_WDT_REG_MODE));

    /* FIXME: Wait for watchdog to expire ??? */

    return VMM_OK;
}

/**
 * @brief Allwinner Sun4i reboot 驱动探测
 *
 * @details 把设备树第 0 个寄存器区间映射到 aw_base，成功后注册
 *          aw_timer_force_reset() 为系统复位回调。映射失败时 aw_base 保持
 *          为 0 并直接返回错误。
 *
 * @param[in] dev 匹配到的设备实例，用于获取寄存器资源
 *
 * @return VMM_OK 表示映射并注册成功；否则为 regmap 返回的错误码
 */

static int __init sun4i_reboot_driver_probe(vmm_device_t *dev)
{
    int rc;

    /* Map timer registers */
    rc = vmm_device_tree_regmap(dev->of_node, &aw_base, 0);

    if (rc) {
        return rc;
    }

    /* Register reset callbacks */
    vmm_register_system_reset(aw_timer_force_reset);

    return VMM_OK;
}

/**
 * @brief Allwinner Sun4i reboot 驱动移除
 *
 * @details 解除寄存器映射并把 aw_base 清零；已注册的系统复位回调没有
 *          反注册，此后触发复位会因 aw_base 为 0 而返回 VMM_ERR_FAIL。
 *
 * @param[in] dev 待移除的设备实例
 *
 * @return VMM_OK 表示解除映射成功；否则为 regunmap 返回的错误码
 *
 * @note 复位回调未反注册属代码现状，本批仅登记不改。
 */

static int __exit sun4i_reboot_driver_remove(vmm_device_t *dev)
{
    int rc;

    /* Unmap registers */
    rc = vmm_device_tree_regunmap(dev->of_node, aw_base, 0);

    if (rc) {
        return rc;
    }

    /* Clear the base va */
    aw_base = 0;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid sun4i_reboot_devid_table[] = {
    {.compatible = "allwinner,sun4i-reboot"},
    {/* end of list */},
};

static vmm_driver_t sun4i_reboot_driver = {
    .name        = "sun4i-reboot",
    .match_table = sun4i_reboot_devid_table,
    .probe       = sun4i_reboot_driver_probe,
    .remove      = sun4i_reboot_driver_remove,
};

/**
 * @brief Allwinner Sun4i reboot 驱动模块初始化
 *
 * @details 向设备驱动框架注册 sun4i_reboot_driver，匹配
 *          "allwinner,sun4i-reboot" 节点。
 *
 * @return VMM_OK 表示注册成功；否则为驱动框架返回的错误码
 */

static int __init sun4i_reboot_init(void)
{
    return vmm_device_driver_register_driver(&sun4i_reboot_driver);
}

/**
 * @brief Allwinner Sun4i reboot 驱动模块卸载
 *
 * @details 从设备驱动框架注销 sun4i_reboot_driver。
 */

static void __exit sun4i_reboot_exit(void)
{
    vmm_device_driver_unregister_driver(&sun4i_reboot_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
