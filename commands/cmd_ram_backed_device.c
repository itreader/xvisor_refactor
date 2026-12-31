/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file cmd_ram_backed_device.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ram_backed_device 命令的实现
 *
 * @details 向命令管理器注册 `ram_backed_device` 命令，把一段宿主机物理内存包装成
 *          RAM 后端块设备（RBD）：`help` 打印用法、`list` 列出已有实例、
 *          `create <name> <phys_addr> <phys_size>` 新建实例、
 *          `destroy <name>` 按名称销毁实例。
 *          实例的创建/查找/销毁分别通过 `ram_backed_device_create()`、
 *          `ram_backed_device_find()`、`ram_backed_device_destroy()` 完成，
 *          创建成功时块设备会被注册进块设备子系统。
 *          仅在 `CONFIG_BLOCK_RBD` 打开时才参与构建。
 */

#include <drv/ram_backed_device.h>
#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** @name 模块元信息
 * @{
 */
#define MODULE_DESC      "Command ram_backed_device" /**< 模块描述 */
#define MODULE_AUTHOR    "Anup Patel"                /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                       /**< 模块许可证 */
#define MODULE_IPRIORITY 0                           /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_ram_backed_device_init  /**< 模块入口函数 */
#define MODULE_EXIT      cmd_ram_backed_device_exit  /**< 模块退出函数 */
/** @} */

/**
 * @brief          打印 ram_backed_device 命令的用法
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 *
 * @details 列出 `help`、`list`、`create <name> <phys_addr> <phys_size>`、
 *          `destroy <name>` 四种形式。该函数同时充当 vmm_command_t 的 `usage`
 *          回调，并在参数不合法时由 cmd_ram_backed_device_exec() 调用。
 */
static void cmd_ram_backed_device_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   ram_backed_device help\n");
    vmm_cdev_printf(cdev, "   ram_backed_device list\n");
    vmm_cdev_printf(cdev, "   ram_backed_device create <name> <phys_addr> <phys_size>\n");
    vmm_cdev_printf(cdev, "   ram_backed_device destroy <name>\n");
}

/**
 * @brief          执行 `ram_backed_device list` 子命令，列出全部 RBD 实例
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 *
 * @return         恒返回 VMM_OK
 *
 * @details 打印表头（Name / Physical Address / Physical Size）后，
 *          用 ram_backed_device_count() 取实例总数，按下标 0..count-1 逐个调用
 *          ram_backed_device_get() 取得 `struct ram_backed_device *`：
 *          地址与大小先用 vmm_snprintf() 按 “0x” 加 `PRIPADDR`（本架构下为 16 位
 *          大写十六进制、零填充）格式化成字符串（18 字符，32 字节缓冲足够），
 *          再连同块设备名 `d->block_device->name` 按三列输出；实例数为 0 时只输出
 *          表头与分隔线。本函数只读，不改变任何实例状态。
 *
 * @note `count` 是 `int`，而 ram_backed_device_count() 返回 `uint32_t`；
 *       循环内未对 ram_backed_device_get() 的返回值判空，若在取数量与按下标取项之间
 *       有实例被销毁，将解引用空指针。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_ram_backed_device_list(vmm_char_device_t *cdev)
{
    int                       num, count;               /**< num：当前下标；count：实例总数 */
    char                      addr[32], size[32];       /**< 地址与大小的十六进制显示串 */
    struct ram_backed_device *d;                        /**< 当前下标对应的 RBD 实例 */

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-32s %-22s %-22s\n", "Name", "Physical Address", "Physical Size");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    count = ram_backed_device_count();

    for (num = 0; num < count; num++) {
        d = ram_backed_device_get(num);
        vmm_snprintf(addr, sizeof(addr), "0x%" PRIPADDR, d->addr);
        vmm_snprintf(size, sizeof(size), "0x%" PRIPADDR, d->size);
        vmm_cdev_printf(cdev, " %-32s %-22s %-22s\n", d->block_device->name, addr, size);
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");

    return VMM_OK;
}

/**
 * @brief          以指定名称与物理区间创建一个 RBD 实例
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      name 实例（块设备）名称，由命令行 `argv[2]` 原样传入
 * @param[in]      addr 实例占用的物理起始地址
 * @param[in]      size 实例占用的物理大小（字节）
 *
 * @return         成功返回 VMM_OK 并打印 “Created `name` RBD instance”；
 *                 创建失败打印 “Failed to create `name` RBD instance”
 *                 并返回 VMM_ERR_FAIL
 *
 * @details 调用 ram_backed_device_create()，第 4 个实参固定为 `false`
 *          （即 `ignore_overlap` 为假），因此要求 [addr, addr + size) 整段位于
 *          同一 RAM 内存库内且尚未被占用，由 vmm_host_ram_reserve() 一次性保留；
 *          区间落在库外或已分配页不足时保留失败，创建接口返回 `NULL`。
 *          成功后会分配块设备、把名称与描述写入其中，块大小固定为
 *          RBD_BLOCK_SIZE（512），可用块数为 size 对 512 的整除结果（不足一个块的
 *          尾部字节被舍弃），并创建请求队列、注册块设备，最后把实例挂入 RBD 链表。
 *
 * @note 名称重复不会被拒绝：`name` 只是拷贝进块设备名字段，重复名称会使
 *       ram_backed_device_find() 只命中链表中的第一个实例。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_ram_backed_device_create(vmm_char_device_t *cdev, const char *name, physical_addr_t addr, physical_size_t size)
{
    struct ram_backed_device *d; /**< 新建的 RBD 实例，失败时为 NULL */

    d = ram_backed_device_create(name, addr, size, false);

    if (!d) {
        vmm_cdev_printf(cdev, "Failed to create %s RBD instance\n", name);
        return VMM_ERR_FAIL;
    }

    vmm_cdev_printf(cdev, "Created %s RBD instance\n", name);

    return VMM_OK;
}

/**
 * @brief          按名称销毁一个 RBD 实例
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      name 目标实例名称，由命令行 `argv[2]` 原样传入
 *
 * @return         成功返回 VMM_OK 并打印 “Destroyed `name` RBD instance”；
 *                 按名称找不到实例时打印 “Failed to find `name` RBD instance”
 *                 并返回 VMM_ERR_NOTAVAIL
 *
 * @details 先用 ram_backed_device_find() 在 RBD 链表里按块设备名精确匹配
 *          （`strcmp` 全等，取第一个命中项），再交给 ram_backed_device_destroy()：
 *          该接口把实例从链表摘除、释放保留的物理内存、注销块设备、销毁其请求队列
 *          并释放实例本身，因此返回后 `d` 已失效。
 *          块设备注销时会沿块设备通知链广播注销事件，虚拟磁盘客户端据此把绑定到该
 *          设备的 `virtual_disk->blk` 置空，即绑定关系随之解除。
 */
static int cmd_ram_backed_device_destroy(vmm_char_device_t *cdev, const char *name)
{
    struct ram_backed_device *d = ram_backed_device_find(name); /**< 查找到的目标实例 */

    if (!d) {
        vmm_cdev_printf(cdev, "Failed to find %s RBD instance\n", name);
        return VMM_ERR_NOTAVAIL;
    }

    ram_backed_device_destroy(d);

    vmm_cdev_printf(cdev, "Destroyed %s RBD instance\n", name);

    return VMM_OK;
}

/**
 * @brief          `ram_backed_device` 命令的入口分发
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 参数个数，`argv[0]` 为命令名 `ram_backed_device`
 * @param[in]      argv 参数数组，`argv[1]` 为子命令名
 *
 * @return         `help` 返回 VMM_OK；`list`/`create`/`destroy` 透传各自处理函数的
 *                 返回值；`argc <= 1`、参数个数与子命令要求不符或子命令未知时
 *                 打印用法并返回 VMM_ERR_FAIL
 *
 * @details 各子命令对参数个数的要求（含命令名本身）：
 *          - `help`：只匹配子命令名，不检查 `argc`，多余参数被忽略；
 *          - `list`：必须恰好 2 个参数；
 *          - `create`：必须恰好 5 个参数，即
 *            `ram_backed_device create <name> <phys_addr> <phys_size>`；
 *          - `destroy`：必须恰好 3 个参数，即
 *            `ram_backed_device destroy <name>`。
 *          物理地址与大小用 strtoull(..., 0) 解析，基数自动识别：`0x` 前缀按十六进制、
 *          前导 `0` 按八进制、其余按十进制；非法字符串解析为 0 而不会被检出，
 *          因此 `create foo abc def` 会以地址 0、大小 0 去尝试创建。
 *
 * @note 参数个数不符（例如 `list extra`）会直接落到 `fail` 分支，
 *       不会给出更具体的提示。本批为纯注释批次，未修改该代码。
 */
static int cmd_ram_backed_device_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    physical_addr_t addr; /**< 解析自 argv[3] 的物理起始地址 */
    physical_size_t size; /**< 解析自 argv[4] 的物理大小 */

    if (argc <= 1) {
        goto fail;
    }

    if (strcmp(argv[1], "help") == 0) {
        cmd_ram_backed_device_usage(cdev);
        return VMM_OK;
    } else if ((strcmp(argv[1], "list") == 0) && (argc == 2)) {
        return cmd_ram_backed_device_list(cdev);
    } else if ((strcmp(argv[1], "create") == 0) && (argc == 5)) {
        addr = (physical_addr_t)strtoull(argv[3], NULL, 0);
        size = (physical_size_t)strtoull(argv[4], NULL, 0);
        return cmd_ram_backed_device_create(cdev, argv[2], addr, size);
    } else if ((strcmp(argv[1], "destroy") == 0) && (argc == 3)) {
        return cmd_ram_backed_device_destroy(cdev, argv[2]);
    }

fail:
    cmd_ram_backed_device_usage(cdev);
    return VMM_ERR_FAIL;
}

/**
 * @brief ram_backed_device 命令的注册描述表
 *
 * @details `name` 为命令名 `ram_backed_device`，`desc` 为 `help` 列表中的说明，
 *          `usage`/`exec` 指向本文件的用法输出与分发入口；
 *          `head` 链表节点由命令管理器注册时初始化。
 */
static vmm_command_t cmd_ram_backed_device = {
    .name  = "ram_backed_device",
    .desc  = "ram backed block device commands",
    .usage = cmd_ram_backed_device_usage,
    .exec  = cmd_ram_backed_device_exec,
};

/**
 * @brief          模块初始化：把 ram_backed_device 命令注册进命令管理器
 *
 * @return         透传 vmm_command_manager_register_cmd() 的返回值：
 *                 VMM_OK 表示成功，VMM_ERR_INVALID 表示同名命令已存在
 */
static int __init cmd_ram_backed_device_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_ram_backed_device);
}

/**
 * @brief          模块退出：从命令管理器注销 ram_backed_device 命令
 *
 * @details 注销返回值被忽略，卸载路径上命令必然处于已注册状态。
 *          已创建的 RBD 实例不会因命令注销而被销毁。
 */
static void __exit cmd_ram_backed_device_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_ram_backed_device);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
