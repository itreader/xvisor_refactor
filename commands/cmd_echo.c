/**
 * Copyright (c) 2015 Himanshu Chauhan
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
 * @file cmd_echo.c
 * @author Himanshu Chauhan <hchauhan@xvisor-x86.org>
 * @brief echo 命令的实现
 * @details 向命令栈（command stack）注册 `echo` 命令，将命令行参数原样
 *          打印到终端；带 `-e` 参数时不追加换行符。
 */

#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_version.h>

#define MODULE_DESC      "Command echo"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_echo_init
#define MODULE_EXIT      cmd_echo_exit

/**
 * @brief 向终端打印 echo 命令的用法说明。
 * @param[in] cdev 接收用法文本的虚拟字符设备（输出终端）
 */
static void cmd_echo_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage: ");
    vmm_cdev_printf(cdev, "   echo <message>\n");
}

/**
 * @brief 处理 `echo <message>`：把 argv[1..argc-1] 各 token 以空格连接打印。
 * @details 若 argv[1] 恰为 "-e"，则结尾不打印换行符（但 "-e" 本身仍会被
 *          原样打印，见 @note）；仅有命令名 "echo" 而无任何参数时打印用法。
 * @param[in] cdev 接收回显文本的虚拟字符设备
 * @param[in] argc 命令行 token 数（argv[0] 为 "echo"）
 * @param[in] argv 命令行 token 数组
 * @return 参数不足（argc < 2）返回 VMM_ERR_FAIL；否则打印后返回 VMM_OK
 * @note 实现只检查 argv[1] 是否为 "-e"，且输出循环从 i=1 开始并未跳过
 *       该开关，故 "-e" 会连同消息一起被回显。
 */
static int cmd_echo_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    int print_new_line = 1;
    int i;

    if (argc < 2) {
        cmd_echo_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (!strcmp(argv[1], "-e")) {
        print_new_line = 0;
    }

    for (i = 1; i < argc; i++) {
        vmm_cdev_printf(cdev, "%s ", argv[i]);
    }

    if (print_new_line) {
        vmm_cdev_printf(cdev, "\n");
    }

    return VMM_OK;
}

static vmm_command_t cmd_echo = {
    .name  = "echo",
    .desc  = "Echo given message on standard output",
    .usage = cmd_echo_usage,
    .exec  = cmd_echo_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 cmd_echo。
 * @return vmm_command_manager_register_cmd() 的结果（成功为 VMM_OK）
 */
static int __init cmd_echo_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_echo);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_echo_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_echo);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
