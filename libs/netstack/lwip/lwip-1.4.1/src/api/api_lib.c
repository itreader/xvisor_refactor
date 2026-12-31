/**
 * @file api_lib.c
 * @brief 顺序 API 外部接口：应用程序侧 netconn 操作封装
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

/* This is the part of the API that is linked with
   the application */

#include "lwip/opt.h"

#if LWIP_NETCONN /* don't build if not configured for use in lwipopts.h */

#include "lwip/api.h"
#include "lwip/memp.h"
#include "lwip/tcpip.h"

#include "lwip/ip.h"
#include "lwip/raw.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"

#include <libs/stringlib.h>

/**
 * @brief 创建带回调函数的 netconn，并同时创建对应的 pcb
 *
 * @details 先由 netconn_alloc() 分配 netconn，再通过 TCPIP_APIMSG 在 tcpip
 *          线程中执行 do_newconn 创建 pcb；任一步失败都会释放已分配的资源。
 *
 * @param[in] t netconn 类型（见 enum netconn_type）
 * @param[in] proto RAW 类型 netconn 使用的 IP 协议号
 * @param[in] callback 状态变化（可读、已发送等）时调用的回调
 *
 * @return 成功返回新的 netconn，内存不足或 pcb 创建失败时返回 NULL
 */
struct netconn *netconn_new_with_proto_and_callback(enum netconn_type t, u8_t proto, netconn_callback callback)
{
    struct netconn *conn;
    struct api_msg  msg;

    conn = netconn_alloc(t, callback);

    if (conn != NULL) {
        msg.function        = do_newconn;
        msg.msg.msg.n.proto = proto;
        msg.msg.conn        = conn;

        if (TCPIP_APIMSG(&msg) != ERR_OK) {
            LWIP_ASSERT("freeing conn without freeing pcb", conn->pcb.tcp == NULL);
            LWIP_ASSERT("conn has no op_completed", sys_sem_valid(&conn->op_completed));
            LWIP_ASSERT("conn has no recvmbox", sys_mbox_valid(&conn->recvmbox));
#if LWIP_TCP
            LWIP_ASSERT("conn->acceptmbox shouldn't exist", !sys_mbox_valid(&conn->acceptmbox));
#endif /* LWIP_TCP */
            sys_sem_free(&conn->op_completed);
            sys_mbox_free(&conn->recvmbox);
            memp_free(MEMP_NETCONN, conn);
            return NULL;
        }
    }

    return conn;
}

/**
 * @brief 关闭 netconn 并释放其资源
 *
 * @details 通过 do_delconn 在 tcpip 线程中删除 pcb、清空并释放邮箱，
 *          随后由 netconn_free() 释放 netconn 结构本身。UDP/RAW 会立即完全
 *          关闭，TCP 的 pcb 可能仍处于等待状态。
 *
 * @param[in] conn 待删除的 netconn，可为 NULL
 *
 * @return 始终返回 ERR_OK（do_delconn 只调用无返回值函数，其结果被忽略）
 */
err_t netconn_delete(struct netconn *conn)
{
    struct api_msg msg;

    /* No ASSERT here because possible to get a (conn == NULL) if we got an accept error */
    if (conn == NULL) {
        return ERR_OK;
    }

    msg.function = do_delconn;
    msg.msg.conn = conn;
    tcpip_apimsg(&msg);

    netconn_free(conn);

    /* don't care for return value of do_delconn since it only calls void functions */

    return ERR_OK;
}

/**
 * @brief 获取 netconn 的本地或对端 IP 地址与端口
 *
 * @details 通过 do_getaddr 在 tcpip 线程中查询 pcb；对 RAW 类型 netconn，
 *          port 返回的是协议号而不是端口。
 *
 * @param[in] conn 待查询的 netconn
 * @param[out] addr 用于返回 IP 地址
 * @param[out] port 用于返回端口（RAW 类型为协议号）
 * @param[in] local 非零查询本地地址，0 查询对端地址
 *
 * @return ERR_OK 表示查询成功，ERR_CONN 表示连接无效，
 *         ERR_ARG 表示入参为 NULL
 */
err_t netconn_getaddr(struct netconn *conn, ip_addr_t *addr, u16_t *port, u8_t local)
{
    struct api_msg msg;
    err_t          err;

    LWIP_ERROR("netconn_getaddr: invalid conn", (conn != NULL), return ERR_ARG;);
    LWIP_ERROR("netconn_getaddr: invalid addr", (addr != NULL), return ERR_ARG;);
    LWIP_ERROR("netconn_getaddr: invalid port", (port != NULL), return ERR_ARG;);

    msg.function          = do_getaddr;
    msg.msg.conn          = conn;
    msg.msg.msg.ad.ipaddr = addr;
    msg.msg.msg.ad.port   = port;
    msg.msg.msg.ad.local  = local;
    err                   = TCPIP_APIMSG(&msg);

    NETCONN_SET_SAFE_ERR(conn, err);
    return err;
}

/**
 * @brief 把 netconn 绑定到本地 IP 地址与端口
 *
 * @details 通过 do_bind 在 tcpip 线程中调用对应 pcb 的 bind 操作。
 *
 * @param[in] conn 待绑定的 netconn
 * @param[in] addr 本地 IP 地址，使用 IP_ADDR_ANY 表示绑定所有地址
 * @param[in] port 本地端口（RAW 类型忽略）
 *
 * @return ERR_OK 表示绑定成功，其余为底层 bind 返回的错误码，
 *         ERR_ARG 表示 conn 为 NULL
 *
 * @note 同一 netconn 重复绑定不一定能被完整检测。
 */
err_t netconn_bind(struct netconn *conn, ip_addr_t *addr, u16_t port)
{
    struct api_msg msg;
    err_t          err;

    LWIP_ERROR("netconn_bind: invalid conn", (conn != NULL), return ERR_ARG;);

    msg.function          = do_bind;
    msg.msg.conn          = conn;
    msg.msg.msg.bc.ipaddr = addr;
    msg.msg.msg.bc.port   = port;
    err                   = TCPIP_APIMSG(&msg);

    NETCONN_SET_SAFE_ERR(conn, err);
    return err;
}

/**
 * @brief 把 netconn 连接到远端 IP 地址与端口
 *
 * @details 通过 do_connect 在 tcpip 线程中调用对应 pcb 的 connect 操作。
 *          TCP 阻塞连接的结果由 do_connected 回调异步给出，因此这里直接
 *          调用 tcpip_apimsg 而不等待 API 消息的常规完成信号。
 *
 * @param[in] conn 待连接的 netconn
 * @param[in] addr 远端 IP 地址
 * @param[in] port 远端端口（RAW 类型忽略）
 *
 * @return ERR_OK 表示连接成功，其余为 tcp_/udp_/raw_connect 的返回值，
 *         ERR_ARG 表示 conn 为 NULL
 *
 * @note 这是唯一不使用 TCPIP_APIMSG 封装的 netconn 接口，以避免阻塞
 *       tcpip_thread；非阻塞模式下返回 ERR_INPROGRESS。
 */
err_t netconn_connect(struct netconn *conn, ip_addr_t *addr, u16_t port)
{
    struct api_msg msg;
    err_t          err;

    LWIP_ERROR("netconn_connect: invalid conn", (conn != NULL), return ERR_ARG;);

    msg.function          = do_connect;
    msg.msg.conn          = conn;
    msg.msg.msg.bc.ipaddr = addr;
    msg.msg.msg.bc.port   = port;
    /* This is the only function which need to not block tcpip_thread */
    err                   = tcpip_apimsg(&msg);

    NETCONN_SET_SAFE_ERR(conn, err);
    return err;
}

/**
 * @brief 断开 netconn 与当前对端的关联
 *
 * @details 通过 do_disconnect 在 tcpip 线程中执行，仅对 UDP netconn 有效，
 *          其他类型返回 ERR_VAL。
 *
 * @param[in] conn 待断开的 netconn
 *
 * @return ERR_OK 表示已断开，ERR_VAL 表示类型不支持，
 *         ERR_ARG 表示 conn 为 NULL
 */
err_t netconn_disconnect(struct netconn *conn)
{
    struct api_msg msg;
    err_t          err;

    LWIP_ERROR("netconn_disconnect: invalid conn", (conn != NULL), return ERR_ARG;);

    msg.function = do_disconnect;
    msg.msg.conn = conn;
    err          = TCPIP_APIMSG(&msg);

    NETCONN_SET_SAFE_ERR(conn, err);
    return err;
}

/**
 * @brief 把 TCP netconn 置为监听状态
 *
 * @details 通过 do_listen 在 tcpip 线程中把 pcb 转为 listen pcb，销毁
 *          recvmbox 并创建 acceptmbox。
 *
 * @param[in] conn 要进入监听状态的 TCP netconn
 * @param[in] backlog 监听队列长度，仅在 TCP_LISTEN_BACKLOG=1 时生效
 *
 * @return ERR_OK 表示已进入监听，ERR_ARG 表示未编译 TCP 支持，
 *         其余为 do_listen 返回的错误码
 */
err_t netconn_listen_with_backlog(struct netconn *conn, u8_t backlog)
{
#if LWIP_TCP
    struct api_msg msg;
    err_t          err;

    /* This does no harm. If TCP_LISTEN_BACKLOG is off, backlog is unused. */
    LWIP_UNUSED_ARG(backlog);

    LWIP_ERROR("netconn_listen: invalid conn", (conn != NULL), return ERR_ARG;);

    msg.function = do_listen;
    msg.msg.conn = conn;
#if TCP_LISTEN_BACKLOG
    msg.msg.msg.lb.backlog = backlog;
#endif /* TCP_LISTEN_BACKLOG */
    err = TCPIP_APIMSG(&msg);

    NETCONN_SET_SAFE_ERR(conn, err);
    return err;
#else  /* LWIP_TCP */
    LWIP_UNUSED_ARG(conn);
    LWIP_UNUSED_ARG(backlog);
    return ERR_ARG;
#endif /* LWIP_TCP */
}

/**
 * @brief 在监听中的 TCP netconn 上接受一个新连接
 *
 * @details 从 acceptmbox 取出新连接；若开启 LWIP_SO_RCVTIMEO 则按
 *          recv_timeout 等待超时。取出 NULL 表示连接已被中止。
 *
 * @param[in] conn 处于监听状态的 TCP netconn
 * @param[out] new_conn 用于返回新建立的 netconn，无连接时置 NULL
 *
 * @return ERR_OK 表示接受成功，ERR_TIMEOUT 表示等待超时，
 *         ERR_ABRT 表示连接被中止，ERR_ARG 表示入参或 acceptmbox 非法
 *
 * @note 若 conn 上已记录致命错误则立即返回该错误，避免应用线程在
 *       acceptmbox 上永久阻塞。
 */
err_t netconn_accept(struct netconn *conn, struct netconn **new_conn)
{
#if LWIP_TCP
    struct netconn *newconn;
    err_t           err;
#if TCP_LISTEN_BACKLOG
    struct api_msg msg;
#endif /* TCP_LISTEN_BACKLOG */

    LWIP_ERROR("netconn_accept: invalid pointer", (new_conn != NULL), return ERR_ARG;);
    *new_conn = NULL;
    LWIP_ERROR("netconn_accept: invalid conn", (conn != NULL), return ERR_ARG;);
    LWIP_ERROR("netconn_accept: invalid acceptmbox", sys_mbox_valid(&conn->acceptmbox), return ERR_ARG;);

    err = conn->last_err;

    if (ERR_IS_FATAL(err)) {
        /* don't recv on fatal errors: this might block the application task
           waiting on acceptmbox forever! */
        return err;
    }

#if LWIP_SO_RCVTIMEO

    if (sys_arch_mbox_fetch(&conn->acceptmbox, (void **)&newconn, conn->recv_timeout) == SYS_ARCH_TIMEOUT) {
        NETCONN_SET_SAFE_ERR(conn, ERR_TIMEOUT);
        return ERR_TIMEOUT;
    }

#else
    sys_arch_mbox_fetch(&conn->acceptmbox, (void **)&newconn, 0);
#endif /* LWIP_SO_RCVTIMEO*/
    /* Register event with callback */
    API_EVENT(conn, NETCONN_EVT_RCVMINUS, 0);

    if (newconn == NULL) {
        /* connection has been aborted */
        NETCONN_SET_SAFE_ERR(conn, ERR_ABRT);
        return ERR_ABRT;
    }

#if TCP_LISTEN_BACKLOG
    /* Let the stack know that we have accepted the connection. */
    msg.function = do_recv;
    msg.msg.conn = conn;
    /* don't care for the return value of do_recv */
    TCPIP_APIMSG(&msg);
#endif /* TCP_LISTEN_BACKLOG */

    *new_conn = newconn;
    /* don't set conn->last_err: it's only ERR_OK, anyway */
    return ERR_OK;
#else  /* LWIP_TCP */
    LWIP_UNUSED_ARG(conn);
    LWIP_UNUSED_ARG(new_conn);
    return ERR_ARG;
#endif /* LWIP_TCP */
}

/**
 * @brief 接收数据的公共实现，兼容 pbuf 与 netbuf 两种输出
 *
 * @details 从 recvmbox 取出数据（可按 recv_timeout 超时）；对 TCP 连接在
 *          取走数据后通知协议栈 do_recv 以更新接收窗口，随后更新
 *          recv_avail 并向应用回调上报 NETCONN_EVT_RCVMINUS 事件。
 *
 * @param[in] conn 待接收数据的 netconn
 * @param[out] new_buf 用于返回收到的 pbuf 或 netbuf
 *
 * @return ERR_OK 表示收到数据；ERR_TIMEOUT 表示等待超时；
 *         ERR_CLSD 表示连接已关闭；ERR_ARG/ERR_CONN 表示入参或邮箱非法；
 *         致命错误时直接返回 conn->last_err
 */
static err_t netconn_recv_data(struct netconn *conn, void **new_buf)
{
    void *buf = NULL;
    u16_t len;
    err_t err;
#if LWIP_TCP
    struct api_msg msg;
#endif /* LWIP_TCP */

    LWIP_ERROR("netconn_recv: invalid pointer", (new_buf != NULL), return ERR_ARG;);
    *new_buf = NULL;
    LWIP_ERROR("netconn_recv: invalid conn", (conn != NULL), return ERR_ARG;);
    LWIP_ERROR("netconn_accept: invalid recvmbox", sys_mbox_valid(&conn->recvmbox), return ERR_CONN;);

    err = conn->last_err;

    if (ERR_IS_FATAL(err)) {
        /* don't recv on fatal errors: this might block the application task
           waiting on recvmbox forever! */
        /* @todo: this does not allow us to fetch data that has been put into recvmbox
           before the fatal error occurred - is that a problem? */
        return err;
    }

#if LWIP_SO_RCVTIMEO

    if (sys_arch_mbox_fetch(&conn->recvmbox, &buf, conn->recv_timeout) == SYS_ARCH_TIMEOUT) {
        NETCONN_SET_SAFE_ERR(conn, ERR_TIMEOUT);
        return ERR_TIMEOUT;
    }

#else
    sys_arch_mbox_fetch(&conn->recvmbox, &buf, 0);
#endif /* LWIP_SO_RCVTIMEO*/

#if LWIP_TCP
#if (LWIP_UDP || LWIP_RAW)

    if (conn->type == NETCONN_TCP)
#endif /* (LWIP_UDP || LWIP_RAW) */
    {
        if (!netconn_get_noautorecved(conn) || (buf == NULL)) {
            /* Let the stack know that we have taken the data. */
            /* TODO: Speedup: Don't block and wait for the answer here
               (to prevent multiple thread-switches). */
            msg.function = do_recv;
            msg.msg.conn = conn;

            if (buf != NULL) {
                msg.msg.msg.r.len = ((struct pbuf *)buf)->tot_len;
            } else {
                msg.msg.msg.r.len = 1;
            }

            /* don't care for the return value of do_recv */
            TCPIP_APIMSG(&msg);
        }

        /* If we are closed, we indicate that we no longer wish to use the socket */
        if (buf == NULL) {
            API_EVENT(conn, NETCONN_EVT_RCVMINUS, 0);
            /* Avoid to lose any previous error code */
            NETCONN_SET_SAFE_ERR(conn, ERR_CLSD);
            return ERR_CLSD;
        }

        len = ((struct pbuf *)buf)->tot_len;
    }

#endif /* LWIP_TCP */
#if LWIP_TCP && (LWIP_UDP || LWIP_RAW)
    else
#endif /* LWIP_TCP && (LWIP_UDP || LWIP_RAW) */
#if (LWIP_UDP || LWIP_RAW)
    {
        LWIP_ASSERT("buf != NULL", buf != NULL);
        len = netbuf_len((struct netbuf *)buf);
    }

#endif /* (LWIP_UDP || LWIP_RAW) */

#if LWIP_SO_RCVBUF
    SYS_ARCH_DEC(conn->recv_avail, len);
#endif /* LWIP_SO_RCVBUF */
    /* Register event with callback */
    API_EVENT(conn, NETCONN_EVT_RCVMINUS, len);

    LWIP_DEBUGF(API_LIB_DEBUG, ("netconn_recv_data: received %p, len=%" U16_F "\n", buf, len));

    *new_buf = buf;
    /* don't set conn->last_err: it's only ERR_OK, anyway */
    return ERR_OK;
}

/**
 * @brief 从 TCP netconn 接收数据并以 pbuf 形式返回
 *
 * @param[in] conn 必须是 TCP 类型的 netconn
 * @param[out] new_buf 用于返回收到的 pbuf
 *
 * @return 与 netconn_recv_data() 相同；conn 为空或类型不是 TCP 时返回 ERR_ARG
 */
err_t netconn_recv_tcp_pbuf(struct netconn *conn, struct pbuf **new_buf)
{
    LWIP_ERROR("netconn_recv: invalid conn", (conn != NULL) && netconn_type(conn) == NETCONN_TCP, return ERR_ARG;);

    return netconn_recv_data(conn, (void **)new_buf);
}

/**
 * @brief 从 netconn 接收数据并以 netbuf 形式返回
 *
 * @details TCP 类型会额外分配一个 netbuf 包裹收到的 pbuf，并清空其中的
 *          地址与端口字段；UDP/RAW 类型直接返回底层 netbuf。
 *
 * @param[in] conn 待接收数据的 netconn
 * @param[out] new_buf 用于返回收到的 netbuf
 *
 * @return ERR_OK 表示收到数据，ERR_MEM 表示 netbuf 分配失败，
 *         ERR_CONN/ERR_ARG 表示连接或入参非法，其余同 netconn_recv_data()
 *
 * @note 当使能 TCP 但 UDP 与 RAW 均被关闭时，TCP 分支之后的 else 分支被
 *       条件编译剔除，函数存在无返回值的路径，属代码现状，本批仅登记不改。
 */
err_t netconn_recv(struct netconn *conn, struct netbuf **new_buf)
{
#if LWIP_TCP
    struct netbuf *buf = NULL;
    err_t          err;
#endif /* LWIP_TCP */

    LWIP_ERROR("netconn_recv: invalid pointer", (new_buf != NULL), return ERR_ARG;);
    *new_buf = NULL;
    LWIP_ERROR("netconn_recv: invalid conn", (conn != NULL), return ERR_ARG;);
    LWIP_ERROR("netconn_accept: invalid recvmbox", sys_mbox_valid(&conn->recvmbox), return ERR_CONN;);

#if LWIP_TCP
#if (LWIP_UDP || LWIP_RAW)

    if (conn->type == NETCONN_TCP)
#endif /* (LWIP_UDP || LWIP_RAW) */
    {
        struct pbuf *p = NULL;
        /* This is not a listening netconn, since recvmbox is set */

        buf            = (struct netbuf *)memp_malloc(MEMP_NETBUF);

        if (buf == NULL) {
            NETCONN_SET_SAFE_ERR(conn, ERR_MEM);
            return ERR_MEM;
        }

        err = netconn_recv_data(conn, (void **)&p);

        if (err != ERR_OK) {
            memp_free(MEMP_NETBUF, buf);
            return err;
        }

        LWIP_ASSERT("p != NULL", p != NULL);

        buf->p    = p;
        buf->ptr  = p;
        buf->port = 0;
        ip_addr_set_any(&buf->addr);
        *new_buf = buf;
        /* don't set conn->last_err: it's only ERR_OK, anyway */
        return ERR_OK;
    }

#endif /* LWIP_TCP */
#if LWIP_TCP && (LWIP_UDP || LWIP_RAW)
    else
#endif /* LWIP_TCP && (LWIP_UDP || LWIP_RAW) */
    {
#if (LWIP_UDP || LWIP_RAW)
        return netconn_recv_data(conn, (void **)new_buf);
#endif /* (LWIP_UDP || LWIP_RAW) */
    }
}

/**
 * @brief 告知协议栈应用已消费指定长度的数据
 *
 * @details 仅对 TCP 类型且已设置 noautorecved 的 netconn 生效：通过 do_recv
 *          更新接收窗口，使协议栈可以继续接收新数据。
 *
 * @param[in] conn 目标 netconn
 * @param[in] length 已处理的字节数，必须与实际消费量一致
 *
 * @note 主要供 socket 层使用，误用会导致接收窗口计算失真。
 */
void netconn_recved(struct netconn *conn, u32_t length)
{
#if LWIP_TCP

    if ((conn != NULL) && (conn->type == NETCONN_TCP) && (netconn_get_noautorecved(conn))) {
        struct api_msg msg;
        /* Let the stack know that we have taken the data. */
        /* TODO: Speedup: Don't block and wait for the answer here
           (to prevent multiple thread-switches). */
        msg.function      = do_recv;
        msg.msg.conn      = conn;
        msg.msg.msg.r.len = length;
        /* don't care for the return value of do_recv */
        TCPIP_APIMSG(&msg);
    }

#else  /* LWIP_TCP */
    LWIP_UNUSED_ARG(conn);
    LWIP_UNUSED_ARG(length);
#endif /* LWIP_TCP */
}

/**
 * @brief 向指定远端地址和端口发送 netbuf 中的数据
 *
 * @details 把 addr/port 写入 buf 的地址字段后转调 netconn_send()，
 *          仅适用于 UDP 与 RAW 类型的 netconn。
 *
 * @param[in] conn 发送使用的 netconn
 * @param[in,out] buf 待发送的数据，其地址与端口字段会被覆盖
 * @param[in] addr 远端 IP 地址
 * @param[in] port 远端端口
 *
 * @return ERR_OK 表示已发送，buf 为 NULL 时返回 ERR_VAL，
 *         其余为 netconn_send() 的返回值
 */
err_t netconn_sendto(struct netconn *conn, struct netbuf *buf, ip_addr_t *addr, u16_t port)
{
    if (buf != NULL) {
        ip_addr_set(&buf->addr, addr);
        buf->port = port;
        return netconn_send(conn, buf);
    }

    return ERR_VAL;
}

/**
 * @brief 在已连接的 UDP/RAW netconn 上发送数据
 *
 * @details 通过 do_send 在 tcpip 线程中调用对应 pcb 的发送函数；若 netbuf
 *          中地址为任意地址则使用已连接的对端，否则使用 netbuf 携带的地址。
 *
 * @param[in] conn 已连接的 UDP 或 RAW netconn
 * @param[in] buf 包含待发送数据的 netbuf
 *
 * @return ERR_OK 表示已发送，其余为底层发送函数的错误码，
 *         ERR_ARG 表示 conn 为 NULL
 *
 * @note 调试输出会直接解引用 buf->p，传入 NULL 的 buf 会触发空指针访问，
 *       属代码现状，本批仅登记不改。
 */
err_t netconn_send(struct netconn *conn, struct netbuf *buf)
{
    struct api_msg msg;
    err_t          err;

    LWIP_ERROR("netconn_send: invalid conn", (conn != NULL), return ERR_ARG;);

    LWIP_DEBUGF(API_LIB_DEBUG, ("netconn_send: sending %" U16_F " bytes\n", buf->p->tot_len));
    msg.function  = do_send;
    msg.msg.conn  = conn;
    msg.msg.msg.b = buf;
    err           = TCPIP_APIMSG(&msg);

    NETCONN_SET_SAFE_ERR(conn, err);
    return err;
}

/**
 * @brief 在 TCP netconn 上发送数据，可选择返回实际写入的字节数
 *
 * @details 通过 do_write 在 tcpip 线程中写入数据。非阻塞模式（netconn 设置
 *          了非阻塞或 apiflags 含 NETCONN_DONTBLOCK）下必须提供
 *          bytes_written，以便返回部分写入的结果。
 *
 * @param[in] conn TCP 类型的 netconn
 * @param[in] dataptr 待发送数据缓冲区
 * @param[in] size 待发送字节数，为 0 时直接返回 ERR_OK
 * @param[in] apiflags 标志组合：NETCONN_COPY、NETCONN_MORE、NETCONN_DONTBLOCK
 * @param[out] bytes_written 用于返回实际写入的字节数，可为 NULL
 *
 * @return ERR_OK 表示发送成功，ERR_VAL 表示类型错误或非阻塞模式缺少
 *         bytes_written，其余为底层写入错误码
 */
err_t netconn_write_partly(struct netconn *conn, const void *dataptr, size_t size, u8_t apiflags, size_t *bytes_written)
{
    struct api_msg msg;
    err_t          err;
    u8_t           dontblock;

    LWIP_ERROR("netconn_write: invalid conn", (conn != NULL), return ERR_ARG;);
    LWIP_ERROR("netconn_write: invalid conn->type", (conn->type == NETCONN_TCP), return ERR_VAL;);

    if (size == 0) {
        return ERR_OK;
    }

    dontblock = netconn_is_nonblocking(conn) || (apiflags & NETCONN_DONTBLOCK);

    if (dontblock && !bytes_written) {
        /* This implies netconn_write() cannot be used for non-blocking send, since
           it has no way to return the number of bytes written. */
        return ERR_VAL;
    }

    /* non-blocking write sends as much  */
    msg.function           = do_write;
    msg.msg.conn           = conn;
    msg.msg.msg.w.dataptr  = dataptr;
    msg.msg.msg.w.apiflags = apiflags;
    msg.msg.msg.w.len      = size;
#if LWIP_SO_SNDTIMEO

    if (conn->send_timeout != 0) {
        /* get the time we started, which is later compared to
            sys_now() + conn->send_timeout */
        msg.msg.msg.w.time_started = sys_now();
    } else {
        msg.msg.msg.w.time_started = 0;
    }

#endif /* LWIP_SO_SNDTIMEO */

    /* For locking the core: this _can_ be delayed on low memory/low send buffer,
       but if it is, this is done inside api_msg.c:do_write(), so we can use the
       non-blocking version here. */
    err = TCPIP_APIMSG(&msg);

    if ((err == ERR_OK) && (bytes_written != NULL)) {
        if (dontblock
#if LWIP_SO_SNDTIMEO
            || (conn->send_timeout != 0)
#endif /* LWIP_SO_SNDTIMEO */
        ) {
            /* nonblocking write: maybe the data has been sent partly */
            *bytes_written = msg.msg.msg.w.len;
        } else {
            /* blocking call succeeded: all data has been sent if it */
            *bytes_written = size;
        }
    }

    NETCONN_SET_SAFE_ERR(conn, err);
    return err;
}

/**
 * @brief 关闭或半关闭 TCP netconn 的公共实现
 *
 * @details 通过 do_close 在 tcpip 线程中关闭/关闭指定方向；由于
 *          do_close 在核心锁模式下有自己的加锁逻辑，这里直接调用
 *          tcpip_apimsg 而不使用 TCPIP_APIMSG 封装。
 *
 * @param[in] conn 待关闭的 TCP netconn
 * @param[in] how 关闭方式，NETCONN_SHUT_RD/WR 的组合或 NETCONN_SHUT_RDWR
 *
 * @return ERR_OK 表示关闭成功，ERR_ARG 表示 conn 为 NULL，
 *         其余为底层关闭函数的错误码
 */
static err_t netconn_close_shutdown(struct netconn *conn, u8_t how)
{
    struct api_msg msg;
    err_t          err;

    LWIP_ERROR("netconn_close: invalid conn", (conn != NULL), return ERR_ARG;);

    msg.function        = do_close;
    msg.msg.conn        = conn;
    /* shutting down both ends is the same as closing */
    msg.msg.msg.sd.shut = how;
    /* because of the LWIP_TCPIP_CORE_LOCKING implementation of do_close,
       don't use TCPIP_APIMSG here */
    err                 = tcpip_apimsg(&msg);

    NETCONN_SET_SAFE_ERR(conn, err);
    return err;
}

/**
 * @brief 完全关闭 TCP netconn（不释放 netconn 结构）
 *
 * @param[in] conn 待关闭的 TCP netconn
 *
 * @return ERR_OK 表示关闭成功，其余为底层关闭错误码
 */
err_t netconn_close(struct netconn *conn)
{
    /* shutting down both ends is the same as closing */
    return netconn_close_shutdown(conn, NETCONN_SHUT_RDWR);
}

/**
 * @brief 按方向关闭 TCP netconn 的接收和/或发送通道
 *
 * @details 把两个布尔标志转换为 NETCONN_SHUT_RD/WR 位组合后交给
 *          netconn_close_shutdown() 处理。
 *
 * @param[in] conn 待关闭的 TCP netconn
 * @param[in] shut_rx 非零表示关闭接收方向
 * @param[in] shut_tx 非零表示关闭发送方向
 *
 * @return ERR_OK 表示操作成功，其余为底层关闭错误码
 *
 * @note 两个标志均为 0 时不会关闭任何方向，仅原样返回底层结果。
 */
err_t netconn_shutdown(struct netconn *conn, u8_t shut_rx, u8_t shut_tx)
{
    return netconn_close_shutdown(conn, (shut_rx ? NETCONN_SHUT_RD : 0) | (shut_tx ? NETCONN_SHUT_WR : 0));
}

#if LWIP_IGMP
/**
 * @brief 让 UDP netconn 加入或离开指定组播组
 *
 * @details 通过 do_join_leave_group 在 tcpip 线程中调用 igmp_joingroup()
 *          或 igmp_leavegroup()。
 *
 * @param[in] conn UDP 类型的 netconn
 * @param[in] multiaddr 组播组地址
 * @param[in] netif_addr 发送 IGMP 报文的网卡地址
 * @param[in] join_or_leave 选择加入（NETCONN_JOIN）或离开（NETCONN_LEAVE）
 *
 * @return ERR_OK 表示操作成功，其余为 IGMP 接口的错误码，
 *         ERR_ARG 表示 conn 为 NULL
 */
err_t netconn_join_leave_group(struct netconn *conn, ip_addr_t *multiaddr, ip_addr_t *netif_addr, enum netconn_igmp join_or_leave)
{
    struct api_msg msg;
    err_t          err;

    LWIP_ERROR("netconn_join_leave_group: invalid conn", (conn != NULL), return ERR_ARG;);

    msg.function                 = do_join_leave_group;
    msg.msg.conn                 = conn;
    msg.msg.msg.jl.multiaddr     = multiaddr;
    msg.msg.msg.jl.netif_addr    = netif_addr;
    msg.msg.msg.jl.join_or_leave = join_or_leave;
    err                          = TCPIP_APIMSG(&msg);

    NETCONN_SET_SAFE_ERR(conn, err);
    return err;
}
#endif /* LWIP_IGMP */

#if LWIP_DNS
/**
 * @brief 执行一次 DNS 查询，只返回一个 IP 地址
 *
 * @details 创建信号量后通过 tcpip_callback 在 tcpip 线程中调用
 *          do_gethostbyname，并阻塞等待 DNS 结果回调唤醒。
 *
 * @param[in] name 待解析的主机名字符串
 * @param[out] addr 用于保存解析得到的 IP 地址
 *
 * @return ERR_OK 表示解析成功；ERR_MEM 表示信号量或回调资源不足；
 *         ERR_ARG 表示 DNS 未初始化或主机名非法；ERR_VAL 表示 DNS 服务器
 *         返回了无效响应或解析超时
 */
err_t netconn_gethostbyname(const char *name, ip_addr_t *addr)
{
    struct dns_api_msg msg;
    err_t              err;
    sys_sem_t          sem;

    LWIP_ERROR("netconn_gethostbyname: invalid name", (name != NULL), return ERR_ARG;);
    LWIP_ERROR("netconn_gethostbyname: invalid addr", (addr != NULL), return ERR_ARG;);

    err = sys_sem_new(&sem, 0);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (err != ERR_OK) {
        return err;
    }

    msg.name = name;
    msg.addr = addr;
    msg.err  = &err;
    msg.sem  = &sem;

    tcpip_callback(do_gethostbyname, &msg);
    sys_sem_wait(&sem);
    sys_sem_free(&sem);

    return err;
}
#endif /* LWIP_DNS*/

#endif /* LWIP_NETCONN */
