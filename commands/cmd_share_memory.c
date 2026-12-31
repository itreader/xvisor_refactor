/**
 * Copyright (c) 2017 Anup Patel.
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
 * @file cmd_share_memory.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief share_memory 命令的实现
 *
 * @details 提供 `share_memory` 命令行子命令，用于列出、创建和销毁主机物理
 * 共享内存段（shared memory）。子命令包括 `help`、`list`、
 * `create <name> <phys_size> [<align_order>]`、`destroy <name>`，底层调用
 * `vmm_share_memory_iterate()`、`vmm_share_memory_create()`、
 * `vmm_share_memory_find_byname()` 等核心接口。
 */

#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_modules.h>
#include <vmm_share_memory.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command share_memory"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_share_memory_init
#define MODULE_EXIT      cmd_share_memory_exit

/**
 * @brief 输出 `share_memory` 命令的用法帮助
 *
 * @param[in] cdev 接收帮助文本的输出字符设备（终端）
 */
static void cmd_share_memory_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   share_memory help\n");
    vmm_cdev_printf(cdev, "   share_memory list\n");
    vmm_cdev_printf(cdev, "   share_memory create <name> <phys_size> [<align_order>]\n");
    vmm_cdev_printf(cdev, "   share_memory destroy <name>\n");
}

/**
 * @brief 共享内存段列表迭代的行回调
 *
 * @details 供 `vmm_share_memory_iterate()` 使用：把 `private` 还原为输出字符
 * 设备，先用 `vmm_snprintf` 将物理地址、物理大小（`0x` 加 `PRIPADDR` 十六进制）、
 * 对齐阶（十进制）、引用计数（十进制）格式化到临时缓冲区，再与名称一起按表格
 * 行打印。
 *
 * @param[in] share_memory 当前被迭代的共享内存段
 * @param[in] private      调用方传入的 `vmm_char_device_t *`（输出终端）
 * @return 恒返回 VMM_OK（不会中断迭代）
 */
static int cmd_share_memory_list_iter(vmm_share_memory_t *share_memory, void *private)
{
    vmm_char_device_t *cdev = private;
    char               addr[32], size[32], aorder[32], rcount[32];

    vmm_snprintf(addr, sizeof(addr), "0x%" PRIPADDR, vmm_share_memory_get_addr(share_memory));
    vmm_snprintf(size, sizeof(size), "0x%" PRIPADDR, vmm_share_memory_get_size(share_memory));
    vmm_snprintf(aorder, sizeof(aorder), "%d", vmm_share_memory_get_align_order(share_memory));
    vmm_snprintf(rcount, sizeof(rcount), "%ld", vmm_share_memory_get_ref_count(share_memory));
    vmm_cdev_printf(cdev, "%-16s %-18s %-18s %-12s %-12s\n", vmm_share_memory_get_name(share_memory), addr, size, aorder, rcount);

    return VMM_OK;
}

/**
 * @brief 打印全部共享内存段的列表表格
 *
 * @details 输出表头（Name/Physical Address/Physical Size/Align Order/
 * Ref Count）与分隔线后，调用 `vmm_share_memory_iterate()` 遍历所有共享内存
 * 段，逐行交给 `cmd_share_memory_list_iter()` 打印，最后输出表尾分隔线。
 *
 * @param[in] cdev 接收表格输出的字符设备（终端）
 * @return 透传 `vmm_share_memory_iterate()` 的返回值（正常遍历为 VMM_OK）
 */
static int cmd_share_memory_list(vmm_char_device_t *cdev)
{
    int rc;

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, "%-16s %-18s %-18s %-12s %-12s\n", "Name", "Physical Address", "Physical Size", "Align Order", "Ref Count");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    rc = vmm_share_memory_iterate(cmd_share_memory_list_iter, cdev);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");

    return rc;
}

/**
 * @brief 创建共享内存段
 *
 * @details 调用 `vmm_share_memory_create()` 以指定名称、大小和对齐阶分配主机
 * 物理内存，`private` 传 NULL。创建成功后保留其初始引用计数（即"创建引用"），
 * 使共享内存段在无人再次引用前持续存在，由 `destroy` 子命令显式销毁。
 *
 * @param[in] cdev        接收输出文本的字符设备（终端）
 * @param[in] name        共享内存段名称（重名时创建失败）
 * @param[in] size        请求的物理大小（字节，核心层按页向上取整）
 * @param[in] align_order 物理内存对齐阶，即按 `2^align_order` 字节对齐
 * @return 成功返回 VMM_OK；创建返回错误指针或空指针时打印失败信息并返回
 *         VMM_ERR_FAIL（不透传具体错误码）
 */
static int cmd_share_memory_create(vmm_char_device_t *cdev, const char *name, physical_size_t size, uint32_t align_order)
{
    vmm_share_memory_t *share_memory;

    share_memory = vmm_share_memory_create(name, size, align_order, NULL);

    if (VMM_IS_ERR_OR_NULL(share_memory)) {
        vmm_cdev_printf(cdev, "Failed to create %s shared memory\n", name);
        return VMM_ERR_FAIL;
    }

    vmm_cdev_printf(cdev, "Created %s shared memory\n", name);

    return VMM_OK;
}

/**
 * @brief 按名称销毁共享内存段
 *
 * @details `vmm_share_memory_find_byname()` 查找时已增加一次引用，随后
 * `vmm_share_memory_dref()` 释放这次查找引用，`vmm_share_memory_destroy()`
 * （本质是 `vmm_share_memory_dref()` 的内联封装）再释放创建时持有的引用。
 * 引用计数归零时该段才真正被释放并归还物理内存；若还有其他使用者持有引用，
 * 则延迟到其释放后销毁。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] name 目标共享内存段名称
 * @return 成功返回 VMM_OK；名称不存在返回 VMM_ERR_NOTAVAIL
 */
static int cmd_share_memory_destroy(vmm_char_device_t *cdev, const char *name)
{
    vmm_share_memory_t *share_memory = vmm_share_memory_find_byname(name);

    if (!share_memory) {
        vmm_cdev_printf(cdev, "Failed to find %s shared memory\n", name);
        return VMM_ERR_NOTAVAIL;
    }

    vmm_share_memory_dref(share_memory);
    vmm_share_memory_destroy(share_memory);

    vmm_cdev_printf(cdev, "Destroyed %s shared memory\n", name);

    return VMM_OK;
}

/**
 * @brief `share_memory` 命令的分发入口
 *
 * @details 按 `argv[1]` 与 `argc` 分发子命令：
 * - `share_memory help`（不限 `argc`）：打印用法；
 * - `share_memory list`（argc == 2）：列出共享内存段；
 * - `share_memory create <name> <phys_size> [<align_order>]`（argc == 4 或 5）：
 *   `phys_size` 用 `strtoull(argv[3], NULL, 0)` 按自动进制（可带 `0x` 前缀）
 *   解析；`align_order` 仅在 argc == 5 时用 `atoi` 按十进制解析，缺省为
 *   `VMM_PAGE_SHIFT`（页对齐）；解析失败不报错（按 0 处理）；
 * - `share_memory destroy <name>`（argc == 3）：按名称销毁。
 *
 * 其余情况（含 argc <= 1、参数个数不符、子命令未知）打印用法并返回失败。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] argc 命令行参数个数（含命令名本身）
 * @param[in] argv 命令行参数数组
 * @return 各子命令处理函数的返回值透传；参数不符或子命令未知返回 VMM_ERR_FAIL
 */
static int cmd_share_memory_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    physical_size_t size;
    uint32_t        align_order = VMM_PAGE_SHIFT;

    if (argc <= 1) {
        goto fail;
    }

    if (strcmp(argv[1], "help") == 0) {
        cmd_share_memory_usage(cdev);
        return VMM_OK;
    } else if ((strcmp(argv[1], "list") == 0) && (argc == 2)) {
        return cmd_share_memory_list(cdev);
    } else if ((strcmp(argv[1], "create") == 0) && ((argc == 5) || (argc == 4))) {
        size = (physical_size_t)strtoull(argv[3], NULL, 0);

        if (argc == 5) {
            align_order = atoi(argv[4]);
        }

        return cmd_share_memory_create(cdev, argv[2], size, align_order);
    } else if ((strcmp(argv[1], "destroy") == 0) && (argc == 3)) {
        return cmd_share_memory_destroy(cdev, argv[2]);
    }

fail:
    cmd_share_memory_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `share_memory` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_share_memory = {
    .name  = "share_memory",                           /**< 命令名称 */
    .desc  = "shared memory commands",                /**< 命令描述：共享内存命令 */
    .usage = cmd_share_memory_usage,                  /**< 用法输出回调 */
    .exec  = cmd_share_memory_exec,                   /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 `share_memory` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_share_memory_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_share_memory);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_share_memory_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_share_memory);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
