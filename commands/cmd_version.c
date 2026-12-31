/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file cmd_version.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief version 命令的实现
 *
 * @details 向命令管理器（command manager）注册 `version` 命令，输出虚拟机
 *          管理器的名称与版本信息（有 git 描述串时打印 `VMM_VERSION_GITDESC`，
 *          否则打印主版本号、次版本号、发布号）以及编译日期和时间。
 */

#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_version.h>

#define MODULE_DESC      "Command version"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_version_init
#define MODULE_EXIT      cmd_version_exit

/**
 * @brief 向终端打印 `version` 命令的用法说明。
 *
 * @details 第一条 vmm_cdev_printf() 的文本 `Usage: ` 结尾没有换行符，因此
 *          两行文本实际拼接成一行 `Usage:    version` 输出。
 *
 * @param[in] cdev 接收用法文本的虚拟字符设备（输出终端）
 */
static void cmd_version_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage: ");
    vmm_cdev_printf(cdev, "   version\n");
}

/**
 * @brief `version` 命令入口：打印虚拟机管理器的版本信息。
 *
 * @details 不解析任何参数，无论命令行写法如何都调用 vmm_cdev_print_version()
 *          输出一行版本信息（`VMM_NAME` 加 git 描述串，或主/次/发布版本号，
 *          后附编译日期 `__DATE__` 与时间 `__TIME__`）。
 *
 * @param[in] cdev 接收版本文本的虚拟字符设备（输出终端）
 * @param[in] argc 未使用（不校验参数个数）
 * @param[in] argv 未使用（不解析参数）
 *
 * @return 恒为 VMM_OK
 */
static int cmd_version_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    vmm_cdev_print_version(cdev);
    return VMM_OK;
}

static vmm_command_t cmd_version = {
    .name  = "version",
    .desc  = "show version of hypervisor",
    .usage = cmd_version_usage,
    .exec  = cmd_version_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 `version` 命令。
 *
 * @return vmm_command_manager_register_cmd() 的结果（成功为 VMM_OK；
 *         已存在同名命令时为 VMM_ERR_INVALID）
 */
static int __init cmd_version_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_version);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_version_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_version);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
