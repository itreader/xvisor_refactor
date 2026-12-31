/**
 * @file raw.c
 * @brief RAW 协议控制块（PCB）的创建、绑定、收发与销毁。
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

#include "lwip/opt.h"

#if LWIP_RAW /* don't build if not configured for use in lwipopts.h */

#include "arch/perf.h"
#include "lwip/def.h"
#include "lwip/ip_addr.h"
#include "lwip/memp.h"
#include "lwip/netif.h"
#include "lwip/raw.h"
#include "lwip/stats.h"

#include <libs/stringlib.h>

/** The list of RAW PCBs */
static struct raw_pcb *raw_pcbs;

/**
 * @brief 将收到的 IP 报文分发给匹配的 RAW PCB
 *
 * @details 遍历 RAW PCB 链表，按协议号以及本地地址（通配或等于报文目的地址）
 *          进行匹配；启用 SOF_BROADCAST 接收过滤时，未置位该选项的 PCB
 *          不接收广播报文。若回调消费了报文，则把该 PCB 移到链表头以便下次快速命中。
 *
 * @param[in] p 收到的报文，payload 指向 IP 首部
 * @param[in] inp 接收该报文的网络接口（本函数未使用）
 *
 * @return 报文被某个 PCB 的回调消费返回 1，否则返回 0
 */
u8_t raw_input(struct pbuf *p, struct netif *inp)
{
    struct raw_pcb *pcb, *prev;
    struct ip_hdr  *iphdr;
    s16_t           proto;
    u8_t            eaten = 0;

    LWIP_UNUSED_ARG(inp);

    iphdr = (struct ip_hdr *)p->payload;
    proto = IPH_PROTO(iphdr);

    prev  = NULL;
    pcb   = raw_pcbs;

    /* loop through all raw pcbs until the packet is eaten by one */
    /* this allows multiple pcbs to match against the packet by design */
    while ((eaten == 0) && (pcb != NULL)) {
        if ((pcb->protocol == proto) && (ip_addr_isany(&pcb->local_ip) || ip_addr_cmp(&(pcb->local_ip), &current_iphdr_dest))) {
#if IP_SOF_BROADCAST_RECV

            /* broadcast filter? */
            if (ip_get_option(pcb, SOF_BROADCAST) || !ip_addr_isbroadcast(&current_iphdr_dest, inp))
#endif /* IP_SOF_BROADCAST_RECV */
            {
                /* receive callback function available? */
                if (pcb->recv != NULL) {
                    /* the receive callback function did not eat the packet? */
                    if (pcb->recv(pcb->recv_arg, pcb, p, ip_current_src_addr()) != 0) {
                        /* receive function ate the packet */
                        p     = NULL;
                        eaten = 1;

                        if (prev != NULL) {
                            /* move the pcb to the front of raw_pcbs so that is
                               found faster next time */
                            prev->next = pcb->next;
                            pcb->next  = raw_pcbs;
                            raw_pcbs   = pcb;
                        }
                    }
                }

                /* no receive callback function was set for this raw PCB */
            }

            /* drop the packet */
        }

        prev = pcb;
        pcb  = pcb->next;
    }

    return eaten;
}

/**
 * @brief 绑定 RAW PCB 的本地地址
 *
 * @param[in,out] pcb 待绑定的 RAW PCB
 * @param[in] ipaddr 本地 IP 地址；NULL 等价于 IP_ADDR_ANY，匹配所有本地地址
 *
 * @return 始终返回 ERR_OK
 *
 * @note 实现不检查该地址是否已被其他 RAW PCB 占用，重复绑定不会被拒绝。属代码现状，本批仅登记不改。
 */
err_t raw_bind(struct raw_pcb *pcb, ip_addr_t *ipaddr)
{
    ip_addr_set(&pcb->local_ip, ipaddr);
    return ERR_OK;
}

/**
 * @brief 为 RAW PCB 设置远端地址
 *
 * @details 连接后可直接调用 raw_send() 发送；若使用 raw_sendto() 则无需预先连接。
 *
 * @param[in,out] pcb RAW PCB
 * @param[in] ipaddr 远端 IP 地址；NULL 时远端地址被清零
 *
 * @return 始终返回 ERR_OK
 */
err_t raw_connect(struct raw_pcb *pcb, ip_addr_t *ipaddr)
{
    ip_addr_set(&pcb->remote_ip, ipaddr);
    return ERR_OK;
}

/**
 * @brief 注册 RAW PCB 的接收回调
 *
 * @param[in,out] pcb RAW PCB
 * @param[in] recv 接收回调函数，NULL 表示取消回调
 * @param[in] recv_arg 传给回调的用户数据
 *
 * @note 回调返回非 0 时必须已释放报文，该报文不再交给其他 PCB 或协议层；返回 0 则报文继续参与后续匹配。
 */
void raw_recv(struct raw_pcb *pcb, raw_recv_fn recv, void *recv_arg)
{
    /* remember recv() callback and user data */
    pcb->recv     = recv;
    pcb->recv_arg = recv_arg;
}

/**
 * @brief 向指定目的地址发送 RAW IP 报文
 *
 * @details 若首个 pbuf 的头部空间不足以容纳 IP 首部，则分配临时首部 pbuf 并通过
 *          pbuf_chain() 挂到 p 之前；随后查路由、检查广播选项、选择源地址
 *          （PCB 本地地址或出口接口地址），调用 ip_output_if() 发送，
 *          最后释放临时首部 pbuf。
 *
 * @param[in] pcb RAW PCB
 * @param[in] p 待发送的 IP 负载
 * @param[in] ipaddr 目的 IP 地址
 *
 * @return ERR_OK 成功；ERR_MEM 首部分配失败；ERR_RTE 无路由；
 *         ERR_VAL 目的为广播但未开启 SOF_BROADCAST；其他为下层返回的错误码
 */
err_t raw_sendto(struct raw_pcb *pcb, struct pbuf *p, ip_addr_t *ipaddr)
{
    err_t         err;
    struct netif *netif;
    ip_addr_t    *src_ip;
    struct pbuf  *q; /* q will be sent down the stack */

    LWIP_DEBUGF(RAW_DEBUG | LWIP_DBG_TRACE, ("raw_sendto\n"));

    /* not enough space to add an IP header to first pbuf in given p chain? */
    if (pbuf_header(p, IP_HLEN)) {
        /* allocate header in new pbuf */
        q = pbuf_alloc(PBUF_IP, 0, PBUF_RAM);

        /* new header pbuf could not be allocated? */
        if (q == NULL) {
            LWIP_DEBUGF(RAW_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("raw_sendto: could not allocate header\n"));
            return ERR_MEM;
        }

        if (p->tot_len != 0) {
            /* chain header q in front of given pbuf p */
            pbuf_chain(q, p);
        }

        /* { first pbuf q points to header pbuf } */
        LWIP_DEBUGF(RAW_DEBUG, ("raw_sendto: added header pbuf %p before given pbuf %p\n", (void *)q, (void *)p));
    } else {
        /* first pbuf q equals given pbuf */
        q = p;

        if (pbuf_header(q, -IP_HLEN)) {
            LWIP_ASSERT("Can't restore header we just removed!", 0);
            return ERR_MEM;
        }
    }

    if ((netif = ip_route(ipaddr)) == NULL) {
        LWIP_DEBUGF(
            RAW_DEBUG | LWIP_DBG_LEVEL_WARNING, ("raw_sendto: No route to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", ip4_addr1_16(ipaddr),
                                                 ip4_addr2_16(ipaddr), ip4_addr3_16(ipaddr), ip4_addr4_16(ipaddr)));

        /* free any temporary header pbuf allocated by pbuf_header() */
        if (q != p) {
            pbuf_free(q);
        }

        return ERR_RTE;
    }

#if IP_SOF_BROADCAST

    /* broadcast filter? */
    if (!ip_get_option(pcb, SOF_BROADCAST) && ip_addr_isbroadcast(ipaddr, netif)) {
        LWIP_DEBUGF(RAW_DEBUG | LWIP_DBG_LEVEL_WARNING, ("raw_sendto: SOF_BROADCAST not enabled on pcb %p\n", (void *)pcb));

        /* free any temporary header pbuf allocated by pbuf_header() */
        if (q != p) {
            pbuf_free(q);
        }

        return ERR_VAL;
    }

#endif /* IP_SOF_BROADCAST */

    if (ip_addr_isany(&pcb->local_ip)) {
        /* use outgoing network interface IP address as source address */
        src_ip = &(netif->ip_addr);
    } else {
        /* use RAW PCB local IP address as source address */
        src_ip = &(pcb->local_ip);
    }

    NETIF_SET_HWADDRHINT(netif, &pcb->addr_hint);
    err = ip_output_if(q, src_ip, ipaddr, pcb->ttl, pcb->tos, pcb->protocol, netif);
    NETIF_SET_HWADDRHINT(netif, NULL);

    /* did we chain a header earlier? */
    if (q != p) {
        /* free the header */
        pbuf_free(q);
    }

    return err;
}

/**
 * @brief 向 raw_connect() 设置的远端地址发送 RAW IP 报文
 *
 * @param[in] pcb RAW PCB
 * @param[in] p 待发送的 IP 负载
 *
 * @return raw_sendto() 的返回值
 */
err_t raw_send(struct raw_pcb *pcb, struct pbuf *p)
{
    return raw_sendto(pcb, p, &pcb->remote_ip);
}

/**
 * @brief 从链表移除并释放一个 RAW PCB
 *
 * @details 若 PCB 位于链表头部则直接摘下，否则遍历链表找到其前驱后摘除，
 *          最后把 PCB 归还内存池。
 *
 * @param[in] pcb 待移除的 RAW PCB
 */
void raw_remove(struct raw_pcb *pcb)
{
    struct raw_pcb *pcb2;

    /* pcb to be removed is first in list? */
    if (raw_pcbs == pcb) {
        /* make list start at 2nd pcb */
        raw_pcbs = raw_pcbs->next;
        /* pcb not 1st in list */
    } else {
        for (pcb2 = raw_pcbs; pcb2 != NULL; pcb2 = pcb2->next) {
            /* find pcb in raw_pcbs list */
            if (pcb2->next != NULL && pcb2->next == pcb) {
                /* remove pcb from list */
                pcb2->next = pcb->next;
            }
        }
    }

    memp_free(MEMP_RAW_PCB, pcb);
}

/**
 * @brief 创建一个 RAW PCB
 *
 * @details 从内存池分配并清零，设置协议号与默认 TTL，然后插入 PCB 链表头部。
 *
 * @param[in] proto IP 负载的协议号（如 IP_PROTO_ICMP）
 *
 * @return 新建的 PCB，内存池耗尽时返回 NULL
 */
struct raw_pcb *raw_new(u8_t proto)
{
    struct raw_pcb *pcb;

    LWIP_DEBUGF(RAW_DEBUG | LWIP_DBG_TRACE, ("raw_new\n"));

    pcb = (struct raw_pcb *)memp_malloc(MEMP_RAW_PCB);

    /* could allocate RAW PCB? */
    if (pcb != NULL) {
        /* initialize PCB to all zeroes */
        memset(pcb, 0, sizeof(struct raw_pcb));
        pcb->protocol = proto;
        pcb->ttl      = RAW_TTL;
        pcb->next     = raw_pcbs;
        raw_pcbs      = pcb;
    }

    return pcb;
}

#endif /* LWIP_RAW */
