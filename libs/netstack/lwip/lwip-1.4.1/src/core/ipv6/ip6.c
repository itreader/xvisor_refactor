/**
 * Copyright (c) 2001-2004 Swedish Institute of Computer Science.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 * 3. The name of the author may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
 * SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT
 * OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
 * OF SUCH DAMAGE.
 *
 * This file is part of the lwIP TCP/IP stack.
 *
 * Author: Adam Dunkels <adam@sics.se>
 *
 * @file ip6.c
 * @brief IPv6 层的路由选择、报文转发、输入分发与输出实现。
 */

/* ip.c
 *
 * This is the code for the IP layer for IPv6.
 *
 */

#include "lwip/opt.h"

#include "lwip/def.h"
#include "lwip/icmp.h"
#include "lwip/inet.h"
#include "lwip/ip.h"
#include "lwip/mem.h"
#include "lwip/netif.h"
#include "lwip/tcp_impl.h"
#include "lwip/udp.h"

#include "lwip/stats.h"

#include "arch/perf.h"

/**
 * @brief 初始化 IPv6 层
 *
 * @details 当前 IPv6 实现没有需要初始化的全局状态，函数体为空。
 */

void ip_init(void) {}

/**
 * @brief 为目的地址选择出口网络接口
 *
 * @details 线性遍历网络接口链表，返回第一个“目的地址与其地址按掩码同子网”的接口；
 *          找不到匹配时回退到默认接口 netif_default。
 *
 * @param[in] dest 目的 IPv6 地址
 *
 * @return 匹配的网络接口；无匹配时返回 netif_default，可能为 NULL
 */

struct netif *ip_route(struct ip_addr *dest)
{
    struct netif *netif;

    for (netif = netif_list; netif != NULL; netif = netif->next) {
        if (ip_addr_netcmp(dest, &(netif->ip_addr), &(netif->netmask))) {
            return netif;
        }
    }

    return netif_default;
}

/**
 * @brief 转发一个非本机接收的 IPv6 报文
 *
 * @details 先查路由，失败则直接释放报文；随后把跳数限制减 1，
 *          减为 0 时（且报文本身不是 ICMP）发送 ICMPv6 超时差错并释放报文；
 *          否则更新统计并调用出口接口的 output 回调发送。
 *
 * @param[in] p 待转发的报文，payload 指向 IPv6 首部
 * @param[in,out] iphdr 报文首部，跳数限制在此被就地递减
 */

static void ip_forward(struct pbuf *p, struct ip_hdr *iphdr)
{
    struct netif *netif;

    PERF_START;

    if ((netif = ip_route((struct ip_addr *)&(iphdr->dest))) == NULL) {

        LWIP_DEBUGF(IP_DEBUG, ("ip_input: no forwarding route found for "));
#if IP_DEBUG
        ip_addr_debug_print(IP_DEBUG, ((struct ip_addr *)&(iphdr->dest)));
#endif /* IP_DEBUG */
        LWIP_DEBUGF(IP_DEBUG, ("\n"));
        pbuf_free(p);
        return;
    }

    /* Decrement TTL and send ICMP if ttl == 0. */
    if (--iphdr->hoplim == 0) {
#if LWIP_ICMP

        /* Don't send ICMP messages in response to ICMP messages */
        if (iphdr->nexthdr != IP_PROTO_ICMP) {
            icmp_time_exceeded(p, ICMP_TE_TTL);
        }

#endif /* LWIP_ICMP */
        pbuf_free(p);
        return;
    }

    /* Incremental update of the IP checksum. */
    /*  if (iphdr->chksum >= htons(0xffff - 0x100)) {
      iphdr->chksum += htons(0x100) + 1;
    } else {
      iphdr->chksum += htons(0x100);
      }*/

    LWIP_DEBUGF(IP_DEBUG, ("ip_forward: forwarding packet to "));
#if IP_DEBUG
    ip_addr_debug_print(IP_DEBUG, ((struct ip_addr *)&(iphdr->dest)));
#endif /* IP_DEBUG */
    LWIP_DEBUGF(IP_DEBUG, ("\n"));

    IP_STATS_INC(ip.fw);
    IP_STATS_INC(ip.xmit);

    PERF_STOP("ip_forward");

    netif->output(netif, p, (struct ip_addr *)&(iphdr->dest));
}

/**
 * @brief IPv6 报文输入处理（由网卡驱动调用）
 *
 * @details 校验版本号必须为 6；遍历网络接口判断目的地址是否属于本机，
 *          不属于本机时尝试转发（IP_FORWARD）后释放；属于本机则按首部长度字段
 *          裁剪 pbuf、去掉 IPv6 首部，并按下一首部字段分发到 UDP、TCP 或 ICMPv6；
 *          未知协议返回 ICMPv6 协议不可达并丢弃。
 *
 * @param[in] p 收到的报文，payload 指向 IPv6 首部
 * @param[in] inp 接收报文的网络接口
 */

void ip_input(struct pbuf *p, struct netif *inp)
{
    struct ip_hdr *iphdr;
    struct netif  *netif;

    PERF_START;

#if IP_DEBUG
    ip_debug_print(p);
#endif /* IP_DEBUG */

    IP_STATS_INC(ip.recv);

    /* identify the IP header */
    iphdr = p->payload;

    if (iphdr->v != 6) {
        LWIP_DEBUGF(IP_DEBUG, ("IP packet dropped due to bad version number\n"));
#if IP_DEBUG
        ip_debug_print(p);
#endif /* IP_DEBUG */
        pbuf_free(p);
        IP_STATS_INC(ip.err);
        IP_STATS_INC(ip.drop);
        return;
    }

    /* is this packet for us? */
    for (netif = netif_list; netif != NULL; netif = netif->next) {
#if IP_DEBUG
        LWIP_DEBUGF(IP_DEBUG, ("ip_input: iphdr->dest "));
        ip_addr_debug_print(IP_DEBUG, ((struct ip_addr *)&(iphdr->dest)));
        LWIP_DEBUGF(IP_DEBUG, ("netif->ip_addr "));
        ip_addr_debug_print(IP_DEBUG, ((struct ip_addr *)&(iphdr->dest)));
        LWIP_DEBUGF(IP_DEBUG, ("\n"));
#endif /* IP_DEBUG */

        if (ip_addr_cmp(&(iphdr->dest), &(netif->ip_addr))) {
            break;
        }
    }

    if (netif == NULL) {
        /* packet not for us, route or discard */
#if IP_FORWARD
        ip_forward(p, iphdr);
#endif
        pbuf_free(p);
        return;
    }

    pbuf_realloc(p, IP_HLEN + ntohs(iphdr->len));

    /* send to upper layers */
#if IP_DEBUG
    /*  LWIP_DEBUGF("ip_input: \n");
    ip_debug_print(p);
    LWIP_DEBUGF("ip_input: p->len %"U16_F" p->tot_len %"U16_F"\n", p->len, p->tot_len);*/
#endif /* IP_DEBUG */

    if (pbuf_header(p, -IP_HLEN)) {
        LWIP_ASSERT("Can't move over header in packet", 0);
        return;
    }

    switch (iphdr->nexthdr) {
        case IP_PROTO_UDP:
            udp_input(p, inp);
            break;

        case IP_PROTO_TCP:
            tcp_input(p, inp);
            break;
#if LWIP_ICMP

        case IP_PROTO_ICMP:
            icmp_input(p, inp);
            break;
#endif /* LWIP_ICMP */

        default:
#if LWIP_ICMP
            /* send ICMP destination protocol unreachable */
            icmp_dest_unreach(p, ICMP_DUR_PROTO);
#endif /* LWIP_ICMP */
            pbuf_free(p);
            LWIP_DEBUGF(IP_DEBUG, ("Unsupported transport protocol %" U16_F "\n", iphdr->nexthdr));

            IP_STATS_INC(ip.proterr);
            IP_STATS_INC(ip.drop);
    }

    PERF_STOP("ip_input");
}

/**
 * @brief 在指定网络接口上发送 IPv6 报文
 *
 * @details 在 pbuf 前部预留 IPv6 首部空间；当 dest 不是 IP_HDRINCL 时填写跳数限制、
 *          下一首部、负载长度、目的地址与版本号，源地址为空时使用出口接口地址；
 *          最后调用接口的 output 回调发出。IPv6 首部没有校验和字段。
 *
 * @param[in] p 待发送报文（payload 为上层数据）
 * @param[in] src 源地址，NULL/IP_ADDR_ANY 表示使用出口接口地址
 * @param[in] dest 目的地址；等于 IP_HDRINCL 表示首部已由调用者填好
 * @param[in] ttl 跳数限制
 * @param[in] proto 下一首部（上层协议号）
 * @param[in] netif 发送报文的网络接口
 *
 * @return 首部空间不足返回 ERR_BUF，否则返回接口 output 回调的错误码
 */

err_t ip_output_if(struct pbuf *p, struct ip_addr *src, struct ip_addr *dest, u8_t ttl, u8_t proto, struct netif *netif)
{
    struct ip_hdr *iphdr;

    PERF_START;

    LWIP_DEBUGF(IP_DEBUG, ("len %" U16_F " tot_len %" U16_F "\n", p->len, p->tot_len));

    if (pbuf_header(p, IP_HLEN)) {
        LWIP_DEBUGF(IP_DEBUG, ("ip_output: not enough room for IP header in pbuf\n"));
        IP_STATS_INC(ip.err);

        return ERR_BUF;
    }

    LWIP_DEBUGF(IP_DEBUG, ("len %" U16_F " tot_len %" U16_F "\n", p->len, p->tot_len));

    iphdr = p->payload;

    if (dest != IP_HDRINCL) {
        LWIP_DEBUGF(IP_DEBUG, ("!IP_HDRLINCL\n"));
        iphdr->hoplim  = ttl;
        iphdr->nexthdr = proto;
        iphdr->len     = htons(p->tot_len - IP_HLEN);
        ip_addr_set(&(iphdr->dest), dest);

        iphdr->v = 6;

        if (ip_addr_isany(src)) {
            ip_addr_set(&(iphdr->src), &(netif->ip_addr));
        } else {
            ip_addr_set(&(iphdr->src), src);
        }

    } else {
        dest = &(iphdr->dest);
    }

    IP_STATS_INC(ip.xmit);

    LWIP_DEBUGF(IP_DEBUG, ("ip_output_if: %c%c (len %" U16_F ")\n", netif->name[0], netif->name[1], p->tot_len));
#if IP_DEBUG
    ip_debug_print(p);
#endif /* IP_DEBUG */

    PERF_STOP("ip_output_if");
    return netif->output(netif, p, dest);
}

/**
 * @brief 路由后发送 IPv6 报文
 *
 * @details ip_output_if() 的简化接口：先按目的地址查路由，再在找到的接口上发送。
 *
 * @param[in] p 待发送报文
 * @param[in] src 源地址，可为 NULL
 * @param[in] dest 目的地址
 * @param[in] ttl 跳数限制
 * @param[in] proto 下一首部（上层协议号）
 *
 * @return 无路由返回 ERR_RTE，否则返回 ip_output_if() 的结果
 */

err_t ip_output(struct pbuf *p, struct ip_addr *src, struct ip_addr *dest, u8_t ttl, u8_t proto)
{
    struct netif *netif;

    if ((netif = ip_route(dest)) == NULL) {
        LWIP_DEBUGF(IP_DEBUG, ("ip_output: No route to 0x%" X32_F "\n", dest->addr));
        IP_STATS_INC(ip.rterr);
        return ERR_RTE;
    }

    return ip_output_if(p, src, dest, ttl, proto, netif);
}

#if LWIP_NETIF_HWADDRHINT
/**
 * @brief 带硬件地址提示的 IPv6 报文发送
 *
 * @details 查路由后把 addr_hint 设置到接口上，调用 ip_output_if() 发送，
 *          随后清除提示。
 *
 * @param[in] p 待发送报文
 * @param[in] src 源地址，可为 NULL
 * @param[in] dest 目的地址
 * @param[in] ttl 跳数限制
 * @param[in] tos 服务类型（本实现未使用）
 * @param[in] proto 下一首部（上层协议号）
 * @param[in] addr_hint 硬件地址缓存提示
 *
 * @return 无路由返回 ERR_RTE，否则返回 ip_output_if() 的结果
 *
 * @note 本文件的 ip_output_if() 只有 6 个参数（无 tos），此处却传入 7 个实参，开启 LWIP_NETIF_HWADDRHINT 时将无法编译。属代码现状，本批仅登记不改。
 */

err_t ip_output_hinted(struct pbuf *p, struct ip_addr *src, struct ip_addr *dest, u8_t ttl, u8_t tos, u8_t proto, u8_t *addr_hint)
{
    struct netif *netif;
    err_t         err;

    if ((netif = ip_route(dest)) == NULL) {
        LWIP_DEBUGF(IP_DEBUG, ("ip_output: No route to 0x%" X32_F "\n", dest->addr));
        IP_STATS_INC(ip.rterr);
        return ERR_RTE;
    }

    LWIP_NETIF_HWADDRHINT(netif, addr_hint);
    err = ip_output_if(p, src, dest, ttl, tos, proto, netif);
    LWIP_NETIF_HWADDRHINT(netif, NULL);

    return err;
}
#endif /* LWIP_NETIF_HWADDRHINT*/

#if IP_DEBUG
/**
 * @brief 以十六进制形式打印 IPv6 首部各字段
 *
 * @details 依次输出版本/流量类别/流标签、负载长度/下一首部/跳数限制、
 *          源地址与目的地址，供调试使用。
 *
 * @param[in] p 报文，payload 指向 IPv6 首部
 */

void ip_debug_print(struct pbuf *p)
{
    struct ip_hdr *iphdr = p->payload;

    LWIP_DEBUGF(IP_DEBUG, ("IP header:\n"));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(
        IP_DEBUG, ("|%2" S16_F " |  %" X16_F "%" X16_F "  |      %" X16_F "%" X16_F "           | (v, traffic class, flow label)\n", iphdr->v,
                   iphdr->tclass1, iphdr->tclass2, iphdr->flow1, iphdr->flow2));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(
        IP_DEBUG,
        ("|    %5" U16_F "      | %2" U16_F "  |  %2" U16_F "   | (len, nexthdr, hoplim)\n", ntohs(iphdr->len), iphdr->nexthdr, iphdr->hoplim));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(
        IP_DEBUG, ("|       %4" X32_F "      |       %4" X32_F "     | (src)\n", (ntohl(iphdr->src.addr[0]) >> 16) & 0xffff,
                   ntohl(iphdr->src.addr[0]) & 0xffff));
    LWIP_DEBUGF(
        IP_DEBUG, ("|       %4" X32_F "      |       %4" X32_F "     | (src)\n", (ntohl(iphdr->src.addr[1]) >> 16) & 0xffff,
                   ntohl(iphdr->src.addr[1]) & 0xffff));
    LWIP_DEBUGF(
        IP_DEBUG, ("|       %4" X32_F "      |       %4" X32_F "     | (src)\n", (ntohl(iphdr->src.addr[2]) >> 16) & 0xffff,
                   ntohl(iphdr->src.addr[2]) & 0xffff));
    LWIP_DEBUGF(
        IP_DEBUG, ("|       %4" X32_F "      |       %4" X32_F "     | (src)\n", (ntohl(iphdr->src.addr[3]) >> 16) & 0xffff,
                   ntohl(iphdr->src.addr[3]) & 0xffff));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(
        IP_DEBUG, ("|       %4" X32_F "      |       %4" X32_F "     | (dest)\n", (ntohl(iphdr->dest.addr[0]) >> 16) & 0xffff,
                   ntohl(iphdr->dest.addr[0]) & 0xffff));
    LWIP_DEBUGF(
        IP_DEBUG, ("|       %4" X32_F "      |       %4" X32_F "     | (dest)\n", (ntohl(iphdr->dest.addr[1]) >> 16) & 0xffff,
                   ntohl(iphdr->dest.addr[1]) & 0xffff));
    LWIP_DEBUGF(
        IP_DEBUG, ("|       %4" X32_F "      |       %4" X32_F "     | (dest)\n", (ntohl(iphdr->dest.addr[2]) >> 16) & 0xffff,
                   ntohl(iphdr->dest.addr[2]) & 0xffff));
    LWIP_DEBUGF(
        IP_DEBUG, ("|       %4" X32_F "      |       %4" X32_F "     | (dest)\n", (ntohl(iphdr->dest.addr[3]) >> 16) & 0xffff,
                   ntohl(iphdr->dest.addr[3]) & 0xffff));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
}
#endif /* IP_DEBUG */
