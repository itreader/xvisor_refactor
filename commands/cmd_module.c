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
 * @file cmd_module.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief module 命令的实现
 *
 * @details 向命令管理器注册 `module` 命令，用于查看和操作模块链表中的模块实例：
 *          `help` 打印用法、`list` 列出全部模块、`info <index>` 打印指定下标模块的
 *          元信息、`unload <index>` 卸载指定下标模块（内置模块不允许卸载）。
 *          模块的枚举与卸载都通过 `vmm_modules_*` 虚函数接口完成。
 */

#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** @name 模块元信息
 * @{
 */
#define MODULE_DESC      "Command module"  /**< 模块描述 */
#define MODULE_AUTHOR    "Anup Patel"      /**< 模块作者 */
#define MODULE_LICENSE   "GPL"             /**< 模块许可证 */
#define MODULE_IPRIORITY 0                 /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_module_init   /**< 模块入口函数 */
#define MODULE_EXIT      cmd_module_exit   /**< 模块退出函数 */
/** @} */

/**
 * @brief          打印 module 命令的用法
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 *
 * @details 列出 `help`、`list`、`info <index>`、`unload <index>` 四种形式。
 *          该函数同时充当 vmm_command_t 的 `usage` 回调，并被 cmd_module_exec()
 *          在参数不合法时调用。
 */
static void cmd_module_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   module help\n");
    vmm_cdev_printf(cdev, "   module list\n");
    vmm_cdev_printf(cdev, "   module info <index>\n");
    vmm_cdev_printf(cdev, "   module unload <index>\n");
}

/**
 * @brief          执行 `module list` 子命令，列出全部模块
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 *
 * @details 先打印表头（Num / Name / Author / License / Type），再用
 *          vmm_modules_count() 取模块总数，按下标 0..count-1 逐个调用
 *          vmm_modules_getmodule() 取得 `vmm_module_t *` 并输出其名称、作者、
 *          许可证；Type 列由 vmm_modules_isbuiltin() 决定，为真时打印
 *          `built-in`，否则打印 `loadable`。最后输出 “Total `count` modules”。
 *
 * @note `count` 是 `int`，而 vmm_modules_count() 返回 `uint32_t`；循环内未对
 *       vmm_modules_getmodule() 的返回值判空（下标小于刚取到的数量，正常路径下
 *       必定有效），若两次调用之间有模块被卸载则会解引用空指针。
 *       本批为纯注释批次，未修改该代码。
 */
static void cmd_module_list(vmm_char_device_t *cdev)
{
    int           num, count; /**< num：当前下标；count：模块总数 */
    vmm_module_t *mod;         /**< 当前下标对应的模块 */
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-5s %-25s %-25s %-10s %-11s\n", "Num", "Name", "Author", "License", "Type");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    count = vmm_modules_count();

    for (num = 0; num < count; num++) {
        mod = vmm_modules_getmodule(num);
        vmm_cdev_printf(
            cdev, " %-5d %-25s %-25s %-10s %-11s\n", num, mod->name, mod->author, mod->license, vmm_modules_isbuiltin(mod) ? "built-in" : "loadable");
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, "Total %d modules\n", count);
}

/**
 * @brief          打印指定下标模块的元信息
 *
 * @param[in]      cdev  输出目标字符设备（终端）
 * @param[in]      index 模块在模块链表中的下标（从 0 开始，由调用方解析命令行得到）
 *
 * @return         成功返回 VMM_OK；下标越界使 vmm_modules_getmodule() 返回 `NULL`
 *                 时返回 VMM_ERR_FAIL（此时不打印任何信息）
 *
 * @details 依次输出 Name、Description、Author、License、iPriority、Type 六行，
 *          其中 Type 由 vmm_modules_isbuiltin() 判定。
 *
 * @note `ipriority` 是 `uint32_t`，此处以 `%d` 打印；大于 INT_MAX 时显示为负数。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_module_info(vmm_char_device_t *cdev, uint32_t index)
{
    vmm_module_t *mod;

    mod = vmm_modules_getmodule(index);

    if (!mod) {
        return VMM_ERR_FAIL;
    }

    vmm_cdev_printf(cdev, "Name:        %s\n", mod->name);
    vmm_cdev_printf(cdev, "Description: %s\n", mod->desc);
    vmm_cdev_printf(cdev, "Author:      %s\n", mod->author);
    vmm_cdev_printf(cdev, "License:     %s\n", mod->license);
    vmm_cdev_printf(cdev, "iPriority:   %d\n", mod->ipriority);
    vmm_cdev_printf(cdev, "Type:        %s\n", vmm_modules_isbuiltin(mod) ? "built-in" : "loadable");

    return VMM_OK;
}

/**
 * @brief          卸载指定下标的模块
 *
 * @param[in]      cdev  输出目标字符设备（终端）
 * @param[in]      index 待卸载模块的下标（从 0 开始）
 *
 * @return         成功返回 VMM_OK；下标越界（模块指针为 `NULL`）或目标是内置模块时
 *                 返回 VMM_ERR_FAIL；vmm_modules_unload() 失败时透传其错误码
 *
 * @details 先用 vmm_modules_getmodule() 按下标取模块并判空，再用
 *          vmm_modules_isbuiltin() 拒绝卸载内置模块（打印 “Can't unload built-in
 *          module”）；随后调用 vmm_modules_unload()，成功打印
 *          “Unloaded module succesfully”，失败打印带错误码的一行并把该错误码返回。
 *          vmm_modules_unload() 会调用模块 `exit` 回调、把模块从链表摘除、
 *          释放其页框与描述结构并使模块总数减一——即调用返回后 `mod` 指针已失效。
 *
 * @note 未开启 `CONFIG_MODULES` 时 vmm_modules_unload() 固定返回
 *       VMM_ERR_NOTAVAIL（-3），因此本命令会以 “error -3” 失败。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_module_unload(vmm_char_device_t *cdev, uint32_t index)
{
    int           rc = VMM_OK; /**< vmm_modules_unload() 的返回值 */
    vmm_module_t *mod;         /**< 目标模块 */

    mod = vmm_modules_getmodule(index);

    if (!mod) {
        return VMM_ERR_FAIL;
    }

    if (vmm_modules_isbuiltin(mod)) {
        vmm_cdev_printf(cdev, "Can't unload built-in module\n");
        return VMM_ERR_FAIL;
    }

    if ((rc = vmm_modules_unload(mod))) {
        vmm_cdev_printf(cdev, "Failed to unload module (error %d)\n", rc);
    } else {
        vmm_cdev_printf(cdev, "Unloaded module succesfully\n");
    }

    return rc;
}

/**
 * @brief          `module` 命令的入口分发
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 参数个数，`argv[0]` 为命令名 `module`
 * @param[in]      argv 参数数组，`argv[1]` 为子命令名，`argv[2]` 为模块下标
 *
 * @return         各子命令的返回值：`help`/`list` 成功返回 VMM_OK，
 *                 `info`/`unload` 透传 cmd_module_info()/cmd_module_unload() 的结果；
 *                 参数不足、子命令未知等情况打印用法并返回 VMM_ERR_FAIL
 *
 * @details 处理流程：
 *          - `argc == 2` 时只识别 `help`（打印用法）与 `list`（列出模块）；
 *          - 其余情况若 `argc < 3` 直接打印用法并返回 VMM_ERR_FAIL，
 *            因此 `info`/`unload` 必须带上下标参数；
 *          - `info` 与 `unload` 的下标用 atoi() 解析，只识别十进制，
 *            非数字串解析成 0 而不报错；结果存于 `int` 后传给 `uint32_t` 形参，
 *            负数会回绕成极大下标，从而被 vmm_modules_getmodule() 判为越界，
 *            最终静默返回 VMM_ERR_FAIL；
 *          - 其它子命令名一律打印用法并返回 VMM_ERR_FAIL。
 *
 * @note 函数末尾的 `return VMM_OK;` 不可达：`if / else if / else` 三个分支
 *       都已返回。本批为纯注释批次，未修改该代码。
 */
static int cmd_module_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    int index; /**< 由 argv[2] 解析出的模块下标 */

    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_module_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_module_list(cdev);
            return VMM_OK;
        }
    }

    if (argc < 3) {
        cmd_module_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (strcmp(argv[1], "info") == 0) {
        index = atoi(argv[2]);
        return cmd_module_info(cdev, index);
    } else if (strcmp(argv[1], "unload") == 0) {
        index = atoi(argv[2]);
        return cmd_module_unload(cdev, index);
    } else {
        cmd_module_usage(cdev);
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief module 命令的注册描述表
 *
 * @details `name` 为命令名 `module`，`desc` 为 `help` 列表中的说明，
 *          `usage`/`exec` 指向本文件的用法输出与分发入口；
 *          `head` 链表节点由命令管理器注册时初始化。
 */
static vmm_command_t cmd_module = {
    .name  = "module",
    .desc  = "module related commands",
    .usage = cmd_module_usage,
    .exec  = cmd_module_exec,
};

/**
 * @brief          模块初始化：把 module 命令注册进命令管理器
 *
 * @return         透传 vmm_command_manager_register_cmd() 的返回值：
 *                 VMM_OK 表示成功，VMM_ERR_INVALID 表示同名命令已存在
 */
static int __init cmd_module_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_module);
}

/**
 * @brief          模块退出：从命令管理器注销 module 命令
 *
 * @details 注销返回值被忽略，卸载路径上命令必然处于已注册状态。
 */
static void __exit cmd_module_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_module);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
