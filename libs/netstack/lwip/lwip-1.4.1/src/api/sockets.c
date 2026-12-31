/**
 * @file sockets.c
 * @brief BSD 风格 socket API：在 netconn 之上实现套接字语义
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
 * Improved by Marc Boucher <marc@mbsi.ca> and David Haas <dhaas@alum.rpi.edu>
 *
 */

#include "lwip/opt.h"

#if LWIP_SOCKET /* don't build if not configured for use in lwipopts.h */

#include "lwip/api.h"
#include "lwip/igmp.h"
#include "lwip/inet.h"
#include "lwip/pbuf.h"
#include "lwip/raw.h"
#include "lwip/sockets.h"
#include "lwip/sys.h"
#include "lwip/tcp.h"
#include "lwip/tcpip.h"
#include "lwip/udp.h"
#if LWIP_CHECKSUM_ON_COPY
#include "lwip/inet_chksum.h"
#endif

#include <libs/stringlib.h>

#define NUM_SOCKETS MEMP_NUM_NETCONN

/** Contains all internal pointers and states used for a socket */
struct lwip_sock {
    /** sockets currently are built on netconns, each socket has one netconn */
    struct netconn *conn;
    /** data that was left from the previous read */
    void           *lastdata;
    /** offset in the data that was left from the previous read */
    u16_t           lastoffset;
    /** number of times data was received, set by event_callback(),
        tested by the receive and select functions */
    s16_t           rcvevent;
    /** number of times data was ACKed (free send buffer), set by event_callback(),
        tested by select */
    u16_t           sendevent;
    /** error happened for this socket, set by event_callback(), tested by select */
    u16_t           errevent;
    /** last error that occurred on this socket */
    int             err;
    /** counter of how many threads are waiting for this socket using select */
    int             select_waiting;
};

/** Description for a task waiting in select */
struct lwip_select_cb {
    /** Pointer to the next waiting task */
    struct lwip_select_cb *next;
    /** Pointer to the previous waiting task */
    struct lwip_select_cb *prev;
    /** readset passed to select */
    fd_set                *readset;
    /** writeset passed to select */
    fd_set                *writeset;
    /** unimplemented: exceptset passed to select */
    fd_set                *exceptset;
    /** don't signal the same semaphore twice: set to 1 when signalled */
    int                    sem_signalled;
    /** semaphore to wake up a task waiting for select */
    sys_sem_t              sem;
};

/** This struct is used to pass data to the set/getsockopt_internal
 * functions running in tcpip_thread context (only a void* is allowed) */
struct lwip_setgetsockopt_data {
    /** socket struct for which to change options */
    struct lwip_sock *sock;
#ifdef LWIP_DEBUG
    /** socket index for which to change options */
    int s;
#endif /* LWIP_DEBUG */
    /** level of the option to process */
    int        level;
    /** name of the option to process */
    int        optname;
    /** set: value to set the option to
     * get: value of the option is stored here */
    void      *optval;
    /** size of *optval */
    socklen_t *optlen;
    /** if an error occures, it is temporarily stored here */
    err_t      err;
};

/** The global array of available sockets */
static struct lwip_sock       sockets[NUM_SOCKETS];
/** The global list of tasks waiting for select */
static struct lwip_select_cb *select_cb_list;
/** This counter is increased from lwip_select when the list is chagned
    and checked in event_callback to see if it has changed. */
static volatile int           select_cb_ctr;

/** Table to quickly map an lwIP error (err_t) to a socket error
 * by using -err as an index */
static const int err_to_errno_table[] = {
    0,            /* ERR_OK          0      No error, everything OK. */
    ENOMEM,       /* ERR_MEM        -1      Out of memory error.     */
    ENOBUFS,      /* ERR_BUF        -2      Buffer error.            */
    EWOULDBLOCK,  /* ERR_TIMEOUT    -3      Timeout                  */
    EHOSTUNREACH, /* ERR_RTE        -4      Routing problem.         */
    EINPROGRESS,  /* ERR_INPROGRESS -5      Operation in progress    */
    EINVAL,       /* ERR_VAL        -6      Illegal value.           */
    EWOULDBLOCK,  /* ERR_WOULDBLOCK -7      Operation would block.   */
    EADDRINUSE,   /* ERR_USE        -8      Address in use.          */
    EALREADY,     /* ERR_ISCONN     -9      Already connected.       */
    ECONNABORTED, /* ERR_ABRT       -10     Connection aborted.      */
    ECONNRESET,   /* ERR_RST        -11     Connection reset.        */
    ENOTCONN,     /* ERR_CLSD       -12     Connection closed.       */
    ENOTCONN,     /* ERR_CONN       -13     Not connected.           */
    EIO,          /* ERR_ARG        -14     Illegal argument.        */
    -1,           /* ERR_IF         -15     Low-level netif error    */
};

#define ERR_TO_ERRNO_TABLE_SIZE (sizeof(err_to_errno_table) / sizeof(err_to_errno_table[0]))

#define err_to_errno(err)       ((unsigned)(-(err)) < ERR_TO_ERRNO_TABLE_SIZE ? err_to_errno_table[-(err)] : EIO)

#ifdef ERRNO
#ifndef set_errno
#define set_errno(err) errno = (err)
#endif
#else  /* ERRNO */
#define set_errno(err)
#endif /* ERRNO */

#define sock_set_errno(sk, e)                                                                                                                        \
    do {                                                                                                                                             \
        sk->err = (e);                                                                                                                               \
        set_errno(sk->err);                                                                                                                          \
    } while (0)

/* Forward delcaration of some functions */
static void event_callback(struct netconn *conn, enum netconn_evt evt, u16_t len);
static void lwip_getsockopt_internal(void *arg);
static void lwip_setsockopt_internal(void *arg);

/**
 * @brief 初始化 socket 模块
 *
 * @details 当前为空实现：socket 表为静态数组，无需额外的初始化动作，
 *          保留该函数仅为兼容 lwIP 的模块初始化接口。
 */
void lwip_socket_init(void) {}

/**
 * @brief 把外部 socket 索引转换为内部 lwip_sock 结构
 *
 * @details 索引越界或对应槽位尚未绑定 netconn 时设置 errno 为 EBADF，
 *          并返回 NULL。
 *
 * @param[in] s 外部 socket 索引
 *
 * @return 对应的 lwip_sock 指针，索引非法或槽位未激活时返回 NULL
 */
static struct lwip_sock *get_socket(int s)
{
    struct lwip_sock *sock;

    if ((s < 0) || (s >= NUM_SOCKETS)) {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("get_socket(%d): invalid\n", s));
        set_errno(EBADF);
        return NULL;
    }

    sock = &sockets[s];

    if (!sock->conn) {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("get_socket(%d): not active\n", s));
        set_errno(EBADF);
        return NULL;
    }

    return sock;
}

/**
 * @brief 与 get_socket() 相同，但不会修改 errno
 *
 * @param[in] s 外部 socket 索引
 *
 * @return 对应的 lwip_sock 指针，索引非法或槽位未激活时返回 NULL
 */
static struct lwip_sock *tryget_socket(int s)
{
    if ((s < 0) || (s >= NUM_SOCKETS)) {
        return NULL;
    }

    if (!sockets[s].conn) {
        return NULL;
    }

    return &sockets[s];
}

/**
 * @brief 为 netconn 分配一个空闲的 socket 槽位
 *
 * @details 在中断保护下遍历全局 socket 数组，找到空槽后绑定 netconn 并复位
 *          残留数据、接收/错误事件与等待计数；sendevent 初值取决于类型：
 *          非 TCP 直接可写，TCP 仅由 accept() 产生的连接才置为可写。
 *
 * @param[in] newconn 待绑定的 netconn
 * @param[in] accepted 非零表示该 socket 由 accept() 创建
 *
 * @return 新 socket 的索引，没有空闲槽位时返回 -1
 */
static int alloc_socket(struct netconn *newconn, int accepted)
{
    int i;
    SYS_ARCH_DECL_PROTECT(lev);

    /* allocate a new socket identifier */
    for (i = 0; i < NUM_SOCKETS; ++i) {
        /* Protect socket array */
        SYS_ARCH_PROTECT(lev);

        if (!sockets[i].conn) {
            sockets[i].conn = newconn;
            /* The socket is not yet known to anyone, so no need to protect
               after having marked it as used. */
            SYS_ARCH_UNPROTECT(lev);
            sockets[i].lastdata       = NULL;
            sockets[i].lastoffset     = 0;
            sockets[i].rcvevent       = 0;
            /* TCP sendbuf is empty, but the socket is not yet writable until connected
             * (unless it has been created by accept()). */
            sockets[i].sendevent      = (newconn->type == NETCONN_TCP ? (accepted != 0) : 1);
            sockets[i].errevent       = 0;
            sockets[i].err            = 0;
            sockets[i].select_waiting = 0;
            return i;
        }

        SYS_ARCH_UNPROTECT(lev);
    }

    return -1;
}

/**
 * @brief 释放 socket 槽位并回收残留数据
 *
 * @details 先取出 lastdata 并清空相关字段，再在中断保护下把 conn 置 NULL，
 *          最后按类型用 pbuf_free() 或 netbuf_delete() 释放残留数据。
 *
 * @param[in,out] sock 待释放的 socket
 * @param[in] is_tcp 非零表示 TCP socket，残留数据是 pbuf
 *
 * @note conn 置 NULL 后槽位可能被其他任务立即复用，函数内不得再引用 sock。
 */
static void free_socket(struct lwip_sock *sock, int is_tcp)
{
    void *lastdata;
    SYS_ARCH_DECL_PROTECT(lev);

    lastdata         = sock->lastdata;
    sock->lastdata   = NULL;
    sock->lastoffset = 0;
    sock->err        = 0;

    /* Protect socket array */
    SYS_ARCH_PROTECT(lev);
    sock->conn = NULL;
    SYS_ARCH_UNPROTECT(lev);
    /* don't use 'sock' after this line, as another task might have allocated it */

    if (lastdata != NULL) {
        if (is_tcp) {
            pbuf_free((struct pbuf *)lastdata);
        } else {
            netbuf_delete((struct netbuf *)lastdata);
        }
    }
}

/**
 * @brief 从监听 socket 上接受一个新连接
 *
 * @details 非阻塞且当前无待处理连接时返回 EWOULDBLOCK；接受成功后禁止新
 *          连接的自动窗口更新，并在 addr 非空时把对端地址转换为
 *          sockaddr_in 按 *addrlen 截断拷贝。
 *
 * @param[in] s 监听 socket 索引
 * @param[out] addr 用于返回对端地址，可为 NULL
 * @param[in,out] addrlen 入参为 addr 的容量，返回实际写入的长度
 *
 * @return 成功返回新 socket 索引；失败返回 -1；若 socket 不是 TCP 类型，
 *         失败时返回正数 EOPNOTSUPP
 *
 * @note 非 TCP 失败路径返回正 errno 而不是 -1，与其余错误路径不一致，
 *       属代码现状，本批仅登记不改。
 */

int lwip_accept(int s, struct sockaddr *addr, socklen_t *addrlen)
{
    struct lwip_sock  *sock, *nsock;
    struct netconn    *newconn;
    ip_addr_t          naddr;
    u16_t              port;
    int                newsock;
    struct sockaddr_in sin;
    err_t              err;
    SYS_ARCH_DECL_PROTECT(lev);

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_accept(%d)...\n", s));
    sock = get_socket(s);

    if (!sock) {
        return -1;
    }

    if (netconn_is_nonblocking(sock->conn) && (sock->rcvevent <= 0)) {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_accept(%d): returning EWOULDBLOCK\n", s));
        sock_set_errno(sock, EWOULDBLOCK);
        return -1;
    }

    /* wait for a new connection */
    err = netconn_accept(sock->conn, &newconn);

    if (err != ERR_OK) {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_accept(%d): netconn_acept failed, err=%d\n", s, err));

        if (netconn_type(sock->conn) != NETCONN_TCP) {
            sock_set_errno(sock, EOPNOTSUPP);
            return EOPNOTSUPP;
        }

        sock_set_errno(sock, err_to_errno(err));
        return -1;
    }

    LWIP_ASSERT("newconn != NULL", newconn != NULL);
    /* Prevent automatic window updates, we do this on our own! */
    netconn_set_noautorecved(newconn, 1);

    /* get the IP address and port of the remote host */
    err = netconn_peer(newconn, &naddr, &port);

    if (err != ERR_OK) {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_accept(%d): netconn_peer failed, err=%d\n", s, err));
        netconn_delete(newconn);
        sock_set_errno(sock, err_to_errno(err));
        return -1;
    }

    /* Note that POSIX only requires us to check addr is non-NULL. addrlen must
     * not be NULL if addr is valid.
     */
    if (NULL != addr) {
        LWIP_ASSERT("addr valid but addrlen NULL", addrlen != NULL);
        memset(&sin, 0, sizeof(sin));
        sin.sin_len    = sizeof(sin);
        sin.sin_family = AF_INET;
        sin.sin_port   = htons(port);
        inet_addr_from_ipaddr(&sin.sin_addr, &naddr);

        if (*addrlen > sizeof(sin)) {
            *addrlen = sizeof(sin);
        }

        MEMCPY(addr, &sin, *addrlen);
    }

    newsock = alloc_socket(newconn, 1);

    if (newsock == -1) {
        netconn_delete(newconn);
        sock_set_errno(sock, ENFILE);
        return -1;
    }

    LWIP_ASSERT("invalid socket index", (newsock >= 0) && (newsock < NUM_SOCKETS));
    LWIP_ASSERT("newconn->callback == event_callback", newconn->callback == event_callback);
    nsock = &sockets[newsock];

    /* See event_callback: If data comes in right away after an accept, even
     * though the server task might not have created a new socket yet.
     * In that case, newconn->socket is counted down (newconn->socket--),
     * so nsock->rcvevent is >= 1 here!
     */
    SYS_ARCH_PROTECT(lev);
    nsock->rcvevent += (s16_t)(-1 - newconn->socket);
    newconn->socket = newsock;
    SYS_ARCH_UNPROTECT(lev);

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_accept(%d) returning new sock=%d addr=", s, newsock));
    ip_addr_debug_print(SOCKETS_DEBUG, &naddr);
    LWIP_DEBUGF(SOCKETS_DEBUG, (" port=%" U16_F "\n", port));

    sock_set_errno(sock, 0);
    return newsock;
}

/**
 * @brief 把 socket 绑定到本地 IP 地址与端口
 *
 * @details 校验地址长度等于 sockaddr_in、地址族为 AF_INET 且地址按 4 字节
 *          对齐，然后把地址与端口转换为 lwIP 表示并调用 netconn_bind()。
 *
 * @param[in] s socket 索引
 * @param[in] name 本地地址
 * @param[in] namelen 地址长度
 *
 * @return 成功返回 0，失败返回 -1（错误码经 errno 返回）
 */

int lwip_bind(int s, const struct sockaddr *name, socklen_t namelen)
{
    struct lwip_sock         *sock;
    ip_addr_t                 local_addr;
    u16_t                     local_port;
    err_t                     err;
    const struct sockaddr_in *name_in;

    sock = get_socket(s);

    if (!sock) {
        return -1;
    }

    /* check size, familiy and alignment of 'name' */
    LWIP_ERROR("lwip_bind: invalid address",
               ((namelen == sizeof(struct sockaddr_in)) && ((name->sa_family) == AF_INET) && ((((mem_ptr_t)name) % 4) == 0)),
               sock_set_errno(sock, err_to_errno(ERR_ARG));
               return -1;);
    name_in = (const struct sockaddr_in *)(void *)name;

    inet_addr_to_ipaddr(&local_addr, &name_in->sin_addr);
    local_port = name_in->sin_port;

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_bind(%d, addr=", s));
    ip_addr_debug_print(SOCKETS_DEBUG, &local_addr);
    LWIP_DEBUGF(SOCKETS_DEBUG, (" port=%" U16_F ")\n", ntohs(local_port)));

    err = netconn_bind(sock->conn, &local_addr, ntohs(local_port));

    if (err != ERR_OK) {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_bind(%d) failed, err=%d\n", s, err));
        sock_set_errno(sock, err_to_errno(err));
        return -1;
    }

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_bind(%d) succeeded\n", s));
    sock_set_errno(sock, 0);
    return 0;
}

/**
 * @brief 关闭 socket 并释放其 netconn 与槽位
 *
 * @details 按 netconn 类型确定残留数据是 pbuf 还是 netbuf，删除 netconn 后
 *          释放 socket 槽位。TCP 的 pcb 可能仍处于等待关闭状态。
 *
 * @param[in] s socket 索引
 *
 * @return 成功返回 0，索引非法时返回 -1
 */

int lwip_close(int s)
{
    struct lwip_sock *sock;
    int               is_tcp = 0;

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_close(%d)\n", s));

    sock = get_socket(s);

    if (!sock) {
        return -1;
    }

    if (sock->conn != NULL) {
        is_tcp = netconn_type(sock->conn) == NETCONN_TCP;
    } else {
        LWIP_ASSERT("sock->lastdata == NULL", sock->lastdata == NULL);
    }

    netconn_delete(sock->conn);

    free_socket(sock, is_tcp);
    set_errno(0);
    return 0;
}

/**
 * @brief 把 socket 连接到远端地址与端口
 *
 * @details 地址族为 AF_UNSPEC 时执行断开（仅对 UDP 有意义），否则校验地址
 *          格式后调用 netconn_connect()。非阻塞连接可能返回 EINPROGRESS。
 *
 * @param[in] s socket 索引
 * @param[in] name 远端地址，AF_UNSPEC 表示断开
 * @param[in] namelen 地址长度
 *
 * @return 成功返回 0，失败返回 -1（错误码经 errno 返回）
 */

int lwip_connect(int s, const struct sockaddr *name, socklen_t namelen)
{
    struct lwip_sock         *sock;
    err_t                     err;
    const struct sockaddr_in *name_in;

    sock = get_socket(s);

    if (!sock) {
        return -1;
    }

    /* check size, familiy and alignment of 'name' */
    LWIP_ERROR("lwip_connect: invalid address",
               ((namelen == sizeof(struct sockaddr_in)) && ((name->sa_family) == AF_INET) && ((((mem_ptr_t)name) % 4) == 0)),
               sock_set_errno(sock, err_to_errno(ERR_ARG));
               return -1;);
    name_in = (const struct sockaddr_in *)(void *)name;

    if (name_in->sin_family == AF_UNSPEC) {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_connect(%d, AF_UNSPEC)\n", s));
        err = netconn_disconnect(sock->conn);
    } else {
        ip_addr_t remote_addr;
        u16_t     remote_port;

        inet_addr_to_ipaddr(&remote_addr, &name_in->sin_addr);
        remote_port = name_in->sin_port;

        LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_connect(%d, addr=", s));
        ip_addr_debug_print(SOCKETS_DEBUG, &remote_addr);
        LWIP_DEBUGF(SOCKETS_DEBUG, (" port=%" U16_F ")\n", ntohs(remote_port)));

        err = netconn_connect(sock->conn, &remote_addr, ntohs(remote_port));
    }

    if (err != ERR_OK) {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_connect(%d) failed, err=%d\n", s, err));
        sock_set_errno(sock, err_to_errno(err));
        return -1;
    }

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_connect(%d) succeeded\n", s));
    sock_set_errno(sock, 0);
    return 0;
}

/**
 * @brief 把 socket 置为监听状态
 *
 * @details backlog 先被限制到 0..255 的范围，再交给
 *          netconn_listen_with_backlog()。
 *
 * @param[in] s socket 索引
 * @param[in] backlog 监听队列长度，仅在 TCP_LISTEN_BACKLOG=1 时生效
 *
 * @return 成功返回 0，失败返回 -1；非 TCP socket 失败时返回正数
 *         EOPNOTSUPP
 *
 * @note 非 TCP 失败路径返回正 errno 而不是 -1，属代码现状，
 *       本批仅登记不改。
 */
int lwip_listen(int s, int backlog)
{
    struct lwip_sock *sock;
    err_t             err;

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_listen(%d, backlog=%d)\n", s, backlog));

    sock = get_socket(s);

    if (!sock) {
        return -1;
    }

    /* limit the "backlog" parameter to fit in an u8_t */
    backlog = LWIP_MIN(LWIP_MAX(backlog, 0), 0xff);

    err     = netconn_listen_with_backlog(sock->conn, (u8_t)backlog);

    if (err != ERR_OK) {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_listen(%d) failed, err=%d\n", s, err));

        if (netconn_type(sock->conn) != NETCONN_TCP) {
            sock_set_errno(sock, EOPNOTSUPP);
            return EOPNOTSUPP;
        }

        sock_set_errno(sock, err_to_errno(err));
        return -1;
    }

    sock_set_errno(sock, 0);
    return 0;
}

/**
 * @brief 从 socket 接收数据，可选返回发送方地址
 *
 * @details 优先消费上次未读完的残留数据；TCP 会循环接收直到填满用户缓冲、
 *          遇到 PSH 标志、没有更多接收事件或设置了 MSG_PEEK。MSG_DONTWAIT
 *          或非阻塞且无数据时返回 EWOULDBLOCK；已收到部分数据则先返回该
 *          部分。每消费一段数据都会调用 netconn_recved() 更新接收窗口。
 *
 * @param[in] s socket 索引
 * @param[out] mem 接收缓冲区
 * @param[in] len 接收缓冲区长度
 * @param[in] flags MSG_DONTWAIT、MSG_PEEK 等标志
 * @param[out] from 用于返回发送方地址，可为 NULL
 * @param[in,out] fromlen 入参为 from 容量，返回实际写入长度
 *
 * @return 实际接收的字节数，0 表示对端已关闭，-1 表示出错
 */

int lwip_recvfrom(int s, void *mem, size_t len, int flags, struct sockaddr *from, socklen_t *fromlen)
{
    struct lwip_sock *sock;
    void             *buf = NULL;
    struct pbuf      *p;
    u16_t             buflen, copylen;
    int               off = 0;
    ip_addr_t        *addr;
    u16_t             port;
    u8_t              done = 0;
    err_t             err;

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_recvfrom(%d, %p, %" SZT_F ", 0x%x, ..)\n", s, mem, len, flags));
    sock = get_socket(s);

    if (!sock) {
        return -1;
    }

    do {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_recvfrom: top while sock->lastdata=%p\n", sock->lastdata));

        /* Check if there is data left from the last recv operation. */
        if (sock->lastdata) {
            buf = sock->lastdata;
        } else {
            /* If this is non-blocking call, then check first */
            if (((flags & MSG_DONTWAIT) || netconn_is_nonblocking(sock->conn)) && (sock->rcvevent <= 0)) {
                if (off > 0) {
                    /* update receive window */
                    netconn_recved(sock->conn, (u32_t)off);
                    /* already received data, return that */
                    sock_set_errno(sock, 0);
                    return off;
                }

                LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_recvfrom(%d): returning EWOULDBLOCK\n", s));
                sock_set_errno(sock, EWOULDBLOCK);
                return -1;
            }

            /* No data was left from the previous operation, so we try to get
               some from the network. */
            if (netconn_type(sock->conn) == NETCONN_TCP) {
                err = netconn_recv_tcp_pbuf(sock->conn, (struct pbuf **)&buf);
            } else {
                err = netconn_recv(sock->conn, (struct netbuf **)&buf);
            }

            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_recvfrom: netconn_recv err=%d, netbuf=%p\n", err, buf));

            if (err != ERR_OK) {
                if (off > 0) {
                    /* update receive window */
                    netconn_recved(sock->conn, (u32_t)off);
                    /* already received data, return that */
                    sock_set_errno(sock, 0);
                    return off;
                }

                /* We should really do some error checking here. */
                LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_recvfrom(%d): buf == NULL, error is \"%s\"!\n", s, lwip_strerr(err)));
                sock_set_errno(sock, err_to_errno(err));

                if (err == ERR_CLSD) {
                    return 0;
                } else {
                    return -1;
                }
            }

            LWIP_ASSERT("buf != NULL", buf != NULL);
            sock->lastdata = buf;
        }

        if (netconn_type(sock->conn) == NETCONN_TCP) {
            p = (struct pbuf *)buf;
        } else {
            p = ((struct netbuf *)buf)->p;
        }

        buflen = p->tot_len;
        LWIP_DEBUGF(
            SOCKETS_DEBUG,
            ("lwip_recvfrom: buflen=%" U16_F " len=%" SZT_F " off=%d sock->lastoffset=%" U16_F "\n", buflen, len, off, sock->lastoffset));

        buflen -= sock->lastoffset;

        if (len > buflen) {
            copylen = buflen;
        } else {
            copylen = (u16_t)len;
        }

        /* copy the contents of the received buffer into
        the supplied memory pointer mem */
        pbuf_copy_partial(p, (u8_t *)mem + off, copylen, sock->lastoffset);

        off += copylen;

        if (netconn_type(sock->conn) == NETCONN_TCP) {
            LWIP_ASSERT("invalid copylen, len would underflow", len >= copylen);
            len -= copylen;

            if ((len <= 0) || (p->flags & PBUF_FLAG_PUSH) || (sock->rcvevent <= 0) || ((flags & MSG_PEEK) != 0)) {
                done = 1;
            }
        } else {
            done = 1;
        }

        /* Check to see from where the data was.*/
        if (done) {
            ip_addr_t fromaddr;

            if (from && fromlen) {
                struct sockaddr_in sin;

                if (netconn_type(sock->conn) == NETCONN_TCP) {
                    addr = &fromaddr;
                    netconn_getaddr(sock->conn, addr, &port, 0);
                } else {
                    addr = netbuf_fromaddr((struct netbuf *)buf);
                    port = netbuf_fromport((struct netbuf *)buf);
                }

                memset(&sin, 0, sizeof(sin));
                sin.sin_len    = sizeof(sin);
                sin.sin_family = AF_INET;
                sin.sin_port   = htons(port);
                inet_addr_from_ipaddr(&sin.sin_addr, addr);

                if (*fromlen > sizeof(sin)) {
                    *fromlen = sizeof(sin);
                }

                MEMCPY(from, &sin, *fromlen);

                LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_recvfrom(%d): addr=", s));
                ip_addr_debug_print(SOCKETS_DEBUG, addr);
                LWIP_DEBUGF(SOCKETS_DEBUG, (" port=%" U16_F " len=%d\n", port, off));
            } else {
#if SOCKETS_DEBUG

                if (netconn_type(sock->conn) == NETCONN_TCP) {
                    addr = &fromaddr;
                    netconn_getaddr(sock->conn, addr, &port, 0);
                } else {
                    addr = netbuf_fromaddr((struct netbuf *)buf);
                    port = netbuf_fromport((struct netbuf *)buf);
                }

                LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_recvfrom(%d): addr=", s));
                ip_addr_debug_print(SOCKETS_DEBUG, addr);
                LWIP_DEBUGF(SOCKETS_DEBUG, (" port=%" U16_F " len=%d\n", port, off));
#endif /*  SOCKETS_DEBUG */
            }
        }

        /* If we don't peek the incoming message... */
        if ((flags & MSG_PEEK) == 0) {
            /* If this is a TCP socket, check if there is data left in the
               buffer. If so, it should be saved in the sock structure for next
               time around. */
            if ((netconn_type(sock->conn) == NETCONN_TCP) && (buflen - copylen > 0)) {
                sock->lastdata = buf;
                sock->lastoffset += copylen;
                LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_recvfrom: lastdata now netbuf=%p\n", buf));
            } else {
                sock->lastdata   = NULL;
                sock->lastoffset = 0;
                LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_recvfrom: deleting netbuf=%p\n", buf));

                if (netconn_type(sock->conn) == NETCONN_TCP) {
                    pbuf_free((struct pbuf *)buf);
                } else {
                    netbuf_delete((struct netbuf *)buf);
                }
            }
        }
    } while (!done);

    if (off > 0) {
        /* update receive window */
        netconn_recved(sock->conn, (u32_t)off);
    }

    sock_set_errno(sock, 0);
    return off;
}

/**
 * @brief 从 socket 读取数据
 *
 * @details 等价于不带标志的 lwip_recvfrom()。
 *
 * @param[in] s socket 索引
 * @param[out] mem 接收缓冲区
 * @param[in] len 接收缓冲区长度
 *
 * @return 实际读取的字节数，0 表示对端已关闭，-1 表示出错
 */

int lwip_read(int s, void *mem, size_t len)
{
    return lwip_recvfrom(s, mem, len, 0, NULL, NULL);
}

/**
 * @brief 从 socket 接收数据，可指定标志
 *
 * @details 等价于不返回发送方地址的 lwip_recvfrom()。
 *
 * @param[in] s socket 索引
 * @param[out] mem 接收缓冲区
 * @param[in] len 接收缓冲区长度
 * @param[in] flags MSG_DONTWAIT、MSG_PEEK 等标志
 *
 * @return 实际接收的字节数，0 表示对端已关闭，-1 表示出错
 */

int lwip_recv(int s, void *mem, size_t len, int flags)
{
    return lwip_recvfrom(s, mem, len, flags, NULL, NULL);
}

/**
 * @brief 在 socket 上发送数据
 *
 * @details TCP socket 通过 netconn_write_partly() 发送，固定使用
 *          NETCONN_COPY 并按 MSG_MORE/MSG_DONTWAIT 映射额外标志；非 TCP
 *          socket 转调 lwip_sendto()，未编译 UDP/RAW 时返回错误。
 *
 * @param[in] s socket 索引
 * @param[in] data 待发送数据
 * @param[in] size 数据长度
 * @param[in] flags MSG_MORE、MSG_DONTWAIT 等标志
 *
 * @return 实际写入的字节数，失败返回 -1
 */

int lwip_send(int s, const void *data, size_t size, int flags)
{
    struct lwip_sock *sock;
    err_t             err;
    u8_t              write_flags;
    size_t            written;

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_send(%d, data=%p, size=%" SZT_F ", flags=0x%x)\n", s, data, size, flags));

    sock = get_socket(s);

    if (!sock) {
        return -1;
    }

    if (sock->conn->type != NETCONN_TCP) {
#if (LWIP_UDP || LWIP_RAW)
        return lwip_sendto(s, data, size, flags, NULL, 0);
#else  /* (LWIP_UDP || LWIP_RAW) */
        sock_set_errno(sock, err_to_errno(ERR_ARG));
        return -1;
#endif /* (LWIP_UDP || LWIP_RAW) */
    }

    write_flags = NETCONN_COPY | ((flags & MSG_MORE) ? NETCONN_MORE : 0) | ((flags & MSG_DONTWAIT) ? NETCONN_DONTBLOCK : 0);
    written     = 0;
    err         = netconn_write_partly(sock->conn, data, size, write_flags, &written);

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_send(%d) err=%d written=%" SZT_F "\n", s, err, written));
    sock_set_errno(sock, err_to_errno(err));
    return (err == ERR_OK ? (int)written : -1);
}

/**
 * @brief 向指定地址发送数据报
 *
 * @details TCP socket 直接转调 lwip_send()。UDP/RAW 在核心锁模式下现场
 *          构造 pbuf 并调用 raw_sendto()/udp_sendto()；非锁定模式下用栈上
 *          netbuf 引用或复制数据后经 netconn_send() 发送。to 为 NULL 时使用
 *          已连接的对端地址。
 *
 * @param[in] s socket 索引
 * @param[in] data 待发送数据
 * @param[in] size 数据长度
 * @param[in] flags 发送标志，仅 TCP 分支使用
 * @param[in] to 目的地址，可为 NULL
 * @param[in] tolen 目的地址长度
 *
 * @return 实际发送的字节数，失败返回 -1
 *
 * @note size 仅通过断言限制在 0xffff 以内，关闭断言时超长数据会被静默
 *       截断，属代码现状，本批仅登记不改。
 */

int lwip_sendto(int s, const void *data, size_t size, int flags, const struct sockaddr *to, socklen_t tolen)
{
    struct lwip_sock         *sock;
    err_t                     err;
    u16_t                     short_size;
    const struct sockaddr_in *to_in;
    u16_t                     remote_port;
#if !LWIP_TCPIP_CORE_LOCKING
    struct netbuf buf;
#endif

    sock = get_socket(s);

    if (!sock) {
        return -1;
    }

    if (sock->conn->type == NETCONN_TCP) {
#if LWIP_TCP
        return lwip_send(s, data, size, flags);
#else  /* LWIP_TCP */
        LWIP_UNUSED_ARG(flags);
        sock_set_errno(sock, err_to_errno(ERR_ARG));
        return -1;
#endif /* LWIP_TCP */
    }

    /* @todo: split into multiple sendto's? */
    LWIP_ASSERT("lwip_sendto: size must fit in u16_t", size <= 0xffff);
    short_size = (u16_t)size;
    LWIP_ERROR(
        "lwip_sendto: invalid address",
        (((to == NULL) && (tolen == 0)) || ((tolen == sizeof(struct sockaddr_in)) && ((to->sa_family) == AF_INET) && ((((mem_ptr_t)to) % 4) == 0))),
        sock_set_errno(sock, err_to_errno(ERR_ARG));
        return -1;);
    to_in = (const struct sockaddr_in *)(void *)to;

#if LWIP_TCPIP_CORE_LOCKING
    /* Should only be consider like a sample or a simple way to experiment this option (no check of "to" field...) */
    {
        struct pbuf *p;
        ip_addr_t   *remote_addr;

#if LWIP_NETIF_TX_SINGLE_PBUF
        p = pbuf_alloc(PBUF_TRANSPORT, short_size, PBUF_RAM);

        if (p != NULL) {
#if LWIP_CHECKSUM_ON_COPY
            u16_t chksum = 0;

            if (sock->conn->type != NETCONN_RAW) {
                chksum = LWIP_CHKSUM_COPY(p->payload, data, short_size);
            } else
#endif /* LWIP_CHECKSUM_ON_COPY */
                MEMCPY(p->payload, data, size);

#else  /* LWIP_NETIF_TX_SINGLE_PBUF */
        p = pbuf_alloc(PBUF_TRANSPORT, short_size, PBUF_REF);

        if (p != NULL) {
            p->payload = (void *)data;
#endif /* LWIP_NETIF_TX_SINGLE_PBUF */

            if (to_in != NULL) {
                inet_addr_to_ipaddr_p(remote_addr, &to_in->sin_addr);
                remote_port = ntohs(to_in->sin_port);
            } else {
                remote_addr = &sock->conn->pcb.ip->remote_ip;
#if LWIP_UDP

                if (NETCONNTYPE_GROUP(sock->conn->type) == NETCONN_UDP) {
                    remote_port = sock->conn->pcb.udp->remote_port;
                } else
#endif /* LWIP_UDP */
                {
                    remote_port = 0;
                }
            }

            LOCK_TCPIP_CORE();

            if (netconn_type(sock->conn) == NETCONN_RAW) {
#if LWIP_RAW
                err = sock->conn->last_err = raw_sendto(sock->conn->pcb.raw, p, remote_addr);
#else  /* LWIP_RAW */
                err = ERR_ARG;
#endif /* LWIP_RAW */
            }

#if LWIP_UDP && LWIP_RAW
            else
#endif /* LWIP_UDP && LWIP_RAW */
            {
#if LWIP_UDP
#if LWIP_CHECKSUM_ON_COPY && LWIP_NETIF_TX_SINGLE_PBUF
                err = sock->conn->last_err = udp_sendto_chksum(sock->conn->pcb.udp, p, remote_addr, remote_port, 1, chksum);
#else  /* LWIP_CHECKSUM_ON_COPY && LWIP_NETIF_TX_SINGLE_PBUF */
                err = sock->conn->last_err = udp_sendto(sock->conn->pcb.udp, p, remote_addr, remote_port);
#endif /* LWIP_CHECKSUM_ON_COPY && LWIP_NETIF_TX_SINGLE_PBUF */
#else  /* LWIP_UDP */
                err = ERR_ARG;
#endif /* LWIP_UDP */
            }

            UNLOCK_TCPIP_CORE();

            pbuf_free(p);
        } else {
            err = ERR_MEM;
        }
    }

#else  /* LWIP_TCPIP_CORE_LOCKING */
    /* initialize a buffer */
    buf.p = buf.ptr = NULL;
#if LWIP_CHECKSUM_ON_COPY
    buf.flags = 0;
#endif /* LWIP_CHECKSUM_ON_COPY */

    if (to) {
        inet_addr_to_ipaddr(&buf.addr, &to_in->sin_addr);
        remote_port           = ntohs(to_in->sin_port);
        netbuf_fromport(&buf) = remote_port;
    } else {
        remote_port = 0;
        ip_addr_set_any(&buf.addr);
        netbuf_fromport(&buf) = 0;
    }

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_sendto(%d, data=%p, short_size=%" U16_F ", flags=0x%x to=", s, data, short_size, flags));
    ip_addr_debug_print(SOCKETS_DEBUG, &buf.addr);
    LWIP_DEBUGF(SOCKETS_DEBUG, (" port=%" U16_F "\n", remote_port));

    /* make the buffer point to the data that should be sent */
#if LWIP_NETIF_TX_SINGLE_PBUF

    /* Allocate a new netbuf and copy the data into it. */
    if (netbuf_alloc(&buf, short_size) == NULL) {
        err = ERR_MEM;
    } else {
#if LWIP_CHECKSUM_ON_COPY

        if (sock->conn->type != NETCONN_RAW) {
            u16_t chksum = LWIP_CHKSUM_COPY(buf.p->payload, data, short_size);
            netbuf_set_chksum(&buf, chksum);
            err = ERR_OK;
        } else
#endif /* LWIP_CHECKSUM_ON_COPY */
        {
            err = netbuf_take(&buf, data, short_size);
        }
    }

#else  /* LWIP_NETIF_TX_SINGLE_PBUF */
    err = netbuf_ref(&buf, data, short_size);
#endif /* LWIP_NETIF_TX_SINGLE_PBUF */

    if (err == ERR_OK) {
        /* send the data */
        err = netconn_send(sock->conn, &buf);
    }

    /* deallocated the buffer */
    netbuf_free(&buf);
#endif /* LWIP_TCPIP_CORE_LOCKING */
    sock_set_errno(sock, err_to_errno(err));
    return (err == ERR_OK ? short_size : -1);
}

/**
 * @brief 创建一个 socket
 *
 * @details 按 type 创建对应的 netconn：SOCK_RAW 使用 protocol，
 *          SOCK_DGRAM 按 IPPROTO_UDPLITE 选择 UDPLITE 或 UDP，SOCK_STREAM
 *          创建 TCP 并禁止自动窗口更新；随后分配 socket 槽位并回填索引。
 *
 * @param[in] domain 地址族，本实现未使用
 * @param[in] type socket 类型：SOCK_RAW、SOCK_DGRAM 或 SOCK_STREAM
 * @param[in] protocol 协议号，仅 RAW 与 UDPLITE 使用
 *
 * @return 新 socket 的索引，失败返回 -1
 *
 * @note domain 参数未做任何校验即被忽略，属代码现状，本批仅登记不改。
 */

int lwip_socket(int domain, int type, int protocol)
{
    struct netconn *conn;
    int             i;

    LWIP_UNUSED_ARG(domain);

    /* create a netconn */
    switch (type) {
        case SOCK_RAW:
            conn = netconn_new_with_proto_and_callback(NETCONN_RAW, (u8_t)protocol, event_callback);
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_socket(%s, SOCK_RAW, %d) = ", domain == PF_INET ? "PF_INET" : "UNKNOWN", protocol));
            break;

        case SOCK_DGRAM:
            conn = netconn_new_with_callback((protocol == IPPROTO_UDPLITE) ? NETCONN_UDPLITE : NETCONN_UDP, event_callback);
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_socket(%s, SOCK_DGRAM, %d) = ", domain == PF_INET ? "PF_INET" : "UNKNOWN", protocol));
            break;

        case SOCK_STREAM:
            conn = netconn_new_with_callback(NETCONN_TCP, event_callback);
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_socket(%s, SOCK_STREAM, %d) = ", domain == PF_INET ? "PF_INET" : "UNKNOWN", protocol));

            if (conn != NULL) {
                /* Prevent automatic window updates, we do this on our own! */
                netconn_set_noautorecved(conn, 1);
            }

            break;

        default:
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_socket(%d, %d/UNKNOWN, %d) = -1\n", domain, type, protocol));
            set_errno(EINVAL);
            return -1;
    }

    if (!conn) {
        LWIP_DEBUGF(SOCKETS_DEBUG, ("-1 / ENOBUFS (could not create netconn)\n"));
        set_errno(ENOBUFS);
        return -1;
    }

    i = alloc_socket(conn, 0);

    if (i == -1) {
        netconn_delete(conn);
        set_errno(ENFILE);
        return -1;
    }

    conn->socket = i;
    LWIP_DEBUGF(SOCKETS_DEBUG, ("%d\n", i));
    set_errno(0);
    return i;
}

/**
 * @brief 向 socket 写入数据
 *
 * @details 等价于不带标志的 lwip_send()。
 *
 * @param[in] s socket 索引
 * @param[in] data 待发送数据
 * @param[in] size 数据长度
 *
 * @return 实际写入的字节数，失败返回 -1
 */

int lwip_write(int s, const void *data, size_t size)
{
    return lwip_send(s, data, size, 0);
}

/**
 * @brief 扫描三个 fd_set，统计当前已就绪的 socket
 *
 * @details 逐个检查 0..maxfdp1-1：可读条件为存在残留数据或 rcvevent>0，
 *          可写条件为 sendevent 非零，异常条件为 errevent 非零；命中时把
 *          索引起写入对应的输出集合。
 *
 * @param[in] maxfdp1 需要检查的最大 socket 索引加一
 * @param[in] readset_in 待检查的可读集合，可为 NULL
 * @param[in] writeset_in 待检查的可写集合，可为 NULL
 * @param[in] exceptset_in 待检查的异常集合，可为 NULL
 * @param[out] readset_out 就绪的可读集合
 * @param[out] writeset_out 就绪的可写集合
 * @param[out] exceptset_out 就绪的异常集合
 *
 * @return 就绪的 socket 数量
 */
static int lwip_selscan(
    int maxfdp1, fd_set *readset_in, fd_set *writeset_in, fd_set *exceptset_in, fd_set *readset_out, fd_set *writeset_out, fd_set *exceptset_out)
{
    int               i, nready = 0;
    fd_set            lreadset, lwriteset, lexceptset;
    struct lwip_sock *sock;
    SYS_ARCH_DECL_PROTECT(lev);

    FD_ZERO(&lreadset);
    FD_ZERO(&lwriteset);
    FD_ZERO(&lexceptset);

    /* Go through each socket in each list to count number of sockets which
       currently match */
    for (i = 0; i < maxfdp1; i++) {
        void *lastdata  = NULL;
        s16_t rcvevent  = 0;
        u16_t sendevent = 0;
        u16_t errevent  = 0;
        /* First get the socket's status (protected)... */
        SYS_ARCH_PROTECT(lev);
        sock = tryget_socket(i);

        if (sock != NULL) {
            lastdata  = sock->lastdata;
            rcvevent  = sock->rcvevent;
            sendevent = sock->sendevent;
            errevent  = sock->errevent;
        }

        SYS_ARCH_UNPROTECT(lev);

        /* ... then examine it: */
        /* See if netconn of this socket is ready for read */
        if (readset_in && FD_ISSET(i, readset_in) && ((lastdata != NULL) || (rcvevent > 0))) {
            FD_SET(i, &lreadset);
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_selscan: fd=%d ready for reading\n", i));
            nready++;
        }

        /* See if netconn of this socket is ready for write */
        if (writeset_in && FD_ISSET(i, writeset_in) && (sendevent != 0)) {
            FD_SET(i, &lwriteset);
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_selscan: fd=%d ready for writing\n", i));
            nready++;
        }

        /* See if netconn of this socket had an error */
        if (exceptset_in && FD_ISSET(i, exceptset_in) && (errevent != 0)) {
            FD_SET(i, &lexceptset);
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_selscan: fd=%d ready for exception\n", i));
            nready++;
        }
    }

    /* copy local sets to the ones provided as arguments */
    *readset_out   = lreadset;
    *writeset_out  = lwriteset;
    *exceptset_out = lexceptset;

    LWIP_ASSERT("nready >= 0", nready >= 0);
    return nready;
}

/**
 * @brief 等待 socket 集合上的读、写或异常事件
 *
 * @details 先扫描一次；若无就绪事件且超时不为 0，则把栈上的
 *          lwip_select_cb 挂入全局等待链表，用信号量等待 event_callback()
 *          唤醒，超时或被唤醒后重新扫描。exceptset 目前尚未实现。
 *
 * @param[in] maxfdp1 需要检查的最大 socket 索引加一
 * @param[in,out] readset 待检查的可读集合，返回时就绪项被保留
 * @param[in,out] writeset 待检查的可写集合，返回时就绪项被保留
 * @param[in,out] exceptset 待检查的异常集合，返回时就绪项被保留
 * @param[in] timeout 超时时间，NULL 表示永久等待，{0,0} 表示立即返回
 *
 * @return 就绪的 socket 数量，0 表示超时，-1 表示信号量创建失败
 *
 * @note 超时按毫秒计算并四舍五入，计算结果为 0 时提升为 1ms，以免被当作
 *       永久等待。
 */
int lwip_select(int maxfdp1, fd_set *readset, fd_set *writeset, fd_set *exceptset, struct timeval *timeout)
{
    u32_t                 waitres = 0;
    int                   nready;
    fd_set                lreadset, lwriteset, lexceptset;
    u32_t                 msectimeout;
    struct lwip_select_cb select_cb;
    err_t                 err;
    int                   i;
    SYS_ARCH_DECL_PROTECT(lev);

    LWIP_DEBUGF(
        SOCKETS_DEBUG, ("lwip_select(%d, %p, %p, %p, tvsec=%" S32_F " tvusec=%" S32_F ")\n", maxfdp1, (void *)readset, (void *)writeset,
                        (void *)exceptset, timeout ? (s32_t)timeout->tv_sec : (s32_t)-1, timeout ? (s32_t)timeout->tv_usec : (s32_t)-1));

    /* Go through each socket in each list to count number of sockets which
       currently match */
    nready = lwip_selscan(maxfdp1, readset, writeset, exceptset, &lreadset, &lwriteset, &lexceptset);

    /* If we don't have any current events, then suspend if we are supposed to */
    if (!nready) {
        if (timeout && timeout->tv_sec == 0 && timeout->tv_usec == 0) {
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_select: no timeout, returning 0\n"));
            /* This is OK as the local fdsets are empty and nready is zero,
               or we would have returned earlier. */
            goto return_copy_fdsets;
        }

        /* None ready: add our semaphore to list:
           We don't actually need any dynamic memory. Our entry on the
           list is only valid while we are in this function, so it's ok
           to use local variables. */

        select_cb.next          = NULL;
        select_cb.prev          = NULL;
        select_cb.readset       = readset;
        select_cb.writeset      = writeset;
        select_cb.exceptset     = exceptset;
        select_cb.sem_signalled = 0;
        err                     = sys_sem_new(&select_cb.sem, 0);

        if (err != ERR_OK) {
            /* failed to create semaphore */
            set_errno(ENOMEM);
            return -1;
        }

        /* Protect the select_cb_list */
        SYS_ARCH_PROTECT(lev);

        /* Put this select_cb on top of list */
        select_cb.next = select_cb_list;

        if (select_cb_list != NULL) {
            select_cb_list->prev = &select_cb;
        }

        select_cb_list = &select_cb;
        /* Increasing this counter tells even_callback that the list has changed. */
        select_cb_ctr++;

        /* Now we can safely unprotect */
        SYS_ARCH_UNPROTECT(lev);

        /* Increase select_waiting for each socket we are interested in */
        for (i = 0; i < maxfdp1; i++) {
            if ((readset && FD_ISSET(i, readset)) || (writeset && FD_ISSET(i, writeset)) || (exceptset && FD_ISSET(i, exceptset))) {
                struct lwip_sock *sock = tryget_socket(i);
                LWIP_ASSERT("sock != NULL", sock != NULL);
                SYS_ARCH_PROTECT(lev);
                sock->select_waiting++;
                LWIP_ASSERT("sock->select_waiting > 0", sock->select_waiting > 0);
                SYS_ARCH_UNPROTECT(lev);
            }
        }

        /* Call lwip_selscan again: there could have been events between
           the last scan (whithout us on the list) and putting us on the list! */
        nready = lwip_selscan(maxfdp1, readset, writeset, exceptset, &lreadset, &lwriteset, &lexceptset);

        if (!nready) {
            /* Still none ready, just wait to be woken */
            if (timeout == 0) {
                /* Wait forever */
                msectimeout = 0;
            } else {
                msectimeout = ((timeout->tv_sec * 1000) + ((timeout->tv_usec + 500) / 1000));

                if (msectimeout == 0) {
                    /* Wait 1ms at least (0 means wait forever) */
                    msectimeout = 1;
                }
            }

            waitres = sys_arch_sem_wait(&select_cb.sem, msectimeout);
        }

        /* Increase select_waiting for each socket we are interested in */
        for (i = 0; i < maxfdp1; i++) {
            if ((readset && FD_ISSET(i, readset)) || (writeset && FD_ISSET(i, writeset)) || (exceptset && FD_ISSET(i, exceptset))) {
                struct lwip_sock *sock = tryget_socket(i);
                LWIP_ASSERT("sock != NULL", sock != NULL);
                SYS_ARCH_PROTECT(lev);
                sock->select_waiting--;
                LWIP_ASSERT("sock->select_waiting >= 0", sock->select_waiting >= 0);
                SYS_ARCH_UNPROTECT(lev);
            }
        }

        /* Take us off the list */
        SYS_ARCH_PROTECT(lev);

        if (select_cb.next != NULL) {
            select_cb.next->prev = select_cb.prev;
        }

        if (select_cb_list == &select_cb) {
            LWIP_ASSERT("select_cb.prev == NULL", select_cb.prev == NULL);
            select_cb_list = select_cb.next;
        } else {
            LWIP_ASSERT("select_cb.prev != NULL", select_cb.prev != NULL);
            select_cb.prev->next = select_cb.next;
        }

        /* Increasing this counter tells even_callback that the list has changed. */
        select_cb_ctr++;
        SYS_ARCH_UNPROTECT(lev);

        sys_sem_free(&select_cb.sem);

        if (waitres == SYS_ARCH_TIMEOUT) {
            /* Timeout */
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_select: timeout expired\n"));
            /* This is OK as the local fdsets are empty and nready is zero,
               or we would have returned earlier. */
            goto return_copy_fdsets;
        }

        /* See what's set */
        nready = lwip_selscan(maxfdp1, readset, writeset, exceptset, &lreadset, &lwriteset, &lexceptset);
    }

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_select: nready=%d\n", nready));
return_copy_fdsets:
    set_errno(0);

    if (readset) {
        *readset = lreadset;
    }

    if (writeset) {
        *writeset = lwriteset;
    }

    if (exceptset) {
        *exceptset = lexceptset;
    }

    return nready;
}

/**
 * @brief netconn 事件回调：更新 socket 事件计数并唤醒 select 等待者
 *
 * @details 按 evt 增减 rcvevent、置位/清除 sendevent、置位 errevent；仅当
 *          该 socket 有 select 等待者时遍历全局等待链表，对关心的集合适时
 *          唤醒一次。若 accept 后 socket 尚未建立（conn->socket<0），只对
 *          接收事件做计数后返回。
 *
 * @param[in] conn 产生事件的 netconn
 * @param[in] evt 事件类型
 * @param[in] len 事件携带的数据长度，本函数未使用
 *
 * @note 遍历等待链表期间保持中断保护，并在每步后检查链表是否被修改，
 *       若已修改则从头重新遍历。
 */
static void event_callback(struct netconn *conn, enum netconn_evt evt, u16_t len)
{
    int                    s;
    struct lwip_sock      *sock;
    struct lwip_select_cb *scb;
    int                    last_select_cb_ctr;
    SYS_ARCH_DECL_PROTECT(lev);

    LWIP_UNUSED_ARG(len);

    /* Get socket */
    if (conn) {
        s = conn->socket;

        if (s < 0) {
            /* Data comes in right away after an accept, even though
             * the server task might not have created a new socket yet.
             * Just count down (or up) if that's the case and we
             * will use the data later. Note that only receive events
             * can happen before the new socket is set up. */
            SYS_ARCH_PROTECT(lev);

            if (conn->socket < 0) {
                if (evt == NETCONN_EVT_RCVPLUS) {
                    conn->socket--;
                }

                SYS_ARCH_UNPROTECT(lev);
                return;
            }

            s = conn->socket;
            SYS_ARCH_UNPROTECT(lev);
        }

        sock = get_socket(s);

        if (!sock) {
            return;
        }
    } else {
        return;
    }

    SYS_ARCH_PROTECT(lev);

    /* Set event as required */
    switch (evt) {
        case NETCONN_EVT_RCVPLUS:
            sock->rcvevent++;
            break;

        case NETCONN_EVT_RCVMINUS:
            sock->rcvevent--;
            break;

        case NETCONN_EVT_SENDPLUS:
            sock->sendevent = 1;
            break;

        case NETCONN_EVT_SENDMINUS:
            sock->sendevent = 0;
            break;

        case NETCONN_EVT_ERROR:
            sock->errevent = 1;
            break;

        default:
            LWIP_ASSERT("unknown event", 0);
            break;
    }

    if (sock->select_waiting == 0) {
        /* noone is waiting for this socket, no need to check select_cb_list */
        SYS_ARCH_UNPROTECT(lev);
        return;
    }

    /* Now decide if anyone is waiting for this socket */
    /* NOTE: This code goes through the select_cb_list list multiple times
       ONLY IF a select was actually waiting. We go through the list the number
       of waiting select calls + 1. This list is expected to be small. */

    /* At this point, SYS_ARCH is still protected! */
again:

    for (scb = select_cb_list; scb != NULL; scb = scb->next) {
        if (scb->sem_signalled == 0) {
            /* semaphore not signalled yet */
            int do_signal = 0;

            /* Test this select call for our socket */
            if (sock->rcvevent > 0) {
                if (scb->readset && FD_ISSET(s, scb->readset)) {
                    do_signal = 1;
                }
            }

            if (sock->sendevent != 0) {
                if (!do_signal && scb->writeset && FD_ISSET(s, scb->writeset)) {
                    do_signal = 1;
                }
            }

            if (sock->errevent != 0) {
                if (!do_signal && scb->exceptset && FD_ISSET(s, scb->exceptset)) {
                    do_signal = 1;
                }
            }

            if (do_signal) {
                scb->sem_signalled = 1;
                /* Don't call SYS_ARCH_UNPROTECT() before signaling the semaphore, as this might
                   lead to the select thread taking itself off the list, invalidagin the semaphore. */
                sys_sem_signal(&scb->sem);
            }
        }

        /* unlock interrupts with each step */
        last_select_cb_ctr = select_cb_ctr;
        SYS_ARCH_UNPROTECT(lev);
        /* this makes sure interrupt protection time is short */
        SYS_ARCH_PROTECT(lev);

        if (last_select_cb_ctr != select_cb_ctr) {
            /* someone has changed select_cb_list, restart at the beginning */
            goto again;
        }
    }

    SYS_ARCH_UNPROTECT(lev);
}

/**
 * @brief 关闭 socket 的接收、发送或两个方向
 *
 * @details 校验 socket 必须为 TCP 类型，并把 how 转换为 shut_rx/shut_tx
 *          后调用 netconn_shutdown()。
 *
 * @param[in] s socket 索引
 * @param[in] how 关闭方式：SHUT_RD、SHUT_WR 或 SHUT_RDWR
 *
 * @return 成功返回 0，失败返回 -1；非 TCP 或未连接时返回正数
 *         EOPNOTSUPP/ENOTCONN
 *
 * @note 失败路径返回正 errno 而不是 -1，与 POSIX 约定不一致，
 *       属代码现状，本批仅登记不改。
 */
int lwip_shutdown(int s, int how)
{
    struct lwip_sock *sock;
    err_t             err;
    u8_t              shut_rx = 0, shut_tx = 0;

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_shutdown(%d, how=%d)\n", s, how));

    sock = get_socket(s);

    if (!sock) {
        return -1;
    }

    if (sock->conn != NULL) {
        if (netconn_type(sock->conn) != NETCONN_TCP) {
            sock_set_errno(sock, EOPNOTSUPP);
            return EOPNOTSUPP;
        }
    } else {
        sock_set_errno(sock, ENOTCONN);
        return ENOTCONN;
    }

    if (how == SHUT_RD) {
        shut_rx = 1;
    } else if (how == SHUT_WR) {
        shut_tx = 1;
    } else if (how == SHUT_RDWR) {
        shut_rx = 1;
        shut_tx = 1;
    } else {
        sock_set_errno(sock, EINVAL);
        return EINVAL;
    }

    err = netconn_shutdown(sock->conn, shut_rx, shut_tx);

    sock_set_errno(sock, err_to_errno(err));
    return (err == ERR_OK ? 0 : -1);
}

/**
 * @brief 获取 socket 的本地或对端地址并转换为 sockaddr_in
 *
 * @details 调用 netconn_getaddr() 取得地址与端口，填充 sockaddr_in 后按
 *          *namelen 截断拷贝到 name。
 *
 * @param[in] s socket 索引
 * @param[out] name 用于返回地址
 * @param[in,out] namelen 入参为 name 容量，返回实际写入长度
 * @param[in] local 非零获取本地地址，0 获取对端地址
 *
 * @return 成功返回 0，socket 非法时返回 -1
 *
 * @note 未检查 netconn_getaddr() 的返回值，失败时使用未初始化的 naddr
 *       继续填充并拷贝，属代码现状，本批仅登记不改。
 */

static int lwip_getaddrname(int s, struct sockaddr *name, socklen_t *namelen, u8_t local)
{
    struct lwip_sock  *sock;
    struct sockaddr_in sin;
    ip_addr_t          naddr;

    sock = get_socket(s);

    if (!sock) {
        return -1;
    }

    memset(&sin, 0, sizeof(sin));
    sin.sin_len    = sizeof(sin);
    sin.sin_family = AF_INET;

    /* get the IP address and port */
    netconn_getaddr(sock->conn, &naddr, &sin.sin_port, local);

    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getaddrname(%d, addr=", s));
    ip_addr_debug_print(SOCKETS_DEBUG, &naddr);
    LWIP_DEBUGF(SOCKETS_DEBUG, (" port=%" U16_F ")\n", sin.sin_port));

    sin.sin_port = htons(sin.sin_port);
    inet_addr_from_ipaddr(&sin.sin_addr, &naddr);

    if (*namelen > sizeof(sin)) {
        *namelen = sizeof(sin);
    }

    MEMCPY(name, &sin, *namelen);
    sock_set_errno(sock, 0);
    return 0;
}

/**
 * @brief 获取已连接 socket 的对端地址
 *
 * @details 转调 lwip_getaddrname() 并指定查询对端地址。
 *
 * @param[in] s socket 索引
 * @param[out] name 用于返回对端地址
 * @param[in,out] namelen 入参为 name 容量，返回实际写入长度
 *
 * @return 成功返回 0，失败返回 -1
 */

int lwip_getpeername(int s, struct sockaddr *name, socklen_t *namelen)
{
    return lwip_getaddrname(s, name, namelen, 0);
}

/**
 * @brief 获取 socket 的本地地址
 *
 * @details 转调 lwip_getaddrname() 并指定查询本地地址。
 *
 * @param[in] s socket 索引
 * @param[out] name 用于返回本地地址
 * @param[in,out] namelen 入参为 name 容量，返回实际写入长度
 *
 * @return 成功返回 0，失败返回 -1
 */

int lwip_getsockname(int s, struct sockaddr *name, socklen_t *namelen)
{
    return lwip_getaddrname(s, name, namelen, 1);
}

/**
 * @brief 获取 socket 选项
 *
 * @details 先在应用上下文中校验 level、optname 与 optlen，再通过
 *          tcpip_callback() 让 lwip_getsockopt_internal() 在 tcpip 线程中
 *          读取实际值，并等待 netconn 的 op_completed 信号量。
 *
 * @param[in] s socket 索引
 * @param[in] level 选项层次，如 SOL_SOCKET、IPPROTO_IP、IPPROTO_TCP
 * @param[in] optname 选项名
 * @param[out] optval 用于返回选项值
 * @param[in,out] optlen 入参为 optval 容量，出参为实际长度
 *
 * @return 成功返回 0，失败返回 -1（错误码经 errno 返回）
 *
 * @note 参数校验与取值分处两个上下文，期间 socket 状态可能发生变化。
 */

int lwip_getsockopt(int s, int level, int optname, void *optval, socklen_t *optlen)
{
    err_t                          err  = ERR_OK;
    struct lwip_sock              *sock = get_socket(s);
    struct lwip_setgetsockopt_data data;

    if (!sock) {
        return -1;
    }

    if ((NULL == optval) || (NULL == optlen)) {
        sock_set_errno(sock, EFAULT);
        return -1;
    }

    /* Do length and type checks for the various options first, to keep it readable. */
    switch (level) {

        /* Level: SOL_SOCKET */
        case SOL_SOCKET:
            switch (optname) {

                case SO_ACCEPTCONN:
                case SO_BROADCAST:

                /* UNIMPL case SO_DEBUG: */
                /* UNIMPL case SO_DONTROUTE: */
                case SO_ERROR:
                case SO_KEEPALIVE:
                    /* UNIMPL case SO_CONTIMEO: */
#if LWIP_SO_SNDTIMEO
                case SO_SNDTIMEO:
#endif              /* LWIP_SO_SNDTIMEO */
#if LWIP_SO_RCVTIMEO
                case SO_RCVTIMEO:
#endif              /* LWIP_SO_RCVTIMEO */
#if LWIP_SO_RCVBUF
                case SO_RCVBUF:
#endif              /* LWIP_SO_RCVBUF */
                    /* UNIMPL case SO_OOBINLINE: */
                    /* UNIMPL case SO_SNDBUF: */
                    /* UNIMPL case SO_RCVLOWAT: */
                    /* UNIMPL case SO_SNDLOWAT: */
#if SO_REUSE
                case SO_REUSEADDR:
                case SO_REUSEPORT:
#endif /* SO_REUSE */
                case SO_TYPE:

                    /* UNIMPL case SO_USELOOPBACK: */
                    if (*optlen < sizeof(int)) {
                        err = EINVAL;
                    }

                    break;

                case SO_NO_CHECK:
                    if (*optlen < sizeof(int)) {
                        err = EINVAL;
                    }

#if LWIP_UDP

                    if ((sock->conn->type != NETCONN_UDP) || ((udp_flags(sock->conn->pcb.udp) & UDP_FLAGS_UDPLITE) != 0)) {
                        /* this flag is only available for UDP, not for UDP lite */
                        err = EAFNOSUPPORT;
                    }

#endif /* LWIP_UDP */
                    break;

                default:
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, SOL_SOCKET, UNIMPL: optname=0x%x, ..)\n", s, optname));
                    err = ENOPROTOOPT;
            } /* switch (optname) */

            break;

        /* Level: IPPROTO_IP */
        case IPPROTO_IP:
            switch (optname) {
                /* UNIMPL case IP_HDRINCL: */
                /* UNIMPL case IP_RCVDSTADDR: */
                /* UNIMPL case IP_RCVIF: */
                case IP_TTL:
                case IP_TOS:
                    if (*optlen < sizeof(int)) {
                        err = EINVAL;
                    }

                    break;
#if LWIP_IGMP

                case IP_MULTICAST_TTL:
                    if (*optlen < sizeof(u8_t)) {
                        err = EINVAL;
                    }

                    break;

                case IP_MULTICAST_IF:
                    if (*optlen < sizeof(struct in_addr)) {
                        err = EINVAL;
                    }

                    break;

                case IP_MULTICAST_LOOP:
                    if (*optlen < sizeof(u8_t)) {
                        err = EINVAL;
                    }

                    if (NETCONNTYPE_GROUP(sock->conn->type) != NETCONN_UDP) {
                        err = EAFNOSUPPORT;
                    }

                    break;
#endif /* LWIP_IGMP */

                default:
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_IP, UNIMPL: optname=0x%x, ..)\n", s, optname));
                    err = ENOPROTOOPT;
            } /* switch (optname) */

            break;

#if LWIP_TCP

        /* Level: IPPROTO_TCP */
        case IPPROTO_TCP:
            if (*optlen < sizeof(int)) {
                err = EINVAL;
                break;
            }

            /* If this is no TCP socket, ignore any options. */
            if (sock->conn->type != NETCONN_TCP) {
                return 0;
            }

            switch (optname) {
                case TCP_NODELAY:
                case TCP_KEEPALIVE:
#if LWIP_TCP_KEEPALIVE
                case TCP_KEEPIDLE:
                case TCP_KEEPINTVL:
                case TCP_KEEPCNT:
#endif /* LWIP_TCP_KEEPALIVE */
                    break;

                default:
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_TCP, UNIMPL: optname=0x%x, ..)\n", s, optname));
                    err = ENOPROTOOPT;
            } /* switch (optname) */

            break;
#endif /* LWIP_TCP */
#if LWIP_UDP && LWIP_UDPLITE

        /* Level: IPPROTO_UDPLITE */
        case IPPROTO_UDPLITE:
            if (*optlen < sizeof(int)) {
                err = EINVAL;
                break;
            }

            /* If this is no UDP lite socket, ignore any options. */
            if (sock->conn->type != NETCONN_UDPLITE) {
                return 0;
            }

            switch (optname) {
                case UDPLITE_SEND_CSCOV:
                case UDPLITE_RECV_CSCOV:
                    break;

                default:
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_UDPLITE, UNIMPL: optname=0x%x, ..)\n", s, optname));
                    err = ENOPROTOOPT;
            } /* switch (optname) */

            break;
#endif /* LWIP_UDP && LWIP_UDPLITE*/

        /* UNDEFINED LEVEL */
        default:
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, level=0x%x, UNIMPL: optname=0x%x, ..)\n", s, level, optname));
            err = ENOPROTOOPT;
    } /* switch */

    if (err != ERR_OK) {
        sock_set_errno(sock, err);
        return -1;
    }

    /* Now do the actual option processing */
    data.sock = sock;
#ifdef LWIP_DEBUG
    data.s = s;
#endif /* LWIP_DEBUG */
    data.level   = level;
    data.optname = optname;
    data.optval  = optval;
    data.optlen  = optlen;
    data.err     = err;
    tcpip_callback(lwip_getsockopt_internal, &data);
    sys_arch_sem_wait(&sock->conn->op_completed, 0);
    /* maybe lwip_getsockopt_internal has changed err */
    err = data.err;

    sock_set_errno(sock, err);
    return err ? -1 : 0;
}

/**
 * @brief 在 tcpip 线程中读取 socket 选项的实际值
 *
 * @details 按 level/optname 从 pcb 读取值写入 optval，其中 SO_ERROR 读取后
 *          会把 socket 上记录的错误清零；处理完毕后 signal netconn 的
 *          op_completed 信号量唤醒调用者。
 *
 * @param[in] arg 指向 lwip_setgetsockopt_data 的上下文
 */

static void lwip_getsockopt_internal(void *arg)
{
    struct lwip_sock *sock;
#ifdef LWIP_DEBUG
    int s;
#endif /* LWIP_DEBUG */
    int                             level, optname;
    void                           *optval;
    struct lwip_setgetsockopt_data *data;

    LWIP_ASSERT("arg != NULL", arg != NULL);

    data = (struct lwip_setgetsockopt_data *)arg;
    sock = data->sock;
#ifdef LWIP_DEBUG
    s = data->s;
#endif /* LWIP_DEBUG */
    level   = data->level;
    optname = data->optname;
    optval  = data->optval;

    switch (level) {

        /* Level: SOL_SOCKET */
        case SOL_SOCKET:
            switch (optname) {

                /* The option flags */
                case SO_ACCEPTCONN:
                case SO_BROADCAST:

                /* UNIMPL case SO_DEBUG: */
                /* UNIMPL case SO_DONTROUTE: */
                case SO_KEEPALIVE:
                    /* UNIMPL case SO_OOBINCLUDE: */
#if SO_REUSE
                case SO_REUSEADDR:
                case SO_REUSEPORT:
#endif /* SO_REUSE */
                    /*case SO_USELOOPBACK: UNIMPL */
                    *(int *)optval = ip_get_option(sock->conn->pcb.ip, optname);
                    LWIP_DEBUGF(
                        SOCKETS_DEBUG, ("lwip_getsockopt(%d, SOL_SOCKET, optname=0x%x, ..) = %s\n", s, optname, (*(int *)optval ? "on" : "off")));
                    break;

                case SO_TYPE:
                    switch (NETCONNTYPE_GROUP(sock->conn->type)) {
                        case NETCONN_RAW:
                            *(int *)optval = SOCK_RAW;
                            break;

                        case NETCONN_TCP:
                            *(int *)optval = SOCK_STREAM;
                            break;

                        case NETCONN_UDP:
                            *(int *)optval = SOCK_DGRAM;
                            break;

                        default: /* unrecognized socket type */
                            *(int *)optval = sock->conn->type;
                            LWIP_DEBUGF(
                                SOCKETS_DEBUG, ("lwip_getsockopt(%d, SOL_SOCKET, SO_TYPE): unrecognized socket type %d\n", s, *(int *)optval));
                    } /* switch (sock->conn->type) */

                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, SOL_SOCKET, SO_TYPE) = %d\n", s, *(int *)optval));
                    break;

                case SO_ERROR:

                    /* only overwrite ERR_OK or tempoary errors */
                    if ((sock->err == 0) || (sock->err == EINPROGRESS)) {
                        sock_set_errno(sock, err_to_errno(sock->conn->last_err));
                    }

                    *(int *)optval = sock->err;
                    sock->err      = 0;
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, SOL_SOCKET, SO_ERROR) = %d\n", s, *(int *)optval));
                    break;

#if LWIP_SO_SNDTIMEO

                case SO_SNDTIMEO:
                    *(int *)optval = netconn_get_sendtimeout(sock->conn);
                    break;
#endif /* LWIP_SO_SNDTIMEO */
#if LWIP_SO_RCVTIMEO

                case SO_RCVTIMEO:
                    *(int *)optval = netconn_get_recvtimeout(sock->conn);
                    break;
#endif /* LWIP_SO_RCVTIMEO */
#if LWIP_SO_RCVBUF

                case SO_RCVBUF:
                    *(int *)optval = netconn_get_recvbufsize(sock->conn);
                    break;
#endif /* LWIP_SO_RCVBUF */
#if LWIP_UDP

                case SO_NO_CHECK:
                    *(int *)optval = (udp_flags(sock->conn->pcb.udp) & UDP_FLAGS_NOCHKSUM) ? 1 : 0;
                    break;
#endif /* LWIP_UDP*/

                default:
                    LWIP_ASSERT("unhandled optname", 0);
                    break;
            } /* switch (optname) */

            break;

        /* Level: IPPROTO_IP */
        case IPPROTO_IP:
            switch (optname) {
                case IP_TTL:
                    *(int *)optval = sock->conn->pcb.ip->ttl;
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_IP, IP_TTL) = %d\n", s, *(int *)optval));
                    break;

                case IP_TOS:
                    *(int *)optval = sock->conn->pcb.ip->tos;
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_IP, IP_TOS) = %d\n", s, *(int *)optval));
                    break;
#if LWIP_IGMP

                case IP_MULTICAST_TTL:
                    *(u8_t *)optval = sock->conn->pcb.ip->ttl;
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_IP, IP_MULTICAST_TTL) = %d\n", s, *(int *)optval));
                    break;

                case IP_MULTICAST_IF:
                    inet_addr_from_ipaddr((struct in_addr *)optval, &sock->conn->pcb.udp->multicast_ip);
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_IP, IP_MULTICAST_IF) = 0x%" X32_F "\n", s, *(u32_t *)optval));
                    break;

                case IP_MULTICAST_LOOP:
                    if ((sock->conn->pcb.udp->flags & UDP_FLAGS_MULTICAST_LOOP) != 0) {
                        *(u8_t *)optval = 1;
                    } else {
                        *(u8_t *)optval = 0;
                    }

                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_IP, IP_MULTICAST_LOOP) = %d\n", s, *(int *)optval));
                    break;
#endif /* LWIP_IGMP */

                default:
                    LWIP_ASSERT("unhandled optname", 0);
                    break;
            } /* switch (optname) */

            break;

#if LWIP_TCP

        /* Level: IPPROTO_TCP */
        case IPPROTO_TCP:
            switch (optname) {
                case TCP_NODELAY:
                    *(int *)optval = tcp_nagle_disabled(sock->conn->pcb.tcp);
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_TCP, TCP_NODELAY) = %s\n", s, (*(int *)optval) ? "on" : "off"));
                    break;

                case TCP_KEEPALIVE:
                    *(int *)optval = (int)sock->conn->pcb.tcp->keep_idle;
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_IP, TCP_KEEPALIVE) = %d\n", s, *(int *)optval));
                    break;

#if LWIP_TCP_KEEPALIVE

                case TCP_KEEPIDLE:
                    *(int *)optval = (int)(sock->conn->pcb.tcp->keep_idle / 1000);
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_IP, TCP_KEEPIDLE) = %d\n", s, *(int *)optval));
                    break;

                case TCP_KEEPINTVL:
                    *(int *)optval = (int)(sock->conn->pcb.tcp->keep_intvl / 1000);
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_IP, TCP_KEEPINTVL) = %d\n", s, *(int *)optval));
                    break;

                case TCP_KEEPCNT:
                    *(int *)optval = (int)sock->conn->pcb.tcp->keep_cnt;
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_IP, TCP_KEEPCNT) = %d\n", s, *(int *)optval));
                    break;
#endif /* LWIP_TCP_KEEPALIVE */

                default:
                    LWIP_ASSERT("unhandled optname", 0);
                    break;
            } /* switch (optname) */

            break;
#endif /* LWIP_TCP */
#if LWIP_UDP && LWIP_UDPLITE

        /* Level: IPPROTO_UDPLITE */
        case IPPROTO_UDPLITE:
            switch (optname) {
                case UDPLITE_SEND_CSCOV:
                    *(int *)optval = sock->conn->pcb.udp->chksum_len_tx;
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_UDPLITE, UDPLITE_SEND_CSCOV) = %d\n", s, (*(int *)optval)));
                    break;

                case UDPLITE_RECV_CSCOV:
                    *(int *)optval = sock->conn->pcb.udp->chksum_len_rx;
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_getsockopt(%d, IPPROTO_UDPLITE, UDPLITE_RECV_CSCOV) = %d\n", s, (*(int *)optval)));
                    break;

                default:
                    LWIP_ASSERT("unhandled optname", 0);
                    break;
            } /* switch (optname) */

            break;
#endif /* LWIP_UDP */

        default:
            LWIP_ASSERT("unhandled level", 0);
            break;
    } /* switch (level) */

    sys_sem_signal(&sock->conn->op_completed);
}

/**
 * @brief 设置 socket 选项
 *
 * @details 先校验 level、optname 与 optlen，再通过 tcpip_callback() 让
 *          lwip_setsockopt_internal() 在 tcpip 线程中应用选项，并等待
 *          netconn 的 op_completed 信号量。
 *
 * @param[in] s socket 索引
 * @param[in] level 选项层次
 * @param[in] optname 选项名
 * @param[in] optval 选项值
 * @param[in] optlen 选项值长度
 *
 * @return 成功返回 0，失败返回 -1（错误码经 errno 返回）
 *
 * @note 对非 TCP socket 传入 IPPROTO_TCP 选项时直接返回 0 而不报错。
 */

int lwip_setsockopt(int s, int level, int optname, const void *optval, socklen_t optlen)
{
    struct lwip_sock              *sock = get_socket(s);
    err_t                          err  = ERR_OK;
    struct lwip_setgetsockopt_data data;

    if (!sock) {
        return -1;
    }

    if (NULL == optval) {
        sock_set_errno(sock, EFAULT);
        return -1;
    }

    /* Do length and type checks for the various options first, to keep it readable. */
    switch (level) {

        /* Level: SOL_SOCKET */
        case SOL_SOCKET:
            switch (optname) {

                case SO_BROADCAST:

                /* UNIMPL case SO_DEBUG: */
                /* UNIMPL case SO_DONTROUTE: */
                case SO_KEEPALIVE:
                    /* UNIMPL case case SO_CONTIMEO: */
#if LWIP_SO_SNDTIMEO
                case SO_SNDTIMEO:
#endif              /* LWIP_SO_SNDTIMEO */
#if LWIP_SO_RCVTIMEO
                case SO_RCVTIMEO:
#endif              /* LWIP_SO_RCVTIMEO */
#if LWIP_SO_RCVBUF
                case SO_RCVBUF:
#endif              /* LWIP_SO_RCVBUF */
                    /* UNIMPL case SO_OOBINLINE: */
                    /* UNIMPL case SO_SNDBUF: */
                    /* UNIMPL case SO_RCVLOWAT: */
                    /* UNIMPL case SO_SNDLOWAT: */
#if SO_REUSE
                case SO_REUSEADDR:
                case SO_REUSEPORT:
#endif /* SO_REUSE */

                    /* UNIMPL case SO_USELOOPBACK: */
                    if (optlen < sizeof(int)) {
                        err = EINVAL;
                    }

                    break;

                case SO_NO_CHECK:
                    if (optlen < sizeof(int)) {
                        err = EINVAL;
                    }

#if LWIP_UDP

                    if ((sock->conn->type != NETCONN_UDP) || ((udp_flags(sock->conn->pcb.udp) & UDP_FLAGS_UDPLITE) != 0)) {
                        /* this flag is only available for UDP, not for UDP lite */
                        err = EAFNOSUPPORT;
                    }

#endif /* LWIP_UDP */
                    break;

                default:
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, SOL_SOCKET, UNIMPL: optname=0x%x, ..)\n", s, optname));
                    err = ENOPROTOOPT;
            } /* switch (optname) */

            break;

        /* Level: IPPROTO_IP */
        case IPPROTO_IP:
            switch (optname) {
                /* UNIMPL case IP_HDRINCL: */
                /* UNIMPL case IP_RCVDSTADDR: */
                /* UNIMPL case IP_RCVIF: */
                case IP_TTL:
                case IP_TOS:
                    if (optlen < sizeof(int)) {
                        err = EINVAL;
                    }

                    break;
#if LWIP_IGMP

                case IP_MULTICAST_TTL:
                    if (optlen < sizeof(u8_t)) {
                        err = EINVAL;
                    }

                    if (NETCONNTYPE_GROUP(sock->conn->type) != NETCONN_UDP) {
                        err = EAFNOSUPPORT;
                    }

                    break;

                case IP_MULTICAST_IF:
                    if (optlen < sizeof(struct in_addr)) {
                        err = EINVAL;
                    }

                    if (NETCONNTYPE_GROUP(sock->conn->type) != NETCONN_UDP) {
                        err = EAFNOSUPPORT;
                    }

                    break;

                case IP_MULTICAST_LOOP:
                    if (optlen < sizeof(u8_t)) {
                        err = EINVAL;
                    }

                    if (NETCONNTYPE_GROUP(sock->conn->type) != NETCONN_UDP) {
                        err = EAFNOSUPPORT;
                    }

                    break;

                case IP_ADD_MEMBERSHIP:
                case IP_DROP_MEMBERSHIP:
                    if (optlen < sizeof(struct ip_mreq)) {
                        err = EINVAL;
                    }

                    if (NETCONNTYPE_GROUP(sock->conn->type) != NETCONN_UDP) {
                        err = EAFNOSUPPORT;
                    }

                    break;
#endif /* LWIP_IGMP */

                default:
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_IP, UNIMPL: optname=0x%x, ..)\n", s, optname));
                    err = ENOPROTOOPT;
            } /* switch (optname) */

            break;

#if LWIP_TCP

        /* Level: IPPROTO_TCP */
        case IPPROTO_TCP:
            if (optlen < sizeof(int)) {
                err = EINVAL;
                break;
            }

            /* If this is no TCP socket, ignore any options. */
            if (sock->conn->type != NETCONN_TCP) {
                return 0;
            }

            switch (optname) {
                case TCP_NODELAY:
                case TCP_KEEPALIVE:
#if LWIP_TCP_KEEPALIVE
                case TCP_KEEPIDLE:
                case TCP_KEEPINTVL:
                case TCP_KEEPCNT:
#endif /* LWIP_TCP_KEEPALIVE */
                    break;

                default:
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_TCP, UNIMPL: optname=0x%x, ..)\n", s, optname));
                    err = ENOPROTOOPT;
            } /* switch (optname) */

            break;
#endif /* LWIP_TCP */
#if LWIP_UDP && LWIP_UDPLITE

        /* Level: IPPROTO_UDPLITE */
        case IPPROTO_UDPLITE:
            if (optlen < sizeof(int)) {
                err = EINVAL;
                break;
            }

            /* If this is no UDP lite socket, ignore any options. */
            if (sock->conn->type != NETCONN_UDPLITE) {
                return 0;
            }

            switch (optname) {
                case UDPLITE_SEND_CSCOV:
                case UDPLITE_RECV_CSCOV:
                    break;

                default:
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_UDPLITE, UNIMPL: optname=0x%x, ..)\n", s, optname));
                    err = ENOPROTOOPT;
            } /* switch (optname) */

            break;
#endif /* LWIP_UDP && LWIP_UDPLITE */

        /* UNDEFINED LEVEL */
        default:
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, level=0x%x, UNIMPL: optname=0x%x, ..)\n", s, level, optname));
            err = ENOPROTOOPT;
    } /* switch (level) */

    if (err != ERR_OK) {
        sock_set_errno(sock, err);
        return -1;
    }

    /* Now do the actual option processing */
    data.sock = sock;
#ifdef LWIP_DEBUG
    data.s = s;
#endif /* LWIP_DEBUG */
    data.level   = level;
    data.optname = optname;
    data.optval  = (void *)optval;
    data.optlen  = &optlen;
    data.err     = err;
    tcpip_callback(lwip_setsockopt_internal, &data);
    sys_arch_sem_wait(&sock->conn->op_completed, 0);
    /* maybe lwip_setsockopt_internal has changed err */
    err = data.err;

    sock_set_errno(sock, err);
    return err ? -1 : 0;
}

/**
 * @brief 在 tcpip 线程中应用 socket 选项
 *
 * @details 按 level/optname 修改 pcb 字段或标志；IGMP 加入/离开组播失败时
 *          把 err 置为 EADDRNOTAVAIL；处理完毕后 signal netconn 的
 *          op_completed 信号量唤醒调用者。
 *
 * @param[in] arg 指向 lwip_setgetsockopt_data 的上下文
 */

static void lwip_setsockopt_internal(void *arg)
{
    struct lwip_sock *sock;
#ifdef LWIP_DEBUG
    int s;
#endif /* LWIP_DEBUG */
    int                             level, optname;
    const void                     *optval;
    struct lwip_setgetsockopt_data *data;

    LWIP_ASSERT("arg != NULL", arg != NULL);

    data = (struct lwip_setgetsockopt_data *)arg;
    sock = data->sock;
#ifdef LWIP_DEBUG
    s = data->s;
#endif /* LWIP_DEBUG */
    level   = data->level;
    optname = data->optname;
    optval  = data->optval;

    switch (level) {

        /* Level: SOL_SOCKET */
        case SOL_SOCKET:
            switch (optname) {

                /* The option flags */
                case SO_BROADCAST:

                /* UNIMPL case SO_DEBUG: */
                /* UNIMPL case SO_DONTROUTE: */
                case SO_KEEPALIVE:
                    /* UNIMPL case SO_OOBINCLUDE: */
#if SO_REUSE
                case SO_REUSEADDR:
                case SO_REUSEPORT:
#endif /* SO_REUSE */

                    /* UNIMPL case SO_USELOOPBACK: */
                    if (*(int *)optval) {
                        ip_set_option(sock->conn->pcb.ip, optname);
                    } else {
                        ip_reset_option(sock->conn->pcb.ip, optname);
                    }

                    LWIP_DEBUGF(
                        SOCKETS_DEBUG, ("lwip_setsockopt(%d, SOL_SOCKET, optname=0x%x, ..) -> %s\n", s, optname, (*(int *)optval ? "on" : "off")));
                    break;
#if LWIP_SO_SNDTIMEO

                case SO_SNDTIMEO:
                    netconn_set_sendtimeout(sock->conn, (s32_t) * (int *)optval);
                    break;
#endif /* LWIP_SO_SNDTIMEO */
#if LWIP_SO_RCVTIMEO

                case SO_RCVTIMEO:
                    netconn_set_recvtimeout(sock->conn, *(int *)optval);
                    break;
#endif /* LWIP_SO_RCVTIMEO */
#if LWIP_SO_RCVBUF

                case SO_RCVBUF:
                    netconn_set_recvbufsize(sock->conn, *(int *)optval);
                    break;
#endif /* LWIP_SO_RCVBUF */
#if LWIP_UDP

                case SO_NO_CHECK:
                    if (*(int *)optval) {
                        udp_setflags(sock->conn->pcb.udp, udp_flags(sock->conn->pcb.udp) | UDP_FLAGS_NOCHKSUM);
                    } else {
                        udp_setflags(sock->conn->pcb.udp, udp_flags(sock->conn->pcb.udp) & ~UDP_FLAGS_NOCHKSUM);
                    }

                    break;
#endif /* LWIP_UDP */

                default:
                    LWIP_ASSERT("unhandled optname", 0);
                    break;
            } /* switch (optname) */

            break;

        /* Level: IPPROTO_IP */
        case IPPROTO_IP:
            switch (optname) {
                case IP_TTL:
                    sock->conn->pcb.ip->ttl = (u8_t)(*(int *)optval);
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_IP, IP_TTL, ..) -> %d\n", s, sock->conn->pcb.ip->ttl));
                    break;

                case IP_TOS:
                    sock->conn->pcb.ip->tos = (u8_t)(*(int *)optval);
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_IP, IP_TOS, ..)-> %d\n", s, sock->conn->pcb.ip->tos));
                    break;
#if LWIP_IGMP

                case IP_MULTICAST_TTL:
                    sock->conn->pcb.udp->ttl = (u8_t)(*(u8_t *)optval);
                    break;

                case IP_MULTICAST_IF:
                    inet_addr_to_ipaddr(&sock->conn->pcb.udp->multicast_ip, (struct in_addr *)optval);
                    break;

                case IP_MULTICAST_LOOP:
                    if (*(u8_t *)optval) {
                        udp_setflags(sock->conn->pcb.udp, udp_flags(sock->conn->pcb.udp) | UDP_FLAGS_MULTICAST_LOOP);
                    } else {
                        udp_setflags(sock->conn->pcb.udp, udp_flags(sock->conn->pcb.udp) & ~UDP_FLAGS_MULTICAST_LOOP);
                    }

                    break;

                case IP_ADD_MEMBERSHIP:
                case IP_DROP_MEMBERSHIP:
                {
                    /* If this is a TCP or a RAW socket, ignore these options. */
                    struct ip_mreq *imr = (struct ip_mreq *)optval;
                    ip_addr_t       if_addr;
                    ip_addr_t       multi_addr;
                    inet_addr_to_ipaddr(&if_addr, &imr->imr_interface);
                    inet_addr_to_ipaddr(&multi_addr, &imr->imr_multiaddr);

                    if (optname == IP_ADD_MEMBERSHIP) {
                        data->err = igmp_joingroup(&if_addr, &multi_addr);
                    } else {
                        data->err = igmp_leavegroup(&if_addr, &multi_addr);
                    }

                    if (data->err != ERR_OK) {
                        data->err = EADDRNOTAVAIL;
                    }
                } break;
#endif /* LWIP_IGMP */

                default:
                    LWIP_ASSERT("unhandled optname", 0);
                    break;
            } /* switch (optname) */

            break;

#if LWIP_TCP

        /* Level: IPPROTO_TCP */
        case IPPROTO_TCP:
            switch (optname) {
                case TCP_NODELAY:
                    if (*(int *)optval) {
                        tcp_nagle_disable(sock->conn->pcb.tcp);
                    } else {
                        tcp_nagle_enable(sock->conn->pcb.tcp);
                    }

                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_TCP, TCP_NODELAY) -> %s\n", s, (*(int *)optval) ? "on" : "off"));
                    break;

                case TCP_KEEPALIVE:
                    sock->conn->pcb.tcp->keep_idle = (u32_t)(*(int *)optval);
                    LWIP_DEBUGF(
                        SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_TCP, TCP_KEEPALIVE) -> %" U32_F "\n", s, sock->conn->pcb.tcp->keep_idle));
                    break;

#if LWIP_TCP_KEEPALIVE

                case TCP_KEEPIDLE:
                    sock->conn->pcb.tcp->keep_idle = 1000 * (u32_t)(*(int *)optval);
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_TCP, TCP_KEEPIDLE) -> %" U32_F "\n", s, sock->conn->pcb.tcp->keep_idle));
                    break;

                case TCP_KEEPINTVL:
                    sock->conn->pcb.tcp->keep_intvl = 1000 * (u32_t)(*(int *)optval);
                    LWIP_DEBUGF(
                        SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_TCP, TCP_KEEPINTVL) -> %" U32_F "\n", s, sock->conn->pcb.tcp->keep_intvl));
                    break;

                case TCP_KEEPCNT:
                    sock->conn->pcb.tcp->keep_cnt = (u32_t)(*(int *)optval);
                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_TCP, TCP_KEEPCNT) -> %" U32_F "\n", s, sock->conn->pcb.tcp->keep_cnt));
                    break;
#endif /* LWIP_TCP_KEEPALIVE */

                default:
                    LWIP_ASSERT("unhandled optname", 0);
                    break;
            } /* switch (optname) */

            break;
#endif /* LWIP_TCP*/
#if LWIP_UDP && LWIP_UDPLITE

        /* Level: IPPROTO_UDPLITE */
        case IPPROTO_UDPLITE:
            switch (optname) {
                case UDPLITE_SEND_CSCOV:
                    if ((*(int *)optval != 0) && ((*(int *)optval < 8) || (*(int *)optval > 0xffff))) {
                        /* don't allow illegal values! */
                        sock->conn->pcb.udp->chksum_len_tx = 8;
                    } else {
                        sock->conn->pcb.udp->chksum_len_tx = (u16_t) * (int *)optval;
                    }

                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_UDPLITE, UDPLITE_SEND_CSCOV) -> %d\n", s, (*(int *)optval)));
                    break;

                case UDPLITE_RECV_CSCOV:
                    if ((*(int *)optval != 0) && ((*(int *)optval < 8) || (*(int *)optval > 0xffff))) {
                        /* don't allow illegal values! */
                        sock->conn->pcb.udp->chksum_len_rx = 8;
                    } else {
                        sock->conn->pcb.udp->chksum_len_rx = (u16_t) * (int *)optval;
                    }

                    LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_setsockopt(%d, IPPROTO_UDPLITE, UDPLITE_RECV_CSCOV) -> %d\n", s, (*(int *)optval)));
                    break;

                default:
                    LWIP_ASSERT("unhandled optname", 0);
                    break;
            } /* switch (optname) */

            break;
#endif /* LWIP_UDP */

        default:
            LWIP_ASSERT("unhandled level", 0);
            break;
    } /* switch (level) */

    sys_sem_signal(&sock->conn->op_completed);
}

/**
 * @brief 实现有限的 ioctl 命令
 *
 * @details 支持 FIONREAD 与 FIONBIO：前者把接收缓冲中可读的字节数（含上次
 *          未读完的残留数据）写入 argp；后者根据 *argp 设置非阻塞标志。
 *
 * @param[in] s socket 索引
 * @param[in] cmd ioctl 命令
 * @param[in,out] argp FIONREAD 时为输出位置，FIONBIO 时为输入值
 *
 * @return 成功返回 0，失败返回 -1（ENOSYS 表示命令未实现）
 *
 * @note FIONREAD 以 u16_t 写入 argp，而 BSD 语义要求写入 int，调用者按
 *       int 读取会得到高位不确定的值，属代码现状，本批仅登记不改。
 */

int lwip_ioctl(int s, long cmd, void *argp)
{
    struct lwip_sock *sock = get_socket(s);
    u8_t              val;
#if LWIP_SO_RCVBUF
    u16_t buflen = 0;
    s16_t recv_avail;
#endif /* LWIP_SO_RCVBUF */

    if (!sock) {
        return -1;
    }

    switch (cmd) {
#if LWIP_SO_RCVBUF

        case FIONREAD:
            if (!argp) {
                sock_set_errno(sock, EINVAL);
                return -1;
            }

            SYS_ARCH_GET(sock->conn->recv_avail, recv_avail);

            if (recv_avail < 0) {
                recv_avail = 0;
            }

            *((u16_t *)argp) = (u16_t)recv_avail;

            /* Check if there is data left from the last recv operation. /maq 041215 */
            if (sock->lastdata) {
                struct pbuf *p = (struct pbuf *)sock->lastdata;

                if (netconn_type(sock->conn) != NETCONN_TCP) {
                    p = ((struct netbuf *)p)->p;
                }

                buflen = p->tot_len;
                buflen -= sock->lastoffset;

                *((u16_t *)argp) += buflen;
            }

            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_ioctl(%d, FIONREAD, %p) = %" U16_F "\n", s, argp, *((u16_t *)argp)));
            sock_set_errno(sock, 0);
            return 0;
#endif /* LWIP_SO_RCVBUF */

        case FIONBIO:
            val = 0;

            if (argp && *(u32_t *)argp) {
                val = 1;
            }

            netconn_set_nonblocking(sock->conn, val);
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_ioctl(%d, FIONBIO, %d)\n", s, val));
            sock_set_errno(sock, 0);
            return 0;

        default:
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_ioctl(%d, UNIMPL: 0x%lx, %p)\n", s, cmd, argp));
            sock_set_errno(sock, ENOSYS); /* not yet implemented */
            return -1;
    } /* switch (cmd) */
}

/**
 * @brief 最小实现的 fcntl
 *
 * @details 仅支持 F_GETFL 与 F_SETFL，且只识别 O_NONBLOCK 标志：F_GETFL
 *          返回当前非阻塞状态，F_SETFL 在 val 只含 O_NONBLOCK 时应用设置。
 *
 * @param[in] s socket 索引
 * @param[in] cmd 命令：F_GETFL 或 F_SETFL
 * @param[in] val F_SETFL 时的新标志值
 *
 * @return F_GETFL 返回 O_NONBLOCK 或 0；F_SETFL 成功返回 0；
 *         其他命令或参数非法返回 -1
 */
int lwip_fcntl(int s, int cmd, int val)
{
    struct lwip_sock *sock = get_socket(s);
    int               ret  = -1;

    if (!sock || !sock->conn) {
        return -1;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (cmd) {
        case F_GETFL:
            ret = netconn_is_nonblocking(sock->conn) ? O_NONBLOCK : 0;
            break;

        case F_SETFL:
            if ((val & ~O_NONBLOCK) == 0) {
                /* only O_NONBLOCK, all other bits are zero */
                netconn_set_nonblocking(sock->conn, val & O_NONBLOCK);
                ret = 0;
            }

            break;

        default:
            LWIP_DEBUGF(SOCKETS_DEBUG, ("lwip_fcntl(%d, UNIMPL: %d, %d)\n", s, cmd, val));
            break;
    }

    return ret;
}

#endif /* LWIP_SOCKET */
