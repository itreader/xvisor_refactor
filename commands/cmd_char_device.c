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
 * @file cmd_char_device.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief char_device 命令的实现
 *
 * @details 向命令管理器（command manager）注册 `char_device` 命令，目前只
 *          提供 `help` 与 `list` 两个子命令；`list` 遍历已注册的字符设备，
 *          并借助设备树（device tree）接口打印每个设备所属父设备的节点路径。
 */

#include <libs/stringlib.h>
#include <vmm_char_device.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command char_device"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_char_device_init
#define MODULE_EXIT      cmd_char_device_exit

/**
 * @brief 向终端打印 `char_device` 命令的用法说明。
 *
 * @param[in] cdev 接收用法文本的虚拟字符设备（输出终端）
 */
static void cmd_char_device_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   char_device help\n");
    vmm_cdev_printf(cdev, "   char_device list\n");
}

/**
 * @brief 字符设备遍历回调：打印单个字符设备的名称与其父设备节点路径。
 *
 * @details 路径取自 `cd->dev.parent->of_node`，即该字符设备所绑定设备的父设备
 *          在设备树（device tree）中的节点路径；无父设备或父节点无设备树节点
 *          时路径列输出 `-----`，vmm_device_tree_getpath() 失败时输出
 *          `----- (error <错误码>)`。列宽 `%-24s`/`%-53s` 与
 *          cmd_char_device_list() 的表头保持一致。
 *
 * @param[in]  cd    当前被遍历到的字符设备
 * @param[in]  data  遍历私有数据，实际类型为 `vmm_char_device_t *`，即输出终端
 *
 * @return 恒为 VMM_OK，使遍历继续处理后续设备
 */
static int cmd_char_device_list_iter(vmm_char_device_t *cd, void *data)
{
    int                rc;
    char               path[256];
    vmm_char_device_t *cdev = data;

    if (cd->dev.parent && cd->dev.parent->of_node) {
        rc = vmm_device_tree_getpath(path, sizeof(path), cd->dev.parent->of_node);

        if (rc) {
            vmm_snprintf(path, sizeof(path), "----- (error %d)", rc);
        }
    } else {
        strcpy(path, "-----");
    }

    vmm_cdev_printf(cdev, " %-24s %-53s\n", cd->name, path);

    return VMM_OK;
}

/**
 * @brief 打印已注册字符设备列表（表头 + 每行一个设备 + 分隔线）。
 *
 * @details 先输出由两段 40 字符分隔线夹住的表头，再调用
 *          vmm_char_device_iterate() 从链表头部（`start` 为 NULL）遍历全部
 *          字符设备，每个设备由 cmd_char_device_list_iter() 输出一行；
 *          迭代的返回值未被检查，因此遍历失败时不会向调用者报告错误。
 *
 * @param[in] cdev 接收列表文本的虚拟字符设备（输出终端）
 */
static void cmd_char_device_list(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-24s %-53s\n", "Name", "Device Path");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_char_device_iterate(NULL, cdev, cmd_char_device_list_iter);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
}

/**
 * @brief `char_device` 命令入口：分发 help 与 list 子命令。
 *
 * @details 仅识别两个 token 的形式：`char_device help` 打印用法，
 *          `char_device list` 打印设备列表；token 少于 3 个的其它写法
 *          （含裸命令 `char_device` 和未知子命令）打印用法并失败。
 *
 * @param[in] cdev 接收输出的虚拟字符设备（输出终端）
 * @param[in] argc 命令行 token 数（argv[0] 为 "char_device"）
 * @param[in] argv 命令行 token 数组
 *
 * @return 子命令执行成功返回 VMM_OK；参数不足或子命令未知返回 VMM_ERR_FAIL
 *
 * @note 当 `argc` 大于等于 3（例如 `char_device list extra`）时，函数既不
 *       校验 argv[1] 也不做任何处理，直接返回 VMM_OK，多余的参数被静默接受。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_char_device_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_char_device_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_char_device_list(cdev);
            return VMM_OK;
        }
    }

    if (argc < 3) {
        cmd_char_device_usage(cdev);
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

static vmm_command_t cmd_char_device = {
    .name  = "char_device",
    .desc  = "character device commands",
    .usage = cmd_char_device_usage,
    .exec  = cmd_char_device_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 `char_device` 命令。
 *
 * @return vmm_command_manager_register_cmd() 的结果（成功为 VMM_OK；
 *         已存在同名命令时为 VMM_ERR_INVALID）
 */
static int __init cmd_char_device_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_char_device);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_char_device_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_char_device);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
