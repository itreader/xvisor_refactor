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
 * @file cmd_shutdown.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief shutdown 命令的实现
 *
 * @details 向命令管理器注册名为 `shutdown` 的命令。执行时调用 `vmm_shutdown()`：
 *          先通过 `system_stop()` 停止虚拟机监视器定时器，再调用平台通过
 *          `vmm_register_system_shutdown()` 注册的关机回调；回调缺失或返回失败时，
 *          `vmm_shutdown()` 最终会进入 `vmm_hang()` 永久挂起，因此本命令正常不会返回。
 */

#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_main.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command shutdown"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_shutdown_init
#define MODULE_EXIT      cmd_shutdown_exit

/**
 * @brief 输出 shutdown 命令的用法提示
 *
 * @param[in] cdev 接收用法文本的字符设备（终端）
 *
 * @details 固定输出 `Usage:    shutdown`，不提供任何选项说明。
 */
static void cmd_shutdown_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage: ");
    vmm_cdev_printf(cdev, "   shutdown\n");
}

/**
 * @brief shutdown 命令的执行入口：关闭整个虚拟机监视器所在的系统
 *
 * @param[in] cdev 当前命令的输出字符设备；当前未使用
 * @param[in] argc 参数个数（含命令名）；当前未使用
 * @param[in] argv 参数数组；当前未使用
 * @return 名义上固定返回 `VMM_OK`，但 `vmm_shutdown()` 末尾会进入 `vmm_hang()`，
 *         该返回语句实际不可达
 *
 * @details 命令行用法为 `shutdown`，无需任何参数，也不校验 `argc`；多余的参数会被
 *          静默忽略。副作用：调用 `vmm_shutdown()` 停止定时器并触发平台关机回调
 *          （如 RISC-V SBI 的 `sbi_shutdown`、ARM PSCI 的 `psci_0_2_sys_poweroff`）。
 *          进度与错误文本由内核 `vmm_printf()` 输出，而非写入 `cdev`。
 *
 * @note `vmm_shutdown()` 只停止定时器（`system_stop()` 内含 "Do other cleanup stuff"
 *       的 FIXME），不会终止任何客户机，也不注销设备；未注册关机回调时仅打印
 *       提示并挂死，实际断电需人工完成。
 */
static int cmd_shutdown_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    /* Shutdown the hypervisor */
    vmm_shutdown();
    return VMM_OK;
}

/**
 * @brief shutdown 命令的描述结构
 *
 * @details 由 `cmd_shutdown_init()` 注册、`cmd_shutdown_exit()` 注销。
 */
static vmm_command_t cmd_shutdown = {
    .name  = "shutdown",           /**< 命令名，即命令行上输入的 `shutdown` */
    .desc  = "shutdown hypervisor", /**< 在 help 列表中显示的一行描述 */
    .usage = cmd_shutdown_usage,    /**< 用法输出回调 */
    .exec  = cmd_shutdown_exec,     /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 shutdown 命令
 * @return 成功返回 `VMM_OK`；命令管理器报告重名等错误时返回对应错误码
 */
static int __init cmd_shutdown_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_shutdown);
}

/**
 * @brief 模块退出：从命令管理器注销 shutdown 命令
 *
 * @details 注销按命令名匹配，返回值在此被忽略。
 */
static void __exit cmd_shutdown_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_shutdown);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
