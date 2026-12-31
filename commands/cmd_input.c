/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file cmd_input.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief input 命令的实现
 *
 * @details 向命令管理器注册 `input` 命令，用于查看输入子系统当前状态：
 *          `input devices` 列出 input 类中注册的所有输入设备，
 *          `input handlers` 列出所有输入事件处理器，`input help` 打印用法。
 *          本命令只读取并打印信息，不改变任何设备或处理器状态。
 *          仅在 `CONFIG_INPUT` 打开时才参与构建。
 */

#include <drv/input.h>
#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** @name 模块元信息
 * @{
 */
#define MODULE_DESC      "Command input" /**< 模块描述 */
#define MODULE_AUTHOR    "Anup Patel"    /**< 模块作者 */
#define MODULE_LICENSE   "GPL"           /**< 模块许可证 */
#define MODULE_IPRIORITY 0               /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_input_init  /**< 模块入口函数 */
#define MODULE_EXIT      cmd_input_exit  /**< 模块退出函数 */
/** @} */

/**
 * @brief          打印 input 命令的用法
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 *
 * @details 列出 `help`、`devices`、`handlers` 三个子命令。该函数同时充当
 *          vmm_command_t 的 `usage` 回调，并被 cmd_input_exec() 在参数不合法时调用。
 */
static void cmd_input_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   input help\n");
    vmm_cdev_printf(cdev, "   input devices\n");
    vmm_cdev_printf(cdev, "   input handlers\n");
}

/**
 * @brief          打印单个输入设备信息的遍历回调
 *
 * @param[in]      idev 待打印的输入设备（由 input 核心的遍历器传入）
 * @param[in]      data 遍历上下文，实际是按 `vmm_char_device_t *` 使用的输出终端
 *
 * @return         恒返回 VMM_OK，使遍历继续访问后续设备
 *
 * @details 先由 `idev->id` 的 bustype/vendor/product/version（均为 `uint16_t`）
 *          拼出 `0x%02x:0x%02x:0x%02x:0x%04x` 形式的标识串（最长 21 字符，
 *          27 字节缓冲足够），再按 “物理路径 名称 标识” 三列输出一行。
 *
 * @note 未对 `idev` 判空；遍历器给出的设备私有数据在正常注册路径下必然有效，
 *       因此这里直接解引用。本批为纯注释批次，未修改该代码。
 */
static int cmd_input_deviceices_iter(input_device_t *idev, void *data)
{
    char               id[27];
    vmm_char_device_t *cdev = data;

    vmm_snprintf(id, sizeof(id), "0x%02x:0x%02x:0x%02x:0x%04x", idev->id.bustype, idev->id.vendor, idev->id.product, idev->id.version);
    vmm_cdev_printf(cdev, " %-18s %-32s %-27s\n", idev->phys, idev->name, id);

    return VMM_OK;
}

/**
 * @brief          执行 `input devices` 子命令，列出全部输入设备
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 *
 * @details 先打印分隔线与表头（Phys / Name / Bus:Vendor:Product:Version），
 *          再以 `start = NULL`、`data = cdev` 调用 input_iterate_device() 遍历
 *          input 类设备链（持类锁，从头开始逐个调用回调），最后补一行分隔线。
 *          设备数量为 0 时只输出表头与分隔线。
 */
static void cmd_input_deviceices(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-18s %-32s %-27s\n", "Phys", "Name", "Bus:Vendor:Product:Version");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    input_iterate_device(NULL, cdev, cmd_input_deviceices_iter);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
}

/**
 * @brief          执行 `input handlers` 子命令，列出全部输入事件处理器
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 *
 * @details 先打印表头（Num / Name），再用 input_count_handler() 取处理器总数，
 *          按下标 0..count-1 逐个调用 input_get_handler() 取得 `struct input_handler *`
 *          并输出其 `name`。两次调用各自加自旋锁访问处理器链表，接口本身以
 *          `uint32_t` 返回数量、以 `int` 下标查询。
 *
 * @note `count` 与 `num` 是 `int`，而 input_count_handler() 返回 `uint32_t`；
 *       另外循环内未对 input_get_handler() 的返回值判空，若在取数量与按下标取项之间
 *       有处理器被注销，将解引用空指针。本批为纯注释批次，未修改该代码。
 */
static void cmd_input_handlers(vmm_char_device_t *cdev)
{
    int                   num, count; /**< num：当前下标；count：处理器总数 */
    struct input_handler *ihnd;       /**< 当前下标对应的处理器 */

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-10s %-67s\n", "Num", "Name");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    count = input_count_handler();

    for (num = 0; num < count; num++) {
        ihnd = input_get_handler(num);
        vmm_cdev_printf(cdev, " %-10d %-67s\n", num, ihnd->name);
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
}

/**
 * @brief          `input` 命令的入口分发
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 参数个数，`argv[0]` 为命令名 `input`；只接受恰好 2 个参数
 * @param[in]      argv 参数数组，`argv[1]` 为子命令名（`help`、`devices`、`handlers`）
 *
 * @return         子命令执行成功返回 VMM_OK；参数个数不为 2 或子命令未知时
 *                 打印用法并返回 VMM_ERR_FAIL
 *
 * @details 三个子命令都不带数值参数，因此无需 atoi() 之类的解析。
 *          返回 VMM_ERR_FAIL 时，命令管理器还会额外打印一行
 *          “Error: command input failed (code -1)”。
 */
static int cmd_input_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_input_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "devices") == 0) {
            cmd_input_deviceices(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "handlers") == 0) {
            cmd_input_handlers(cdev);
            return VMM_OK;
        }
    }

    cmd_input_usage(cdev);
    return VMM_ERR_FAIL;
}

/**
 * @brief input 命令的注册描述表
 *
 * @details `name` 为命令名 `input`，`desc` 为 `help` 列表中的说明，
 *          `usage`/`exec` 指向本文件的用法输出与分发入口；
 *          `head` 链表节点由命令管理器注册时初始化。
 */
static vmm_command_t cmd_input = {
    .name  = "input",
    .desc  = "input device commands",
    .usage = cmd_input_usage,
    .exec  = cmd_input_exec,
};

/**
 * @brief          模块初始化：把 input 命令注册进命令管理器
 *
 * @return         透传 vmm_command_manager_register_cmd() 的返回值：
 *                 VMM_OK 表示成功，VMM_ERR_INVALID 表示同名命令已存在
 */
static int __init cmd_input_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_input);
}

/**
 * @brief          模块退出：从命令管理器注销 input 命令
 *
 * @details 注销返回值被忽略，卸载路径上命令必然处于已注册状态。
 */
static void __exit cmd_input_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_input);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
