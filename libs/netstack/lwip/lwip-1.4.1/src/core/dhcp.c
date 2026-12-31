/**
 * @file dhcp.c
 * @brief DHCP 客户端实现（RFC 2131 / RFC 2132）。
 *
 * Dynamic Host Configuration Protocol client
 *
 */

/*
 *
 * Copyright (c) 2001-2004 Leon Woestenberg <leon.woestenberg@gmx.net>
 * Copyright (c) 2001-2004 Axon Digital Design B.V., The Netherlands.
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
 * This file is a contribution to the lwIP TCP/IP stack.
 * The Swedish Institute of Computer Science and Adam Dunkels
 * are specifically granted permission to redistribute this
 * source code.
 *
 * Author: Leon Woestenberg <leon.woestenberg@gmx.net>
 *
 * This is a DHCP client for the lwIP TCP/IP stack. It aims to conform
 * with RFC 2131 and RFC 2132.
 *
 * TODO:
 * - Support for interfaces other than Ethernet (SLIP, PPP, ...)
 *
 * Please coordinate changes and requests with Leon Woestenberg
 * <leon.woestenberg@gmx.net>
 *
 * Integration with your code:
 *
 * In lwip/dhcp.h
 * #define DHCP_COARSE_TIMER_SECS (recommended 60 which is a minute)
 * #define DHCP_FINE_TIMER_MSECS (recommended 500 which equals TCP coarse timer)
 *
 * Then have your application call dhcp_coarse_tmr() and
 * dhcp_fine_tmr() on the defined intervals.
 *
 * dhcp_start(struct netif *netif);
 * starts a DHCP client instance which configures the interface by
 * obtaining an IP address lease and maintaining it.
 *
 * Use dhcp_release(netif) to end the lease and use dhcp_stop(netif)
 * to remove the DHCP client.
 *
 */

#include "lwip/opt.h"

#if LWIP_DHCP /* don't build if not configured for use in lwipopts.h */

#include "lwip/autoip.h"
#include "lwip/def.h"
#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/ip_addr.h"
#include "lwip/mem.h"
#include "lwip/netif.h"
#include "lwip/stats.h"
#include "lwip/udp.h"
#include "netif/etharp.h"

#if 0
#include <string.h>
#endif

/** DHCP_CREATE_RAND_XID: if this is set to 1, the xid is created using
 * LWIP_RAND() (this overrides DHCP_GLOBAL_XID)
 */
#ifndef DHCP_CREATE_RAND_XID
#define DHCP_CREATE_RAND_XID 1
#endif

/** Default for DHCP_GLOBAL_XID is 0xABCD0000
 * This can be changed by defining DHCP_GLOBAL_XID and DHCP_GLOBAL_XID_HEADER, e.g.
 *  #define DHCP_GLOBAL_XID_HEADER "stdlib.h"
 *  #define DHCP_GLOBAL_XID rand()
 */
#ifdef DHCP_GLOBAL_XID_HEADER
#include DHCP_GLOBAL_XID_HEADER /* include optional starting XID generation prototypes */
#endif

/** DHCP_OPTION_MAX_MSG_SIZE is set to the MTU
 * MTU is checked to be big enough in dhcp_start */
#define DHCP_MAX_MSG_LEN(netif)       (netif->mtu)
#define DHCP_MAX_MSG_LEN_MIN_REQUIRED 576
/** Minimum length for reply before packet is parsed */
#define DHCP_MIN_REPLY_LEN            44

#define REBOOT_TRIES                  2

/** Option handling: options are parsed in dhcp_parse_reply
 * and saved in an array where other functions can load them from.
 * This might be moved into the struct dhcp (not necessarily since
 * lwIP is single-threaded and the array is only used while in recv
 * callback). */
#define DHCP_OPTION_IDX_OVERLOAD      0
#define DHCP_OPTION_IDX_MSG_TYPE      1
#define DHCP_OPTION_IDX_SERVER_ID     2
#define DHCP_OPTION_IDX_LEASE_TIME    3
#define DHCP_OPTION_IDX_T1            4
#define DHCP_OPTION_IDX_T2            5
#define DHCP_OPTION_IDX_SUBNET_MASK   6
#define DHCP_OPTION_IDX_ROUTER        7
#define DHCP_OPTION_IDX_DNS_SERVER    8
#define DHCP_OPTION_IDX_MAX           (DHCP_OPTION_IDX_DNS_SERVER + DNS_MAX_SERVERS)

/** Holds the decoded option values, only valid while in dhcp_recv.
    @todo: move this into struct dhcp? */
u32_t dhcp_rx_options_val[DHCP_OPTION_IDX_MAX];
/** Holds a flag which option was received and is contained in dhcp_rx_options_val,
    only valid while in dhcp_recv.
    @todo: move this into struct dhcp? */
u8_t  dhcp_rx_options_given[DHCP_OPTION_IDX_MAX];

#ifdef DHCP_GLOBAL_XID
static u32_t xid;
static u8_t  xid_initialised;
#endif /* DHCP_GLOBAL_XID */

#define dhcp_option_given(dhcp, idx)          (dhcp_rx_options_given[idx] != 0)
#define dhcp_got_option(dhcp, idx)            (dhcp_rx_options_given[idx] = 1)
#define dhcp_clear_option(dhcp, idx)          (dhcp_rx_options_given[idx] = 0)
#define dhcp_clear_all_options(dhcp)          (memset(dhcp_rx_options_given, 0, sizeof(dhcp_rx_options_given)))
#define dhcp_get_option_value(dhcp, idx)      (dhcp_rx_options_val[idx])
#define dhcp_set_option_value(dhcp, idx, val) (dhcp_rx_options_val[idx] = (val))

/* DHCP client state machine functions */
static err_t dhcp_discover(struct netif *netif);
static err_t dhcp_select(struct netif *netif);
static void  dhcp_bind(struct netif *netif);
#if DHCP_DOES_ARP_CHECK
static err_t dhcp_decline(struct netif *netif);
#endif /* DHCP_DOES_ARP_CHECK */
static err_t dhcp_rebind(struct netif *netif);
static err_t dhcp_reboot(struct netif *netif);
static void  dhcp_set_state(struct dhcp *dhcp, u8_t new_state);

/* receive, unfold, parse and free incoming messages */
static void dhcp_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p, ip_addr_t *addr, u16_t port);

/* set the DHCP timers */
static void dhcp_timeout(struct netif *netif);
static void dhcp_t1_timeout(struct netif *netif);
static void dhcp_t2_timeout(struct netif *netif);

/* build outgoing messages */
/* create a DHCP message, fill in common headers */
static err_t dhcp_create_msg(struct netif *netif, struct dhcp *dhcp, u8_t message_type);
/* free a DHCP request */
static void  dhcp_delete_msg(struct dhcp *dhcp);
/* add a DHCP option (type, then length in bytes) */
static void  dhcp_option(struct dhcp *dhcp, u8_t option_type, u8_t option_len);
/* add option values */
static void  dhcp_option_byte(struct dhcp *dhcp, u8_t value);
static void  dhcp_option_short(struct dhcp *dhcp, u16_t value);
static void  dhcp_option_long(struct dhcp *dhcp, u32_t value);
#if LWIP_NETIF_HOSTNAME
static void dhcp_option_hostname(struct dhcp *dhcp, struct netif *netif);
#endif /* LWIP_NETIF_HOSTNAME */
/* always add the DHCP options trailer to end and pad */
static void dhcp_option_trailer(struct dhcp *dhcp);

/**
 * @brief 处理服务器发来的 DHCP NAK。
 *
 * @details 收到 NAK 说明请求的配置不被接受（例如在另一个网络上续租），按
 *          RFC 2131 3.2.3 节：关闭接口、清除 IP 地址/网关/掩码，把状态切换为
 *          DHCP_BACKING_OFF，然后立即重新发起发现流程。
 *
 * @param[in] netif 处于 DHCP 控制下的网络接口
 */
static void dhcp_handle_nak(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    LWIP_DEBUGF(
        DHCP_DEBUG | LWIP_DBG_TRACE,
        ("dhcp_handle_nak(netif=%p) %c%c%" U16_F "\n", (void *)netif, netif->name[0], netif->name[1], (u16_t)netif->num));
    /* Set the interface down since the address must no longer be used, as per RFC2131 */
    netif_set_down(netif);
    /* remove IP address from interface */
    netif_set_ipaddr(netif, IP_ADDR_ANY);
    netif_set_gw(netif, IP_ADDR_ANY);
    netif_set_netmask(netif, IP_ADDR_ANY);
    /* Change to a defined state */
    dhcp_set_state(dhcp, DHCP_BACKING_OFF);
    /* We can immediately restart discovery */
    dhcp_discover(netif);
}

#if DHCP_DOES_ARP_CHECK
/**
 * @brief 用 ARP 请求检查服务器给出的地址是否已被占用。
 *
 * @details 把状态置为 DHCP_CHECKING，对候选地址发起一次 ARP 查询（期望无人
 *          应答），已尝试次数加 1，并把请求超时设为 500ms 对应的细定时器 tick
 *          数。若超时前没有任何应答，dhcp_timeout() 会认为地址可用并绑定。
 *
 * @param[in] netif 处于 DHCP 控制下的网络接口
 */
static void dhcp_check(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    err_t        result;
    u16_t        msecs;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_check(netif=%p) %c%c\n", (void *)netif, (s16_t)netif->name[0], (s16_t)netif->name[1]));
    dhcp_set_state(dhcp, DHCP_CHECKING);
    /* create an ARP query for the offered IP address, expecting that no host
       responds, as the IP address should not be in use. */
    result = etharp_query(netif, &dhcp->offered_ip_addr, NULL);

    if (result != ERR_OK) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_WARNING, ("dhcp_check: could not perform ARP query\n"));
    }

    dhcp->tries++;
    msecs                 = 500;
    dhcp->request_timeout = (msecs + DHCP_FINE_TIMER_MSECS - 1) / DHCP_FINE_TIMER_MSECS;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_check(): set request timeout %" U16_F " msecs\n", msecs));
}
#endif /* DHCP_DOES_ARP_CHECK */

/**
 * @brief 记录服务器在 OFFER 中提供的配置。
 *
 * @details 若报文中带有服务器标识选项，则保存服务器地址、把报文的 yiaddr
 *          记录为候选地址，并调用 dhcp_select() 发送请求；缺少服务器标识时
 *          只打印严重级别日志并丢弃该 OFFER。
 *
 * @param[in] netif 处于 DHCP 控制下的网络接口
 */
static void dhcp_handle_offer(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    LWIP_DEBUGF(
        DHCP_DEBUG | LWIP_DBG_TRACE,
        ("dhcp_handle_offer(netif=%p) %c%c%" U16_F "\n", (void *)netif, netif->name[0], netif->name[1], (u16_t)netif->num));

    /* obtain the server address */
    if (dhcp_option_given(dhcp, DHCP_OPTION_IDX_SERVER_ID)) {
        ip4_addr_set_u32(&dhcp->server_ip_addr, htonl(dhcp_get_option_value(dhcp, DHCP_OPTION_IDX_SERVER_ID)));
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_STATE, ("dhcp_handle_offer(): server 0x%08" X32_F "\n", ip4_addr_get_u32(&dhcp->server_ip_addr)));
        /* remember offered address */
        ip_addr_copy(dhcp->offered_ip_addr, dhcp->msg_in->yiaddr);
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_STATE, ("dhcp_handle_offer(): offer for 0x%08" X32_F "\n", ip4_addr_get_u32(&dhcp->offered_ip_addr)));

        dhcp_select(netif);
    } else {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("dhcp_handle_offer(netif=%p) did not get server ID!\n", (void *)netif));
    }
}

/**
 * @brief 向选定的服务器发送 DHCPREQUEST 请求租约。
 *
 * @details 状态置为 DHCP_REQUESTING 后构造 DHCPREQUEST：携带最大报文长度、
 *          请求的 IP 地址、服务器标识，以及子网掩码/路由器/广播/DNS 的参数请求
 *          列表（可选带主机名），追加选项结束符并把 pbuf 裁剪到实际长度，然后
 *          广播到 DHCP_SERVER_PORT。无论发送是否成功，都会累加尝试次数，并按
 *          1s、2s、4s…（上限 60s）设置下一次重试的退避时间。
 *
 * @param[in] netif 处于 DHCP 控制下的网络接口
 *
 * @return 构造并发送成功返回 ERR_OK；分配报文失败返回 ERR_MEM
 */
static err_t dhcp_select(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    err_t        result;
    u16_t        msecs;

    LWIP_DEBUGF(
        DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_select(netif=%p) %c%c%" U16_F "\n", (void *)netif, netif->name[0], netif->name[1], (u16_t)netif->num));
    dhcp_set_state(dhcp, DHCP_REQUESTING);

    /* create and initialize the DHCP message header */
    result = dhcp_create_msg(netif, dhcp, DHCP_REQUEST);

    if (result == ERR_OK) {
        dhcp_option(dhcp, DHCP_OPTION_MAX_MSG_SIZE, DHCP_OPTION_MAX_MSG_SIZE_LEN);
        dhcp_option_short(dhcp, DHCP_MAX_MSG_LEN(netif));

        /* MUST request the offered IP address */
        dhcp_option(dhcp, DHCP_OPTION_REQUESTED_IP, 4);
        dhcp_option_long(dhcp, ntohl(ip4_addr_get_u32(&dhcp->offered_ip_addr)));

        dhcp_option(dhcp, DHCP_OPTION_SERVER_ID, 4);
        dhcp_option_long(dhcp, ntohl(ip4_addr_get_u32(&dhcp->server_ip_addr)));

        dhcp_option(dhcp, DHCP_OPTION_PARAMETER_REQUEST_LIST, 4 /*num options*/);
        dhcp_option_byte(dhcp, DHCP_OPTION_SUBNET_MASK);
        dhcp_option_byte(dhcp, DHCP_OPTION_ROUTER);
        dhcp_option_byte(dhcp, DHCP_OPTION_BROADCAST);
        dhcp_option_byte(dhcp, DHCP_OPTION_DNS_SERVER);

#if LWIP_NETIF_HOSTNAME
        dhcp_option_hostname(dhcp, netif);
#endif /* LWIP_NETIF_HOSTNAME */

        dhcp_option_trailer(dhcp);
        /* shrink the pbuf to the actual content length */
        pbuf_realloc(dhcp->p_out, sizeof(struct dhcp_msg) - DHCP_OPTIONS_LEN + dhcp->options_out_len);

        /* send broadcast to any DHCP server */
        udp_sendto_if(dhcp->pcb, dhcp->p_out, IP_ADDR_BROADCAST, DHCP_SERVER_PORT, netif);
        dhcp_delete_msg(dhcp);
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_select: REQUESTING\n"));
    } else {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_WARNING, ("dhcp_select: could not allocate DHCP request\n"));
    }

    dhcp->tries++;
    msecs                 = (dhcp->tries < 6 ? 1 << dhcp->tries : 60) * 1000;
    dhcp->request_timeout = (msecs + DHCP_FINE_TIMER_MSECS - 1) / DHCP_FINE_TIMER_MSECS;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_STATE, ("dhcp_select(): set request timeout %" U16_F " msecs\n", msecs));
    return result;
}

/**
 * @brief DHCP 粗粒度定时器（默认每 DHCP_COARSE_TIMER_SECS 秒调用一次）。
 *
 * @details 遍历所有接口，对绑定了 DHCP 的接口先递减 t2（重新绑定）计时器，
 *          减到 0 时调用 dhcp_t2_timeout()；否则再递减 t1（续租）计时器，减到
 *          0 时调用 dhcp_t1_timeout()。两个计时器都以 0 表示未启动。
 */
void dhcp_coarse_tmr()
{
    struct netif *netif = netif_list;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_coarse_tmr()\n"));

    /* iterate through all network interfaces */
    while (netif != NULL) {
        /* only act on DHCP configured interfaces */
        if (netif->dhcp != NULL) {
            /* timer is active (non zero), and triggers (zeroes) now? */
            if (netif->dhcp->t2_timeout-- == 1) {
                LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_coarse_tmr(): t2 timeout\n"));
                /* this clients' rebind timeout triggered */
                dhcp_t2_timeout(netif);
                /* timer is active (non zero), and triggers (zeroes) now */
            } else if (netif->dhcp->t1_timeout-- == 1) {
                LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_coarse_tmr(): t1 timeout\n"));
                /* this clients' renewal timeout triggered */
                dhcp_t1_timeout(netif);
            }
        }

        /* proceed to next netif */
        netif = netif->next;
    }
}

/**
 * @brief DHCP 细粒度定时器（默认每 DHCP_FINE_TIMER_MSECS 毫秒调用一次）。
 *
 * @details 遍历所有接口，对绑定了 DHCP 的接口递减 request_timeout；当它从 1
 *          减到 0 时说明本次请求或 ARP 检查超时，调用 dhcp_timeout() 推进状态机。
 */
void dhcp_fine_tmr()
{
    struct netif *netif = netif_list;

    /* loop through netif's */
    while (netif != NULL) {
        /* only act on DHCP configured interfaces */
        if (netif->dhcp != NULL) {
            /* timer is active (non zero), and is about to trigger now */
            if (netif->dhcp->request_timeout > 1) {
                netif->dhcp->request_timeout--;
            } else if (netif->dhcp->request_timeout == 1) {
                netif->dhcp->request_timeout--;
                /* { netif->dhcp->request_timeout == 0 } */
                LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_fine_tmr(): request timeout\n"));
                /* this client's request timeout triggered */
                dhcp_timeout(netif);
            }
        }

        /* proceed to next network interface */
        netif = netif->next;
    }
}

/**
 * @brief 请求或 ARP 检查超时后的状态机处理。
 *
 * @details 按当前状态分别处理：BACKING_OFF/SELECTING 重新发起发现；REQUESTING
 *          在尝试不超过 5 次时重发请求，否则释放租约并重新发现；CHECKING 在
 *          首次超时后再次 ARP 检查，第二次仍无应答则认为地址可用并绑定；
 *          RENEWING 重发续租请求（由 t2 兜底）；REBINDING 在尝试不超过 8 次时
 *          重发，否则释放并重新发现；REBOOTING 在尝试次数小于 REBOOT_TRIES 时
 *          重发，否则转为发现。
 *
 * @param[in] netif 处于 DHCP 控制下的网络接口
 */
static void dhcp_timeout(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_timeout()\n"));

    /* back-off period has passed, or server selection timed out */
    if ((dhcp->state == DHCP_BACKING_OFF) || (dhcp->state == DHCP_SELECTING)) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_timeout(): restarting discovery\n"));
        dhcp_discover(netif);
        /* receiving the requested lease timed out */
    } else if (dhcp->state == DHCP_REQUESTING) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_timeout(): REQUESTING, DHCP request timed out\n"));

        if (dhcp->tries <= 5) {
            dhcp_select(netif);
        } else {
            LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_timeout(): REQUESTING, releasing, restarting\n"));
            dhcp_release(netif);
            dhcp_discover(netif);
        }

#if DHCP_DOES_ARP_CHECK
        /* received no ARP reply for the offered address (which is good) */
    } else if (dhcp->state == DHCP_CHECKING) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_timeout(): CHECKING, ARP request timed out\n"));

        if (dhcp->tries <= 1) {
            dhcp_check(netif);
            /* no ARP replies on the offered address,
               looks like the IP address is indeed free */
        } else {
            /* bind the interface to the offered address */
            dhcp_bind(netif);
        }

#endif /* DHCP_DOES_ARP_CHECK */
    }
    /* did not get response to renew request? */
    else if (dhcp->state == DHCP_RENEWING) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_timeout(): RENEWING, DHCP request timed out\n"));
        /* just retry renewal */
        /* note that the rebind timer will eventually time-out if renew does not work */
        dhcp_renew(netif);
        /* did not get response to rebind request? */
    } else if (dhcp->state == DHCP_REBINDING) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_timeout(): REBINDING, DHCP request timed out\n"));

        if (dhcp->tries <= 8) {
            dhcp_rebind(netif);
        } else {
            LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_timeout(): RELEASING, DISCOVERING\n"));
            dhcp_release(netif);
            dhcp_discover(netif);
        }
    } else if (dhcp->state == DHCP_REBOOTING) {
        if (dhcp->tries < REBOOT_TRIES) {
            dhcp_reboot(netif);
        } else {
            dhcp_discover(netif);
        }
    }
}

/**
 * @brief 续租计时器（T1）到期处理。
 *
 * @details 当状态为 REQUESTING、BOUND 或 RENEWING 时调用 dhcp_renew() 发送续租
 *          请求；与 RFC 2131 略有不同，请求在 DHCP_RENEWING 状态下发出而非从
 *          DHCP_BOUND 发出。若续租始终失败，T2 计时器最终会触发重新绑定。
 *
 * @param[in] netif 处于 DHCP 控制下的网络接口
 */
static void dhcp_t1_timeout(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_STATE, ("dhcp_t1_timeout()\n"));

    if ((dhcp->state == DHCP_REQUESTING) || (dhcp->state == DHCP_BOUND) || (dhcp->state == DHCP_RENEWING)) {
        /* just retry to renew - note that the rebind timer (t2) will
         * eventually time-out if renew tries fail. */
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_t1_timeout(): must renew\n"));
        /* This slightly different to RFC2131: DHCPREQUEST will be sent from state
           DHCP_RENEWING, not DHCP_BOUND */
        dhcp_renew(netif);
    }
}

/**
 * @brief 重新绑定计时器（T2）到期处理。
 *
 * @details 当状态为 REQUESTING、BOUND 或 RENEWING 时调用 dhcp_rebind() 广播
 *          重新绑定请求；与 RFC 2131 略有不同，请求在 DHCP_REBINDING 状态下
 *          发出而非从 DHCP_BOUND 发出。
 *
 * @param[in] netif 处于 DHCP 控制下的网络接口
 */
static void dhcp_t2_timeout(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_t2_timeout()\n"));

    if ((dhcp->state == DHCP_REQUESTING) || (dhcp->state == DHCP_BOUND) || (dhcp->state == DHCP_RENEWING)) {
        /* just retry to rebind */
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_t2_timeout(): must rebind\n"));
        /* This slightly different to RFC2131: DHCPREQUEST will be sent from state
           DHCP_REBINDING, not DHCP_BOUND */
        dhcp_rebind(netif);
    }
}

/**
 * @brief 解析并保存 ACK 报文中的租约参数。
 *
 * @details 先清零子网掩码、网关（以及可选的启动服务器地址）等可能缺失的字段。
 *          若给出 lease time 则记录租期；T1 缺省取租期的一半，T2 缺省取整个
 *          租期。随后记录 yiaddr 作为本机地址、可选记录启动服务器地址，并按
 *          选项更新子网掩码（同时置 subnet_mask_given 标志）、默认网关，以及
 *          最多 DNS_MAX_SERVERS 个 DNS 服务器。
 *
 * @param[in] netif 处于 DHCP 控制下的网络接口
 */
static void dhcp_handle_ack(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
#if LWIP_DNS
    u8_t n;
#endif /* LWIP_DNS */

    /* clear options we might not get from the ACK */
    ip_addr_set_zero(&dhcp->offered_sn_mask);
    ip_addr_set_zero(&dhcp->offered_gw_addr);
#if LWIP_DHCP_BOOTP_FILE
    ip_addr_set_zero(&dhcp->offered_si_addr);
#endif /* LWIP_DHCP_BOOTP_FILE */

    /* lease time given? */
    if (dhcp_option_given(dhcp, DHCP_OPTION_IDX_LEASE_TIME)) {
        /* remember offered lease time */
        dhcp->offered_t0_lease = dhcp_get_option_value(dhcp, DHCP_OPTION_IDX_LEASE_TIME);
    }

    /* renewal period given? */
    if (dhcp_option_given(dhcp, DHCP_OPTION_IDX_T1)) {
        /* remember given renewal period */
        dhcp->offered_t1_renew = dhcp_get_option_value(dhcp, DHCP_OPTION_IDX_T1);
    } else {
        /* calculate safe periods for renewal */
        dhcp->offered_t1_renew = dhcp->offered_t0_lease / 2;
    }

    /* renewal period given? */
    if (dhcp_option_given(dhcp, DHCP_OPTION_IDX_T2)) {
        /* remember given rebind period */
        dhcp->offered_t2_rebind = dhcp_get_option_value(dhcp, DHCP_OPTION_IDX_T2);
    } else {
        /* calculate safe periods for rebinding */
        dhcp->offered_t2_rebind = dhcp->offered_t0_lease;
    }

    /* (y)our internet address */
    ip_addr_copy(dhcp->offered_ip_addr, dhcp->msg_in->yiaddr);

#if LWIP_DHCP_BOOTP_FILE
    /* copy boot server address,
       boot file name copied in dhcp_parse_reply if not overloaded */
    ip_addr_copy(dhcp->offered_si_addr, dhcp->msg_in->siaddr);
#endif /* LWIP_DHCP_BOOTP_FILE */

    /* subnet mask given? */
    if (dhcp_option_given(dhcp, DHCP_OPTION_IDX_SUBNET_MASK)) {
        /* remember given subnet mask */
        ip4_addr_set_u32(&dhcp->offered_sn_mask, htonl(dhcp_get_option_value(dhcp, DHCP_OPTION_IDX_SUBNET_MASK)));
        dhcp->subnet_mask_given = 1;
    } else {
        dhcp->subnet_mask_given = 0;
    }

    /* gateway router */
    if (dhcp_option_given(dhcp, DHCP_OPTION_IDX_ROUTER)) {
        ip4_addr_set_u32(&dhcp->offered_gw_addr, htonl(dhcp_get_option_value(dhcp, DHCP_OPTION_IDX_ROUTER)));
    }

#if LWIP_DNS
    /* DNS servers */
    n = 0;

    while (dhcp_option_given(dhcp, DHCP_OPTION_IDX_DNS_SERVER + n) && (n < DNS_MAX_SERVERS)) {
        ip_addr_t dns_addr;
        ip4_addr_set_u32(&dns_addr, htonl(dhcp_get_option_value(dhcp, DHCP_OPTION_IDX_DNS_SERVER + n)));
        dns_setserver(n, &dns_addr);
        n++;
    }

#endif /* LWIP_DNS */
}

/**
 * @brief 为网络接口绑定一个由调用者静态分配的 struct dhcp。
 *
 * @details 清零该结构后挂到 netif->dhcp 上，从而避免 dhcp_start() 使用
 *          mem_malloc() 动态分配。
 *
 * @param[in] netif 要绑定 DHCP 结构的网络接口
 * @param[in] dhcp  由应用分配、尚未初始化的 struct dhcp
 */
void dhcp_set_struct(struct netif *netif, struct dhcp *dhcp)
{
    LWIP_ASSERT("netif != NULL", netif != NULL);
    LWIP_ASSERT("dhcp != NULL", dhcp != NULL);
    LWIP_ASSERT("netif already has a struct dhcp set", netif->dhcp == NULL);

    /* clear data structure */
    memset(dhcp, 0, sizeof(struct dhcp));
    /* dhcp_set_state(&dhcp, DHCP_OFF); */
    netif->dhcp = dhcp;
}

/**
 * @brief 从网络接口上移除 DHCP 客户端结构并释放其内存。
 *
 * @details 若 netif->dhcp 非空则用 mem_free() 归还堆并置空。
 *
 * @param[in] netif 要移除 DHCP 结构的网络接口
 *
 * @note 只有通过 dhcp_start() 动态分配的结构才能用本函数释放；若结构来自
 *       dhcp_set_struct()（静态分配），调用本函数会把非堆内存交还堆，
 *       造成未定义行为。属代码现状，本批仅登记不改。
 */
void dhcp_cleanup(struct netif *netif)
{
    LWIP_ASSERT("netif != NULL", netif != NULL);

    if (netif->dhcp != NULL) {
        mem_free(netif->dhcp);
        netif->dhcp = NULL;
    }
}

/**
 * @brief 在接口上启动（或重启）DHCP 客户端。
 *
 * @details 先清除 NETIF_FLAG_DHCP 标志，校验接口支持以太网 ARP 且 MTU 不小于
 *          DHCP_MAX_MSG_LEN_MIN_REQUIRED。若尚未绑定 struct dhcp 则用
 *          mem_malloc() 分配；已绑定则删除旧 UDP pcb 并断言上次的发送/接收
 *          pbuf 已释放。随后清零结构、新建 pcb、开启广播选项、绑定 67 端口并
 *          连接到 68 端口、注册 dhcp_recv 回调，最后调用 dhcp_discover()。
 *          发现失败时调用 dhcp_stop() 释放资源并返回 ERR_MEM；成功则置上
 *          NETIF_FLAG_DHCP 标志。
 *
 * @param[in] netif 要启动 DHCP 的网络接口
 *
 * @return 成功返回 ERR_OK；netif 为空或不是 ARP 接口返回 ERR_ARG；MTU 过小或
 *         内存不足返回 ERR_MEM
 */
err_t dhcp_start(struct netif *netif)
{
    struct dhcp *dhcp;
    err_t        result = ERR_OK;

    LWIP_ERROR("netif != NULL", (netif != NULL), return ERR_ARG;);
    dhcp = netif->dhcp;
    LWIP_DEBUGF(
        DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
        ("dhcp_start(netif=%p) %c%c%" U16_F "\n", (void *)netif, netif->name[0], netif->name[1], (u16_t)netif->num));
    /* Remove the flag that says this netif is handled by DHCP,
       it is set when we succeeded starting. */
    netif->flags &= ~NETIF_FLAG_DHCP;

    /* check hwtype of the netif */
    if ((netif->flags & NETIF_FLAG_ETHARP) == 0) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_start(): No ETHARP netif\n"));
        return ERR_ARG;
    }

    /* check MTU of the netif */
    if (netif->mtu < DHCP_MAX_MSG_LEN_MIN_REQUIRED) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_start(): Cannot use this netif with DHCP: MTU is too small\n"));
        return ERR_MEM;
    }

    /* no DHCP client attached yet? */
    if (dhcp == NULL) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_start(): starting new DHCP client\n"));
        dhcp = (struct dhcp *)mem_malloc(sizeof(struct dhcp));

        if (dhcp == NULL) {
            LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_start(): could not allocate dhcp\n"));
            return ERR_MEM;
        }

        /* store this dhcp client in the netif */
        netif->dhcp = dhcp;
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_start(): allocated dhcp"));
        /* already has DHCP client attached */
    } else {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_start(): restarting DHCP configuration\n"));

        if (dhcp->pcb != NULL) {
            udp_remove(dhcp->pcb);
        }

        LWIP_ASSERT("pbuf p_out wasn't freed", dhcp->p_out == NULL);
        LWIP_ASSERT("reply wasn't freed", dhcp->msg_in == NULL);
    }

    /* clear data structure */
    memset(dhcp, 0, sizeof(struct dhcp));
    /* dhcp_set_state(&dhcp, DHCP_OFF); */
    /* allocate UDP PCB */
    dhcp->pcb = udp_new();

    if (dhcp->pcb == NULL) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_start(): could not obtain pcb\n"));
        return ERR_MEM;
    }

    ip_set_option(dhcp->pcb, SOF_BROADCAST);
    /* set up local and remote port for the pcb */
    udp_bind(dhcp->pcb, IP_ADDR_ANY, DHCP_CLIENT_PORT);
    udp_connect(dhcp->pcb, IP_ADDR_ANY, DHCP_SERVER_PORT);
    /* set up the recv callback and argument */
    udp_recv(dhcp->pcb, dhcp_recv, netif);
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_start(): starting DHCP configuration\n"));
    /* (re)start the DHCP negotiation */
    result = dhcp_discover(netif);

    if (result != ERR_OK) {
        /* free resources allocated above */
        dhcp_stop(netif);
        return ERR_MEM;
    }

    /* Set the flag that says this netif is handled by DHCP. */
    netif->flags |= NETIF_FLAG_DHCP;
    return result;
}

/**
 * @brief 用 DHCPINFORM 报文向服务器通告本机的手工配置。
 *
 * @details 在栈上构造一个临时 struct dhcp 并置为 DHCP_INFORM 状态；若接口已有
 *          pcb 则复用，否则新建 pcb、开启广播并绑定 67 端口。随后构造 INFORM
 *          报文，携带最大报文长度选项与结束符，裁剪长度后广播到
 *          DHCP_SERVER_PORT；最后释放临时报文，并在 pcb 是本次新建的情况下
 *          删除它。整个过程不修改接口地址，只是“告知”网络。
 *
 * @param[in] netif 要发送 INFORM 的网络接口
 */
void dhcp_inform(struct netif *netif)
{
    struct dhcp     dhcp;
    err_t           result = ERR_OK;
    struct udp_pcb *pcb;

    LWIP_ERROR("netif != NULL", (netif != NULL), return;);

    memset(&dhcp, 0, sizeof(struct dhcp));
    dhcp_set_state(&dhcp, DHCP_INFORM);

    if ((netif->dhcp != NULL) && (netif->dhcp->pcb != NULL)) {
        /* re-use existing pcb */
        pcb = netif->dhcp->pcb;
    } else {
        pcb = udp_new();

        if (pcb == NULL) {
            LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("dhcp_inform(): could not obtain pcb"));
            return;
        }

        dhcp.pcb = pcb;
        ip_set_option(dhcp.pcb, SOF_BROADCAST);
        udp_bind(dhcp.pcb, IP_ADDR_ANY, DHCP_CLIENT_PORT);
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_inform(): created new udp pcb\n"));
    }

    /* create and initialize the DHCP message header */
    result = dhcp_create_msg(netif, &dhcp, DHCP_INFORM);

    if (result == ERR_OK) {
        dhcp_option(&dhcp, DHCP_OPTION_MAX_MSG_SIZE, DHCP_OPTION_MAX_MSG_SIZE_LEN);
        dhcp_option_short(&dhcp, DHCP_MAX_MSG_LEN(netif));

        dhcp_option_trailer(&dhcp);

        pbuf_realloc(dhcp.p_out, sizeof(struct dhcp_msg) - DHCP_OPTIONS_LEN + dhcp.options_out_len);

        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_inform: INFORMING\n"));
        udp_sendto_if(pcb, dhcp.p_out, IP_ADDR_BROADCAST, DHCP_SERVER_PORT, netif);
        dhcp_delete_msg(&dhcp);
    } else {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("dhcp_inform: could not allocate DHCP request\n"));
    }

    if (dhcp.pcb != NULL) {
        /* otherwise, the existing pcb was used */
        udp_remove(dhcp.pcb);
    }
}

/**
 * @brief 网络配置变化时的处理。
 *
 * @details 未绑定 DHCP 时直接返回。处于 REBINDING、RENEWING、BOUND 或
 *          REBOOTING 状态时关闭接口、清零尝试次数并进入 REBOOTING 以验证地址
 *          是否仍然有效；处于 DHCP_OFF 时保持关闭；其他状态清零尝试次数，必要
 *          时停止 AutoIP 协作，然后重新发起发现。
 *
 * @param[in] netif 网络配置发生变化的接口
 */
void dhcp_network_changed(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;

    if (!dhcp) {
        return;
    }

    switch (dhcp->state) {
        case DHCP_REBINDING:
        case DHCP_RENEWING:
        case DHCP_BOUND:
        case DHCP_REBOOTING:
            netif_set_down(netif);
            dhcp->tries = 0;
            dhcp_reboot(netif);
            break;

        case DHCP_OFF:
            /* stay off */
            break;

        default:
            dhcp->tries = 0;
#if LWIP_DHCP_AUTOIP_COOP

            if (dhcp->autoip_coop_state == DHCP_AUTOIP_COOP_STATE_ON) {
                autoip_stop(netif);
                dhcp->autoip_coop_state = DHCP_AUTOIP_COOP_STATE_OFF;
            }

#endif /* LWIP_DHCP_AUTOIP_COOP */
            dhcp_discover(netif);
            break;
    }
}

#if DHCP_DOES_ARP_CHECK
/**
 * @brief 把收到的 ARP 应答与候选地址比对。
 *
 * @details 仅当接口处于 DHCP_CHECKING 状态且应答中的地址等于服务器提供的
 *          地址时，说明该地址已被其他主机占用，调用 dhcp_decline() 拒绝租约。
 *
 * @param[in] netif 收到 ARP 应答的网络接口
 * @param[in] addr  应答中携带的 IP 地址
 */
void dhcp_arp_reply(struct netif *netif, ip_addr_t *addr)
{
    LWIP_ERROR("netif != NULL", (netif != NULL), return;);
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_arp_reply()\n"));

    /* is a DHCP client doing an ARP check? */
    if ((netif->dhcp != NULL) && (netif->dhcp->state == DHCP_CHECKING)) {
        LWIP_DEBUGF(
            DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_arp_reply(): CHECKING, arp reply for 0x%08" X32_F "\n", ip4_addr_get_u32(addr)));

        /* did a host respond with the address we
           were offered by the DHCP server? */
        if (ip_addr_cmp(addr, &netif->dhcp->offered_ip_addr)) {
            /* we will not accept the offered address */
            LWIP_DEBUGF(
                DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE | LWIP_DBG_LEVEL_WARNING,
                ("dhcp_arp_reply(): arp reply matched with offered address, declining\n"));
            dhcp_decline(netif);
        }
    }
}

/**
 * @brief 拒绝服务器提供的租约。
 *
 * @details 把状态置为 DHCP_BACKING_OFF，构造 DHCPDECLINE 报文（携带被拒绝的
 *          地址），按 RFC 2131 4.4.4 节以广播方式发往 DHCP_SERVER_PORT，然后
 *          释放报文；最后累加尝试次数并把超时设为 10 秒。
 *
 * @param[in] netif 处于 DHCP 控制下的网络接口
 *
 * @return 构造并发送成功返回 ERR_OK；分配报文失败返回 ERR_MEM
 */
static err_t dhcp_decline(struct netif *netif)
{
    struct dhcp *dhcp   = netif->dhcp;
    err_t        result = ERR_OK;
    u16_t        msecs;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_decline()\n"));
    dhcp_set_state(dhcp, DHCP_BACKING_OFF);
    /* create and initialize the DHCP message header */
    result = dhcp_create_msg(netif, dhcp, DHCP_DECLINE);

    if (result == ERR_OK) {
        dhcp_option(dhcp, DHCP_OPTION_REQUESTED_IP, 4);
        dhcp_option_long(dhcp, ntohl(ip4_addr_get_u32(&dhcp->offered_ip_addr)));

        dhcp_option_trailer(dhcp);
        /* resize pbuf to reflect true size of options */
        pbuf_realloc(dhcp->p_out, sizeof(struct dhcp_msg) - DHCP_OPTIONS_LEN + dhcp->options_out_len);

        /* per section 4.4.4, broadcast DECLINE messages */
        udp_sendto_if(dhcp->pcb, dhcp->p_out, IP_ADDR_BROADCAST, DHCP_SERVER_PORT, netif);
        dhcp_delete_msg(dhcp);
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_decline: BACKING OFF\n"));
    } else {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("dhcp_decline: could not allocate DHCP request\n"));
    }

    dhcp->tries++;
    msecs                 = 10 * 1000;
    dhcp->request_timeout = (msecs + DHCP_FINE_TIMER_MSECS - 1) / DHCP_FINE_TIMER_MSECS;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_decline(): set request timeout %" U16_F " msecs\n", msecs));
    return result;
}
#endif /* DHCP_DOES_ARP_CHECK */

/**
 * @brief 广播 DHCPDISCOVER 以寻找可用的 DHCP 服务器。
 *
 * @details 先把候选地址清为任意地址、状态置为 DHCP_SELECTING，构造 DISCOVER
 *          报文（携带最大报文长度与参数请求列表），追加结束符、裁剪长度后广播
 *          到 DHCP_SERVER_PORT 并释放报文。随后累加尝试次数：达到
 *          LWIP_DHCP_AUTOIP_COOP_TRIES 且 AutoIP 协作尚未开启时启动 AutoIP；
 *          并按 1s、2s、4s…（上限 60s）设置重试退避时间。
 *
 * @param[in] netif 处于 DHCP 控制下的网络接口
 *
 * @return 构造并发送成功返回 ERR_OK；分配报文失败返回 ERR_MEM
 */
static err_t dhcp_discover(struct netif *netif)
{
    struct dhcp *dhcp   = netif->dhcp;
    err_t        result = ERR_OK;
    u16_t        msecs;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_discover()\n"));
    ip_addr_set_any(&dhcp->offered_ip_addr);
    dhcp_set_state(dhcp, DHCP_SELECTING);
    /* create and initialize the DHCP message header */
    result = dhcp_create_msg(netif, dhcp, DHCP_DISCOVER);

    if (result == ERR_OK) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_discover: making request\n"));

        dhcp_option(dhcp, DHCP_OPTION_MAX_MSG_SIZE, DHCP_OPTION_MAX_MSG_SIZE_LEN);
        dhcp_option_short(dhcp, DHCP_MAX_MSG_LEN(netif));

        dhcp_option(dhcp, DHCP_OPTION_PARAMETER_REQUEST_LIST, 4 /*num options*/);
        dhcp_option_byte(dhcp, DHCP_OPTION_SUBNET_MASK);
        dhcp_option_byte(dhcp, DHCP_OPTION_ROUTER);
        dhcp_option_byte(dhcp, DHCP_OPTION_BROADCAST);
        dhcp_option_byte(dhcp, DHCP_OPTION_DNS_SERVER);

        dhcp_option_trailer(dhcp);

        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_discover: realloc()ing\n"));
        pbuf_realloc(dhcp->p_out, sizeof(struct dhcp_msg) - DHCP_OPTIONS_LEN + dhcp->options_out_len);

        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_discover: sendto(DISCOVER, IP_ADDR_BROADCAST, DHCP_SERVER_PORT)\n"));
        udp_sendto_if(dhcp->pcb, dhcp->p_out, IP_ADDR_BROADCAST, DHCP_SERVER_PORT, netif);
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_discover: deleting()ing\n"));
        dhcp_delete_msg(dhcp);
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_discover: SELECTING\n"));
    } else {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("dhcp_discover: could not allocate DHCP request\n"));
    }

    dhcp->tries++;
#if LWIP_DHCP_AUTOIP_COOP

    if (dhcp->tries >= LWIP_DHCP_AUTOIP_COOP_TRIES && dhcp->autoip_coop_state == DHCP_AUTOIP_COOP_STATE_OFF) {
        dhcp->autoip_coop_state = DHCP_AUTOIP_COOP_STATE_ON;
        autoip_start(netif);
    }

#endif /* LWIP_DHCP_AUTOIP_COOP */
    msecs                 = (dhcp->tries < 6 ? 1 << dhcp->tries : 60) * 1000;
    dhcp->request_timeout = (msecs + DHCP_FINE_TIMER_MSECS - 1) / DHCP_FINE_TIMER_MSECS;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_discover(): set request timeout %" U16_F " msecs\n", msecs));
    return result;
}

/**
 * @brief 把接口绑定到服务器提供的地址并启动租约计时。
 *
 * @details 若 T1 不是 0xffffffff（表示无穷），把续租时间换算成粗定时器 tick
 *          数（四舍五入，上限 0xffff，最小 1）；T2 同理。若 T1 不小于 T2 且
 *          T2 有效，则关闭 T1，避免两个计时器同时到期。随后确定子网掩码：
 *          服务器给出则使用，否则按地址类别选择 A/B/C 类默认掩码；网关未给出
 *          时取本网段第一个主机地址。必要时停止 AutoIP 协作，最后设置接口的
 *          IP 地址、掩码、网关，启用接口并把状态置为 DHCP_BOUND。
 *
 * @param[in] netif 要绑定到所提供地址的网络接口
 */
static void dhcp_bind(struct netif *netif)
{
    u32_t        timeout;
    struct dhcp *dhcp;
    ip_addr_t    sn_mask, gw_addr;
    LWIP_ERROR("dhcp_bind: netif != NULL", (netif != NULL), return;);
    dhcp = netif->dhcp;
    LWIP_ERROR("dhcp_bind: dhcp != NULL", (dhcp != NULL), return;);
    LWIP_DEBUGF(
        DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_bind(netif=%p) %c%c%" U16_F "\n", (void *)netif, netif->name[0], netif->name[1], (u16_t)netif->num));

    /* temporary DHCP lease? */
    if (dhcp->offered_t1_renew != 0xffffffffUL) {
        /* set renewal period timer */
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_bind(): t1 renewal timer %" U32_F " secs\n", dhcp->offered_t1_renew));
#if 0
        timeout = (dhcp->offered_t1_renew + DHCP_COARSE_TIMER_SECS / 2) / DHCP_COARSE_TIMER_SECS;
#else
        timeout = (dhcp->offered_t1_renew + DHCP_COARSE_TIMER_SECS / 2);
        timeout = udiv32(timeout, DHCP_COARSE_TIMER_SECS);
#endif

        if (timeout > 0xffff) {
            timeout = 0xffff;
        }

        dhcp->t1_timeout = (u16_t)timeout;

        if (dhcp->t1_timeout == 0) {
            dhcp->t1_timeout = 1;
        }

        LWIP_DEBUGF(
            DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_bind(): set request timeout %" U32_F " msecs\n", dhcp->offered_t1_renew * 1000));
    }

    /* set renewal period timer */
    if (dhcp->offered_t2_rebind != 0xffffffffUL) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_bind(): t2 rebind timer %" U32_F " secs\n", dhcp->offered_t2_rebind));
#if 0
        timeout = (dhcp->offered_t2_rebind + DHCP_COARSE_TIMER_SECS / 2) / DHCP_COARSE_TIMER_SECS;
#else
        timeout = (dhcp->offered_t2_rebind + DHCP_COARSE_TIMER_SECS / 2);
        timeout = udiv32(timeout, DHCP_COARSE_TIMER_SECS);
#endif

        if (timeout > 0xffff) {
            timeout = 0xffff;
        }

        dhcp->t2_timeout = (u16_t)timeout;

        if (dhcp->t2_timeout == 0) {
            dhcp->t2_timeout = 1;
        }

        LWIP_DEBUGF(
            DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_bind(): set request timeout %" U32_F " msecs\n", dhcp->offered_t2_rebind * 1000));
    }

    /* If we have sub 1 minute lease, t2 and t1 will kick in at the same time. */
    if ((dhcp->t1_timeout >= dhcp->t2_timeout) && (dhcp->t2_timeout > 0)) {
        dhcp->t1_timeout = 0;
    }

    if (dhcp->subnet_mask_given) {
        /* copy offered network mask */
        ip_addr_copy(sn_mask, dhcp->offered_sn_mask);
    } else {
        /* subnet mask not given, choose a safe subnet mask given the network class */
        u8_t first_octet = ip4_addr1(&dhcp->offered_ip_addr);

        if (first_octet <= 127) {
            ip4_addr_set_u32(&sn_mask, PP_HTONL(0xff000000UL));
        } else if (first_octet >= 192) {
            ip4_addr_set_u32(&sn_mask, PP_HTONL(0xffffff00UL));
        } else {
            ip4_addr_set_u32(&sn_mask, PP_HTONL(0xffff0000UL));
        }
    }

    ip_addr_copy(gw_addr, dhcp->offered_gw_addr);

    /* gateway address not given? */
    if (ip_addr_isany(&gw_addr)) {
        /* copy network address */
        ip_addr_get_network(&gw_addr, &dhcp->offered_ip_addr, &sn_mask);
        /* use first host address on network as gateway */
        ip4_addr_set_u32(&gw_addr, ip4_addr_get_u32(&gw_addr) | PP_HTONL(0x00000001UL));
    }

#if LWIP_DHCP_AUTOIP_COOP

    if (dhcp->autoip_coop_state == DHCP_AUTOIP_COOP_STATE_ON) {
        autoip_stop(netif);
        dhcp->autoip_coop_state = DHCP_AUTOIP_COOP_STATE_OFF;
    }

#endif /* LWIP_DHCP_AUTOIP_COOP */

    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_STATE, ("dhcp_bind(): IP: 0x%08" X32_F "\n", ip4_addr_get_u32(&dhcp->offered_ip_addr)));
    netif_set_ipaddr(netif, &dhcp->offered_ip_addr);
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_STATE, ("dhcp_bind(): SN: 0x%08" X32_F "\n", ip4_addr_get_u32(&sn_mask)));
    netif_set_netmask(netif, &sn_mask);
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_STATE, ("dhcp_bind(): GW: 0x%08" X32_F "\n", ip4_addr_get_u32(&gw_addr)));
    netif_set_gw(netif, &gw_addr);
    /* bring the interface up */
    netif_set_up(netif);
    /* netif is now bound to DHCP leased address */
    dhcp_set_state(dhcp, DHCP_BOUND);
}

/**
 * @brief 在已绑定的服务器上续租现有地址。
 *
 * @details 状态置为 DHCP_RENEWING 后构造 DHCPREQUEST（仅携带最大报文长度与
 *          可选主机名，不携带请求地址与服务器标识），追加结束符、裁剪长度后
 *          单播到当前服务器地址，然后释放报文。累加尝试次数并按
 *          2s×次数（上限 20s）设置重试退避时间。
 *
 * @param[in] netif 需要续租的网络接口
 *
 * @return 构造并发送成功返回 ERR_OK；分配报文失败返回 ERR_MEM
 */
err_t dhcp_renew(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    err_t        result;
    u16_t        msecs;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_renew()\n"));
    dhcp_set_state(dhcp, DHCP_RENEWING);

    /* create and initialize the DHCP message header */
    result = dhcp_create_msg(netif, dhcp, DHCP_REQUEST);

    if (result == ERR_OK) {
        dhcp_option(dhcp, DHCP_OPTION_MAX_MSG_SIZE, DHCP_OPTION_MAX_MSG_SIZE_LEN);
        dhcp_option_short(dhcp, DHCP_MAX_MSG_LEN(netif));

#if 0
        dhcp_option(dhcp, DHCP_OPTION_REQUESTED_IP, 4);
        dhcp_option_long(dhcp, ntohl(dhcp->offered_ip_addr.addr));
#endif

#if 0
        dhcp_option(dhcp, DHCP_OPTION_SERVER_ID, 4);
        dhcp_option_long(dhcp, ntohl(dhcp->server_ip_addr.addr));
#endif

#if LWIP_NETIF_HOSTNAME
        dhcp_option_hostname(dhcp, netif);
#endif /* LWIP_NETIF_HOSTNAME */

        /* append DHCP message trailer */
        dhcp_option_trailer(dhcp);

        pbuf_realloc(dhcp->p_out, sizeof(struct dhcp_msg) - DHCP_OPTIONS_LEN + dhcp->options_out_len);

        udp_sendto_if(dhcp->pcb, dhcp->p_out, &dhcp->server_ip_addr, DHCP_SERVER_PORT, netif);
        dhcp_delete_msg(dhcp);

        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_renew: RENEWING\n"));
    } else {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("dhcp_renew: could not allocate DHCP request\n"));
    }

    dhcp->tries++;
    /* back-off on retries, but to a maximum of 20 seconds */
    msecs                 = dhcp->tries < 10 ? dhcp->tries * 2000 : 20 * 1000;
    dhcp->request_timeout = (msecs + DHCP_FINE_TIMER_MSECS - 1) / DHCP_FINE_TIMER_MSECS;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_renew(): set request timeout %" U16_F " msecs\n", msecs));
    return result;
}

/**
 * @brief 向任意 DHCP 服务器广播重新绑定请求。
 *
 * @details 状态置为 DHCP_REBINDING 后构造 DHCPREQUEST（携带最大报文长度与
 *          可选主机名），追加结束符、裁剪长度后广播到 DHCP_SERVER_PORT，然后
 *          释放报文。累加尝试次数并按 1s×次数（上限 10s）设置重试退避时间。
 *
 * @param[in] netif 需要重新绑定的网络接口
 *
 * @return 构造并发送成功返回 ERR_OK；分配报文失败返回 ERR_MEM
 */
static err_t dhcp_rebind(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    err_t        result;
    u16_t        msecs;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_rebind()\n"));
    dhcp_set_state(dhcp, DHCP_REBINDING);

    /* create and initialize the DHCP message header */
    result = dhcp_create_msg(netif, dhcp, DHCP_REQUEST);

    if (result == ERR_OK) {
        dhcp_option(dhcp, DHCP_OPTION_MAX_MSG_SIZE, DHCP_OPTION_MAX_MSG_SIZE_LEN);
        dhcp_option_short(dhcp, DHCP_MAX_MSG_LEN(netif));

#if LWIP_NETIF_HOSTNAME
        dhcp_option_hostname(dhcp, netif);
#endif /* LWIP_NETIF_HOSTNAME */

#if 0
        dhcp_option(dhcp, DHCP_OPTION_REQUESTED_IP, 4);
        dhcp_option_long(dhcp, ntohl(dhcp->offered_ip_addr.addr));

        dhcp_option(dhcp, DHCP_OPTION_SERVER_ID, 4);
        dhcp_option_long(dhcp, ntohl(dhcp->server_ip_addr.addr));
#endif

        dhcp_option_trailer(dhcp);

        pbuf_realloc(dhcp->p_out, sizeof(struct dhcp_msg) - DHCP_OPTIONS_LEN + dhcp->options_out_len);

        /* broadcast to server */
        udp_sendto_if(dhcp->pcb, dhcp->p_out, IP_ADDR_BROADCAST, DHCP_SERVER_PORT, netif);
        dhcp_delete_msg(dhcp);
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_rebind: REBINDING\n"));
    } else {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("dhcp_rebind: could not allocate DHCP request\n"));
    }

    dhcp->tries++;
    msecs                 = dhcp->tries < 10 ? dhcp->tries * 1000 : 10 * 1000;
    dhcp->request_timeout = (msecs + DHCP_FINE_TIMER_MSECS - 1) / DHCP_FINE_TIMER_MSECS;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_rebind(): set request timeout %" U16_F " msecs\n", msecs));
    return result;
}

/**
 * @brief 进入 REBOOTING 状态以验证现有租约是否仍然有效。
 *
 * @details 状态置为 DHCP_REBOOTING 后构造 DHCPREQUEST，携带 576 的最大报文
 *          长度和当前候选地址，追加结束符、裁剪长度后广播到 DHCP_SERVER_PORT
 *          再释放报文。累加尝试次数并按 1s×次数（上限 10s）设置重试退避时间。
 *
 * @param[in] netif 需要重新验证租约的网络接口
 *
 * @return 构造并发送成功返回 ERR_OK；分配报文失败返回 ERR_MEM
 */
static err_t dhcp_reboot(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    err_t        result;
    u16_t        msecs;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_reboot()\n"));
    dhcp_set_state(dhcp, DHCP_REBOOTING);

    /* create and initialize the DHCP message header */
    result = dhcp_create_msg(netif, dhcp, DHCP_REQUEST);

    if (result == ERR_OK) {
        dhcp_option(dhcp, DHCP_OPTION_MAX_MSG_SIZE, DHCP_OPTION_MAX_MSG_SIZE_LEN);
        dhcp_option_short(dhcp, 576);

        dhcp_option(dhcp, DHCP_OPTION_REQUESTED_IP, 4);
        dhcp_option_long(dhcp, ntohl(ip4_addr_get_u32(&dhcp->offered_ip_addr)));

        dhcp_option_trailer(dhcp);

        pbuf_realloc(dhcp->p_out, sizeof(struct dhcp_msg) - DHCP_OPTIONS_LEN + dhcp->options_out_len);

        /* broadcast to server */
        udp_sendto_if(dhcp->pcb, dhcp->p_out, IP_ADDR_BROADCAST, DHCP_SERVER_PORT, netif);
        dhcp_delete_msg(dhcp);
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_reboot: REBOOTING\n"));
    } else {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("dhcp_reboot: could not allocate DHCP request\n"));
    }

    dhcp->tries++;
    msecs                 = dhcp->tries < 10 ? dhcp->tries * 1000 : 10 * 1000;
    dhcp->request_timeout = (msecs + DHCP_FINE_TIMER_MSECS - 1) / DHCP_FINE_TIMER_MSECS;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_reboot(): set request timeout %" U16_F " msecs\n", msecs));
    return result;
}

/**
 * @brief 释放当前租约并让 DHCP 客户端回到空闲状态。
 *
 * @details 状态置为 DHCP_OFF，清除服务器地址、候选地址、掩码、网关与各租期
 *          字段；随后构造 DHCPRELEASE 并广播发送，最后关闭接口并清除 IP 地址、
 *          网关与掩码。无论发送成功与否都会累加尝试次数并设置超时。
 *
 * @param[in] netif 要释放租约的网络接口
 *
 * @return 构造并发送成功返回 ERR_OK；分配报文失败返回 ERR_MEM
 *
 * @note 函数在构造报文之前就把 server_ip_addr 清零，随后又把该（此时为
 *       0.0.0.0 的）地址作为 RELEASE 报文的目的地址，且 dhcp_create_msg()
 *       不会为 RELEASE 填写 ciaddr；因此释放报文既发不到原服务器，也不符合
 *       RFC 2131 对 ciaddr 的要求。属代码现状，本批仅登记不改。
 */
err_t dhcp_release(struct netif *netif)
{
    struct dhcp *dhcp = netif->dhcp;
    err_t        result;
    u16_t        msecs;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_release()\n"));

    /* idle DHCP client */
    dhcp_set_state(dhcp, DHCP_OFF);
    /* clean old DHCP offer */
    ip_addr_set_zero(&dhcp->server_ip_addr);
    ip_addr_set_zero(&dhcp->offered_ip_addr);
    ip_addr_set_zero(&dhcp->offered_sn_mask);
    ip_addr_set_zero(&dhcp->offered_gw_addr);
#if LWIP_DHCP_BOOTP_FILE
    ip_addr_set_zero(&dhcp->offered_si_addr);
#endif /* LWIP_DHCP_BOOTP_FILE */
    dhcp->offered_t0_lease = dhcp->offered_t1_renew = dhcp->offered_t2_rebind = 0;

    /* create and initialize the DHCP message header */
    result                                                                    = dhcp_create_msg(netif, dhcp, DHCP_RELEASE);

    if (result == ERR_OK) {
        dhcp_option_trailer(dhcp);

        pbuf_realloc(dhcp->p_out, sizeof(struct dhcp_msg) - DHCP_OPTIONS_LEN + dhcp->options_out_len);

        udp_sendto_if(dhcp->pcb, dhcp->p_out, &dhcp->server_ip_addr, DHCP_SERVER_PORT, netif);
        dhcp_delete_msg(dhcp);
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_release: RELEASED, DHCP_OFF\n"));
    } else {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("dhcp_release: could not allocate DHCP request\n"));
    }

    dhcp->tries++;
    msecs                 = dhcp->tries < 10 ? dhcp->tries * 1000 : 10 * 1000;
    dhcp->request_timeout = (msecs + DHCP_FINE_TIMER_MSECS - 1) / DHCP_FINE_TIMER_MSECS;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("dhcp_release(): set request timeout %" U16_F " msecs\n", msecs));
    /* bring the interface down */
    netif_set_down(netif);
    /* remove IP address from interface */
    netif_set_ipaddr(netif, IP_ADDR_ANY);
    netif_set_gw(netif, IP_ADDR_ANY);
    netif_set_netmask(netif, IP_ADDR_ANY);

    return result;
}

/**
 * @brief 从接口上移除 DHCP 客户端。
 *
 * @details 清除 NETIF_FLAG_DHCP 标志；若接口绑定了 struct dhcp，则在启用
 *          AutoIP 协作且处于开启状态时先停止 AutoIP，删除 UDP pcb 并置空，
 *          断言接收报文已释放，最后把状态置为 DHCP_OFF。struct dhcp 本身不在
 *          此释放。
 *
 * @param[in] netif 要停止 DHCP 的网络接口
 */
void dhcp_stop(struct netif *netif)
{
    struct dhcp *dhcp;
    LWIP_ERROR("dhcp_stop: netif != NULL", (netif != NULL), return;);
    dhcp = netif->dhcp;
    /* Remove the flag that says this netif is handled by DHCP. */
    netif->flags &= ~NETIF_FLAG_DHCP;

    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_stop()\n"));

    /* netif is DHCP configured? */
    if (dhcp != NULL) {
#if LWIP_DHCP_AUTOIP_COOP

        if (dhcp->autoip_coop_state == DHCP_AUTOIP_COOP_STATE_ON) {
            autoip_stop(netif);
            dhcp->autoip_coop_state = DHCP_AUTOIP_COOP_STATE_OFF;
        }

#endif /* LWIP_DHCP_AUTOIP_COOP */

        if (dhcp->pcb != NULL) {
            udp_remove(dhcp->pcb);
            dhcp->pcb = NULL;
        }

        LWIP_ASSERT("reply wasn't freed", dhcp->msg_in == NULL);
        dhcp_set_state(dhcp, DHCP_OFF);
    }
}

/**
 * @brief 设置 DHCP 客户端状态，状态变化时复位重试计数。
 *
 * @details 仅当新状态与当前状态不同时才写入，并同时把 tries 与
 *          request_timeout 清零；状态不变时保持原有计数。
 *
 * @param[in] dhcp      要更新状态的 DHCP 结构
 * @param[in] new_state 目标状态
 */
static void dhcp_set_state(struct dhcp *dhcp, u8_t new_state)
{
    if (new_state != dhcp->state) {
        dhcp->state           = new_state;
        dhcp->tries           = 0;
        dhcp->request_timeout = 0;
    }
}

/**
 * @brief 向待发送的 DHCP 报文中追加一个选项的类型与长度字段。
 *
 * @details 依次写入 option_type 与 option_len 并前移 options_out_len，写入前
 *          断言选项区仍有足够空间。
 *
 * @param[in] dhcp        待填充的 DHCP 结构
 * @param[in] option_type DHCP 选项号
 * @param[in] option_len  该选项值的字节长度
 */
static void dhcp_option(struct dhcp *dhcp, u8_t option_type, u8_t option_len)
{
    LWIP_ASSERT(
        "dhcp_option: dhcp->options_out_len + 2 + option_len <= DHCP_OPTIONS_LEN", dhcp->options_out_len + 2U + option_len <= DHCP_OPTIONS_LEN);
    dhcp->msg_out->options[dhcp->options_out_len++] = option_type;
    dhcp->msg_out->options[dhcp->options_out_len++] = option_len;
}

/**
 * @brief 向待发送的 DHCP 选项区追加一个字节。
 *
 * @details 写入 value 并前移 options_out_len，写入前断言未超出选项区容量。
 *
 * @param[in] dhcp  待填充的 DHCP 结构
 * @param[in] value 要写入的字节
 */
static void dhcp_option_byte(struct dhcp *dhcp, u8_t value)
{
    LWIP_ASSERT("dhcp_option_byte: dhcp->options_out_len < DHCP_OPTIONS_LEN", dhcp->options_out_len < DHCP_OPTIONS_LEN);
    dhcp->msg_out->options[dhcp->options_out_len++] = value;
}

/**
 * @brief 以网络字节序向选项区追加一个 16 位值。
 *
 * @details 先写高字节再写低字节，共占用 2 字节并前移 options_out_len。
 *
 * @param[in] dhcp  待填充的 DHCP 结构
 * @param[in] value 要写入的 16 位值（主机字节序）
 */
static void dhcp_option_short(struct dhcp *dhcp, u16_t value)
{
    LWIP_ASSERT("dhcp_option_short: dhcp->options_out_len + 2 <= DHCP_OPTIONS_LEN", dhcp->options_out_len + 2U <= DHCP_OPTIONS_LEN);
    dhcp->msg_out->options[dhcp->options_out_len++] = (u8_t)((value & 0xff00U) >> 8);
    dhcp->msg_out->options[dhcp->options_out_len++] = (u8_t)(value & 0x00ffU);
}

/**
 * @brief 以网络字节序向选项区追加一个 32 位值。
 *
 * @details 依次写入最高到最低的 4 个字节并前移 options_out_len，写入前断言
 *          剩余空间足够。
 *
 * @param[in] dhcp  待填充的 DHCP 结构
 * @param[in] value 要写入的 32 位值（主机字节序）
 */
static void dhcp_option_long(struct dhcp *dhcp, u32_t value)
{
    LWIP_ASSERT("dhcp_option_long: dhcp->options_out_len + 4 <= DHCP_OPTIONS_LEN", dhcp->options_out_len + 4U <= DHCP_OPTIONS_LEN);
    dhcp->msg_out->options[dhcp->options_out_len++] = (u8_t)((value & 0xff000000UL) >> 24);
    dhcp->msg_out->options[dhcp->options_out_len++] = (u8_t)((value & 0x00ff0000UL) >> 16);
    dhcp->msg_out->options[dhcp->options_out_len++] = (u8_t)((value & 0x0000ff00UL) >> 8);
    dhcp->msg_out->options[dhcp->options_out_len++] = (u8_t)((value & 0x000000ffUL));
}

#if LWIP_NETIF_HOSTNAME

/**
 * @brief 把接口主机名作为 DHCP 选项追加到报文中。
 *
 * @details 接口未设置主机名或名字为空时什么都不做；否则按选项区剩余空间
 *          （预留选项头 2 字节与结束符 1 字节）截断长度，写入 HOSTNAME 选项
 *          及其内容。
 *
 * @param[in] dhcp  待填充的 DHCP 结构
 * @param[in] netif 提供 hostname 字段的网络接口
 */
static void dhcp_option_hostname(struct dhcp *dhcp, struct netif *netif)
{
    if (netif->hostname != NULL) {
        size_t namelen = strlen(netif->hostname);

        if (namelen > 0) {
            u8_t        len;
            const char *p         = netif->hostname;
            /* Shrink len to available bytes (need 2 bytes for OPTION_HOSTNAME
               and 1 byte for trailer) */
            size_t      available = DHCP_OPTIONS_LEN - dhcp->options_out_len - 3;
            LWIP_ASSERT("DHCP: hostname is too long!", namelen <= available);
            len = LWIP_MIN(namelen, available);
            dhcp_option(dhcp, DHCP_OPTION_HOSTNAME, len);

            while (len--) {
                dhcp_option_byte(dhcp, *p++);
            }
        }
    }
}
#endif /* LWIP_NETIF_HOSTNAME */

/**
 * @brief 展开 DHCP 报文中的选项并保存到全局选项表。
 *
 * @details 先清空已解析选项标志，确认第一个 pbuf 至少包含到 chaddr 字段。
 *          从 DHCP_OPTIONS_OFS 开始沿 pbuf 链扫描“类型-长度-值”三元组：
 *          PAD 只占 1 字节；已知选项校验长度后解码为 u32（多值选项如 DNS
 *          服务器按 4 字节逐个展开并转为网络字节序保存），未知选项按长度跳过。
 *          若遇到 OVERLOAD 选项，则按 RFC 2131 4.1 节先解析 file 字段再解析
 *          sname 字段。开启 LWIP_DHCP_BOOTP_FILE 时对 ACK 报文额外复制启动
 *          文件名。重复出现的选项只保留第一次的值。
 *
 * @param[in] dhcp DHCP 控制结构，解析结果写入其选项表
 * @param[in] p    收到的 DHCP 报文
 *
 * @return 解析完成返回 ERR_OK；报文过短返回 ERR_BUF；选项长度非法返回 ERR_VAL
 *
 * @note 选项扫描的循环条件先读取 options[offset] 再判断 offset < offset_max，
 *       当选项恰好结束于缓冲区末尾时会越界读取 1 个字节。属代码现状，本批仅
 *       登记不改。
 */
static err_t dhcp_parse_reply(struct dhcp *dhcp, struct pbuf *p)
{
    u8_t        *options;
    u16_t        offset;
    u16_t        offset_max;
    u16_t        options_idx;
    u16_t        options_idx_max;
    struct pbuf *q;
    int          parse_file_as_options  = 0;
    int          parse_sname_as_options = 0;

    /* clear received options */
    dhcp_clear_all_options(dhcp);

    /* check that beginning of dhcp_msg (up to and including chaddr) is in first pbuf */
    if (p->len < DHCP_SNAME_OFS) {
        return ERR_BUF;
    }

    dhcp->msg_in = (struct dhcp_msg *)p->payload;
#if LWIP_DHCP_BOOTP_FILE
    /* clear boot file name */
    dhcp->boot_file_name[0] = 0;
#endif /* LWIP_DHCP_BOOTP_FILE */

    /* parse options */

    /* start with options field */
    options_idx     = DHCP_OPTIONS_OFS;
    /* parse options to the end of the received packet */
    options_idx_max = p->tot_len;
again:
    q = p;

    while ((q != NULL) && (options_idx >= q->len)) {
        options_idx -= q->len;
        options_idx_max -= q->len;
        q = q->next;
    }

    if (q == NULL) {
        return ERR_BUF;
    }

    offset     = options_idx;
    offset_max = options_idx_max;
    options    = (u8_t *)q->payload;

    /* at least 1 byte to read and no end marker, then at least 3 bytes to read? */
    while ((q != NULL) && (options[offset] != DHCP_OPTION_END) && (offset < offset_max)) {
        u8_t  op = options[offset];
        u8_t  len;
        u8_t  decode_len = 0;
        int   decode_idx = -1;
        u16_t val_offset = offset + 2;

        /* len byte might be in the next pbuf */
        if (offset + 1 < q->len) {
            len = options[offset + 1];
        } else {
            len = (q->next != NULL ? ((u8_t *)q->next->payload)[0] : 0);
        }

        /* LWIP_DEBUGF(DHCP_DEBUG, ("msg_offset=%"U16_F", q->len=%"U16_F, msg_offset, q->len)); */
        decode_len = len;

        switch (op) {
            /* case(DHCP_OPTION_END): handled above */
            case (DHCP_OPTION_PAD):
                /* special option: no len encoded */
                decode_len = len = 0;
                /* will be increased below */
                offset--;
                break;

            case (DHCP_OPTION_SUBNET_MASK):
                LWIP_ERROR("len == 4", len == 4, return ERR_VAL;);
                decode_idx = DHCP_OPTION_IDX_SUBNET_MASK;
                break;

            case (DHCP_OPTION_ROUTER):
                decode_len = 4; /* only copy the first given router */
                LWIP_ERROR("len >= decode_len", len >= decode_len, return ERR_VAL;);
                decode_idx = DHCP_OPTION_IDX_ROUTER;
                break;

            case (DHCP_OPTION_DNS_SERVER):
                /* special case: there might be more than one server */
                LWIP_ERROR("len %% 4 == 0", len % 4 == 0, return ERR_VAL;);
                /* limit number of DNS servers */
                decode_len = LWIP_MIN(len, 4 * DNS_MAX_SERVERS);
                LWIP_ERROR("len >= decode_len", len >= decode_len, return ERR_VAL;);
                decode_idx = DHCP_OPTION_IDX_DNS_SERVER;
                break;

            case (DHCP_OPTION_LEASE_TIME):
                LWIP_ERROR("len == 4", len == 4, return ERR_VAL;);
                decode_idx = DHCP_OPTION_IDX_LEASE_TIME;
                break;

            case (DHCP_OPTION_OVERLOAD):
                LWIP_ERROR("len == 1", len == 1, return ERR_VAL;);
                decode_idx = DHCP_OPTION_IDX_OVERLOAD;
                break;

            case (DHCP_OPTION_MESSAGE_TYPE):
                LWIP_ERROR("len == 1", len == 1, return ERR_VAL;);
                decode_idx = DHCP_OPTION_IDX_MSG_TYPE;
                break;

            case (DHCP_OPTION_SERVER_ID):
                LWIP_ERROR("len == 4", len == 4, return ERR_VAL;);
                decode_idx = DHCP_OPTION_IDX_SERVER_ID;
                break;

            case (DHCP_OPTION_T1):
                LWIP_ERROR("len == 4", len == 4, return ERR_VAL;);
                decode_idx = DHCP_OPTION_IDX_T1;
                break;

            case (DHCP_OPTION_T2):
                LWIP_ERROR("len == 4", len == 4, return ERR_VAL;);
                decode_idx = DHCP_OPTION_IDX_T2;
                break;

            default:
                decode_len = 0;
                LWIP_DEBUGF(DHCP_DEBUG, ("skipping option %" U16_F " in options\n", op));
                break;
        }

        offset += len + 2;

        if (decode_len > 0) {
            u32_t value = 0;
            u16_t copy_len;
        decode_next:
            LWIP_ASSERT("check decode_idx", decode_idx >= 0 && decode_idx < DHCP_OPTION_IDX_MAX);

            if (!dhcp_option_given(dhcp, decode_idx)) {
                copy_len = LWIP_MIN(decode_len, 4);
                pbuf_copy_partial(q, &value, copy_len, val_offset);

                if (decode_len > 4) {
                    /* decode more than one u32_t */
                    LWIP_ERROR("decode_len %% 4 == 0", decode_len % 4 == 0, return ERR_VAL;);
                    dhcp_got_option(dhcp, decode_idx);
                    dhcp_set_option_value(dhcp, decode_idx, htonl(value));
                    decode_len -= 4;
                    val_offset += 4;
                    decode_idx++;
                    goto decode_next;
                } else if (decode_len == 4) {
                    value = ntohl(value);
                } else {
                    LWIP_ERROR("invalid decode_len", decode_len == 1, return ERR_VAL;);
                    value = ((u8_t *)&value)[0];
                }

                dhcp_got_option(dhcp, decode_idx);
                dhcp_set_option_value(dhcp, decode_idx, value);
            }
        }

        if (offset >= q->len) {
            offset -= q->len;
            offset_max -= q->len;

            if ((offset < offset_max) && offset_max) {
                q = q->next;
                LWIP_ASSERT("next pbuf was null", q);
                options = (u8_t *)q->payload;
            } else {
                // We've run out of bytes, probably no end marker. Don't proceed.
                break;
            }
        }
    }

    /* is this an overloaded message? */
    if (dhcp_option_given(dhcp, DHCP_OPTION_IDX_OVERLOAD)) {
        u32_t overload = dhcp_get_option_value(dhcp, DHCP_OPTION_IDX_OVERLOAD);
        dhcp_clear_option(dhcp, DHCP_OPTION_IDX_OVERLOAD);

        if (overload == DHCP_OVERLOAD_FILE) {
            parse_file_as_options = 1;
            LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("overloaded file field\n"));
        } else if (overload == DHCP_OVERLOAD_SNAME) {
            parse_sname_as_options = 1;
            LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("overloaded sname field\n"));
        } else if (overload == DHCP_OVERLOAD_SNAME_FILE) {
            parse_sname_as_options = 1;
            parse_file_as_options  = 1;
            LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("overloaded sname and file field\n"));
        } else {
            LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("invalid overload option: %d\n", (int)overload));
        }

#if LWIP_DHCP_BOOTP_FILE

        if (!parse_file_as_options) {
            /* only do this for ACK messages */
            if (dhcp_option_given(dhcp, DHCP_OPTION_IDX_MSG_TYPE) && (dhcp_get_option_value(dhcp, DHCP_OPTION_IDX_MSG_TYPE) == DHCP_ACK)) {
                /* copy bootp file name, don't care for sname (server hostname) */
                pbuf_copy_partial(p, dhcp->boot_file_name, DHCP_FILE_LEN - 1, DHCP_FILE_OFS);
            }

            /* make sure the string is really NULL-terminated */
            dhcp->boot_file_name[DHCP_FILE_LEN - 1] = 0;
        }

#endif /* LWIP_DHCP_BOOTP_FILE */
    }

    if (parse_file_as_options) {
        /* if both are overloaded, parse file first and then sname (RFC 2131 ch. 4.1) */
        parse_file_as_options = 0;
        options_idx           = DHCP_FILE_OFS;
        options_idx_max       = DHCP_FILE_OFS + DHCP_FILE_LEN;
        goto again;
    } else if (parse_sname_as_options) {
        parse_sname_as_options = 0;
        options_idx            = DHCP_SNAME_OFS;
        options_idx_max        = DHCP_SNAME_OFS + DHCP_SNAME_LEN;
        goto again;
    }

    return ERR_OK;
}

/**
 * @brief DHCP 报文的 UDP 接收回调，驱动客户端状态机。
 *
 * @details 依次校验报文长度不小于 DHCP_MIN_REPLY_LEN、op 为 BOOTREPLY、
 *          报文中的硬件地址与本接口一致、事务 ID 与 dhcp->xid 一致，然后调用
 *          dhcp_parse_reply() 展开选项并取出消息类型：ACK 在 REQUESTING 状态下
 *          先记录租约参数再（按配置）做 ARP 检查或直接绑定，在 REBOOTING/
 *          REBINDING/RENEWING 状态下直接绑定；NAK 在相应状态下走
 *          dhcp_handle_nak()；SELECTING 状态下收到 OFFER 则清除超时并记录报价。
 *          所有路径最后都把 msg_in 置空并释放 pbuf。
 *
 * @param[in] arg  注册回调时传入的网络接口（struct netif *）
 * @param[in] pcb  接收报文的 UDP 控制块（未使用）
 * @param[in] p    收到的 DHCP 报文
 * @param[in] addr 发送方地址（未使用）
 * @param[in] port 发送方端口（未使用）
 */
static void dhcp_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p, ip_addr_t *addr, u16_t port)
{
    struct netif    *netif     = (struct netif *)arg;
    struct dhcp     *dhcp      = netif->dhcp;
    struct dhcp_msg *reply_msg = (struct dhcp_msg *)p->payload;
    u8_t             msg_type;
    u8_t             i;
    LWIP_DEBUGF(
        DHCP_DEBUG | LWIP_DBG_TRACE, ("dhcp_recv(pbuf = %p) from DHCP server %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F " port %" U16_F "\n",
                                      (void *)p, ip4_addr1_16(addr), ip4_addr2_16(addr), ip4_addr3_16(addr), ip4_addr4_16(addr), port));
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("pbuf->len = %" U16_F "\n", p->len));
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("pbuf->tot_len = %" U16_F "\n", p->tot_len));
    /* prevent warnings about unused arguments */
    LWIP_UNUSED_ARG(pcb);
    LWIP_UNUSED_ARG(addr);
    LWIP_UNUSED_ARG(port);

    LWIP_ASSERT("reply wasn't freed", dhcp->msg_in == NULL);

    if (p->len < DHCP_MIN_REPLY_LEN) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_WARNING, ("DHCP reply message or pbuf too short\n"));
        goto free_pbuf_and_return;
    }

    if (reply_msg->op != DHCP_BOOTREPLY) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_WARNING, ("not a DHCP reply message, but type %" U16_F "\n", (u16_t)reply_msg->op));
        goto free_pbuf_and_return;
    }

    /* iterate through hardware address and match against DHCP message */
    for (i = 0; i < netif->hwaddr_len; i++) {
        if (netif->hwaddr[i] != reply_msg->chaddr[i]) {
            LWIP_DEBUGF(
                DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_WARNING,
                ("netif->hwaddr[%" U16_F "]==%02" X16_F " != reply_msg->chaddr[%" U16_F "]==%02" X16_F "\n", (u16_t)i, (u16_t)netif->hwaddr[i],
                 (u16_t)i, (u16_t)reply_msg->chaddr[i]));
            goto free_pbuf_and_return;
        }
    }

    /* match transaction ID against what we expected */
    if (ntohl(reply_msg->xid) != dhcp->xid) {
        LWIP_DEBUGF(
            DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_WARNING,
            ("transaction id mismatch reply_msg->xid(%" X32_F ")!=dhcp->xid(%" X32_F ")\n", ntohl(reply_msg->xid), dhcp->xid));
        goto free_pbuf_and_return;
    }

    /* option fields could be unfold? */
    if (dhcp_parse_reply(dhcp, p) != ERR_OK) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("problem unfolding DHCP message - too short on memory?\n"));
        goto free_pbuf_and_return;
    }

    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("searching DHCP_OPTION_MESSAGE_TYPE\n"));

    /* obtain pointer to DHCP message type */
    if (!dhcp_option_given(dhcp, DHCP_OPTION_IDX_MSG_TYPE)) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_WARNING, ("DHCP_OPTION_MESSAGE_TYPE option not found\n"));
        goto free_pbuf_and_return;
    }

    /* read DHCP message type */
    msg_type = (u8_t)dhcp_get_option_value(dhcp, DHCP_OPTION_IDX_MSG_TYPE);

    /* message type is DHCP ACK? */
    if (msg_type == DHCP_ACK) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("DHCP_ACK received\n"));

        /* in requesting state? */
        if (dhcp->state == DHCP_REQUESTING) {
            dhcp_handle_ack(netif);
#if DHCP_DOES_ARP_CHECK
            /* check if the acknowledged lease address is already in use */
            dhcp_check(netif);
#else
            /* bind interface to the acknowledged lease address */
            dhcp_bind(netif);
#endif
        }
        /* already bound to the given lease address? */
        else if ((dhcp->state == DHCP_REBOOTING) || (dhcp->state == DHCP_REBINDING) || (dhcp->state == DHCP_RENEWING)) {
            dhcp_bind(netif);
        }
    }
    /* received a DHCP_NAK in appropriate state? */
    else if (
        (msg_type == DHCP_NAK) &&
        ((dhcp->state == DHCP_REBOOTING) || (dhcp->state == DHCP_REQUESTING) || (dhcp->state == DHCP_REBINDING) || (dhcp->state == DHCP_RENEWING))) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("DHCP_NAK received\n"));
        dhcp_handle_nak(netif);
    }
    /* received a DHCP_OFFER in DHCP_SELECTING state? */
    else if ((msg_type == DHCP_OFFER) && (dhcp->state == DHCP_SELECTING)) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("DHCP_OFFER received in DHCP_SELECTING state\n"));
        dhcp->request_timeout = 0;
        /* remember offered lease */
        dhcp_handle_offer(netif);
    }

free_pbuf_and_return:
    dhcp->msg_in = NULL;
    pbuf_free(p);
}

/**
 * @brief 构造 DHCP 请求报文并填写公共首部。
 *
 * @details 从 PBUF_RAM 分配一个完整的 struct dhcp_msg；当本次是新请求
 *          （tries 为 0）时生成新的事务 ID（可用 LWIP_RAND() 随机或递增），
 *          重传则沿用上次的 xid。随后填写 op、硬件类型、硬件地址长度、跳数、
 *          xid、secs 与 flags，按报文类型和状态决定是否填写 ciaddr，清零
 *          yiaddr/siaddr/giaddr，复制并补零 chaddr、清零 sname 与 file，写入
 *          Magic Cookie，用递增值预填选项区便于调试，最后追加 MESSAGE_TYPE
 *          选项。
 *
 * @param[in] netif        发送报文的网络接口
 * @param[in] dhcp         DHCP 控制结构，报文保存在 dhcp->p_out 中
 * @param[in] message_type 要发送的 DHCP 消息类型
 *
 * @return 成功返回 ERR_OK；netif 为空返回 ERR_ARG；dhcp 为空返回 ERR_VAL；
 *         分配 pbuf 失败返回 ERR_MEM
 */
static err_t dhcp_create_msg(struct netif *netif, struct dhcp *dhcp, u8_t message_type)
{
    u16_t i;
#ifndef DHCP_GLOBAL_XID
    /** default global transaction identifier starting value (easy to match
     *  with a packet analyser). We simply increment for each new request.
     *  Predefine DHCP_GLOBAL_XID to a better value or a function call to generate one
     *  at runtime, any supporting function prototypes can be defined in DHCP_GLOBAL_XID_HEADER */
#if DHCP_CREATE_RAND_XID && defined(LWIP_RAND)
    static u32_t xid;
#else  /* DHCP_CREATE_RAND_XID && defined(LWIP_RAND) */
    static u32_t xid = 0xABCD0000;
#endif /* DHCP_CREATE_RAND_XID && defined(LWIP_RAND) */
#else

    if (!xid_initialised) {
        xid             = DHCP_GLOBAL_XID;
        xid_initialised = !xid_initialised;
    }

#endif
    LWIP_ERROR("dhcp_create_msg: netif != NULL", (netif != NULL), return ERR_ARG;);
    LWIP_ERROR("dhcp_create_msg: dhcp != NULL", (dhcp != NULL), return ERR_VAL;);
    LWIP_ASSERT("dhcp_create_msg: dhcp->p_out == NULL", dhcp->p_out == NULL);
    LWIP_ASSERT("dhcp_create_msg: dhcp->msg_out == NULL", dhcp->msg_out == NULL);
    dhcp->p_out = pbuf_alloc(PBUF_TRANSPORT, sizeof(struct dhcp_msg), PBUF_RAM);

    if (dhcp->p_out == NULL) {
        LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_LEVEL_SERIOUS, ("dhcp_create_msg(): could not allocate pbuf\n"));
        return ERR_MEM;
    }

    LWIP_ASSERT("dhcp_create_msg: check that first pbuf can hold struct dhcp_msg", (dhcp->p_out->len >= sizeof(struct dhcp_msg)));

    /* reuse transaction identifier in retransmissions */
    if (dhcp->tries == 0) {
#if DHCP_CREATE_RAND_XID && defined(LWIP_RAND)
        xid = LWIP_RAND();
#else  /* DHCP_CREATE_RAND_XID && defined(LWIP_RAND) */
        xid++;
#endif /* DHCP_CREATE_RAND_XID && defined(LWIP_RAND) */
    }

    dhcp->xid = xid;
    LWIP_DEBUGF(DHCP_DEBUG | LWIP_DBG_TRACE, ("transaction id xid(%" X32_F ")\n", xid));

    dhcp->msg_out        = (struct dhcp_msg *)dhcp->p_out->payload;

    dhcp->msg_out->op    = DHCP_BOOTREQUEST;
    /* TODO: make link layer independent */
    dhcp->msg_out->htype = DHCP_HTYPE_ETH;
    dhcp->msg_out->hlen  = netif->hwaddr_len;
    dhcp->msg_out->hops  = 0;
    dhcp->msg_out->xid   = htonl(dhcp->xid);
    dhcp->msg_out->secs  = 0;
    /* we don't need the broadcast flag since we can receive unicast traffic
       before being fully configured! */
    dhcp->msg_out->flags = 0;
    ip_addr_set_zero(&dhcp->msg_out->ciaddr);

    /* set ciaddr to netif->ip_addr based on message_type and state */
    if ((message_type == DHCP_INFORM) || (message_type == DHCP_DECLINE) ||
        ((message_type == DHCP_REQUEST) && /* DHCP_BOUND not used for sending! */
         ((dhcp->state == DHCP_RENEWING) || dhcp->state == DHCP_REBINDING))) {
        ip_addr_copy(dhcp->msg_out->ciaddr, netif->ip_addr);
    }

    ip_addr_set_zero(&dhcp->msg_out->yiaddr);
    ip_addr_set_zero(&dhcp->msg_out->siaddr);
    ip_addr_set_zero(&dhcp->msg_out->giaddr);

    for (i = 0; i < DHCP_CHADDR_LEN; i++) {
        /* copy netif hardware address, pad with zeroes */
        dhcp->msg_out->chaddr[i] = (i < netif->hwaddr_len) ? netif->hwaddr[i] : 0 /* pad byte*/;
    }

    for (i = 0; i < DHCP_SNAME_LEN; i++) {
        dhcp->msg_out->sname[i] = 0;
    }

    for (i = 0; i < DHCP_FILE_LEN; i++) {
        dhcp->msg_out->file[i] = 0;
    }

    dhcp->msg_out->cookie = PP_HTONL(DHCP_MAGIC_COOKIE);
    dhcp->options_out_len = 0;

    /* fill options field with an incrementing array (for debugging purposes) */
    for (i = 0; i < DHCP_OPTIONS_LEN; i++) {
        dhcp->msg_out->options[i] = (u8_t)i; /* for debugging only, no matter if truncated */
    }

    /* Add option MESSAGE_TYPE */
    dhcp_option(dhcp, DHCP_OPTION_MESSAGE_TYPE, DHCP_OPTION_MESSAGE_TYPE_LEN);
    dhcp_option_byte(dhcp, message_type);
    return ERR_OK;
}

/**
 * @brief 释放用于发送 DHCP 请求的报文缓冲。
 *
 * @details 释放 dhcp->p_out 指向的 pbuf，并把 p_out 与 msg_out 置空。
 *
 * @param[in] dhcp 要清理的 DHCP 结构
 */
static void dhcp_delete_msg(struct dhcp *dhcp)
{
    LWIP_ERROR("dhcp_delete_msg: dhcp != NULL", (dhcp != NULL), return;);
    LWIP_ASSERT("dhcp_delete_msg: dhcp->p_out != NULL", dhcp->p_out != NULL);
    LWIP_ASSERT("dhcp_delete_msg: dhcp->msg_out != NULL", dhcp->msg_out != NULL);

    if (dhcp->p_out != NULL) {
        pbuf_free(dhcp->p_out);
    }

    dhcp->p_out   = NULL;
    dhcp->msg_out = NULL;
}

/**
 * @brief 在 DHCP 选项末尾追加 END 选项并补齐填充字节。
 *
 * @details 先写入 DHCP_OPTION_END，然后在不超出选项区容量的前提下补 0，直到
 *          长度不小于 DHCP_MIN_OPTIONS_LEN 且按 4 字节对齐。
 *
 * @param[in] dhcp 要追加结束符的 DHCP 结构
 */
static void dhcp_option_trailer(struct dhcp *dhcp)
{
    LWIP_ERROR("dhcp_option_trailer: dhcp != NULL", (dhcp != NULL), return;);
    LWIP_ASSERT("dhcp_option_trailer: dhcp->msg_out != NULL\n", dhcp->msg_out != NULL);
    LWIP_ASSERT("dhcp_option_trailer: dhcp->options_out_len < DHCP_OPTIONS_LEN\n", dhcp->options_out_len < DHCP_OPTIONS_LEN);
    dhcp->msg_out->options[dhcp->options_out_len++] = DHCP_OPTION_END;

    /* packet is too small, or not 4 byte aligned? */
    while (((dhcp->options_out_len < DHCP_MIN_OPTIONS_LEN) || (dhcp->options_out_len & 3)) && (dhcp->options_out_len < DHCP_OPTIONS_LEN)) {
        /* add a fill/padding byte */
        dhcp->msg_out->options[dhcp->options_out_len++] = 0;
    }
}

#endif /* LWIP_DHCP */
