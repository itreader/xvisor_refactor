/**
 * @file api_msg.c
 * @brief 顺序 API 内部实现：在 tcpip 线程中执行的 netconn 消息处理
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

#if LWIP_NETCONN /* don't build if not configured for use in lwipopts.h */

#include "lwip/api_msg.h"

#include "lwip/ip.h"
#include "lwip/raw.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"

#include "lwip/dns.h"
#include "lwip/igmp.h"
#include "lwip/memp.h"
#include "lwip/tcpip.h"

#include <libs/stringlib.h>

#define SET_NONBLOCKING_CONNECT(conn, val)                                                                                                           \
    do {                                                                                                                                             \
        if (val) {                                                                                                                                   \
            (conn)->flags |= NETCONN_FLAG_IN_NONBLOCKING_CONNECT;                                                                                    \
        } else {                                                                                                                                     \
            (conn)->flags &= ~NETCONN_FLAG_IN_NONBLOCKING_CONNECT;                                                                                   \
        }                                                                                                                                            \
    } while (0)
#define IN_NONBLOCKING_CONNECT(conn) (((conn)->flags & NETCONN_FLAG_IN_NONBLOCKING_CONNECT) != 0)

/* forward declarations */
#if LWIP_TCP
static err_t do_writemore(struct netconn *conn);
static void  do_close_internal(struct netconn *conn);
#endif

#if LWIP_RAW
/**
 * @brief RAW netconn 的接收回调，把数据包投递到 recvmbox
 *
 * @details 当 recvmbox 有效且（开启 LWIP_SO_RCVBUF 时）接收缓冲足够时，
 *          把数据包复制为新的 PBUF_RAM，封装成记录源地址与协议号的 netbuf，
 *          再尝试投递到 recvmbox；投递失败则释放 netbuf。
 *
 * @param[in] arg 关联的 netconn
 * @param[in] pcb 收到数据的 raw_pcb
 * @param[in] p 收到的数据包
 * @param[in] addr 源 IP 地址，本函数未使用
 *
 * @return 固定返回 0，表示不消费该数据包，由上层继续处理
 */
static u8_t recv_raw(void *arg, struct raw_pcb *pcb, struct pbuf *p, ip_addr_t *addr)
{
    struct pbuf    *q;
    struct netbuf  *buf;
    struct netconn *conn;

    LWIP_UNUSED_ARG(addr);
    conn = (struct netconn *)arg;

    if ((conn != NULL) && sys_mbox_valid(&conn->recvmbox)) {
#if LWIP_SO_RCVBUF
        int recv_avail;
        SYS_ARCH_GET(conn->recv_avail, recv_avail);

        if ((recv_avail + (int)(p->tot_len)) > conn->recv_bufsize) {
            return 0;
        }

#endif /* LWIP_SO_RCVBUF */
        /* copy the whole packet into new pbufs */
        q = pbuf_alloc(PBUF_RAW, p->tot_len, PBUF_RAM);

        if (q != NULL) {
            if (pbuf_copy(q, p) != ERR_OK) {
                pbuf_free(q);
                q = NULL;
            }
        }

        if (q != NULL) {
            u16_t len;
            buf = (struct netbuf *)memp_malloc(MEMP_NETBUF);

            if (buf == NULL) {
                pbuf_free(q);
                return 0;
            }

            buf->p   = q;
            buf->ptr = q;
            ip_addr_copy(buf->addr, *ip_current_src_addr());
            buf->port = pcb->protocol;

            len       = q->tot_len;

            if (sys_mbox_trypost(&conn->recvmbox, buf) != ERR_OK) {
                netbuf_delete(buf);
                return 0;
            } else {
#if LWIP_SO_RCVBUF
                SYS_ARCH_INC(conn->recv_avail, len);
#endif /* LWIP_SO_RCVBUF */
                /* Register event with callback */
                API_EVENT(conn, NETCONN_EVT_RCVPLUS, len);
            }
        }
    }

    return 0; /* do not eat the packet */
}
#endif        /* LWIP_RAW*/

#if LWIP_UDP
/**
 * @brief UDP netconn 的接收回调，把数据包投递到 recvmbox
 *
 * @details 校验 netconn 与 recvmbox 有效、接收缓冲未超限后，分配 netbuf
 *          记录源地址与源端口（按配置还记录目的地址与校验和），尝试投递到
 *          recvmbox；失败时释放 netbuf（连带其中的 pbuf）。
 *
 * @param[in] arg 关联的 netconn
 * @param[in] pcb 收到数据的 udp_pcb
 * @param[in] p 收到的数据包
 * @param[in] addr 源 IP 地址
 * @param[in] port 源端口
 *
 * @note 开启 LWIP_SO_RCVBUF 时会在判空之前先读取 conn->recv_avail，
 *       arg 为 NULL 会触发空指针访问，属代码现状，本批仅登记不改。
 */
static void recv_udp(void *arg, struct udp_pcb *pcb, struct pbuf *p, ip_addr_t *addr, u16_t port)
{
    struct netbuf  *buf;
    struct netconn *conn;
    u16_t           len;
#if LWIP_SO_RCVBUF
    int recv_avail;
#endif                    /* LWIP_SO_RCVBUF */

    LWIP_UNUSED_ARG(pcb); /* only used for asserts... */
    LWIP_ASSERT("recv_udp must have a pcb argument", pcb != NULL);
    LWIP_ASSERT("recv_udp must have an argument", arg != NULL);
    conn = (struct netconn *)arg;
    LWIP_ASSERT("recv_udp: recv for wrong pcb!", conn->pcb.udp == pcb);

#if LWIP_SO_RCVBUF
    SYS_ARCH_GET(conn->recv_avail, recv_avail);

    if ((conn == NULL) || !sys_mbox_valid(&conn->recvmbox) || ((recv_avail + (int)(p->tot_len)) > conn->recv_bufsize)) {
#else  /* LWIP_SO_RCVBUF */

    if ((conn == NULL) || !sys_mbox_valid(&conn->recvmbox)) {
#endif /* LWIP_SO_RCVBUF */
        pbuf_free(p);
        return;
    }

    buf = (struct netbuf *)memp_malloc(MEMP_NETBUF);

    if (buf == NULL) {
        pbuf_free(p);
        return;
    } else {
        buf->p   = p;
        buf->ptr = p;
        ip_addr_set(&buf->addr, addr);
        buf->port = port;
#if LWIP_NETBUF_RECVINFO
        {
            const struct ip_hdr  *iphdr  = ip_current_header();
            /* get the UDP header - always in the first pbuf, ensured by udp_input */
            const struct udp_hdr *udphdr = (void *)(((char *)iphdr) + IPH_LEN(iphdr));
#if LWIP_CHECKSUM_ON_COPY
            buf->flags = NETBUF_FLAG_DESTADDR;
#endif /* LWIP_CHECKSUM_ON_COPY */
            ip_addr_set(&buf->toaddr, ip_current_dest_addr());
            buf->toport_chksum = udphdr->dest;
        }
#endif /* LWIP_NETBUF_RECVINFO */
    }

    len = p->tot_len;

    if (sys_mbox_trypost(&conn->recvmbox, buf) != ERR_OK) {
        netbuf_delete(buf);
        return;
    } else {
#if LWIP_SO_RCVBUF
        SYS_ARCH_INC(conn->recv_avail, len);
#endif /* LWIP_SO_RCVBUF */
        /* Register event with callback */
        API_EVENT(conn, NETCONN_EVT_RCVPLUS, len);
    }
}

#endif /* LWIP_UDP */

#if LWIP_TCP
/**
 * @brief TCP netconn 的接收回调
 *
 * @details recvmbox 已销毁时仅归还接收窗口并释放 pbuf；否则记录错误状态、
 *          把 pbuf 投递到 recvmbox。投递失败时不释放 pbuf，返回 ERR_MEM，
 *          随后由 tcp_fasttmr 再次递交。
 *
 * @param[in] arg 关联的 netconn
 * @param[in] pcb 收到数据的 tcp_pcb
 * @param[in] p 收到的 pbuf，NULL 表示对端关闭
 * @param[in] err 本次接收报告的错误码
 *
 * @return ERR_OK 表示已投递或已丢弃；ERR_MEM 表示邮箱已满，需要重试；
 *         ERR_VAL 表示 arg 为 NULL
 *
 * @note 不按 recv_avail 限流，因为 TCP 数据已被确认，丢弃会破坏连接。
 */
static err_t recv_tcp(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    struct netconn *conn;
    u16_t           len;

    LWIP_UNUSED_ARG(pcb);
    LWIP_ASSERT("recv_tcp must have a pcb argument", pcb != NULL);
    LWIP_ASSERT("recv_tcp must have an argument", arg != NULL);
    conn = (struct netconn *)arg;
    LWIP_ASSERT("recv_tcp: recv for wrong pcb!", conn->pcb.tcp == pcb);

    if (conn == NULL) {
        return ERR_VAL;
    }

    if (!sys_mbox_valid(&conn->recvmbox)) {
        /* recvmbox already deleted */
        if (p != NULL) {
            tcp_recved(pcb, p->tot_len);
            pbuf_free(p);
        }

        return ERR_OK;
    }

    /* Unlike for UDP or RAW pcbs, don't check for available space
       using recv_avail since that could break the connection
       (data is already ACKed) */

    /* don't overwrite fatal errors! */
    NETCONN_SET_SAFE_ERR(conn, err);

    if (p != NULL) {
        len = p->tot_len;
    } else {
        len = 0;
    }

    if (sys_mbox_trypost(&conn->recvmbox, p) != ERR_OK) {
        /* don't deallocate p: it is presented to us later again from tcp_fasttmr! */
        return ERR_MEM;
    } else {
#if LWIP_SO_RCVBUF
        SYS_ARCH_INC(conn->recv_avail, len);
#endif /* LWIP_SO_RCVBUF */
        /* Register event with callback */
        API_EVENT(conn, NETCONN_EVT_RCVPLUS, len);
    }

    return ERR_OK;
}

/**
 * @brief TCP netconn 的 poll 回调，推进挂起的写/关闭并恢复可写事件
 *
 * @details 处于 NETCONN_WRITE 或 NETCONN_CLOSE 时继续执行
 *          do_writemore()/do_close_internal()；若此前因发送缓冲不足设置了
 *          CHECK_WRITESPACE，且当前低于低水位，则清除该标记并上报
 *          NETCONN_EVT_SENDPLUS 事件，使 select 重新标记为可写。
 *
 * @param[in] arg 关联的 netconn
 * @param[in] pcb 对应的 tcp_pcb
 *
 * @return 固定返回 ERR_OK
 */
static err_t poll_tcp(void *arg, struct tcp_pcb *pcb)
{
    struct netconn *conn = (struct netconn *)arg;

    LWIP_UNUSED_ARG(pcb);
    LWIP_ASSERT("conn != NULL", (conn != NULL));

    if (conn->state == NETCONN_WRITE) {
        do_writemore(conn);
    } else if (conn->state == NETCONN_CLOSE) {
        do_close_internal(conn);
    }

    /* @todo: implement connect timeout here? */

    /* Did a nonblocking write fail before? Then check available write-space. */
    if (conn->flags & NETCONN_FLAG_CHECK_WRITESPACE) {
        /* If the queued byte- or pbuf-count drops below the configured low-water limit,
           let select mark this pcb as writable again. */
        if ((conn->pcb.tcp != NULL) && (tcp_sndbuf(conn->pcb.tcp) > TCP_SNDLOWAT) && (tcp_sndqueuelen(conn->pcb.tcp) < TCP_SNDQUEUELOWAT)) {
            conn->flags &= ~NETCONN_FLAG_CHECK_WRITESPACE;
            API_EVENT(conn, NETCONN_EVT_SENDPLUS, 0);
        }
    }

    return ERR_OK;
}

/**
 * @brief TCP netconn 的发送完成回调
 *
 * @details 继续未完成的写/关闭流程；当发送缓冲与队列低于低水位时清除
 *          CHECK_WRITESPACE 标记并上报 NETCONN_EVT_SENDPLUS 事件。
 *
 * @param[in] arg 关联的 netconn
 * @param[in] pcb 对应的 tcp_pcb
 * @param[in] len 本次确认发送的字节数，用于事件上报
 *
 * @return 固定返回 ERR_OK
 */
static err_t sent_tcp(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    struct netconn *conn = (struct netconn *)arg;

    LWIP_UNUSED_ARG(pcb);
    LWIP_ASSERT("conn != NULL", (conn != NULL));

    if (conn->state == NETCONN_WRITE) {
        do_writemore(conn);
    } else if (conn->state == NETCONN_CLOSE) {
        do_close_internal(conn);
    }

    if (conn) {
        /* If the queued byte- or pbuf-count drops below the configured low-water limit,
           let select mark this pcb as writable again. */
        if ((conn->pcb.tcp != NULL) && (tcp_sndbuf(conn->pcb.tcp) > TCP_SNDLOWAT) && (tcp_sndqueuelen(conn->pcb.tcp) < TCP_SNDQUEUELOWAT)) {
            conn->flags &= ~NETCONN_FLAG_CHECK_WRITESPACE;
            API_EVENT(conn, NETCONN_EVT_SENDPLUS, len);
        }
    }

    return ERR_OK;
}

/**
 * @brief TCP netconn 的错误回调，唤醒所有等待中的操作
 *
 * @details 解除 netconn 与 pcb 的关联、记录致命错误、复位连接状态，向应用
 *          上报 ERROR/RCVPLUS/SENDPLUS 事件，并向 recvmbox 与 acceptmbox
 *          投递 NULL 以唤醒阻塞的接收与接受操作；若此前处于写、关闭或连接
 *          状态，则把错误写入挂起消息并唤醒应用线程。
 *
 * @param[in] arg 关联的 netconn
 * @param[in] err 错误码，一律按致命错误处理
 */
static void err_tcp(void *arg, err_t err)
{
    struct netconn    *conn;
    enum netconn_state old_state;
    SYS_ARCH_DECL_PROTECT(lev);

    conn = (struct netconn *)arg;
    LWIP_ASSERT("conn != NULL", (conn != NULL));

    conn->pcb.tcp = NULL;

    /* no check since this is always fatal! */
    SYS_ARCH_PROTECT(lev);
    conn->last_err = err;
    SYS_ARCH_UNPROTECT(lev);

    /* reset conn->state now before waking up other threads */
    old_state   = conn->state;
    conn->state = NETCONN_NONE;

    /* Notify the user layer about a connection error. Used to signal
       select. */
    API_EVENT(conn, NETCONN_EVT_ERROR, 0);
    /* Try to release selects pending on 'read' or 'write', too.
       They will get an error if they actually try to read or write. */
    API_EVENT(conn, NETCONN_EVT_RCVPLUS, 0);
    API_EVENT(conn, NETCONN_EVT_SENDPLUS, 0);

    /* pass NULL-message to recvmbox to wake up pending recv */
    if (sys_mbox_valid(&conn->recvmbox)) {
        /* use trypost to prevent deadlock */
        sys_mbox_trypost(&conn->recvmbox, NULL);
    }

    /* pass NULL-message to acceptmbox to wake up pending accept */
    if (sys_mbox_valid(&conn->acceptmbox)) {
        /* use trypost to preven deadlock */
        sys_mbox_trypost(&conn->acceptmbox, NULL);
    }

    if ((old_state == NETCONN_WRITE) || (old_state == NETCONN_CLOSE) || (old_state == NETCONN_CONNECT)) {
        /* calling do_writemore/do_close_internal is not necessary
           since the pcb has already been deleted! */
        int was_nonblocking_connect = IN_NONBLOCKING_CONNECT(conn);
        SET_NONBLOCKING_CONNECT(conn, 0);

        if (!was_nonblocking_connect) {
            /* set error return code */
            LWIP_ASSERT("conn->current_msg != NULL", conn->current_msg != NULL);
            conn->current_msg->err = err;
            conn->current_msg      = NULL;
            /* wake up the waiting task */
            sys_sem_signal(&conn->op_completed);
        }
    } else {
        LWIP_ASSERT("conn->current_msg == NULL", conn->current_msg == NULL);
    }
}

/**
 * @brief 为 TCP netconn 的 pcb 安装回调与私有参数
 *
 * @details 依次设置 tcp_arg、tcp_recv、tcp_sent、tcp_poll（间隔 4 个周期）
 *          与 tcp_err，使 pcb 事件能够驱动 netconn 的状态机。
 *
 * @param[in] conn 已关联 tcp pcb 的 netconn
 */
static void setup_tcp(struct netconn *conn)
{
    struct tcp_pcb *pcb;

    pcb = conn->pcb.tcp;
    tcp_arg(pcb, conn);
    tcp_recv(pcb, recv_tcp);
    tcp_sent(pcb, sent_tcp);
    tcp_poll(pcb, poll_tcp, 4);
    tcp_err(pcb, err_tcp);
}

/**
 * @brief TCP 监听 pcb 的 accept 回调
 *
 * @details 为新连接分配 netconn 接管 newpcb 并安装回调，然后投递到监听
 *          netconn 的 acceptmbox。投递失败时解除 pcb 上的全部回调引用、
 *          释放 recvmbox 与 netconn，由 tcp_process 负责中止 pcb。
 *
 * @param[in] arg 监听中的 netconn
 * @param[in] newpcb 新建立的 tcp_pcb
 * @param[in] err 连接建立时报告的错误码
 *
 * @return ERR_OK 表示新连接已入队；ERR_VAL 表示 acceptmbox 已失效；
 *         ERR_MEM 表示内存不足或投递失败
 */
static err_t accept_function(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    struct netconn *newconn;
    struct netconn *conn = (struct netconn *)arg;

    LWIP_DEBUGF(API_MSG_DEBUG, ("accept_function: newpcb->tate: %s\n", tcp_debug_state_str(newpcb->state)));

    if (!sys_mbox_valid(&conn->acceptmbox)) {
        LWIP_DEBUGF(API_MSG_DEBUG, ("accept_function: acceptmbox already deleted\n"));
        return ERR_VAL;
    }

    /* We have to set the callback here even though
     * the new socket is unknown. conn->socket is marked as -1. */
    newconn = netconn_alloc(conn->type, conn->callback);

    if (newconn == NULL) {
        return ERR_MEM;
    }

    newconn->pcb.tcp = newpcb;
    setup_tcp(newconn);
    /* no protection: when creating the pcb, the netconn is not yet known
       to the application thread */
    newconn->last_err = err;

    if (sys_mbox_trypost(&conn->acceptmbox, newconn) != ERR_OK) {
        /* When returning != ERR_OK, the pcb is aborted in tcp_process(),
           so do nothing here! */
        /* remove all references to this netconn from the pcb */
        struct tcp_pcb *pcb = newconn->pcb.tcp;
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_poll(pcb, NULL, 4);
        tcp_err(pcb, NULL);
        /* remove reference from to the pcb from this netconn */
        newconn->pcb.tcp = NULL;
        /* no need to drain since we know the recvmbox is empty. */
        sys_mbox_free(&newconn->recvmbox);
        sys_mbox_set_invalid(&newconn->recvmbox);
        netconn_free(newconn);
        return ERR_MEM;
    } else {
        /* Register event with callback */
        API_EVENT(conn, NETCONN_EVT_RCVPLUS, 0);
    }

    return ERR_OK;
}
#endif /* LWIP_TCP */

/**
 * @brief 按 netconn 类型创建对应的 pcb 并注册接收回调
 *
 * @details 根据 NETCONNTYPE_GROUP 分别创建 raw/udp/tcp pcb：UDP 还会按
 *          UDPLITE/NOCHKSUM 类型设置标志；分配失败置 ERR_MEM，不支持的类型
 *          置 ERR_VAL。
 *
 * @param[in,out] msg 消息，出参为 msg->err
 *
 * @note 成功路径不写 msg->err，依赖调用者预先把它置为 ERR_OK。
 */
static void pcb_new(struct api_msg_msg *msg)
{
    LWIP_ASSERT("pcb_new: pcb already allocated", msg->conn->pcb.tcp == NULL);

    /* Allocate a PCB for this connection */
    switch (NETCONNTYPE_GROUP(msg->conn->type)) {
#if LWIP_RAW

        case NETCONN_RAW:
            msg->conn->pcb.raw = raw_new(msg->msg.n.proto);

            if (msg->conn->pcb.raw == NULL) {
                msg->err = ERR_MEM;
                break;
            }

            raw_recv(msg->conn->pcb.raw, recv_raw, msg->conn);
            break;
#endif /* LWIP_RAW */
#if LWIP_UDP

        case NETCONN_UDP:
            msg->conn->pcb.udp = udp_new();

            if (msg->conn->pcb.udp == NULL) {
                msg->err = ERR_MEM;
                break;
            }

#if LWIP_UDPLITE

            if (msg->conn->type == NETCONN_UDPLITE) {
                udp_setflags(msg->conn->pcb.udp, UDP_FLAGS_UDPLITE);
            }

#endif /* LWIP_UDPLITE */

            if (msg->conn->type == NETCONN_UDPNOCHKSUM) {
                udp_setflags(msg->conn->pcb.udp, UDP_FLAGS_NOCHKSUM);
            }

            udp_recv(msg->conn->pcb.udp, recv_udp, msg->conn);
            break;
#endif /* LWIP_UDP */
#if LWIP_TCP

        case NETCONN_TCP:
            msg->conn->pcb.tcp = tcp_new();

            if (msg->conn->pcb.tcp == NULL) {
                msg->err = ERR_MEM;
                break;
            }

            setup_tcp(msg->conn);
            break;
#endif /* LWIP_TCP */

        default:
            /* Unsupported netconn type, e.g. protocol disabled */
            msg->err = ERR_VAL;
            break;
    }
}

/**
 * @brief 在 tcpip 线程中为新 netconn 创建 pcb
 *
 * @details 先把 msg->err 置为 ERR_OK，仅在 pcb 为空时调用 pcb_new()；
 *          已存在 pcb 时不做任何处理，直接视为成功。
 *
 * @param[in,out] msg 指向待初始化连接的消息，出参为 err
 */
void do_newconn(struct api_msg_msg *msg)
{
    msg->err = ERR_OK;

    if (msg->conn->pcb.tcp == NULL) {
        pcb_new(msg);
    }

    /* Else? This "new" connection already has a PCB allocated. */
    /* Is this an error condition? Should it be deleted? */
    /* We currently just are happy and return. */

    TCPIP_APIMSG_ACK(msg);
}

/**
 * @brief 分配并初始化一个 netconn（不创建 pcb）
 *
 * @details 从 MEMP_NETCONN 内存池取结构，按类型确定 recvmbox 大小，创建
 *          op_completed 信号量与 recvmbox，并初始化状态、回调、socket 号、
 *          超时与接收缓冲等字段；任一步失败都会回收已分配资源。
 *
 * @param[in] t netconn 类型
 * @param[in] callback 状态变化回调
 *
 * @return 成功返回新 netconn，内存或同步对象不足时返回 NULL
 */
struct netconn *netconn_alloc(enum netconn_type t, netconn_callback callback)
{
    struct netconn *conn;
    int             size;

    conn = (struct netconn *)memp_malloc(MEMP_NETCONN);

    if (conn == NULL) {
        return NULL;
    }

    conn->last_err = ERR_OK;
    conn->type     = t;
    conn->pcb.tcp  = NULL;

#if (DEFAULT_RAW_RECVMBOX_SIZE == DEFAULT_UDP_RECVMBOX_SIZE) && (DEFAULT_RAW_RECVMBOX_SIZE == DEFAULT_TCP_RECVMBOX_SIZE)
    size = DEFAULT_RAW_RECVMBOX_SIZE;
#else

    switch (NETCONNTYPE_GROUP(t)) {
#if LWIP_RAW

        case NETCONN_RAW:
            size = DEFAULT_RAW_RECVMBOX_SIZE;
            break;
#endif /* LWIP_RAW */
#if LWIP_UDP

        case NETCONN_UDP:
            size = DEFAULT_UDP_RECVMBOX_SIZE;
            break;
#endif /* LWIP_UDP */
#if LWIP_TCP

        case NETCONN_TCP:
            size = DEFAULT_TCP_RECVMBOX_SIZE;
            break;
#endif /* LWIP_TCP */

        default:
            LWIP_ASSERT("netconn_alloc: undefined netconn_type", 0);
            goto free_and_return;
    }

#endif

    if (sys_sem_new(&conn->op_completed, 0) != ERR_OK) {
        goto free_and_return;
    }

    if (sys_mbox_new(&conn->recvmbox, size) != ERR_OK) {
        sys_sem_free(&conn->op_completed);
        goto free_and_return;
    }

#if LWIP_TCP
    sys_mbox_set_invalid(&conn->acceptmbox);
#endif
    conn->state = NETCONN_NONE;
#if LWIP_SOCKET
    /* initialize socket to -1 since 0 is a valid socket */
    conn->socket = -1;
#endif /* LWIP_SOCKET */
    conn->callback = callback;
#if LWIP_TCP
    conn->current_msg  = NULL;
    conn->write_offset = 0;
#endif /* LWIP_TCP */
#if LWIP_SO_SNDTIMEO
    conn->send_timeout = 0;
#endif /* LWIP_SO_SNDTIMEO */
#if LWIP_SO_RCVTIMEO
    conn->recv_timeout = 0;
#endif /* LWIP_SO_RCVTIMEO */
#if LWIP_SO_RCVBUF
    conn->recv_bufsize = RECV_BUFSIZE_DEFAULT;
    conn->recv_avail   = 0;
#endif /* LWIP_SO_RCVBUF */
    conn->flags = 0;
    return conn;
free_and_return:
    memp_free(MEMP_NETCONN, conn);
    return NULL;
}

/**
 * @brief 释放 netconn 结构本身
 *
 * @details 释放 op_completed 信号量并把 netconn 归还内存池。
 *
 * @param[in] conn 待释放的 netconn
 *
 * @note 调用前必须已释放 pcb、recvmbox 与 acceptmbox，否则断言失败。
 */
void netconn_free(struct netconn *conn)
{
    LWIP_ASSERT("PCB must be deallocated outside this function", conn->pcb.tcp == NULL);
    LWIP_ASSERT("recvmbox must be deallocated before calling this function", !sys_mbox_valid(&conn->recvmbox));
#if LWIP_TCP
    LWIP_ASSERT("acceptmbox must be deallocated before calling this function", !sys_mbox_valid(&conn->acceptmbox));
#endif /* LWIP_TCP */

    sys_sem_free(&conn->op_completed);
    sys_sem_set_invalid(&conn->op_completed);

    memp_free(MEMP_NETCONN, conn);
}

/**
 * @brief 清空并释放 netconn 的 recvmbox 与 acceptmbox
 *
 * @details recvmbox 中：TCP 数据包先归还接收窗口再释放 pbuf，其他类型按
 *          netbuf 释放；acceptmbox 中：对每个排队的新连接执行 tcp_accepted、
 *          递归清空其邮箱、中止其 pcb 并释放 netconn；最后释放并使两个邮箱
 *          失效。
 *
 * @param[in] conn 待清空的 netconn
 *
 * @note 对 acceptmbox 中的每个新连接递归调用本函数，因此可处理多层嵌套。
 */
static void netconn_drain(struct netconn *conn)
{
    void *mem;
#if LWIP_TCP
    struct pbuf *p;
#endif /* LWIP_TCP */

    /* This runs in tcpip_thread, so we don't need to lock against rx packets */

    /* Delete and drain the recvmbox. */
    if (sys_mbox_valid(&conn->recvmbox)) {
        while (sys_mbox_tryfetch(&conn->recvmbox, &mem) != SYS_MBOX_EMPTY) {
#if LWIP_TCP

            if (conn->type == NETCONN_TCP) {
                if (mem != NULL) {
                    p = (struct pbuf *)mem;

                    /* pcb might be set to NULL already by err_tcp() */
                    if (conn->pcb.tcp != NULL) {
                        tcp_recved(conn->pcb.tcp, p->tot_len);
                    }

                    pbuf_free(p);
                }
            } else
#endif /* LWIP_TCP */
            {
                netbuf_delete((struct netbuf *)mem);
            }
        }

        sys_mbox_free(&conn->recvmbox);
        sys_mbox_set_invalid(&conn->recvmbox);
    }

    /* Delete and drain the acceptmbox. */
#if LWIP_TCP

    if (sys_mbox_valid(&conn->acceptmbox)) {
        while (sys_mbox_tryfetch(&conn->acceptmbox, &mem) != SYS_MBOX_EMPTY) {
            struct netconn *newconn = (struct netconn *)mem;

            /* Only tcp pcbs have an acceptmbox, so no need to check conn->type */
            /* pcb might be set to NULL already by err_tcp() */
            if (conn->pcb.tcp != NULL) {
                tcp_accepted(conn->pcb.tcp);
            }

            /* drain recvmbox */
            netconn_drain(newconn);

            if (newconn->pcb.tcp != NULL) {
                tcp_abort(newconn->pcb.tcp);
                newconn->pcb.tcp = NULL;
            }

            netconn_free(newconn);
        }

        sys_mbox_free(&conn->acceptmbox);
        sys_mbox_set_invalid(&conn->acceptmbox);
    }

#endif /* LWIP_TCP */
}

#if LWIP_TCP
/**
 * @brief 尝试关闭 TCP netconn，失败时等待 poll/sent 回调重试
 *
 * @details 按关闭方向复位相应回调后调用 tcp_close() 或 tcp_shutdown()；
 *          成功则回填结果、复位状态、按方向上报事件并唤醒应用线程；失败则
 *          恢复回调，等待 poll_tcp 或 sent_tcp 再次调用本函数。
 *
 * @param[in] conn 处于 NETCONN_CLOSE 状态的 TCP netconn
 *
 * @note 关闭监听 pcb 不应失败，失败路径对此有断言。
 */
static void do_close_internal(struct netconn *conn)
{
    err_t err;
    u8_t  shut, shut_rx, shut_tx, close;

    LWIP_ASSERT("invalid conn", (conn != NULL));
    LWIP_ASSERT("this is for tcp netconns only", (conn->type == NETCONN_TCP));
    LWIP_ASSERT("conn must be in state NETCONN_CLOSE", (conn->state == NETCONN_CLOSE));
    LWIP_ASSERT("pcb already closed", (conn->pcb.tcp != NULL));
    LWIP_ASSERT("conn->current_msg != NULL", conn->current_msg != NULL);

    shut    = conn->current_msg->msg.sd.shut;
    shut_rx = shut & NETCONN_SHUT_RD;
    shut_tx = shut & NETCONN_SHUT_WR;
    /* shutting down both ends is the same as closing */
    close   = shut == NETCONN_SHUT_RDWR;

    /* Set back some callback pointers */
    if (close) {
        tcp_arg(conn->pcb.tcp, NULL);
    }

    if (conn->pcb.tcp->state == LISTEN) {
        tcp_accept(conn->pcb.tcp, NULL);
    } else {
        /* some callbacks have to be reset if tcp_close is not successful */
        if (shut_rx) {
            tcp_recv(conn->pcb.tcp, NULL);
            tcp_accept(conn->pcb.tcp, NULL);
        }

        if (shut_tx) {
            tcp_sent(conn->pcb.tcp, NULL);
        }

        if (close) {
            tcp_poll(conn->pcb.tcp, NULL, 4);
            tcp_err(conn->pcb.tcp, NULL);
        }
    }

    /* Try to close the connection */
    if (close) {
        err = tcp_close(conn->pcb.tcp);
    } else {
        err = tcp_shutdown(conn->pcb.tcp, shut_rx, shut_tx);
    }

    if (err == ERR_OK) {
        /* Closing succeeded */
        conn->current_msg->err = ERR_OK;
        conn->current_msg      = NULL;
        conn->state            = NETCONN_NONE;

        if (close) {
            /* Set back some callback pointers as conn is going away */
            conn->pcb.tcp = NULL;
            /* Trigger select() in socket layer. Make sure everybody notices activity
             on the connection, error first! */
            API_EVENT(conn, NETCONN_EVT_ERROR, 0);
        }

        if (shut_rx) {
            API_EVENT(conn, NETCONN_EVT_RCVPLUS, 0);
        }

        if (shut_tx) {
            API_EVENT(conn, NETCONN_EVT_SENDPLUS, 0);
        }

        /* wake up the application task */
        sys_sem_signal(&conn->op_completed);
    } else {
        /* Closing failed, restore some of the callbacks */
        /* Closing of listen pcb will never fail! */
        LWIP_ASSERT("Closing a listen pcb may not fail!", (conn->pcb.tcp->state != LISTEN));
        tcp_sent(conn->pcb.tcp, sent_tcp);
        tcp_poll(conn->pcb.tcp, poll_tcp, 4);
        tcp_err(conn->pcb.tcp, err_tcp);
        tcp_arg(conn->pcb.tcp, conn);
        /* don't restore recv callback: we don't want to receive any more data */
    }

    /* If closing didn't succeed, we get called again either
       from poll_tcp or from sent_tcp */
}
#endif /* LWIP_TCP */

/**
 * @brief 在 tcpip 线程中删除 netconn 的 pcb 与邮箱
 *
 * @details 连接处于写、关闭等中间状态时返回 ERR_INPROGRESS；否则清空
 *          recvmbox/acceptmbox，按类型删除 raw/udp pcb，TCP 则转入
 *          do_close_internal() 并提前返回，最后由该函数唤醒应用线程。
 *
 * @param[in,out] msg 指向待删除连接的消息，出参为 err
 *
 * @note TCP 分支提前 return，消息的 ACK 由 do_close_internal() 完成。
 */
void do_delconn(struct api_msg_msg *msg)
{
    /* @todo TCP: abort running write/connect? */
    if ((msg->conn->state != NETCONN_NONE) && (msg->conn->state != NETCONN_LISTEN) && (msg->conn->state != NETCONN_CONNECT)) {
        /* this only happens for TCP netconns */
        LWIP_ASSERT("msg->conn->type == NETCONN_TCP", msg->conn->type == NETCONN_TCP);
        msg->err = ERR_INPROGRESS;
    } else {
        LWIP_ASSERT("blocking connect in progress", (msg->conn->state != NETCONN_CONNECT) || IN_NONBLOCKING_CONNECT(msg->conn));
        /* Drain and delete mboxes */
        netconn_drain(msg->conn);

        if (msg->conn->pcb.tcp != NULL) {

            switch (NETCONNTYPE_GROUP(msg->conn->type)) {
#if LWIP_RAW

                case NETCONN_RAW:
                    raw_remove(msg->conn->pcb.raw);
                    break;
#endif /* LWIP_RAW */
#if LWIP_UDP

                case NETCONN_UDP:
                    msg->conn->pcb.udp->recv_arg = NULL;
                    udp_remove(msg->conn->pcb.udp);
                    break;
#endif /* LWIP_UDP */
#if LWIP_TCP

                case NETCONN_TCP:
                    LWIP_ASSERT("already writing or closing", msg->conn->current_msg == NULL && msg->conn->write_offset == 0);
                    msg->conn->state       = NETCONN_CLOSE;
                    msg->msg.sd.shut       = NETCONN_SHUT_RDWR;
                    msg->conn->current_msg = msg;
                    do_close_internal(msg->conn);
                    /* API_EVENT is called inside do_close_internal, before releasing
                       the application thread, so we can return at this point! */
                    return;
#endif /* LWIP_TCP */

                default:
                    break;
            }

            msg->conn->pcb.tcp = NULL;
        }

        /* tcp netconns don't come here! */

        /* @todo: this lets select make the socket readable and writable,
           which is wrong! errfd instead? */
        API_EVENT(msg->conn, NETCONN_EVT_RCVPLUS, 0);
        API_EVENT(msg->conn, NETCONN_EVT_SENDPLUS, 0);
    }

    if (sys_sem_valid(&msg->conn->op_completed)) {
        sys_sem_signal(&msg->conn->op_completed);
    }
}

/**
 * @brief 在 tcpip 线程中把 pcb 绑定到地址与端口
 *
 * @details 已有致命错误时直接返回该错误；否则按 netconn 类型调用
 *          raw_bind/udp_bind/tcp_bind，pcb 为空或类型不支持时返回 ERR_VAL。
 *
 * @param[in,out] msg 指向连接及绑定参数的消息，出参为 err
 */
void do_bind(struct api_msg_msg *msg)
{
    if (ERR_IS_FATAL(msg->conn->last_err)) {
        msg->err = msg->conn->last_err;
    } else {
        msg->err = ERR_VAL;

        if (msg->conn->pcb.tcp != NULL) {
            switch (NETCONNTYPE_GROUP(msg->conn->type)) {
#if LWIP_RAW

                case NETCONN_RAW:
                    msg->err = raw_bind(msg->conn->pcb.raw, msg->msg.bc.ipaddr);
                    break;
#endif /* LWIP_RAW */
#if LWIP_UDP

                case NETCONN_UDP:
                    msg->err = udp_bind(msg->conn->pcb.udp, msg->msg.bc.ipaddr, msg->msg.bc.port);
                    break;
#endif /* LWIP_UDP */
#if LWIP_TCP

                case NETCONN_TCP:
                    msg->err = tcp_bind(msg->conn->pcb.tcp, msg->msg.bc.ipaddr, msg->msg.bc.port);
                    break;
#endif /* LWIP_TCP */

                default:
                    break;
            }
        }
    }

    TCPIP_APIMSG_ACK(msg);
}

#if LWIP_TCP
/**
 * @brief TCP 连接建立（或被复位）时的回调
 *
 * @details 把结果写入挂起的连接消息，连接成功时重新安装 pcb 回调；随后清除
 *          非阻塞连接标记与连接状态并上报 SENDPLUS 事件；阻塞连接在此唤醒
 *          等待中的应用线程，非阻塞连接则把 last_err 置为 ERR_OK。
 *
 * @param[in] arg 关联的 netconn
 * @param[in] pcb 对应的 tcp_pcb
 * @param[in] err 连接结果
 *
 * @return 固定返回 ERR_OK；arg 为 NULL 时返回 ERR_VAL
 */
static err_t do_connected(void *arg, struct tcp_pcb *pcb, err_t err)
{
    struct netconn *conn;
    int             was_blocking;

    LWIP_UNUSED_ARG(pcb);

    conn = (struct netconn *)arg;

    if (conn == NULL) {
        return ERR_VAL;
    }

    LWIP_ASSERT("conn->state == NETCONN_CONNECT", conn->state == NETCONN_CONNECT);
    LWIP_ASSERT("(conn->current_msg != NULL) || conn->in_non_blocking_connect", (conn->current_msg != NULL) || IN_NONBLOCKING_CONNECT(conn));

    if (conn->current_msg != NULL) {
        conn->current_msg->err = err;
    }

    if ((conn->type == NETCONN_TCP) && (err == ERR_OK)) {
        setup_tcp(conn);
    }

    was_blocking = !IN_NONBLOCKING_CONNECT(conn);
    SET_NONBLOCKING_CONNECT(conn, 0);
    conn->current_msg = NULL;
    conn->state       = NETCONN_NONE;

    if (!was_blocking) {
        NETCONN_SET_SAFE_ERR(conn, ERR_OK);
    }

    API_EVENT(conn, NETCONN_EVT_SENDPLUS, 0);

    if (was_blocking) {
        sys_sem_signal(&conn->op_completed);
    }

    return ERR_OK;
}
#endif /* LWIP_TCP */

/**
 * @brief 在 tcpip 线程中把 pcb 连接到远端地址与端口
 *
 * @details pcb 为空（例如重复连接）时返回 ERR_CLSD；否则按类型调用
 *          raw/udp/tcp connect。TCP 非阻塞连接返回 ERR_INPROGRESS 并立即
 *          唤醒调用者，阻塞连接则把消息挂起等待 do_connected/err_tcp 通知。
 *
 * @param[in,out] msg 指向连接及对端地址的消息，出参为 err
 *
 * @note 阻塞 TCP 连接路径提前 return，不在本函数中发送完成信号。
 */
void do_connect(struct api_msg_msg *msg)
{
    if (msg->conn->pcb.tcp == NULL) {
        /* This may happen when calling netconn_connect() a second time */
        msg->err = ERR_CLSD;
    } else {
        switch (NETCONNTYPE_GROUP(msg->conn->type)) {
#if LWIP_RAW

            case NETCONN_RAW:
                msg->err = raw_connect(msg->conn->pcb.raw, msg->msg.bc.ipaddr);
                break;
#endif /* LWIP_RAW */
#if LWIP_UDP

            case NETCONN_UDP:
                msg->err = udp_connect(msg->conn->pcb.udp, msg->msg.bc.ipaddr, msg->msg.bc.port);
                break;
#endif /* LWIP_UDP */
#if LWIP_TCP

            case NETCONN_TCP:

                /* Prevent connect while doing any other action. */
                if (msg->conn->state != NETCONN_NONE) {
                    msg->err = ERR_ISCONN;
                } else {
                    setup_tcp(msg->conn);
                    msg->err = tcp_connect(msg->conn->pcb.tcp, msg->msg.bc.ipaddr, msg->msg.bc.port, do_connected);

                    if (msg->err == ERR_OK) {
                        u8_t non_blocking = netconn_is_nonblocking(msg->conn);
                        msg->conn->state  = NETCONN_CONNECT;
                        SET_NONBLOCKING_CONNECT(msg->conn, non_blocking);

                        if (non_blocking) {
                            msg->err = ERR_INPROGRESS;
                        } else {
                            msg->conn->current_msg = msg;
                            /* sys_sem_signal() is called from do_connected (or err_tcp()),
                             * when the connection is established! */
                            return;
                        }
                    }
                }

                break;
#endif /* LWIP_TCP */

            default:
                LWIP_ERROR("Invalid netconn type", 0, do { msg->err = ERR_VAL; } while (0));

                break;
        }
    }

    sys_sem_signal(&msg->conn->op_completed);
}

/**
 * @brief 在 tcpip 线程中断开 UDP pcb 与对端的关联
 *
 * @details 仅对 UDP 类型 netconn 调用 udp_disconnect() 并返回 ERR_OK，
 *          其他类型一律返回 ERR_VAL。
 *
 * @param[in,out] msg 指向待断开连接的消息，出参为 err
 */
void do_disconnect(struct api_msg_msg *msg)
{
#if LWIP_UDP

    if (NETCONNTYPE_GROUP(msg->conn->type) == NETCONN_UDP) {
        udp_disconnect(msg->conn->pcb.udp);
        msg->err = ERR_OK;
    } else
#endif /* LWIP_UDP */
    {
        msg->err = ERR_VAL;
    }

    TCPIP_APIMSG_ACK(msg);
}

#if LWIP_TCP
/**
 * @brief 在 tcpip 线程中把 TCP pcb 切换为监听状态
 *
 * @details 校验致命错误与当前状态后创建 listen pcb；成功后释放 recvmbox、
 *          创建 acceptmbox 并安装 accept_function 回调。acceptmbox 创建失败
 *          时关闭新 pcb 并清空 conn->pcb.tcp。
 *
 * @param[in,out] msg 指向待监听连接的消息，出参为 err
 *
 * @note 创建 listen pcb 成功后原 pcb 已被释放，因此后续失败路径只能关闭
 *       新的 lpcb，无法回退。
 */
void do_listen(struct api_msg_msg *msg)
{
    if (ERR_IS_FATAL(msg->conn->last_err)) {
        msg->err = msg->conn->last_err;
    } else {
        msg->err = ERR_CONN;

        if (msg->conn->pcb.tcp != NULL) {
            if (msg->conn->type == NETCONN_TCP) {
                if (msg->conn->state == NETCONN_NONE) {
#if TCP_LISTEN_BACKLOG
                    struct tcp_pcb *lpcb = tcp_listen_with_backlog(msg->conn->pcb.tcp, msg->msg.lb.backlog);
#else  /* TCP_LISTEN_BACKLOG */
                    struct tcp_pcb *lpcb = tcp_listen(msg->conn->pcb.tcp);
#endif /* TCP_LISTEN_BACKLOG */

                    if (lpcb == NULL) {
                        /* in this case, the old pcb is still allocated */
                        msg->err = ERR_MEM;
                    } else {
                        /* delete the recvmbox and allocate the acceptmbox */
                        if (sys_mbox_valid(&msg->conn->recvmbox)) {
                            /** @todo: should we drain the recvmbox here? */
                            sys_mbox_free(&msg->conn->recvmbox);
                            sys_mbox_set_invalid(&msg->conn->recvmbox);
                        }

                        msg->err = ERR_OK;

                        if (!sys_mbox_valid(&msg->conn->acceptmbox)) {
                            msg->err = sys_mbox_new(&msg->conn->acceptmbox, DEFAULT_ACCEPTMBOX_SIZE);
                        }

                        if (msg->err == ERR_OK) {
                            msg->conn->state   = NETCONN_LISTEN;
                            msg->conn->pcb.tcp = lpcb;
                            tcp_arg(msg->conn->pcb.tcp, msg->conn);
                            tcp_accept(msg->conn->pcb.tcp, accept_function);
                        } else {
                            /* since the old pcb is already deallocated, free lpcb now */
                            tcp_close(lpcb);
                            msg->conn->pcb.tcp = NULL;
                        }
                    }
                }
            } else {
                msg->err = ERR_ARG;
            }
        }
    }

    TCPIP_APIMSG_ACK(msg);
}
#endif /* LWIP_TCP */

/**
 * @brief 在 tcpip 线程中通过 RAW 或 UDP pcb 发送数据
 *
 * @details 已有致命错误时直接返回该错误；netbuf 中地址为任意地址时调用
 *          已连接发送接口，否则调用带目的地址的发送接口；开启
 *          LWIP_CHECKSUM_ON_COPY 时还会传递校验和标志。
 *
 * @param[in,out] msg 指向连接及待发送 netbuf 的消息，出参为 err
 */
void do_send(struct api_msg_msg *msg)
{
    if (ERR_IS_FATAL(msg->conn->last_err)) {
        msg->err = msg->conn->last_err;
    } else {
        msg->err = ERR_CONN;

        if (msg->conn->pcb.tcp != NULL) {
            switch (NETCONNTYPE_GROUP(msg->conn->type)) {
#if LWIP_RAW

                case NETCONN_RAW:
                    if (ip_addr_isany(&msg->msg.b->addr)) {
                        msg->err = raw_send(msg->conn->pcb.raw, msg->msg.b->p);
                    } else {
                        msg->err = raw_sendto(msg->conn->pcb.raw, msg->msg.b->p, &msg->msg.b->addr);
                    }

                    break;
#endif
#if LWIP_UDP

                case NETCONN_UDP:
#if LWIP_CHECKSUM_ON_COPY
                    if (ip_addr_isany(&msg->msg.b->addr)) {
                        msg->err =
                            udp_send_chksum(msg->conn->pcb.udp, msg->msg.b->p, msg->msg.b->flags & NETBUF_FLAG_CHKSUM, msg->msg.b->toport_chksum);
                    } else {
                        msg->err = udp_sendto_chksum(
                            msg->conn->pcb.udp, msg->msg.b->p, &msg->msg.b->addr, msg->msg.b->port, msg->msg.b->flags & NETBUF_FLAG_CHKSUM,
                            msg->msg.b->toport_chksum);
                    }

#else  /* LWIP_CHECKSUM_ON_COPY */

                    if (ip_addr_isany(&msg->msg.b->addr)) {
                        msg->err = udp_send(msg->conn->pcb.udp, msg->msg.b->p);
                    } else {
                        msg->err = udp_sendto(msg->conn->pcb.udp, msg->msg.b->p, &msg->msg.b->addr, msg->msg.b->port);
                    }

#endif /* LWIP_CHECKSUM_ON_COPY */
                    break;
#endif /* LWIP_UDP */

                default:
                    break;
            }
        }
    }

    TCPIP_APIMSG_ACK(msg);
}

#if LWIP_TCP
/**
 * @brief 在 tcpip 线程中告知 TCP pcb 应用已消费数据
 *
 * @details 监听状态下调用 tcp_accepted() 释放 backlog 名额；否则把
 *          msg->msg.r.len 拆成不超过 0xffff 的分片循环调用 tcp_recved()。
 *
 * @param[in,out] msg 指向连接及已消费字节数的消息，出参为 err
 */
void do_recv(struct api_msg_msg *msg)
{
    msg->err = ERR_OK;

    if (msg->conn->pcb.tcp != NULL) {
        if (msg->conn->type == NETCONN_TCP) {
#if TCP_LISTEN_BACKLOG

            if (msg->conn->pcb.tcp->state == LISTEN) {
                tcp_accepted(msg->conn->pcb.tcp);
            } else
#endif /* TCP_LISTEN_BACKLOG */
            {
                u32_t remaining = msg->msg.r.len;

                do {
                    u16_t recved = (remaining > 0xffff) ? 0xffff : (u16_t)remaining;
                    tcp_recved(msg->conn->pcb.tcp, recved);
                    remaining -= recved;
                } while (remaining != 0);
            }
        }
    }

    TCPIP_APIMSG_ACK(msg);
}

/**
 * @brief 继续执行挂在 netconn 上的 TCP 写操作
 *
 * @details 依据剩余长度与发送缓冲计算本次写入量并调用 tcp_write()/
 *          tcp_output()。阻塞模式遇 ERR_MEM 时保留状态，等待 sent_tcp 或
 *          poll_tcp 再次调用；非阻塞模式只写一次，剩余部分通过
 *          SENDMINUS/CHECK_WRITESPACE 交给 poll_tcp 处理。写完后回填结果、
 *          复位状态并唤醒应用线程（核心锁模式下可能延迟唤醒）。
 *
 * @param[in] conn 处于 NETCONN_WRITE 状态的 netconn
 *
 * @return ERR_OK 表示本轮处理结束；在 LWIP_TCPIP_CORE_LOCKING 下数据尚未
 *         全部写出时返回 ERR_MEM，由 do_write 继续等待
 *
 * @note 发送超时（LWIP_SO_SNDTIMEO）到期时按已写字节数结束本次写操作。
 */
static err_t do_writemore(struct netconn *conn)
{
    err_t  err;
    void  *dataptr;
    u16_t  len, available;
    u8_t   write_finished = 0;
    size_t diff;
    u8_t   dontblock = netconn_is_nonblocking(conn) || (conn->current_msg->msg.w.apiflags & NETCONN_DONTBLOCK);
    u8_t   apiflags  = conn->current_msg->msg.w.apiflags;

    LWIP_ASSERT("conn != NULL", conn != NULL);
    LWIP_ASSERT("conn->state == NETCONN_WRITE", (conn->state == NETCONN_WRITE));
    LWIP_ASSERT("conn->current_msg != NULL", conn->current_msg != NULL);
    LWIP_ASSERT("conn->pcb.tcp != NULL", conn->pcb.tcp != NULL);
    LWIP_ASSERT("conn->write_offset < conn->current_msg->msg.w.len", conn->write_offset < conn->current_msg->msg.w.len);

#if LWIP_SO_SNDTIMEO

    if ((conn->send_timeout != 0) && ((s32_t)(sys_now() - conn->current_msg->msg.w.time_started) >= conn->send_timeout)) {
        write_finished = 1;

        if (conn->write_offset == 0) {
            /* nothing has been written */
            err                          = ERR_WOULDBLOCK;
            conn->current_msg->msg.w.len = 0;
        } else {
            /* partial write */
            err                          = ERR_OK;
            conn->current_msg->msg.w.len = conn->write_offset;
        }
    } else
#endif /* LWIP_SO_SNDTIMEO */
    {
        dataptr = (u8_t *)conn->current_msg->msg.w.dataptr + conn->write_offset;
        diff    = conn->current_msg->msg.w.len - conn->write_offset;

        if (diff > 0xffffUL) { /* max_u16_t */
            len = 0xffff;
#if LWIP_TCPIP_CORE_LOCKING
            conn->flags |= NETCONN_FLAG_WRITE_DELAYED;
#endif
            apiflags |= TCP_WRITE_FLAG_MORE;
        } else {
            len = (u16_t)diff;
        }

        available = tcp_sndbuf(conn->pcb.tcp);

        if (available < len) {
            /* don't try to write more than sendbuf */
            len = available;

            if (dontblock) {
                if (!len) {
                    err = ERR_WOULDBLOCK;
                    goto err_mem;
                }
            } else {
#if LWIP_TCPIP_CORE_LOCKING
                conn->flags |= NETCONN_FLAG_WRITE_DELAYED;
#endif
                apiflags |= TCP_WRITE_FLAG_MORE;
            }
        }

        LWIP_ASSERT("do_writemore: invalid length!", ((conn->write_offset + len) <= conn->current_msg->msg.w.len));
        err = tcp_write(conn->pcb.tcp, dataptr, len, apiflags);

        /* if OK or memory error, check available space */
        if ((err == ERR_OK) || (err == ERR_MEM)) {
        err_mem:

            if (dontblock && (len < conn->current_msg->msg.w.len)) {
                /* non-blocking write did not write everything: mark the pcb non-writable
                   and let poll_tcp check writable space to mark the pcb writable again */
                API_EVENT(conn, NETCONN_EVT_SENDMINUS, len);
                conn->flags |= NETCONN_FLAG_CHECK_WRITESPACE;
            } else if ((tcp_sndbuf(conn->pcb.tcp) <= TCP_SNDLOWAT) || (tcp_sndqueuelen(conn->pcb.tcp) >= TCP_SNDQUEUELOWAT)) {
                /* The queued byte- or pbuf-count exceeds the configured low-water limit,
                   let select mark this pcb as non-writable. */
                API_EVENT(conn, NETCONN_EVT_SENDMINUS, len);
            }
        }

        if (err == ERR_OK) {
            conn->write_offset += len;

            if ((conn->write_offset == conn->current_msg->msg.w.len) || dontblock) {
                /* return sent length */
                conn->current_msg->msg.w.len = conn->write_offset;
                /* everything was written */
                write_finished               = 1;
                conn->write_offset           = 0;
            }

            tcp_output(conn->pcb.tcp);
        } else if ((err == ERR_MEM) && !dontblock) {
            /* If ERR_MEM, we wait for sent_tcp or poll_tcp to be called
               we do NOT return to the application thread, since ERR_MEM is
               only a temporary error! */

            /* tcp_write returned ERR_MEM, try tcp_output anyway */
            tcp_output(conn->pcb.tcp);

#if LWIP_TCPIP_CORE_LOCKING
            conn->flags |= NETCONN_FLAG_WRITE_DELAYED;
#endif
        } else {
            /* On errors != ERR_MEM, we don't try writing any more but return
               the error to the application thread. */
            write_finished               = 1;
            conn->current_msg->msg.w.len = 0;
        }
    }

    if (write_finished) {
        /* everything was written: set back connection state
           and back to application task */
        conn->current_msg->err = err;
        conn->current_msg      = NULL;
        conn->state            = NETCONN_NONE;
#if LWIP_TCPIP_CORE_LOCKING

        if ((conn->flags & NETCONN_FLAG_WRITE_DELAYED) != 0)
#endif
        {
            sys_sem_signal(&conn->op_completed);
        }
    }

#if LWIP_TCPIP_CORE_LOCKING
    else
        return ERR_MEM;

#endif
    return ERR_OK;
}
#endif /* LWIP_TCP */

/**
 * @brief 在 tcpip 线程中通过 TCP pcb 发送数据
 *
 * @details 校验致命错误与连接状态后记录挂起消息与写偏移并调用
 *          do_writemore()；核心锁模式下若数据未写完，则临时释放核心锁并
 *          等待 op_completed，再重新加锁确认状态。
 *
 * @param[in,out] msg 指向连接及待写数据的消息，出参为 err
 *
 * @note 走 TCP 写路径时提前 return，ACK 由 do_writemore() 负责。
 */
void do_write(struct api_msg_msg *msg)
{
    if (ERR_IS_FATAL(msg->conn->last_err)) {
        msg->err = msg->conn->last_err;
    } else {
        if (msg->conn->type == NETCONN_TCP) {
#if LWIP_TCP

            if (msg->conn->state != NETCONN_NONE) {
                /* netconn is connecting, closing or in blocking write */
                msg->err = ERR_INPROGRESS;
            } else if (msg->conn->pcb.tcp != NULL) {
                msg->conn->state = NETCONN_WRITE;
                /* set all the variables used by do_writemore */
                LWIP_ASSERT("already writing or closing", msg->conn->current_msg == NULL && msg->conn->write_offset == 0);
                LWIP_ASSERT("msg->msg.w.len != 0", msg->msg.w.len != 0);
                msg->conn->current_msg  = msg;
                msg->conn->write_offset = 0;
#if LWIP_TCPIP_CORE_LOCKING
                msg->conn->flags &= ~NETCONN_FLAG_WRITE_DELAYED;

                if (do_writemore(msg->conn) != ERR_OK) {
                    LWIP_ASSERT("state!", msg->conn->state == NETCONN_WRITE);
                    UNLOCK_TCPIP_CORE();
                    sys_arch_sem_wait(&msg->conn->op_completed, 0);
                    LOCK_TCPIP_CORE();
                    LWIP_ASSERT("state!", msg->conn->state == NETCONN_NONE);
                }

#else  /* LWIP_TCPIP_CORE_LOCKING */
                do_writemore(msg->conn);
#endif /* LWIP_TCPIP_CORE_LOCKING */
                /* for both cases: if do_writemore was called, don't ACK the APIMSG
                   since do_writemore ACKs it! */
                return;
            } else {
                msg->err = ERR_CONN;
            }

#else  /* LWIP_TCP */
            msg->err = ERR_VAL;
#endif /* LWIP_TCP */
#if (LWIP_UDP || LWIP_RAW)
        } else {
            msg->err = ERR_VAL;
#endif /* (LWIP_UDP || LWIP_RAW) */
        }
    }

    TCPIP_APIMSG_ACK(msg);
}

/**
 * @brief 在 tcpip 线程中获取连接的本地或对端地址与端口
 *
 * @details pcb 为空时返回 ERR_CONN；否则先复制 IP 地址，再按类型取端口：
 *          RAW 只支持本地方向（返回协议号），UDP 未连接时对端方向报
 *          ERR_CONN，TCP 直接取 local_port/remote_port。
 *
 * @param[in,out] msg 指向连接及输出位置的消息，出参为 err
 */
void do_getaddr(struct api_msg_msg *msg)
{
    if (msg->conn->pcb.ip != NULL) {
        *(msg->msg.ad.ipaddr) = (msg->msg.ad.local ? msg->conn->pcb.ip->local_ip : msg->conn->pcb.ip->remote_ip);

        msg->err              = ERR_OK;

        switch (NETCONNTYPE_GROUP(msg->conn->type)) {
#if LWIP_RAW

            case NETCONN_RAW:
                if (msg->msg.ad.local) {
                    *(msg->msg.ad.port) = msg->conn->pcb.raw->protocol;
                } else {
                    /* return an error as connecting is only a helper for upper layers */
                    msg->err = ERR_CONN;
                }

                break;
#endif /* LWIP_RAW */
#if LWIP_UDP

            case NETCONN_UDP:
                if (msg->msg.ad.local) {
                    *(msg->msg.ad.port) = msg->conn->pcb.udp->local_port;
                } else {
                    if ((msg->conn->pcb.udp->flags & UDP_FLAGS_CONNECTED) == 0) {
                        msg->err = ERR_CONN;
                    } else {
                        *(msg->msg.ad.port) = msg->conn->pcb.udp->remote_port;
                    }
                }

                break;
#endif /* LWIP_UDP */
#if LWIP_TCP

            case NETCONN_TCP:
                *(msg->msg.ad.port) = (msg->msg.ad.local ? msg->conn->pcb.tcp->local_port : msg->conn->pcb.tcp->remote_port);
                break;
#endif /* LWIP_TCP */

            default:
                LWIP_ASSERT("invalid netconn_type", 0);
                break;
        }
    } else {
        msg->err = ERR_CONN;
    }

    TCPIP_APIMSG_ACK(msg);
}

/**
 * @brief 在 tcpip 线程中关闭 TCP pcb
 *
 * @details 连接处于写等中间状态时返回 ERR_INPROGRESS；LISTEN 状态不支持
 *          半关闭；关闭读方向前先清空邮箱；随后转入 do_close_internal()
 *          并提前返回，由它负责 ACK 消息。非 TCP 连接一律返回 ERR_VAL。
 *
 * @param[in,out] msg 指向连接及关闭方式的消息，出参为 err
 */
void do_close(struct api_msg_msg *msg)
{
#if LWIP_TCP

    /* @todo: abort running write/connect? */
    if ((msg->conn->state != NETCONN_NONE) && (msg->conn->state != NETCONN_LISTEN)) {
        /* this only happens for TCP netconns */
        LWIP_ASSERT("msg->conn->type == NETCONN_TCP", msg->conn->type == NETCONN_TCP);
        msg->err = ERR_INPROGRESS;
    } else if ((msg->conn->pcb.tcp != NULL) && (msg->conn->type == NETCONN_TCP)) {
        if ((msg->msg.sd.shut != NETCONN_SHUT_RDWR) && (msg->conn->state == NETCONN_LISTEN)) {
            /* LISTEN doesn't support half shutdown */
            msg->err = ERR_CONN;
        } else {
            if (msg->msg.sd.shut & NETCONN_SHUT_RD) {
                /* Drain and delete mboxes */
                netconn_drain(msg->conn);
            }

            LWIP_ASSERT("already writing or closing", msg->conn->current_msg == NULL && msg->conn->write_offset == 0);
            msg->conn->state       = NETCONN_CLOSE;
            msg->conn->current_msg = msg;
            do_close_internal(msg->conn);
            /* for tcp netconns, do_close_internal ACKs the message */
            return;
        }
    } else
#endif /* LWIP_TCP */
    {
        msg->err = ERR_VAL;
    }

    sys_sem_signal(&msg->conn->op_completed);
}

#if LWIP_IGMP
/**
 * @brief 在 tcpip 线程中让 UDP pcb 加入或离开组播组
 *
 * @details 校验致命错误与 pcb 有效性后，根据 join_or_leave 调用
 *          igmp_joingroup() 或 igmp_leavegroup()；非 UDP 类型返回 ERR_VAL，
 *          pcb 为空返回 ERR_CONN。
 *
 * @param[in,out] msg 指向连接及组播参数的消息，出参为 err
 */
void do_join_leave_group(struct api_msg_msg *msg)
{
    if (ERR_IS_FATAL(msg->conn->last_err)) {
        msg->err = msg->conn->last_err;
    } else {
        if (msg->conn->pcb.tcp != NULL) {
            if (NETCONNTYPE_GROUP(msg->conn->type) == NETCONN_UDP) {
#if LWIP_UDP

                if (msg->msg.jl.join_or_leave == NETCONN_JOIN) {
                    msg->err = igmp_joingroup(msg->msg.jl.netif_addr, msg->msg.jl.multiaddr);
                } else {
                    msg->err = igmp_leavegroup(msg->msg.jl.netif_addr, msg->msg.jl.multiaddr);
                }

#endif /* LWIP_UDP */
#if (LWIP_TCP || LWIP_RAW)
            } else {
                msg->err = ERR_VAL;
#endif /* (LWIP_TCP || LWIP_RAW) */
            }
        } else {
            msg->err = ERR_CONN;
        }
    }

    TCPIP_APIMSG_ACK(msg);
}
#endif /* LWIP_IGMP */

#if LWIP_DNS
/**
 * @brief DNS 解析完成（或超时）时的回调
 *
 * @details 解析成功时保存地址并把结果置 ERR_OK；ipaddr 为 NULL 表示超时
 *          或内存错误，结果置 ERR_VAL；最后唤醒等待在
 *          netconn_gethostbyname() 中的应用线程。
 *
 * @param[in] name 被解析的主机名
 * @param[in] ipaddr 解析结果，NULL 表示失败
 * @param[in] arg 指向 dns_api_msg 的上下文
 *
 * @note name 与请求中的主机名不一致时仅触发断言，随后仍按 ipaddr 处理。
 */
static void do_dns_found(const char *name, ip_addr_t *ipaddr, void *arg)
{
    struct dns_api_msg *msg = (struct dns_api_msg *)arg;

    LWIP_ASSERT("DNS response for wrong host name", strcmp(msg->name, name) == 0);
    LWIP_UNUSED_ARG(name);

    if (ipaddr == NULL) {
        /* timeout or memory error */
        *msg->err = ERR_VAL;
    } else {
        /* address was resolved */
        *msg->err  = ERR_OK;
        *msg->addr = *ipaddr;
    }

    /* wake up the application task waiting in netconn_gethostbyname */
    sys_sem_signal(msg->sem);
}

/**
 * @brief 在 tcpip 线程中发起一次 DNS 查询
 *
 * @details 调用 dns_gethostbyname() 并把返回值写入消息；若不是
 *          ERR_INPROGRESS（立即成功或出错）则直接唤醒等待的应用线程，
 *          否则等待 do_dns_found() 回调完成通知。
 *
 * @param[in] arg 指向 dns_api_msg 的查询上下文
 */
void do_gethostbyname(void *arg)
{
    struct dns_api_msg *msg = (struct dns_api_msg *)arg;

    *msg->err               = dns_gethostbyname(msg->name, msg->addr, do_dns_found, msg);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (*msg->err != ERR_INPROGRESS) {
        /* on error or immediate success, wake up the application
         * task waiting in netconn_gethostbyname */
        sys_sem_signal(msg->sem);
    }
}
#endif /* LWIP_DNS */

#endif /* LWIP_NETCONN */
