/**
 * @file ip.c
 * @brief IPv4 层实现：处理收发方向的 IP 报文。
 *
 * This is the IPv4 layer implementation for incoming and outgoing IP traffic.
 *
 * @see ip_frag.c
 *
 */

/*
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
 */

#include "lwip/ip.h"
#include "arch/perf.h"
#include "lwip/autoip.h"
#include "lwip/def.h"
#include "lwip/dhcp.h"
#include "lwip/icmp.h"
#include "lwip/igmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip_frag.h"
#include "lwip/mem.h"
#include "lwip/netif.h"
#include "lwip/opt.h"
#include "lwip/raw.h"
#include "lwip/snmp.h"
#include "lwip/stats.h"
#include "lwip/tcp_impl.h"
#include "lwip/udp.h"

#include <libs/stringlib.h>

/** Set this to 0 in the rare case of wanting to call an extra function to
 * generate the IP checksum (in contrast to calculating it on-the-fly). */
#ifndef LWIP_INLINE_IP_CHKSUM
#define LWIP_INLINE_IP_CHKSUM 1
#endif
#if LWIP_INLINE_IP_CHKSUM && CHECKSUM_GEN_IP
#define CHECKSUM_GEN_IP_INLINE 1
#else
#define CHECKSUM_GEN_IP_INLINE 0
#endif

#if LWIP_DHCP || defined(LWIP_IP_ACCEPT_UDP_PORT)
#define IP_ACCEPT_LINK_LAYER_ADDRESSING 1

/** Some defines for DHCP to let link-layer-addressed packets through while the
 * netif is down.
 * To use this in your own application/protocol, define LWIP_IP_ACCEPT_UDP_PORT
 * to return 1 if the port is accepted and 0 if the port is not accepted.
 */
#if LWIP_DHCP && defined(LWIP_IP_ACCEPT_UDP_PORT)
/* accept DHCP client port and custom port */
#define IP_ACCEPT_LINK_LAYER_ADDRESSED_PORT(port) (((port) == PP_NTOHS(DHCP_CLIENT_PORT)) || (LWIP_IP_ACCEPT_UDP_PORT(port)))
#elif defined(LWIP_IP_ACCEPT_UDP_PORT) /* LWIP_DHCP && defined(LWIP_IP_ACCEPT_UDP_PORT) */
/* accept custom port only */
#define IP_ACCEPT_LINK_LAYER_ADDRESSED_PORT(port) (LWIP_IP_ACCEPT_UDP_PORT(port))
#else                                  /* LWIP_DHCP && defined(LWIP_IP_ACCEPT_UDP_PORT) */
/* accept DHCP client port only */
#define IP_ACCEPT_LINK_LAYER_ADDRESSED_PORT(port) ((port) == PP_NTOHS(DHCP_CLIENT_PORT))
#endif                                 /* LWIP_DHCP && defined(LWIP_IP_ACCEPT_UDP_PORT) */

#else                                  /* LWIP_DHCP */
#define IP_ACCEPT_LINK_LAYER_ADDRESSING 0
#endif                                 /* LWIP_DHCP */

/**
 * The interface that provided the packet for the current callback
 * invocation.
 */
struct netif *current_netif;

/**
 * Header of the input packet currently being processed.
 */
const struct ip_hdr *current_header;
/** Source IP address of current_header */
ip_addr_t            current_iphdr_src;
/** Destination IP address of current_header */
ip_addr_t            current_iphdr_dest;

/** The IP header ID of the next outgoing IP packet */
static u16_t ip_id;

/**
 * @brief 为给定目的地址查找合适的输出网络接口。
 *
 * @details 若定义了 LWIP_HOOK_IP4_ROUTE，先交给钩子决定；否则线性遍历
 *          netif_list，对每个已启动的接口比较目的地址与接口地址在接口掩码下
 *          是否相同，相同即返回该接口（用于直接投递或转发）。遍历完仍无匹配时，
 *          若默认接口存在且已启动则返回默认接口，否则累加 rterr 与
 *          ipoutnoroutes 统计并返回 NULL。
 *
 * @param[in] dest 要查找路由的目的 IP 地址
 *
 * @return 到达 dest 应使用的 netif；无路由时返回 NULL
 */
struct netif *ip_route(ip_addr_t *dest)
{
    struct netif *netif;

#ifdef LWIP_HOOK_IP4_ROUTE
    netif = LWIP_HOOK_IP4_ROUTE(dest);

    if (netif != NULL) {
        return netif;
    }

#endif

    /* iterate through netifs */
    for (netif = netif_list; netif != NULL; netif = netif->next) {
        /* network mask matches? */
        if (netif_is_up(netif)) {
            if (ip_addr_netcmp(dest, &(netif->ip_addr), &(netif->netmask))) {
                /* return netif on which to forward IP packet */
                return netif;
            }
        }
    }

    if ((netif_default == NULL) || (!netif_is_up(netif_default))) {
        LWIP_DEBUGF(
            IP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("ip_route: No route to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", ip4_addr1_16(dest),
                                                ip4_addr2_16(dest), ip4_addr3_16(dest), ip4_addr4_16(dest)));
        IP_STATS_INC(ip.rterr);
        snmp_inc_ipoutnoroutes();
        return NULL;
    }

    /* no matching netif found, use default netif */
    return netif_default;
}

#if IP_FORWARD
/**
 * @brief 判断当前收到的报文是否允许转发。
 *
 * @details 依次排除：链路层广播、目的地址不是 IP 组播的链路层组播、
 *          IP_EXPERIMENTAL 实验地址，以及掩码后为 0 或 127/8 的 A 类回环地址。
 *
 * @param[in] p 待转发的报文（使用全局 current_iphdr_dest 作为目的地址）
 *
 * @return 允许转发返回 1，应丢弃返回 0
 */
static int ip_canforward(struct pbuf *p)
{
    u32_t addr = ip4_addr_get_u32(ip_current_dest_addr());

    if (p->flags & PBUF_FLAG_LLBCAST) {
        /* don't route link-layer broadcasts */
        return 0;
    }

    if ((p->flags & PBUF_FLAG_LLMCAST) && !IP_MULTICAST(addr)) {
        /* don't route link-layer multicasts unless the destination address is an IP
           multicast address */
        return 0;
    }

    if (IP_EXPERIMENTAL(addr)) {
        return 0;
    }

    if (IP_CLASSA(addr)) {
        u32_t net = addr & IP_CLASSA_NET;

        if ((net == 0) || (net == (IP_LOOPBACKNET << IP_CLASSA_NSHIFT))) {
            /* don't route loopback packets */
            return 0;
        }
    }

    return 1;
}

/**
 * @brief 转发一个目的地址不是本机的 IP 报文。
 *
 * @details 先调用 ip_canforward() 与链路本地地址检查决定是否可转发；再通过
 *          ip_route() 找到出接口，默认不允许从收到报文的同一接口再发回。随后
 *          把 TTL 减 1 并增量修正首部校验和；TTL 减到 0 时（对非 ICMP 报文）
 *          回复 ICMP 超时报文并返回。报文超过出接口 MTU 时，未置 DF 位则调用
 *          ip_frag() 分片，置了 DF 位则回复“需要分片”的 ICMP 不可达；否则直接
 *          调用出接口的 output 发送。无法转发时累加 ipoutnoroutes 统计。
 *
 * @param[in] p     待转发的报文（payload 指向 IP 首部）
 * @param[in] iphdr 输入报文的 IP 首部
 * @param[in] inp   收到该报文的网络接口
 */
static void ip_forward(struct pbuf *p, struct ip_hdr *iphdr, struct netif *inp)
{
    struct netif *netif;

    PERF_START;

    if (!ip_canforward(p)) {
        goto return_noroute;
    }

    /* RFC3927 2.7: do not forward link-local addresses */
    if (ip_addr_islinklocal(&current_iphdr_dest)) {
        LWIP_DEBUGF(
            IP_DEBUG, ("ip_forward: not forwarding LLA %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", ip4_addr1_16(&current_iphdr_dest),
                       ip4_addr2_16(&current_iphdr_dest), ip4_addr3_16(&current_iphdr_dest), ip4_addr4_16(&current_iphdr_dest)));
        goto return_noroute;
    }

    /* Find network interface where to forward this IP packet to. */
    netif = ip_route(&current_iphdr_dest);

    if (netif == NULL) {
        LWIP_DEBUGF(
            IP_DEBUG, ("ip_forward: no forwarding route for %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F " found\n", ip4_addr1_16(&current_iphdr_dest),
                       ip4_addr2_16(&current_iphdr_dest), ip4_addr3_16(&current_iphdr_dest), ip4_addr4_16(&current_iphdr_dest)));
        /* @todo: send ICMP_DUR_NET? */
        goto return_noroute;
    }

#if !IP_FORWARD_ALLOW_TX_ON_RX_NETIF

    /* Do not forward packets onto the same network interface on which
     * they arrived. */
    if (netif == inp) {
        LWIP_DEBUGF(IP_DEBUG, ("ip_forward: not bouncing packets back on incoming interface.\n"));
        goto return_noroute;
    }

#endif /* IP_FORWARD_ALLOW_TX_ON_RX_NETIF */

    /* decrement TTL */
    IPH_TTL_SET(iphdr, IPH_TTL(iphdr) - 1);

    /* send ICMP if TTL == 0 */
    if (IPH_TTL(iphdr) == 0) {
        snmp_inc_ipinhdrerrors();
#if LWIP_ICMP

        /* Don't send ICMP messages in response to ICMP messages */
        if (IPH_PROTO(iphdr) != IP_PROTO_ICMP) {
            icmp_time_exceeded(p, ICMP_TE_TTL);
        }

#endif /* LWIP_ICMP */
        return;
    }

    /* Incrementally update the IP checksum. */
    if (IPH_CHKSUM(iphdr) >= PP_HTONS(0xffffU - 0x100)) {
        IPH_CHKSUM_SET(iphdr, IPH_CHKSUM(iphdr) + PP_HTONS(0x100) + 1);
    } else {
        IPH_CHKSUM_SET(iphdr, IPH_CHKSUM(iphdr) + PP_HTONS(0x100));
    }

    LWIP_DEBUGF(
        IP_DEBUG, ("ip_forward: forwarding packet to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", ip4_addr1_16(&current_iphdr_dest),
                   ip4_addr2_16(&current_iphdr_dest), ip4_addr3_16(&current_iphdr_dest), ip4_addr4_16(&current_iphdr_dest)));

    IP_STATS_INC(ip.fw);
    IP_STATS_INC(ip.xmit);
    snmp_inc_ipforwdatagrams();

    PERF_STOP("ip_forward");

    /* don't fragment if interface has mtu set to 0 [loopif] */
    if (netif->mtu && (p->tot_len > netif->mtu)) {
        if ((IPH_OFFSET(iphdr) & PP_NTOHS(IP_DF)) == 0) {
#if IP_FRAG
            ip_frag(p, netif, ip_current_dest_addr());
#else  /* IP_FRAG */
            /* @todo: send ICMP Destination Unreacheable code 13 "Communication administratively prohibited"? */
#endif /* IP_FRAG */
        } else {
            /* send ICMP Destination Unreacheable code 4: "Fragmentation Needed and DF Set" */
            icmp_dest_unreach(p, ICMP_DUR_FRAG);
        }

        return;
    }

    /* transmit pbuf on chosen interface */
    netif->output(netif, p, &current_iphdr_dest);
    return;
return_noroute:
    snmp_inc_ipoutnoroutes();
}
#endif /* IP_FORWARD */

/**
 * @brief 处理从网络接口收到的 IPv4 报文。
 *
 * @details 依次完成：校验版本号；取首部长度与总长度并检查是否越出 pbuf；校验
 *          首部校验和；按总长度裁剪 pbuf；把源/目的地址复制到对齐的全局变量。
 *          然后判断报文是否发往本机（组播需通过 IGMP 组成员检查；单播则遍历
 *          接口比较本机地址、广播地址与 AutoIP 链路本地地址）；DHCP 等链路层
 *          寻址的 UDP 报文即使在接口未配置地址时也放行。源地址为广播/组播的
 *          报文被丢弃。目的不是本机的报文尝试 ip_forward() 转发，否则丢弃。
 *          分片报文交给 ip_reass() 重组；最后按协议号分发给 raw/UDP/TCP/ICMP/
 *          IGMP，未知协议回复“协议不可达”并丢弃。处理结束清空 current_netif、
 *          current_header 及缓存的源/目的地址。
 *
 * @param[in] p   收到的 IP 报文（payload 指向 IP 首部）
 * @param[in] inp 收到该报文的网络接口
 *
 * @return 处理完成返回 ERR_OK；出错丢弃的报文同样返回 ERR_OK
 */
err_t ip_input(struct pbuf *p, struct netif *inp)
{
    struct ip_hdr *iphdr;
    struct netif  *netif;
    u16_t          iphdr_hlen;
    u16_t          iphdr_len;
#if IP_ACCEPT_LINK_LAYER_ADDRESSING
    int check_ip_src = 1;
#endif /* IP_ACCEPT_LINK_LAYER_ADDRESSING */

    IP_STATS_INC(ip.recv);
    snmp_inc_ipinreceives();

    /* identify the IP header */
    iphdr = (struct ip_hdr *)p->payload;

    if (IPH_V(iphdr) != 4) {
        LWIP_DEBUGF(IP_DEBUG | LWIP_DBG_LEVEL_WARNING, ("IP packet dropped due to bad version number %" U16_F "\n", IPH_V(iphdr)));
        ip_debug_print(p);
        pbuf_free(p);
        IP_STATS_INC(ip.err);
        IP_STATS_INC(ip.drop);
        snmp_inc_ipinhdrerrors();
        return ERR_OK;
    }

#ifdef LWIP_HOOK_IP4_INPUT

    if (LWIP_HOOK_IP4_INPUT(p, inp)) {
        /* the packet has been eaten */
        return ERR_OK;
    }

#endif

    /* obtain IP header length in number of 32-bit words */
    iphdr_hlen = IPH_HL(iphdr);
    /* calculate IP header length in bytes */
    iphdr_hlen *= 4;
    /* obtain ip length in bytes */
    iphdr_len = ntohs(IPH_LEN(iphdr));

    /* header length exceeds first pbuf length, or ip length exceeds total pbuf length? */
    if ((iphdr_hlen > p->len) || (iphdr_len > p->tot_len)) {
        if (iphdr_hlen > p->len) {
            LWIP_DEBUGF(
                IP_DEBUG | LWIP_DBG_LEVEL_SERIOUS,
                ("IP header (len %" U16_F ") does not fit in first pbuf (len %" U16_F "), IP packet dropped.\n", iphdr_hlen, p->len));
        }

        if (iphdr_len > p->tot_len) {
            LWIP_DEBUGF(
                IP_DEBUG | LWIP_DBG_LEVEL_SERIOUS,
                ("IP (len %" U16_F ") is longer than pbuf (len %" U16_F "), IP packet dropped.\n", iphdr_len, p->tot_len));
        }

        /* free (drop) packet pbufs */
        pbuf_free(p);
        IP_STATS_INC(ip.lenerr);
        IP_STATS_INC(ip.drop);
        snmp_inc_ipindiscards();
        return ERR_OK;
    }

    /* verify checksum */
#if CHECKSUM_CHECK_IP

    if (inet_chksum(iphdr, iphdr_hlen) != 0) {

        LWIP_DEBUGF(IP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("Checksum (0x%" X16_F ") failed, IP packet dropped.\n", inet_chksum(iphdr, iphdr_hlen)));
        ip_debug_print(p);
        pbuf_free(p);
        IP_STATS_INC(ip.chkerr);
        IP_STATS_INC(ip.drop);
        snmp_inc_ipinhdrerrors();
        return ERR_OK;
    }

#endif

    /* Trim pbuf. This should have been done at the netif layer,
     * but we'll do it anyway just to be sure that its done. */
    pbuf_realloc(p, iphdr_len);

    /* copy IP addresses to aligned ip_addr_t */
    ip_addr_copy(current_iphdr_dest, iphdr->dest);
    ip_addr_copy(current_iphdr_src, iphdr->src);

    /* match packet against an interface, i.e. is this packet for us? */
#if LWIP_IGMP

    if (ip_addr_ismulticast(&current_iphdr_dest)) {
        if ((inp->flags & NETIF_FLAG_IGMP) && (igmp_lookfor_group(inp, &current_iphdr_dest))) {
            netif = inp;
        } else {
            netif = NULL;
        }
    } else
#endif /* LWIP_IGMP */
    {
        /* start trying with inp. if that's not acceptable, start walking the
           list of configured netifs.
           'first' is used as a boolean to mark whether we started walking the list */
        int first = 1;
        netif     = inp;

        do {
            LWIP_DEBUGF(
                IP_DEBUG, ("ip_input: iphdr->dest 0x%" X32_F " netif->ip_addr 0x%" X32_F " (0x%" X32_F ", 0x%" X32_F ", 0x%" X32_F ")\n",
                           ip4_addr_get_u32(&iphdr->dest), ip4_addr_get_u32(&netif->ip_addr),
                           ip4_addr_get_u32(&iphdr->dest) & ip4_addr_get_u32(&netif->netmask),
                           ip4_addr_get_u32(&netif->ip_addr) & ip4_addr_get_u32(&netif->netmask),
                           ip4_addr_get_u32(&iphdr->dest) & ~ip4_addr_get_u32(&netif->netmask)));

            /* interface is up and configured? */
            if ((netif_is_up(netif)) && (!ip_addr_isany(&(netif->ip_addr)))) {
                /* unicast to this interface address? */
                if (ip_addr_cmp(&current_iphdr_dest, &(netif->ip_addr)) ||
                    /* or broadcast on this interface network address? */
                    ip_addr_isbroadcast(&current_iphdr_dest, netif)) {
                    LWIP_DEBUGF(IP_DEBUG, ("ip_input: packet accepted on interface %c%c\n", netif->name[0], netif->name[1]));
                    /* break out of for loop */
                    break;
                }

#if LWIP_AUTOIP

                /* connections to link-local addresses must persist after changing
                   the netif's address (RFC3927 ch. 1.9) */
                if ((netif->autoip != NULL) && ip_addr_cmp(&current_iphdr_dest, &(netif->autoip->llipaddr))) {
                    LWIP_DEBUGF(IP_DEBUG, ("ip_input: LLA packet accepted on interface %c%c\n", netif->name[0], netif->name[1]));
                    /* break out of for loop */
                    break;
                }

#endif /* LWIP_AUTOIP */
            }

            if (first) {
                first = 0;
                netif = netif_list;
            } else {
                netif = netif->next;
            }

            if (netif == inp) {
                netif = netif->next;
            }
        } while (netif != NULL);
    }

#if IP_ACCEPT_LINK_LAYER_ADDRESSING

    /* Pass DHCP messages regardless of destination address. DHCP traffic is addressed
     * using link layer addressing (such as Ethernet MAC) so we must not filter on IP.
     * According to RFC 1542 section 3.1.1, referred by RFC 2131).
     *
     * If you want to accept private broadcast communication while a netif is down,
     * define LWIP_IP_ACCEPT_UDP_PORT(dst_port), e.g.:
     *
     * #define LWIP_IP_ACCEPT_UDP_PORT(dst_port) ((dst_port) == PP_NTOHS(12345))
     */
    if (netif == NULL) {
        /* remote port is DHCP server? */
        if (IPH_PROTO(iphdr) == IP_PROTO_UDP) {
            struct udp_hdr *udphdr = (struct udp_hdr *)((u8_t *)iphdr + iphdr_hlen);
            LWIP_DEBUGF(IP_DEBUG | LWIP_DBG_TRACE, ("ip_input: UDP packet to DHCP client port %" U16_F "\n", ntohs(udphdr->dest)));

            if (IP_ACCEPT_LINK_LAYER_ADDRESSED_PORT(udphdr->dest)) {
                LWIP_DEBUGF(IP_DEBUG | LWIP_DBG_TRACE, ("ip_input: DHCP packet accepted.\n"));
                netif        = inp;
                check_ip_src = 0;
            }
        }
    }

#endif /* IP_ACCEPT_LINK_LAYER_ADDRESSING */

    /* broadcast or multicast packet source address? Compliant with RFC 1122: 3.2.1.3 */
#if IP_ACCEPT_LINK_LAYER_ADDRESSING

    /* DHCP servers need 0.0.0.0 to be allowed as source address (RFC 1.1.2.2: 3.2.1.3/a) */
    if (check_ip_src && !ip_addr_isany(&current_iphdr_src))
#endif /* IP_ACCEPT_LINK_LAYER_ADDRESSING */
    {
        if ((ip_addr_isbroadcast(&current_iphdr_src, inp)) || (ip_addr_ismulticast(&current_iphdr_src))) {
            /* packet source is not valid */
            LWIP_DEBUGF(IP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_WARNING, ("ip_input: packet source is not valid.\n"));
            /* free (drop) packet pbufs */
            pbuf_free(p);
            IP_STATS_INC(ip.drop);
            snmp_inc_ipinaddrerrors();
            snmp_inc_ipindiscards();
            return ERR_OK;
        }
    }

    /* packet not for us? */
    if (netif == NULL) {
        /* packet not for us, route or discard */
        LWIP_DEBUGF(IP_DEBUG | LWIP_DBG_TRACE, ("ip_input: packet not for us.\n"));
#if IP_FORWARD

        /* non-broadcast packet? */
        if (!ip_addr_isbroadcast(&current_iphdr_dest, inp)) {
            /* try to forward IP packet on (other) interfaces */
            ip_forward(p, iphdr, inp);
        } else
#endif /* IP_FORWARD */
        {
            snmp_inc_ipinaddrerrors();
            snmp_inc_ipindiscards();
        }

        pbuf_free(p);
        return ERR_OK;
    }

    /* packet consists of multiple fragments? */
    if ((IPH_OFFSET(iphdr) & PP_HTONS(IP_OFFMASK | IP_MF)) != 0) {
#if IP_REASSEMBLY /* packet fragment reassembly code present? */
        LWIP_DEBUGF(
            IP_DEBUG,
            ("IP packet is a fragment (id=0x%04" X16_F " tot_len=%" U16_F " len=%" U16_F " MF=%" U16_F " offset=%" U16_F "), calling ip_reass()\n",
             ntohs(IPH_ID(iphdr)), p->tot_len, ntohs(IPH_LEN(iphdr)), !!(IPH_OFFSET(iphdr) & PP_HTONS(IP_MF)),
             (ntohs(IPH_OFFSET(iphdr)) & IP_OFFMASK) * 8));
        /* reassemble the packet*/
        p = ip_reass(p);

        /* packet not fully reassembled yet? */
        if (p == NULL) {
            return ERR_OK;
        }

        iphdr = (struct ip_hdr *)p->payload;
#else                       /* IP_REASSEMBLY == 0, no packet fragment reassembly code present */
        pbuf_free(p);
        LWIP_DEBUGF(
            IP_DEBUG | LWIP_DBG_LEVEL_SERIOUS,
            ("IP packet dropped since it was fragmented (0x%" X16_F ") (while IP_REASSEMBLY == 0).\n", ntohs(IPH_OFFSET(iphdr))));
        IP_STATS_INC(ip.opterr);
        IP_STATS_INC(ip.drop);
        /* unsupported protocol feature */
        snmp_inc_ipinunknownprotos();
        return ERR_OK;
#endif                      /* IP_REASSEMBLY */
    }

#if IP_OPTIONS_ALLOWED == 0 /* no support for IP options in the IP header? */

#if LWIP_IGMP

    /* there is an extra "router alert" option in IGMP messages which we allow for but do not police */
    if ((iphdr_hlen > IP_HLEN) && (IPH_PROTO(iphdr) != IP_PROTO_IGMP)) {
#else

    if (iphdr_hlen > IP_HLEN) {
#endif /* LWIP_IGMP */
        LWIP_DEBUGF(IP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("IP packet dropped since there were IP options (while IP_OPTIONS_ALLOWED == 0).\n"));
        pbuf_free(p);
        IP_STATS_INC(ip.opterr);
        IP_STATS_INC(ip.drop);
        /* unsupported protocol feature */
        snmp_inc_ipinunknownprotos();
        return ERR_OK;
    }

#endif /* IP_OPTIONS_ALLOWED == 0 */

    /* send to upper layers */
    LWIP_DEBUGF(IP_DEBUG, ("ip_input: \n"));
    ip_debug_print(p);
    LWIP_DEBUGF(IP_DEBUG, ("ip_input: p->len %" U16_F " p->tot_len %" U16_F "\n", p->len, p->tot_len));

    current_netif  = inp;
    current_header = iphdr;

#if LWIP_RAW

    /* raw input did not eat the packet? */
    if (raw_input(p, inp) == 0)
#endif /* LWIP_RAW */
    {
        switch (IPH_PROTO(iphdr)) {
#if LWIP_UDP

            case IP_PROTO_UDP:
#if LWIP_UDPLITE
            case IP_PROTO_UDPLITE:
#endif /* LWIP_UDPLITE */
                snmp_inc_ipindelivers();
                udp_input(p, inp);
                break;
#endif /* LWIP_UDP */
#if LWIP_TCP

            case IP_PROTO_TCP:
                snmp_inc_ipindelivers();
                tcp_input(p, inp);
                break;
#endif /* LWIP_TCP */
#if LWIP_ICMP

            case IP_PROTO_ICMP:
                snmp_inc_ipindelivers();
                icmp_input(p, inp);
                break;
#endif /* LWIP_ICMP */
#if LWIP_IGMP

            case IP_PROTO_IGMP:
                igmp_input(p, inp, &current_iphdr_dest);
                break;
#endif /* LWIP_IGMP */

            default:
#if LWIP_ICMP

                /* send ICMP destination protocol unreachable unless is was a broadcast */
                if (!ip_addr_isbroadcast(&current_iphdr_dest, inp) && !ip_addr_ismulticast(&current_iphdr_dest)) {
                    p->payload = iphdr;
                    icmp_dest_unreach(p, ICMP_DUR_PROTO);
                }

#endif /* LWIP_ICMP */
                pbuf_free(p);

                LWIP_DEBUGF(IP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("Unsupported transport protocol %" U16_F "\n", IPH_PROTO(iphdr)));

                IP_STATS_INC(ip.proterr);
                IP_STATS_INC(ip.drop);
                snmp_inc_ipinunknownprotos();
        }
    }

    current_netif  = NULL;
    current_header = NULL;
    ip_addr_set_any(&current_iphdr_src);
    ip_addr_set_any(&current_iphdr_dest);

    return ERR_OK;
}

/**
 * @brief 在指定网络接口上构造 IP 首部并发送报文。
 *
 * @details 未定义 IP_OPTIONS_SEND 时本函数包含完整实现：给 pbuf 预留 IP 首部
 *          空间，填写版本、首部长度、TOS、总长度、标识（全局 ip_id 递增）、
 *          偏移 0、TTL、协议与目的地址；源地址为任意地址时使用出接口地址。
 *          校验和可选地在线累加计算或调用 inet_chksum()。若目的地址是本机则
 *          走回环；开启 IP_FRAG 且报文超过接口 MTU 时先分片，否则调用
 *          netif->output() 发送。定义了 IP_OPTIONS_SEND 时本函数仅把请求转交给
 *          ip_output_if_opt()（不带 IP 选项）。
 *
 * @param[in] p     待发送报文（dest 为 IP_HDRINCL 时已含 IP 首部）
 * @param[in] src   源地址，IP_ADDR_ANY 表示使用出接口地址
 * @param[in] dest  目的地址，IP_HDRINCL 表示报文已自带 IP 首部
 * @param[in] ttl   写入首部的 TTL
 * @param[in] tos   写入首部的 TOS
 * @param[in] proto 写入首部的协议号
 * @param[in] netif 发送所用的网络接口
 *
 * @return 成功返回 ERR_OK；pbuf 头部空间不足返回 ERR_BUF；其余错误码来自
 *         netif->output() 或 ip_frag()
 */
err_t ip_output_if(struct pbuf *p, ip_addr_t *src, ip_addr_t *dest, u8_t ttl, u8_t tos, u8_t proto, struct netif *netif)
{
#if IP_OPTIONS_SEND
    return ip_output_if_opt(p, src, dest, ttl, tos, proto, netif, NULL, 0);
}

/**
 * @brief 同 ip_output_if()，但允许在 IP 首部中携带选项。
 *
 * @details 先把选项长度按 4 字节向上取整并为选项及 IP 首部预留 pbuf 空间，
 *          复制选项内容、用 0 填充对齐字节（在线校验和模式下同时累加选项
 *          校验和），再填写各首部字段。若目的地址是本机则走回环；若报文超过
 *          接口 MTU 则调用 ip_frag() 分片；否则调用 netif->output() 发送。
 *
 * @param[in] p          待发送报文
 * @param[in] src        源地址，IP_ADDR_ANY 表示使用出接口地址
 * @param[in] dest       目的地址，IP_HDRINCL 表示报文已自带 IP 首部
 * @param[in] ttl        写入首部的 TTL
 * @param[in] tos        写入首部的 TOS
 * @param[in] proto      写入首部的协议号
 * @param[in] netif      发送所用的网络接口
 * @param[in] ip_options 要复制的 IP 选项内容，可为 NULL
 * @param[in] optlen     IP 选项的字节数，0 表示无选项
 *
 * @return 成功返回 ERR_OK；pbuf 空间不足返回 ERR_BUF；其余错误码来自
 *         netif->output() 或 ip_frag()
 */
err_t ip_output_if_opt(
    struct pbuf *p, ip_addr_t *src, ip_addr_t *dest, u8_t ttl, u8_t tos, u8_t proto, struct netif *netif, void *ip_options, u16_t optlen)
{
#endif /* IP_OPTIONS_SEND */
    struct ip_hdr *iphdr;
    ip_addr_t      dest_addr;
#if CHECKSUM_GEN_IP_INLINE
    u32_t chk_sum = 0;
#endif /* CHECKSUM_GEN_IP_INLINE */

    /* pbufs passed to IP must have a ref-count of 1 as their payload pointer
       gets altered as the packet is passed down the stack */
    LWIP_ASSERT("p->ref == 1", p->ref == 1);

    snmp_inc_ipoutrequests();

    /* Should the IP header be generated or is it already included in p? */
    if (dest != IP_HDRINCL) {
        u16_t ip_hlen = IP_HLEN;
#if IP_OPTIONS_SEND
        u16_t optlen_aligned = 0;

        if (optlen != 0) {
#if CHECKSUM_GEN_IP_INLINE
            int i;
#endif /* CHECKSUM_GEN_IP_INLINE */
            /* round up to a multiple of 4 */
            optlen_aligned = ((optlen + 3) & ~3);
            ip_hlen += optlen_aligned;

            /* First write in the IP options */
            if (pbuf_header(p, optlen_aligned)) {
                LWIP_DEBUGF(IP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("ip_output_if_opt: not enough room for IP options in pbuf\n"));
                IP_STATS_INC(ip.err);
                snmp_inc_ipoutdiscards();
                return ERR_BUF;
            }

            MEMCPY(p->payload, ip_options, optlen);

            if (optlen < optlen_aligned) {
                /* zero the remaining bytes */
                memset(((char *)p->payload) + optlen, 0, optlen_aligned - optlen);
            }

#if CHECKSUM_GEN_IP_INLINE

            for (i = 0; i < optlen_aligned / 2; i++) {
                chk_sum += ((u16_t *)p->payload)[i];
            }

#endif /* CHECKSUM_GEN_IP_INLINE */
        }

#endif /* IP_OPTIONS_SEND */

        /* generate IP header */
        if (pbuf_header(p, IP_HLEN)) {
            LWIP_DEBUGF(IP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("ip_output: not enough room for IP header in pbuf\n"));

            IP_STATS_INC(ip.err);
            snmp_inc_ipoutdiscards();
            return ERR_BUF;
        }

        iphdr = (struct ip_hdr *)p->payload;
        LWIP_ASSERT("check that first pbuf can hold struct ip_hdr", (p->len >= sizeof(struct ip_hdr)));

        IPH_TTL_SET(iphdr, ttl);
        IPH_PROTO_SET(iphdr, proto);
#if CHECKSUM_GEN_IP_INLINE
        chk_sum += LWIP_MAKE_U16(proto, ttl);
#endif /* CHECKSUM_GEN_IP_INLINE */

        /* dest cannot be NULL here */
        ip_addr_copy(iphdr->dest, *dest);
#if CHECKSUM_GEN_IP_INLINE
        chk_sum += ip4_addr_get_u32(&iphdr->dest) & 0xFFFF;
        chk_sum += ip4_addr_get_u32(&iphdr->dest) >> 16;
#endif /* CHECKSUM_GEN_IP_INLINE */

        IPH_VHL_SET(iphdr, 4, ip_hlen / 4);
        IPH_TOS_SET(iphdr, tos);
#if CHECKSUM_GEN_IP_INLINE
        chk_sum += LWIP_MAKE_U16(tos, iphdr->_v_hl);
#endif /* CHECKSUM_GEN_IP_INLINE */
        IPH_LEN_SET(iphdr, htons(p->tot_len));
#if CHECKSUM_GEN_IP_INLINE
        chk_sum += iphdr->_len;
#endif /* CHECKSUM_GEN_IP_INLINE */
        IPH_OFFSET_SET(iphdr, 0);
        IPH_ID_SET(iphdr, htons(ip_id));
#if CHECKSUM_GEN_IP_INLINE
        chk_sum += iphdr->_id;
#endif /* CHECKSUM_GEN_IP_INLINE */
        ++ip_id;

        if (ip_addr_isany(src)) {
            ip_addr_copy(iphdr->src, netif->ip_addr);
        } else {
            /* src cannot be NULL here */
            ip_addr_copy(iphdr->src, *src);
        }

#if CHECKSUM_GEN_IP_INLINE
        chk_sum += ip4_addr_get_u32(&iphdr->src) & 0xFFFF;
        chk_sum += ip4_addr_get_u32(&iphdr->src) >> 16;
        chk_sum        = (chk_sum >> 16) + (chk_sum & 0xFFFF);
        chk_sum        = (chk_sum >> 16) + chk_sum;
        chk_sum        = ~chk_sum;
        iphdr->_chksum = chk_sum; /* network order */
#else                             /* CHECKSUM_GEN_IP_INLINE */
        IPH_CHKSUM_SET(iphdr, 0);
#if CHECKSUM_GEN_IP
        IPH_CHKSUM_SET(iphdr, inet_chksum(iphdr, ip_hlen));
#endif
#endif                            /* CHECKSUM_GEN_IP_INLINE */
    } else {
        /* IP header already included in p */
        iphdr = (struct ip_hdr *)p->payload;
        ip_addr_copy(dest_addr, iphdr->dest);
        dest = &dest_addr;
    }

    IP_STATS_INC(ip.xmit);

    LWIP_DEBUGF(IP_DEBUG, ("ip_output_if: %c%c%" U16_F "\n", netif->name[0], netif->name[1], netif->num));
    ip_debug_print(p);

#if ENABLE_LOOPBACK

    if (ip_addr_cmp(dest, &netif->ip_addr)) {
        /* Packet to self, enqueue it for loopback */
        LWIP_DEBUGF(IP_DEBUG, ("netif_loop_output()"));
        return netif_loop_output(netif, p, dest);
    }

#if LWIP_IGMP

    if ((p->flags & PBUF_FLAG_MCASTLOOP) != 0) {
        netif_loop_output(netif, p, dest);
    }

#endif /* LWIP_IGMP */
#endif /* ENABLE_LOOPBACK */
#if IP_FRAG

    /* don't fragment if interface has mtu set to 0 [loopif] */
    if (netif->mtu && (p->tot_len > netif->mtu)) {
        return ip_frag(p, netif, dest);
    }

#endif /* IP_FRAG */

    LWIP_DEBUGF(IP_DEBUG, ("netif->output()"));
    return netif->output(netif, p, dest);
}

/**
 * @brief 为报文查找路由并在对应接口上发送。
 *
 * @details 先经 ip_route() 选出出接口；找不到路由时累加 rterr 统计并返回
 *          ERR_RTE，否则调用 ip_output_if() 完成首部构造与发送。
 *
 * @param[in] p     待发送报文
 * @param[in] src   源地址，IP_ADDR_ANY 表示使用出接口地址
 * @param[in] dest  目的地址
 * @param[in] ttl   写入首部的 TTL
 * @param[in] tos   写入首部的 TOS
 * @param[in] proto 写入首部的协议号
 *
 * @return 找不到路由返回 ERR_RTE；其余返回值见 ip_output_if()
 */
err_t ip_output(struct pbuf *p, ip_addr_t *src, ip_addr_t *dest, u8_t ttl, u8_t tos, u8_t proto)
{
    struct netif *netif;

    /* pbufs passed to IP must have a ref-count of 1 as their payload pointer
       gets altered as the packet is passed down the stack */
    LWIP_ASSERT("p->ref == 1", p->ref == 1);

    if ((netif = ip_route(dest)) == NULL) {
        LWIP_DEBUGF(
            IP_DEBUG, ("ip_output: No route to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", ip4_addr1_16(dest), ip4_addr2_16(dest),
                       ip4_addr3_16(dest), ip4_addr4_16(dest)));
        IP_STATS_INC(ip.rterr);
        return ERR_RTE;
    }

    return ip_output_if(p, src, dest, ttl, tos, proto, netif);
}

#if LWIP_NETIF_HWADDRHINT
/**
 * @brief 带地址提示的 ip_output()：发送前设置接口的 addr_hint。
 *
 * @details 先用 ip_route() 选路，失败时累加 rterr 统计并返回 ERR_RTE；成功后
 *          通过 NETIF_SET_HWADDRHINT() 把 addr_hint 暂存到接口，调用
 *          ip_output_if() 发送，随后把提示清空。
 *
 * @param[in] p         待发送报文
 * @param[in] src       源地址，IP_ADDR_ANY 表示使用出接口地址
 * @param[in] dest      目的地址
 * @param[in] ttl       写入首部的 TTL
 * @param[in] tos       写入首部的 TOS
 * @param[in] proto     写入首部的协议号
 * @param[in] addr_hint 传给底层驱动的地址提示指针
 *
 * @return 找不到路由返回 ERR_RTE；其余返回值见 ip_output_if()
 */
err_t ip_output_hinted(struct pbuf *p, ip_addr_t *src, ip_addr_t *dest, u8_t ttl, u8_t tos, u8_t proto, u8_t *addr_hint)
{
    struct netif *netif;
    err_t         err;

    /* pbufs passed to IP must have a ref-count of 1 as their payload pointer
       gets altered as the packet is passed down the stack */
    LWIP_ASSERT("p->ref == 1", p->ref == 1);

    if ((netif = ip_route(dest)) == NULL) {
        LWIP_DEBUGF(
            IP_DEBUG, ("ip_output: No route to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", ip4_addr1_16(dest), ip4_addr2_16(dest),
                       ip4_addr3_16(dest), ip4_addr4_16(dest)));
        IP_STATS_INC(ip.rterr);
        return ERR_RTE;
    }

    NETIF_SET_HWADDRHINT(netif, addr_hint);
    err = ip_output_if(p, src, dest, ttl, tos, proto, netif);
    NETIF_SET_HWADDRHINT(netif, NULL);

    return err;
}
#endif /* LWIP_NETIF_HWADDRHINT*/

#if IP_DEBUG
/**
 * @brief 以十六进制表格形式打印一个 IP 首部。
 *
 * @details 仅用于 IP_DEBUG 调试输出，逐行打印版本/首部长度/TOS/总长度、标识/
 *          标志/偏移、TTL/协议/校验和以及源、目的地址。
 *
 * @param[in] p 待打印的报文（payload 指向 IP 首部）
 */
void ip_debug_print(struct pbuf *p)
{
    struct ip_hdr *iphdr = (struct ip_hdr *)p->payload;

    LWIP_DEBUGF(IP_DEBUG, ("IP header:\n"));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(
        IP_DEBUG, ("|%2" S16_F " |%2" S16_F " |  0x%02" X16_F " |     %5" U16_F "     | (v, hl, tos, len)\n", IPH_V(iphdr), IPH_HL(iphdr),
                   IPH_TOS(iphdr), ntohs(IPH_LEN(iphdr))));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(
        IP_DEBUG, ("|    %5" U16_F "      |%" U16_F "%" U16_F "%" U16_F "|    %4" U16_F "   | (id, flags, offset)\n", ntohs(IPH_ID(iphdr)),
                   ntohs(IPH_OFFSET(iphdr)) >> 15 & 1, ntohs(IPH_OFFSET(iphdr)) >> 14 & 1, ntohs(IPH_OFFSET(iphdr)) >> 13 & 1,
                   ntohs(IPH_OFFSET(iphdr)) & IP_OFFMASK));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(
        IP_DEBUG, ("|  %3" U16_F "  |  %3" U16_F "  |    0x%04" X16_F "     | (ttl, proto, chksum)\n", IPH_TTL(iphdr), IPH_PROTO(iphdr),
                   ntohs(IPH_CHKSUM(iphdr))));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(
        IP_DEBUG, ("|  %3" U16_F "  |  %3" U16_F "  |  %3" U16_F "  |  %3" U16_F "  | (src)\n", ip4_addr1_16(&iphdr->src), ip4_addr2_16(&iphdr->src),
                   ip4_addr3_16(&iphdr->src), ip4_addr4_16(&iphdr->src)));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(
        IP_DEBUG, ("|  %3" U16_F "  |  %3" U16_F "  |  %3" U16_F "  |  %3" U16_F "  | (dest)\n", ip4_addr1_16(&iphdr->dest),
                   ip4_addr2_16(&iphdr->dest), ip4_addr3_16(&iphdr->dest), ip4_addr4_16(&iphdr->dest)));
    LWIP_DEBUGF(IP_DEBUG, ("+-------------------------------+\n"));
}
#endif /* IP_DEBUG */
