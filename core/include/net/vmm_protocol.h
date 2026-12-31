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
 * @file vmm_protocol.h
 * @author Sukanto Ghosh <sukantoghosh@gmail.com>
 * @brief 网络协议辅助工具
 *
 * @details 定义以太网、IPv4、ICMP、TCP、ARP 报文头及字段访问宏，并提供
 *          以太网/IPv4 地址的判断、比较与格式化等内联辅助函数。
 *
 * Portions of this file have been adapted from linux source header
 * include/linux/etherdevice.h which is licensed under GPLv2:
 *
 * Original authors:
 *  Ross Biro
 *  Fred N. van Kempen <waltje@uWalt.NL.Mugnet.ORG>
 *  Alan Cox <gw4pts@gw4pts.ampr.org>
 */

#ifndef __VMM_PROTOCOL_H_
#define __VMM_PROTOCOL_H_

#include <libs/stringlib.h>
#include <vmm_host_io.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>
#include <vmm_types.h>

/**
 * @brief 判断以太网地址是否全为零
 *
 * @param addr 6 字节以太网地址
 * @return 全零返回非 0 值，否则返回 0
 */
static inline int is_zero_ether_addr(const uint8_t *addr)
{
    return !(addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5]);
}

/**
 * @brief 判断以太网地址是否为多播地址
 *
 * 检查组播位（首字节最低位），广播地址同样被视为多播地址。
 *
 * @param addr 6 字节以太网地址
 * @return 多播返回非 0 值，否则返回 0
 */
static inline int is_multicast_ether_addr(const uint8_t *addr)
{
    return 0x01 & addr[0];
}

/**
 * @brief 判断以太网地址是否为本地管理地址
 *
 * 检查 IEEE 802 定义的本地管理位（首字节次低位）。
 *
 * @param addr 6 字节以太网地址
 * @return 本地管理地址返回非 0 值，否则返回 0
 */
static inline int is_local_ether_addr(const uint8_t *addr)
{
    return 0x02 & addr[0];
}

/**
 * @brief 判断以太网地址是否为广播地址
 *
 * @param addr 6 字节以太网地址
 * @return 6 个字节全为 0xFF 时返回非 0 值，否则返回 0
 */
static inline int is_broadcast_ether_addr(const uint8_t *addr)
{
    return (addr[0] & addr[1] & addr[2] & addr[3] & addr[4] & addr[5]) == 0xff;
}

/**
 * @brief 判断以太网地址是否为单播地址
 *
 * @param addr 6 字节以太网地址
 * @return 单播返回非 0 值，否则返回 0
 */
static inline int is_unicast_ether_addr(const uint8_t *addr)
{
    return !is_multicast_ether_addr(addr);
}

/**
 * @brief 判断以太网地址是否有效
 *
 * 既不是多播地址也不是全零地址时有效；广播地址属于多播，因此也会被排除。
 *
 * @param addr 6 字节以太网地址
 * @return 有效返回非 0 值，否则返回 0
 */
static inline int is_valid_ether_addr(const uint8_t *addr)
{
    /* FF:FF:FF:FF:FF:FF is a multicast address so we don't need to
     * explicitly check for it here. */
    return !is_multicast_ether_addr(addr) && !is_zero_ether_addr(addr);
}

/**
 * @brief 用时间戳填充缓冲区
 *
 * 使用 vmm_timer_timestamp() 的当前值填充缓冲区，不具备密码学随机性，
 * 仅适用于生成 MAC 地址等对随机质量要求不高的场景。
 *
 * @param buf 输出缓冲区
 * @param len 需要填充的字节数；小于等于 0 时不写入
 */
static inline void get_random_bytes(uint8_t *buf, int len)
{
    uint64_t tstamp;
    int      off = 0;

    while (len > 0) {
        tstamp = vmm_timer_timestamp();

        if (len < sizeof(uint64_t)) {
            memcpy(buf + off, &tstamp, len);
            off += len;
            len -= len;
        } else {
            memcpy(buf + off, &tstamp, sizeof(uint64_t));
            off += sizeof(uint64_t);
            len -= sizeof(uint64_t);
        }
    }
}

/**
 * @brief 生成软件分配的随机以太网地址
 *
 * 生成 6 字节地址，清除多播位并置位本地管理位（IEEE 802）。
 *
 * @param addr 输出以太网地址缓冲区（6 字节）
 */
static inline void random_ether_addr(uint8_t *addr)
{
    get_random_bytes(addr, 6);
    addr[0] &= 0xfe; /* clear multicast bit */
    addr[0] |= 0x02; /* set local assignment bit (IEEE802) */
}

/**
 * @brief 比较两个以太网地址
 *
 * @param addr1 第一个 6 字节以太网地址
 * @param addr2 第二个 6 字节以太网地址
 * @return 两个地址相同返回 0，不同返回非 0 值
 */
static inline unsigned compare_ether_addr(const uint8_t *addr1, const uint8_t *addr2)
{
    const uint16_t *a = (const uint16_t *)addr1;
    const uint16_t *b = (const uint16_t *)addr2;

    return ((a[0] ^ b[0]) | (a[1] ^ b[1]) | (a[2] ^ b[2])) != 0;
}

/**
 * @brief 将以太网地址转换为字符串
 *
 * 输出格式为 “XX:XX:XX:XX:XX:XX”（大写十六进制）。
 *
 * @param str 目标字符串缓冲区（至少 18 字节）
 * @param addr 6 字节以太网地址
 * @return 返回 str
 */
static inline char *ethaddr_to_str(char *str, const uint8_t *addr)
{
    vmm_sprintf(str, "%02X:%02X:%02X:%02X:%02X:%02X", addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
    return str;
}

/**
 * @brief 将 IPv4 地址转换为字符串
 *
 * 按内存中的字节顺序输出为 “a.b.c.d”，输入应为网络字节序地址。
 *
 * @param str 目标字符串缓冲区（至少 16 字节）
 * @param addr 4 字节 IPv4 地址
 * @return 返回 str
 */
static inline char *ip4addr_to_str(char *str, const uint8_t *addr)
{
    vmm_sprintf(str, "%d.%d.%d.%d", addr[0], addr[1], addr[2], addr[3]);
    return str;
}

/**
 * @brief 以太网帧头
 *
 * 不含前导码与 FCS；各字段按以太网线格式排列。
 */
struct eth_header {
    uint8_t  dstmac[6];  /**< 目的 MAC 地址（6 字节） */
    uint8_t  srcmac[6];  /**< 源 MAC 地址（6 字节） */
    uint16_t ethertype;  /**< 类型/长度字段（大端序，0x0800 表示 IPv4） */
    uint8_t  payload[0]; /**< 载荷起始位置（零长度数组，仅用于定位后续数据） */
} __packed;

/** @brief 以太网帧头长度（sizeof(struct eth_header)，14 字节） */
#define ETHER_HLEN                 (sizeof(struct eth_header))

/** @brief 获取以太网帧的源 MAC 地址指针（6 字节，未做字节序转换） */
#define ether_srcmac(ether_frame)  (((struct eth_header *)(ether_frame))->srcmac)
/** @brief 获取以太网帧的目的 MAC 地址指针（6 字节，未做字节序转换） */
#define ether_dstmac(ether_frame)  (((struct eth_header *)(ether_frame))->dstmac)
/** @brief 获取主机字节序的以太网类型/长度字段 */
#define ether_type(ether_frame)    vmm_be16_to_cpu(((struct eth_header *)(ether_frame))->ethertype)
/** @brief 获取以太网帧的载荷起始指针 */
#define ether_payload(ether_frame) (((struct eth_header *)(ether_frame))->payload)

/**
 * @brief IPv4 报文头
 *
 * 仅描述 20 字节的基本首部，不包含选项字段。
 */
struct ip_header {
    uint8_t  vhl;          /**< 版本（高 4 位）与首部长度（低 4 位，单位 32 位字） */
    uint8_t  tos;          /**< 服务类型 */
    uint16_t len;          /**< 总长度（字节，大端序，含首部） */
    uint16_t ipid;         /**< 标识字段（大端序） */
    uint16_t ipoffset;     /**< 标志与分片偏移（大端序） */
    uint8_t  ttl;          /**< 生存时间 */
    uint8_t  protocol;     /**< 上层协议号（1=ICMP、6=TCP、17=UDP） */
    uint16_t ipchksum;     /**< 首部校验和（大端序） */
    uint8_t  srcipaddr[4]; /**< 源 IPv4 地址（网络字节序） */
    uint8_t  dstipaddr[4]; /**< 目的 IPv4 地址（网络字节序） */
    uint8_t  payload[0];   /**< 载荷起始位置（零长度数组，仅用于定位后续数据） */
} __packed;

/** @brief IPv4 基本首部长度（20 字节，不含选项） */
#define IP4_HLEN              (sizeof(struct ip_header))

/** @brief 获取 IPv4 报文的源地址指针（4 字节） */
#define ip_srcaddr(ip_frame)  (((struct ip_header *)(ip_frame))->srcipaddr)
/** @brief 获取 IPv4 报文的目的地址指针（4 字节） */
#define ip_dstaddr(ip_frame)  (((struct ip_header *)(ip_frame))->dstipaddr)
/** @brief 获取 IPv4 报文的 TTL */
#define ip_ttl(ip_frame)      (((struct ip_header *)(ip_frame))->ttl)
/** @brief 获取 IPv4 报文的上层协议号 */
#define ip_protocol(ip_frame) (((struct ip_header *)(ip_frame))->protocol)
/** @brief 获取主机字节序的 IPv4 报文总长度（字节） */
#define ip_len(ip_frame)      vmm_be16_to_cpu(((struct ip_header *)(ip_frame))->len)
/** @brief 获取主机字节序的 IPv4 首部校验和 */
#define ip_chksum(ip_frame)   vmm_be16_to_cpu(((struct ip_header *)(ip_frame))->ipchksum)
/** @brief 获取 IPv4 报文的载荷起始指针 */
#define ip_payload(ip_frame)  (((struct ip_header *)(ip_frame))->payload)

/**
 * @brief ICMP 报文头
 *
 * 前 4 个字节（type、code、checksum）为所有 ICMP 报文共有；id 与
 * sequence 仅对回显请求/应答等类型有意义。
 */
struct icmp_header {
    uint8_t  type;       /**< 报文类型（如 8=回显请求、0=回显应答） */
    uint8_t  code;       /**< 类型相关的代码 */
    uint16_t checksum;   /**< 校验和（大端序） */
    uint16_t id;         /**< 标识符（大端序） */
    uint16_t sequence;   /**< 序列号（大端序） */
    uint8_t  payload[0]; /**< 载荷起始位置（零长度数组，仅用于定位后续数据） */
} __packed;

/** @brief ICMP 报文头长度（8 字节） */
#define ICMP_HLEN                 (sizeof(struct icmp_header))

/** @brief 获取 ICMP 报文类型 */
#define icmp_type(icmp_frame)     (((struct icmp_header *)(icmp_frame))->type)
/** @brief 获取 ICMP 代码 */
#define icmp_code(icmp_frame)     (((struct icmp_header *)(icmp_frame))->code)
/** @brief 获取主机字节序的 ICMP 校验和 */
#define icmp_checksum(icmp_frame) vmm_be16_to_cpu(((struct icmp_header *)(icmp_frame))->checksum)
/** @brief 获取主机字节序的 ICMP 标识符 */
#define icmp_id(icmp_frame)       vmm_be16_to_cpu(((struct icmp_header *)(icmp_frame))->id)
/**
 * @brief 获取主机字节序的 ICMP 序列号
 *
 * @note 当前实现按 struct tcp_header 的 sequence 字段（偏移 4）取值，
 *       与该字段在 ICMP 头中的实际偏移（6）不一致，实际读到的是 id 字段。
 */
#define icmp_sequence(icmp_frame) vmm_be16_to_cpu(((struct tcp_header *)(icmp_frame))->sequence)
/** @brief 获取 ICMP 报文的载荷起始指针 */
#define icmp_payload(icmp_frame)  (((struct icmp_header *)(icmp_frame))->payload)

/**
 * @brief TCP 报文头
 *
 * 仅描述 20 字节的基本首部，不包含选项字段。
 */
struct tcp_header {
    uint16_t srcport;    /**< 源端口（大端序） */
    uint16_t dstport;    /**< 目的端口（大端序） */
    uint32_t sequence;   /**< 序列号（大端序） */
    uint32_t acknumber;  /**< 确认号（大端序） */
    uint16_t flags;      /**< 数据偏移与标志位（大端序，高 4 位为以 32 位字为单位的数据偏移） */
    uint16_t window;     /**< 窗口大小（大端序） */
    uint16_t checksum;   /**< 校验和（大端序，含伪首部） */
    uint16_t urgent;     /**< 紧急指针（大端序） */
    uint8_t  payload[0]; /**< 载荷起始位置（零长度数组，仅用于定位后续数据） */
} __packed;

/** @brief TCP 基本首部长度（20 字节，不含选项） */
#define TCP_HLEN                 (sizeof(struct tcp_header))

/** @brief 获取主机字节序的 TCP 源端口 */
#define tcp_srcport(tcp_frame)   vmm_be16_to_cpu(((struct tcp_header *)(tcp_frame))->srcport)
/** @brief 获取主机字节序的 TCP 目的端口 */
#define tcp_dstport(tcp_frame)   vmm_be16_to_cpu(((struct tcp_header *)(tcp_frame))->dstport)
/** @brief 获取主机字节序的 TCP 序列号 */
#define tcp_sequence(tcp_frame)  vmm_be32_to_cpu(((struct tcp_header *)(tcp_frame))->sequence)
/** @brief 获取主机字节序的 TCP 确认号 */
#define tcp_acknumber(tcp_frame) vmm_be32_to_cpu(((struct tcp_header *)(tcp_frame))->acknumber)
/** @brief 获取主机字节序的 TCP 数据偏移与标志位 */
#define tcp_flags(tcp_frame)     vmm_be16_to_cpu(((struct tcp_header *)(tcp_frame))->flags)
/** @brief 获取主机字节序的 TCP 窗口大小 */
#define tcp_window(tcp_frame)    vmm_be16_to_cpu(((struct tcp_header *)(tcp_frame))->window)
/** @brief 获取主机字节序的 TCP 校验和 */
#define tcp_checksum(tcp_frame)  vmm_be16_to_cpu(((struct tcp_header *)(tcp_frame))->checksum)
/** @brief 获取主机字节序的 TCP 紧急指针 */
#define tcp_urgent(tcp_frame)    vmm_be16_to_cpu(((struct tcp_header *)(tcp_frame))->urgent)
/** @brief 获取 TCP 报文的载荷起始指针 */
#define tcp_payload(tcp_frame)   (((struct tcp_header *)(tcp_frame))->payload)

/**
 * @brief ARP 报文头
 *
 * 按以太网（6 字节硬件地址）+ IPv4（4 字节协议地址）场景描述，
 * 共 28 字节；其它链路层/协议组合的地址长度由 hlen、plen 指示，
 * 本结构不足以表示。
 */
struct arp_header {
    uint16_t htype;  /**< 硬件类型（大端序，1 表示以太网） */
    uint16_t ptype;  /**< 上层协议类型（大端序，0x0800 表示 IPv4） */
    uint8_t  hlen;   /**< 硬件地址长度（字节） */
    uint8_t  plen;   /**< 协议地址长度（字节） */
    uint16_t oper;   /**< 操作码（大端序，1=请求、2=应答） */
    uint8_t  sha[6]; /**< 发送方硬件地址 */
    uint8_t  spa[4]; /**< 发送方协议地址（IPv4 地址） */
    uint8_t  tha[6]; /**< 目标硬件地址 */
    uint8_t  tpa[4]; /**< 目标协议地址（IPv4 地址） */
} __packed;

/** @brief ARP 报文头长度（28 字节，以太网/IPv4 场景） */
#define ARP_HLEN             (sizeof(struct arp_header))

/** @brief 获取主机字节序的 ARP 硬件类型 */
#define arp_htype(arp_frame) vmm_be16_to_cpu(((struct arp_header *)(arp_frame))->htype)
/** @brief 获取主机字节序的 ARP 协议类型 */
#define arp_ptype(arp_frame) vmm_be16_to_cpu(((struct arp_header *)(arp_frame))->ptype)
/** @brief 获取 ARP 硬件地址长度（字节） */
#define arp_hlen(arp_frame)  (((struct arp_header *)(arp_frame))->hlen)
/** @brief 获取 ARP 协议地址长度（字节） */
#define arp_plen(arp_frame)  (((struct arp_header *)(arp_frame))->plen)
/** @brief 获取主机字节序的 ARP 操作码 */
#define arp_oper(arp_frame)  vmm_be16_to_cpu(((struct arp_header *)(arp_frame))->oper)
/** @brief 获取 ARP 发送方硬件地址指针 */
#define arp_sha(arp_frame)   (((struct arp_header *)(arp_frame))->sha)
/** @brief 获取 ARP 发送方协议地址指针 */
#define arp_spa(arp_frame)   (((struct arp_header *)(arp_frame))->spa)
/** @brief 获取 ARP 目标硬件地址指针 */
#define arp_tha(arp_frame)   (((struct arp_header *)(arp_frame))->tha)
/** @brief 获取 ARP 目标协议地址指针 */
#define arp_tpa(arp_frame)   (((struct arp_header *)(arp_frame))->tpa)

/** @name IPv4 地址类别与特殊地址判断
 * @{
 */
/** @brief A 类地址（首字节最高位为 0） */
#define IN_CLASSA(a)         ((((uint8_t *)(a))[0] & 0x80) == 0)
/** @brief B 类地址（首字节最高两位为 10） */
#define IN_CLASSB(a)         ((((uint8_t *)(a))[0] & 0xc0) == 0x80)
/** @brief C 类地址（首字节最高三位为 110） */
#define IN_CLASSC(a)         ((((uint8_t *)(a))[0] & 0xe0) == 0xc0)
/** @brief D 类地址（首字节最高四位为 1110） */
#define IN_CLASSD(a)         ((((uint8_t *)(a))[0] & 0xf0) == 0xe0)
/** @brief 多播地址（即 D 类地址） */
#define IN_MULTICAST(a)      IN_CLASSD(a)
/** @brief 实验地址（首字节最高四位为 1111） */
#define IN_EXPERIMENTAL(a)   ((((uint8_t *)(a))[0] & 0xf0) == 0xf0)
/** @brief 无效类别地址（即实验地址） */
#define IN_BADCLASS(a)       IN_EXPERIMENTAL((a))

/** @} */

/**
 * @brief 判断 IPv4 地址是否属于零网络地址
 *
 * 仅检查地址首字节是否为 0，即判断地址是否位于 0.0.0.0/8，
 * 并不检查后三个字节。
 *
 * @param addr 4 字节 IPv4 地址
 * @return 首字节为 0 时返回 true，否则返回 false
 */
static inline bool ipv4_is_zeronet(const uint8_t *addr)
{
    return (*addr == 0x00000000);
}

#ifndef htonl
/** @brief 32 位主机字节序到网络字节序的转换 */
#define htonl vmm_cpu_to_be32
/** @brief 32 位网络字节序到主机字节序的转换（与 htonl 相同） */
#define ntohl htonl
#endif

/**
 * @brief 按 IPv4 有类地址规则生成网络掩码
 *
 * A/B/C 类地址分别写入 255.0.0.0、255.255.0.0、255.255.255.0。
 * 地址属于 0.0.0.0/8 时不会写入 mask，但仍返回 0。
 *
 * @param addr 4 字节 IPv4 地址
 * @param mask 输出的 4 字节网络掩码缓冲区
 * @return 0 表示成功（含 0.0.0.0/8 未写入 mask 的情况）；
 *         -1 表示地址不属于 A/B/C 类（如多播地址）
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int ipv4_class_netmask(const uint8_t *addr, uint8_t *mask)
{
    if (!ipv4_is_zeronet(addr)) {
        if (IN_CLASSA(addr)) {
            mask[0] = 0xff;
            mask[1] = mask[2] = mask[3] = 0;
        } else if (IN_CLASSB(addr)) {
            mask[0] = mask[1] = 0xff;
            mask[2] = mask[3] = 0;
        } else if (IN_CLASSC(addr)) {
            mask[0] = mask[1] = mask[2] = 0xff;
            mask[3]                     = 0;
        } else { /* Something else, probably a multicast. */
            return -1;
        }
    }

    return 0;
}

#endif /* __VMM_PROTOCOL_H_ */
