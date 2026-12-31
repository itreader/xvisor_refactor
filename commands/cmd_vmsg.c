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
 * @file cmd_vmsg.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 虚拟消息（vmsg）子系统的管理命令
 *
 * @details 提供 `vmsg` 命令行子命令：`node_list` 列出全局 vmsg 节点表，
 *          `domain_list` 按域分组列出节点，`domain_create`/`domain_destroy`
 *          创建或销毁 vmsg 域，便于在终端上观察与操作虚拟消息子系统。
 */

#include <libs/stringlib.h>
#include <vio/vmm_vmsg.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_version.h>

/** @name 模块元数据
 *  @{ */
#define MODULE_DESC      "Command vmsg"        /**< 模块描述 */
#define MODULE_AUTHOR    "Anup Patel"          /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                 /**< 模块许可证 */
#define MODULE_IPRIORITY 0                     /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_vmsg_init         /**< 模块初始化函数名 */
#define MODULE_EXIT      cmd_vmsg_exit         /**< 模块退出函数名 */
/**@}*/

/**
 * @brief 输出 vmsg 命令的用法帮助文本
 *
 * @param[in] cdev 输出帮助文本的目标字符设备（终端）
 */
static void cmd_vmsg_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   vmsg help\n");
    vmm_cdev_printf(cdev, "   vmsg node_list\n");
    vmm_cdev_printf(cdev, "   vmsg domain_create <domain_name>\n");
    vmm_cdev_printf(cdev, "   vmsg domain_destroy <domain_name>\n");
    vmm_cdev_printf(cdev, "   vmsg domain_list\n");
}

/** @brief vmsg 列表打印遍历器的共享上下文 */
struct cmd_vmsg_list_priv {
    uint32_t           num1;  /**< 行序号计数器（从 0 开始） */
    uint32_t           num2;  /**< 域序号（用于域-节点树形打印时标注所属域） */
    vmm_char_device_t *cdev;  /**< 输出列表的字符设备（终端） */
};

/**
 * @brief 全局节点遍历回调：打印单个 vmsg 节点信息行
 *
 * @details 按「序号、节点名、所属域名、就绪状态（RDY/NOT-RDY）、
 *          节点地址（`%08x`）、最大数据长度（`%08x`）」打印一行，
 *          随后递增 `p->num1` 作为下一行序号。
 *
 * @param[in] node 当前遍历到的 vmsg 节点
 * @param[in] data 指向 `struct cmd_vmsg_list_priv` 的打印上下文
 *
 * @return 恒返回 VMM_OK，使遍历继续访问全部节点
 */
static int cmd_vmsg_node_list_iter(struct vmm_vmsg_node *node, void *data)
{
    struct cmd_vmsg_list_priv *p = data;

    vmm_cdev_printf(
        p->cdev, " %-4d %-26s %-16s %-7s 0x%08x 0x%08x\n", p->num1, vmm_vmsg_node_get_name(node),
        vmm_vmsg_domain_get_name(vmm_vmsg_node_get_domain(node)), vmm_vmsg_node_is_ready(node) ? "RDY" : "NOT-RDY", vmm_vmsg_node_get_addr(node),
        vmm_vmsg_node_get_max_data_len(node));
    p->num1++;

    return VMM_OK;
}

/**
 * @brief 打印全部 vmsg 节点的表格（`vmsg node_list` 子命令）
 *
 * @details 输出表头与分隔线后，用 `vmm_vmsg_node_iterate(NULL, ...)` 从链表
 *          头部遍历全局节点表，逐行调用 `cmd_vmsg_node_list_iter()` 打印，
 *          最后补一条分隔线。
 *
 * @param[in] cdev 输出表格的字符设备（终端）
 *
 * @return 恒返回 VMM_OK（遍历器返回值未被检查）
 */
static int cmd_vmsg_node_list(vmm_char_device_t *cdev)
{
    struct cmd_vmsg_list_priv p = {.num1 = 0, .num2 = 0, .cdev = cdev};

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "---------------------------------------\n");
    vmm_cdev_printf(cdev, " %-4s %-26s %-16s %-7s %-10s %-10s\n", "Num#", "Node", "Domain", "State", "Address", "Max Data");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "---------------------------------------\n");
    vmm_vmsg_node_iterate(NULL, &p, cmd_vmsg_node_list_iter);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "---------------------------------------\n");

    return VMM_OK;
}

/**
 * @brief 域内节点遍历回调：以树形前缀打印单个节点名
 *
 * @details 该域的第一个节点（`p->num1` 为 0）所在行带域序号
 *          （`p->num2`）与域名；其余行的前两列留空；节点名均以 `+--`
 *          前缀缩进打印，随后递增 `p->num1`。
 *
 * @param[in] node 当前遍历到的 vmsg 节点
 * @param[in] data 指向 `struct cmd_vmsg_list_priv` 的打印上下文
 *
 * @return 恒返回 VMM_OK，使遍历继续访问该域的全部节点
 */
static int cmd_vmsg_domain_node_list_iter(struct vmm_vmsg_node *node, void *data)
{
    struct cmd_vmsg_list_priv *p = data;

    if (p->num1 == 0) {
        vmm_cdev_printf(
            p->cdev, " %-5d %-21s +--%-41s\n", p->num2, vmm_vmsg_domain_get_name(vmm_vmsg_node_get_domain(node)), vmm_vmsg_node_get_name(node));
    } else {
        vmm_cdev_printf(p->cdev, " %-5s %-21s +--%-41s\n", "", "", vmm_vmsg_node_get_name(node));
    }

    p->num1++;

    return VMM_OK;
}

/**
 * @brief 域遍历回调：打印一个 vmsg 域及其节点列表
 *
 * @details 构造局部上下文 `np`（复用外层 `cdev`，把当前域序号存入
 *          `np.num2`），调用 `vmm_vmsg_domain_node_iterate()` 以树形方式
 *          打印该域全部节点；若域内无任何节点，则单独打印一行「域序号、
 *          域名、空的节点列」。随后递增外层 `p->num1`（域序号）并打印一条
 *          分隔线。
 *
 * @param[in] domain 当前遍历到的 vmsg 域
 * @param[in] data   指向外层 `struct cmd_vmsg_list_priv` 的打印上下文
 *
 * @return 恒返回 VMM_OK，使遍历继续访问全部域
 */
static int cmd_vmsg_domain_list_iter(struct vmm_vmsg_domain *domain, void *data)
{
    struct cmd_vmsg_list_priv *p  = data;
    struct cmd_vmsg_list_priv  np = {.num1 = 0, .num2 = 0, .cdev = p->cdev};

    np.num2                       = p->num1;
    vmm_vmsg_domain_node_iterate(domain, NULL, &np, cmd_vmsg_domain_node_list_iter);

    if (!np.num1) {
        vmm_cdev_printf(p->cdev, " %-5d %-21s +--%-41s\n", p->num1, vmm_vmsg_domain_get_name(domain), "");
    }

    p->num1++;

    vmm_cdev_printf(
        p->cdev, "----------------------------------------"
                 "------------------------------\n");

    return VMM_OK;
}

/**
 * @brief 打印全部 vmsg 域及各域节点列表的树形表（`vmsg domain_list` 子命令）
 *
 * @details 输出表头与分隔线后，用 `vmm_vmsg_domain_iterate(NULL, ...)`
 *          遍历全部域，由 `cmd_vmsg_domain_list_iter()` 逐域打印。若一个域
 *          都没有（`p.num1` 为 0），额外补一条底部分隔线。
 *
 * @param[in] cdev 输出表格的字符设备（终端）
 *
 * @return 恒返回 VMM_OK（遍历器返回值未被检查）
 */
static int cmd_vmsg_domain_list(vmm_char_device_t *cdev)
{
    struct cmd_vmsg_list_priv p = {.num1 = 0, .num2 = 0, .cdev = cdev};

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "------------------------------\n");
    vmm_cdev_printf(cdev, " %-5s %-21s %-41s\n", "Num#", "Domain", "Node List");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "------------------------------\n");
    vmm_vmsg_domain_iterate(NULL, &p, cmd_vmsg_domain_list_iter);

    if (p.num1) {
        goto done;
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "------------------------------\n");

done:
    return VMM_OK;
}

/**
 * @brief 创建指定名称的 vmsg 域（`vmsg domain_create <domain_name>` 子命令）
 *
 * @details 先用 `vmm_vmsg_domain_find()` 查重；不存在时调用
 *          `vmm_vmsg_domain_create(name, NULL)`（private 参数传 NULL）创建。
 *          副作用：成功时在全局域链表中新增一个域并打印 “Created”。
 *
 * @param[in] cdev 输出结果的字符设备（终端）
 * @param[in] name 域名称字符串
 *
 * @return 成功返回 VMM_OK；同名域已存在返回 VMM_ERR_NOTAVAIL；
 *         核心层创建失败返回 VMM_ERR_FAIL
 */
static int cmd_vmsg_domain_create(vmm_char_device_t *cdev, const char *name)
{
    int                     ret;
    struct vmm_vmsg_domain *domain = vmm_vmsg_domain_find(name);

    if (domain) {
        vmm_cdev_printf(cdev, "Domain already exist\n");
        return VMM_ERR_NOTAVAIL;
    }

    domain = vmm_vmsg_domain_create(name, NULL);

    if (domain) {
        vmm_cdev_printf(cdev, "%s: Created\n", name);
        ret = VMM_OK;
    } else {
        vmm_cdev_printf(cdev, "%s: Failed to create\n", name);
        ret = VMM_ERR_FAIL;
    }

    return ret;
}

/**
 * @brief 销毁指定名称的 vmsg 域（`vmsg domain_destroy <domain_name>` 子命令）
 *
 * @details 先用 `vmm_vmsg_domain_find()` 按名查找，再调用
 *          `vmm_vmsg_domain_destroy()` 销毁。核心层在域内仍挂有节点或
 *          域已不在链表上时会返回错误（如 VMM_ERR_BUSY/VMM_ERR_NOTAVAIL），
 *          本函数将其透传并打印失败信息。
 *
 * @param[in] cdev 输出结果的字符设备（终端）
 * @param[in] name 域名称字符串
 *
 * @return 成功返回 VMM_OK；未找到该域返回 VMM_ERR_NOTAVAIL；
 *         否则透传 `vmm_vmsg_domain_destroy()` 的错误码
 */
static int cmd_vmsg_domain_destroy(vmm_char_device_t *cdev, const char *name)
{
    int                     ret;
    struct vmm_vmsg_domain *domain = vmm_vmsg_domain_find(name);

    if (!domain) {
        vmm_cdev_printf(cdev, "Failed to find domain\n");
        return VMM_ERR_NOTAVAIL;
    }

    if ((ret = vmm_vmsg_domain_destroy(domain))) {
        vmm_cdev_printf(cdev, "%s: Failed to destroy\n", name);
    } else {
        vmm_cdev_printf(cdev, "%s: Destroyed\n", name);
    }

    return ret;
}

/**
 * @brief `vmsg` 命令的主入口：解析并分发各子命令
 *
 * @details 语法：`vmsg help`；`vmsg node_list`；`vmsg domain_list`；
 *          `vmsg domain_create <domain_name>`；`vmsg domain_destroy <domain_name>`。
 *          列表类子命令要求 `argc` 恰为 2，域创建/销毁要求 `argc` 恰为 3
 *          （域名取 `argv[2]`，为原样字符串、不做数值解析）；`argc <= 1`
 *          或子命令/参数个数不匹配均落入失败分支。
 *
 * @param[in] cdev 输出结果或用法文本的字符设备（终端）
 * @param[in] argc 参数个数（含命令名）
 * @param[in] argv 参数数组，`argv[1]` 为子命令
 *
 * @return 成功时透传各子命令处理函数的返回值（`help` 固定返回 VMM_OK）；
 *         参数不足或未知子命令时打印用法并返回 VMM_ERR_FAIL
 */
static int cmd_vmsg_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc <= 1) {
        goto fail;
    }

    if (strcmp(argv[1], "help") == 0) {
        cmd_vmsg_usage(cdev);
        return VMM_OK;
    } else if ((strcmp(argv[1], "node_list") == 0) && (argc == 2)) {
        return cmd_vmsg_node_list(cdev);
    } else if (strcmp(argv[1], "domain_list") == 0 && (argc == 2)) {
        return cmd_vmsg_domain_list(cdev);
    } else if (strcmp(argv[1], "domain_create") == 0 && (argc == 3)) {
        return cmd_vmsg_domain_create(cdev, argv[2]);
    } else if (strcmp(argv[1], "domain_destroy") == 0 && (argc == 3)) {
        return cmd_vmsg_domain_destroy(cdev, argv[2]);
    }

fail:
    cmd_vmsg_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `vmsg` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_vmsg = {
    .name  = "vmsg",                     /**< 命令名 */
    .desc  = "virtual messaging commands", /**< 命令简介 */
    .usage = cmd_vmsg_usage,             /**< 用法输出回调 */
    .exec  = cmd_vmsg_exec,              /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：注册 `vmsg` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的结果，成功返回 VMM_OK
 */
static int __init cmd_vmsg_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_vmsg);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_vmsg_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_vmsg);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
