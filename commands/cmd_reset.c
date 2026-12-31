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
 * @file cmd_reset.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief reset 命令的实现
 *
 * @details 向命令管理器注册名为 `reset` 的命令。执行时直接调用 `vmm_reset()`：
 *          该虚函数先通过 `system_stop()` 停止虚拟机监视器定时器，再调用平台通过
 *          `vmm_register_system_reset()` 注册的复位回调；回调缺失或返回失败时，
 *          `vmm_reset()` 最终会进入 `vmm_hang()` 永久挂起，因此本命令正常不会返回。
 */

#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_main.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command reset"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_reset_init
#define MODULE_EXIT      cmd_reset_exit

/**
 * @brief 输出 reset 命令的用法提示
 *
 * @param[in] cdev 接收用法文本的字符设备（终端）
 *
 * @details 固定输出 `Usage:    reset`，不提供任何选项说明。
 */
static void cmd_reset_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage: ");
    vmm_cdev_printf(cdev, "   reset\n");
}

/**
 * @brief reset 命令的执行入口：复位整个虚拟机监视器
 *
 * @param[in] cdev 当前命令的输出字符设备；当前未使用
 * @param[in] argc 参数个数（含命令名）；当前未使用
 * @param[in] argv 参数数组；当前未使用
 * @return 名义上固定返回 `VMM_OK`，但 `vmm_reset()` 末尾会进入 `vmm_hang()`，
 *         该返回语句实际不可达
 *
 * @details 命令行用法为 `reset`，无需任何参数，也不校验 `argc`；多余的参数会被
 *          静默忽略。副作用：调用 `vmm_reset()` 停止定时器并触发平台复位回调，
 *          复位文本通过内核 `vmm_printf()` 输出而非 `cdev`。
 *
 * @note `vmm_reset()` 只停止定时器（`system_stop()` 内含 "Do other cleanup stuff"
 *       的 FIXME），不会终止任何客户机，也不卸载设备。
 */
static int cmd_reset_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    /* Reset the hypervisor */
    vmm_reset();
    return VMM_OK;
}

/**
 * @brief reset 命令的描述结构
 *
 * @details 由 `cmd_reset_init()` 注册、`cmd_reset_exit()` 注销。
 */
static vmm_command_t cmd_reset = {
    .name  = "reset",           /**< 命令名，即命令行上输入的 `reset` */
    .desc  = "reset hypervisor", /**< 在 help 列表中显示的一行描述 */
    .usage = cmd_reset_usage,    /**< 用法输出回调 */
    .exec  = cmd_reset_exec,     /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 reset 命令
 * @return 成功返回 `VMM_OK`；命令管理器报告重名等错误时返回对应错误码
 */
static int __init cmd_reset_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_reset);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_reset_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_reset);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
