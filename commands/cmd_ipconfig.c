/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file cmd_ipconfig.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief 网络协议栈 IP 地址配置命令
 *
 * @details 提供 `ipconfig` 命令行子命令：`show` 打印当前 TCP/IP 协议栈
 *          的名称、IP 地址、子网掩码、网关与硬件地址；`dhcp` 启动 DHCP
 *          客户端获取地址；`update` 以点分十进制字符串手工设置 IP/掩码/
 *          网关。
 */

#include <libs/netstack.h>
#include <libs/stringlib.h>
#include <net/vmm_protocol.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_version.h>

/** @name 模块元数据
 *  @{ */
#define MODULE_DESC      "Command ipconfig"    /**< 模块描述 */
#define MODULE_AUTHOR    "Sukanto Ghosh"       /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                 /**< 模块许可证 */
#define MODULE_IPRIORITY 0                     /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_ipconfig_init     /**< 模块初始化函数名 */
#define MODULE_EXIT      cmd_ipconfig_exit     /**< 模块退出函数名 */
/**@}*/

/**
 * @brief 输出 ipconfig 命令的用法帮助文本
 *
 * @param[in] cdev 输出帮助文本的目标字符设备（终端）
 */
static void cmd_ipconfig_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   ipconfig help\n");
    vmm_cdev_printf(cdev, "   ipconfig show\n");
    vmm_cdev_printf(cdev, "   ipconfig dhcp\n");
    vmm_cdev_printf(cdev, "   ipconfig update <ipaddr> [<netmask>] [<gateway>]\n");
}

/**
 * @brief 打印当前网络协议栈的 IP 配置（`ipconfig show` 子命令）
 *
 * @details 依次读取并打印：协议栈名称（`netstack_get_name()`，lwIP 端口固定
 *          返回 "lwIP"）、IP 地址/掩码/网关（各 4 字节，经 `ip4addr_to_str()`
 *          转为点分十进制）以及硬件地址（6 字节，经 `ethaddr_to_str()` 转为
 *          冒号分隔十六进制）。`buf[6]` 同时复用为 IP 与 MAC 输出缓冲，
 *          `str[30]` 为地址字符串缓冲。仅读取状态，不修改配置。
 *
 * @param[in] cdev  输出配置的字符设备（终端）
 * @param[in] argc  参数个数，当前未使用
 * @param[in] argv  参数数组，当前未使用
 *
 * @return 恒返回 VMM_OK
 */
static int cmd_ipconfig_show(vmm_char_device_t *cdev, int argc, char **argv)
{
    uint8_t buf[6];
    char    str[30];
    char   *p;

    vmm_cdev_printf(cdev, "Network stack Configuration:\n");
    p = netstack_get_name();
    vmm_cdev_printf(cdev, "   TCP/IP stack name  : %s\n", p);
    netstack_get_ipaddr(buf);
    p = ip4addr_to_str(str, buf);
    vmm_cdev_printf(cdev, "   IP address         : %s\n", p);
    netstack_get_ipmask(buf);
    p = ip4addr_to_str(str, buf);
    vmm_cdev_printf(cdev, "   IP netmask         : %s\n", p);
    netstack_get_gatewayip(buf);
    p = ip4addr_to_str(str, buf);
    vmm_cdev_printf(cdev, "   Gateway IP address : %s\n", p);
    netstack_get_hwaddr(buf);
    p = ethaddr_to_str(str, buf);
    vmm_cdev_printf(cdev, "   HW address         : %s\n", p);

    return VMM_OK;
}

/**
 * @brief 启动 DHCP 客户端获取地址（`ipconfig dhcp` 子命令）
 *
 * @details 调用 `netstack_dhcp_request()`；lwIP 端口中它执行
 *          `dhcp_start(&lns.nif)` 在协议栈网卡上启动 DHCP 客户端，
 *          本命令不等待租约结果，失败时也不向 `cdev` 打印任何信息。
 *
 * @param[in] cdev  字符设备（终端），当前未使用
 * @param[in] argc  参数个数，当前未使用
 * @param[in] argv  参数数组，当前未使用
 *
 * @return 透传 `netstack_dhcp_request()` 的结果：成功 VMM_OK，
 *         `dhcp_start()` 失败返回 VMM_ERR_FAIL
 */
static int cmd_ipconfig_dhcp(vmm_char_device_t *cdev, int argc, char **argv)
{
    return netstack_dhcp_request();
}

/**
 * @brief 手工设置 IP 地址（及可选掩码/网关）（`ipconfig update` 子命令）
 *
 * @details 按 `argc` 分支：3 表示仅 `update <ipaddr>`，掩码由
 *          `ipv4_class_netmask()` 按 IPv4 有类规则（A/B/C 类）推导；4 表示
 *          附带 `<netmask>`；5 表示再附带 `<gateway>`。各地址字符串用
 *          `str2ipaddr()` 逐段按十进制解析（每段须不超过 255）。仅
 *          `ipv4_class_netmask()` 返回 -1（地址不属于 A/B/C 类，如多播段）
 *          或 `argc` 不在 3～5 时报错。副作用：写协议栈的 IP/掩码/网关配置。
 *
 * @param[in] cdev  输出错误信息的字符设备（终端）
 * @param[in] argc  参数个数（含命令名与 `update`）
 * @param[in] argv  参数数组，`argv[2]`～`argv[4]` 依次为 IP、掩码、网关
 *
 * @return 设置成功返回 VMM_OK；IP 非法（不属于 A/B/C 类）或参数个数
 *         不为 3、4、5 时返回 VMM_ERR_INVALID
 *
 * @note 缺陷一：`str2ipaddr()` 以返回 1/0 表示成功/失败，本函数三处调用
 *       均未检查其返回值；语法非法的地址（如超 255、缺少的点分段落）会带着
 *       部分写入的缓冲区继续走有类掩码检查，只要首字节凑巧落在 A/B/C 类就
 *       被当作合法并写入协议栈。
 * @note 缺陷二：局部变量 `mask` 未初始化；`ipv4_class_netmask()` 对
 *       `0.0.0.0/8` 段地址返回 0 但不写入 `mask`，此时 `argc == 3` 分支会把
 *       未初始化的 `mask` 内容设置为网络掩码。
 *       均属代码现状，本批为纯注释批次，未修改该代码。
 */
static int cmd_ipconfig_update(vmm_char_device_t *cdev, int argc, char **argv)
{
    uint8_t buf[4];
    uint8_t mask[4];
    int     rc = VMM_OK;

    switch (argc) {
        case 3:
            str2ipaddr(buf, argv[2]);

            if (ipv4_class_netmask(buf, mask) != -1) {
                netstack_set_ipaddr(buf);
                netstack_set_ipmask(mask);
            } else {
                vmm_cdev_printf(cdev, "ERROR: Invalid IP address\n");
                rc = VMM_ERR_INVALID;
            }

            break;

        case 4:
            str2ipaddr(buf, argv[2]);

            if (ipv4_class_netmask(buf, mask) != -1) {
                netstack_set_ipaddr(buf);
                str2ipaddr(buf, argv[3]);
                netstack_set_ipmask(buf);
            } else {
                vmm_cdev_printf(cdev, "ERROR: Invalid IP address\n");
                rc = VMM_ERR_INVALID;
            }

            break;

        case 5:
            str2ipaddr(buf, argv[2]);

            if (ipv4_class_netmask(buf, mask) != -1) {
                netstack_set_ipaddr(buf);
                str2ipaddr(buf, argv[3]);
                netstack_set_ipmask(buf);
                str2ipaddr(buf, argv[4]);
                netstack_set_gatewayip(buf);
            } else {
                vmm_cdev_printf(cdev, "ERROR: Invalid IP address\n");
                rc = VMM_ERR_INVALID;
            }

            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief `ipconfig` 命令的主入口：解析并分发各子命令
 *
 * @details 语法：`ipconfig help`；`ipconfig show`；`ipconfig dhcp`；
 *          `ipconfig update <ipaddr> [<netmask>] [<gateway>]`。
 *          `help`/`show`/`dhcp` 要求 `argc` 恰为 2；`update` 要求
 *          `argc > 2`（具体分支由 `cmd_ipconfig_update()` 按个数决定）。
 *          子命令字符串逐字比较（`strcmp`），无缩写或大小写容错。
 *
 * @param[in] cdev 输出结果或用法文本的字符设备（终端）
 * @param[in] argc 参数个数（含命令名）
 * @param[in] argv 参数数组，`argv[1]` 为子命令
 *
 * @return 成功时透传各子命令处理函数的返回值；命令缺失、子命令未知或
 *         参数个数不符时打印用法并返回 VMM_ERR_FAIL
 */
static int cmd_ipconfig_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_ipconfig_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "show") == 0) {
            return cmd_ipconfig_show(cdev, argc, argv);
        } else if (strcmp(argv[1], "dhcp") == 0) {
            return cmd_ipconfig_dhcp(cdev, argc, argv);
        }
    } else if (argc > 2) {
        if (strcmp(argv[1], "update") == 0) {
            return cmd_ipconfig_update(cdev, argc, argv);
        }
    }

    cmd_ipconfig_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `ipconfig` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_ipconfig = {
    .name  = "ipconfig",                   /**< 命令名 */
    .desc  = "IP configuration commands",  /**< 命令简介 */
    .usage = cmd_ipconfig_usage,           /**< 用法输出回调 */
    .exec  = cmd_ipconfig_exec,            /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：注册 `ipconfig` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的结果，成功返回 VMM_OK
 */
static int __init cmd_ipconfig_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_ipconfig);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_ipconfig_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_ipconfig);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
