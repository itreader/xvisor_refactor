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
 * @file cmd_ping.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief ping 命令的实现
 *
 * @details 向命令管理器注册名为 `ping` 的命令，借助 lwIP 网络栈的
 *          `netstack_send_echo()` 向目标主机发送 ICMP ECHO 请求并阻塞等待应答，
 *          逐条打印应答的字节数、源地址、序号、TTL 与往返时延，最后汇总
 *          发送/接收计数以及往返时延的最小/平均/最大值（毫秒）。
 */

#include <libs/mathlib.h>
#include <libs/netstack.h>
#include <libs/stringlib.h>
#include <net/vmm_protocol.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_version.h>

#define MODULE_DESC      "Command ping"
#define MODULE_AUTHOR    "Sukanto Ghosh"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_ping_init
#define MODULE_EXIT      cmd_ping_exit

/**
 * @brief 输出 ping 命令的用法提示
 *
 * @param[in] cdev 接收用法文本的字符设备（终端）
 *
 * @details 输出 `Usage:    ping <ipaddr> [<count>] [<size>]`，其中 `ipaddr` 为必填的
 *          点分十进制 IPv4 地址，`count` 与 `size` 为可选参数。
 */
static void cmd_ping_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage: ");
    vmm_cdev_printf(cdev, "   ping <ipaddr> [<count>] [<size>]\n");
}

/**
 * @brief ping 命令的执行入口：向目标 IPv4 地址发送 ICMP ECHO 请求并统计应答
 *
 * @param[in] cdev  输出探测结果与统计信息的字符设备（终端）
 * @param[in] argc  参数个数（含命令名），合法范围 2～4，否则打印用法并失败
 * @param[in] argv  参数数组：`argv[1]` 点分十进制目标地址，`argv[2]` 可选发包次数，
 *                  `argv[3]` 可选 ICMP 载荷字节数
 * @return 参数个数不合法时返回 `VMM_ERR_FAIL`；否则无论是否收到应答都返回 `VMM_OK`
 *
 * @details 处理流程：
 *          1. `argc` 小于 2 或大于 4 时调用 `cmd_ping_usage()` 并返回 `VMM_ERR_FAIL`；
 *          2. 次数默认 1、载荷默认 56 字节，分别由 `atoi()` 从 `argv[2]`、`argv[3]`
 *             取出（未做范围与合法性校验）；
 *          3. `str2ipaddr()` 将 `argv[1]` 解析为 4 字节地址，随后打印首行
 *             `PING (...)`，其中括号内的总长度按 `size + IP4_HLEN + ICMP_HLEN` 计算；
 *          4. 调用 `netstack_prefetch_arp_mapping()` 预取 ARP 映射（lwIP 移植中该函数
 *             是空实现，ARP 由协议栈自动完成）；
 *          5. 循环 `count` 次调用 `netstack_send_echo(ipaddr, size, sent, &reply)`，
 *             序号使用循环下标；返回 0（`VMM_OK`）视为收到应答，更新最小/最大/累计
 *             往返时延并打印一行结果。`reply.rtt` 单位为微秒，故显示时以
 *             `rtt/1000` 为毫秒整数部分、`rtt%1000` 为三位小数部分；
 *          6. 打印统计段：发送与接收计数、min/avg/max 往返时延，平均值按
 *             `avg_rtt / rcvd` 计算（无应答时为 0）。
 *
 * @note 每次 `netstack_send_echo()` 是阻塞调用，超时约 5 秒（`PING_DELAY_NS`），
 *       因此 `count` 较大且目标不可达时命令会长时间占用终端。
 * @note `str2ipaddr()` 的返回值被忽略：地址串非法时它提前返回 0，`ipaddr` 中未被
 *       写入的字节仍是栈上未初始化内容，命令会照此继续发包。
 * @note `count` 与 `size` 为 `uint16_t`，而 `atoi()` 返回 `int`：负数或超过 65535
 *       的输入会被静默截断回绕；`size` 过大时由网络栈内部的长度断言处理。
 * @note `min_rtt` 以 `-1`（即 `uint64_t` 全 1）作为"未收到任何应答"的哨兵值，
 *       统计前再归零。
 */
static int cmd_ping_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    uint16_t                   sent, rcvd, count = 1, size = 56;
    struct netstack_echo_reply reply;
    char                       ip_addr_str[20];
    uint32_t                   rtt_usecs, rtt_msecs;
    uint64_t                   min_rtt = -1, max_rtt = 0, avg_rtt = 0;
    uint8_t                    ipaddr[4];

    if ((argc < 2) || (argc > 4)) {
        cmd_ping_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (argc > 2) {
        count = atoi(argv[2]);
    }

    if (argc > 3) {
        size = atoi(argv[3]);
    }

    str2ipaddr(ipaddr, argv[1]);

    vmm_cdev_printf(cdev, "PING (%s) %d(%zu) bytes of data.\n", argv[1], size, (size + IP4_HLEN + ICMP_HLEN));

    netstack_prefetch_arp_mapping(ipaddr);

    for (sent = 0, rcvd = 0; sent < count; sent++) {
        if (!netstack_send_echo(ipaddr, size, sent, &reply)) {
            if (reply.rtt < min_rtt) {
                min_rtt = reply.rtt;
            }

            if (reply.rtt > max_rtt) {
                max_rtt = reply.rtt;
            }

            avg_rtt += reply.rtt;
            rtt_msecs = udiv64(reply.rtt, 1000);
            rtt_usecs = umod64(reply.rtt, 1000);
            ip4addr_to_str(ip_addr_str, (const uint8_t *)&reply.ripaddr);
            vmm_cdev_printf(
                cdev,
                "%d bytes from %s: seq=%d "
                "ttl=%d time=%d.%03dms\n",
                reply.len, ip_addr_str, reply.seqno, reply.ttl, rtt_msecs, rtt_usecs);
            rcvd++;
        }
    }

    if (min_rtt == -1) {
        min_rtt = 0;
    }

    if (rcvd) {
        avg_rtt = udiv64(avg_rtt, rcvd);
    } else {
        avg_rtt = 0;
    }

    vmm_cdev_printf(cdev, "\n----- %s ping statistics -----\n", argv[1]);
    vmm_cdev_printf(cdev, "%d packets transmitted, %d packets received\n", sent, rcvd);
    vmm_cdev_printf(cdev, "round-trip min/avg/max = ");
    rtt_msecs = udiv64(min_rtt, 1000);
    rtt_usecs = umod64(min_rtt, 1000);
    vmm_cdev_printf(cdev, "%d.%03d/", rtt_msecs, rtt_usecs);
    rtt_msecs = udiv64(avg_rtt, 1000);
    rtt_usecs = umod64(avg_rtt, 1000);
    vmm_cdev_printf(cdev, "%d.%03d/", rtt_msecs, rtt_usecs);
    rtt_msecs = udiv64(max_rtt, 1000);
    rtt_usecs = umod64(max_rtt, 1000);
    vmm_cdev_printf(cdev, "%d.%03d ms\n", rtt_msecs, rtt_usecs);

    return VMM_OK;
}

/**
 * @brief ping 命令的描述结构
 *
 * @details 由 `cmd_ping_init()` 注册、`cmd_ping_exit()` 注销。
 */
static vmm_command_t cmd_ping = {
    .name  = "ping",       /**< 命令名，即命令行上输入的 `ping` */
    .desc  = "ping target machine on network", /**< 在 help 列表中显示的一行描述 */
    .usage = cmd_ping_usage,                   /**< 用法输出回调 */
    .exec  = cmd_ping_exec,                    /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 ping 命令
 * @return 成功返回 `VMM_OK`；命令管理器报告重名等错误时返回对应错误码
 */
static int __init cmd_ping_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_ping);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_ping_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_ping);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
