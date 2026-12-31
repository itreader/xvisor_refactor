/**
 * @file netdb.c
 * @brief 名称解析 API：gethostbyname 与 getaddrinfo 的实现
 *
 */

/*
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
 * Author: Simon Goldschmidt
 *
 */

#include "lwip/netdb.h"

#if LWIP_DNS && LWIP_SOCKET

#include "lwip/api.h"
#include "lwip/dns.h"
#include "lwip/err.h"
#include "lwip/ip_addr.h"
#include "lwip/mem.h"
#include "lwip/memp.h"

#include <stdlib.h>
#include <string.h>

/** helper struct for gethostbyname_r to access the char* buffer */
struct gethostbyname_r_helper {
    ip_addr_t *addr_list[2];
    ip_addr_t  addr;
    char      *aliases;
};

/** h_errno is exported in netdb.h for access by applications. */
#if LWIP_DNS_API_DECLARE_H_ERRNO
int h_errno;
#endif /* LWIP_DNS_API_DECLARE_H_ERRNO */

/** define "hostent" variables storage: 0 if we use a static (but unprotected)
 * set of variables for lwip_gethostbyname, 1 if we use a local storage */
#ifndef LWIP_DNS_API_HOSTENT_STORAGE
#define LWIP_DNS_API_HOSTENT_STORAGE 0
#endif

/** define "hostent" variables storage */
#if LWIP_DNS_API_HOSTENT_STORAGE
#define HOSTENT_STORAGE
#else
#define HOSTENT_STORAGE static
#endif /* LWIP_DNS_API_STATIC_HOSTENT */

/**
 * @brief 同步解析主机名，返回 hostent 形式的地址信息
 *
 * @details 通过 netconn_gethostbyname() 查询地址；由于 DNS 接口限制，
 *          结果中只包含一个 AF_INET 地址。失败时把全局 h_errno 置为
 *          HOST_NOT_FOUND 并返回 NULL。
 *
 * @param[in] name 待解析的主机名
 *
 * @return 成功返回 hostent 指针（h_name 直接指向入参 name），失败返回 NULL
 *
 * @note 未开启 LWIP_DNS_API_HOSTENT_STORAGE 时 hostent 存放在静态变量中，
 *       多次调用会互相覆盖，且并发调用不是线程安全的。
 */
struct hostent *lwip_gethostbyname(const char *name)
{
    err_t     err;
    ip_addr_t addr;

    /* buffer variables for lwip_gethostbyname() */
    HOSTENT_STORAGE struct hostent s_hostent;
    HOSTENT_STORAGE char          *s_aliases;
    HOSTENT_STORAGE ip_addr_t      s_hostent_addr;
    HOSTENT_STORAGE ip_addr_t     *s_phostent_addr[2];

    /* query host IP address */
    err = netconn_gethostbyname(name, &addr);

    if (err != ERR_OK) {
        LWIP_DEBUGF(DNS_DEBUG, ("lwip_gethostbyname(%s) failed, err=%d\n", name, err));
        h_errno = HOST_NOT_FOUND;
        return NULL;
    }

    /* fill hostent */
    s_hostent_addr        = addr;
    s_phostent_addr[0]    = &s_hostent_addr;
    s_phostent_addr[1]    = NULL;
    s_hostent.h_name      = (char *)name;
    s_hostent.h_aliases   = &s_aliases;
    s_hostent.h_addrtype  = AF_INET;
    s_hostent.h_length    = sizeof(ip_addr_t);
    s_hostent.h_addr_list = (char **)&s_phostent_addr;

#if DNS_DEBUG
    /* dump hostent */
    LWIP_DEBUGF(DNS_DEBUG, ("hostent.h_name           == %s\n", s_hostent.h_name));
    LWIP_DEBUGF(DNS_DEBUG, ("hostent.h_aliases        == %p\n", s_hostent.h_aliases));

    if (s_hostent.h_aliases != NULL) {
        u8_t idx;

        for (idx = 0; s_hostent.h_aliases[idx]; idx++) {
            LWIP_DEBUGF(DNS_DEBUG, ("hostent.h_aliases[%i]->   == %p\n", idx, s_hostent.h_aliases[idx]));
            LWIP_DEBUGF(DNS_DEBUG, ("hostent.h_aliases[%i]->   == %s\n", idx, s_hostent.h_aliases[idx]));
        }
    }

    LWIP_DEBUGF(DNS_DEBUG, ("hostent.h_addrtype       == %d\n", s_hostent.h_addrtype));
    LWIP_DEBUGF(DNS_DEBUG, ("hostent.h_length         == %d\n", s_hostent.h_length));
    LWIP_DEBUGF(DNS_DEBUG, ("hostent.h_addr_list      == %p\n", s_hostent.h_addr_list));

    if (s_hostent.h_addr_list != NULL) {
        u8_t idx;

        for (idx = 0; s_hostent.h_addr_list[idx]; idx++) {
            LWIP_DEBUGF(DNS_DEBUG, ("hostent.h_addr_list[%i]   == %p\n", idx, s_hostent.h_addr_list[idx]));
            LWIP_DEBUGF(DNS_DEBUG, ("hostent.h_addr_list[%i]-> == %s\n", idx, ip_ntoa((ip_addr_t *)s_hostent.h_addr_list[idx])));
        }
    }

#endif /* DNS_DEBUG */

#if LWIP_DNS_API_HOSTENT_STORAGE
    /* this function should return the "per-thread" hostent after copy from s_hostent */
    return sys_thread_hostent(&s_hostent);
#else
    return &s_hostent;
#endif /* LWIP_DNS_API_HOSTENT_STORAGE */
}

/**
 * @brief lwip_gethostbyname() 的可重入版本
 *
 * @details 在调用者提供的 buf 中依次放置 gethostbyname_r_helper 与主机名副本，
 *          用它们填充 ret 并把 *result 指向 ret；出错时 *result 置 NULL。
 *          辅助结构与主机名所需空间按 MEM_ALIGNMENT 预留了对齐余量。
 *
 * @param[in] name 待解析的主机名
 * @param[out] ret 调用者预分配的 hostent，用于存放结果
 * @param[in] buf 调用者预分配的附加数据缓冲区
 * @param[in] buflen buf 的字节数
 * @param[out] result 成功时指向 ret，失败时置 NULL
 * @param[out] h_errnop 用于返回错误码；为 NULL 时错误码写入局部变量后丢弃
 *
 * @return 成功返回 0，失败返回 -1 并在 *h_errnop 中给出 EINVAL、
 *         ERANGE 或 HOST_NOT_FOUND
 */
int lwip_gethostbyname_r(const char *name, struct hostent *ret, char *buf, size_t buflen, struct hostent **result, int *h_errnop)
{
    err_t                          err;
    struct gethostbyname_r_helper *h;
    char                          *hostname;
    size_t                         namelen;
    int                            lh_errno;

    if (h_errnop == NULL) {
        /* ensure h_errnop is never NULL */
        h_errnop = &lh_errno;
    }

    if (result == NULL) {
        /* not all arguments given */
        *h_errnop = EINVAL;
        return -1;
    }

    /* first thing to do: set *result to nothing */
    *result = NULL;

    if ((name == NULL) || (ret == NULL) || (buf == NULL)) {
        /* not all arguments given */
        *h_errnop = EINVAL;
        return -1;
    }

    namelen = strlen(name);

    if (buflen < (sizeof(struct gethostbyname_r_helper) + namelen + 1 + (MEM_ALIGNMENT - 1))) {
        /* buf can't hold the data needed + a copy of name */
        *h_errnop = ERANGE;
        return -1;
    }

    h        = (struct gethostbyname_r_helper *)LWIP_MEM_ALIGN(buf);
    hostname = ((char *)h) + sizeof(struct gethostbyname_r_helper);

    /* query host IP address */
    err      = netconn_gethostbyname(name, &h->addr);

    if (err != ERR_OK) {
        LWIP_DEBUGF(DNS_DEBUG, ("lwip_gethostbyname(%s) failed, err=%d\n", name, err));
        *h_errnop = HOST_NOT_FOUND;
        return -1;
    }

    /* copy the hostname into buf */
    MEMCPY(hostname, name, namelen);
    hostname[namelen] = 0;

    /* fill hostent */
    h->addr_list[0]   = &h->addr;
    h->addr_list[1]   = NULL;
    h->aliases        = NULL;
    ret->h_name       = hostname;
    ret->h_aliases    = &h->aliases;
    ret->h_addrtype   = AF_INET;
    ret->h_length     = sizeof(ip_addr_t);
    ret->h_addr_list  = (char **)&h->addr_list;

    /* set result != NULL */
    *result           = ret;

    /* return success */
    return 0;
}

/**
 * @brief 释放 lwip_getaddrinfo() 返回的地址链表
 *
 * @details 沿 ai_next 遍历整条链表，把每个节点归还 MEMP_NETDB 内存池；
 *          节点及其附加数据由同一次内存池分配获得，无需单独释放。
 *
 * @param[in] ai 待释放的链表首节点，可为 NULL
 */
void lwip_freeaddrinfo(struct addrinfo *ai)
{
    struct addrinfo *next;

    while (ai != NULL) {
        next = ai->ai_next;
        memp_free(MEMP_NETDB, ai);
        ai = next;
    }
}

/**
 * @brief 把主机名/服务名解析为 socket 地址信息链表
 *
 * @details 服务名只接受十进制端口号；主机名为 NULL 时使用环回地址。
 *          从 MEMP_NETDB 一次性分配 addrinfo、sockaddr_in 与主机名副本，
 *          结果需由 lwip_freeaddrinfo() 释放。hints 仅用于复制
 *          ai_socktype 与 ai_protocol。
 *
 * @param[in] nodename 主机名或地址字符串，可为 NULL 表示本地地址
 * @param[in] servname 端口号字符串，可为 NULL
 * @param[in] hints 提示信息，可为 NULL
 * @param[out] res 成功时存放结果链表首节点，失败时置 NULL
 *
 * @return 成功返回 0，失败返回 EAI_FAIL、EAI_NONAME、EAI_SERVICE 或 EAI_MEMORY
 *
 * @note 总长度仅靠 LWIP_ASSERT 约束不超过 NETDB_ELEM_SIZE；关闭断言时
 *       nodename 过长会导致 memset 越界写内存池元素，属代码现状，本批仅登记不改。
 */
int lwip_getaddrinfo(const char *nodename, const char *servname, const struct addrinfo *hints, struct addrinfo **res)
{
    err_t               err;
    ip_addr_t           addr;
    struct addrinfo    *ai;
    struct sockaddr_in *sa      = NULL;
    int                 port_nr = 0;
    size_t              total_size;
    size_t              namelen = 0;

    if (res == NULL) {
        return EAI_FAIL;
    }

    *res = NULL;

    if ((nodename == NULL) && (servname == NULL)) {
        return EAI_NONAME;
    }

    if (servname != NULL) {
        /* service name specified: convert to port number
         * @todo?: currently, only ASCII integers (port numbers) are supported! */
        port_nr = atoi(servname);

        if ((port_nr <= 0) || (port_nr > 0xffff)) {
            return EAI_SERVICE;
        }
    }

    if (nodename != NULL) {
        /* service location specified, try to resolve */
        err = netconn_gethostbyname(nodename, &addr);

        if (err != ERR_OK) {
            return EAI_FAIL;
        }
    } else {
        /* service location specified, use loopback address */
        ip_addr_set_loopback(&addr);
    }

    total_size = sizeof(struct addrinfo) + sizeof(struct sockaddr_in);

    if (nodename != NULL) {
        namelen = strlen(nodename);
        LWIP_ASSERT("namelen is too long", (namelen + 1) <= (mem_size_t)-1);
        total_size += namelen + 1;
    }

    /* If this fails, please report to lwip-devel! :-) */
    LWIP_ASSERT("total_size <= NETDB_ELEM_SIZE: please report this!", total_size <= NETDB_ELEM_SIZE);
    ai = (struct addrinfo *)memp_malloc(MEMP_NETDB);

    if (ai == NULL) {
        goto memerr;
    }

    memset(ai, 0, total_size);
    sa = (struct sockaddr_in *)((u8_t *)ai + sizeof(struct addrinfo));
    /* set up sockaddr */
    inet_addr_from_ipaddr(&sa->sin_addr, &addr);
    sa->sin_family = AF_INET;
    sa->sin_len    = sizeof(struct sockaddr_in);
    sa->sin_port   = htons((u16_t)port_nr);

    /* set up addrinfo */
    ai->ai_family  = AF_INET;

    if (hints != NULL) {
        /* copy socktype & protocol from hints if specified */
        ai->ai_socktype = hints->ai_socktype;
        ai->ai_protocol = hints->ai_protocol;
    }

    if (nodename != NULL) {
        /* copy nodename to canonname if specified */
        ai->ai_canonname = ((char *)ai + sizeof(struct addrinfo) + sizeof(struct sockaddr_in));
        MEMCPY(ai->ai_canonname, nodename, namelen);
        ai->ai_canonname[namelen] = 0;
    }

    ai->ai_addrlen = sizeof(struct sockaddr_in);
    ai->ai_addr    = (struct sockaddr *)sa;

    *res           = ai;

    return 0;
memerr:

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ai != NULL) {
        memp_free(MEMP_NETDB, ai);
    }

    return EAI_MEMORY;
}

#endif /* LWIP_DNS && LWIP_SOCKET */
