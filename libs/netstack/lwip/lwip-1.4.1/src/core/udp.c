/**
 * @file udp.c
 * @brief 用户数据报协议（UDP）模块实现。
 *
 * User Datagram Protocol module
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

/* udp.c
 *
 * The code for the User Datagram Protocol UDP & UDPLite (RFC 3828).
 *
 */

/* @todo Check the use of '(struct udp_pcb).chksum_len_rx'!
 */

#include "lwip/opt.h"

#if LWIP_UDP /* don't build if not configured for use in lwipopts.h */

#include "arch/perf.h"
#include "lwip/def.h"
#include "lwip/dhcp.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip_addr.h"
#include "lwip/memp.h"
#include "lwip/netif.h"
#include "lwip/snmp.h"
#include "lwip/stats.h"
#include "lwip/udp.h"

#include <libs/stringlib.h>

#ifndef UDP_LOCAL_PORT_RANGE_START
/* From http://www.iana.org/assignments/port-numbers:
   "The Dynamic and/or Private Ports are those from 49152 through 65535" */
#define UDP_LOCAL_PORT_RANGE_START        0xc000
#define UDP_LOCAL_PORT_RANGE_END          0xffff
#define UDP_ENSURE_LOCAL_PORT_RANGE(port) (((port) & ~UDP_LOCAL_PORT_RANGE_START) + UDP_LOCAL_PORT_RANGE_START)
#endif

/* last local UDP port */
static u16_t udp_port    = UDP_LOCAL_PORT_RANGE_START;

/* The list of UDP PCBs */
/* exported in udp.h (was static) */
struct udp_pcb *udp_pcbs = NULL;

/**
 * @brief 初始化 UDP 模块。
 *
 * @details 仅在开启 LWIP_RANDOMIZE_INITIAL_LOCAL_PORTS 且提供 LWIP_RAND 时，
 *          用随机数初始化本地端口分配游标 udp_port，并保证落在
 *          UDP_LOCAL_PORT_RANGE_START..UDP_LOCAL_PORT_RANGE_END 范围内；否则
 *          保持静态初值不变。
 */
void udp_init(void)
{
#if LWIP_RANDOMIZE_INITIAL_LOCAL_PORTS && defined(LWIP_RAND)
    udp_port = UDP_ENSURE_LOCAL_PORT_RANGE(LWIP_RAND());
#endif /* LWIP_RANDOMIZE_INITIAL_LOCAL_PORTS && defined(LWIP_RAND) */
}

/**
 * @brief 从本地端口范围中分配一个空闲的 UDP 端口。
 *
 * @details 从 udp_port 游标处开始轮转扫描，跳过已被现有 pcb 占用的端口；扫描
 *          次数超过端口范围大小即判定端口耗尽。
 *
 * @return 找到的空闲端口号；端口范围已全部被占用时返回 0
 */
static u16_t udp_new_port(void)
{
    u16_t           n = 0;
    struct udp_pcb *pcb;

again:

    if (udp_port++ == UDP_LOCAL_PORT_RANGE_END) {
        udp_port = UDP_LOCAL_PORT_RANGE_START;
    }

    /* Check all PCBs. */
    for (pcb = udp_pcbs; pcb != NULL; pcb = pcb->next) {
        if (pcb->local_port == udp_port) {
            if (++n > (UDP_LOCAL_PORT_RANGE_END - UDP_LOCAL_PORT_RANGE_START)) {
                return 0;
            }

            goto again;
        }
    }

    return udp_port;
#if 0
    struct udp_pcb *ipcb = udp_pcbs;

    while ((ipcb != NULL) && (udp_port != UDP_LOCAL_PORT_RANGE_END)) {
        if (ipcb->local_port == udp_port) {
            /* port is already used by another udp_pcb */
            udp_port++;
            /* restart scanning all udp pcbs */
            ipcb = udp_pcbs;
        } else {
            /* go on with next udp pcb */
            ipcb = ipcb->next;
        }
    }

    if (ipcb != NULL) {
        return 0;
    }

    return udp_port;
#endif
}

/**
 * @brief 处理收到的 UDP 报文。
 *
 * @details 首先校验报文长度至少包含 IP 头与 UDP 头，并剥去 IP 头；随后在
 *          udp_pcbs 链表中按本地地址/端口查找匹配的 pcb（优先完整匹配，其次
 *          第一个未连接的同端口 pcb），完整匹配的 pcb 会被移到链表头部以加速
 *          下次查找。开启 LWIP_DHCP 时，目的端口为 DHCP_CLIENT_PORT 且源端口
 *          为 DHCP_SERVER_PORT 的报文只交给该 netif 上的 DHCP 模块。匹配报文
 *          需通过 UDP 或 UDP-Lite 校验和检查；若首个匹配 pcb 设置了
 *          SOF_REUSEADDR，广播/组播报文还会复制给所有同端口 pcb。最后回调
 *          pcb->recv 上交数据，pcb 释放由回调负责；无人接收时回复 ICMP 端口
 *          不可达。
 *
 * @param[in] p   收到的报文，payload 指向 IP 头
 * @param[in] inp 接收该报文的网络接口
 */
void udp_input(struct pbuf *p, struct netif *inp)
{
    struct udp_hdr *udphdr;
    struct udp_pcb *pcb, *prev;
    struct udp_pcb *uncon_pcb;
    struct ip_hdr  *iphdr;
    u16_t           src, dest;
    u8_t            local_match;
    u8_t            broadcast;

    PERF_START;

    UDP_STATS_INC(udp.recv);

    iphdr = (struct ip_hdr *)p->payload;

    /* Check minimum length (IP header + UDP header)
     * and move payload pointer to UDP header */
    if (p->tot_len < (IPH_HL(iphdr) * 4 + UDP_HLEN) || pbuf_header(p, -(s16_t)(IPH_HL(iphdr) * 4))) {
        /* drop short packets */
        LWIP_DEBUGF(UDP_DEBUG, ("udp_input: short UDP datagram (%" U16_F " bytes) discarded\n", p->tot_len));
        UDP_STATS_INC(udp.lenerr);
        UDP_STATS_INC(udp.drop);
        snmp_inc_udpinerrors();
        pbuf_free(p);
        goto end;
    }

    udphdr    = (struct udp_hdr *)p->payload;

    /* is broadcast packet ? */
    broadcast = ip_addr_isbroadcast(&current_iphdr_dest, inp);

    LWIP_DEBUGF(UDP_DEBUG, ("udp_input: received datagram of length %" U16_F "\n", p->tot_len));

    /* convert src and dest ports to host byte order */
    src  = ntohs(udphdr->src);
    dest = ntohs(udphdr->dest);

    udp_debug_print(udphdr);

    /* print the UDP source and destination */
    LWIP_DEBUGF(
        UDP_DEBUG,
        ("udp (%" U16_F ".%" U16_F ".%" U16_F ".%" U16_F ", %" U16_F ") <-- "
         "(%" U16_F ".%" U16_F ".%" U16_F ".%" U16_F ", %" U16_F ")\n",
         ip4_addr1_16(&iphdr->dest), ip4_addr2_16(&iphdr->dest), ip4_addr3_16(&iphdr->dest), ip4_addr4_16(&iphdr->dest), ntohs(udphdr->dest),
         ip4_addr1_16(&iphdr->src), ip4_addr2_16(&iphdr->src), ip4_addr3_16(&iphdr->src), ip4_addr4_16(&iphdr->src), ntohs(udphdr->src)));

#if LWIP_DHCP
    pcb = NULL;

    /* when LWIP_DHCP is active, packets to DHCP_CLIENT_PORT may only be processed by
       the dhcp module, no other UDP pcb may use the local UDP port DHCP_CLIENT_PORT */
    if (dest == DHCP_CLIENT_PORT) {
        /* all packets for DHCP_CLIENT_PORT not coming from DHCP_SERVER_PORT are dropped! */
        if (src == DHCP_SERVER_PORT) {
            if ((inp->dhcp != NULL) && (inp->dhcp->pcb != NULL)) {
                /* accept the packe if
                   (- broadcast or directed to us) -> DHCP is link-layer-addressed, local ip is always ANY!
                   - inp->dhcp->pcb->remote == ANY or iphdr->src */
                if ((ip_addr_isany(&inp->dhcp->pcb->remote_ip) || ip_addr_cmp(&(inp->dhcp->pcb->remote_ip), &current_iphdr_src))) {
                    pcb = inp->dhcp->pcb;
                }
            }
        }
    } else
#endif /* LWIP_DHCP */
    {
        prev        = NULL;
        local_match = 0;
        uncon_pcb   = NULL;

        /* Iterate through the UDP pcb list for a matching pcb.
         * 'Perfect match' pcbs (connected to the remote port & ip address) are
         * preferred. If no perfect match is found, the first unconnected pcb that
         * matches the local port and ip address gets the datagram. */
        for (pcb = udp_pcbs; pcb != NULL; pcb = pcb->next) {
            local_match = 0;
            /* print the PCB local and remote address */
            LWIP_DEBUGF(
                UDP_DEBUG, ("pcb (%" U16_F ".%" U16_F ".%" U16_F ".%" U16_F ", %" U16_F ") --- "
                            "(%" U16_F ".%" U16_F ".%" U16_F ".%" U16_F ", %" U16_F ")\n",
                            ip4_addr1_16(&pcb->local_ip), ip4_addr2_16(&pcb->local_ip), ip4_addr3_16(&pcb->local_ip), ip4_addr4_16(&pcb->local_ip),
                            pcb->local_port, ip4_addr1_16(&pcb->remote_ip), ip4_addr2_16(&pcb->remote_ip), ip4_addr3_16(&pcb->remote_ip),
                            ip4_addr4_16(&pcb->remote_ip), pcb->remote_port));

            /* compare PCB local addr+port to UDP destination addr+port */
            if (pcb->local_port == dest) {
                if ((!broadcast && ip_addr_isany(&pcb->local_ip)) || ip_addr_cmp(&(pcb->local_ip), &current_iphdr_dest) ||
#if LWIP_IGMP
                    ip_addr_ismulticast(&current_iphdr_dest) ||
#endif /* LWIP_IGMP */
#if IP_SOF_BROADCAST_RECV
                    (broadcast && ip_get_option(pcb, SOF_BROADCAST) &&
                     (ip_addr_isany(&pcb->local_ip) || ip_addr_netcmp(&pcb->local_ip, ip_current_dest_addr(), &inp->netmask)))) {
#else  /* IP_SOF_BROADCAST_RECV */
                    (broadcast && (ip_addr_isany(&pcb->local_ip) || ip_addr_netcmp(&pcb->local_ip, ip_current_dest_addr(), &inp->netmask)))) {
#endif /* IP_SOF_BROADCAST_RECV */
                    local_match = 1;

                    if ((uncon_pcb == NULL) && ((pcb->flags & UDP_FLAGS_CONNECTED) == 0)) {
                        /* the first unconnected matching PCB */
                        uncon_pcb = pcb;
                    }
                }
            }

            /* compare PCB remote addr+port to UDP source addr+port */
            if ((local_match != 0) && (pcb->remote_port == src) &&
                (ip_addr_isany(&pcb->remote_ip) || ip_addr_cmp(&(pcb->remote_ip), &current_iphdr_src))) {
                /* the first fully matching PCB */
                if (prev != NULL) {
                    /* move the pcb to the front of udp_pcbs so that is
                       found faster next time */
                    prev->next = pcb->next;
                    pcb->next  = udp_pcbs;
                    udp_pcbs   = pcb;
                } else {
                    UDP_STATS_INC(udp.cachehit);
                }

                break;
            }

            prev = pcb;
        }

        /* no fully matching pcb found? then look for an unconnected pcb */
        if (pcb == NULL) {
            pcb = uncon_pcb;
        }
    }

    /* Check checksum if this is a match or if it was directed at us. */
    if (pcb != NULL || ip_addr_cmp(&inp->ip_addr, &current_iphdr_dest)) {
        LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_TRACE, ("udp_input: calculating checksum\n"));
#if LWIP_UDPLITE

        if (IPH_PROTO(iphdr) == IP_PROTO_UDPLITE) {
            /* Do the UDP Lite checksum */
#if CHECKSUM_CHECK_UDP
            u16_t chklen = ntohs(udphdr->len);

            if (chklen < sizeof(struct udp_hdr)) {
                if (chklen == 0) {
                    /* For UDP-Lite, checksum length of 0 means checksum
                       over the complete packet (See RFC 3828 chap. 3.1) */
                    chklen = p->tot_len;
                } else {
                    /* At least the UDP-Lite header must be covered by the
                       checksum! (Again, see RFC 3828 chap. 3.1) */
                    UDP_STATS_INC(udp.chkerr);
                    UDP_STATS_INC(udp.drop);
                    snmp_inc_udpinerrors();
                    pbuf_free(p);
                    goto end;
                }
            }

            if (inet_chksum_pseudo_partial(p, &current_iphdr_src, &current_iphdr_dest, IP_PROTO_UDPLITE, p->tot_len, chklen) != 0) {
                LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("udp_input: UDP Lite datagram discarded due to failing checksum\n"));
                UDP_STATS_INC(udp.chkerr);
                UDP_STATS_INC(udp.drop);
                snmp_inc_udpinerrors();
                pbuf_free(p);
                goto end;
            }

#endif /* CHECKSUM_CHECK_UDP */
        } else
#endif /* LWIP_UDPLITE */
        {
#if CHECKSUM_CHECK_UDP

            if (udphdr->chksum != 0) {
                if (inet_chksum_pseudo(p, ip_current_src_addr(), ip_current_dest_addr(), IP_PROTO_UDP, p->tot_len) != 0) {
                    LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("udp_input: UDP datagram discarded due to failing checksum\n"));
                    UDP_STATS_INC(udp.chkerr);
                    UDP_STATS_INC(udp.drop);
                    snmp_inc_udpinerrors();
                    pbuf_free(p);
                    goto end;
                }
            }

#endif /* CHECKSUM_CHECK_UDP */
        }

        if (pbuf_header(p, -UDP_HLEN)) {
            /* Can we cope with this failing? Just assert for now */
            LWIP_ASSERT("pbuf_header failed\n", 0);
            UDP_STATS_INC(udp.drop);
            snmp_inc_udpinerrors();
            pbuf_free(p);
            goto end;
        }

        if (pcb != NULL) {
            snmp_inc_udpindatagrams();
#if SO_REUSE && SO_REUSE_RXTOALL

            if ((broadcast || ip_addr_ismulticast(&current_iphdr_dest)) && ip_get_option(pcb, SOF_REUSEADDR)) {
                /* pass broadcast- or multicast packets to all multicast pcbs
                   if SOF_REUSEADDR is set on the first match */
                struct udp_pcb *mpcb;
                u8_t            p_header_changed = 0;

                for (mpcb = udp_pcbs; mpcb != NULL; mpcb = mpcb->next) {
                    if (mpcb != pcb) {
                        /* compare PCB local addr+port to UDP destination addr+port */
                        if ((mpcb->local_port == dest) &&
                            ((!broadcast && ip_addr_isany(&mpcb->local_ip)) || ip_addr_cmp(&(mpcb->local_ip), &current_iphdr_dest) ||
#if LWIP_IGMP
                             ip_addr_ismulticast(&current_iphdr_dest) ||
#endif /* LWIP_IGMP */
#if IP_SOF_BROADCAST_RECV
                             (broadcast && ip_get_option(mpcb, SOF_BROADCAST)))) {
#else  /* IP_SOF_BROADCAST_RECV */
                             (broadcast))) {
#endif /* IP_SOF_BROADCAST_RECV */

                            /* pass a copy of the packet to all local matches */
                            if (mpcb->recv != NULL) {
                                struct pbuf *q;

                                /* for that, move payload to IP header again */
                                if (p_header_changed == 0) {
                                    pbuf_header(p, (s16_t)((IPH_HL(iphdr) * 4) + UDP_HLEN));
                                    p_header_changed = 1;
                                }

                                q = pbuf_alloc(PBUF_RAW, p->tot_len, PBUF_RAM);

                                if (q != NULL) {
                                    err_t err = pbuf_copy(q, p);

                                    if (err == ERR_OK) {
                                        /* move payload to UDP data */
                                        pbuf_header(q, -(s16_t)((IPH_HL(iphdr) * 4) + UDP_HLEN));
                                        mpcb->recv(mpcb->recv_arg, mpcb, q, ip_current_src_addr(), src);
                                    }
                                }
                            }
                        }
                    }
                }

                if (p_header_changed) {
                    /* and move payload to UDP data again */
                    pbuf_header(p, -(s16_t)((IPH_HL(iphdr) * 4) + UDP_HLEN));
                }
            }

#endif /* SO_REUSE && SO_REUSE_RXTOALL */

            /* callback */
            if (pcb->recv != NULL) {
                /* now the recv function is responsible for freeing p */
                pcb->recv(pcb->recv_arg, pcb, p, ip_current_src_addr(), src);
            } else {
                /* no recv function registered? then we have to free the pbuf! */
                pbuf_free(p);
                goto end;
            }
        } else {
            LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_TRACE, ("udp_input: not for us.\n"));

#if LWIP_ICMP

            /* No match was found, send ICMP destination port unreachable unless
               destination address was broadcast/multicast. */
            if (!broadcast && !ip_addr_ismulticast(&current_iphdr_dest)) {
                /* move payload pointer back to ip header */
                pbuf_header(p, (IPH_HL(iphdr) * 4) + UDP_HLEN);
                LWIP_ASSERT("p->payload == iphdr", (p->payload == iphdr));
                icmp_dest_unreach(p, ICMP_DUR_PORT);
            }

#endif /* LWIP_ICMP */
            UDP_STATS_INC(udp.proterr);
            UDP_STATS_INC(udp.drop);
            snmp_inc_udpnoports();
            pbuf_free(p);
        }
    } else {
        pbuf_free(p);
    }

end:
    PERF_STOP("udp_input");
}

/**
 * @brief 向 pcb 中已连接的远端地址发送 UDP 数据。
 *
 * @details 直接以 pcb->remote_ip 与 pcb->remote_port 为目的地调用
 *          udp_sendto()，因此要求 pcb 已通过 udp_connect() 连接。
 *
 * @param[in] pcb UDP 控制块
 * @param[in] p   待发送的 pbuf 链
 *
 * @return lwIP 错误码，含义同 udp_sendto()
 */
err_t udp_send(struct udp_pcb *pcb, struct pbuf *p)
{
    /* send to the packet using remote ip and port stored in the pcb */
    return udp_sendto(pcb, p, &pcb->remote_ip, pcb->remote_port);
}

#if LWIP_CHECKSUM_ON_COPY
/**
 * @brief 带校验和的 udp_send() 版本。
 *
 * @details 仅在开启 LWIP_CHECKSUM_ON_COPY 时编译；把调用者的校验和信息连同
 *          pcb 记录的远端地址一起转交 udp_sendto_chksum()，以便在拷贝数据时
 *          顺带计算校验和。
 *
 * @param[in] pcb         UDP 控制块
 * @param[in] p           待发送的 pbuf 链
 * @param[in] have_chksum 非 0 表示调用者已提供部分校验和
 * @param[in] chksum      调用者提供的部分校验和
 *
 * @return lwIP 错误码，含义同 udp_sendto()
 */
err_t udp_send_chksum(struct udp_pcb *pcb, struct pbuf *p, u8_t have_chksum, u16_t chksum)
{
    /* send to the packet using remote ip and port stored in the pcb */
    return udp_sendto_chksum(pcb, p, &pcb->remote_ip, pcb->remote_port, have_chksum, chksum);
}
#endif /* LWIP_CHECKSUM_ON_COPY */

/**
 * @brief 向指定地址和端口发送 UDP 数据。
 *
 * @details 通过 ip_route() 选择出口 netif（组播目的地址在开启 LWIP_IGMP 时
 *          使用 pcb->multicast_ip 选路），找不到路由则返回 ERR_RTE，否则交给
 *          udp_sendto_if() 完成实际发送。
 *
 * @param[in] pcb      UDP 控制块
 * @param[in] p        待发送的 pbuf 链
 * @param[in] dst_ip   目的 IP 地址，字节序与 pcb 中的地址一致
 * @param[in] dst_port 目的 UDP 端口，字节序与 pcb 中的端口一致
 *
 * @return ERR_OK 表示成功；无路由时返回 ERR_RTE；其余错误码见 udp_sendto_if()
 */
err_t udp_sendto(struct udp_pcb *pcb, struct pbuf *p, ip_addr_t *dst_ip, u16_t dst_port)
{
#if LWIP_CHECKSUM_ON_COPY
    return udp_sendto_chksum(pcb, p, dst_ip, dst_port, 0, 0);
}

/**
 * @brief 带校验和的 udp_sendto() 版本。
 *
 * @details 仅在开启 LWIP_CHECKSUM_ON_COPY 时编译；选路逻辑与 udp_sendto()
 *          相同，最终调用 udp_sendto_if_chksum()。
 *
 * @param[in] pcb         UDP 控制块
 * @param[in] p           待发送的 pbuf 链
 * @param[in] dst_ip      目的 IP 地址
 * @param[in] dst_port    目的 UDP 端口
 * @param[in] have_chksum 非 0 表示调用者已提供部分校验和
 * @param[in] chksum      调用者提供的部分校验和
 *
 * @return ERR_OK 表示成功；无路由时返回 ERR_RTE；其余错误码见 udp_sendto_if_chksum()
 */
err_t udp_sendto_chksum(struct udp_pcb *pcb, struct pbuf *p, ip_addr_t *dst_ip, u16_t dst_port, u8_t have_chksum, u16_t chksum)
{
#endif /* LWIP_CHECKSUM_ON_COPY */
    struct netif *netif;

    LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_TRACE, ("udp_send\n"));

    /* find the outgoing network interface for this packet */
#if LWIP_IGMP
    netif = ip_route((ip_addr_ismulticast(dst_ip)) ? (&(pcb->multicast_ip)) : (dst_ip));
#else
    netif = ip_route(dst_ip);
#endif /* LWIP_IGMP */

    /* no outgoing network interface could be found? */
    if (netif == NULL) {
        LWIP_DEBUGF(
            UDP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("udp_send: No route to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", ip4_addr1_16(dst_ip),
                                                 ip4_addr2_16(dst_ip), ip4_addr3_16(dst_ip), ip4_addr4_16(dst_ip)));
        UDP_STATS_INC(udp.rterr);
        return ERR_RTE;
    }

#if LWIP_CHECKSUM_ON_COPY
    return udp_sendto_if_chksum(pcb, p, dst_ip, dst_port, netif, have_chksum, chksum);
#else  /* LWIP_CHECKSUM_ON_COPY */
    return udp_sendto_if(pcb, p, dst_ip, dst_port, netif);
#endif /* LWIP_CHECKSUM_ON_COPY */
}

/**
 * @brief 经指定网络接口发送 UDP 数据。
 *
 * @details 主要供 DHCP 使用，使报文可以在尚未 up 的 netif 上发出。开启
 *          LWIP_CHECKSUM_ON_COPY 时转调 udp_sendto_if_chksum()，否则执行实际
 *          发送。
 *
 * @param[in] pcb      UDP 控制块
 * @param[in] p        待发送的 pbuf 链
 * @param[in] dst_ip   目的 IP 地址
 * @param[in] dst_port 目的 UDP 端口
 * @param[in] netif    发送所用的网络接口
 *
 * @return lwIP 错误码，含义见 udp_sendto_if_chksum()
 */
err_t udp_sendto_if(struct udp_pcb *pcb, struct pbuf *p, ip_addr_t *dst_ip, u16_t dst_port, struct netif *netif)
{
#if LWIP_CHECKSUM_ON_COPY
    return udp_sendto_if_chksum(pcb, p, dst_ip, dst_port, netif, 0, 0);
}

/**
 * @brief 经指定网络接口发送 UDP 数据，可附带调用者提供的校验和。
 *
 * @details 依次完成：广播目的地址的 SOF_BROADCAST 权限检查（不通过返回
 *          ERR_VAL）；若 pcb 尚未绑定端口则先自动绑定；在 pbuf 头部腾出
 *          UDP 头空间（空间不足时新分配一个 PBUF_RAM 头 pbuf 并挂到链首），
 *          填写源/目的端口并先把校验和置 0；组播且允许环回时设置
 *          PBUF_FLAG_MCASTLOOP；确定源地址（本地地址为 ANY 时取 netif 地址，
 *          否则要求与 netif 当前地址一致，不一致返回 ERR_VAL）；最后按
 *          UDP/UDP-Lite 计算校验和并调用 ip_output_if() 发出。
 *
 * @param[in] pcb         UDP 控制块
 * @param[in] p           待发送的 pbuf 链
 * @param[in] dst_ip      目的 IP 地址
 * @param[in] dst_port    目的 UDP 端口
 * @param[in] netif       发送所用的网络接口
 * @param[in] have_chksum 非 0 表示调用者已提供部分校验和
 * @param[in] chksum      调用者提供的部分校验和
 *
 * @return ERR_OK 表示成功；ERR_MEM 表示无法分配 UDP 头；ERR_VAL 表示广播
 *         权限不足或本地地址与 netif 地址不符；ERR_USE 表示自动绑定端口失败；
 *         其余为 ip_output_if() 返回的错误码
 */
err_t udp_sendto_if_chksum(
    struct udp_pcb *pcb, struct pbuf *p, ip_addr_t *dst_ip, u16_t dst_port, struct netif *netif, u8_t have_chksum, u16_t chksum)
{
#endif /* LWIP_CHECKSUM_ON_COPY */
    struct udp_hdr *udphdr;
    ip_addr_t      *src_ip;
    err_t           err;
    struct pbuf    *q; /* q will be sent down the stack */

#if IP_SOF_BROADCAST

    /* broadcast filter? */
    if (!ip_get_option(pcb, SOF_BROADCAST) && ip_addr_isbroadcast(dst_ip, netif)) {
        LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("udp_sendto_if: SOF_BROADCAST not enabled on pcb %p\n", (void *)pcb));
        return ERR_VAL;
    }

#endif /* IP_SOF_BROADCAST */

    /* if the PCB is not yet bound to a port, bind it here */
    if (pcb->local_port == 0) {
        LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_TRACE, ("udp_send: not yet bound to a port, binding now\n"));
        err = udp_bind(pcb, &pcb->local_ip, pcb->local_port);

        if (err != ERR_OK) {
            LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("udp_send: forced port bind failed\n"));
            return err;
        }
    }

    /* not enough space to add an UDP header to first pbuf in given p chain? */
    if (pbuf_header(p, UDP_HLEN)) {
        /* allocate header in a separate new pbuf */
        q = pbuf_alloc(PBUF_IP, UDP_HLEN, PBUF_RAM);

        /* new header pbuf could not be allocated? */
        if (q == NULL) {
            LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("udp_send: could not allocate header\n"));
            return ERR_MEM;
        }

        if (p->tot_len != 0) {
            /* chain header q in front of given pbuf p (only if p contains data) */
            pbuf_chain(q, p);
        }

        /* first pbuf q points to header pbuf */
        LWIP_DEBUGF(UDP_DEBUG, ("udp_send: added header pbuf %p before given pbuf %p\n", (void *)q, (void *)p));
    } else {
        /* adding space for header within p succeeded */
        /* first pbuf q equals given pbuf */
        q = p;
        LWIP_DEBUGF(UDP_DEBUG, ("udp_send: added header in given pbuf %p\n", (void *)p));
    }

    LWIP_ASSERT("check that first pbuf can hold struct udp_hdr", (q->len >= sizeof(struct udp_hdr)));
    /* q now represents the packet to be sent */
    udphdr         = (struct udp_hdr *)q->payload;
    udphdr->src    = htons(pcb->local_port);
    udphdr->dest   = htons(dst_port);
    /* in UDP, 0 checksum means 'no checksum' */
    udphdr->chksum = 0x0000;

    /* Multicast Loop? */
#if LWIP_IGMP

    if (ip_addr_ismulticast(dst_ip) && ((pcb->flags & UDP_FLAGS_MULTICAST_LOOP) != 0)) {
        q->flags |= PBUF_FLAG_MCASTLOOP;
    }

#endif /* LWIP_IGMP */

    /* PCB local address is IP_ANY_ADDR? */
    if (ip_addr_isany(&pcb->local_ip)) {
        /* use outgoing network interface IP address as source address */
        src_ip = &(netif->ip_addr);
    } else {
        /* check if UDP PCB local IP address is correct
         * this could be an old address if netif->ip_addr has changed */
        if (!ip_addr_cmp(&(pcb->local_ip), &(netif->ip_addr))) {
            /* local_ip doesn't match, drop the packet */
            if (q != p) {
                /* free the header pbuf */
                pbuf_free(q);
                q = NULL;
                /* p is still referenced by the caller, and will live on */
            }

            return ERR_VAL;
        }

        /* use UDP PCB local IP address as source address */
        src_ip = &(pcb->local_ip);
    }

    LWIP_DEBUGF(UDP_DEBUG, ("udp_send: sending datagram of length %" U16_F "\n", q->tot_len));

#if LWIP_UDPLITE

    /* UDP Lite protocol? */
    if (pcb->flags & UDP_FLAGS_UDPLITE) {
        u16_t chklen, chklen_hdr;
        LWIP_DEBUGF(UDP_DEBUG, ("udp_send: UDP LITE packet length %" U16_F "\n", q->tot_len));
        /* set UDP message length in UDP header */
        chklen_hdr = chklen = pcb->chksum_len_tx;

        if ((chklen < sizeof(struct udp_hdr)) || (chklen > q->tot_len)) {
            if (chklen != 0) {
                LWIP_DEBUGF(UDP_DEBUG, ("udp_send: UDP LITE pcb->chksum_len is illegal: %" U16_F "\n", chklen));
            }

            /* For UDP-Lite, checksum length of 0 means checksum
               over the complete packet. (See RFC 3828 chap. 3.1)
               At least the UDP-Lite header must be covered by the
               checksum, therefore, if chksum_len has an illegal
               value, we generate the checksum over the complete
               packet to be safe. */
            chklen_hdr = 0;
            chklen     = q->tot_len;
        }

        udphdr->len = htons(chklen_hdr);
        /* calculate checksum */
#if CHECKSUM_GEN_UDP
        udphdr->chksum = inet_chksum_pseudo_partial(
            q, src_ip, dst_ip, IP_PROTO_UDPLITE, q->tot_len,
#if !LWIP_CHECKSUM_ON_COPY
            chklen);
#else  /* !LWIP_CHECKSUM_ON_COPY */
            (have_chksum ? UDP_HLEN : chklen));

        if (have_chksum) {
            u32_t acc;
            acc            = udphdr->chksum + (u16_t) ~(chksum);
            udphdr->chksum = FOLD_U32T(acc);
        }

#endif /* !LWIP_CHECKSUM_ON_COPY */

        /* chksum zero must become 0xffff, as zero means 'no checksum' */
        if (udphdr->chksum == 0x0000) {
            udphdr->chksum = 0xffff;
        }

#endif /* CHECKSUM_GEN_UDP */
        /* output to IP */
        LWIP_DEBUGF(UDP_DEBUG, ("udp_send: ip_output_if (,,,,IP_PROTO_UDPLITE,)\n"));
        NETIF_SET_HWADDRHINT(netif, &pcb->addr_hint);
        err = ip_output_if(q, src_ip, dst_ip, pcb->ttl, pcb->tos, IP_PROTO_UDPLITE, netif);
        NETIF_SET_HWADDRHINT(netif, NULL);
    } else
#endif /* LWIP_UDPLITE */
    {  /* UDP */
        LWIP_DEBUGF(UDP_DEBUG, ("udp_send: UDP packet length %" U16_F "\n", q->tot_len));
        udphdr->len = htons(q->tot_len);
        /* calculate checksum */
#if CHECKSUM_GEN_UDP

        if ((pcb->flags & UDP_FLAGS_NOCHKSUM) == 0) {
            u16_t udpchksum;
#if LWIP_CHECKSUM_ON_COPY

            if (have_chksum) {
                u32_t acc;
                udpchksum = inet_chksum_pseudo_partial(q, src_ip, dst_ip, IP_PROTO_UDP, q->tot_len, UDP_HLEN);
                acc       = udpchksum + (u16_t) ~(chksum);
                udpchksum = FOLD_U32T(acc);
            } else
#endif /* LWIP_CHECKSUM_ON_COPY */
            {
                udpchksum = inet_chksum_pseudo(q, src_ip, dst_ip, IP_PROTO_UDP, q->tot_len);
            }

            /* chksum zero must become 0xffff, as zero means 'no checksum' */
            if (udpchksum == 0x0000) {
                udpchksum = 0xffff;
            }

            udphdr->chksum = udpchksum;
        }

#endif /* CHECKSUM_GEN_UDP */
        LWIP_DEBUGF(UDP_DEBUG, ("udp_send: UDP checksum 0x%04" X16_F "\n", udphdr->chksum));
        LWIP_DEBUGF(UDP_DEBUG, ("udp_send: ip_output_if (,,,,IP_PROTO_UDP,)\n"));
        /* output to IP */
        NETIF_SET_HWADDRHINT(netif, &pcb->addr_hint);
        err = ip_output_if(q, src_ip, dst_ip, pcb->ttl, pcb->tos, IP_PROTO_UDP, netif);
        NETIF_SET_HWADDRHINT(netif, NULL);
    }

    /* TODO: must this be increased even if error occured? */
    snmp_inc_udpoutdatagrams();

    /* did we chain a separate header pbuf earlier? */
    if (q != p) {
        /* free the header pbuf */
        pbuf_free(q);
        q = NULL;
        /* p is still referenced by the caller, and will live on */
    }

    UDP_STATS_INC(udp.xmit);
    return err;
}

/**
 * @brief 把 UDP 控制块绑定到本地地址和端口。
 *
 * @details 先检查是否重复绑定：同一 pcb 重复调用视为重新绑定；未开启
 *          SO_REUSE 或双方都未设置 SOF_REUSEADDR 时，若已有 pcb 占用相同
 *          本地地址（任一方为 ANY 也算冲突）和端口则返回 ERR_USE。端口为 0
 *          时自动从本地端口范围分配，分配失败同样返回 ERR_USE。绑定成功后
 *          更新 local_ip/local_port，并把 pcb 插入 udp_pcbs 链表（重新绑定时
 *          不重复插入）。
 *
 * @param[in,out] pcb    UDP 控制块
 * @param[in]     ipaddr 本地 IP 地址，可为任意地址
 * @param[in]     port   本地端口，0 表示自动分配
 *
 * @return ERR_OK 表示成功；ERR_USE 表示端口已被占用或无可用端口
 */
err_t udp_bind(struct udp_pcb *pcb, ip_addr_t *ipaddr, u16_t port)
{
    struct udp_pcb *ipcb;
    u8_t            rebind;

    LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_TRACE, ("udp_bind(ipaddr = "));
    ip_addr_debug_print(UDP_DEBUG, ipaddr);
    LWIP_DEBUGF(UDP_DEBUG | LWIP_DBG_TRACE, (", port = %" U16_F ")\n", port));

    rebind = 0;

    /* Check for double bind and rebind of the same pcb */
    for (ipcb = udp_pcbs; ipcb != NULL; ipcb = ipcb->next) {
        /* is this UDP PCB already on active list? */
        if (pcb == ipcb) {
            /* pcb may occur at most once in active list */
            LWIP_ASSERT("rebind == 0", rebind == 0);
            /* pcb already in list, just rebind */
            rebind = 1;
        }

        /* By default, we don't allow to bind to a port that any other udp
           PCB is alread bound to, unless *all* PCBs with that port have tha
           REUSEADDR flag set. */
#if SO_REUSE
        else if (!ip_get_option(pcb, SOF_REUSEADDR) && !ip_get_option(ipcb, SOF_REUSEADDR)) {
#else  /* SO_REUSE */
        /* port matches that of PCB in list and REUSEADDR not set -> reject */
        else {
#endif /* SO_REUSE */

            if ((ipcb->local_port == port) &&
                /* IP address matches, or one is IP_ADDR_ANY? */
                (ip_addr_isany(&(ipcb->local_ip)) || ip_addr_isany(ipaddr) || ip_addr_cmp(&(ipcb->local_ip), ipaddr))) {
                /* other PCB already binds to this local IP and port */
                LWIP_DEBUGF(UDP_DEBUG, ("udp_bind: local port %" U16_F " already bound by another pcb\n", port));
                return ERR_USE;
            }
        }
    }

    ip_addr_set(&pcb->local_ip, ipaddr);

    /* no port specified? */
    if (port == 0) {
        port = udp_new_port();

        if (port == 0) {
            /* no more ports available in local range */
            LWIP_DEBUGF(UDP_DEBUG, ("udp_bind: out of free UDP ports\n"));
            return ERR_USE;
        }
    }

    pcb->local_port = port;
    snmp_insert_udpidx_tree(pcb);

    /* pcb not active yet? */
    if (rebind == 0) {
        /* place the PCB on the active list if not already there */
        pcb->next = udp_pcbs;
        udp_pcbs  = pcb;
    }

    LWIP_DEBUGF(
        UDP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
        ("udp_bind: bound to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F ", port %" U16_F "\n", ip4_addr1_16(&pcb->local_ip),
         ip4_addr2_16(&pcb->local_ip), ip4_addr3_16(&pcb->local_ip), ip4_addr4_16(&pcb->local_ip), pcb->local_port));
    return ERR_OK;
}

/**
 * @brief 把 UDP 控制块连接到远端地址和端口。
 *
 * @details 若本地端口尚未绑定则先调用 udp_bind() 自动绑定；随后记录
 *          remote_ip/remote_port、置位 UDP_FLAGS_CONNECTED，并把 pcb 插入
 *          udp_pcbs 链表（若尚未在链表中），之后即可用 udp_send() 直接发送。
 *
 * @param[in,out] pcb    UDP 控制块
 * @param[in]     ipaddr 远端 IP 地址
 * @param[in]     port   远端 UDP 端口
 *
 * @return ERR_OK 表示成功；自动绑定失败时返回 udp_bind() 的错误码
 */
err_t udp_connect(struct udp_pcb *pcb, ip_addr_t *ipaddr, u16_t port)
{
    struct udp_pcb *ipcb;

    if (pcb->local_port == 0) {
        err_t err = udp_bind(pcb, &pcb->local_ip, pcb->local_port);

        if (err != ERR_OK) {
            return err;
        }
    }

    ip_addr_set(&pcb->remote_ip, ipaddr);
    pcb->remote_port = port;
    pcb->flags |= UDP_FLAGS_CONNECTED;
    /** TODO: this functionality belongs in upper layers */
#ifdef LWIP_UDP_TODO

    /* Nail down local IP for netconn_addr()/getsockname() */
    if (ip_addr_isany(&pcb->local_ip) && !ip_addr_isany(&pcb->remote_ip)) {
        struct netif *netif;

        if ((netif = ip_route(&(pcb->remote_ip))) == NULL) {
            LWIP_DEBUGF(UDP_DEBUG, ("udp_connect: No route to 0x%lx\n", pcb->remote_ip.addr));
            UDP_STATS_INC(udp.rterr);
            return ERR_RTE;
        }

        /** TODO: this will bind the udp pcb locally, to the interface which
            is used to route output packets to the remote address. However, we
            might want to accept incoming packets on any interface! */
        pcb->local_ip = netif->ip_addr;
    } else if (ip_addr_isany(&pcb->remote_ip)) {
        pcb->local_ip.addr = 0;
    }

#endif
    LWIP_DEBUGF(
        UDP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
        ("udp_connect: connected to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F ",port %" U16_F "\n", ip4_addr1_16(&pcb->local_ip),
         ip4_addr2_16(&pcb->local_ip), ip4_addr3_16(&pcb->local_ip), ip4_addr4_16(&pcb->local_ip), pcb->local_port));

    /* Insert UDP PCB into the list of active UDP PCBs. */
    for (ipcb = udp_pcbs; ipcb != NULL; ipcb = ipcb->next) {
        if (pcb == ipcb) {
            /* already on the list, just return */
            return ERR_OK;
        }
    }

    /* PCB not yet on the list, add PCB now */
    pcb->next = udp_pcbs;
    udp_pcbs  = pcb;
    return ERR_OK;
}

/**
 * @brief 断开 UDP 控制块的远端连接。
 *
 * @details 把 remote_ip 置为任意地址、remote_port 置 0，并清除
 *          UDP_FLAGS_CONNECTED 标志；pcb 仍保留在 udp_pcbs 链表中。
 *
 * @param[in,out] pcb UDP 控制块
 */
void udp_disconnect(struct udp_pcb *pcb)
{
    /* reset remote address association */
    ip_addr_set_any(&pcb->remote_ip);
    pcb->remote_port = 0;
    /* mark PCB as unconnected */
    pcb->flags &= ~UDP_FLAGS_CONNECTED;
}

/**
 * @brief 为 UDP 控制块注册接收回调。
 *
 * @details 只保存回调函数指针与其用户参数，收到的数据报由 udp_input() 调用
 *          该回调上交，回调负责释放传入的 pbuf。
 *
 * @param[in,out] pcb      UDP 控制块
 * @param[in]     recv     接收回调函数，可为 NULL 表示不接收
 * @param[in]     recv_arg 传给回调的用户参数
 */
void udp_recv(struct udp_pcb *pcb, udp_recv_fn recv, void *recv_arg)
{
    /* remember recv() callback and user data */
    pcb->recv     = recv;
    pcb->recv_arg = recv_arg;
}

/**
 * @brief 移除并释放一个 UDP 控制块。
 *
 * @details 先删除其 SNMP 索引，再从 udp_pcbs 链表中摘除（兼容位于表头和表
 *          中间两种情况），最后把 pcb 归还到 MEMP_UDP_PCB 内存池。
 *
 * @param[in] pcb 要移除的 UDP 控制块
 */
void udp_remove(struct udp_pcb *pcb)
{
    struct udp_pcb *pcb2;

    snmp_delete_udpidx_tree(pcb);

    /* pcb to be removed is first in list? */
    if (udp_pcbs == pcb) {
        /* make list start at 2nd pcb */
        udp_pcbs = udp_pcbs->next;
        /* pcb not 1st in list */
    } else {
        for (pcb2 = udp_pcbs; pcb2 != NULL; pcb2 = pcb2->next) {
            /* find pcb in udp_pcbs list */
            if (pcb2->next != NULL && pcb2->next == pcb) {
                /* remove pcb from list */
                pcb2->next = pcb->next;
            }
        }
    }

    memp_free(MEMP_UDP_PCB, pcb);
}

/**
 * @brief 创建一个 UDP 控制块。
 *
 * @details 从 MEMP_UDP_PCB 池分配内存并清零；清零同时使 UDP-Lite 的
 *          chksum_len 为 0，表示默认对整个数据报计算校验和（RFC 3828 推荐）。
 *          最后把 TTL 初始化为 UDP_TTL。
 *
 * @return 新建的 UDP 控制块；内存池耗尽时返回 NULL
 */
struct udp_pcb *udp_new(void)
{
    struct udp_pcb *pcb;
    pcb = (struct udp_pcb *)memp_malloc(MEMP_UDP_PCB);

    /* could allocate UDP PCB? */
    if (pcb != NULL) {
        /* UDP Lite: by initializing to all zeroes, chksum_len is set to 0
         * which means checksum is generated over the whole datagram per default
         * (recommended as default by RFC 3828). */
        /* initialize PCB to all zeroes */
        memset(pcb, 0, sizeof(struct udp_pcb));
        pcb->ttl = UDP_TTL;
    }

    return pcb;
}

#if UDP_DEBUG
/**
 * @brief 以调试格式打印 UDP 头各字段。
 *
 * @details 仅在 UDP_DEBUG 打开时编译，逐字段输出源端口、目的端口、长度和
 *          校验和。
 *
 * @param[in] udphdr 指向内存中的 UDP 头
 */
void udp_debug_print(struct udp_hdr *udphdr)
{
    LWIP_DEBUGF(UDP_DEBUG, ("UDP header:\n"));
    LWIP_DEBUGF(UDP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(UDP_DEBUG, ("|     %5" U16_F "     |     %5" U16_F "     | (src port, dest port)\n", ntohs(udphdr->src), ntohs(udphdr->dest)));
    LWIP_DEBUGF(UDP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(UDP_DEBUG, ("|     %5" U16_F "     |     0x%04" X16_F "    | (len, chksum)\n", ntohs(udphdr->len), ntohs(udphdr->chksum)));
    LWIP_DEBUGF(UDP_DEBUG, ("+-------------------------------+\n"));
}
#endif /* UDP_DEBUG */

#endif /* LWIP_UDP */
