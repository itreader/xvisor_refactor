/**
 * Copyright (c) 2015 Anup Patel.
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
 * @file cmd_virtual_disk.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief virtual_disk 命令的实现
 *
 * @details 提供 `virtual_disk` 命令行子命令，用于列出、查询客户机虚拟磁盘
 * （virtual disk），以及在运行时把虚拟磁盘附加（attach）到或分离（detach）
 * 自后端块设备。子命令包括 `help`、`list`、`info <virtual_disk_name>`、
 * `detach <virtual_disk_name>`、`attach <virtual_disk_name>
 * <block_device_name>`，底层调用 `vmm_virtual_disk_iterate()`、
 * `vmm_virtual_disk_find()`、`vmm_virtual_disk_attach_block_device()` 等接口。
 */

#include <libs/stringlib.h>
#include <vio/vmm_virtual_disk.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command virtual_disk"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_virtual_disk_init
#define MODULE_EXIT      cmd_virtual_disk_exit

/**
 * @brief 输出 `virtual_disk` 命令的用法帮助
 *
 * @param[in] cdev 接收帮助文本的输出字符设备（终端）
 */
static void cmd_virtual_disk_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   virtual_disk help\n");
    vmm_cdev_printf(cdev, "   virtual_disk list\n");
    vmm_cdev_printf(cdev, "   virtual_disk info <virtual_disk_name>\n");
    vmm_cdev_printf(cdev, "   virtual_disk detach <virtual_disk_name>\n");
    vmm_cdev_printf(cdev, "   virtual_disk attach <virtual_disk_name> <block_device_name>\n");
}

/**
 * @brief 虚拟磁盘列表迭代的行回调
 *
 * @details 供 `vmm_virtual_disk_iterate()` 使用，把 `data` 还原为输出字符
 * 设备；先用 `vmm_virtual_disk_current_block_device()` 尝试取出当前关联块
 * 设备名（成功打印名称，失败打印 `---`），再与磁盘名、块大小一起按表格行
 * 打印。
 *
 * @param[in] virtual_disk 当前被迭代的虚拟磁盘
 * @param[in] data         调用方传入的 `vmm_char_device_t *`（输出终端）
 * @return 恒返回 VMM_OK（不会中断迭代）
 */
static int cmd_virtual_disk_list_iter(struct vmm_virtual_disk *virtual_disk, void *data)
{
    int                rc;
    char               bname[VMM_FIELD_NAME_SIZE];
    vmm_char_device_t *cdev = data;

    rc                      = vmm_virtual_disk_current_block_device(virtual_disk, bname, sizeof(bname));
    vmm_cdev_printf(
        cdev, " %-30s %-17d %-30s\n", vmm_virtual_disk_name(virtual_disk), vmm_virtual_disk_block_size(virtual_disk), (rc == VMM_OK) ? bname : "---");

    return VMM_OK;
}

/**
 * @brief 打印全部虚拟磁盘的列表表格
 *
 * @details 先输出表头（Name/Block Size/Attached Block Device）与分隔线，再
 * 调用 `vmm_virtual_disk_iterate()` 从头遍历所有虚拟磁盘，逐行交给
 * `cmd_virtual_disk_list_iter()` 打印，最后输出表尾分隔线。迭代返回值未检查。
 *
 * @param[in] cdev 接收表格输出的字符设备（终端）
 */
static void cmd_virtual_disk_list(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-30s %-17s %-30s\n", "Name", "Block Size", "Attached Block Device");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_virtual_disk_iterate(NULL, cdev, cmd_virtual_disk_list_iter);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
}

/**
 * @brief 按名称打印单个虚拟磁盘的详细信息
 *
 * @details 调用 `vmm_virtual_disk_find()` 查找磁盘，打印名称、块大小、
 * 块倍率 `block_factor`、容量（`vmm_virtual_disk_capacity()`，即后端块设备
 * 总块数，未关联时为 0）以及当前关联的块设备名（直接读 `blk` 字段，未关联
 * 打印 `NONE`）。
 *
 * @param[in] cdev              接收输出文本的字符设备（终端）
 * @param[in] virtual_disk_name 虚拟磁盘名称
 * @return 成功返回 VMM_OK；磁盘不存在打印错误并返回 VMM_ERR_NODEV
 */
static int cmd_virtual_disk_info(vmm_char_device_t *cdev, const char *virtual_disk_name)
{
    struct vmm_virtual_disk *virtual_disk = vmm_virtual_disk_find(virtual_disk_name);

    if (!virtual_disk) {
        vmm_cdev_printf(cdev, "Failed to find virtual disk\n");
        return VMM_ERR_NODEV;
    }

    vmm_cdev_printf(
        cdev,
        "Name        : %s\n"
        "Block Size  : %" PRIu32 "\n"
        "Block Factor: %" PRIu32 "\n"
        "Capacity    : %" PRIu64 "\n"
        "Block Device: %s\n",
        vmm_virtual_disk_name(virtual_disk), vmm_virtual_disk_block_size(virtual_disk), virtual_disk->block_factor,
        vmm_virtual_disk_capacity(virtual_disk), virtual_disk->blk ? virtual_disk->blk->name : "NONE");

    return VMM_OK;
}

/**
 * @brief 将虚拟磁盘从其后端块设备上分离
 *
 * @details 调用 `vmm_virtual_disk_find()` 查找磁盘后执行
 * `vmm_virtual_disk_detach_block_device()`：若已关联块设备则先刷新其缓存，
 * 再清除关联、把 `block_factor` 复位为 1 并触发 detached 回调。
 *
 * @param[in] cdev              接收输出文本的字符设备（终端）
 * @param[in] virtual_disk_name 虚拟磁盘名称
 * @return 成功返回 VMM_OK；磁盘不存在打印错误并返回 VMM_ERR_NODEV
 *
 * @note 核心接口为 void 返回，磁盘本来就未关联时同样返回 VMM_OK，命令不
 * 区分"已分离"与"本就未关联"。本批为纯注释批次，未修改该代码。
 */
static int cmd_virtual_disk_detach(vmm_char_device_t *cdev, const char *virtual_disk_name)
{
    struct vmm_virtual_disk *virtual_disk = vmm_virtual_disk_find(virtual_disk_name);

    if (!virtual_disk) {
        vmm_cdev_printf(cdev, "Failed to find virtual disk\n");
        return VMM_ERR_NODEV;
    }

    vmm_virtual_disk_detach_block_device(virtual_disk);

    return VMM_OK;
}

/**
 * @brief 将虚拟磁盘附加到指定后端块设备
 *
 * @details 调用 `vmm_virtual_disk_find()` 查找磁盘后执行
 * `vmm_virtual_disk_attach_block_device()`：该核心接口通过遍历块设备查找
 * `bdev_name`，仅当磁盘当前未关联块设备且块设备块大小能整除虚拟磁盘块大小时
 * 建立关联，把 `block_factor` 设为两者块大小之比并触发 attached 回调。
 *
 * @param[in] cdev              接收输出文本的字符设备（终端）
 * @param[in] virtual_disk_name 虚拟磁盘名称
 * @param[in] bdev_name         目标块设备名称
 * @return 成功返回 VMM_OK；磁盘不存在打印错误并返回 VMM_ERR_NODEV
 *
 * @note 核心接口为 void 返回且本函数不打印成功信息：块设备名不存在时附加
 * 静默失败，命令仍返回 VMM_OK 且无任何提示输出。本批为纯注释批次，未修改该代码。
 */
static int cmd_virtual_disk_attach(vmm_char_device_t *cdev, const char *virtual_disk_name, const char *bdev_name)
{
    struct vmm_virtual_disk *virtual_disk = vmm_virtual_disk_find(virtual_disk_name);

    if (!virtual_disk) {
        vmm_cdev_printf(cdev, "Failed to find virtual disk\n");
        return VMM_ERR_NODEV;
    }

    vmm_virtual_disk_attach_block_device(virtual_disk, bdev_name);

    return VMM_OK;
}

/**
 * @brief `virtual_disk` 命令的分发入口
 *
 * @details 严格按参数个数分发：
 * - `virtual_disk help`（argc == 2）：打印用法；
 * - `virtual_disk list`（argc == 2）：打印虚拟磁盘列表表格；
 * - `virtual_disk detach <virtual_disk_name>`（argc == 3）：分离后端块设备；
 * - `virtual_disk info <virtual_disk_name>`（argc == 3）：打印磁盘详情；
 * - `virtual_disk attach <virtual_disk_name> <block_device_name>`
 *   （argc == 4）：附加到块设备。
 *
 * 名称参数均为字符串直接传入查找；不匹配上述任何组合时打印用法并失败。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] argc 命令行参数个数（含命令名本身）
 * @param[in] argv 命令行参数数组
 * @return 各子命令处理函数的返回值透传；参数个数或子命令不符返回 VMM_ERR_FAIL
 */
static int cmd_virtual_disk_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_virtual_disk_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_virtual_disk_list(cdev);
            return VMM_OK;
        }
    } else if (argc == 3) {
        if (strcmp(argv[1], "detach") == 0) {
            return cmd_virtual_disk_detach(cdev, argv[2]);
        } else if (strcmp(argv[1], "info") == 0) {
            return cmd_virtual_disk_info(cdev, argv[2]);
        }
    } else if (argc == 4) {
        if (strcmp(argv[1], "attach") == 0) {
            return cmd_virtual_disk_attach(cdev, argv[2], argv[3]);
        }
    }

    cmd_virtual_disk_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `virtual_disk` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_virtual_disk = {
    .name  = "virtual_disk",                           /**< 命令名称 */
    .desc  = "virtual disk commands",                 /**< 命令描述：虚拟磁盘命令 */
    .usage = cmd_virtual_disk_usage,                  /**< 用法输出回调 */
    .exec  = cmd_virtual_disk_exec,                   /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 `virtual_disk` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_virtual_disk_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_virtual_disk);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_virtual_disk_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_virtual_disk);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
