/**
 * Copyright (c) 2013 Pranav Sawargaonkar.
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
 * @file vmm_virtio_net.h
 * @author Pranav Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief VirtIO 网络设备协议定义
 *
 * @details 定义网络设备特性位、链路状态、配置空间、报文头、
 *          控制 virtqueue 数据结构以及各类控制命令。
 *
 * This header has been derived from linux kernel source:
 * <linux_source>/include/uapi/linux/virtio_net.h
 *
 * The original header is BSD licensed.
 */

/* This header is BSD licensed so anyone can use the definitions to implement
 * compatible drivers/servers.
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
 */

#ifndef __VMM_VIRTIO_NET_H__
#define __VMM_VIRTIO_NET_H__

#include <vmm_types.h>

/** @brief 以太网 MAC 地址长度（字节） */
#define ETH_ALEN                       6

/** @name VirtIO 网络设备特性位
 * @{
 */
#define VMM_VIRTIO_NET_F_CSUM          0  /**< 设备可处理带部分校验和的报文 */
#define VMM_VIRTIO_NET_F_GUEST_CSUM    1  /**< 客户机可处理带部分校验和的报文 */
#define VMM_VIRTIO_NET_F_MAC           5  /**< 设备通过 config.mac 提供 MAC 地址 */
#define VMM_VIRTIO_NET_F_GSO           6  /**< 传统特性：设备可处理任意 GSO 类型的报文 */
#define VMM_VIRTIO_NET_F_GUEST_TSO4    7  /**< 客户机可接收 IPv4 TCP 分段卸载（TSO）报文 */
#define VMM_VIRTIO_NET_F_GUEST_TSO6    8  /**< 客户机可接收 IPv6 TCP 分段卸载报文 */
#define VMM_VIRTIO_NET_F_GUEST_ECN     9  /**< 客户机可接收带 ECN 的 TCP 分段卸载报文 */
#define VMM_VIRTIO_NET_F_GUEST_UFO     10 /**< 客户机可接收 IPv4 UDP 分段卸载（UFO）报文 */
#define VMM_VIRTIO_NET_F_HOST_TSO4     11 /**< 设备可接收 IPv4 TCP 分段卸载报文 */
#define VMM_VIRTIO_NET_F_HOST_TSO6     12 /**< 设备可接收 IPv6 TCP 分段卸载报文 */
#define VMM_VIRTIO_NET_F_HOST_ECN      13 /**< 设备可接收带 ECN 的 TCP 分段卸载报文 */
#define VMM_VIRTIO_NET_F_HOST_UFO      14 /**< 设备可接收 IPv4 UDP 分段卸载报文 */
#define VMM_VIRTIO_NET_F_MRG_RXBUF     15 /**< 设备可合并多个接收缓冲区 */
#define VMM_VIRTIO_NET_F_STATUS        16 /**< config.status 字段有效 */
#define VMM_VIRTIO_NET_F_CTRL_VQ       17 /**< 存在控制 virtqueue */
#define VMM_VIRTIO_NET_F_CTRL_RX       18 /**< 支持通过控制队列设置接收模式 */
#define VMM_VIRTIO_NET_F_CTRL_VLAN     19 /**< 支持通过控制队列进行 VLAN 过滤 */
#define VMM_VIRTIO_NET_F_CTRL_RX_EXTRA 20 /**< 支持扩展接收模式控制命令 */
#define VMM_VIRTIO_NET_F_GUEST_ANNOUNCE                                                                                                              \
    21                                    /**< 客户机可在网络上宣告本设备                                                                             \
                                            * （GUEST_ANNOUNCE） */
#define VMM_VIRTIO_NET_F_MQ                                                                                                                          \
    22                                    /**< 设备支持接收流引导（多队列）                                                                           \
                                            * （MQ），队列对数见 config.max_virtqueue_pairs */
#define VMM_VIRTIO_NET_F_CTRL_MAC_ADDR 23 /**< 可通过控制队列设置 MAC 地址 */
/** @} */

#ifndef VMM_VIRTIO_NET_NO_LEGACY
#define VMM_VIRTIO_NET_F_GSO 6            /**< 传统别名：与上方 VMM_VIRTIO_NET_F_GSO 重复定义且取值相同 */
#endif                                    /* !VMM_VIRTIO_NET_NO_LEGACY */

/** @name 网络设备链路状态位
 * @{
 */
#define VMM_VIRTIO_NET_S_LINK_UP  1       /**< 链路已连通 */
#define VMM_VIRTIO_NET_S_ANNOUNCE 2       /**< 需要客户机进行设备宣告 */
/** @} */

/**
 * @brief VirtIO 网络设备配置空间
 *
 * @details 各字段是否有效取决于协商的特性位；结构按 1 字节对齐打包。
 *          Xvisor 模拟器将 status 初始化为 VMM_VIRTIO_NET_S_LINK_UP，
 *          并将 max_virtqueue_pairs 初始化为客户机 vCPU 数量。
 */
struct vmm_virtio_net_config {
    /* 仅当 VIRTIO_NET_F_MAC 协商时有效 */
    uint8_t  mac[6]; /**< 设备 MAC 地址，共 ETH_ALEN 字节（仅当 F_MAC 协商） */
    /* 含义见 VIRTIO_NET_F_STATUS 与 VMM_VIRTIO_NET_S_* */
    uint16_t status; /**< 链路状态位图，取 VMM_VIRTIO_NET_S_*（仅当 F_STATUS 协商） */
    /* 设备支持的最大收发队列对数，相关特性位为 VIRTIO_NET_F_MQ，
     * 控制命令见 VMM_VIRTIO_NET_CTRL_MQ，合法取值为 1..0x8000
     */
    uint16_t max_virtqueue_pairs; /**< 最大收发队列对数，每对含一个接收队列和一个发送队列，取值 1..0x8000（仅当 F_MQ 协商） */
} __attribute__((packed));

/* 该结构是发送和接收 scatter-gather 列表的第一个元素；未协商 GSO 或
 * CSUM 特性时，除 flags 外的字段均为 0，但其内容可以忽略。 */
/**
 * @brief VirtIO 网络报文头
 *
 * @details 始终位于发送/接收缓冲区的起始位置。未协商 GSO 或 CSUM 相关
 *          特性时，除 flags 外的字段均为 0，驱动与设备可忽略其内容。
 *          这些卸载特性在 Xvisor 中尚未实现。
 */
struct vmm_virtio_net_hdr {
#define VIRTIO_NET_HDR_F_NEEDS_CSUM 1  /**< 需使用 csum_start/csum_offset 计算校验和 */
#define VIRTIO_NET_HDR_F_DATA_VALID 2  /**< 校验和已由设备验证 */
    uint8_t flags;                     /**< 标志位，取 VIRTIO_NET_HDR_F_* */
#define VIRTIO_NET_HDR_GSO_NONE  0     /**< 非 GSO 报文 */
#define VIRTIO_NET_HDR_GSO_TCPV4 1     /**< IPv4 TCP 分段卸载（TSO） */
#define VIRTIO_NET_HDR_GSO_UDP   3     /**< IPv4 UDP 分段卸载（UFO） */
#define VIRTIO_NET_HDR_GSO_TCPV6 4     /**< IPv6 TCP 分段卸载 */
#define VIRTIO_NET_HDR_GSO_ECN   0x80  /**< 与上述 GSO 类型按位或，表示 TCP 设置了 ECN */
    uint8_t  gso_type;                 /**< GSO 类型，取 VIRTIO_NET_HDR_GSO_*，可再或上 ECN 标志 */
    uint16_t hdr_len;                  /**< 报文头长度（以太网 + IP + TCP/UDP），GSO 时有效 */
    uint16_t gso_size;                 /**< 每个 GSO 分段的最大负载字节数（MSS） */
    uint16_t csum_start;               /**< 计算校验和的起始偏移（相对报文起始处，字节） */
    uint16_t csum_offset;              /**< 校验和字段相对 csum_start 的偏移（字节） */
};

/* 协商 MRG_RXBUF 特性后使用该版本的报文头。 */
/**
 * @brief 协商 MRG_RXBUF 后使用的网络报文头
 *
 * @details 在基本报文头之后增加 num_buffers 字段，用于描述一次接收
 *          合并了多少个接收缓冲区。
 */
struct vmm_virtio_net_hdr_mrg_rxbuf {
    struct vmm_virtio_net_hdr hdr;         /**< 基本网络报文头 */
    uint16_t                  num_buffers; /**< 合并到本次接收的缓冲区数量 */
};

/*
 * 控制 virtqueue 数据结构
 *
 * 控制 virtqueue 的第一个 scatter-gather 项存放命令头，最后一个项
 * 存放应答状态，命令数据位于两者之间。
 */
/**
 * @brief VirtIO 网络控制命令头
 *
 * @details 控制 virtqueue 的第一个 scatter-gather 项存放该头部，
 *          最后一个项存放 1 字节应答状态，命令数据位于两者之间。
 */
struct vmm_virtio_net_ctrl_hdr {
    uint8_t class; /**< 控制类别，取 VMM_VIRTIO_NET_CTRL_* */
    uint8_t cmd;   /**< 类别内的命令号 */
} __attribute__((packed));

/** @brief 控制命令应答状态类型（1 字节） */
typedef uint8_t vmm_virtio_net_ctrl_ack_t;

/** @name 控制命令应答状态
 * @{
 */
#define VMM_VIRTIO_NET_OK               0 /**< 命令成功 */
#define VMM_VIRTIO_NET_ERR              1 /**< 命令失败 */
/** @} */

/**
 * @name 接收模式控制（类 VMM_VIRTIO_NET_CTRL_RX）
 *
 * 各命令均要求命令数据中携带 1 字节状态值：0 表示关闭，非 0 表示开启。
 * 命令 0、1 需要 VMM_VIRTIO_NET_F_CTRL_RX 特性，命令 2-5 还需要
 * VMM_VIRTIO_NET_F_CTRL_RX_EXTRA 特性。
 * @{
 */
#define VMM_VIRTIO_NET_CTRL_RX          0 /**< 控制类别：接收模式 */
#define VMM_VIRTIO_NET_CTRL_RX_PROMISC  0 /**< 命令：混杂模式开关 */
#define VMM_VIRTIO_NET_CTRL_RX_ALLMULTI 1 /**< 命令：接收全部多播地址开关 */
#define VMM_VIRTIO_NET_CTRL_RX_ALLUNI   2 /**< 命令：接收全部单播地址开关 */
#define VMM_VIRTIO_NET_CTRL_RX_NOMULTI  3 /**< 命令：禁止接收多播地址开关 */
#define VMM_VIRTIO_NET_CTRL_RX_NOUNI    4 /**< 命令：禁止接收单播地址开关 */
#define VMM_VIRTIO_NET_CTRL_RX_NOBCAST  5 /**< 命令：禁止接收广播地址开关 */
/** @} */

/*
 * 控制 MAC 过滤表
 *
 * MAC 过滤表由 hypervisor 管理，客户机应认为其容量无限。过滤是非精确的：
 * 受 hypervisor 资源限制，客户机可能收到未在过滤表中列出的源地址报文。
 *
 * 除 class/cmd 头之外，TABLE_SET 命令还需要两个输出 scatter-gather 项，
 * 每项包含 4 字节条目数以及其后的连续 ETH_ALEN 字节 MAC 地址流；第一项
 * 为单播地址，第二项为多播地址。该功能在 VIRTIO_NET_F_CTRL_RX 特性可用
 * 时存在。
 */
/**
 * @brief VirtIO MAC 过滤表
 *
 * @details entries 之后紧跟 entries 个 ETH_ALEN 字节的 MAC 地址。
 */
struct vmm_virtio_net_ctrl_mac {
    uint32_t entries;           /**< MAC 地址条目数 */
    uint8_t  macs[][ETH_ALEN];  /**< MAC 地址数组，每个地址 ETH_ALEN 字节 */
} __attribute__((packed));

/**
 * @name MAC 过滤表控制（类 VMM_VIRTIO_NET_CTRL_MAC）
 *
 * MAC 过滤表由 hypervisor 管理，客户机应认为其容量无限；受 hypervisor
 * 资源限制，过滤可能是非精确的，客户机仍可能收到未在表中的源地址报文。
 * TABLE_SET 命令需要两个输出 scatter-gather 项，每项均以 4 字节条目数
 * 开头，后接连续的 ETH_ALEN 字节 MAC 地址；第一项为单播地址，第二项为
 * 多播地址。该功能需要 VMM_VIRTIO_NET_F_CTRL_RX 特性。
 * @{
 */
#define VMM_VIRTIO_NET_CTRL_MAC           1 /**< 控制类别：MAC 过滤表 */
#define VMM_VIRTIO_NET_CTRL_MAC_TABLE_SET 0 /**< 命令：设置单播/多播 MAC 过滤表 */
/** @} */

/**
 * @name VLAN 过滤控制（类 VMM_VIRTIO_NET_CTRL_VLAN）
 *
 * ADD/DEL 命令均要求命令数据中携带 2 字节 VLAN ID；未加入过滤表的
 * VLAN 可能被 hypervisor 过滤，DEL 与 ADD 作用相反。该功能需要
 * VMM_VIRTIO_NET_F_CTRL_VLAN 特性。
 * @{
 */
#define VMM_VIRTIO_NET_CTRL_VLAN          2 /**< 控制类别：VLAN 过滤 */
#define VMM_VIRTIO_NET_CTRL_VLAN_ADD      0 /**< 命令：添加 VLAN ID */
#define VMM_VIRTIO_NET_CTRL_VLAN_DEL      1 /**< 命令：删除 VLAN ID */
/** @} */

/**
 * @name 链路宣告确认（类 VMM_VIRTIO_NET_CTRL_ANNOUNCE）
 *
 * 驱动使用 ACK 命令确认已收到设备通知；设备收到后清除
 * config.status 中的 VMM_VIRTIO_NET_S_ANNOUNCE 位。
 * @{
 */
#define VMM_VIRTIO_NET_CTRL_ANNOUNCE      3 /**< 控制类别：链路宣告确认 */
#define VMM_VIRTIO_NET_CTRL_ANNOUNCE_ACK  0 /**< 命令：确认收到宣告通知 */
/** @} */

/*
 * 控制接收流引导
 *
 * VMM_VIRTIO_NET_CTRL_MQ_VQ_PAIRS_SET 命令用于启用接收流引导，指定
 * 后续使用的发送/接收队列对数。设备消费并确认该命令后，不会在指定
 * 之外的接收队列上引导新报文，也不会从指定之外的发送队列读取；相应地，
 * 驱动不应在指定之外的队列上发送新报文。
 */
/**
 * @brief VirtIO 多队列控制参数
 *
 * @details 作为 VMM_VIRTIO_NET_CTRL_MQ_VQ_PAIRS_SET 命令的数据，
 *          给出客户机使用的发送/接收队列对数。
 */
struct vmm_virtio_net_ctrl_mq {
    uint16_t virtqueue_pairs; /**< 客户机启用的收发队列对数，取值 VMM_VIRTIO_NET_CTRL_MQ_VQ_PAIRS_MIN..MAX */
};

/**
 * @name 接收流引导（类 VMM_VIRTIO_NET_CTRL_MQ）
 *
 * VQ_PAIRS_SET 命令指定后续使用的发送/接收队列对数。设备消费并确认
 * 该命令后，只会在指定队列上引导新报文，也不会从其他发送队列读取；
 * 驱动同样不应在其他队列上发送新报文。
 * @{
 */
#define VMM_VIRTIO_NET_CTRL_MQ              4      /**< 控制类别：接收流引导 */
#define VMM_VIRTIO_NET_CTRL_MQ_VQ_PAIRS_SET 0      /**< 命令：设置生效的队列对数 */
#define VMM_VIRTIO_NET_CTRL_MQ_VQ_PAIRS_MIN 1      /**< 队列对数最小值 */
#define VMM_VIRTIO_NET_CTRL_MQ_VQ_PAIRS_MAX 0x8000 /**< 队列对数最大值 */
/** @} */

#endif /* __VMM_VIRTIO_NET_H__ */
