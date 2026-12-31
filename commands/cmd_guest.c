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
 * @file cmd_guest.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief guest 命令的实现
 * @details 注册 `guest` 命令，用于查询与控制客户机（guest）：列出客户机、
 *          按设备树（device tree）`/guests` 节点创建/销毁客户机、
 *          复位/唤醒（kick）/暂停/恢复/停止客户机，以及转储客户机物理
 *          内存和查看内存/IO 区域（region）映射。命令入口为
 *          `cmd_guest_exec`。
 */

#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_host_address_space.h>
#include <vmm_manager.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command guest"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_guest_init
#define MODULE_EXIT      cmd_guest_exit

/**
 * @brief 打印 guest 命令的使用帮助
 * @param[in] cdev 输出到的虚拟字符设备（命令栈绑定的终端设备）
 * @details 逐行列出 `guest` 的所有子命令用法：help、list、create、
 *          destroy、reset、kick、pause、resume、halt、dumpmem、
 *          region_list、region，并说明 `<guest_name>` 取自设备树
 *          `/guests` 节点下的子节点名。
 */
static void cmd_guest_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   guest help\n");
    vmm_cdev_printf(cdev, "   guest list\n");
    vmm_cdev_printf(cdev, "   guest create  <guest_name>\n");
    vmm_cdev_printf(cdev, "   guest destroy <guest_name>\n");
    vmm_cdev_printf(cdev, "   guest reset   <guest_name>\n");
    vmm_cdev_printf(cdev, "   guest kick    <guest_name>\n");
    vmm_cdev_printf(cdev, "   guest pause   <guest_name>\n");
    vmm_cdev_printf(cdev, "   guest resume  <guest_name>\n");
    vmm_cdev_printf(cdev, "   guest halt    <guest_name>\n");
    vmm_cdev_printf(
        cdev, "   guest dumpmem <guest_name> <guest_physical_addr> "
              "[mem_sz]\n");
    vmm_cdev_printf(cdev, "   guest region_list <guest_name>\n");
    vmm_cdev_printf(cdev, "   guest region  <guest_name> <guest_physical_addr>\n");
    vmm_cdev_printf(cdev, "Note:\n");
    vmm_cdev_printf(
        cdev, "   <guest_name> = node name under /guests "
              "device tree node\n");
}

/**
 * @brief 客户机列表遍历回调（供 `guest list` 使用）
 * @param[in] guest 当前被遍历到的客户机（guest）
 * @param[in] private 私有数据，实际为输出用的虚拟字符设备指针
 * @return 固定返回 `VMM_OK`，即从不提前终止遍历
 * @details 先取客户机节点在设备树（device tree）中的路径，取路径失败时
 *          以 `----- (error N)` 占位；随后按
 *          ID、名称、字节序（big/little）、设备树路径的顺序打印一行记录。
 */
static int guest_list_iter(struct vmm_guest *guest, void *private)
{
    int                rc;
    char               path[256];
    vmm_char_device_t *cdev = private;

    rc                      = vmm_device_tree_getpath(path, sizeof(path), guest->node);

    if (rc) {
        vmm_snprintf(path, sizeof(path), "----- (error %d)", rc);
    }

    vmm_cdev_printf(cdev, " %-6d %-17s %-13s %-39s\n", guest->id, guest->name, (guest->is_big_endian) ? "big" : "little", path);

    return VMM_OK;
}

/**
 * @brief 打印全部客户机的列表（对应 `guest list`）
 * @param[in] cdev 输出到的虚拟字符设备
 * @details 打印表格头尾分隔线与列名（ID/Name/Endianness/Device Path），
 *          再通过 `vmm_manager_guest_iterate` 对每个客户机调用
 *          `guest_list_iter` 输出一行。
 */
static void cmd_guest_list(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "---------------------------------------\n");
    vmm_cdev_printf(cdev, " %-6s %-17s %-13s %-39s\n", "ID ", "Name", "Endianness", "Device Path");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "---------------------------------------\n");
    vmm_manager_guest_iterate(guest_list_iter, cdev);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "---------------------------------------\n");
}

/**
 * @brief 按设备树节点创建客户机（对应 `guest create <guest_name>`）
 * @param[in] cdev 输出用到的虚拟字符设备（打印成败信息）
 * @param[in] name 客户机名，即 `/guests` 节点下的子节点名
 * @return 成功返回 `VMM_OK`；节点不存在或创建失败返回 `VMM_ERR_FAIL`
 * @details 在 `/guests` 节点下查找名为 name 的子节点（取到父节点后即
 *          释放其引用；若 `/guests` 本身不存在，`vmm_device_tree_getchild`
 *          对空父节点返回 NULL，同样走“找不到节点”分支），随后调用
 *          `vmm_manager_guest_create` 创建客户机并释放节点引用，
 *          在终端打印 Created/Failed to create。
 */
static int cmd_guest_create(vmm_char_device_t *cdev, const char *name)
{
    struct vmm_guest       *guest = NULL;
    vmm_device_tree_node_t *pnode = NULL;
    vmm_device_tree_node_t *node  = NULL;

    pnode                         = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_GUESTINFO_NODE_NAME);
    node                          = vmm_device_tree_getchild(pnode, name);
    vmm_device_tree_dref_node(pnode);

    if (!node) {
        vmm_cdev_printf(
            cdev, "Error: failed to find %s node under %s\n", name, VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_GUESTINFO_NODE_NAME);
        return VMM_ERR_FAIL;
    }

    guest = vmm_manager_guest_create(node);
    vmm_device_tree_dref_node(node);

    if (!guest) {
        vmm_cdev_printf(cdev, "%s: Failed to create\n", name);
        return VMM_ERR_FAIL;
    }

    vmm_cdev_printf(cdev, "%s: Created\n", name);

    return VMM_OK;
}

/**
 * @brief 销毁指定客户机（对应 `guest destroy <guest_name>`）
 * @param[in] cdev 输出用到的虚拟字符设备（打印成败信息）
 * @param[in] name 客户机名
 * @return 客户机不存在返回 `VMM_ERR_NOTAVAIL`；否则透传
 *         `vmm_manager_guest_destroy` 的返回值（成功为 `VMM_OK`）
 * @details 先按名字查找客户机，调用 `vmm_manager_guest_destroy` 复位并
 *          释放其全部资源（VCPU、地址空间、体系结构上下文等），
 *          按结果打印 Destroyed 或 Failed to destroy。
 */
static int cmd_guest_destroy(vmm_char_device_t *cdev, const char *name)
{
    int               ret;
    struct vmm_guest *guest = vmm_manager_guest_find(name);

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest\n");
        return VMM_ERR_NOTAVAIL;
    }

    if ((ret = vmm_manager_guest_destroy(guest))) {
        vmm_cdev_printf(cdev, "%s: Failed to destroy\n", name);
    } else {
        vmm_cdev_printf(cdev, "%s: Destroyed\n", name);
    }

    return ret;
}

/**
 * @brief 复位指定客户机（对应 `guest reset <guest_name>`）
 * @param[in] cdev 输出用到的虚拟字符设备（打印成败信息）
 * @param[in] name 客户机名
 * @return 客户机不存在返回 `VMM_ERR_NOTAVAIL`；否则透传
 *         `vmm_manager_guest_reset` 的返回值（成功为 `VMM_OK`）
 * @details 先按名字查找客户机，再请求管理器将其复位到初始状态，
 *          按结果打印 Reset 或 Failed to reset。
 */
static int cmd_guest_reset(vmm_char_device_t *cdev, const char *name)
{
    int               ret;
    struct vmm_guest *guest = vmm_manager_guest_find(name);

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest\n");
        return VMM_ERR_NOTAVAIL;
    }

    if ((ret = vmm_manager_guest_reset(guest))) {
        vmm_cdev_printf(cdev, "%s: Failed to reset\n", name);
    } else {
        vmm_cdev_printf(cdev, "%s: Reset\n", name);
    }

    return ret;
}

/**
 * @brief 启动（踢跑）指定客户机（对应 `guest kick <guest_name>`）
 * @param[in] cdev 输出用到的虚拟字符设备（打印成败信息）
 * @param[in] name 客户机名
 * @return 客户机不存在返回 `VMM_ERR_NOTAVAIL`；否则透传
 *         `vmm_manager_guest_kick` 的返回值（成功为 `VMM_OK`）
 * @details 管理器侧对该客户机的全部虚拟 CPU 逐个执行 kick，任一步失败即返回错误码；
 *          按结果打印 Kicked 或 Failed to kick。
 */
static int cmd_guest_kick(vmm_char_device_t *cdev, const char *name)
{
    int               ret;
    struct vmm_guest *guest = vmm_manager_guest_find(name);

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest\n");
        return VMM_ERR_NOTAVAIL;
    }

    if ((ret = vmm_manager_guest_kick(guest))) {
        vmm_cdev_printf(cdev, "%s: Failed to kick\n", name);
    } else {
        vmm_cdev_printf(cdev, "%s: Kicked\n", name);
    }

    return ret;
}

/**
 * @brief 挂起指定客户机（对应 `guest pause <guest_name>`）
 * @param[in] cdev 输出用到的虚拟字符设备（打印成败信息）
 * @param[in] name 客户机名
 * @return 客户机不存在返回 `VMM_ERR_NOTAVAIL`；否则透传
 *         `vmm_manager_guest_pause` 的返回值（成功为 `VMM_OK`）
 * @details 暂停该客户机全部虚拟 CPU 的执行，可再用 `guest resume` 恢复；
 *          按结果打印 Paused 或 Failed to pause。
 */
static int cmd_guest_pause(vmm_char_device_t *cdev, const char *name)
{
    int               ret;
    struct vmm_guest *guest = vmm_manager_guest_find(name);

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest\n");
        return VMM_ERR_NOTAVAIL;
    }

    if ((ret = vmm_manager_guest_pause(guest))) {
        vmm_cdev_printf(cdev, "%s: Failed to pause\n", name);
    } else {
        vmm_cdev_printf(cdev, "%s: Paused\n", name);
    }

    return ret;
}

/**
 * @brief 恢复被挂起的客户机（对应 `guest resume <guest_name>`）
 * @param[in] cdev 输出用到的虚拟字符设备（打印成败信息）
 * @param[in] name 客户机名
 * @return 客户机不存在返回 `VMM_ERR_NOTAVAIL`；否则透传
 *         `vmm_manager_guest_resume` 的返回值（成功为 `VMM_OK`）
 * @details 与 `cmd_guest_pause()` 成对，重新允许该客户机的虚拟 CPU 运行；
 *          按结果打印 Resumed 或 Failed to resume。
 */
static int cmd_guest_resume(vmm_char_device_t *cdev, const char *name)
{
    int               ret;
    struct vmm_guest *guest = vmm_manager_guest_find(name);

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest\n");
        return VMM_ERR_NOTAVAIL;
    }

    if ((ret = vmm_manager_guest_resume(guest))) {
        vmm_cdev_printf(cdev, "%s: Failed to resume\n", name);
    } else {
        vmm_cdev_printf(cdev, "%s: Resumed\n", name);
    }

    return ret;
}

/**
 * @brief 停机指定客户机（对应 `guest halt <guest_name>`）
 * @param[in] cdev 输出用到的虚拟字符设备（打印成败信息）
 * @param[in] name 客户机名
 * @return 客户机不存在返回 `VMM_ERR_NOTAVAIL`；否则透传
 *         `vmm_manager_guest_halt` 的返回值（成功为 `VMM_OK`）
 * @details 请求客户机停止运行（不释放资源，区别于 `guest destroy`）；
 *          按结果打印 Halted 或 Failed to halt。
 */
static int cmd_guest_halt(vmm_char_device_t *cdev, const char *name)
{
    int               ret;
    struct vmm_guest *guest = vmm_manager_guest_find(name);

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest\n");
        return VMM_ERR_NOTAVAIL;
    }

    if ((ret = vmm_manager_guest_halt(guest))) {
        vmm_cdev_printf(cdev, "%s: Failed to halt\n", name);
    } else {
        vmm_cdev_printf(cdev, "%s: Halted\n", name);
    }

    return ret;
}

/**
 * @brief 以十六进制转储客户机物理地址空间的一段内容（对应 `guest dumpmem <guest_name> <gaddr> [size]`）
 *
 * @details 先把 `len` 向上对齐到 16 字节，打印待转储的地址区间，然后每次用
 *          `vmm_guest_memory_read(..., FALSE)`（非阻塞、不做 guest 侧同步）读 16 字节，
 *          按 4 个 32 位字输出 `0x地址: w0 w1 w2 w3`，读完一行就推进地址与计数。
 *
 * @param[in]  cdev                 输出用到的虚拟字符设备
 * @param[in]  name                 客户机名
 * @param[in]  guest_physical_addr  客户机物理起始地址（逐行递增，函数内自行推进）
 * @param[in]  len                  期望转储的字节数（会被向上取整到 16 的倍数）
 * @return 客户机不存在返回 `VMM_ERR_NOTAVAIL`；完整转储完对齐后的长度返回 `VMM_OK`，
 *         中途单次读取不足 16 字节（地址未映射或越界）则提前结束并返回 `VMM_ERR_FAIL`
 *
 * @note 输出把缓冲区当作小端/本机序的 uint32_t 数组解读，不做字节序转换。
 */
static int cmd_guest_dumpmem(vmm_char_device_t *cdev, const char *name, physical_addr_t guest_physical_addr, uint32_t len)
{
#define BYTES_PER_LINE 16
    uint8_t           buf[BYTES_PER_LINE];
    uint32_t          total_loaded = 0, loaded = 0, *mem;
    struct vmm_guest *guest = vmm_manager_guest_find(name);

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest\n");
        return VMM_ERR_NOTAVAIL;
    }

    len = (len + (BYTES_PER_LINE - 1)) & ~(BYTES_PER_LINE - 1);

    vmm_cdev_printf(cdev, "%s physical memory ", name);
    vmm_cdev_printf(cdev, "0x%" PRIPADDR " - 0x%" PRIPADDR ":\n", guest_physical_addr, (guest_physical_addr + len));

    while (total_loaded < len) {
        loaded = vmm_guest_memory_read(guest, guest_physical_addr, buf, BYTES_PER_LINE, FALSE);

        if (loaded != BYTES_PER_LINE) {
            break;
        }

        mem = (uint32_t *)buf;
        vmm_cdev_printf(cdev, "0x%" PRIPADDR ":", guest_physical_addr);
        vmm_cdev_printf(cdev, " %08x %08x %08x %08x\n", mem[0], mem[1], mem[2], mem[3]);
        guest_physical_addr += BYTES_PER_LINE;
        total_loaded += BYTES_PER_LINE;
    }

#undef BYTES_PER_LINE

    if (total_loaded == len) {
        return VMM_OK;
    }

    return VMM_ERR_FAIL;
}

/**
 * @brief 打印客户机区域中的一条映射（`vmm_guest_iterate_mapping()` 的回调）
 *
 * @details 把映射长度用 `u64_to_size_str()` 格式化为人类可读大小，输出缩进的
 *          `客户机物理地址 => 主机物理地址 (大小)` 一行。
 *
 * @param[in] guest                所属客户机（未使用）
 * @param[in] reg                  所属区域（未使用）
 * @param[in] guest_physical_addr  该映射在客户机地址空间的起始地址
 * @param[in] hphys_addr           对应的主机物理起始地址
 * @param[in] phys_size            该映射覆盖的字节数
 * @param[in] private              迭代时透传的私有数据，此处为输出用的字符设备
 */
static void cmd_guest_print_region_mapping(
    struct vmm_guest *guest, struct vmm_region *reg, physical_addr_t guest_physical_addr, physical_addr_t hphys_addr, physical_size_t phys_size,
    void *private)
{
    char               str[16];
    vmm_char_device_t *cdev = private;

    str[0]                  = '\0';
    u64_to_size_str(phys_size, str, sizeof(str));
    vmm_cdev_printf(cdev, "\t0x%" PRIPADDR " => 0x%" PRIPADDR " (%s)\n", guest_physical_addr, hphys_addr, str);
}

/**
 * @brief 打印客户机某个区域（region）的完整信息及其全部映射
 *
 * @details 依次输出区域节点名、（当 `reg->device_emulate_private` 及其 `emu` 非空时的）
 *          模拟器名、客户机物理起始地址、由 `VMM_REGION_GPHYS_TO_APHYS()` 换算出的
 *          别名物理地址、物理大小（`u64_to_size_str()` 格式化）、flags、
 *          对齐阶、映射阶、映射条数，最后用 `vmm_guest_iterate_mapping()` 逐条打印映射，
 *          末尾补一个空行。
 *
 * @param[in] guest    区域所属客户机，用于遍历其映射
 * @param[in] reg      待打印的区域
 * @param[in] private  迭代时透传的私有数据，此处为输出用的字符设备
 *
 * @note 既可作为 `vmm_guest_iterate_region()` 的回调（private 为 cdev），
 *       也可由 `cmd_guest_region()` 直接调用。
 */
static void cmd_guest_print_region(struct vmm_guest *guest, struct vmm_region *reg, void *private)
{
    char                  str[16];
    vmm_emulate_device_t *emudev;
    vmm_char_device_t    *cdev = private;

    vmm_cdev_printf(cdev, "Region node name             : %s\n", VMM_REGION_NAME(reg));

    emudev = reg->device_emulate_private;

    if (emudev && emudev->emu) {
        vmm_cdev_printf(cdev, "Region emulator name         : %s\n", emudev->emu->name);
    }

    vmm_cdev_printf(cdev, "Region guest physical address: 0x%" PRIPADDR "\n", VMM_REGION_GPHYS_START(reg));

    vmm_cdev_printf(cdev, "Region alias physical address: 0x%" PRIPADDR "\n", VMM_REGION_GPHYS_TO_APHYS(reg, VMM_REGION_GPHYS_START(reg)));

    str[0] = '\0';
    u64_to_size_str(VMM_REGION_PHYS_SIZE(reg), str, sizeof(str));
    vmm_cdev_printf(cdev, "Region physical size         : %s\n", str);

    vmm_cdev_printf(cdev, "Region flags                 : 0x%08x\n", VMM_REGION_FLAGS(reg));

    vmm_cdev_printf(cdev, "Region align order           : %u\n", VMM_REGION_ALIGN_ORDER(reg));

    vmm_cdev_printf(cdev, "Region map order             : %u\n", VMM_REGION_MAP_ORDER(reg));

    vmm_cdev_printf(cdev, "Region maps count            : %u\n", VMM_REGION_MAPS_COUNT(reg));

    vmm_cdev_printf(cdev, "Region mappings              :\n");

    vmm_guest_iterate_mapping(guest, reg, cmd_guest_print_region_mapping, cdev);

    vmm_cdev_printf(cdev, "\n");
}

/**
 * @brief 列出指定客户机的全部内存区域（对应 `guest region_list <guest_name>`）
 * @param[in] cdev 输出用到的虚拟字符设备
 * @param[in] name 客户机名
 * @return 客户机不存在返回 `VMM_ERR_NOTAVAIL`；否则固定返回 `VMM_OK`
 *
 * @details 调用 `vmm_guest_iterate_region(guest, 0x0, cmd_guest_print_region, cdev)`。
 * @note 传入的区域标志掩码为 0：`vmm_guest_iterate_region()` 只在掩码含
 *       VMM_REGION_IO 时才走 IO 树，因此掩码 0 实际遍历的是**内存区域树**，
 *       而 `(reg->flags & 0) == 0` 恒成立，即该树中的所有区域都会被打印，
 *       IO 区域不会出现在结果里。属代码现状，本批仅登记不改。
 */
static int cmd_guest_region_list(vmm_char_device_t *cdev, const char *name)
{
    struct vmm_guest *guest = vmm_manager_guest_find(name);

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest\n");
        return VMM_ERR_NOTAVAIL;
    }

    vmm_guest_iterate_region(guest, 0x0, cmd_guest_print_region, cdev);

    return VMM_OK;
}

/**
 * @brief 打印覆盖给定客户机物理地址的那个区域（对应 `guest region <guest_name> <gaddr>`）
 *
 * @details 先在内存区域树中按 `VMM_REGION_MEMORY` 查找该地址所属区域，找不到再按
 *          `VMM_REGION_IO` 在 IO 区域树中查找，命中后交给
 *          `cmd_guest_print_region()` 打印明细。
 *
 * @param[in] cdev                输出用到的虚拟字符设备
 * @param[in] name                客户机名
 * @param[in] guest_physical_addr 待查询的客户机物理地址
 * @return 客户机不存在返回 `VMM_ERR_NOTAVAIL`；两类区域树都未命中返回 `VMM_ERR_FAIL`；
 *         命中并打印返回 `VMM_OK`
 *
 * @note 未命中时打印的是 "Memory region not found"，即使实际也查过 IO 树。
 */
static int cmd_guest_region(vmm_char_device_t *cdev, const char *name, physical_addr_t guest_physical_addr)
{
    struct vmm_guest  *guest = vmm_manager_guest_find(name);
    struct vmm_region *reg   = NULL;

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest\n");
        return VMM_ERR_NOTAVAIL;
    }

    reg = vmm_guest_find_region(guest, guest_physical_addr, VMM_REGION_MEMORY, FALSE);

    if (!reg) {
        reg = vmm_guest_find_region(guest, guest_physical_addr, VMM_REGION_IO, FALSE);
    }

    if (!reg) {
        vmm_cdev_printf(cdev, "Memory region not found\n");
        return VMM_ERR_FAIL;
    }

    cmd_guest_print_region(guest, reg, cdev);

    return VMM_OK;
}

/**
 * @brief 解析 dumpmem / region 子命令的地址与长度参数
 *
 * @details 从 argv[3] 以 `strtoull(..., 0)` 自动识别进制解出起始地址；若存在
 *          argv[4] 则同样解出长度，否则长度缺省为 64 字节。
 *
 * @param[in]  cdev      输出用到的虚拟字符设备（参数不足时打印错误与用法）
 * @param[in]  argc      参数个数（含命令名）
 * @param[in]  argv      参数数组，argv[3] 为地址串、argv[4] 为可选长度串
 * @param[out] src_addr  解析出的客户机物理起始地址
 * @param[out] size      解析出的字节数（未提供时为 64）
 * @return argc<4 时打印 "Insufficient argument" 与用法并返回 `VMM_ERR_FAIL`；否则返回 `VMM_OK`
 *
 * @note 两个输出参数都直接写入，调用前需保证非空；`*size` 用 physical_size_t
 *       写入但形参声明为 uint32_t*，长度大于 4GB 会被截断。
 */
static int cmd_guest_param(vmm_char_device_t *cdev, int argc, char **argv, physical_addr_t *src_addr, uint32_t *size)
{
    if (argc < 4) {
        vmm_cdev_printf(
            cdev, "Error: Insufficient argument for "
                  "command dumpmem.\n");
        cmd_guest_usage(cdev);
        return VMM_ERR_FAIL;
    }

    *src_addr = (physical_addr_t)strtoull(argv[3], NULL, 0);

    if (argc > 4) {
        *size = (physical_size_t)strtoull(argv[4], NULL, 0);
    } else {
        *size = 64;
    }

    return VMM_OK;
}

/**
 * @brief guest 命令入口：解析子命令并分发到对应的客户机管理动作
 *
 * @details 用法为 `guest help|list` 或 `guest <subcmd> <guest_name> [args]`。
 *          argc==2 时只接受 `help`（打印用法）与 `list`（列出全部客户机）；
 *          argc<3 直接打印用法并失败返回。其余子命令按整词匹配分发：
 *          create/destroy/reset/kick/pause/resume/halt/region_list 只需客户机名，
 *          dumpmem 与 region 先用 `cmd_guest_param()` 解出地址（和长度）再调用
 *          `cmd_guest_dumpmem()` / `cmd_guest_region()`；未匹配到的子命令打印用法。
 *
 * @param[in] cdev  执行命令的字符设备
 * @param[in] argc  参数个数（含命令名 "guest"）
 * @param[in] argv  参数数组，argv[1] 为子命令、argv[2] 为客户机名
 * @return 透传各子命令处理函数的返回值；参数不足或子命令未知时打印用法并返回
 *         `VMM_ERR_FAIL`；`guest help` 与 `guest list` 返回 `VMM_OK`
 *
 * @note `region` 子命令解析出的 size 未被使用，只用 src_addr。
 * @note 函数末尾的 `return VMM_OK` 位于 if/else 全分支之后，实际不可达。
 */
static int cmd_guest_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    int             ret = VMM_OK;
    uint32_t        size;
    physical_addr_t src_addr;

    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_guest_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_guest_list(cdev);
            return VMM_OK;
        }
    }

    if (argc < 3) {
        cmd_guest_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (strcmp(argv[1], "create") == 0) {
        return cmd_guest_create(cdev, argv[2]);
    } else if (strcmp(argv[1], "destroy") == 0) {
        return cmd_guest_destroy(cdev, argv[2]);
    } else if (strcmp(argv[1], "reset") == 0) {
        return cmd_guest_reset(cdev, argv[2]);
    } else if (strcmp(argv[1], "kick") == 0) {
        return cmd_guest_kick(cdev, argv[2]);
    } else if (strcmp(argv[1], "pause") == 0) {
        return cmd_guest_pause(cdev, argv[2]);
    } else if (strcmp(argv[1], "resume") == 0) {
        return cmd_guest_resume(cdev, argv[2]);
    } else if (strcmp(argv[1], "halt") == 0) {
        return cmd_guest_halt(cdev, argv[2]);
    } else if (strcmp(argv[1], "dumpmem") == 0) {
        ret = cmd_guest_param(cdev, argc, argv, &src_addr, &size);

        if (VMM_OK != ret) {
            return ret;
        }

        return cmd_guest_dumpmem(cdev, argv[2], src_addr, size);
    } else if (strcmp(argv[1], "region_list") == 0) {
        return cmd_guest_region_list(cdev, argv[2]);
    } else if (strcmp(argv[1], "region") == 0) {
        ret = cmd_guest_param(cdev, argc, argv, &src_addr, &size);

        if (VMM_OK != ret) {
            return ret;
        }

        return cmd_guest_region(cdev, argv[2], src_addr);
    } else {
        cmd_guest_usage(cdev);
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/** @brief guest 命令描述符：注册进命令管理器的静态对象 */
static vmm_command_t cmd_guest = {
    .name  = "guest",
    .desc  = "control commands for guest",
    .usage = cmd_guest_usage,
    .exec  = cmd_guest_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 guest 命令
 * @return 透传 `vmm_command_manager_register_cmd(&cmd_guest)` 的返回值
 */
static int __init cmd_guest_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_guest);
}

/**
 * @brief 模块退出：从命令管理器注销 guest 命令
 * @details 注销静态对象 `cmd_guest`，不释放其内存。
 */
static void __exit cmd_guest_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_guest);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
