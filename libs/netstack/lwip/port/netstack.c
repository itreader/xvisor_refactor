/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file netstack.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief netstack APIs using lwIP library
 */

#include <libs/netstack.h>
#include <vmm_completion.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#include "lwip/debug.h"
#include "lwip/def.h"
#include "lwip/dhcp.h"
#include "lwip/icmp.h"
#include "lwip/inet.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip_addr.h"
#include "lwip/mem.h"
#include "lwip/netif.h"
#include "lwip/opt.h"
#include "lwip/pbuf.h"
#include "lwip/raw.h"
#include "lwip/sockets.h"
#include "lwip/stats.h"
#include "lwip/tcpip.h"

#include "netif/etharp.h"

#define MODULE_DESC      "lwIP Network Stack"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY NETSTACK_IPRIORITY
#define MODULE_INIT      lwip_netstack_init
#define MODULE_EXIT      lwip_netstack_exit

#define IFNAME0          'e'
#define IFNAME1          'n'

#define MAX_FRAME_LEN    1518

#undef PING_USE_SOCKETS

/** ping receive timeout - in milliseconds */
#define PING_RCV_TIMEO 5000

/** ping delay - in nanoseconds */
#define PING_DELAY_NS  5000000000ULL

/** ping identifier - must fit on a u16_t */
#define PING_ID        0xAFAF

struct lwip_netstack {
    struct netif        nif;
    struct vmm_netport *port;
#if !defined(PING_USE_SOCKETS)
    vmm_mutex_t                 ping_lock;
    ip_addr_t                   ping_addr;
    uint16_t                    ping_seq_num;
    uint64_t                    ping_send_tstamp;
    uint64_t                    ping_recv_tstamp;
    struct raw_pcb             *ping_pcb;
    struct netstack_echo_reply *ping_reply;
    vmm_completion_t            ping_done;
#endif
};

static struct lwip_netstack lns;

/**
 * @brief 获取网络协议栈的名称
 *
 * @return 静态字符串 "lwIP"
 */

char *netstack_get_name(void)
{
    return "lwIP";
}

VMM_ERR_XPORT_SYMBOL(netstack_get_name);

/**
 * @brief 在默认网络接口上启动 DHCP 客户端以自动获取地址
 *
 * @return VMM_OK 表示 DHCP 已启动，VMM_ERR_FAIL 表示启动失败
 *
 * @note 重复调用会重新发起 DHCP 流程并覆盖已有地址；属代码现状，本批仅登记不改。
 */

int netstack_dhcp_request(void)
{
    if (dhcp_start(&lns.nif)) {
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_dhcp_request);

/**
 * @brief 设置网络接口的 IPv4 地址
 *
 * @param[in] addr 4 字节的 IP 地址（网络序字节数组）
 *
 * @return 恒返回 VMM_OK
 */

int netstack_set_ipaddr(uint8_t *addr)
{
    ip_addr_t ipaddr;
    IP4_ADDR(&ipaddr, addr[0], addr[1], addr[2], addr[3]);
    netif_set_ipaddr(&lns.nif, &ipaddr);
    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_set_ipaddr);

/**
 * @brief 读取网络接口当前的 IPv4 地址
 *
 * @param[out] addr 用于返回 4 字节 IP 地址的缓冲区
 *
 * @return 恒返回 VMM_OK
 */

int netstack_get_ipaddr(uint8_t *addr)
{
    addr[0] = ip4_addr1(&lns.nif.ip_addr);
    addr[1] = ip4_addr2(&lns.nif.ip_addr);
    addr[2] = ip4_addr3(&lns.nif.ip_addr);
    addr[3] = ip4_addr4(&lns.nif.ip_addr);
    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_get_ipaddr);

/**
 * @brief 设置网络接口的子网掩码
 *
 * @param[in] addr 4 字节的子网掩码（网络序字节数组）
 *
 * @return 恒返回 VMM_OK
 */

int netstack_set_ipmask(uint8_t *addr)
{
    ip_addr_t netmask;
    IP4_ADDR(&netmask, addr[0], addr[1], addr[2], addr[3]);
    netif_set_netmask(&lns.nif, &netmask);
    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_set_ipmask);

/**
 * @brief 读取网络接口当前的子网掩码
 *
 * @param[out] addr 用于返回 4 字节子网掩码的缓冲区
 *
 * @return 恒返回 VMM_OK
 */

int netstack_get_ipmask(uint8_t *addr)
{
    addr[0] = ip4_addr1(&lns.nif.netmask);
    addr[1] = ip4_addr2(&lns.nif.netmask);
    addr[2] = ip4_addr3(&lns.nif.netmask);
    addr[3] = ip4_addr4(&lns.nif.netmask);
    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_get_ipmask);

/**
 * @brief 设置网络接口的默认网关地址
 *
 * @param[in] addr 4 字节的网关 IP 地址（网络序字节数组）
 *
 * @return 恒返回 VMM_OK
 */

int netstack_set_gatewayip(uint8_t *addr)
{
    ip_addr_t gw;
    IP4_ADDR(&gw, addr[0], addr[1], addr[2], addr[3]);
    netif_set_gw(&lns.nif, &gw);
    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_set_gatewayip);

/**
 * @brief 读取网络接口当前的默认网关地址
 *
 * @param[out] addr 用于返回 4 字节网关地址的缓冲区
 *
 * @return 恒返回 VMM_OK
 */

int netstack_get_gatewayip(uint8_t *addr)
{
    addr[0] = ip4_addr1(&lns.nif.gw);
    addr[1] = ip4_addr2(&lns.nif.gw);
    addr[2] = ip4_addr3(&lns.nif.gw);
    addr[3] = ip4_addr4(&lns.nif.gw);
    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_get_gatewayip);

/**
 * @brief 读取网络接口的 MAC 地址
 *
 * @param[out] addr 用于返回 6 字节 MAC 地址的缓冲区
 *
 * @return 恒返回 VMM_OK
 */

int netstack_get_hwaddr(uint8_t *addr)
{
    memcpy(addr, &lns.port->macaddr, 6);
    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_get_hwaddr);

#if defined(PING_USE_SOCKETS)

/**
 * @brief 发送 ICMP ECHO 请求并等待响应（基于 socket 的实现）
 *
 * @details 打开 RAW ICMP 套接字、构造带填充数据的 ECHO 请求后发送，然后等待
 *          与本次请求 ID/序号匹配的应答，成功时填充 reply 并计算 RTT。
 *
 * @param[in] ripaddr 目标 IPv4 地址（4 字节数组）
 * @param[in] size ECHO 请求的负载长度（字节）
 * @param[in] seqno ECHO 请求的序号
 * @param[out] reply 用于返回应答信息的结构体
 *
 * @return VMM_OK 表示收到匹配应答，VMM_ERR_NOMEM 表示内存不足，
 *         VMM_ERR_FAIL 表示套接字、发送或应答校验失败
 *
 * @note fromlen 未初始化即传给 recvfrom，且 reply 未做非空检查；属代码现状，本批仅登记不改。
 */

int netstack_send_echo(uint8_t *ripaddr, uint16_t size, uint16_t seqno, struct netstack_echo_reply *reply)
{
    uint64_t              ts;
    int                   s, i, err;
    char                  buf[64];
    size_t                fromlen, off, len = sizeof(struct icmp_echo_hdr) + size;
    ip_addr_t             to_addr, from_addr;
    struct sockaddr_in    sock;
    struct ip_hdr        *iphdr;
    struct icmp_echo_hdr *iecho;

    LWIP_ASSERT("ping_size is too big\n", len <= 0xffff);

    /* Prepare target address */
    IP4_ADDR(&to_addr, ripaddr[0], ripaddr[1], ripaddr[2], ripaddr[3]);

    /* Open RAW socket */
    if ((s = lwip_socket(AF_INET, SOCK_RAW, IP_PROTO_ICMP)) < 0) {
        vmm_printf("%s: failed to open ICMP socket\n", __func__);
        return VMM_ERR_FAIL;
    }

    /* Set socket option */
    i = PING_RCV_TIMEO;
    lwip_setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &i, sizeof(i));

    /* Prepare socket address */
    sock.sin_len    = sizeof(sock);
    sock.sin_family = AF_INET;
    inet_addr_from_ipaddr(&sock.sin_addr, &to_addr);

    /* Prepare ECHO request */
    iecho = (struct icmp_echo_hdr *)vmm_zalloc(len);

    if (!iecho) {
        return VMM_ERR_NOMEM;
    }

    ICMPH_TYPE_SET(iecho, ICMP_ECHO);
    ICMPH_CODE_SET(iecho, 0);
    iecho->chksum = 0;
    iecho->id     = PING_ID;
    iecho->seqno  = htons(seqno);

    for (i = 0; i < size; i++) {
        ((char *)iecho)[sizeof(struct icmp_echo_hdr) + i] = (char)i;
    }

    iecho->chksum = inet_chksum(iecho, len);

    /* Send ECHO request */
    err           = lwip_sendto(s, iecho, len, 0, (struct sockaddr *)&sock, sizeof(sock));
    vmm_free(iecho);

    if (!err) {
        return VMM_ERR_FAIL;
    }

    /* Get reference timestamp */
    ts  = vmm_timer_timestamp();

    /* Wait for ECHO reply */
    err = VMM_ERR_FAIL;
    off = lwip_recvfrom(s, buf, sizeof(buf), 0, (struct sockaddr *)&sock, (socklen_t *)&fromlen);

    if (off >= (sizeof(struct ip_hdr) + sizeof(struct icmp_echo_hdr))) {
        inet_addr_to_ipaddr(&from_addr, &sock.sin_addr);
        iphdr = (struct ip_hdr *)buf;
        iecho = (struct icmp_echo_hdr *)(buf + (IPH_HL(iphdr) * 4));

        if ((iecho->id == PING_ID) && (iecho->seqno == htons(seqno))) {
            reply->ripaddr[0] = ip4_addr1(&from_addr);
            reply->ripaddr[1] = ip4_addr2(&from_addr);
            reply->ripaddr[2] = ip4_addr3(&from_addr);
            reply->ripaddr[3] = ip4_addr4(&from_addr);
            reply->ttl        = IPH_TTL(iphdr);
            reply->len        = len;
            reply->seqno      = seqno;
            reply->rtt        = udiv64(vmm_timer_timestamp() - ts, 1000);
            err               = VMM_OK;
        }
    }

    while (off < len) {
        off = lwip_recvfrom(s, buf, sizeof(buf), 0, (struct sockaddr *)&sock, (socklen_t *)&fromlen);
    }

    /* Close RAW socket */
    lwip_close(s);

    return err;
}

VMM_ERR_XPORT_SYMBOL(netstack_send_echo);

#else

/**
 * @brief RAW ICMP 接收回调，匹配已发出的 ECHO 请求
 *
 * @details 校验报文长度、请求 ID 与序号，命中时记录接收时间戳、填充回复信息、
 *          完成 ping_done 完成量并释放 pbuf。
 *
 * @param[in] arg 未使用的回调上下文
 * @param[in] pcb 接收报文的 RAW PCB
 * @param[in] p 收到的 pbuf
 * @param[in] addr 报文源地址（未使用）
 *
 * @return 1 表示报文已被消费，0 表示交给 lwIP 继续处理
 */

static u8_t ping_recv(void *arg, struct raw_pcb *pcb, struct pbuf *p, ip_addr_t *addr)
{
    struct ip_hdr        *iphdr;
    struct icmp_echo_hdr *iecho;
    LWIP_UNUSED_ARG(arg);
    LWIP_UNUSED_ARG(pcb);
    LWIP_UNUSED_ARG(addr);

    LWIP_ASSERT("p != NULL", p != NULL);

    if ((p->tot_len >= (PBUF_IP_HLEN + sizeof(struct icmp_echo_hdr)))) {
        iphdr = (struct ip_hdr *)p->payload;
        iecho = (struct icmp_echo_hdr *)(p->payload + (IPH_HL(iphdr) * 4));

        if ((lns.ping_reply != NULL) && (iecho->id == PING_ID) && (iecho->seqno == htons(lns.ping_seq_num))) {
            lns.ping_recv_tstamp       = vmm_timer_timestamp();

            lns.ping_reply->ripaddr[0] = ip4_addr1(&lns.ping_addr);
            lns.ping_reply->ripaddr[1] = ip4_addr2(&lns.ping_addr);
            lns.ping_reply->ripaddr[2] = ip4_addr3(&lns.ping_addr);
            lns.ping_reply->ripaddr[3] = ip4_addr4(&lns.ping_addr);
            lns.ping_reply->ttl        = IPH_TTL(iphdr);
            lns.ping_reply->len        = p->tot_len - (IPH_HL(iphdr) * 4);
            lns.ping_reply->seqno      = lns.ping_seq_num;

            vmm_completion_complete(&lns.ping_done);

            /* Free the pbuf */
            pbuf_free(p);

            /* Eat the packet. lwIP should not process it. */
            return 1;
        }
    }

    /* Don't eat the packet. Let lwIP process it. */
    return 0;
}

/**
 * @brief 初始化 ICMP ping 使用的 RAW PCB 与同步对象
 *
 * @details 初始化 ping 互斥锁、序号与时间戳，创建并绑定 ICMP RAW PCB，
 *          同时复位回复指针和完成量。
 */

static void ping_raw_init(void)
{
    INIT_MUTEX(&lns.ping_lock);

    lns.ping_seq_num     = 0;
    lns.ping_send_tstamp = 0;
    lns.ping_recv_tstamp = 0;

    lns.ping_pcb         = raw_new(IP_PROTO_ICMP);
    LWIP_ASSERT("ping_pcb != NULL", lns.ping_pcb != NULL);
    raw_recv(lns.ping_pcb, ping_recv, NULL);
    raw_bind(lns.ping_pcb, IP_ADDR_ANY);

    lns.ping_reply = NULL;

    INIT_COMPLETION(&lns.ping_done);
}

/**
 * @brief 发送 ICMP ECHO 请求并等待响应（基于 RAW PCB 的实现）
 *
 * @details 在 ping 互斥锁保护下构造 ECHO 请求并通过 RAW PCB 发出，随后在
 *          ping_done 完成量上等待应答，最后根据时间戳差值填充 RTT。
 *
 * @param[in] ripaddr 目标 IPv4 地址（4 字节数组）
 * @param[in] size ECHO 请求的负载长度（字节）
 * @param[in] seqno ECHO 请求的序号
 * @param[out] reply 用于返回应答信息的结构体，调用期间必须保持有效
 *
 * @return 完成量等待结果，0 表示收到应答，非 0 表示超时或错误
 *
 * @note 超时未转换为 VMM_ERR_* 错误码，且 reply 为 NULL 时会解引用空指针；属代码现状，本批仅登记不改。
 */

int netstack_send_echo(uint8_t *ripaddr, uint16_t size, uint16_t seqno, struct netstack_echo_reply *reply)
{
    int                   i, rc;
    uint64_t              timeout = PING_DELAY_NS;
    struct pbuf          *p;
    struct icmp_echo_hdr *iecho;
    size_t                len = sizeof(struct icmp_echo_hdr) + size;

    LWIP_ASSERT("ping_size <= 0xffff", len <= 0xffff);

    /* Lock ping context for atomicity */
    vmm_mutex_lock(&lns.ping_lock);

    /* Alloc ping pbuf */
    p = pbuf_alloc(PBUF_IP, (u16_t)len, PBUF_RAM);

    if (!p) {
        vmm_mutex_unlock(&lns.ping_lock);
        return VMM_ERR_NOMEM;
    }

    if ((p->len != p->tot_len) || (p->next != NULL)) {
        pbuf_free(p);
        vmm_mutex_unlock(&lns.ping_lock);
        return VMM_ERR_FAIL;
    }

    /* Prepare ECHO request */
    iecho = (struct icmp_echo_hdr *)p->payload;
    ICMPH_TYPE_SET(iecho, ICMP_ECHO);
    ICMPH_CODE_SET(iecho, 0);
    iecho->chksum = 0;
    iecho->id     = PING_ID;
    iecho->seqno  = htons(seqno);

    for (i = 0; i < size; i++) {
        ((char *)iecho)[sizeof(struct icmp_echo_hdr) + i] = (char)i;
    }

    iecho->chksum = inet_chksum(iecho, len);

    /* Prepare target address */
    IP4_ADDR(&lns.ping_addr, ripaddr[0], ripaddr[1], ripaddr[2], ripaddr[3]);

    /* Save ping info */
    lns.ping_seq_num     = seqno;
    lns.ping_reply       = reply;
    lns.ping_recv_tstamp = 0;
    lns.ping_send_tstamp = vmm_timer_timestamp();
    lns.ping_recv_tstamp = lns.ping_send_tstamp + PING_DELAY_NS;

    /* Send ping packet */
    raw_sendto(lns.ping_pcb, p, &lns.ping_addr);

    /* Wait for ping to complete with timeout */
    timeout             = lns.ping_recv_tstamp - lns.ping_send_tstamp;
    rc                  = vmm_completion_wait_timeout(&lns.ping_done, &timeout);
    timeout             = lns.ping_recv_tstamp - lns.ping_send_tstamp;
    lns.ping_reply->rtt = udiv64(timeout, 1000);

    /* Free ping pbuf */
    pbuf_free(p);

    /* Clear ping reply pointer */
    lns.ping_reply = NULL;

    /* Unloack ping context */
    vmm_mutex_unlock(&lns.ping_lock);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(netstack_send_echo);

#endif

/**
 * @brief 预取指定 IP 的 ARP 映射（空实现）
 *
 * @details lwIP 会在发送时自动完成 ARP 解析，因此该接口无需额外动作。
 *
 * @param[in] ipaddr 待预取的 IPv4 地址（未使用）
 */

void netstack_prefetch_arp_mapping(uint8_t *ipaddr)
{
    /* Nothing to do here. */
    /* lwIP does this automatically */
}

VMM_ERR_XPORT_SYMBOL(netstack_prefetch_arp_mapping);

/**
 * @brief 分配一个网络套接字对象
 *
 * @details 分配 netstack_socket 包装结构，并按类型创建对应的 lwIP netconn。
 *
 * @param[in] type 套接字类型（TCP 或 UDP）
 *
 * @return 成功返回套接字对象，类型非法或内存不足时返回 NULL
 */

struct netstack_socket *netstack_socket_alloc(enum netstack_socket_type type)
{
    struct netstack_socket *sk;
    struct netconn         *conn;

    sk = vmm_zalloc(sizeof(struct netstack_socket));

    if (!sk) {
        return NULL;
    }

    switch (type) {
        case NETSTACK_SOCKET_TCP:
            conn = netconn_new(NETCONN_TCP);
            break;

        case NETSTACK_SOCKET_UDP:
            conn = netconn_new(NETCONN_UDP);
            break;

        default:
            conn = NULL;
            break;
    };

    if (!conn) {
        vmm_free(sk);
        return NULL;
    }

    sk->private = conn;

    return sk;
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_alloc);

/**
 * @brief 将套接字连接到远端地址与端口
 *
 * @details 调用 netconn_connect() 建立连接，成功后缓存远端地址与端口。
 *
 * @param[in] sk 套接字对象
 * @param[in] ipaddr 远端 IPv4 地址（4 字节数组）
 * @param[in] port 远端端口
 *
 * @return VMM_OK 表示连接成功，VMM_ERR_INVALID 表示参数非法，
 *         VMM_ERR_FAIL 表示连接失败
 */

int netstack_socket_connect(struct netstack_socket *sk, uint8_t *ipaddr, uint16_t port)
{
    err_t     err;
    ip_addr_t addr;

    if (!sk || !sk->private || !ipaddr) {
        return VMM_ERR_INVALID;
    }

    IP4_ADDR(&addr, ipaddr[0], ipaddr[1], ipaddr[2], ipaddr[3]);
    err = netconn_connect(sk->private, &addr, port);

    if (err != ERR_OK) {
        return VMM_ERR_FAIL;
    }

    sk->ipaddr[0] = ipaddr[0];
    sk->ipaddr[1] = ipaddr[1];
    sk->ipaddr[2] = ipaddr[2];
    sk->ipaddr[3] = ipaddr[3];
    sk->port      = port;

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_connect);

/**
 * @brief 断开套接字的连接
 *
 * @details 调用 netconn_disconnect() 并清空缓存的远端地址与端口。
 *
 * @param[in] sk 套接字对象
 *
 * @return VMM_OK 表示成功，VMM_ERR_INVALID 表示参数非法，
 *         VMM_ERR_FAIL 表示断开失败
 */

int netstack_socket_disconnect(struct netstack_socket *sk)
{
    err_t err;

    if (!sk || !sk->private) {
        return VMM_ERR_INVALID;
    }

    err = netconn_disconnect(sk->private);

    if (err != ERR_OK) {
        return VMM_ERR_FAIL;
    }

    sk->ipaddr[0] = 0;
    sk->ipaddr[1] = 0;
    sk->ipaddr[2] = 0;
    sk->ipaddr[3] = 0;
    sk->port      = 0;

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_disconnect);

/**
 * @brief 将套接字绑定到本地地址与端口
 *
 * @details ipaddr 为 NULL 时绑定到任意地址（INADDR_ANY），否则绑定到指定
 *          地址；成功后缓存本地地址与端口。
 *
 * @param[in] sk 套接字对象
 * @param[in] ipaddr 本地 IPv4 地址（4 字节数组），NULL 表示任意地址
 * @param[in] port 本地端口
 *
 * @return VMM_OK 表示绑定成功，VMM_ERR_INVALID 表示参数非法，
 *         VMM_ERR_FAIL 表示绑定失败
 */

int netstack_socket_bind(struct netstack_socket *sk, uint8_t *ipaddr, uint16_t port)
{
    err_t     err;
    ip_addr_t addr;

    if (!sk || !sk->private) {
        return VMM_ERR_INVALID;
    }

    if (!ipaddr) {
        err = netconn_bind(sk->private, NULL, port);
    } else {
        IP4_ADDR(&addr, ipaddr[0], ipaddr[1], ipaddr[2], ipaddr[3]);
        err = netconn_bind(sk->private, &addr, port);
    }

    if (err != ERR_OK) {
        return VMM_ERR_FAIL;
    }

    if (!ipaddr) {
        sk->ipaddr[0] = 0;
        sk->ipaddr[1] = 0;
        sk->ipaddr[2] = 0;
        sk->ipaddr[3] = 0;
    } else {
        sk->ipaddr[0] = ipaddr[0];
        sk->ipaddr[1] = ipaddr[1];
        sk->ipaddr[2] = ipaddr[2];
        sk->ipaddr[3] = ipaddr[3];
    }

    sk->port = port;

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_bind);

/**
 * @brief 将套接字置为监听状态
 *
 * @param[in] sk 套接字对象
 *
 * @return VMM_OK 表示成功，VMM_ERR_INVALID 表示参数非法，
 *         VMM_ERR_FAIL 表示监听失败
 */

int netstack_socket_listen(struct netstack_socket *sk)
{
    err_t err;

    if (!sk || !sk->private) {
        return VMM_ERR_INVALID;
    }

    err = netconn_listen(sk->private);

    if (err != ERR_OK) {
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_listen);

/**
 * @brief 接受一个来自监听套接字的新连接
 *
 * @details 复制监听套接字的属性生成新对象，再调用 netconn_accept() 获取已建立
 *          的 netconn 并挂到新对象上。
 *
 * @param[in] sk 处于监听状态的套接字对象
 * @param[out] new_sk 用于返回新建连接套接字对象的指针
 *
 * @return VMM_OK 表示成功，VMM_ERR_INVALID 表示参数非法，
 *         VMM_ERR_NOMEM 表示内存不足，VMM_ERR_FAIL 表示接受连接失败
 */

int netstack_socket_accept(struct netstack_socket *sk, struct netstack_socket **new_sk)
{
    err_t                   err;
    struct netconn         *newconn;
    struct netstack_socket *tsk;

    if (!sk || !sk->private || !new_sk) {
        return VMM_ERR_INVALID;
    }

    tsk = vmm_zalloc(sizeof(struct netstack_socket));

    if (!tsk) {
        return VMM_ERR_NOMEM;
    }

    memcpy(tsk, sk, sizeof(struct netstack_socket));

    tsk->private = NULL;

    err          = netconn_accept(sk->private, &newconn);

    if (err != ERR_OK) {
        vmm_free(tsk);
        return VMM_ERR_FAIL;
    }

    tsk->private = newconn;

    *new_sk      = tsk;

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_accept);

/**
 * @brief 关闭套接字的连接
 *
 * @param[in] sk 套接字对象
 *
 * @return VMM_OK 表示成功，VMM_ERR_INVALID 表示参数非法，
 *         VMM_ERR_FAIL 表示关闭失败
 */

int netstack_socket_close(struct netstack_socket *sk)
{
    err_t err;

    if (!sk || !sk->private) {
        return VMM_ERR_INVALID;
    }

    err = netconn_close(sk->private);

    if (err != ERR_OK) {
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_close);

/**
 * @brief 删除底层 netconn 并释放套接字对象
 *
 * @param[in] sk 套接字对象，为 NULL 或未持有 netconn 时直接返回
 */

void netstack_socket_free(struct netstack_socket *sk)
{
    if (!sk || !sk->private) {
        return;
    }

    netconn_delete(sk->private);
    vmm_free(sk);
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_free);

/**
 * @brief 从套接字接收一个 netbuf 数据块
 *
 * @details 先按 timeout 设置 netconn 的接收超时，再调用 netconn_recv() 取回
 *          数据块，并把数据指针、长度及底层 netbuf 记录到 buf 中。
 *
 * @param[in] sk 套接字对象
 * @param[out] buf 用于返回接收数据描述的结构体
 * @param[in] timeout 接收超时（毫秒），小于等于 0 表示不设超时
 *
 * @return VMM_OK 表示收到数据，VMM_ERR_TIMEDOUT 表示超时，
 *         VMM_ERR_INVALID/VMM_ERR_FAIL 表示参数非法或接收失败
 */

int netstack_socket_recv(struct netstack_socket *sk, struct netstack_socket_buf *buf, int timeout)
{
    err_t           err;
    struct netbuf  *nb;
    struct netconn *conn;

    if (!sk || !sk->private || !buf) {
        return VMM_ERR_INVALID;
    }

    conn = sk->private;

    if (0 < timeout) {
        netconn_set_recvtimeout(conn, timeout);
    } else {
        netconn_set_recvtimeout(conn, 0);
    }

    buf->data = NULL;
    buf->len  = 0;

    err       = netconn_recv(conn, &nb);

    if (err == ERR_TIMEOUT) {
        return VMM_ERR_TIMEDOUT;
    } else if (err != ERR_OK) {
        return VMM_ERR_FAIL;
    }

    netbuf_data(nb, &buf->data, &buf->len);
    buf->private = nb;

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_recv);

/**
 * @brief 取出当前 netbuf 数据链中的下一段数据
 *
 * @details 调用 netbuf_next() 前移分段指针，并把新分段的数据指针与长度写回 buf。
 *
 * @param[in,out] buf 已保存 netbuf 的缓冲区描述结构体
 *
 * @return VMM_OK 表示成功，VMM_ERR_INVALID 表示参数非法，
 *         VMM_ERR_NOENT 表示已无更多分段
 */

int netstack_socket_nextbuf(struct netstack_socket_buf *buf)
{
    s8_t           err;
    struct netbuf *nb;

    if (!buf || !buf->private) {
        return VMM_ERR_INVALID;
    }

    nb  = buf->private;

    err = netbuf_next(nb);

    if (err != 0 && err != 1) {
        return VMM_ERR_NOENT;
    }

    netbuf_data(nb, &buf->data, &buf->len);
    buf->private = nb;

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_nextbuf);

/**
 * @brief 释放接收缓冲区并清空其数据描述
 *
 * @param[in,out] buf 待释放的缓冲区描述结构体，为 NULL 或无底层 netbuf 时直接返回
 */

void netstack_socket_freebuf(struct netstack_socket_buf *buf)
{
    if (!buf || !buf->private) {
        return;
    }

    buf->data = NULL;
    buf->len  = 0;
    netbuf_delete(buf->private);
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_freebuf);

/**
 * @brief 通过套接字发送数据
 *
 * @details 以 NETCONN_COPY 方式调用 netconn_write()，由 lwIP 复制待发送数据。
 *
 * @param[in] sk 套接字对象
 * @param[in] data 待发送数据的起始地址
 * @param[in] len 待发送字节数
 *
 * @return VMM_OK 表示发送成功，VMM_ERR_INVALID 表示参数非法，
 *         VMM_ERR_FAIL 表示发送失败
 */

int netstack_socket_write(struct netstack_socket *sk, void *data, uint16_t len)
{
    err_t err;

    if (!sk || !sk->private || !data) {
        return VMM_ERR_INVALID;
    }

    err = netconn_write(sk->private, data, len, NETCONN_COPY);

    if (err != ERR_OK) {
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(netstack_socket_write);

/**
 * @brief 网络端口链路状态变化回调
 *
 * @details 根据 VMM_NETPORT_LINK_UP 标志调用 netif_set_up() 或 netif_set_down()
 *          更新 lwIP 网络接口状态。
 *
 * @param[in] port 发生链路变化的网络端口，其 private 指向 lwip_netstack
 */

static void lwip_set_link(struct vmm_netport *port)
{
    struct lwip_netstack *lns = port->private;

    if (port->flags & VMM_NETPORT_LINK_UP) {
        netif_set_up(&lns->nif);
    } else {
        netif_set_down(&lns->nif);
    }
}

/**
 * @brief 查询网络端口当前是否可以接收报文
 *
 * @param[in] port 待查询的网络端口
 *
 * @return 链路已 UP 时返回 TRUE，否则返回 FALSE
 */

static int lwip_can_receive(struct vmm_netport *port)
{
    if (port->flags & VMM_NETPORT_LINK_UP) {
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 从网络交换机向 lwIP 递送收到的报文
 *
 * @details 按最大帧长限制分配 pbuf 链并拷贝 mbuf 数据，仅把以太网类型为 IP
 *          或 ARP 的报文交给 netif 输入函数，最后释放 mbuf。
 *
 * @param[in] port 接收报文的网络端口
 * @param[in] mbuf 承载接收报文的 mbuf 链
 *
 * @return VMM_OK 表示已处理（非法类型的帧被丢弃），
 *         VMM_ERR_NOMEM 表示 pbuf 分配失败
 */

static int lwip_switch2port_xfer(struct vmm_netport *port, struct vmm_mbuf *mbuf)
{
    uint32_t              pbuf_len;
    struct eth_hdr       *ethhdr;
    struct pbuf          *p, *q;
    struct lwip_netstack *lns     = port->private;
    uint32_t              lcopied = 0;

    /* Move received packet into a new pbuf */
    pbuf_len                      = min(MAX_FRAME_LEN, mbuf->m_pktlen);
    p                             = pbuf_alloc(PBUF_LINK, pbuf_len, PBUF_POOL);

    if (!p) {
        return VMM_ERR_NOMEM;
    }

    for (q = p; q != NULL; q = q->next) {
        m_copydata(mbuf, lcopied, q->len, q->payload);
        lcopied += q->len;
    }

    /* Points to packet ethernet header */
    ethhdr = p->payload;

    /* IP or ARP packet? */
    switch (htons(ethhdr->type)) {
        case ETHTYPE_IP:
        case ETHTYPE_ARP:
            if (lns->nif.input(p, &lns->nif) != ERR_OK) {
                pbuf_free(p);
                p = NULL;
            }

            break;

        default:
            pbuf_free(p);
            p = NULL;
            break;
    }

    /* Free the mbuf */
    m_freem(mbuf);

    /* Return success */
    return VMM_OK;
}

/**
 * @brief mbuf 外部缓冲区释放回调
 *
 * @details 释放与该 mbuf 关联的 pbuf 引用。
 *
 * @param[in] m 待释放的 mbuf（未使用）
 * @param[in] p 外部缓冲区地址（未使用）
 * @param[in] len 外部缓冲区长度（未使用）
 * @param[in] arg 关联的 pbuf
 */

void lwip_netstack_mbuf_free(struct vmm_mbuf *m, void *p, uint32_t len, void *arg)
{
    struct pbuf *pb = (struct pbuf *)arg;
    pbuf_free(pb);
}

/**
 * @brief 由 lwIP 网络接口发送一个 pbuf
 *
 * @details 增加 pbuf 引用后把 pbuf 链转换为 mbuf 链（首段负责释放 pbuf），
 *          再通过 netport 递交给网络交换机发送。
 *
 * @param[in] netif 发起发送的 lwIP 网络接口
 * @param[in] p 待发送的 pbuf 链
 *
 * @return ERR_OK 表示已提交发送，ERR_MEM 表示帧长超过上限
 *
 * @note 未检查 MGETHDR/MGET 的返回值，且首段 mbuf 的 m_len 被设为整帧长度；
 *       属代码现状，本批仅登记不改。
 */

static err_t lwip_netstack_output(struct netif *netif, struct pbuf *p)
{
    struct vmm_mbuf      *mbuf, *mbuf_head, *mbuf_cur;
    struct pbuf          *q;
    struct lwip_netstack *lns = netif->state;

    if (!p || !p->payload || !p->len) {
        return ERR_OK;
    }

    if (p->tot_len > MAX_FRAME_LEN) {
        /* Frame too long, drop it */
        return ERR_MEM;
    }

    /* Increase reference to the pbuf as we reuse the same buffers */
    pbuf_ref(p);

    /* Create the first mbuf in the chain */
    MGETHDR(mbuf_head, 0, 0);
    MEXTADD(mbuf_head, p->payload, p->len, lwip_netstack_mbuf_free, p);
    mbuf_cur = mbuf_head;

    /* Create next mbufs in chain from the pbuf chain */
    q        = p->next;

    while (q != NULL) {
        MGET(mbuf, 0, M_EXT_DONTFREE);
        MEXTADD(mbuf, q->payload, q->len, NULL, NULL);
        mbuf_cur->m_next = mbuf;
        mbuf_cur         = mbuf;
        q                = q->next;
    }

    /* Setup mbuf len */
    mbuf_head->m_len = mbuf_head->m_pktlen = p->tot_len;

    /* Send mbuf to the netswitch */
    vmm_port2switch_xfer_mbuf(lns->port, mbuf_head);

    /* Return success */
    return ERR_OK;
}

/**
 * @brief 初始化 lwIP 网络接口
 *
 * @details 设置接口名、输出函数、MTU、标志位与 MAC 地址；ARP 输出直接使用
 *          etharp_output()。
 *
 * @param[in,out] netif 待初始化的网络接口，其 state 指向 lwip_netstack
 *
 * @return 恒返回 0
 */

static err_t lwip_netstack_netif_init(struct netif *netif)
{
    struct lwip_netstack *lns = netif->state;

    netif->name[0]            = IFNAME0;
    netif->name[1]            = IFNAME1;
    /* We directly use etharp_output() here to save a function call.
     * You can instead declare your own function an call etharp_output()
     * from it if you have to do some checks before sending (e.g. if link
     * is available...)
     */
    netif->output             = etharp_output;
    netif->linkoutput         = lwip_netstack_output;
    netif->mtu                = 1500;
    netif->flags              = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP;
    netif->hwaddr_len         = ETHARP_HWADDR_LEN;
    memcpy(netif->hwaddr, lns->port->macaddr, ETHARP_HWADDR_LEN);

    return 0;
}

/**
 * @brief 初始化 lwIP 网络协议栈模块
 *
 * @details 从设备树读取首选 IP/掩码/netswitch 配置，分配并注册 netport，
 *          启动 tcpip 线程、添加默认 netif，最后把端口挂接到网络交换机并
 *          初始化 ping 使用的 RAW PCB。
 *
 * @return VMM_OK 表示初始化成功，VMM_ERR_NOMEM 表示 netport 分配失败，
 *         其他错误码来自 netport 注册或端口挂接
 *
 * @note netif_add() 的返回值未被检查；属代码现状，本批仅登记不改。
 */

static int __init lwip_netstack_init(void)
{
    int                     rc;
    struct vmm_netswitch   *nsw;
    vmm_device_tree_node_t *node;
    const char             *str;
    uint8_t                 ip[]   = {169, 254, 1, 1};
    uint8_t                 mask[] = {255, 255, 255, 0};
    ip_addr_t               __ip, __nm, __gw;

    /* Clear lwIP state */
    memset(&lns, 0, sizeof(lns));

    /* Get netstack device tree node if available */
    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_VMMINFO_NODE_NAME VMM_DEVICE_TREE_PATH_SEPARATOR_STRING
                                       VMM_DEVICE_TREE_VMMNET_NODE_NAME VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_NETSTACK_NODE_NAME);

    /* Retrive preferred IP address */
    if (vmm_device_tree_read_string(node, "ipaddr", &str) == VMM_OK) {
        /* Read ip address from netstack node */
        str2ipaddr(ip, str);
    }

    /* Retrive preferred IP address */
    if (vmm_device_tree_read_string(node, "netmask", &str) == VMM_OK) {
        /* Read network mask from netstack node */
        str2ipaddr(mask, str);
    }

    /* Retrive preferred netswitch */
    if (vmm_device_tree_read_string(node, "netswitch", &str) == VMM_OK) {
        /* Find netswitch with given name */
        nsw = vmm_netswitch_find(str);
    } else {
        /* Get default netswitch */
        nsw = vmm_netswitch_default();
    }

    if (!nsw) {
        vmm_panic("%s: No netswitch found\n", __func__);
    }

    /* Release netstack device tree node */
    vmm_device_tree_dref_node(node);

    /* Allocate a netport */
    lns.port = vmm_netport_alloc("lwip-netport", VMM_NETPORT_DEF_QUEUE_SIZE);

    if (!lns.port) {
        vmm_printf("%s: vmm_netport_alloc() failed\n", __func__);
        rc = VMM_ERR_NOMEM;
        goto fail;
    }

    /* Setup a netport */
    lns.port->mtu              = 1500;
    lns.port->link_changed     = lwip_set_link;
    lns.port->can_receive      = lwip_can_receive;
    lns.port->switch2port_xfer = lwip_switch2port_xfer;
    lns.port->private          = &lns;

    /* Register a netport */
    rc                         = vmm_netport_register(lns.port);

    if (rc) {
        goto fail1;
    }

    /* Initialize lwIP + TCP/IP APIs */
    tcpip_init(NULL, NULL);

    /* Add netif */
    IP4_ADDR(&__ip, ip[0], ip[1], ip[2], ip[3]);
    IP4_ADDR(&__nm, mask[0], mask[1], mask[2], mask[3]);
    IP4_ADDR(&__gw, ip[0], ip[1], ip[2], ip[3]);
    netif_add(&lns.nif, &__ip, &__nm, &__gw, &lns, lwip_netstack_netif_init, ethernet_input);

    /* Set default netif */
    netif_set_default(&lns.nif);

    /* Attach netport with netswitch
     * Note: This will cause netport link_change()
     */
    rc = vmm_netswitch_port_add(nsw, lns.port);

    if (rc) {
        goto fail2;
    }

#if !defined(PING_USE_SOCKETS)
    /* Initalize RAW PCB for ping */
    ping_raw_init();
#endif

    return VMM_OK;

fail2:
    vmm_netport_unregister(lns.port);
fail1:
    vmm_netport_free(lns.port);
fail:
    return rc;
}

/**
 * @brief 卸载 lwIP 网络协议栈模块
 *
 * @details 注销并释放 lwIP 使用的 netport。
 *
 * @note 未停止 tcpip 线程，也未删除 netif 与 ping RAW PCB；属代码现状，本批仅登记不改。
 */

static void __exit lwip_netstack_exit(void)
{
    vmm_netport_unregister(lns.port);
    vmm_netport_free(lns.port);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
