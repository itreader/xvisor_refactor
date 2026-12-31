/**
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file piix3_ide.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief PIIX3 IDE Suport
 */

#include <asm/io.h>
#include <drv/ide/ata.h>
#include <drv/ide/ide.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_delay.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>
#include <vmm_timer.h>

#define MODULE_DESC      "PIIX3 IDE"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      piix3_ide_init
#define MODULE_EXIT      piix3_ide_exit

struct piix3_ide_device {
    uint8_t bus;
    uint8_t device;
    uint8_t function;
};

struct piix3_ide_device piix3_ide_devices[2] = {
    /* QEMU PIIX3 */
    {.bus = 0, .device = 1, .function = 1},
    /* vmplayer PIIX3 */
    {.bus = 0, .device = 7, .function = 1}
};

#define TO_BDF(__b, __d, __f) ((__b << 16) | (__d << 11) | (__f << 8))

#define PIIX3_BDF(__dev)      (TO_BDF(__dev.bus, __dev.device, __dev.function))

/**
 * @brief PIIX3 IDE 控制器探测与初始化
 *
 * @details 依次检查两套已知 PCI 位置（QEMU 的 00:01.1 与 VMware 的
 *          00:07.1）：经 0xCF8/0xCFC 读取偏移 0x08 的类代码寄存器，高 16
 *          位不为 0xFFFF 即认为控制器存在。命中后分配
 *          ide_host_controller，填入传统 IDE 端口（0x1F0/0x3F6、
 *          0x170/0x376），调用 ide_initialize() 探测通道与驱动器，再把存在
 *          的驱动器逐个交给 ide_add_drive() 注册到块层，并在日志中打印型号
 *          与容量。函数只初始化第一个命中的控制器。
 *
 * @param[in] dev 匹配到的设备实例，会记录到各驱动器的 dev 字段
 *
 * @return VMM_OK 表示找到并初始化成功；VMM_ERR_FAIL 表示未找到控制器或
 *         添加驱动器失败；VMM_ERR_NOMEM 表示控制器内存分配失败；
 *         VMM_ERR_NODEV 表示 ide_initialize() 失败
 *
 * @note ide_add_drive() 失败时直接返回，已分配的 controller 未释放，属
 *       代码现状，本批仅登记不改。
 */

static int piix3_ide_probe(vmm_device_t *dev)
{
    struct ide_host_controller *controller;
    struct ide_drive           *drive;
    int                         i, j;
    volatile int                config_val;

    for (j = 0; j < array_size(piix3_ide_devices); j++) {
        /* send the parameters */
        outl((1 << 31) | PIIX3_BDF(piix3_ide_devices[j]) | 8, 0xCF8);
        config_val = inl(0xCFC);

        /* If device exists class won't be 0xFFFF */
        if ((config_val >> 16) != 0xFFFF) {
            vmm_printf("PIIX3: Found PIIX3 IDE Controller.\n");
            controller = vmm_zalloc(sizeof(struct ide_host_controller));

            if (controller == NULL) {
                vmm_printf("ERROR: Failed to allocate host "
                           "controller instance.\n");
                return VMM_ERR_NOMEM;
            }

            controller->bar0 = 0x1f0;
            controller->bar1 = 0x3f6;
            controller->bar2 = 0x170;
            controller->bar3 = 0x376;

            if (ide_initialize(controller) != VMM_OK) {
                vmm_free(controller);
                vmm_printf("ERROR: Failed to initialize IDE "
                           "controller.\n");
                return VMM_ERR_NODEV;
            }

            /* Print Summary: */
            for (i = 0; i < MAX_IDE_DRIVES; i++) {
                if (!controller->ide_drives[i].present) {
                    continue;
                }

                drive      = &controller->ide_drives[i];

                drive->dev = dev;

                vmm_printf(
                    " Found %s Drive %dMB - [%s %s] %s\n", (const char *[]){"ATA", "ATAPI"}[drive->type], drive->size / 1024 / 2,
                    (const char *[]){"Primary", "Secondary"}[drive->channel->id],
                    /* Same as above, using the drive */
                    (const char *[]){"Master", "Slave"}[drive->drive], drive->model);

                if (ide_add_drive(drive) != VMM_OK) {
                    vmm_printf("ERROR: Failed to add drive to block layer.\n");
                    return VMM_ERR_FAIL;
                }
            }

            return VMM_OK;
        }
    }

    return VMM_ERR_FAIL;
}

static struct vmm_device_tree_nodeid piix3_ide_devid_table[] = {
    {.compatible = "piix3_ide"},
    {/* end of list */},
};

static vmm_driver_t piix3_ide_driver = {
    .name        = "piix3_ide",
    .match_table = piix3_ide_devid_table,
    .probe       = piix3_ide_probe,
};

/**
 * @brief PIIX3 IDE 驱动模块初始化
 *
 * @details 向设备驱动框架注册 piix3_ide_driver，匹配 "piix3_ide" 节点。
 *
 * @return VMM_OK 表示注册成功；否则为驱动框架返回的错误码
 */

static int __init piix3_ide_init(void)
{
    return vmm_device_driver_register_driver(&piix3_ide_driver);
}

/**
 * @brief PIIX3 IDE 驱动模块卸载
 *
 * @details 从设备驱动框架注销 piix3_ide_driver。
 */

static void piix3_ide_exit(void)
{
    vmm_device_driver_unregister_driver(&piix3_ide_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
