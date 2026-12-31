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
 * @file cmd_virtual_display.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief virtual_display 命令的实现
 *
 * @details 向命令管理器（command manager）注册 `virtual_display` 命令，
 *          提供 `help` 与 `list` 两个子命令；`list` 遍历全局虚拟显示
 *          （virtual display）链表并打印每个实例的名称。
 */

#include <libs/stringlib.h>
#include <vio/vmm_virtual_display.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command virtual_display"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_virtual_display_init
#define MODULE_EXIT      cmd_virtual_display_exit

/**
 * @brief 向终端打印 `virtual_display` 命令的用法说明。
 *
 * @param[in] cdev 接收用法文本的虚拟字符设备（输出终端）
 */
static void cmd_virtual_display_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   virtual_display help\n");
    vmm_cdev_printf(cdev, "   virtual_display list\n");
}

/**
 * @brief 虚拟显示遍历回调：打印单个虚拟显示实例的名称。
 *
 * @details 列宽 `%-39s` 与 cmd_virtual_display_list() 表头的 "Name" 列一致。
 *
 * @param[in]  vdis 当前被遍历到的虚拟显示实例
 * @param[in]  data 遍历私有数据，实际类型为 `vmm_char_device_t *`，即输出终端
 *
 * @return 恒为 VMM_OK，使遍历继续处理链表中的后续实例
 */
static int cmd_virtual_display_list_iter(struct vmm_virtual_display *vdis, void *data)
{
    vmm_char_device_t *cdev = data;

    vmm_cdev_printf(cdev, " %-39s\n", vdis->name);

    return VMM_OK;
}

/**
 * @brief 打印已注册虚拟显示实例的列表（分隔线 + Name 表头 + 每实例一行）。
 *
 * @details 通过 vmm_virtual_display_iterate() 从链表头部（`start` 为 NULL）
 *          遍历全部实例，输出在持有全局虚拟显示链表锁期间进行；迭代返回值
 *          未被检查，因此遍历出错时不会向调用者报告。
 *
 * @param[in] cdev 接收列表文本的虚拟字符设备（输出终端）
 */
static void cmd_virtual_display_list(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-39s\n", "Name");
    vmm_cdev_printf(cdev, "----------------------------------------\n");
    vmm_virtual_display_iterate(NULL, cdev, cmd_virtual_display_list_iter);
    vmm_cdev_printf(cdev, "----------------------------------------\n");
}

/**
 * @brief `virtual_display` 命令入口：分发 help 与 list 子命令。
 *
 * @details 只接受恰好两个 token 的命令行；其它 token 个数或未知子命令统一
 *          打印用法并失败（与 cmd_char_device_exec() 不同，这里不存在
 *          `argc` 大于等于 3 时静默返回成功的分支）。
 *
 * @param[in] cdev 接收输出的虚拟字符设备（输出终端）
 * @param[in] argc 命令行 token 数（argv[0] 为 "virtual_display"）
 * @param[in] argv 命令行 token 数组
 *
 * @return help/list 执行完成返回 VMM_OK；其它情况返回 VMM_ERR_FAIL
 */
static int cmd_virtual_display_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_virtual_display_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_virtual_display_list(cdev);
            return VMM_OK;
        }
    }

    cmd_virtual_display_usage(cdev);
    return VMM_ERR_FAIL;
}

static vmm_command_t cmd_virtual_display = {
    .name  = "virtual_display",
    .desc  = "virtual display commands",
    .usage = cmd_virtual_display_usage,
    .exec  = cmd_virtual_display_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 `virtual_display` 命令。
 *
 * @return vmm_command_manager_register_cmd() 的结果（成功为 VMM_OK；
 *         已存在同名命令时为 VMM_ERR_INVALID）
 */
static int __init cmd_virtual_display_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_virtual_display);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_virtual_display_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_virtual_display);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
