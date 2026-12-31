/**
 * @file igmp.c
 * @brief IGMP（因特网组管理协议）v2 实现。
 *
 * IGMP - Internet Group Management Protocol
 *
 */

/*
 * Copyright (c) 2002 CITEL Technologies Ltd.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of CITEL Technologies Ltd nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY CITEL TECHNOLOGIES AND CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL CITEL TECHNOLOGIES OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * This file is a contribution to the lwIP TCP/IP stack.
 * The Swedish Institute of Computer Science and Adam Dunkels
 * are specifically granted permission to redistribute this
 * source code.
 */

/**
 * Note 1)
 * Although the rfc requires V1 AND V2 capability
 * we will only support v2 since now V1 is very old (August 1989)
 * V1 can be added if required
 *
 * a debug print and statistic have been implemented to
 * show this up.
 *
 * Note 2)
 * A query for a specific group address (as opposed to ALLHOSTS)
 * has now been implemented as I am unsure if it is required
 *
 * a debug print and statistic have been implemented to
 * show this up.
 *
 * Note 3)
 * The router alert rfc 2113 is implemented in outgoing packets
 * but not checked rigorously incoming
 *
 * Steve Reynolds
 */

/*-----------------------------------------------------------------------------
 * RFC 988  - Host extensions for IP multicasting                         - V0
 * RFC 1054 - Host extensions for IP multicasting                         -
 * RFC 1112 - Host extensions for IP multicasting                         - V1
 * RFC 2236 - Internet Group Management Protocol, Version 2               - V2  <- this code is based on this RFC (it's the "de facto" standard)
 * RFC 3376 - Internet Group Management Protocol, Version 3               - V3
 * RFC 4604 - Using Internet Group Management Protocol Version 3...       - V3+
 * RFC 2113 - IP Router Alert Option                                      -
 *----------------------------------------------------------------------------*/

/*-----------------------------------------------------------------------------
 * Includes
 *----------------------------------------------------------------------------*/

#include "lwip/opt.h"

#if LWIP_IGMP /* don't build if not configured for use in lwipopts.h */

#include "lwip/debug.h"
#include "lwip/def.h"
#include "lwip/icmp.h"
#include "lwip/igmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip.h"
#include "lwip/mem.h"
#include "lwip/netif.h"
#include "lwip/stats.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"

#include "string.h"

/*
 * IGMP constants
 */
#define IGMP_TTL                   1
#define IGMP_MINLEN                8
#define ROUTER_ALERT               0x9404U
#define ROUTER_ALERTLEN            4

/*
 * IGMP message types, including version number.
 */
#define IGMP_MEMB_QUERY            0x11 /* Membership query         */
#define IGMP_V1_MEMB_REPORT        0x12 /* Ver. 1 membership report */
#define IGMP_V2_MEMB_REPORT        0x16 /* Ver. 2 membership report */
#define IGMP_LEAVE_GROUP           0x17 /* Leave-group message      */

/* Group  membership states */
#define IGMP_GROUP_NON_MEMBER      0
#define IGMP_GROUP_DELAYING_MEMBER 1
#define IGMP_GROUP_IDLE_MEMBER     2

/**
 * IGMP packet format.
 */
#ifdef PACK_STRUCT_USE_INCLUDES
#include "arch/bpstruct.h"
#endif
PACK_STRUCT_BEGIN

struct igmp_msg {
    PACK_STRUCT_FIELD(u8_t igmp_msgtype);
    PACK_STRUCT_FIELD(u8_t igmp_maxresp);
    PACK_STRUCT_FIELD(u16_t igmp_checksum);
    PACK_STRUCT_FIELD(ip_addr_p_t igmp_group_address);
} PACK_STRUCT_STRUCT;

PACK_STRUCT_END
#ifdef PACK_STRUCT_USE_INCLUDES
#include "arch/epstruct.h"
#endif

static struct igmp_group *igmp_lookup_group(struct netif *ifp, ip_addr_t *addr);
static err_t              igmp_remove_group(struct igmp_group *group);
static void               igmp_timeout(struct igmp_group *group);
static void               igmp_start_timer(struct igmp_group *group, u8_t max_time);
static void               igmp_delaying_member(struct igmp_group *group, u8_t maxresp);
static err_t              igmp_ip_output_if(struct pbuf *p, ip_addr_t *src, ip_addr_t *dest, struct netif *netif);
static void               igmp_send(struct igmp_group *group, u8_t type);

static struct igmp_group *igmp_group_list;
static ip_addr_t          allsystems;
static ip_addr_t          allrouters;

/**
 * @brief 初始化 IGMP 模块的全局组地址。
 *
 * @details 把 allsystems 置为 224.0.0.1（所有主机组）、allrouters 置为
 *          224.0.0.2（所有路由器组）。
 */
void igmp_init(void)
{
    LWIP_DEBUGF(IGMP_DEBUG, ("igmp_init: initializing\n"));

    IP4_ADDR(&allsystems, 224, 0, 0, 1);
    IP4_ADDR(&allrouters, 224, 0, 0, 2);
}

#ifdef LWIP_DEBUG
/**
 * @brief 调试输出全局 IGMP 组成员链表。
 *
 * @details 仅在 LWIP_DEBUG 下编译；逐个打印每个组的成员状态、组地址与所属
 *          网络接口，未定义 LWIP_DEBUG 时该名字被宏定义为空。
 */
void igmp_dump_group_list()
{
    struct igmp_group *group = igmp_group_list;

    while (group != NULL) {
        LWIP_DEBUGF(IGMP_DEBUG, ("igmp_dump_group_list: [%" U32_F "] ", (u32_t)(group->group_state)));
        ip_addr_debug_print(IGMP_DEBUG, &group->group_address);
        LWIP_DEBUGF(IGMP_DEBUG, (" on if %p\n", group->netif));
        group = group->next;
    }

    LWIP_DEBUGF(IGMP_DEBUG, ("\n"));
}
#else
#define igmp_dump_group_list()
#endif /* LWIP_DEBUG */

/**
 * @brief 在网络接口上启动 IGMP 处理。
 *
 * @details 查找（必要时创建）allsystems 组，成功则把其状态置为
 *          IGMP_GROUP_IDLE_MEMBER、引用计数加 1，并在接口注册了 igmp_mac_filter
 *          时把该组地址加入 MAC 层过滤。
 *
 * @param[in] netif 要启动 IGMP 的网络接口
 *
 * @return 成功返回 ERR_OK；分配组成员结构失败返回 ERR_MEM
 */
err_t igmp_start(struct netif *netif)
{
    struct igmp_group *group;

    LWIP_DEBUGF(IGMP_DEBUG, ("igmp_start: starting IGMP processing on if %p\n", netif));

    group = igmp_lookup_group(netif, &allsystems);

    if (group != NULL) {
        group->group_state = IGMP_GROUP_IDLE_MEMBER;
        group->use++;

        /* Allow the igmp messages at the MAC level */
        if (netif->igmp_mac_filter != NULL) {
            LWIP_DEBUGF(IGMP_DEBUG, ("igmp_start: igmp_mac_filter(ADD "));
            ip_addr_debug_print(IGMP_DEBUG, &allsystems);
            LWIP_DEBUGF(IGMP_DEBUG, (") on if %p\n", netif));
            netif->igmp_mac_filter(netif, &allsystems, IGMP_ADD_MAC_FILTER);
        }

        return ERR_OK;
    }

    return ERR_MEM;
}

/**
 * @brief 停止网络接口上的 IGMP 处理。
 *
 * @details 遍历全局组成员链表，摘除所有属于该接口的组：修正链表指针，若接口
 *          注册了 igmp_mac_filter 则把组地址从 MAC 过滤中删除，最后归还
 *          MEMP_IGMP_GROUP 池。
 *
 * @param[in] netif 要停止 IGMP 的网络接口
 *
 * @return 固定返回 ERR_OK
 */
err_t igmp_stop(struct netif *netif)
{
    struct igmp_group *group = igmp_group_list;
    struct igmp_group *prev  = NULL;
    struct igmp_group *next;

    /* look for groups joined on this interface further down the list */
    while (group != NULL) {
        next = group->next;

        /* is it a group joined on this interface? */
        if (group->netif == netif) {
            /* is it the first group of the list? */
            if (group == igmp_group_list) {
                igmp_group_list = next;
            }

            /* is there a "previous" group defined? */
            if (prev != NULL) {
                prev->next = next;
            }

            /* disable the group at the MAC level */
            if (netif->igmp_mac_filter != NULL) {
                LWIP_DEBUGF(IGMP_DEBUG, ("igmp_stop: igmp_mac_filter(DEL "));
                ip_addr_debug_print(IGMP_DEBUG, &group->group_address);
                LWIP_DEBUGF(IGMP_DEBUG, (") on if %p\n", netif));
                netif->igmp_mac_filter(netif, &(group->group_address), IGMP_DEL_MAC_FILTER);
            }

            /* free group */
            memp_free(MEMP_IGMP_GROUP, group);
        } else {
            /* change the "previous" */
            prev = group;
        }

        /* move to "next" */
        group = next;
    }

    return ERR_OK;
}

/**
 * @brief 为接口上的所有组重新安排成员关系报告。
 *
 * @details 遍历全局链表，对属于该接口的每个组调用 igmp_delaying_member()，
 *          以 IGMP_JOIN_DELAYING_MEMBER_TMR 为上限启动随机延迟上报定时器。
 *
 * @param[in] netif 要上报组成员关系的网络接口
 */
void igmp_report_groups(struct netif *netif)
{
    struct igmp_group *group = igmp_group_list;

    LWIP_DEBUGF(IGMP_DEBUG, ("igmp_report_groups: sending IGMP reports on if %p\n", netif));

    while (group != NULL) {
        if (group->netif == netif) {
            igmp_delaying_member(group, IGMP_JOIN_DELAYING_MEMBER_TMR);
        }

        group = group->next;
    }
}

/**
 * @brief 在全局组链表中查找指定接口上的指定组。
 *
 * @details 线性遍历 igmp_group_list，同时比较接口指针与组地址。
 *
 * @param[in] ifp  要查找的网络接口
 * @param[in] addr 要查找的组地址
 *
 * @return 找到时返回组成员结构指针；未找到返回 NULL
 */
struct igmp_group *igmp_lookfor_group(struct netif *ifp, ip_addr_t *addr)
{
    struct igmp_group *group = igmp_group_list;

    while (group != NULL) {
        if ((group->netif == ifp) && (ip_addr_cmp(&(group->group_address), addr))) {
            return group;
        }

        group = group->next;
    }

    /* to be clearer, we return NULL here instead of
     * 'group' (which is also NULL at this point).
     */
    return NULL;
}

/**
 * @brief 查找指定组，不存在时新建一个组成员结构。
 *
 * @details 先调用 igmp_lookfor_group() 查找；未找到则从 MEMP_IGMP_GROUP 池
 *          分配，初始化所属接口、组地址、定时器为 0、状态为
 *          IGMP_GROUP_NON_MEMBER、引用计数为 0，并头插到全局链表。
 *
 * @param[in] ifp  组所属的网络接口
 * @param[in] addr 组地址
 *
 * @return 已存在或新建的组成员结构；内存分配失败返回 NULL
 */
struct igmp_group *igmp_lookup_group(struct netif *ifp, ip_addr_t *addr)
{
    struct igmp_group *group = igmp_group_list;

    /* Search if the group already exists */
    group                    = igmp_lookfor_group(ifp, addr);

    if (group != NULL) {
        /* Group already exists. */
        return group;
    }

    /* Group doesn't exist yet, create a new one */
    group = (struct igmp_group *)memp_malloc(MEMP_IGMP_GROUP);

    if (group != NULL) {
        group->netif = ifp;
        ip_addr_set(&(group->group_address), addr);
        group->timer              = 0; /* Not running */
        group->group_state        = IGMP_GROUP_NON_MEMBER;
        group->last_reporter_flag = 0;
        group->use                = 0;
        group->next               = igmp_group_list;

        igmp_group_list           = group;
    }

    LWIP_DEBUGF(IGMP_DEBUG, ("igmp_lookup_group: %sallocated a new group with address ", (group ? "" : "impossible to ")));
    ip_addr_debug_print(IGMP_DEBUG, addr);
    LWIP_DEBUGF(IGMP_DEBUG, (" on if %p\n", ifp));

    return group;
}

/**
 * @brief 从全局组链表中摘除并释放一个组成员结构。
 *
 * @details 若目标是链表头则直接后移头指针，否则遍历找到其前驱并修正 next；
 *          无论是否找到都会把该结构归还 MEMP_IGMP_GROUP 池。
 *
 * @param[in] group 要摘除的组成员
 *
 * @return 成功摘除返回 ERR_OK；链表中找不到该组返回 ERR_ARG
 */
static err_t igmp_remove_group(struct igmp_group *group)
{
    err_t err = ERR_OK;

    /* Is it the first group? */
    if (igmp_group_list == group) {
        igmp_group_list = group->next;
    } else {
        /* look for group further down the list */
        struct igmp_group *tmpGroup;

        for (tmpGroup = igmp_group_list; tmpGroup != NULL; tmpGroup = tmpGroup->next) {
            if (tmpGroup->next == group) {
                tmpGroup->next = group->next;
                break;
            }
        }

        /* Group not found in the global igmp_group_list */
        if (tmpGroup == NULL) {
            err = ERR_ARG;
        }
    }

    /* free group */
    memp_free(MEMP_IGMP_GROUP, group);

    return err;
}

/**
 * @brief 处理收到的 IGMP 报文（由 ip_input() 调用）。
 *
 * @details 先去掉 IP 首部并检查报文长度不小于 IGMP_MINLEN，再校验 IGMP
 *          校验和，然后按目的地址查找组成员（找不到则丢弃）。对于成员关系
 *          查询：目的为 allsystems 且组地址为 0 时是普遍查询，V1 查询
 *          （maxresp 为 0）按 V2 处理，并为本接口上除 allsystems 外的所有组
 *          安排延迟报告；否则若查询指定组，则为对应组安排延迟报告，组不存在
 *          时丢弃。收到 V2 成员报告时，若本机处于延迟成员状态则停止定时器、
 *          转为空闲成员。其他类型报文只累加 protorerr 统计。最后释放 pbuf。
 *
 * @param[in] p    收到的 IGMP 报文（payload 指向 IP 首部）
 * @param[in] inp  收到报文的网络接口
 * @param[in] dest 该 IGMP 报文的目的 IP 地址
 */
void igmp_input(struct pbuf *p, struct netif *inp, ip_addr_t *dest)
{
    struct ip_hdr     *iphdr;
    struct igmp_msg   *igmp;
    struct igmp_group *group;
    struct igmp_group *groupref;

    IGMP_STATS_INC(igmp.recv);

    /* Note that the length CAN be greater than 8 but only 8 are used - All are included in the checksum */
    iphdr = (struct ip_hdr *)p->payload;

    if (pbuf_header(p, -(s16_t)(IPH_HL(iphdr) * 4)) || (p->len < IGMP_MINLEN)) {
        pbuf_free(p);
        IGMP_STATS_INC(igmp.lenerr);
        LWIP_DEBUGF(IGMP_DEBUG, ("igmp_input: length error\n"));
        return;
    }

    LWIP_DEBUGF(IGMP_DEBUG, ("igmp_input: message from "));
    ip_addr_debug_print(IGMP_DEBUG, &(iphdr->src));
    LWIP_DEBUGF(IGMP_DEBUG, (" to address "));
    ip_addr_debug_print(IGMP_DEBUG, &(iphdr->dest));
    LWIP_DEBUGF(IGMP_DEBUG, (" on if %p\n", inp));

    /* Now calculate and check the checksum */
    igmp = (struct igmp_msg *)p->payload;

    if (inet_chksum(igmp, p->len)) {
        pbuf_free(p);
        IGMP_STATS_INC(igmp.chkerr);
        LWIP_DEBUGF(IGMP_DEBUG, ("igmp_input: checksum error\n"));
        return;
    }

    /* Packet is ok so find an existing group */
    group = igmp_lookfor_group(inp, dest); /* use the destination IP address of incoming packet */

    /* If group can be found or create... */
    if (!group) {
        pbuf_free(p);
        IGMP_STATS_INC(igmp.drop);
        LWIP_DEBUGF(IGMP_DEBUG, ("igmp_input: IGMP frame not for us\n"));
        return;
    }

    /* NOW ACT ON THE INCOMING MESSAGE TYPE... */
    switch (igmp->igmp_msgtype) {
        case IGMP_MEMB_QUERY:
        {
            /* IGMP_MEMB_QUERY to the "all systems" address ? */
            if ((ip_addr_cmp(dest, &allsystems)) && ip_addr_isany(&igmp->igmp_group_address)) {
                /* THIS IS THE GENERAL QUERY */
                LWIP_DEBUGF(
                    IGMP_DEBUG,
                    ("igmp_input: General IGMP_MEMB_QUERY on \"ALL SYSTEMS\" address (224.0.0.1) [igmp_maxresp=%i]\n", (int)(igmp->igmp_maxresp)));

                if (igmp->igmp_maxresp == 0) {
                    IGMP_STATS_INC(igmp.rx_v1);
                    LWIP_DEBUGF(IGMP_DEBUG, ("igmp_input: got an all hosts query with time== 0 - this is V1 and not implemented - treat as v2\n"));
                    igmp->igmp_maxresp = IGMP_V1_DELAYING_MEMBER_TMR;
                } else {
                    IGMP_STATS_INC(igmp.rx_general);
                }

                groupref = igmp_group_list;

                while (groupref) {
                    /* Do not send messages on the all systems group address! */
                    if ((groupref->netif == inp) && (!(ip_addr_cmp(&(groupref->group_address), &allsystems)))) {
                        igmp_delaying_member(groupref, igmp->igmp_maxresp);
                    }

                    groupref = groupref->next;
                }
            } else {
                /* IGMP_MEMB_QUERY to a specific group ? */
                if (!ip_addr_isany(&igmp->igmp_group_address)) {
                    LWIP_DEBUGF(IGMP_DEBUG, ("igmp_input: IGMP_MEMB_QUERY to a specific group "));
                    ip_addr_debug_print(IGMP_DEBUG, &igmp->igmp_group_address);

                    if (ip_addr_cmp(dest, &allsystems)) {
                        ip_addr_t groupaddr;
                        LWIP_DEBUGF(IGMP_DEBUG, (" using \"ALL SYSTEMS\" address (224.0.0.1) [igmp_maxresp=%i]\n", (int)(igmp->igmp_maxresp)));
                        /* we first need to re-look for the group since we used dest last time */
                        ip_addr_copy(groupaddr, igmp->igmp_group_address);
                        group = igmp_lookfor_group(inp, &groupaddr);
                    } else {
                        LWIP_DEBUGF(IGMP_DEBUG, (" with the group address as destination [igmp_maxresp=%i]\n", (int)(igmp->igmp_maxresp)));
                    }

                    if (group != NULL) {
                        IGMP_STATS_INC(igmp.rx_group);
                        igmp_delaying_member(group, igmp->igmp_maxresp);
                    } else {
                        IGMP_STATS_INC(igmp.drop);
                    }
                } else {
                    IGMP_STATS_INC(igmp.proterr);
                }
            }

            break;
        }

        case IGMP_V2_MEMB_REPORT:
        {
            LWIP_DEBUGF(IGMP_DEBUG, ("igmp_input: IGMP_V2_MEMB_REPORT\n"));
            IGMP_STATS_INC(igmp.rx_report);

            if (group->group_state == IGMP_GROUP_DELAYING_MEMBER) {
                /* This is on a specific group we have already looked up */
                group->timer              = 0; /* stopped */
                group->group_state        = IGMP_GROUP_IDLE_MEMBER;
                group->last_reporter_flag = 0;
            }

            break;
        }

        default:
        {
            LWIP_DEBUGF(
                IGMP_DEBUG,
                ("igmp_input: unexpected msg %d in state %d on group %p on if %p\n", igmp->igmp_msgtype, group->group_state, &group, group->netif));
            IGMP_STATS_INC(igmp.proterr);
            break;
        }
    }

    pbuf_free(p);
    return;
}

/**
 * @brief 在一个或多个网络接口上加入组播组。
 *
 * @details 先校验 groupaddr 必须是组播地址且不能是 allsystems。随后遍历
 *          netif_list，对启用了 NETIF_FLAG_IGMP 且地址匹配 ifaddr（ifaddr 为
 *          任意地址表示全部）的接口查找或新建组：若是新组，则首次使用时把组
 *          地址加入 MAC 过滤、立即发送 V2 成员报告、启动延迟报告定时器并置为
 *          IGMP_GROUP_DELAYING_MEMBER；最后把组引用计数加 1。
 *
 * @param[in] ifaddr    要加入组的接口地址，IP_ADDR_ANY 表示所有 IGMP 接口
 * @param[in] groupaddr 要加入的组播组地址
 *
 * @return 至少在一个接口上加入成功返回 ERR_OK；地址非法或没有匹配接口返回
 *         ERR_VAL；分配组成员失败返回 ERR_MEM
 */
err_t igmp_joingroup(ip_addr_t *ifaddr, ip_addr_t *groupaddr)
{
    err_t              err = ERR_VAL; /* no matching interface */
    struct igmp_group *group;
    struct netif      *netif;

    /* make sure it is multicast address */
    LWIP_ERROR("igmp_joingroup: attempt to join non-multicast address", ip_addr_ismulticast(groupaddr), return ERR_VAL;);
    LWIP_ERROR("igmp_joingroup: attempt to join allsystems address", (!ip_addr_cmp(groupaddr, &allsystems)), return ERR_VAL;);

    /* loop through netif's */
    netif = netif_list;

    while (netif != NULL) {
        /* Should we join this interface ? */
        if ((netif->flags & NETIF_FLAG_IGMP) && ((ip_addr_isany(ifaddr) || ip_addr_cmp(&(netif->ip_addr), ifaddr)))) {
            /* find group or create a new one if not found */
            group = igmp_lookup_group(netif, groupaddr);

            if (group != NULL) {
                /* This should create a new group, check the state to make sure */
                if (group->group_state != IGMP_GROUP_NON_MEMBER) {
                    LWIP_DEBUGF(IGMP_DEBUG, ("igmp_joingroup: join to group not in state IGMP_GROUP_NON_MEMBER\n"));
                } else {
                    /* OK - it was new group */
                    LWIP_DEBUGF(IGMP_DEBUG, ("igmp_joingroup: join to new group: "));
                    ip_addr_debug_print(IGMP_DEBUG, groupaddr);
                    LWIP_DEBUGF(IGMP_DEBUG, ("\n"));

                    /* If first use of the group, allow the group at the MAC level */
                    if ((group->use == 0) && (netif->igmp_mac_filter != NULL)) {
                        LWIP_DEBUGF(IGMP_DEBUG, ("igmp_joingroup: igmp_mac_filter(ADD "));
                        ip_addr_debug_print(IGMP_DEBUG, groupaddr);
                        LWIP_DEBUGF(IGMP_DEBUG, (") on if %p\n", netif));
                        netif->igmp_mac_filter(netif, groupaddr, IGMP_ADD_MAC_FILTER);
                    }

                    IGMP_STATS_INC(igmp.tx_join);
                    igmp_send(group, IGMP_V2_MEMB_REPORT);

                    igmp_start_timer(group, IGMP_JOIN_DELAYING_MEMBER_TMR);

                    /* Need to work out where this timer comes from */
                    group->group_state = IGMP_GROUP_DELAYING_MEMBER;
                }

                /* Increment group use */
                group->use++;
                /* Join on this interface */
                err = ERR_OK;
            } else {
                /* Return an error even if some network interfaces are joined */
                /** @todo undo any other netif already joined */
                LWIP_DEBUGF(IGMP_DEBUG, ("igmp_joingroup: Not enought memory to join to group\n"));
                return ERR_MEM;
            }
        }

        /* proceed to next network interface */
        netif = netif->next;
    }

    return err;
}

/**
 * @brief 在一个或多个网络接口上离开组播组。
 *
 * @details 先校验 groupaddr 必须是组播地址且不能是 allsystems。随后遍历
 *          netif_list，对启用了 NETIF_FLAG_IGMP 且地址匹配 ifaddr 的接口查找
 *          组：若引用计数不大于 1，则在本机是最后报告者时发送离开报文、把组
 *          地址从 MAC 过滤中删除并释放组成员；否则只递减引用计数。
 *
 * @param[in] ifaddr    要离开组的接口地址，IP_ADDR_ANY 表示所有 IGMP 接口
 * @param[in] groupaddr 要离开的组播组地址
 *
 * @return 至少在一个接口上离开成功返回 ERR_OK；地址非法或未加入任何组返回
 *         ERR_VAL
 */
err_t igmp_leavegroup(ip_addr_t *ifaddr, ip_addr_t *groupaddr)
{
    err_t              err = ERR_VAL; /* no matching interface */
    struct igmp_group *group;
    struct netif      *netif;

    /* make sure it is multicast address */
    LWIP_ERROR("igmp_leavegroup: attempt to leave non-multicast address", ip_addr_ismulticast(groupaddr), return ERR_VAL;);
    LWIP_ERROR("igmp_leavegroup: attempt to leave allsystems address", (!ip_addr_cmp(groupaddr, &allsystems)), return ERR_VAL;);

    /* loop through netif's */
    netif = netif_list;

    while (netif != NULL) {
        /* Should we leave this interface ? */
        if ((netif->flags & NETIF_FLAG_IGMP) && ((ip_addr_isany(ifaddr) || ip_addr_cmp(&(netif->ip_addr), ifaddr)))) {
            /* find group */
            group = igmp_lookfor_group(netif, groupaddr);

            if (group != NULL) {
                /* Only send a leave if the flag is set according to the state diagram */
                LWIP_DEBUGF(IGMP_DEBUG, ("igmp_leavegroup: Leaving group: "));
                ip_addr_debug_print(IGMP_DEBUG, groupaddr);
                LWIP_DEBUGF(IGMP_DEBUG, ("\n"));

                /* If there is no other use of the group */
                if (group->use <= 1) {
                    /* If we are the last reporter for this group */
                    if (group->last_reporter_flag) {
                        LWIP_DEBUGF(IGMP_DEBUG, ("igmp_leavegroup: sending leaving group\n"));
                        IGMP_STATS_INC(igmp.tx_leave);
                        igmp_send(group, IGMP_LEAVE_GROUP);
                    }

                    /* Disable the group at the MAC level */
                    if (netif->igmp_mac_filter != NULL) {
                        LWIP_DEBUGF(IGMP_DEBUG, ("igmp_leavegroup: igmp_mac_filter(DEL "));
                        ip_addr_debug_print(IGMP_DEBUG, groupaddr);
                        LWIP_DEBUGF(IGMP_DEBUG, (") on if %p\n", netif));
                        netif->igmp_mac_filter(netif, groupaddr, IGMP_DEL_MAC_FILTER);
                    }

                    LWIP_DEBUGF(IGMP_DEBUG, ("igmp_leavegroup: remove group: "));
                    ip_addr_debug_print(IGMP_DEBUG, groupaddr);
                    LWIP_DEBUGF(IGMP_DEBUG, ("\n"));

                    /* Free the group */
                    igmp_remove_group(group);
                } else {
                    /* Decrement group use */
                    group->use--;
                }

                /* Leave on this interface */
                err = ERR_OK;
            } else {
                /* It's not a fatal error on "leavegroup" */
                LWIP_DEBUGF(IGMP_DEBUG, ("igmp_leavegroup: not member of group\n"));
            }
        }

        /* proceed to next network interface */
        netif = netif->next;
    }

    return err;
}

/**
 * @brief IGMP 定时器，需每 IGMP_TMR_INTERVAL 毫秒调用一次。
 *
 * @details 遍历全局组成员链表，递减每个组的剩余定时器；减到 0 时调用
 *          igmp_timeout() 处理该组的延迟报告。
 */
void igmp_tmr(void)
{
    struct igmp_group *group = igmp_group_list;

    while (group != NULL) {
        if (group->timer > 0) {
            group->timer--;

            if (group->timer == 0) {
                igmp_timeout(group);
            }
        }

        group = group->next;
    }
}

/**
 * @brief 组成员定时器到期处理：发送成员关系报告。
 *
 * @details 仅当组处于 IGMP_GROUP_DELAYING_MEMBER 状态时，累加 tx_report 统计
 *          并向该组发送 V2 成员报告；其他状态不做处理。
 *
 * @param[in] group 定时器到期的组成员
 */
static void igmp_timeout(struct igmp_group *group)
{
    /* If the state is IGMP_GROUP_DELAYING_MEMBER then we send a report for this group */
    if (group->group_state == IGMP_GROUP_DELAYING_MEMBER) {
        LWIP_DEBUGF(IGMP_DEBUG, ("igmp_timeout: report membership for group with address "));
        ip_addr_debug_print(IGMP_DEBUG, &(group->group_address));
        LWIP_DEBUGF(IGMP_DEBUG, (" on if %p\n", group->netif));

        IGMP_STATS_INC(igmp.tx_report);
        igmp_send(group, IGMP_V2_MEMB_REPORT);
    }
}

/**
 * @brief 为一个组成员启动延迟报告定时器。
 *
 * @details max_time 为 0 时先提升为 1，然后取 1 ~ (max_time - 1) 之间的随机
 *          值作为 tick 数，由 igmp_tmr() 每次调用递减。
 *
 * @param[in] group    要启动定时器的组成员
 * @param[in] max_time 定时器上限，单位为 IGMP_TMR_INTERVAL 的倍数
 *
 * @note 当 max_time 等于 1 时，表达式 LWIP_RAND() % (max_time - 1) 会对 0 取
 *       模，属于未定义行为（通常触发除零异常）。属代码现状，本批仅登记不改。
 */
static void igmp_start_timer(struct igmp_group *group, u8_t max_time)
{
    /* ensure the input value is > 0 */
    if (max_time == 0) {
        max_time = 1;
    }

    /* ensure the random value is > 0 */
    group->timer = (LWIP_RAND() % (max_time - 1)) + 1;
}

/**
 * @brief 按查询中的最大响应时间安排延迟成员报告。
 *
 * @details 若组当前空闲，或已处于延迟状态但定时器已停/新的 maxresp 更小，则
 *          以 maxresp 为上限重新启动随机定时器，并把状态置为
 *          IGMP_GROUP_DELAYING_MEMBER。
 *
 * @param[in] group   要安排报告的组成员
 * @param[in] maxresp 查询报文中的最大响应时间
 */
static void igmp_delaying_member(struct igmp_group *group, u8_t maxresp)
{
    if ((group->group_state == IGMP_GROUP_IDLE_MEMBER) ||
        ((group->group_state == IGMP_GROUP_DELAYING_MEMBER) && ((group->timer == 0) || (maxresp < group->timer)))) {
        igmp_start_timer(group, maxresp);
        group->group_state = IGMP_GROUP_DELAYING_MEMBER;
    }
}

/**
 * @brief 在指定接口上发送带 Router Alert 选项的 IGMP 报文。
 *
 * @details 构造 4 字节的 Router Alert 选项（0x9404，值 0），累加 igmp.xmit
 *          统计后调用 ip_output_if_opt()，以 TTL=1、TOS=0、协议号
 *          IP_PROTO_IGMP 发出。
 *
 * @param[in] p     待发送的 IGMP 报文
 * @param[in] src   源 IP 地址
 * @param[in] dest  目的 IP 地址
 * @param[in] netif 发送所用的网络接口
 *
 * @return 发送结果，返回值含义见 ip_output_if_opt()
 */
static err_t igmp_ip_output_if(struct pbuf *p, ip_addr_t *src, ip_addr_t *dest, struct netif *netif)
{
    /* This is the "router alert" option */
    u16_t ra[2];
    ra[0] = PP_HTONS(ROUTER_ALERT);
    ra[1] = 0x0000; /* Router shall examine packet */
    IGMP_STATS_INC(igmp.xmit);
    return ip_output_if_opt(p, src, dest, IGMP_TTL, 0, IP_PROTO_IGMP, netif, ra, ROUTER_ALERTLEN);
}

/**
 * @brief 构造并发送一个 IGMP 报文。
 *
 * @details 从 PBUF_RAM 分配 IGMP_MINLEN 字节的报文，源地址取接口地址。V2
 *          成员报告发往组地址并置 last_reporter_flag；离开报文发往 allrouters
 *          组。两种情况都写入消息类型、maxresp=0、计算 IGMP 校验和，再通过
 *          igmp_ip_output_if() 发出。其他类型不实际发送。最后释放临时 pbuf；
 *          分配失败时累加 memerr 统计。
 *
 * @param[in] group 报文所属的组成员
 * @param[in] type  要发送的 IGMP 消息类型
 */
static void igmp_send(struct igmp_group *group, u8_t type)
{
    struct pbuf     *p    = NULL;
    struct igmp_msg *igmp = NULL;
    ip_addr_t        src  = *IP_ADDR_ANY;
    ip_addr_t       *dest = NULL;

    /* IP header + "router alert" option + IGMP header */
    p                     = pbuf_alloc(PBUF_TRANSPORT, IGMP_MINLEN, PBUF_RAM);

    if (p) {
        igmp = (struct igmp_msg *)p->payload;
        LWIP_ASSERT("igmp_send: check that first pbuf can hold struct igmp_msg", (p->len >= sizeof(struct igmp_msg)));
        ip_addr_copy(src, group->netif->ip_addr);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (type == IGMP_V2_MEMB_REPORT) {
            dest = &(group->group_address);
            ip_addr_copy(igmp->igmp_group_address, group->group_address);
            group->last_reporter_flag = 1; /* Remember we were the last to report */
        } else {
            if (type == IGMP_LEAVE_GROUP) {
                dest = &allrouters;
                ip_addr_copy(igmp->igmp_group_address, group->group_address);
            }
        }

        if ((type == IGMP_V2_MEMB_REPORT) || (type == IGMP_LEAVE_GROUP)) {
            igmp->igmp_msgtype  = type;
            igmp->igmp_maxresp  = 0;
            igmp->igmp_checksum = 0;
            igmp->igmp_checksum = inet_chksum(igmp, IGMP_MINLEN);

            igmp_ip_output_if(p, &src, dest, group->netif);
        }

        pbuf_free(p);
    } else {
        LWIP_DEBUGF(IGMP_DEBUG, ("igmp_send: not enough memory for igmp_send\n"));
        IGMP_STATS_INC(igmp.memerr);
    }
}

#endif /* LWIP_IGMP */
