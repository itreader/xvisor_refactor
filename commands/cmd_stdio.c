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
 * @file cmd_stdio.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief stdio 命令的实现
 *
 * @details 提供 `stdio` 命令行子命令，用于查询并修改虚拟管理程序的标准输入输出
 * 字符设备（终端）以及标准 IO 日志级别。子命令包括 `help`、`device`、
 * `change_device <char_device_name>`、`loglevel`、`change_loglevel <loglevel>`，
 * 底层分别调用 `vmm_stdio_*` 与 `vmm_char_device_find` 等核心接口。
 */

#include <libs/stringlib.h>
#include <vmm_char_device.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command stdio"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_stdio_init
#define MODULE_EXIT      cmd_stdio_exit

/**
 * @brief 输出 `stdio` 命令的用法帮助
 *
 * @param[in] cdev 接收帮助文本的输出字符设备（终端）
 */
static void cmd_stdio_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   stdio help\n");
    vmm_cdev_printf(cdev, "   stdio device\n");
    vmm_cdev_printf(cdev, "   stdio change_device <char_device_name>\n");
    vmm_cdev_printf(cdev, "   stdio loglevel\n");
    vmm_cdev_printf(cdev, "   stdio change_loglevel <loglevel>\n");
}

/**
 * @brief 查询当前标准输入输出字符设备
 *
 * @details 调用 `vmm_stdio_device()` 获取当前 stdio 绑定的字符设备；
 * 设备为空时打印 `---`，否则打印设备名称。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @return 恒返回 VMM_OK
 */
static int cmd_stdio_device(vmm_char_device_t *cdev)
{
    vmm_char_device_t *cd;
    cd = vmm_stdio_device();

    if (!cd) {
        vmm_cdev_printf(cdev, "Current Device : ---\n");
    } else {
        vmm_cdev_printf(cdev, "Current Device : %s\n", cd->name);
    }

    return VMM_OK;
}

/**
 * @brief 切换标准输入输出字符设备
 *
 * @details 先按名称查找字符设备，找到后调用 `vmm_stdio_change_device()` 将其
 * 设置为新的 stdio 设备；查找失败时打印提示并返回错误。
 *
 * @param[in] cdev               接收输出文本的字符设备（终端）
 * @param[in] char_device_name   目标字符设备的名称
 * @return 切换成功返回 VMM_OK；设备名不存在返回 VMM_ERR_FAIL；
 *         `vmm_stdio_change_device()` 失败时透传其返回的错误码
 *
 * @note 由于传入 `vmm_stdio_change_device()` 的 `cd` 已保证非空，该核心接口
 * 在本路径下实际只会成功，透传分支正常不可达；本批为纯注释批次，未修改该代码。
 */
static int cmd_stdio_change_device(vmm_char_device_t *cdev, char *char_device_name)
{
    int                ret;
    vmm_char_device_t *cd = vmm_char_device_find(char_device_name);

    if (cd) {
        vmm_cdev_printf(cdev, "New I/O Device: %s\n", cd->name);

        if ((ret = vmm_stdio_change_device(cd))) {
            vmm_cdev_printf(cdev, "Failed to change device %s\n", cd->name);
            return ret;
        }
    } else {
        vmm_cdev_printf(cdev, "Device %s not found\n", char_device_name);
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief 查询当前标准 IO 日志级别
 *
 * @details 调用 `vmm_stdio_loglevel()`（返回 `long`）并以 `%ld` 格式打印。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @return 恒返回 VMM_OK
 */
static int cmd_stdio_loglevel(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Current Log Level : %ld\n", vmm_stdio_loglevel());

    return VMM_OK;
}

/**
 * @brief 修改标准 IO 日志级别
 *
 * @details 直接调用 `vmm_stdio_change_loglevel()` 写入新级别，不做合法性检查，
 * 也不输出任何文本。
 *
 * @param[in] cdev     当前未使用（本函数不打印任何信息）
 * @param[in] loglevel 新的日志级别
 * @return 恒返回 VMM_OK
 *
 * @note 核心接口 `vmm_stdio_change_loglevel()` 的形参为 `long`，而调用方
 * `cmd_stdio_exec()` 用 `strtol` 解析出 `long` 后传入本函数的 `int` 形参，
 * 存在隐式窄化转换；常规日志级别取值范围内无实际影响。
 * 本批为纯注释批次，未修改该代码。
 */
static int cmd_stdio_change_loglevel(vmm_char_device_t *cdev, int loglevel)
{
    vmm_stdio_change_loglevel(loglevel);

    return VMM_OK;
}

/**
 * @brief `stdio` 命令的分发入口
 *
 * @details 按 `argc` 与 `argv[1]` 分发子命令：
 * - `stdio help`（argc == 2）：打印用法；
 * - `stdio device`（argc == 2）：查询当前 stdio 设备；
 * - `stdio loglevel`（argc == 2）：查询当前日志级别；
 * - `stdio change_device <char_device_name>`（argc >= 3）：切换 stdio 设备，
 *   设备名按字符串直接传入查找；
 * - `stdio change_loglevel <loglevel>`（argc >= 3）：修改日志级别，数值参数
 *   用 `strtol(argv[2], NULL, 10)` 按十进制解析，解析失败不报错（按 0 处理）。
 *
 * 上面未列出的组合中，`argc < 3` 或 `argv[1]` 为未知子命令时打印用法并失败。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] argc 命令行参数个数（含命令名本身）
 * @param[in] argv 命令行参数数组
 * @return 各子命令处理函数的返回值透传；参数不足或子命令未知返回 VMM_ERR_FAIL
 *
 * @note 函数末尾的 `return VMM_OK` 位于 if/else 全分支 return 之后，正常不可达；
 * 本批为纯注释批次，未修改该代码。
 */
static int cmd_stdio_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_stdio_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "device") == 0) {
            return cmd_stdio_device(cdev);
        } else if (strcmp(argv[1], "loglevel") == 0) {
            return cmd_stdio_loglevel(cdev);
        }
    }

    if (argc < 3) {
        cmd_stdio_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (strcmp(argv[1], "change_device") == 0) {
        return cmd_stdio_change_device(cdev, argv[2]);
    } else if (strcmp(argv[1], "change_loglevel") == 0) {
        long loglevel = strtol(argv[2], NULL, 10);
        return cmd_stdio_change_loglevel(cdev, loglevel);
    } else {
        cmd_stdio_usage(cdev);
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/** @brief `stdio` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_stdio = {
    .name  = "stdio",                                  /**< 命令名称 */
    .desc  = "standard I/O configuration",            /**< 命令描述：标准输入输出配置 */
    .usage = cmd_stdio_usage,                         /**< 用法输出回调 */
    .exec  = cmd_stdio_exec,                          /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 `stdio` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_stdio_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_stdio);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_stdio_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_stdio);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
