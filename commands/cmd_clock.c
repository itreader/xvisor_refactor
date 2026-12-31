/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file cmd_clock.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief clk 命令的实现
 *
 * @details 向命令管理器（command manager）注册 `clk` 命令，把时钟框架的
 *          调试接口包装成三个子命令：`help` 打印用法、`dump` 以 JSON 风格
 *          输出时钟树、`summary` 以表格输出时钟汇总信息。
 */

#include <drv/clk.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command clk"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_clock_init
#define MODULE_EXIT      cmd_clock_exit

/**
 * @brief 向终端打印 `clk` 命令的用法说明。
 *
 * @param[in] cdev 接收用法文本的虚拟字符设备（输出终端）
 */
static void cmd_clock_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage: \n");
    vmm_cdev_printf(cdev, "   clk help\n");
    vmm_cdev_printf(cdev, "   clk dump\n");
    vmm_cdev_printf(cdev, "   clk summary\n");
}

/**
 * @brief 处理 `clk dump`：以 JSON 风格文本输出完整时钟树。
 *
 * @details 直接转发给驱动层的 clock_dump()，由后者遍历根时钟链表与孤儿
 *          （orphan）链表，打印每个时钟的 enable_count、prepare_count、
 *          rate、accuracy、phase 等字段。
 *
 * @param[in] cdev 接收转储文本的虚拟字符设备（输出终端）
 *
 * @return clock_dump() 的返回值（其实现固定返回 0，即 VMM_OK）
 */
static int cmd_clock_dump(vmm_char_device_t *cdev)
{
    return clock_dump(cdev);
}

/**
 * @brief 处理 `clk summary`：以表格形式输出时钟汇总信息。
 *
 * @details 直接转发给驱动层的 clock_summary_show()，由后者在持有 prepare
 *          锁的情况下依次展开根时钟与孤儿时钟的子树，打印名称、
 *          enable_cnt、prepare_cnt、rate、accuracy、phase 六列。
 *
 * @param[in] cdev 接收表格文本的虚拟字符设备（输出终端）
 *
 * @return clock_summary_show() 的返回值（其实现固定返回 0，即 VMM_OK）
 */
static int cmd_clock_summary(vmm_char_device_t *cdev)
{
    return clock_summary_show(cdev);
}

/**
 * @brief `clk` 命令入口：按 argv[1] 分发 help、dump、summary 子命令。
 *
 * @details 只接受恰好两个 token 的命令行，因此 `clk dump extra` 这类带多余
 *          参数的输入与未知子命令一样走 err 分支；dump/summary 的返回值原样
 *          透传给命令管理器。
 *
 * @param[in] cdev 接收输出的虚拟字符设备（输出终端）
 * @param[in] argc 命令行 token 数（argv[0] 为 "clk"）
 * @param[in] argv 命令行 token 数组
 *
 * @return 子命令成功返回 VMM_OK（或驱动层返回值）；参数个数不为 2 或子命令
 *         未知时打印用法并返回 VMM_ERR_INVALID
 */
static int cmd_clock_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc != 2) {
        goto err;
    }

    if (strcmp(argv[1], "help") == 0) {
        cmd_clock_usage(cdev);
        return VMM_OK;
    } else if (strcmp(argv[1], "dump") == 0) {
        return cmd_clock_dump(cdev);
    } else if (strcmp(argv[1], "summary") == 0) {
        return cmd_clock_summary(cdev);
    }

err:
    cmd_clock_usage(cdev);
    return VMM_ERR_INVALID;
}

static vmm_command_t cmd_clock = {
    .name  = "clk",
    .desc  = "clk commands",
    .usage = cmd_clock_usage,
    .exec  = cmd_clock_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 `clk` 命令。
 *
 * @return vmm_command_manager_register_cmd() 的结果（成功为 VMM_OK；
 *         已存在同名命令时为 VMM_ERR_INVALID）
 */
static int __init cmd_clock_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_clock);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_clock_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_clock);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
