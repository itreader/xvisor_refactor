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
 * @file vmm_virtio_rpmsg.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief VirtIO RPMSG 框架协议定义
 *
 * @details 定义 rpmsg 消息公共头部、动态名称服务公告消息及其标志，
 *          以及名称服务使用的保留地址和特性位。消息由 VirtIO RPMSG
 *          模拟器在客户机与虚拟消息（vmsg）节点之间转发。
 *
 * This header has been derived from linux kernel source:
 * <linux_source>/drivers/rpmsg/virtio_rpmsg_bus.c
 *
 * The original header is GPL licensed.
 */

#ifndef __VMM_VIRTIO_RPMSG_H__
#define __VMM_VIRTIO_RPMSG_H__

#include <vmm_types.h>

/** @brief 名称服务公告中 name 字段的字节数（含结尾 NUL） */
#define VMM_VIRTIO_RPMSG_NS_NAME_SIZE 32

/** @brief 保留给名称服务公告消息的源/目的地址（固定为 53） */
#define VMM_VIRTIO_RPMSG_NS_ADDR      (53)

/** @name VirtIO RPMSG 特性位
 * @{
 */
#define VMM_VIRTIO_RPMSG_F_NS         0 /**< 设备支持名称服务公告 */
/** @} */

/**
 * @brief 所有 rpmsg 消息的公共头部
 *
 * @details rpmsg 总线上发送或接收的每条消息都以该头部开始；头部之后
 *          紧跟 len 字节的载荷，结构按 1 字节对齐打包。src、dst、
 *          reserved、len 和 flags 在传输时均使用小端序。
 */
struct vmm_rpmsg_hdr {
    uint32_t src;      /**< 源端点地址 */
    uint32_t dst;      /**< 目的端点地址 */
    uint32_t reserved; /**< 保留字段，供未来使用 */
    uint16_t len;      /**< 载荷长度（字节） */
    uint16_t flags;    /**< 消息标志；当前未定义具体取值 */
    uint8_t  data[0];  /**< 长度为 len 字节的消息载荷数据（零长数组） */
} __attribute__((packed));

/**
 * @brief 动态名称服务公告消息
 *
 * @details 该消息用于发布新的远端服务，或公告已有远端服务被移除；
 *          消息头部的 src/dst 均使用 VMM_VIRTIO_RPMSG_NS_ADDR。
 */
struct vmm_rpmsg_ns_msg {
    char     name[VMM_VIRTIO_RPMSG_NS_NAME_SIZE]; /**< 远端服务名称，以 NUL 结尾的 ASCII 字符串，最长 31 个字符 */
    uint32_t addr;                                /**< 已发布远端服务的 32 位端点地址 */
    uint32_t flags;                               /**< 服务是创建还是销毁（VMM_VIRTIO_RPMSG_NS_*） */
} __attribute__((packed));

/**
 * @brief 动态名称服务公告标志
 *
 * 取值用于 vmm_rpmsg_ns_msg 的 flags 字段。
 */
enum vmm_rpmsg_ns_flags {
    VMM_VIRTIO_RPMSG_NS_CREATE  = 0, /**< 新的远端服务刚刚创建 */
    VMM_VIRTIO_RPMSG_NS_DESTROY = 1, /**< 已知的远端服务刚刚销毁 */
};

#endif                               /* __VMM_VIRTIO_RPMSG_H__ */
