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
 * @file cmd_iommu.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief IOMMU 管理命令（`iommu`）的实现。
 * @details 提供 `help`、`group_list`、`domain_list`、`controller_list`、
 *          `controller_info`、`test_iova_to_phys` 等子命令，用于查询 IOMMU
 *          分组（group）、域（domain）、控制器（controller）信息，并测试
 *          IOVA 到物理地址的翻译。所有输出写入命令栈（command stack）
 *          绑定的字符设备。
 */

#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_iommu.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_version.h>

#define MODULE_DESC      "Command iommu"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_iommu_init
#define MODULE_EXIT      cmd_iommu_exit

/**
 * @brief 打印 `iommu` 命令的用法说明。
 * @param[in] cdev 输出用法文本的字符设备（命令栈绑定的终端设备）
 */
static void cmd_iommu_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   iommu help\n");
    vmm_cdev_printf(cdev, "   iommu group_list\n");
    vmm_cdev_printf(cdev, "   iommu domain_list\n");
    vmm_cdev_printf(cdev, "   iommu controller_list\n");
    vmm_cdev_printf(cdev, "   iommu controller_info <controller_name>\n");
    vmm_cdev_printf(cdev, "   iommu test_iova_to_phys <bus_name> <controller_name> <iova> <phys> <size> <stride>\n");
}

/**
 * @brief 列表类子命令迭代输出时的共享状态。
 */
struct cmd_iommu_list_priv {
    uint32_t           prefix_spaces;	/**< 每行输出前的缩进空格数 */
    uint32_t           num;			/**< 已输出条目计数，兼作表格的 Num# 列 */
    bool               new_line;		/**< 每个条目结束后是否补换行 */
    vmm_char_device_t *cdev;			/**< 输出目标字符设备 */
};

/**
 * @brief 输出单个设备名的迭代回调（供分组表格的 Device 列使用）。
 * @param[in] dev  待输出的设备
 * @param[in] data 指向 `cmd_iommu_list_priv` 迭代状态的指针
 * @return 恒返回 `VMM_OK`（不中断遍历）
 */
static int cmd_iommu_device_list_iter(vmm_device_t *dev, void *data)
{
    uint32_t                    s;
    struct cmd_iommu_list_priv *p = data;

    for (s = 0; s < p->prefix_spaces; s++) {
        vmm_cdev_printf(p->cdev, "%c", ' ');
    }

    vmm_cdev_printf(p->cdev, "%s%s", (p->num == 0) ? ", " : "", dev->name);

    if (p->new_line) {
        vmm_cdev_printf(p->cdev, "%c", '\n');
    }

    p->num++;

    return VMM_OK;
}

/**
 * @brief 打印 IOMMU 分组列表表格的表头（含分隔线与列名）。
 * @param[in] cdev           输出表格的字符设备
 * @param[in] prefix_spaces  每行前的缩进空格数
 */
static void cmd_iommu_group_list_header(vmm_char_device_t *cdev, uint32_t prefix_spaces)
{
    uint32_t s;

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------"
              "----------\n");

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(cdev, " %-5s %-20s %-20s %-20s %-20s\n", "Num#", "Group", "Controller", "Domain", "Device");

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------"
              "----------\n");
}

/**
 * @brief 输出单个 IOMMU 分组行的迭代回调。
 * @details 打印分组名、所属控制器名、域（无域时显示 `---`）；有域时打印后
 *          对其调用 `vmm_iommu_domain_dref()` 释放引用；再用临时状态
 *          `pnext` 遍历该分组下的设备填充 Device 列。
 * @param[in]     group 待输出的 IOMMU 分组
 * @param[in,out] data  指向 `cmd_iommu_list_priv` 迭代状态的指针，
 *                      其中 `num` 计数会自增
 * @return 恒返回 `VMM_OK`（不中断遍历）
 * @note `vmm_iommu_group_controller(group)->name` 未判空即解引用，若分组
 *       没有控制器会空指针崩溃（现状如此，未修改）。
 */
static int cmd_iommu_group_list_iter(vmm_iommu_group_t *group, void *data)
{
    uint32_t                    s;
    vmm_iommu_domain_t         *domain;
    struct cmd_iommu_list_priv *p = data;
    struct cmd_iommu_list_priv  pnext;

    for (s = 0; s < p->prefix_spaces; s++) {
        vmm_cdev_printf(p->cdev, "%c", ' ');
    }

    vmm_cdev_printf(p->cdev, " %-5d %-20s", p->num, vmm_iommu_group_name(group));
    domain = vmm_iommu_group_get_domain(group);
    vmm_cdev_printf(p->cdev, " %-20s %-20s", vmm_iommu_group_controller(group)->name, (domain) ? domain->name : "---");

    if (domain) {
        vmm_iommu_domain_dref(domain);
    }

    pnext.prefix_spaces = 0;
    pnext.num           = 0;
    pnext.new_line      = FALSE;
    pnext.cdev          = p->cdev;
    vmm_cdev_printf(p->cdev, "%c", ' ');
    vmm_iommu_group_for_each_dev(group, &pnext, cmd_iommu_device_list_iter);

    if (p->new_line) {
        vmm_cdev_printf(p->cdev, "%c", '\n');
    }

    p->num++;

    return VMM_OK;
}

/**
 * @brief 打印 IOMMU 分组列表表格的表尾分隔线。
 * @param[in] cdev           输出表格的字符设备
 * @param[in] prefix_spaces  每行前的缩进空格数
 */
static void cmd_iommu_group_list_footer(vmm_char_device_t *cdev, uint32_t prefix_spaces)
{
    uint32_t s;

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------"
              "----------\n");
}

/**
 * @brief 控制器级迭代中转：对当前控制器遍历其全部分组并输出行。
 * @param[in]     ctrl 当前 IOMMU 控制器
 * @param[in,out] data 透传给 `cmd_iommu_group_list_iter` 的迭代状态
 * @return 透传 `vmm_iommu_controller_for_each_group()` 的返回值
 */
static int cmd_iommu_group_list_iter1(vmm_iommu_controller_t *ctrl, void *data)
{
    return vmm_iommu_controller_for_each_group(ctrl, data, cmd_iommu_group_list_iter);
}

/**
 * @brief 执行 `iommu group_list` 子命令：打印全部控制器的分组列表表格。
 * @param[in] cdev 输出表格的字符设备
 * @return 恒返回 `VMM_OK`（迭代器 `vmm_iommu_controller_iterate` 的返回值未透传）
 */
static int cmd_iommu_group_list(vmm_char_device_t *cdev)
{
    struct cmd_iommu_list_priv p;

    p.prefix_spaces = 0;
    p.num           = 0;
    p.new_line      = TRUE;
    p.cdev          = cdev;

    cmd_iommu_group_list_header(cdev, 0);
    vmm_iommu_controller_iterate(NULL, &p, cmd_iommu_group_list_iter1);
    cmd_iommu_group_list_footer(cdev, 0);

    return VMM_OK;
}

/**
 * @brief 打印 IOMMU 域列表表格的表头（含分隔线与列名）。
 * @param[in] cdev           输出表格的字符设备
 * @param[in] prefix_spaces  每行前的缩进空格数
 */
static void cmd_iommu_domain_list_header(vmm_char_device_t *cdev, uint32_t prefix_spaces)
{
    uint32_t s;

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------\n");

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(cdev, " %-7s %-20s %-20s\n", "Num#", "Domain", "Controller");

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------\n");
}

/**
 * @brief 输出单个 IOMMU 域行的迭代回调（域名与其控制器名）。
 * @param[in]     domain 待输出的 IOMMU 域
 * @param[in,out] data   指向 `cmd_iommu_list_priv` 迭代状态的指针，
 *                       其中 `num` 计数会自增
 * @return 恒返回 `VMM_OK`（不中断遍历）
 * @note `domain->ctrl->name` 未判空即解引用，域无控制器时有空指针风险（现状如此）。
 */
static int cmd_iommu_domain_list_iter(vmm_iommu_domain_t *domain, void *data)
{
    uint32_t                    s;
    struct cmd_iommu_list_priv *p = data;

    for (s = 0; s < p->prefix_spaces; s++) {
        vmm_cdev_printf(p->cdev, "%c", ' ');
    }

    vmm_cdev_printf(p->cdev, " %-7d %-20s %-20s", p->num, domain->name, domain->ctrl->name);

    if (p->new_line) {
        vmm_cdev_printf(p->cdev, "%c", '\n');
    }

    p->num++;

    return VMM_OK;
}

/**
 * @brief 打印 IOMMU 域列表表格的表尾分隔线。
 * @param[in] cdev           输出表格的字符设备
 * @param[in] prefix_spaces  每行前的缩进空格数
 */
static void cmd_iommu_domain_list_footer(vmm_char_device_t *cdev, uint32_t prefix_spaces)
{
    uint32_t s;

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------\n");
}

/**
 * @brief 控制器级迭代中转：对当前控制器遍历其全部域并输出行。
 * @param[in]     ctrl 当前 IOMMU 控制器
 * @param[in,out] data 透传给 `cmd_iommu_domain_list_iter` 的迭代状态
 * @return 透传 `vmm_iommu_controller_for_each_domain()` 的返回值
 */
static int cmd_iommu_domain_list_iter1(vmm_iommu_controller_t *ctrl, void *data)
{
    return vmm_iommu_controller_for_each_domain(ctrl, data, cmd_iommu_domain_list_iter);
}

/**
 * @brief 执行 `iommu domain_list` 子命令：打印全部控制器的域列表表格。
 * @param[in] cdev 输出表格的字符设备
 * @return 恒返回 `VMM_OK`（迭代器 `vmm_iommu_controller_iterate` 的返回值未透传）
 */
static int cmd_iommu_domain_list(vmm_char_device_t *cdev)
{
    struct cmd_iommu_list_priv p;

    p.prefix_spaces = 0;
    p.num           = 0;
    p.new_line      = TRUE;
    p.cdev          = cdev;

    cmd_iommu_domain_list_header(cdev, 0);
    vmm_iommu_controller_iterate(NULL, &p, cmd_iommu_domain_list_iter1);
    cmd_iommu_domain_list_footer(cdev, 0);

    return VMM_OK;
}

/**
 * @brief 打印 IOMMU 控制器列表表格的表头（含分隔线与列名）。
 * @param[in] cdev           输出表格的字符设备
 * @param[in] prefix_spaces  每行前的缩进空格数
 */
static void cmd_iommu_controller_list_header(vmm_char_device_t *cdev, uint32_t prefix_spaces)
{
    uint32_t s;

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "--------------------\n");

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(cdev, " %-4s %-20s %-16s %-16s\n", "Num#", "Controller", "Num Groups", "Num Domains");

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "--------------------\n");
}

/**
 * @brief 输出单个 IOMMU 控制器行的迭代回调（含分组数与域数统计）。
 * @param[in]     ctrl 待输出的 IOMMU 控制器
 * @param[in,out] data 指向 `cmd_iommu_list_priv` 迭代状态的指针，
 *                     其中 `num` 计数会自增
 * @return 恒返回 `VMM_OK`（不中断遍历）
 */
static int cmd_iommu_controller_list_iter(vmm_iommu_controller_t *ctrl, void *data)
{
    uint32_t                    s;
    struct cmd_iommu_list_priv *p = data;

    for (s = 0; s < p->prefix_spaces; s++) {
        vmm_cdev_printf(p->cdev, "%c", ' ');
    }

    vmm_cdev_printf(
        p->cdev, " %-4d %-20s %-16d %-16d", p->num, ctrl->name, vmm_iommu_controller_group_count(ctrl), vmm_iommu_controller_domain_count(ctrl));

    if (p->new_line) {
        vmm_cdev_printf(p->cdev, "%c", '\n');
    }

    p->num++;

    return VMM_OK;
}

/**
 * @brief 打印 IOMMU 控制器列表表格的表尾分隔线。
 * @param[in] cdev           输出表格的字符设备
 * @param[in] prefix_spaces  每行前的缩进空格数
 */
static void cmd_iommu_controller_list_footer(vmm_char_device_t *cdev, uint32_t prefix_spaces)
{
    uint32_t s;

    for (s = 0; s < prefix_spaces; s++) {
        vmm_cdev_printf(cdev, "%c", ' ');
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "--------------------\n");
}

/**
 * @brief 执行 `iommu controller_list` 子命令：打印所有控制器概览表格。
 * @param[in] cdev 输出表格的字符设备
 * @return 恒返回 `VMM_OK`（迭代器 `vmm_iommu_controller_iterate` 的返回值未透传）
 */
static int cmd_iommu_controller_list(vmm_char_device_t *cdev)
{
    struct cmd_iommu_list_priv p;

    p.prefix_spaces = 0;
    p.num           = 0;
    p.new_line      = TRUE;
    p.cdev          = cdev;

    cmd_iommu_controller_list_header(cdev, 0);
    vmm_iommu_controller_iterate(NULL, &p, cmd_iommu_controller_list_iter);
    cmd_iommu_controller_list_footer(cdev, 0);

    return VMM_OK;
}

/**
 * @brief 执行 `iommu controller_info <controller_name>` 子命令。
 * @details 打印指定控制器的概要（名称、分组数、域数），随后依次输出该
 *          控制器全部域和全部分组的表格。
 * @param[in] cdev 输出信息的字符设备
 * @param[in] name 控制器名称，由 `vmm_iommu_controller_find()` 查找
 * @return 控制器未找到时返回 `VMM_ERR_INVALID` 并打印失败信息；成功返回 `VMM_OK`
 */
static int cmd_iommu_controller_info(vmm_char_device_t *cdev, char *name)
{
    vmm_iommu_controller_t    *ctrl;
    struct cmd_iommu_list_priv p;

    ctrl = vmm_iommu_controller_find(name);

    if (!ctrl) {
        vmm_cdev_printf(cdev, "Failed to find IOMMU controller %s\n", name);
        return VMM_ERR_INVALID;
    }

    vmm_cdev_printf(
        cdev,
        "Controller : %-20s\n"
        "Num Groups : %-16d\n"
        "Num Domains: %-16d\n",
        ctrl->name, vmm_iommu_controller_group_count(ctrl), vmm_iommu_controller_domain_count(ctrl));

    p.prefix_spaces = 0;
    p.num           = 0;
    p.new_line      = TRUE;
    p.cdev          = cdev;

    cmd_iommu_domain_list_header(cdev, 0);
    vmm_iommu_controller_for_each_domain(ctrl, &p, cmd_iommu_domain_list_iter);
    cmd_iommu_domain_list_footer(cdev, 0);

    p.prefix_spaces = 0;
    p.num           = 0;
    p.new_line      = TRUE;
    p.cdev          = cdev;

    cmd_iommu_group_list_header(cdev, 0);
    vmm_iommu_controller_for_each_group(ctrl, &p, cmd_iommu_group_list_iter);
    cmd_iommu_group_list_footer(cdev, 0);

    return VMM_OK;
}

/**
 * @brief 执行 `iommu test_iova_to_phys` 子命令：实测 IOVA→物理地址翻译。
 * @details 在指定总线与控制器上分配临时的非托管域（`VMM_IOMMU_DOMAIN_UNMANAGED`），
 *          建立 `iova..iova+size` → `phys..phys+size` 的读写映射后，按 `stride`
 *          步长逐点调用 `vmm_iommu_iova_to_phys()` 校验并打印每点 pass/fail，
 *          最后打印汇总、解除映射并释放域引用。
 * @param[in] cdev       输出测试结果的字符设备
 * @param[in] bus_name   总线名称，经 `vmm_device_driver_find_bus()` 查找
 * @param[in] ctrl_name  IOMMU 控制器名称，经 `vmm_iommu_controller_find()` 查找
 * @param[in] iova       映射起始 IOVA
 * @param[in] phys       映射起始物理地址
 * @param[in] size       映射长度（字节），为 0 时报错
 * @param[in] stride     逐个测试点的步进长度，为 0 时报错
 * @return 参数非法或总线/控制器未找到返回 `VMM_ERR_INVALID`；域分配失败返回
 *         `VMM_ERR_FAIL`；映射失败时透传 `vmm_iommu_map()` 的错误码；
 *         测试全程通过也返回 `VMM_OK`（pass/fail 计数不影响返回值）
 * @note 循环条件 `iova + size` 可能溢出；`strtoull` 在 exec 层未做错误检查（现状如此）。
 */
static int cmd_iommu_test_iova_to_phys(
    vmm_char_device_t *cdev, char *bus_name, char *ctrl_name, physical_addr_t iova, physical_addr_t phys, size_t size, size_t stride)
{
    size_t                  pass, fail;
    int                     ret = VMM_OK;
    vmm_bus_t              *bus;
    vmm_iommu_domain_t     *domain;
    vmm_iommu_controller_t *ctrl;
    physical_addr_t         tiova, tphys;

    if (!size) {
        vmm_cdev_printf(cdev, "Invalid size 0x%zx\n", size);
        return VMM_ERR_INVALID;
    }

    if (!stride) {
        vmm_cdev_printf(cdev, "Invalid stride 0x%zx\n", stride);
        return VMM_ERR_INVALID;
    }

    bus = vmm_device_driver_find_bus(bus_name);

    if (!bus) {
        vmm_cdev_printf(cdev, "Failed to find bus %s\n", bus_name);
        return VMM_ERR_INVALID;
    }

    ctrl = vmm_iommu_controller_find(ctrl_name);

    if (!ctrl) {
        vmm_cdev_printf(cdev, "Failed to find IOMMU controller %s\n", ctrl_name);
        return VMM_ERR_INVALID;
    }

    domain = vmm_iommu_domain_alloc("test_iova_to_phys", bus, ctrl, VMM_IOMMU_DOMAIN_UNMANAGED);

    if (!domain) {
        vmm_cdev_printf(cdev, "Failed to alloc IOMMU domain\n");
        return VMM_ERR_FAIL;
    }

    ret = vmm_iommu_map(domain, iova, phys, size, VMM_IOMMU_READ | VMM_IOMMU_WRITE);

    if (ret) {
        goto done_dref_domain;
    }

    pass = fail = 0;

    for (tiova = iova; tiova < (iova + size); tiova += stride) {
        tphys = vmm_iommu_iova_to_phys(domain, tiova);
        vmm_cdev_printf(cdev, "0x%" PRIPADDR " => 0x%" PRIPADDR, tiova, tphys);

        if (tphys == (phys + (tiova - iova))) {
            vmm_cdev_printf(cdev, " (pass)\n");
            pass++;
        } else {
            vmm_cdev_printf(cdev, " (fail)\n");
            fail++;
        }
    }

    vmm_cdev_printf(cdev, "Summary total=%zd pass=%zd fail=%zd\n", (pass + fail), pass, fail);

    vmm_iommu_unmap(domain, iova, size);

done_dref_domain:
    vmm_iommu_domain_dref(domain);

    return ret;
}

/**
 * @brief `iommu` 命令入口：按 `argv[1]` 分发到各子命令。
 * @details 用法：`iommu help`；`iommu group_list`；`iommu domain_list`；
 *          `iommu controller_list`；`iommu controller_info <controller_name>`；
 *          `iommu test_iova_to_phys <bus_name> <controller_name> <iova> <phys>
 *          <size> <stride>`（后四个数值参数按 0 自动进位解析，即支持 0x 前缀）。
 *          `controller_info` 需 argc>2，`test_iova_to_phys` 需 argc>7。
 * @param[in] cdev 命令栈绑定的字符设备，用于输出
 * @param[in] argc 参数个数（含命令名 `iommu` 自身）
 * @param[in] argv 参数数组，`argv[1]` 为子命令
 * @return 各子命令的返回值透传；缺参数或子命令不匹配时打印用法并返回 `VMM_ERR_FAIL`
 * @note `controller_info`/`test_iova_to_phys` 参数不足时会落入默认分支打印用法，
 *       而非提示具体缺少哪个参数。
 */
static int cmd_iommu_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    physical_addr_t iova, phys;
    size_t          size, stride;

    if (argc <= 1) {
        goto fail;
    }

    if (strcmp(argv[1], "help") == 0) {
        cmd_iommu_usage(cdev);
        return VMM_OK;
    } else if (strcmp(argv[1], "group_list") == 0) {
        return cmd_iommu_group_list(cdev);
    } else if (strcmp(argv[1], "domain_list") == 0) {
        return cmd_iommu_domain_list(cdev);
    } else if (strcmp(argv[1], "controller_list") == 0) {
        return cmd_iommu_controller_list(cdev);
    } else if (strcmp(argv[1], "controller_info") == 0 && (argc > 2)) {
        return cmd_iommu_controller_info(cdev, argv[2]);
    } else if (strcmp(argv[1], "test_iova_to_phys") == 0 && (argc > 7)) {
        iova   = strtoull(argv[4], NULL, 0);
        phys   = strtoull(argv[5], NULL, 0);
        size   = strtoul(argv[6], NULL, 0);
        stride = strtoul(argv[7], NULL, 0);
        return cmd_iommu_test_iova_to_phys(cdev, argv[2], argv[3], iova, phys, size, stride);
    }

fail:
    cmd_iommu_usage(cdev);
    return VMM_ERR_FAIL;
}

static vmm_command_t cmd_iommu = {
    .name  = "iommu",
    .desc  = "iommu commands",
    .usage = cmd_iommu_usage,
    .exec  = cmd_iommu_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 iommu 命令
 * @return 透传 `vmm_command_manager_register_cmd(&cmd_iommu)` 的返回值
 */
static int __init cmd_iommu_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_iommu);
}

/**
 * @brief 模块退出：从命令管理器注销 iommu 命令
 * @details 注销对象为静态的 `cmd_iommu`，不释放其内存。
 */
static void __exit cmd_iommu_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_iommu);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
