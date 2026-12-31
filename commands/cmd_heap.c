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
 * @file cmd_heap.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief heap 命令的实现
 *
 * @details 向命令管理器注册名为 `heap` 的命令，用于查看虚拟机监视器两块内存池
 *          （普通堆 `normal_heap` 与 DMA 堆 `dma_heap`）的状态：总大小、管理元数据
 *          （house-keeping）大小、已用与空闲大小，以及伙伴分配器各分组（bin）的
 *          空闲块分布。
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_version.h>

#define MODULE_DESC      "Command heap"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_heap_init
#define MODULE_EXIT      cmd_heap_exit

/**
 * @brief 输出 heap 命令的用法提示
 *
 * @param[in] cdev 接收用法文本的字符设备（终端）
 *
 * @details 逐行列出五个子命令：`heap help`、`heap info`、`heap state`、
 *          `heap dma_info`、`heap dma_state`。
 */
static void cmd_heap_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   heap help\n");
    vmm_cdev_printf(cdev, "   heap info\n");
    vmm_cdev_printf(cdev, "   heap state\n");
    vmm_cdev_printf(cdev, "   heap dma_info\n");
    vmm_cdev_printf(cdev, "   heap dma_state\n");
}

/**
 * @brief 按统一格式打印一个堆的容量与使用情况
 *
 * @param[in] cdev       输出统计文本的字符设备（终端）
 * @param[in] is_normal  为 `TRUE` 表示普通堆（管理元数据区位于堆内），`FALSE` 表示
 *                       DMA 堆（管理元数据区由普通堆另行分配）
 * @param[in] heap_va    堆起始虚拟地址
 * @param[in] heap_sz    堆总大小（字节）
 * @param[in] heap_hksz  管理元数据（house-keeping）大小（字节）
 * @param[in] heap_freesz 当前空闲大小（字节）
 * @return 成功返回 `VMM_OK`；`heap_va` 无法翻译为物理地址时透传
 *         `vmm_host_virtualAddr_to_physicalAddr()` 的错误码，并打印失败提示
 *
 * @details 已用大小按 `is_normal` 区分：普通堆为 `heap_sz - heap_hksz - heap_freesz`
 *          （元数据与可用内存同属堆内），DMA 堆为 `heap_sz - heap_freesz`。
 *          输出依次为起始虚拟地址、起始物理地址、元数据大小、已用大小、空闲大小、
 *          总大小；字节数换算为 KB 时采用 `(字节数 * 1000) >> 10` 的定点写法，
 *          即以 1000 倍精度保留 3 位小数，再分别用 `udiv64()`/`umod64()` 拆出整数与
 *          小数部分。
 *
 * @note DMA 堆的元数据实际占用的是普通堆内存，因此 `dma_info` 打印的元数据大小并不
 *       包含在 DMA 堆自身用量内，这是 `is_normal` 分支存在的原因。
 */
static int heap_info(vmm_char_device_t *cdev, bool is_normal, virtual_addr_t heap_va, uint64_t heap_sz, uint64_t heap_hksz, uint64_t heap_freesz)
{
    int             rc;
    physical_addr_t heap_pa;
    uint64_t        pre, heap_usesz;

    if (is_normal) {
        heap_usesz = heap_sz - heap_hksz - heap_freesz;
    } else {
        heap_usesz = heap_sz - heap_freesz;
    }

    if ((rc = vmm_host_virtualAddr_to_physicalAddr(heap_va, &heap_pa))) {
        vmm_cdev_printf(cdev, "Error: Failed to get heap base PA\n");
        return rc;
    }

    vmm_cdev_printf(cdev, "Base Virtual Addr  : ");
    vmm_cdev_printf(cdev, "0x%" PRIADDR "\n", heap_va);

    vmm_cdev_printf(cdev, "Base Physical Addr : ");
    vmm_cdev_printf(cdev, "0x%" PRIPADDR "\n", heap_pa);

    pre = 1000; /* Division correct upto 3 decimal points */

    vmm_cdev_printf(cdev, "House-Keeping Size : ");
    heap_hksz = (heap_hksz * pre) >> 10;
    vmm_cdev_printf(cdev, "%" PRId64 ".%03" PRId64 " KB\n", udiv64(heap_hksz, pre), umod64(heap_hksz, pre));

    vmm_cdev_printf(cdev, "Used Space Size    : ");
    heap_usesz = (heap_usesz * pre) >> 10;
    vmm_cdev_printf(cdev, "%" PRId64 ".%03" PRId64 " KB\n", udiv64(heap_usesz, pre), umod64(heap_usesz, pre));

    vmm_cdev_printf(cdev, "Free Space Size    : ");
    heap_freesz = (heap_freesz * pre) >> 10;
    vmm_cdev_printf(cdev, "%" PRId64 ".%03" PRId64 " KB\n", udiv64(heap_freesz, pre), umod64(heap_freesz, pre));

    vmm_cdev_printf(cdev, "Total Size         : ");
    heap_sz = (heap_sz * pre) >> 10;
    vmm_cdev_printf(cdev, "%" PRId64 ".%03" PRId64 " KB\n", udiv64(heap_sz, pre), umod64(heap_sz, pre));

    return VMM_OK;
}

/**
 * @brief 打印普通堆（normal heap）的容量与使用情况
 *
 * @param[in] cdev 输出统计文本的字符设备（终端）
 * @return 透传 `heap_info()` 的返回值：成功 `VMM_OK`，物理地址翻译失败时返回错误码
 *
 * @details 数据全部取自 `vmm_heap.c` 中的普通堆：起始虚拟地址、总大小、
 *          管理元数据大小（初始化为总大小的 1/8）以及由伙伴分配器统计的空闲大小。
 */
static int cmd_heap_info(vmm_char_device_t *cdev)
{
    return heap_info(cdev, TRUE, vmm_normal_heap_start_va(), vmm_normal_heap_size(), vmm_normal_heap_hksize(), vmm_normal_heap_free_size());
}

/**
 * @brief 打印普通堆的伙伴分配器分组状态
 *
 * @param[in] cdev 输出状态文本的字符设备（终端）
 * @return 透传 `vmm_normal_heap_print_state()` 的返回值，当前实现恒为 `VMM_OK`
 *
 * @details 由内核按 `HEAP_MIN_BIN`～`HEAP_MAX_BIN` 逐个分组（块大小为 2 的幂，
 *          分别以 B/K/M 为单位显示）打印该分组中的空闲区（area）个数与空闲块个数，
 *          末尾以 `Buddy Areas: N free out of M` 的形式打印伙伴分配器空闲元数据区数
 *          与元数据区总数。
 */
static int cmd_heap_state(vmm_char_device_t *cdev)
{
    return vmm_normal_heap_print_state(cdev);
}

/**
 * @brief 打印 DMA 堆的容量与使用情况
 *
 * @param[in] cdev 输出统计文本的字符设备（终端）
 * @return 透传 `heap_info()` 的返回值：成功 `VMM_OK`，物理地址翻译失败时返回错误码
 *
 * @details 与 `cmd_heap_info()` 相同的格式，但数据取自 DMA 堆，并以 `is_normal`
 *          为 `FALSE` 调用 `heap_info()`，即已用大小不扣除元数据大小（DMA 堆的
 *          元数据由普通堆分配，不在堆自身范围内）。
 */
static int cmd_heap_dma_info(vmm_char_device_t *cdev)
{
    return heap_info(cdev, FALSE, vmm_dma_heap_start_va(), vmm_dma_heap_size(), vmm_dma_heap_hksize(), vmm_dma_heap_free_size());
}

/**
 * @brief 打印 DMA 堆的伙伴分配器分组状态
 *
 * @param[in] cdev 输出状态文本的字符设备（终端）
 * @return 透传 `vmm_dma_heap_print_state()` 的返回值，当前实现恒为 `VMM_OK`
 *
 * @details 与 `cmd_heap_state()` 输出格式一致，标题显示为 "DMA Heap ..."，
 *          统计对象是 DMA 堆的伙伴分配器。
 */
static int cmd_heap_dma_state(vmm_char_device_t *cdev)
{
    return vmm_dma_heap_print_state(cdev);
}

/**
 * @brief heap 命令的执行入口：按子命令分发堆状态查询
 *
 * @param[in] cdev  输出结果的字符设备（终端）
 * @param[in] argc  参数个数（含命令名），必须恰好为 2，即只允许一个子命令
 * @param[in] argv  参数数组，`argv[1]` 为子命令名字符串，与字面量用 `strcmp()`
 *                  精确比较（区分大小写，不接受缩写）
 * @return 子命令成功时透传其返回值；子命令缺失、拼写错误或带额外参数时打印用法并
 *         返回 `VMM_ERR_FAIL`
 *
 * @details 支持的子命令（均要求 `argc == 2`）：
 *          - `help`：仅调用 `cmd_heap_usage()` 打印用法，返回 `VMM_OK`；
 *          - `info`：`cmd_heap_info()`，普通堆的容量/用量汇总；
 *          - `state`：`cmd_heap_state()`，普通堆各分组的空闲块分布；
 *          - `dma_info`：`cmd_heap_dma_info()`，DMA 堆的容量/用量汇总；
 *          - `dma_state`：`cmd_heap_dma_state()`，DMA 堆各分组的空闲块分布。
 *
 * @note 子命令之外不接受任何选项，数字参数在此命令中不存在（无需 `atoi()` 解析）。
 *       `heap`（`argc == 1`）与 `heap foo bar` 都会落入统一的失败分支：打印用法并
 *       返回 `VMM_ERR_FAIL`。
 */
static int cmd_heap_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_heap_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "info") == 0) {
            return cmd_heap_info(cdev);
        } else if (strcmp(argv[1], "state") == 0) {
            return cmd_heap_state(cdev);
        } else if (strcmp(argv[1], "dma_info") == 0) {
            return cmd_heap_dma_info(cdev);
        } else if (strcmp(argv[1], "dma_state") == 0) {
            return cmd_heap_dma_state(cdev);
        }
    }

    cmd_heap_usage(cdev);
    return VMM_ERR_FAIL;
}

/**
 * @brief heap 命令的描述结构
 *
 * @details 由 `cmd_heap_init()` 注册、`cmd_heap_exit()` 注销。
 */
static vmm_command_t cmd_heap = {
    .name  = "heap",            /**< 命令名，即命令行上输入的 `heap` */
    .desc  = "show heap status", /**< 在 help 列表中显示的一行描述 */
    .usage = cmd_heap_usage,     /**< 用法输出回调 */
    .exec  = cmd_heap_exec,      /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 heap 命令
 * @return 成功返回 `VMM_OK`；命令管理器报告重名等错误时返回对应错误码
 */
static int __init cmd_heap_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_heap);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_heap_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_heap);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
