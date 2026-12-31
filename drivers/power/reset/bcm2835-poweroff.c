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
 * @file bcm2835-poweroff.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief BCM2835 power-off & reboot driver
 */

#include <vmm_compiler.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_main.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "BCM2835 Power-off/Reboot Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      bcm2835_poweroff_init
#define MODULE_EXIT      bcm2835_poweroff_exit

static virtual_addr_t pm_base_va;

#define PM_RSTC                  ((void *)pm_base_va + 0x1c)
#define PM_RSTS                  ((void *)pm_base_va + 0x20)
#define PM_WDOG                  ((void *)pm_base_va + 0x24)

#define PM_WDOG_RESET            0000000000
#define PM_PASSWORD              0x5a000000
#define PM_WDOG_TIME_SET         0x000fffff
#define PM_RSTC_WRCFG_CLR        0xffffffcf
#define PM_RSTC_WRCFG_SET        0x00000030
#define PM_RSTC_WRCFG_FULL_RESET 0x00000020
#define PM_RSTC_RESET            0x00000102

#define PM_RSTS_HADPOR_SET       0x00001000
#define PM_RSTS_HADSRH_SET       0x00000400
#define PM_RSTS_HADSRF_SET       0x00000200
#define PM_RSTS_HADSRQ_SET       0x00000100
#define PM_RSTS_HADWRH_SET       0x00000040
#define PM_RSTS_HADWRF_SET       0x00000020
#define PM_RSTS_HADWRQ_SET       0x00000010
#define PM_RSTS_HADDRH_SET       0x00000004
#define PM_RSTS_HADDRF_SET       0x00000002
#define PM_RSTS_HADDRQ_SET       0x00000001

/**
 * @brief 通过 BCM2835 看门狗触发整芯片复位
 *
 * @details 以 PM_PASSWORD 作为写保护口令，向看门狗装载寄存器写入超时值
 *          10（看门狗时钟为定时器时钟的 1/16），再向复位控制寄存器写入
 *          全复位配置，硬件在超时后复位芯片。函数只发起复位，不等待其生效。
 *
 * @return 恒为 VMM_OK
 *
 * @note 代码先读 PM_RSTC 保存到 pm_rstc，随后用 PM_PASSWORD 覆盖该变量，
 *       读到的寄存器值实际被丢弃，清写配置位是在口令值上进行的，属代码
 *       现状，本批仅登记不改。
 */

static int bcm2835_pm_reset(void)
{
    uint32_t pm_rstc, pm_wdog;
    uint32_t timeout = 10;

    /* Setup watchdog for reset */
    pm_rstc          = vmm_readl(PM_RSTC);

    /* watchdog timer = timer clock / 16;
     * need password (31:16) + value (11:0)
     */
    pm_wdog          = PM_PASSWORD;
    pm_wdog |= (timeout & PM_WDOG_TIME_SET);
    pm_rstc = PM_PASSWORD;
    pm_rstc |= (pm_rstc & PM_RSTC_WRCFG_CLR);
    pm_rstc |= PM_RSTC_WRCFG_FULL_RESET;

    vmm_writel(pm_wdog, PM_WDOG);
    vmm_writel(pm_rstc, PM_RSTC);

    return VMM_OK;
}

/**
 * @brief 通过 BCM2835 看门狗执行关机
 *
 * @details 先向复位状态寄存器写入硬复位标志（HADWRH），使 bootcode.bin
 *          在复位后不再重启，然后复用 bcm2835_pm_reset() 触发看门狗复位，
 *          从而使板子停留在关机状态。
 *
 * @return 恒为 VMM_OK（透传 bcm2835_pm_reset() 的返回值）
 *
 * @note 与 bcm2835_pm_reset() 相同，读出的 PM_RSTS 值被 PM_PASSWORD 覆盖，
 *       原有状态位未被保留，属代码现状，本批仅登记不改。
 */

static int bcm2835_pm_poweroff(void)
{
    /* we set the watchdog hard reset bit here to distinguish this reset
     * from the normal (full) reset. bootcode.bin will not reboot after
     * a hard reset
     */
    uint32_t pm_rsts = vmm_readl(PM_RSTS);

    pm_rsts          = PM_PASSWORD;
    pm_rsts |= (pm_rsts & PM_RSTC_WRCFG_CLR);
    pm_rsts |= PM_RSTS_HADWRH_SET;

    vmm_writel(pm_rsts, PM_RSTS);

    return bcm2835_pm_reset();
}

/**
 * @brief BCM2835 关机/复位驱动探测
 *
 * @details 先用 pm_base_va 非零判断是否已经探测过，重复探测返回
 *          VMM_ERR_EXIST；随后映射第 0 个寄存器区间，并把
 *          bcm2835_pm_reset() 与 bcm2835_pm_poweroff() 分别注册为系统复位
 *          与关机回调。
 *
 * @param[in] dev 匹配到的设备实例，用于获取寄存器资源
 *
 * @return VMM_OK 表示注册成功；VMM_ERR_EXIST 表示已探测过；否则为 regmap
 *         返回的错误码
 */

static int __init bcm2835_poweroff_driver_probe(vmm_device_t *dev)
{
    int rc;

    /* Check if we already probed this driver */
    if (pm_base_va) {
        vmm_printf("%s: already probed\n", __func__);
        return VMM_ERR_EXIST;
    }

    /* Map registers */
    rc = vmm_device_tree_regmap(dev->of_node, &pm_base_va, 0);

    if (rc) {
        return rc;
    }

    /* Register reset & shutdown callbacks */
    vmm_register_system_reset(bcm2835_pm_reset);
    vmm_register_system_shutdown(bcm2835_pm_poweroff);

    return VMM_OK;
}

/**
 * @brief BCM2835 关机/复位驱动移除
 *
 * @details 解除寄存器映射并把 pm_base_va 清零；复位/关机回调未反注册，而
 *          回调内的寄存器地址是运行时由 pm_base_va 拼出的，移除后触发复位
 *          或关机会访问基址 0 附近的物理地址。
 *
 * @param[in] dev 待移除的设备实例
 *
 * @return VMM_OK 表示解除映射成功；否则为 regunmap 返回的错误码
 *
 * @note 回调未反注册且回调不校验基址有效属代码现状，本批仅登记不改。
 */

static int __exit bcm2835_poweroff_driver_remove(vmm_device_t *dev)
{
    int rc;

    /* Unmap registers */
    rc = vmm_device_tree_regunmap(dev->of_node, pm_base_va, 0);

    if (rc) {
        return rc;
    }

    /* Clear the base va */
    pm_base_va = 0;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid bcm2835_poweroff_devid_table[] = {
    {.compatible = "brcm,bcm2835-poweroff"},
    {/* end of list */},
};

static vmm_driver_t bcm2835_poweroff_driver = {
    .name        = "bcm2835-poweroff",
    .match_table = bcm2835_poweroff_devid_table,
    .probe       = bcm2835_poweroff_driver_probe,
    .remove      = bcm2835_poweroff_driver_remove,
};

/**
 * @brief BCM2835 关机/复位驱动模块初始化
 *
 * @details 向设备驱动框架注册 bcm2835_poweroff_driver，匹配
 *          "brcm,bcm2835-poweroff" 节点。
 *
 * @return VMM_OK 表示注册成功；否则为驱动框架返回的错误码
 */

static int __init bcm2835_poweroff_init(void)
{
    return vmm_device_driver_register_driver(&bcm2835_poweroff_driver);
}

/**
 * @brief BCM2835 关机/复位驱动模块卸载
 *
 * @details 从设备驱动框架注销 bcm2835_poweroff_driver。
 */

static void __exit bcm2835_poweroff_exit(void)
{
    vmm_device_driver_unregister_driver(&bcm2835_poweroff_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
