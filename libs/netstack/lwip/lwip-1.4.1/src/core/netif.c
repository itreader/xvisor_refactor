/**
 * @file netif.c
 * @brief lwIP 网络接口抽象层实现。
 *
 * lwIP network interface abstraction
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

#include "lwip/def.h"
#include "lwip/igmp.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/snmp.h"
#include "lwip/stats.h"
#include "lwip/tcp_impl.h"
#include "netif/etharp.h"
#if ENABLE_LOOPBACK
#include "lwip/sys.h"
#if LWIP_NETIF_LOOPBACK_MULTITHREADING
#include "lwip/tcpip.h"
#endif /* LWIP_NETIF_LOOPBACK_MULTITHREADING */
#endif /* ENABLE_LOOPBACK */

#if LWIP_AUTOIP
#include "lwip/autoip.h"
#endif /* LWIP_AUTOIP */
#if LWIP_DHCP
#include "lwip/dhcp.h"
#endif /* LWIP_DHCP */

#if LWIP_NETIF_STATUS_CALLBACK
#define NETIF_STATUS_CALLBACK(n)                                                                                                                     \
    do {                                                                                                                                             \
        if (n->status_callback) {                                                                                                                    \
            (n->status_callback)(n);                                                                                                                 \
        }                                                                                                                                            \
    } while (0)
#else
#define NETIF_STATUS_CALLBACK(n)
#endif /* LWIP_NETIF_STATUS_CALLBACK */

#if LWIP_NETIF_LINK_CALLBACK
#define NETIF_LINK_CALLBACK(n)                                                                                                                       \
    do {                                                                                                                                             \
        if (n->link_callback) {                                                                                                                      \
            (n->link_callback)(n);                                                                                                                   \
        }                                                                                                                                            \
    } while (0)
#else
#define NETIF_LINK_CALLBACK(n)
#endif /* LWIP_NETIF_LINK_CALLBACK */

struct netif *netif_list    = NULL;
struct netif *netif_default = NULL;

static u8_t netif_num;

#if LWIP_HAVE_LOOPIF
static struct netif loop_netif;

/**
 * @brief 初始化回环网络接口。
 *
 * @details 设置 SNMP 接口类型为软件回环、接口名为 "lo"，并把 output 回调
 *          指向 netif_loop_output()，使发往该接口的报文直接回送给本机协议栈。
 *
 * @param[in,out] netif 待初始化的回环 netif
 *
 * @return 恒为 ERR_OK
 */
static err_t netif_loopif_init(struct netif *netif)
{
    /* initialize the snmp variables and counters inside the struct netif
     * ifSpeed: no assumption can be made!
     */
    NETIF_INIT_SNMP(netif, snmp_ifType_softwareLoopback, 0);

    netif->name[0] = 'l';
    netif->name[1] = 'o';
    netif->output  = netif_loop_output;
    return ERR_OK;
}
#endif /* LWIP_HAVE_LOOPIF */

/**
 * @brief 初始化 lwIP 网络接口模块。
 *
 * @details 仅在 LWIP_HAVE_LOOPIF 打开时创建一个回环接口：地址 127.0.0.1、
 *          掩码 255.0.0.0、网关 127.0.0.1，输入回调在 NO_SYS 模式下为
 *          ip_input()，否则为 tcpip_input()；添加后立即置为 up。
 */
void netif_init(void)
{
#if LWIP_HAVE_LOOPIF
    ip_addr_t loop_ipaddr, loop_netmask, loop_gw;
    IP4_ADDR(&loop_gw, 127, 0, 0, 1);
    IP4_ADDR(&loop_ipaddr, 127, 0, 0, 1);
    IP4_ADDR(&loop_netmask, 255, 0, 0, 0);

#if NO_SYS
    netif_add(&loop_netif, &loop_ipaddr, &loop_netmask, &loop_gw, NULL, netif_loopif_init, ip_input);
#else  /* NO_SYS */
    netif_add(&loop_netif, &loop_ipaddr, &loop_netmask, &loop_gw, NULL, netif_loopif_init, tcpip_input);
#endif /* NO_SYS */
    netif_set_up(&loop_netif);

#endif /* LWIP_HAVE_LOOPIF */
}

/**
 * @brief 把一个网络接口添加到 lwIP 的 netif 链表。
 *
 * @details 先清零地址与标志、清空 DHCP/AutoIP/回调/IGMP/回环等成员，记录
 *          state、分配接口序号 netif->num、保存 input 回调并清除硬件地址提示；
 *          然后调用 netif_set_addr() 设置地址，执行调用者提供的 init 回调；
 *          成功后把 netif 头插到 netif_list，并在设置 NETIF_FLAG_IGMP 时启动
 *          IGMP。
 *
 * @param[in,out] netif   调用者预分配的 netif 结构
 * @param[in]     ipaddr  新接口的 IP 地址
 * @param[in]     netmask 新接口的子网掩码
 * @param[in]     gw      新接口的默认网关
 * @param[in]     state   传给新接口的不透明数据
 * @param[in]     init    接口初始化回调，不能为 NULL
 * @param[in]     input   把入口报文上交协议栈的输入回调
 *
 * @return 添加成功的 netif；init 回调失败时返回 NULL
 */
struct netif *netif_add(
    struct netif *netif, ip_addr_t *ipaddr, ip_addr_t *netmask, ip_addr_t *gw, void *state, netif_init_fn init, netif_input_fn input)
{

    LWIP_ASSERT("No init function given", init != NULL);

    /* reset new interface configuration state */
    ip_addr_set_zero(&netif->ip_addr);
    ip_addr_set_zero(&netif->netmask);
    ip_addr_set_zero(&netif->gw);
    netif->flags = 0;
#if LWIP_DHCP
    /* netif not under DHCP control by default */
    netif->dhcp = NULL;
#endif /* LWIP_DHCP */
#if LWIP_AUTOIP
    /* netif not under AutoIP control by default */
    netif->autoip = NULL;
#endif /* LWIP_AUTOIP */
#if LWIP_NETIF_STATUS_CALLBACK
    netif->status_callback = NULL;
#endif /* LWIP_NETIF_STATUS_CALLBACK */
#if LWIP_NETIF_LINK_CALLBACK
    netif->link_callback = NULL;
#endif /* LWIP_NETIF_LINK_CALLBACK */
#if LWIP_IGMP
    netif->igmp_mac_filter = NULL;
#endif /* LWIP_IGMP */
#if ENABLE_LOOPBACK
    netif->loop_first = NULL;
    netif->loop_last  = NULL;
#endif /* ENABLE_LOOPBACK */

    /* remember netif specific state information data */
    netif->state = state;
    netif->num   = netif_num++;
    netif->input = input;
    NETIF_SET_HWADDRHINT(netif, NULL);
#if ENABLE_LOOPBACK && LWIP_LOOPBACK_MAX_PBUFS
    netif->loop_cnt_current = 0;
#endif /* ENABLE_LOOPBACK && LWIP_LOOPBACK_MAX_PBUFS */

    netif_set_addr(netif, ipaddr, netmask, gw);

    /* call user specified initialization function for netif */
    if (init(netif) != ERR_OK) {
        return NULL;
    }

    /* add this netif to the list */
    netif->next = netif_list;
    netif_list  = netif;
    snmp_inc_iflist();

#if LWIP_IGMP

    /* start IGMP processing */
    if (netif->flags & NETIF_FLAG_IGMP) {
        igmp_start(netif);
    }

#endif /* LWIP_IGMP */

    LWIP_DEBUGF(NETIF_DEBUG, ("netif: added interface %c%c IP addr ", netif->name[0], netif->name[1]));
    ip_addr_debug_print(NETIF_DEBUG, ipaddr);
    LWIP_DEBUGF(NETIF_DEBUG, (" netmask "));
    ip_addr_debug_print(NETIF_DEBUG, netmask);
    LWIP_DEBUGF(NETIF_DEBUG, (" gw "));
    ip_addr_debug_print(NETIF_DEBUG, gw);
    LWIP_DEBUGF(NETIF_DEBUG, ("\n"));
    return netif;
}

/**
 * @brief 一次性修改网络接口的 IP 地址、子网掩码和默认网关。
 *
 * @details 依次调用 netif_set_ipaddr()、netif_set_netmask() 和
 *          netif_set_gw()。
 *
 * @param[in,out] netif   要修改的网络接口
 * @param[in]     ipaddr  新的 IP 地址
 * @param[in]     netmask 新的子网掩码
 * @param[in]     gw      新的默认网关
 */
void netif_set_addr(struct netif *netif, ip_addr_t *ipaddr, ip_addr_t *netmask, ip_addr_t *gw)
{
    netif_set_ipaddr(netif, ipaddr);
    netif_set_netmask(netif, netmask);
    netif_set_gw(netif, gw);
}

/**
 * @brief 从 lwIP 的 netif 链表中移除一个网络接口。
 *
 * @details 先停止该接口上的 IGMP；若接口处于 up 状态则先调用
 *          netif_set_down() 触发状态回调并清理 ARP 表；随后删除其 SNMP 索引，
 *          从 netif_list 中摘除（兼容表头与表中间两种情况），若它是默认接口
 *          则把默认接口清空，最后调用 remove_callback。
 *
 * @param[in,out] netif 要移除的网络接口，为 NULL 时直接返回
 */
void netif_remove(struct netif *netif)
{
    if (netif == NULL) {
        return;
    }

#if LWIP_IGMP

    /* stop IGMP processing */
    if (netif->flags & NETIF_FLAG_IGMP) {
        igmp_stop(netif);
    }

#endif /* LWIP_IGMP */

    if (netif_is_up(netif)) {
        /* set netif down before removing (call callback function) */
        netif_set_down(netif);
    }

    snmp_delete_ipaddridx_tree(netif);

    /*  is it the first netif? */
    if (netif_list == netif) {
        netif_list = netif->next;
    } else {
        /*  look for netif further down the list */
        struct netif *tmpNetif;

        for (tmpNetif = netif_list; tmpNetif != NULL; tmpNetif = tmpNetif->next) {
            if (tmpNetif->next == netif) {
                tmpNetif->next = netif->next;
                break;
            }
        }

        if (tmpNetif == NULL) {
            return; /*  we didn't find any netif today */
        }
    }

    snmp_dec_iflist();

    /* this netif is default? */
    if (netif_default == netif) {
        /* reset default netif */
        netif_set_default(NULL);
    }

#if LWIP_NETIF_REMOVE_CALLBACK

    if (netif->remove_callback) {
        netif->remove_callback(netif);
    }

#endif /* LWIP_NETIF_REMOVE_CALLBACK */
    LWIP_DEBUGF(NETIF_DEBUG, ("netif_remove: removed netif\n"));
}

/**
 * @brief 按名字查找网络接口。
 *
 * @details 名字格式为两个字符的接口名加一位 ASCII 数字序号（如 "en0"），
 *          函数取 name[2] 换算成序号，再遍历 netif_list 比较序号与
 *          name[0..1]。
 *
 * @param[in] name 接口名，至少包含 3 个字符
 *
 * @return 找到的网络接口；未找到或 name 为 NULL 时返回 NULL
 *
 * @note 函数直接读取 name[2]，不校验字符串实际长度，传入短于 3 字节的
 *       字符串会越界读取。属代码现状，本批仅登记不改。
 */
struct netif *netif_find(char *name)
{
    struct netif *netif;
    u8_t          num;

    if (name == NULL) {
        return NULL;
    }

    num = name[2] - '0';

    for (netif = netif_list; netif != NULL; netif = netif->next) {
        if (num == netif->num && name[0] == netif->name[0] && name[1] == netif->name[1]) {
            LWIP_DEBUGF(NETIF_DEBUG, ("netif_find: found %c%c\n", name[0], name[1]));
            return netif;
        }
    }

    LWIP_DEBUGF(NETIF_DEBUG, ("netif_find: didn't find %c%c\n", name[0], name[1]));
    return NULL;
}

/**
 * @brief 修改网络接口的 IP 地址。
 *
 * @details 地址确实发生变化且开启 LWIP_TCP 时，会中止所有绑定在旧地址上的
 *          活动 TCP 连接（开启 LWIP_AUTOIP 时链路本地地址的连接除外，见
 *          RFC 3927 第 1.9 节），并把绑定在旧地址上的监听 pcb 改绑到新地址；
 *          随后更新 SNMP 的地址/路由索引，最后写入 netif->ip_addr。代码中
 *          仍保留处理过时 pcb 的 TODO。
 *
 * @param[in,out] netif  要修改的网络接口
 * @param[in]     ipaddr 新的 IP 地址
 */
void netif_set_ipaddr(struct netif *netif, ip_addr_t *ipaddr)
{
    /* TODO: Handling of obsolete pcbs */
    /* See:  http://mail.gnu.org/archive/html/lwip-users/2003-03/msg00118.html */
#if LWIP_TCP
    struct tcp_pcb        *pcb;
    struct tcp_pcb_listen *lpcb;

    /* address is actually being changed? */
    if (ipaddr && (ip_addr_cmp(ipaddr, &(netif->ip_addr))) == 0) {
        /* extern struct tcp_pcb *tcp_active_pcbs; defined by tcp.h */
        LWIP_DEBUGF(NETIF_DEBUG | LWIP_DBG_STATE, ("netif_set_ipaddr: netif address being changed\n"));
        pcb = tcp_active_pcbs;

        while (pcb != NULL) {
            /* PCB bound to current local interface address? */
            if (ip_addr_cmp(&(pcb->local_ip), &(netif->ip_addr))
#if LWIP_AUTOIP
                /* connections to link-local addresses must persist (RFC3927 ch. 1.9) */
                && !ip_addr_islinklocal(&(pcb->local_ip))
#endif /* LWIP_AUTOIP */
            ) {
                /* this connection must be aborted */
                struct tcp_pcb *next = pcb->next;
                LWIP_DEBUGF(NETIF_DEBUG | LWIP_DBG_STATE, ("netif_set_ipaddr: aborting TCP pcb %p\n", (void *)pcb));
                tcp_abort(pcb);
                pcb = next;
            } else {
                pcb = pcb->next;
            }
        }

        for (lpcb = tcp_listen_pcbs.listen_pcbs; lpcb != NULL; lpcb = lpcb->next) {
            /* PCB bound to current local interface address? */
            if ((!(ip_addr_isany(&(lpcb->local_ip)))) && (ip_addr_cmp(&(lpcb->local_ip), &(netif->ip_addr)))) {
                /* The PCB is listening to the old ipaddr and
                 * is set to listen to the new one instead */
                ip_addr_set(&(lpcb->local_ip), ipaddr);
            }
        }
    }

#endif
    snmp_delete_ipaddridx_tree(netif);
    snmp_delete_iprteidx_tree(0, netif);
    /* set new IP address to netif */
    ip_addr_set(&(netif->ip_addr), ipaddr);
    snmp_insert_ipaddridx_tree(netif);
    snmp_insert_iprteidx_tree(0, netif);

    LWIP_DEBUGF(
        NETIF_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
        ("netif: IP address of interface %c%c set to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", netif->name[0], netif->name[1],
         ip4_addr1_16(&netif->ip_addr), ip4_addr2_16(&netif->ip_addr), ip4_addr3_16(&netif->ip_addr), ip4_addr4_16(&netif->ip_addr)));
}

/**
 * @brief 修改网络接口的默认网关。
 *
 * @param[in,out] netif 要修改的网络接口
 * @param[in]     gw    新的默认网关
 */
void netif_set_gw(struct netif *netif, ip_addr_t *gw)
{
    ip_addr_set(&(netif->gw), gw);
    LWIP_DEBUGF(
        NETIF_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
        ("netif: GW address of interface %c%c set to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", netif->name[0], netif->name[1],
         ip4_addr1_16(&netif->gw), ip4_addr2_16(&netif->gw), ip4_addr3_16(&netif->gw), ip4_addr4_16(&netif->gw)));
}

/**
 * @brief 修改网络接口的子网掩码。
 *
 * @details 更新前先删除旧的 SNMP 路由索引，写入新掩码后再重建索引。
 *
 * @param[in,out] netif   要修改的网络接口
 * @param[in]     netmask 新的子网掩码
 */
void netif_set_netmask(struct netif *netif, ip_addr_t *netmask)
{
    snmp_delete_iprteidx_tree(0, netif);
    /* set new netmask to netif */
    ip_addr_set(&(netif->netmask), netmask);
    snmp_insert_iprteidx_tree(0, netif);
    LWIP_DEBUGF(
        NETIF_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
        ("netif: netmask of interface %c%c set to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", netif->name[0], netif->name[1],
         ip4_addr1_16(&netif->netmask), ip4_addr2_16(&netif->netmask), ip4_addr3_16(&netif->netmask), ip4_addr4_16(&netif->netmask)));
}

/**
 * @brief 设置默认网络接口。
 *
 * @details 默认接口用于转发找不到具体路由的报文。传入 NULL 表示删除默认
 *          路由；否则安装默认路由并记录 netif_default。
 *
 * @param[in] netif 要设为默认的接口，NULL 表示取消默认接口
 */
void netif_set_default(struct netif *netif)
{
    if (netif == NULL) {
        /* remove default route */
        snmp_delete_iprteidx_tree(1, netif);
    } else {
        /* install default route */
        snmp_insert_iprteidx_tree(1, netif);
    }

    netif_default = netif;
    LWIP_DEBUGF(NETIF_DEBUG, ("netif: setting default interface %c%c\n", netif ? netif->name[0] : '\'', netif ? netif->name[1] : '\''));
}

/**
 * @brief 启用网络接口，使其可以处理流量。
 *
 * @details 仅在接口尚未 up 时动作：置位 NETIF_FLAG_UP、记录 SNMP 时间戳、
 *          调用状态回调；若链路已 up，则对以太网接口发送免费 ARP，并在开启
 *          IGMP 时重新上报组播成员关系。
 *
 * @param[in,out] netif 要启用的网络接口
 *
 * @note 在已 down 的接口上启用 DHCP 后，配置完成时该接口会自动 up，参见
 *       dhcp_start()。
 */
void netif_set_up(struct netif *netif)
{
    if (!(netif->flags & NETIF_FLAG_UP)) {
        netif->flags |= NETIF_FLAG_UP;

#if LWIP_SNMP
        snmp_get_sysuptime(&netif->ts);
#endif /* LWIP_SNMP */

        NETIF_STATUS_CALLBACK(netif);

        if (netif->flags & NETIF_FLAG_LINK_UP) {
#if LWIP_ARP

            /* For Ethernet network interfaces, we would like to send a "gratuitous ARP" */
            if (netif->flags & (NETIF_FLAG_ETHARP)) {
                etharp_gratuitous(netif);
            }

#endif /* LWIP_ARP */

#if LWIP_IGMP

            /* resend IGMP memberships */
            if (netif->flags & NETIF_FLAG_IGMP) {
                igmp_report_groups(netif);
            }

#endif /* LWIP_IGMP */
        }
    }
}

/**
 * @brief 关闭网络接口，停止其流量处理。
 *
 * @details 仅在接口处于 up 时动作：清除 NETIF_FLAG_UP、记录 SNMP 时间戳、
 *          清理该接口的 ARP 表项，最后调用状态回调。
 *
 * @param[in,out] netif 要关闭的网络接口
 *
 * @note 在已 down 的接口上启用 DHCP 后，配置完成时该接口会自动 up，参见
 *       dhcp_start()。
 */
void netif_set_down(struct netif *netif)
{
    if (netif->flags & NETIF_FLAG_UP) {
        netif->flags &= ~NETIF_FLAG_UP;
#if LWIP_SNMP
        snmp_get_sysuptime(&netif->ts);
#endif

#if LWIP_ARP

        if (netif->flags & NETIF_FLAG_ETHARP) {
            etharp_cleanup_netif(netif);
        }

#endif /* LWIP_ARP */
        NETIF_STATUS_CALLBACK(netif);
    }
}

#if LWIP_NETIF_STATUS_CALLBACK
/**
 * @brief 设置接口 up/down 状态变化时调用的回调。
 *
 * @details 仅在 LWIP_NETIF_STATUS_CALLBACK 打开时编译，netif 非 NULL 时保存
 *          回调指针。
 *
 * @param[in,out] netif            网络接口
 * @param[in]     status_callback  状态回调函数
 */
void netif_set_status_callback(struct netif *netif, netif_status_callback_fn status_callback)
{
    if (netif) {
        netif->status_callback = status_callback;
    }
}
#endif /* LWIP_NETIF_STATUS_CALLBACK */

#if LWIP_NETIF_REMOVE_CALLBACK
/**
 * @brief 设置接口被移除时调用的回调。
 *
 * @details 仅在 LWIP_NETIF_REMOVE_CALLBACK 打开时编译，netif 非 NULL 时保存
 *          回调指针。
 *
 * @param[in,out] netif           网络接口
 * @param[in]     remove_callback 移除回调函数
 */
void netif_set_remove_callback(struct netif *netif, netif_status_callback_fn remove_callback)
{
    if (netif) {
        netif->remove_callback = remove_callback;
    }
}
#endif /* LWIP_NETIF_REMOVE_CALLBACK */

/**
 * @brief 由驱动在链路变为 up 时调用。
 *
 * @details 仅在链路尚未 up 时动作：置位 NETIF_FLAG_LINK_UP；若接口受 DHCP
 *          或 AutoIP 管理，分别通知其网络环境已变化；若接口本身已 up，则对
 *          以太网接口发送免费 ARP，并在开启 IGMP 时重新上报组播成员关系；
 *          最后调用链路回调。
 *
 * @param[in,out] netif 链路变为 up 的网络接口
 */
void netif_set_link_up(struct netif *netif)
{
    if (!(netif->flags & NETIF_FLAG_LINK_UP)) {
        netif->flags |= NETIF_FLAG_LINK_UP;

#if LWIP_DHCP

        if (netif->dhcp) {
            dhcp_network_changed(netif);
        }

#endif /* LWIP_DHCP */

#if LWIP_AUTOIP

        if (netif->autoip) {
            autoip_network_changed(netif);
        }

#endif /* LWIP_AUTOIP */

        if (netif->flags & NETIF_FLAG_UP) {
#if LWIP_ARP

            /* For Ethernet network interfaces, we would like to send a "gratuitous ARP" */
            if (netif->flags & NETIF_FLAG_ETHARP) {
                etharp_gratuitous(netif);
            }

#endif /* LWIP_ARP */

#if LWIP_IGMP

            /* resend IGMP memberships */
            if (netif->flags & NETIF_FLAG_IGMP) {
                igmp_report_groups(netif);
            }

#endif /* LWIP_IGMP */
        }

        NETIF_LINK_CALLBACK(netif);
    }
}

/**
 * @brief 由驱动在链路变为 down 时调用。
 *
 * @details 仅在链路处于 up 时动作：清除 NETIF_FLAG_LINK_UP 并调用链路回调。
 *
 * @param[in,out] netif 链路变为 down 的网络接口
 */
void netif_set_link_down(struct netif *netif)
{
    if (netif->flags & NETIF_FLAG_LINK_UP) {
        netif->flags &= ~NETIF_FLAG_LINK_UP;
        NETIF_LINK_CALLBACK(netif);
    }
}

#if LWIP_NETIF_LINK_CALLBACK
/**
 * @brief 设置链路 up/down 变化时调用的回调。
 *
 * @details 仅在 LWIP_NETIF_LINK_CALLBACK 打开时编译，netif 非 NULL 时保存
 *          回调指针。
 *
 * @param[in,out] netif         网络接口
 * @param[in]     link_callback 链路回调函数
 */
void netif_set_link_callback(struct netif *netif, netif_status_callback_fn link_callback)
{
    if (netif) {
        netif->link_callback = link_callback;
    }
}
#endif /* LWIP_NETIF_LINK_CALLBACK */

#if ENABLE_LOOPBACK
/**
 * @brief 把 IP 报文发往同一接口上的回环接收路径。
 *
 * @details 分配一个 PBUF_LINK 类型的 pbuf，把整条 pbuf 链 p 拷贝进去；开启
 *          LWIP_LOOPBACK_MAX_PBUFS 时先检查队列长度是否会溢出或超过上限。
 *          随后在 SYS_ARCH 保护下把拷贝追加到 netif 的回环队列，更新统计；
 *          多线程模式下再通过 tcpip_callback() 调度 netif_poll() 处理队列。
 *
 * @param[in,out] netif  网络接口
 * @param[in]     p      要“发送”的 IP 报文
 * @param[in]     ipaddr 目的 IP 地址（本实现未使用）
 *
 * @return ERR_OK 表示已入队；ERR_MEM 表示 pbuf 分配失败或队列超限；其余为
 *         pbuf_copy() 的错误码
 */
err_t netif_loop_output(struct netif *netif, struct pbuf *p, ip_addr_t *ipaddr)
{
    struct pbuf *r;
    err_t        err;
    struct pbuf *last;
#if LWIP_LOOPBACK_MAX_PBUFS
    u8_t clen = 0;
#endif /* LWIP_LOOPBACK_MAX_PBUFS */
    /* If we have a loopif, SNMP counters are adjusted for it,
     * if not they are adjusted for 'netif'. */
#if LWIP_SNMP
#if LWIP_HAVE_LOOPIF
    struct netif *stats_if = &loop_netif;
#else  /* LWIP_HAVE_LOOPIF */
    struct netif *stats_if = netif;
#endif /* LWIP_HAVE_LOOPIF */
#endif /* LWIP_SNMP */
    SYS_ARCH_DECL_PROTECT(lev);
    LWIP_UNUSED_ARG(ipaddr);

    /* Allocate a new pbuf */
    r = pbuf_alloc(PBUF_LINK, p->tot_len, PBUF_RAM);

    if (r == NULL) {
        LINK_STATS_INC(link.memerr);
        LINK_STATS_INC(link.drop);
        snmp_inc_ifoutdiscards(stats_if);
        return ERR_MEM;
    }

#if LWIP_LOOPBACK_MAX_PBUFS
    clen = pbuf_clen(r);

    /* check for overflow or too many pbuf on queue */
    if (((netif->loop_cnt_current + clen) < netif->loop_cnt_current) || ((netif->loop_cnt_current + clen) > LWIP_LOOPBACK_MAX_PBUFS)) {
        pbuf_free(r);
        LINK_STATS_INC(link.memerr);
        LINK_STATS_INC(link.drop);
        snmp_inc_ifoutdiscards(stats_if);
        return ERR_MEM;
    }

    netif->loop_cnt_current += clen;
#endif /* LWIP_LOOPBACK_MAX_PBUFS */

    /* Copy the whole pbuf queue p into the single pbuf r */
    if ((err = pbuf_copy(r, p)) != ERR_OK) {
        pbuf_free(r);
        LINK_STATS_INC(link.memerr);
        LINK_STATS_INC(link.drop);
        snmp_inc_ifoutdiscards(stats_if);
        return err;
    }

    /* Put the packet on a linked list which gets emptied through calling
       netif_poll(). */

    /* let last point to the last pbuf in chain r */
    for (last = r; last->next != NULL; last = last->next) {
    }

    SYS_ARCH_PROTECT(lev);

    if (netif->loop_first != NULL) {
        LWIP_ASSERT("if first != NULL, last must also be != NULL", netif->loop_last != NULL);
        netif->loop_last->next = r;
        netif->loop_last       = last;
    } else {
        netif->loop_first = r;
        netif->loop_last  = last;
    }

    SYS_ARCH_UNPROTECT(lev);

    LINK_STATS_INC(link.xmit);
    snmp_add_ifoutoctets(stats_if, p->tot_len);
    snmp_inc_ifoutucastpkts(stats_if);

#if LWIP_NETIF_LOOPBACK_MULTITHREADING
    /* For multithreading environment, schedule a call to netif_poll */
    tcpip_callback((tcpip_callback_fn)netif_poll, netif);
#endif /* LWIP_NETIF_LOOPBACK_MULTITHREADING */

    return ERR_OK;
}

/**
 * @brief 处理网络接口回环队列中的报文。
 *
 * @details 循环从 netif->loop_first 取出完整的一条 pbuf 链（按 len/tot_len
 *          找到链尾），在 SYS_ARCH 保护下将其从队列摘除并维护队列计数，然后
 *          更新统计并调用 ip_input() 上交协议栈；ip_input() 失败时释放该
 *          pbuf。队列为空后返回。应用主循环需周期调用本函数，以避免
 *          tcp_input() 等不可重入函数被重入。
 *
 * @param[in,out] netif 要处理的网络接口
 */
void netif_poll(struct netif *netif)
{
    struct pbuf *in;
    /* If we have a loopif, SNMP counters are adjusted for it,
     * if not they are adjusted for 'netif'. */
#if LWIP_SNMP
#if LWIP_HAVE_LOOPIF
    struct netif *stats_if = &loop_netif;
#else  /* LWIP_HAVE_LOOPIF */
    struct netif *stats_if = netif;
#endif /* LWIP_HAVE_LOOPIF */
#endif /* LWIP_SNMP */
    SYS_ARCH_DECL_PROTECT(lev);

    do {
        /* Get a packet from the list. With SYS_LIGHTWEIGHT_PROT=1, this is protected */
        SYS_ARCH_PROTECT(lev);
        in = netif->loop_first;

        if (in != NULL) {
            struct pbuf *in_end = in;
#if LWIP_LOOPBACK_MAX_PBUFS
            u8_t clen = pbuf_clen(in);
            /* adjust the number of pbufs on queue */
            LWIP_ASSERT("netif->loop_cnt_current underflow", ((netif->loop_cnt_current - clen) < netif->loop_cnt_current));
            netif->loop_cnt_current -= clen;
#endif /* LWIP_LOOPBACK_MAX_PBUFS */

            while (in_end->len != in_end->tot_len) {
                LWIP_ASSERT("bogus pbuf: len != tot_len but next == NULL!", in_end->next != NULL);
                in_end = in_end->next;
            }

            /* 'in_end' now points to the last pbuf from 'in' */
            if (in_end == netif->loop_last) {
                /* this was the last pbuf in the list */
                netif->loop_first = netif->loop_last = NULL;
            } else {
                /* pop the pbuf off the list */
                netif->loop_first = in_end->next;
                LWIP_ASSERT("should not be null since first != last!", netif->loop_first != NULL);
            }

            /* De-queue the pbuf from its successors on the 'loop_' list. */
            in_end->next = NULL;
        }

        SYS_ARCH_UNPROTECT(lev);

        if (in != NULL) {
            LINK_STATS_INC(link.recv);
            snmp_add_ifinoctets(stats_if, in->tot_len);
            snmp_inc_ifinucastpkts(stats_if);

            /* loopback packets are always IP packets! */
            if (ip_input(in, netif) != ERR_OK) {
                pbuf_free(in);
            }

            /* Don't reference the packet any more! */
            in = NULL;
        }

        /* go on while there is a packet on the list */
    } while (netif->loop_first != NULL);
}

#if !LWIP_NETIF_LOOPBACK_MULTITHREADING
/**
 * @brief 对所有网络接口调用 netif_poll()。
 *
 * @details 仅在非多线程回环模式（未定义
 *          LWIP_NETIF_LOOPBACK_MULTITHREADING）下编译，遍历 netif_list 逐个
 *          处理回环队列。
 */
void netif_poll_all(void)
{
    struct netif *netif = netif_list;

    /* loop through netifs */
    while (netif != NULL) {
        netif_poll(netif);
        /* proceed to next network interface */
        netif = netif->next;
    }
}
#endif /* !LWIP_NETIF_LOOPBACK_MULTITHREADING */
#endif /* ENABLE_LOOPBACK */
