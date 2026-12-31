/**
 * @file netbuf.c
 * @brief 网络缓冲区管理：在 pbuf 之上附带地址与端口信息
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

#include "lwip/memp.h"
#include "lwip/netbuf.h"

#include <libs/stringlib.h>

/**
 * @brief 从内存池分配并初始化一个 netbuf
 *
 * @details 新 netbuf 不包含任何 pbuf：p/ptr 置 NULL，地址置为任意地址，
 *          端口清零，并按配置初始化 checksum/receivin 相关字段。
 *
 * @return 成功返回新 netbuf 指针，内存池耗尽时返回 NULL
 */
struct netbuf *netbuf_new(void)
{
    struct netbuf *buf;

    buf = (struct netbuf *)memp_malloc(MEMP_NETBUF);

    if (buf != NULL) {
        buf->p   = NULL;
        buf->ptr = NULL;
        ip_addr_set_any(&buf->addr);
        buf->port = 0;
#if LWIP_NETBUF_RECVINFO || LWIP_CHECKSUM_ON_COPY
#if LWIP_CHECKSUM_ON_COPY
        buf->flags = 0;
#endif /* LWIP_CHECKSUM_ON_COPY */
        buf->toport_chksum = 0;
#if LWIP_NETBUF_RECVINFO
        ip_addr_set_any(&buf->toaddr);
#endif /* LWIP_NETBUF_RECVINFO */
#endif /* LWIP_NETBUF_RECVINFO || LWIP_CHECKSUM_ON_COPY */
        return buf;
    } else {
        return NULL;
    }
}

/**
 * @brief 释放 netbuf 及其持有的 pbuf
 *
 * @details buf 非空时先释放其 pbuf 链（若有），再把 netbuf 结构归还内存池；
 *          传入 NULL 时直接返回。
 *
 * @param[in] buf 由 netbuf_new() 分配的 netbuf，可为 NULL
 */
void netbuf_delete(struct netbuf *buf)
{
    if (buf != NULL) {
        if (buf->p != NULL) {
            pbuf_free(buf->p);
            buf->p = buf->ptr = NULL;
        }

        memp_free(MEMP_NETBUF, buf);
    }
}

/**
 * @brief 为 netbuf 分配一块 PBUF_RAM 类型的包缓冲
 *
 * @details 若 netbuf 已有 pbuf 则先释放，然后按 size 分配新的 pbuf，
 *          并把 buf->ptr 指向链首。
 *
 * @param[in,out] buf 目标 netbuf
 * @param[in] size 需要分配的负载字节数
 *
 * @return 成功返回 pbuf 负载区首地址，分配失败返回 NULL
 *
 * @note 调用者必须保证 size 能由单个 pbuf 容纳，否则仅触发
 *       "check that first pbuf can hold size" 断言，属代码现状，本批仅登记不改。
 */
void *netbuf_alloc(struct netbuf *buf, u16_t size)
{
    LWIP_ERROR("netbuf_alloc: invalid buf", (buf != NULL), return NULL;);

    /* Deallocate any previously allocated memory. */
    if (buf->p != NULL) {
        pbuf_free(buf->p);
    }

    buf->p = pbuf_alloc(PBUF_TRANSPORT, size, PBUF_RAM);

    if (buf->p == NULL) {
        return NULL;
    }

    LWIP_ASSERT("check that first pbuf can hold size", (buf->p->len >= size));
    buf->ptr = buf->p;
    return buf->p->payload;
}

/**
 * @brief 释放 netbuf 内部的包缓冲但保留 netbuf 结构
 *
 * @details 释放 buf->p 指向的 pbuf 链后把 p/ptr 置 NULL，
 *          以便复用该 netbuf 再次分配。
 *
 * @param[in,out] buf 目标 netbuf
 */
void netbuf_free(struct netbuf *buf)
{
    LWIP_ERROR("netbuf_free: invalid buf", (buf != NULL), return;);

    if (buf->p != NULL) {
        pbuf_free(buf->p);
    }

    buf->p = buf->ptr = NULL;
}

/**
 * @brief 让 netbuf 以 PBUF_REF 方式引用外部数据
 *
 * @details 释放原有 pbuf 后分配一个长度为 0 的 PBUF_REF pbuf，
 *          直接把 payload 指向 dataptr 并把 len/tot_len 置为 size。
 *
 * @param[in,out] buf 目标 netbuf
 * @param[in] dataptr 被引用的数据，调用期间必须保持有效
 * @param[in] size 数据长度
 *
 * @return ERR_OK 表示引用成功，ERR_MEM 表示 pbuf 分配失败，
 *         ERR_ARG 表示 buf 为 NULL
 *
 * @note 数据不会被复制，调用者需保证其在发送完成前不被修改或释放。
 */
err_t netbuf_ref(struct netbuf *buf, const void *dataptr, u16_t size)
{
    LWIP_ERROR("netbuf_ref: invalid buf", (buf != NULL), return ERR_ARG;);

    if (buf->p != NULL) {
        pbuf_free(buf->p);
    }

    buf->p = pbuf_alloc(PBUF_TRANSPORT, 0, PBUF_REF);

    if (buf->p == NULL) {
        buf->ptr = NULL;
        return ERR_MEM;
    }

    buf->p->payload = (void *)dataptr;
    buf->p->len = buf->p->tot_len = size;
    buf->ptr                      = buf->p;
    return ERR_OK;
}

/**
 * @brief 把 tail 的包缓冲链接到 head 之后
 *
 * @details 通过 pbuf_cat() 把 tail->p 接到 head->p 链尾，重置 head->ptr
 *          指向链首，并释放 tail 的 netbuf 结构（其 pbuf 已归入 head）。
 *
 * @param[in,out] head 链首 netbuf
 * @param[in] tail 被追加的 netbuf，函数返回后即被释放，不可再引用
 *
 * @note 仅校验 head/tail 非空，未校验两者的 p 成员；任一为 NULL 时会触发
 *       pbuf_cat() 内部断言或空指针访问，属代码现状，本批仅登记不改。
 */
void netbuf_chain(struct netbuf *head, struct netbuf *tail)
{
    LWIP_ERROR("netbuf_ref: invalid head", (head != NULL), return;);
    LWIP_ERROR("netbuf_chain: invalid tail", (tail != NULL), return;);
    pbuf_cat(head->p, tail->p);
    head->ptr = head->p;
    memp_free(MEMP_NETBUF, tail);
}

/**
 * @brief 获取 netbuf 当前分片的负载地址与长度
 *
 * @details 读取 buf->ptr 指向分片的 payload 与 len；不影响 netbuf 状态。
 *
 * @param[in] buf 目标 netbuf
 * @param[out] dataptr 用于返回当前分片负载地址
 * @param[out] len 用于返回当前分片长度
 *
 * @return ERR_OK 表示读取成功，ERR_BUF 表示当前无可用分片（ptr 为 NULL），
 *         ERR_ARG 表示入参非法
 */
err_t netbuf_data(struct netbuf *buf, void **dataptr, u16_t *len)
{
    LWIP_ERROR("netbuf_data: invalid buf", (buf != NULL), return ERR_ARG;);
    LWIP_ERROR("netbuf_data: invalid dataptr", (dataptr != NULL), return ERR_ARG;);
    LWIP_ERROR("netbuf_data: invalid len", (len != NULL), return ERR_ARG;);

    if (buf->ptr == NULL) {
        return ERR_BUF;
    }

    *dataptr = buf->ptr->payload;
    *len     = buf->ptr->len;
    return ERR_OK;
}

/**
 * @brief 把 netbuf 的当前分片指针移到下一个分片
 *
 * @param[in,out] buf 目标 netbuf
 *
 * @return -1 表示没有下一个分片；1 表示已移动且后续再无分片；
 *         0 表示已移动且后面还有分片
 *
 * @note 未检查 buf->ptr 是否为 NULL（例如 netbuf_ref() 分配失败后），
 *       此时会直接解引用空指针，属代码现状，本批仅登记不改。
 */
s8_t netbuf_next(struct netbuf *buf)
{
    LWIP_ERROR("netbuf_free: invalid buf", (buf != NULL), return -1;);

    if (buf->ptr->next == NULL) {
        return -1;
    }

    buf->ptr = buf->ptr->next;

    if (buf->ptr->next == NULL) {
        return 1;
    }

    return 0;
}

/**
 * @brief 把 netbuf 的当前分片指针复位到链首
 *
 * @details 令 buf->ptr = buf->p，使后续 netbuf_data() 重新从第一个分片开始读取。
 *
 * @param[in,out] buf 目标 netbuf
 */
void netbuf_first(struct netbuf *buf)
{
    LWIP_ERROR("netbuf_free: invalid buf", (buf != NULL), return;);
    buf->ptr = buf->p;
}

#endif /* LWIP_NETCONN */
