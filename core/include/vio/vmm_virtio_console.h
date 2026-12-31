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
 * @file vmm_virtio_console.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief VirtIO 控制台设备协议定义
 *
 * @details 定义控制台特性位、配置空间、端口控制消息和控制事件。控制
 *          消息在主机与客户机之间按端口传递，配置空间报告控制台尺寸、
 *          端口数量和紧急写寄存器。
 *
 * This header has been derived from linux kernel source:
 * <linux_source>/include/uapi/linux/virtio_console.h
 *
 * The original header is BSD licensed.
 */

/*
 * This header, excluding the #ifdef __KERNEL__ part, is BSD licensed so
 * anyone can use the definitions to implement compatible drivers/servers:
 *
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of IBM nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL IBM OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * Copyright (C) Red Hat, Inc., 2009, 2010, 2011
 * Copyright (C) Amit Shah <amit.shah@redhat.com>, 2009, 2010, 2011
 */

#ifndef __VMM_VIRTIO_CONSOLE_H__
#define __VMM_VIRTIO_CONSOLE_H__

#include <vmm_types.h>

/** @name 控制台特性位
 * @{
 */
#define VMM_VIRTIO_CONSOLE_F_SIZE        0 /**< 主机（设备）通过 config.cols/rows 提供控制台尺寸 */
#define VMM_VIRTIO_CONSOLE_F_MULTIPORT   1 /**< 主机（设备）支持多个端口 */
#define VMM_VIRTIO_CONSOLE_F_EMERG_WRITE 2 /**< 主机（设备）支持紧急写寄存器 */
/** @} */

/** @brief 无效端口 ID（所有位均为 1） */
#define VMM_VIRTIO_CONSOLE_BAD_ID        (~(uint32_t)0)

/**
 * @brief VirtIO 控制台配置空间
 *
 * @details Xvisor 控制台模拟器除 VMM_VIRTIO_RING_F_EVENT_IDX 外只声明
 *          F_EMERG_WRITE，cols、rows 和 max_nr_ports 固定为 80、24 和 1。
 *          读取 emerg_wr 时，紧急读 FIFO 非空则取出一个字节（按 4 字节
 *          读取时该字节与 bit31 相或，按 1 或 2 字节读取时 bit31 被截断
 *          丢弃），FIFO 为空或读取长度非法则返回 0；写入时取写入值的
 *          最低字节，作为客户机输出分发给虚拟串口的接收器。
 */
struct vmm_virtio_console_config {
    uint16_t cols; /**< 屏幕列数（仅当 F_SIZE 特性协商） */
    uint16_t rows; /**< 屏幕行数（仅当 F_SIZE 特性协商） */
    uint32_t max_nr_ports; /**< 设备支持的最大端口数（仅当 F_MULTIPORT 特性协商） */
    uint32_t emerg_wr; /**< 紧急写寄存器：写入输出字符，读取取回紧急读 FIFO 数据 */
} __attribute__((packed));

/**
 * @brief VirtIO 控制台端口控制消息
 *
 * @details 用于主机与客户机之间针对某个端口的控制通信；消息可带有
 *          额外的数据部分（如端口名称）。
 */
struct vmm_virtio_console_control {
    uint32_t id;    /**< 端口号 */
    uint16_t event; /**< 控制事件类型（VMM_VIRTIO_CONSOLE_*） */
    uint16_t value; /**< 事件的附加信息，含义由事件类型决定 */
};

/**
 * @name 控制台控制事件
 *
 * @details DEVICE_READY 和 PORT_READY 由驱动发往设备，PORT_OPEN 可双向
 *          发送，其余事件由设备发往驱动。id 均为端口号；RESIZE 的 cols、
 *          rows 以及 PORT_NAME 的名称字符串作为控制消息之后的负载传递。
 * @{
 */
#define VMM_VIRTIO_CONSOLE_DEVICE_READY 0 /**< 驱动->设备：驱动已就绪，value 为 1 */
#define VMM_VIRTIO_CONSOLE_PORT_ADD     1 /**< 设备->驱动：新增端口 */
#define VMM_VIRTIO_CONSOLE_PORT_REMOVE  2 /**< 设备->驱动：移除端口 */
#define VMM_VIRTIO_CONSOLE_PORT_READY   3 /**< 驱动->设备：端口初始化完成，value 为 1 */
#define VMM_VIRTIO_CONSOLE_CONSOLE_PORT 4 /**< 设备->驱动：标记为控制台端口，value 为 1 表示是控制台端口 */
#define VMM_VIRTIO_CONSOLE_RESIZE       5 /**< 设备->驱动：控制台尺寸变化，value 未使用 */
#define VMM_VIRTIO_CONSOLE_PORT_OPEN    6 /**< 双向：打开/关闭端口，value 为 1 表示打开、0 表示关闭 */
#define VMM_VIRTIO_CONSOLE_PORT_NAME    7 /**< 设备->驱动：端口名称，value 未使用 */
/** @} */

#endif /* __VMM_VIRTIO_CONSOLE_H__ */
