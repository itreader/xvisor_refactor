/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file cmd_vsdaemon.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief vsdaemon 命令的实现
 *
 * @details 提供 `vsdaemon` 命令行子命令，用于管理虚拟串口（vserial）守护进程：
 * 列出可用传输层（transport）与已创建守护进程、按传输层创建守护进程
 * （management_terminal、char_device、telnet 等）、按名称销毁守护进程。
 * 底层调用 `vsdaemon_*` 库接口（libs/vsdaemon）。
 */

#include <libs/stringlib.h>
#include <libs/vsdaemon.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command vsdaemon"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_vsdaemon_init
#define MODULE_EXIT      cmd_vsdaemon_exit

/**
 * @brief 输出 `vsdaemon` 命令的用法帮助
 *
 * @details 除通用子命令外，还列出三种具体传输层的 `create` 用法及其附加参数：
 * `management_terminal` 无附加参数、`char_device` 需字符设备名、`telnet` 需
 * 端口号。
 *
 * @param[in] cdev 接收帮助文本的输出字符设备（终端）
 */
static void cmd_vsdaemon_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   vsdaemon help\n");
    vmm_cdev_printf(cdev, "   vsdaemon transport_list\n");
    vmm_cdev_printf(cdev, "   vsdaemon list\n");
    vmm_cdev_printf(
        cdev, "   vsdaemon create <transport_name>"
              " <vserial_name> <daemon_name> ...\n");
    vmm_cdev_printf(
        cdev, "      vsdaemon create management_terminal"
              " <vserial_name> <daemon_name>\n");
    vmm_cdev_printf(
        cdev, "      vsdaemon create char_device"
              " <vserial_name> <daemon_name> <char_device_name>\n");
    vmm_cdev_printf(
        cdev, "      vsdaemon create telnet"
              " <vserial_name> <daemon_name> <port_number>\n");
    vmm_cdev_printf(cdev, "   vsdaemon destroy <daemon_name>\n");
}

/**
 * @brief 打印全部已注册传输层（transport）的列表表格
 *
 * @details 以 `vsdaemon_transport_count()` 取数量，按下标逐个调用
 * `vsdaemon_transport_get()` 获取传输层并打印序号与名称；某下标取不到
 * （返回空指针）时跳过该项。
 *
 * @param[in] cdev 接收表格输出的字符设备（终端）
 */
static void cmd_vsdaemon_transport_list(vmm_char_device_t *cdev)
{
    int                        i, count;
    struct vsdaemon_transport *trans;

    vmm_cdev_printf(cdev, "------------------------------\n");
    vmm_cdev_printf(cdev, " %-4s %-24s\n", "#", "Transport Name");
    vmm_cdev_printf(cdev, "------------------------------\n");

    count = vsdaemon_transport_count();

    for (i = 0; i < count; i++) {
        trans = vsdaemon_transport_get(i);

        if (!trans) {
            continue;
        }

        vmm_cdev_printf(cdev, " %-4d %-24s\n", i, trans->name);
    }

    vmm_cdev_printf(cdev, "------------------------------\n");
}

/**
 * @brief 打印全部虚拟串口守护进程的列表表格
 *
 * @details 以 `vsdaemon_count()` 取数量，按下标逐个调用 `vsdaemon_get()`
 * 获取守护进程并打印序号、守护进程名、传输层名和虚拟串口名；某下标取不到
 * （返回空指针）时跳过该项。
 *
 * @param[in] cdev 接收表格输出的字符设备（终端）
 */
static void cmd_vsdaemon_list(vmm_char_device_t *cdev)
{
    int              i, count;
    struct vsdaemon *vsd;

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-4s %-24s %-24s %-24s\n", "#", "Daemon Name", "Transport Name", "Vserial Name");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");

    count = vsdaemon_count();

    for (i = 0; i < count; i++) {
        if (!(vsd = vsdaemon_get(i))) {
            continue;
        }

        vmm_cdev_printf(cdev, " %-4d %-24s %-24s %-24s\n", i, vsd->name, vsd->trans->name, vsd->vser->name);
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
}

/**
 * @brief 创建虚拟串口守护进程
 *
 * @details 透传调用 `vsdaemon_create()`：按传输层名与虚拟串口名查找对象，
 * 校验守护进程名不重复后，将附加参数 `argv` 交给传输层的 `setup` 回调
 * （如 char_device 取字符设备名、telnet 取端口号），再注册虚拟串口接收回调
 * 并启动守护线程执行传输层主循环。
 *
 * @param[in] cdev  接收输出文本的字符设备（终端）
 * @param[in] trans 传输层名称
 * @param[in] vser  虚拟串口（vserial）名称
 * @param[in] name  守护进程名称
 * @param[in] argc  传输层附加参数个数（由 `cmd_vsdaemon_exec` 传入 `argc - 5`）
 * @param[in] argv  传输层附加参数数组（由 `cmd_vsdaemon_exec` 传入 `&argv[5]`）
 * @return 成功返回 VMM_OK；失败透传 `vsdaemon_create()` 的错误码
 *         （如 VMM_ERR_INVALID、VMM_ERR_EXIST、VMM_ERR_NOMEM）并打印错误
 */
static int cmd_vsdaemon_create(vmm_char_device_t *cdev, const char *trans, const char *vser, const char *name, int argc, char **argv)
{
    int ret = VMM_ERR_FAIL;

    if ((ret = vsdaemon_create(trans, vser, name, argc, argv))) {
        vmm_cdev_printf(
            cdev,
            "Error: failed to create "
            "%s vsdaemon for %s\n",
            trans, vser);
    } else {
        vmm_cdev_printf(cdev, "Created vsdaemon %s successfully\n", name);
    }

    return ret;
}

/**
 * @brief 按名称销毁虚拟串口守护进程
 *
 * @details 透传调用 `vsdaemon_destroy()`：按名称查找守护进程后停止并销毁其
 * 线程、注销虚拟串口接收回调、执行传输层 `cleanup` 并释放结构。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] name 守护进程名称
 * @return 成功返回 VMM_OK；失败打印错误并透传 `vsdaemon_destroy()` 的错误码
 *         （名称为空或不存在时为 VMM_ERR_INVALID）
 */
static int cmd_vsdaemon_destroy(vmm_char_device_t *cdev, const char *name)
{
    int ret = VMM_ERR_FAIL;

    if ((ret = vsdaemon_destroy(name))) {
        vmm_cdev_printf(cdev, "Failed to destroy vsdaemon %s\n", name);
    }

    return ret;
}

/**
 * @brief `vsdaemon` 命令的分发入口
 *
 * @details 按 `argc` 与 `argv[1]` 分发子命令：
 * - `vsdaemon help`（argc == 2）：打印用法；
 * - `vsdaemon transport_list`（argc == 2）：列出传输层；
 * - `vsdaemon list`（argc == 2）：列出守护进程；
 * - `vsdaemon create <transport_name> <vserial_name> <daemon_name> ...`
 *   （argc >= 5）：创建守护进程，第 5 个参数起作为传输层附加参数以
 *   `argc - 5`/`&argv[5]` 透传；
 * - `vsdaemon destroy <daemon_name>`（argc == 3）：销毁守护进程。
 *
 * 其余情况（含 argc <= 1、参数个数不符、子命令未知）打印用法并返回失败。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] argc 命令行参数个数（含命令名本身）
 * @param[in] argv 命令行参数数组
 * @return 成功返回 VMM_OK；创建/销毁路径透传对应处理函数的错误码；
 *         参数不符或子命令未知返回 VMM_ERR_FAIL
 */
static int cmd_vsdaemon_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc <= 1) {
        goto fail;
    }

    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_vsdaemon_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "transport_list") == 0) {
            cmd_vsdaemon_transport_list(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_vsdaemon_list(cdev);
            return VMM_OK;
        }
    }

    if (argc < 3) {
        goto fail;
    }

    if ((strcmp(argv[1], "create") == 0) && (argc >= 5)) {
        return cmd_vsdaemon_create(cdev, argv[2], argv[3], argv[4], argc - 5, &argv[5]);
    } else if ((strcmp(argv[1], "destroy") == 0) && (argc == 3)) {
        return cmd_vsdaemon_destroy(cdev, argv[2]);
    }

fail:
    cmd_vsdaemon_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `vsdaemon` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_vsdaemon = {
    .name  = "vsdaemon",                               /**< 命令名称 */
    .desc  = "commands for vserial daemons",          /**< 命令描述：虚拟串口守护进程命令 */
    .usage = cmd_vsdaemon_usage,                      /**< 用法输出回调 */
    .exec  = cmd_vsdaemon_exec,                       /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 `vsdaemon` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_vsdaemon_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_vsdaemon);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_vsdaemon_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_vsdaemon);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
