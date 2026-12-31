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
 * @file cmd_block_device.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief block_device 命令的实现
 *
 * @details 提供 `block_device` 命令行子命令，用于查看已注册块设备（block
 * device）的列表与详细信息，并以十六进制转储方式读取块设备数据。子命令包括
 * `help`、`list`、`info <name>`、`dump8 <name> [length] [offset]`，底层调用
 * `vmm_block_device_find()`、`vmm_block_device_iterate()`、
 * `vmm_block_device_rw()` 等核心接口。
 */

#include <block/vmm_block_device.h>
#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command block_device"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VMM_BLOCK_DEVICE_CLASS_IPRIORITY + 1)
#define MODULE_INIT      cmd_block_device_init
#define MODULE_EXIT      cmd_block_device_exit

/**
 * @brief 输出 `block_device` 命令的用法帮助
 *
 * @param[in] cdev 接收帮助文本的输出字符设备（终端）
 */
static void cmd_block_device_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   block_device help\n");
    vmm_cdev_printf(cdev, "   block_device list\n");
    vmm_cdev_printf(cdev, "   block_device info <name>\n");
    vmm_cdev_printf(cdev, "   block_device dump8 <name> [length] [offset]\n");
}

/**
 * @brief 打印单个块设备的详细信息
 *
 * @details 输出设备名称、父设备（无父设备时打印 `---`）、描述、读写属性
 * （依据 `VMM_BLOCK_DEVICE_RW` 标志位判定 Read-Write/Read-Only）、起始逻辑块
 * 地址 `start_lba`、块大小和块总数。
 *
 * @param[in] cdev          接收输出文本的字符设备（终端）
 * @param[in] block_device  要展示信息的块设备
 * @return 恒返回 VMM_OK
 */
static int cmd_block_device_info(vmm_char_device_t *cdev, vmm_block_device_t *block_device)
{
    vmm_cdev_printf(cdev, "Name       : %s\n", block_device->name);
    vmm_cdev_printf(cdev, "Parent     : %s\n", (block_device->parent) ? block_device->parent->name : "---");
    vmm_cdev_printf(cdev, "Description: %s\n", block_device->desc);
    vmm_cdev_printf(cdev, "Access     : %s\n", (block_device->flags & VMM_BLOCK_DEVICE_RW) ? "Read-Write" : "Read-Only");
    vmm_cdev_printf(cdev, "Start LBA  : %" PRIu64 "\n", block_device->start_lba);
    vmm_cdev_printf(cdev, "Block Size : %" PRIu32 "\n", block_device->block_size);
    vmm_cdev_printf(cdev, "Block Count: %" PRIu64 "\n", block_device->num_blocks);

    return VMM_OK;
}

/**
 * @brief 块设备列表迭代的行回调
 *
 * @details 供 `vmm_block_device_iterate()` 使用，把 `data` 还原为输出字符设备，
 * 按表格行格式打印设备的名称、父设备（无则 `---`）、起始 LBA、块大小、块数。
 *
 * @param[in] block_device  当前被迭代的块设备
 * @param[in] data          调用方传入的 `vmm_char_device_t *`（输出终端）
 * @return 恒返回 VMM_OK（不会中断迭代）
 */
static int cmd_block_device_list_iter(vmm_block_device_t *block_device, void *data)
{
    vmm_char_device_t *cdev = data;

    vmm_cdev_printf(
        cdev, " %-16s %-16s %-16" PRIu64 " %-11" PRIu32 " %-16" PRIu64 "\n", block_device->name,
        (block_device->parent) ? block_device->parent->name : "---", block_device->start_lba, block_device->block_size, block_device->num_blocks);

    return VMM_OK;
}

/**
 * @brief 打印全部块设备的列表表格
 *
 * @details 先输出表头（Name/Parent/Start LBA/Blk Sz/Blk Cnt），再调用
 * `vmm_block_device_iterate()` 从头遍历所有已注册块设备，逐行交给
 * `cmd_block_device_list_iter()` 打印，最后输出表尾分隔线。迭代返回值未检查。
 *
 * @param[in] cdev 接收表格输出的字符设备（终端）
 */
static void cmd_block_device_list(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-16s %-16s %-16s %-11s %-16s\n", "Name", "Parent", "Start LBA", "Blk Sz", "Blk Cnt");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_block_device_iterate(NULL, cdev, cmd_block_device_list_iter);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
}

/**
 * @brief 以十六进制转储方式读取块设备数据
 *
 * @details 对应 `block_device dump8 <name> [length] [offset]`，调用方已把
 * `argv`/`argc` 平移 3 位，故此处 `argv[0]` 为长度、`argv[1]` 为偏移：
 * - length（`argc >= 1`）：`strtoul` 按十进制解析，缺省为设备的块大小
 *   `block_size`（字节数）；解析结果为 0 时打印错误并返回 VMM_ERR_INVALID；
 * - offset（`argc >= 2`）：若字符串第二个字符为 `x`（即 `0x...` 形式）则用
 *   `strtoull` 按十六进制解析，否则按十进制解析，缺省为 0；
 * - 随后以 128 字节（`BLOCK_DEVICE_DUMP_BUF_SZ`）为粒度循环调用
 *   `vmm_block_device_rw()` 读取，并按每行 8 字节、行首带十六进制地址的格式
 *   打印，末尾不足 8 字节时补换行。
 *
 * @param[in] cdev          接收转储输出的字符设备（终端）
 * @param[in] block_device  目标块设备
 * @param[in] argc          平移后的附加参数个数（0～2）
 * @param[in] argv          平移后的附加参数数组，即 `[length] [offset]`
 * @return 正常或读长度不足提前结束时均返回 VMM_OK；length 为 0 返回
 *         VMM_ERR_INVALID
 *
 * @note 读失败/越界时（`vmm_block_device_rw()` 对越界偏移返回 0）仅打印
 * 错误并跳出循环，函数最终仍返回 VMM_OK；且 `rdsz` 为 `uint64_t` 却以有符号
 * 格式 `%" PRId64 "` 打印。本批为纯注释批次，未修改该代码。
 */
static int cmd_block_device_dump8(vmm_char_device_t *cdev, vmm_block_device_t *block_device, int argc, char *argv[])
{
#define BLOCK_DEVICE_DUMP_BUF_SZ 128 /**< 单次读取并转储的缓冲区大小（字节） */
    uint8_t  data[BLOCK_DEVICE_DUMP_BUF_SZ];
    uint64_t off = 0, count = block_device->block_size;
    uint64_t i, pos, size, rdsz;

    if (argc >= 1) {
        count = strtoul(argv[0], NULL, 10);
    }

    if (!count) {
        vmm_cdev_printf(cdev, "Error, 0 data to read\n");
        return VMM_ERR_INVALID;
    }

    if (argc >= 2) {
        if (argv[1][0] && (argv[1][1] == 'x')) {
            off = strtoull(argv[1], NULL, 16);
        } else {
            off = strtoull(argv[1], NULL, 10);
        }
    }

    pos = 0;

    while (count) {
        size = (count < BLOCK_DEVICE_DUMP_BUF_SZ) ? count : BLOCK_DEVICE_DUMP_BUF_SZ;

        rdsz = vmm_block_device_rw(block_device, VMM_REQUEST_READ, data, off, size);

        if (rdsz != size) {
            vmm_cdev_printf(cdev, "Error, read %" PRId64 " byte(s)\n", rdsz);
            break;
        }

        for (i = 0; i < rdsz; i++) {
            if (pos % 8 == 0) {
                vmm_cdev_printf(cdev, "%" PRIx64 ":", i + off);
            }

            vmm_cdev_printf(cdev, " 0x%02x", data[i]);

            if (pos % 8 == 7) {
                vmm_cdev_printf(cdev, "\n");
            }

            pos++;
        }

        count -= size;
        off += size;
    }

    if (pos % 8 != 0) {
        vmm_cdev_printf(cdev, "\n");
    }

    return VMM_OK;
}

/**
 * @brief `block_device` 命令的分发入口
 *
 * @details 按 `argc` 与 `argv[1]` 分发子命令：
 * - `block_device help`（argc == 2）：打印用法；
 * - `block_device list`（argc == 2）：打印块设备列表表格；
 * - `block_device info <name>`（argc >= 3）：打印名为 `argv[2]` 的设备详情；
 * - `block_device dump8 <name> [length] [offset]`（argc >= 3）：转储设备数据，
 *   额外参数以 `argc - 3`/`argv + 3` 传入。
 *
 * 注意 `argc >= 3` 时先执行 `vmm_block_device_find(argv[2])` 再判断子命令，
 * 设备不存在立即报 VMM_ERR_INVALID；未知子命令（或参数个数不符）统一打印
 * 用法并返回失败。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] argc 命令行参数个数（含命令名本身）
 * @param[in] argv 命令行参数数组
 * @return 成功返回 VMM_OK；设备名找不到返回 VMM_ERR_INVALID；参数不足或
 *         子命令未知返回 VMM_ERR_FAIL
 */
static int cmd_block_device_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    vmm_block_device_t *block_device = NULL;

    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_block_device_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_block_device_list(cdev);
            return VMM_OK;
        }
    } else if (argc >= 3) {
        block_device = vmm_block_device_find(argv[2]);

        if (!block_device) {
            vmm_cdev_printf(cdev, "Error: cannot find block_device %s\n", argv[2]);
            return VMM_ERR_INVALID;
        }

        if (strcmp(argv[1], "info") == 0) {
            return cmd_block_device_info(cdev, block_device);
        } else if (strcmp(argv[1], "dump8") == 0) {
            return cmd_block_device_dump8(cdev, block_device, argc - 3, argv + 3);
        }
    }

    cmd_block_device_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `block_device` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_block_device = {
    .name  = "block_device",                           /**< 命令名称 */
    .desc  = "block device commands",                 /**< 命令描述：块设备命令 */
    .usage = cmd_block_device_usage,                  /**< 用法输出回调 */
    .exec  = cmd_block_device_exec,                   /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 `block_device` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_block_device_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_block_device);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_block_device_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_block_device);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
