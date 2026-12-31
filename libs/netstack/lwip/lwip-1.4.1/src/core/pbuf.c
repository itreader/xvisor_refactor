/**
 * @file pbuf.c
 * @brief 报文缓冲区（pbuf）管理实现。
 *
 * Packet buffer management
 *
 * Packets are built from the pbuf data structure. It supports dynamic
 * memory allocation for packet contents or can reference externally
 * managed packet contents both in RAM and ROM. Quick allocation for
 * incoming packets is provided through pools with fixed sized pbufs.
 *
 * A packet may span over multiple pbufs, chained as a singly linked
 * list. This is called a "pbuf chain".
 *
 * Multiple packets may be queued, also using this singly linked list.
 * This is called a "packet queue".
 *
 * So, a packet queue consists of one or more pbuf chains, each of
 * which consist of one or more pbufs. CURRENTLY, PACKET QUEUES ARE
 * NOT SUPPORTED!!! Use helper structs to queue multiple packets.
 *
 * The differences between a pbuf chain and a packet queue are very
 * precise but subtle.
 *
 * The last pbuf of a packet has a ->tot_len field that equals the
 * ->len field. It can be found by traversing the list. If the last
 * pbuf of a packet has a ->next field other than NULL, more packets
 * are on the queue.
 *
 * Therefore, looping through a pbuf of a single packet, has an
 * loop end condition (tot_len == p->len), NOT (next == NULL).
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

#include "arch/perf.h"
#include "lwip/def.h"
#include "lwip/mem.h"
#include "lwip/memp.h"
#include "lwip/pbuf.h"
#include "lwip/stats.h"
#include "lwip/sys.h"
#if LWIP_TCP && TCP_QUEUE_OOSEQ
#include "lwip/tcp_impl.h"
#endif
#if LWIP_CHECKSUM_ON_COPY
#include "lwip/inet_chksum.h"
#endif

#include <libs/stringlib.h>

#define SIZEOF_STRUCT_PBUF        LWIP_MEM_ALIGN_SIZE(sizeof(struct pbuf))
/* Since the pool is created in memp, PBUF_POOL_BUFSIZE will be automatically
   aligned there. Therefore, PBUF_POOL_BUFSIZE_ALIGNED can be used here. */
#define PBUF_POOL_BUFSIZE_ALIGNED LWIP_MEM_ALIGN_SIZE(PBUF_POOL_BUFSIZE)

#if !LWIP_TCP || !TCP_QUEUE_OOSEQ || !PBUF_POOL_FREE_OOSEQ
#define PBUF_POOL_IS_EMPTY()
#else /* !LWIP_TCP || !TCP_QUEUE_OOSEQ || !PBUF_POOL_FREE_OOSEQ */

#if !NO_SYS
#ifndef PBUF_POOL_FREE_OOSEQ_QUEUE_CALL
#include "lwip/tcpip.h"
#define PBUF_POOL_FREE_OOSEQ_QUEUE_CALL()                                                                                                            \
    do {                                                                                                                                             \
        if (tcpip_callback_with_block(pbuf_free_ooseq_callback, NULL, 0) != ERR_OK) {                                                                \
            SYS_ARCH_PROTECT(old_level);                                                                                                             \
            pbuf_free_ooseq_pending = 0;                                                                                                             \
            SYS_ARCH_UNPROTECT(old_level);                                                                                                           \
        }                                                                                                                                            \
    } while (0)
#endif /* PBUF_POOL_FREE_OOSEQ_QUEUE_CALL */
#endif /* !NO_SYS */

volatile u8_t pbuf_free_ooseq_pending;
#define PBUF_POOL_IS_EMPTY() pbuf_pool_is_empty()

/**
 * Attempt to reclaim some memory from queued out-of-sequence TCP segments
 * if we run out of pool pbufs. It's better to give priority to new packets
 * if we're running out.
 *
 * This must be done in the correct thread context therefore this function
 * can only be used with NO_SYS=0 and through tcpip_callback.
 */
#if !NO_SYS
static
#endif /* !NO_SYS */

    /**
     * @brief 释放某一个 TCP 控制块缓存的乱序段，以回收 pbuf。
     *
     * @details 先清除 pbuf_free_ooseq_pending 标志（SYS_ARCH 保护），然后遍历
     *          tcp_active_pcbs，找到第一个 ooseq 非空的 pcb，调用 tcp_segs_free()
     *          释放其乱序队列并置空，随即返回（每次只回收一个 pcb）。该函数必须
     *          在协议栈线程上下文中执行，非 NO_SYS 模式下只能经 tcpip_callback
     *          调用。
     */
    void
    pbuf_free_ooseq(void)
{
    struct tcp_pcb *pcb;
    SYS_ARCH_DECL_PROTECT(old_level);

    SYS_ARCH_PROTECT(old_level);
    pbuf_free_ooseq_pending = 0;
    SYS_ARCH_UNPROTECT(old_level);

    for (pcb = tcp_active_pcbs; NULL != pcb; pcb = pcb->next) {
        if (NULL != pcb->ooseq) {
            /** Free the ooseq pbufs of one PCB only */
            LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_free_ooseq: freeing out-of-sequence pbufs\n"));
            tcp_segs_free(pcb->ooseq);
            pcb->ooseq = NULL;
            return;
        }
    }
}

#if !NO_SYS
/**
 * @brief tcpip 超时/回调封装：调用 pbuf_free_ooseq()。
 *
 * @details 仅在非 NO_SYS 模式下编译，作为 tcpip 回调在协议栈线程上下文中
 *          释放乱序 TCP 段占用的 pbuf。
 *
 * @param[in] arg 未使用
 */
static void pbuf_free_ooseq_callback(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    pbuf_free_ooseq();
}
#endif /* !NO_SYS */

/**
 * @brief 在 pbuf 池耗尽时请求释放乱序 TCP 段占用的 pbuf。
 *
 * @details 置位 pbuf_free_ooseq_pending；若配置了
 *          PBUF_POOL_FREE_OOSEQ_QUEUE_CALL，则在 pending 由 0 变 1 时通过该
 *          宏把 pbuf_free_ooseq_callback 排入 tcpip 消息队列；否则仅置标志，
 *          由主循环稍后处理。整个模块未启用乱序队列回收时该函数为空。
 */
static void pbuf_pool_is_empty(void)
{
#ifndef PBUF_POOL_FREE_OOSEQ_QUEUE_CALL
    SYS_ARCH_DECL_PROTECT(old_level);
    SYS_ARCH_PROTECT(old_level);
    pbuf_free_ooseq_pending = 1;
    SYS_ARCH_UNPROTECT(old_level);
#else  /* PBUF_POOL_FREE_OOSEQ_QUEUE_CALL */
    u8_t queued;
    SYS_ARCH_DECL_PROTECT(old_level);
    SYS_ARCH_PROTECT(old_level);
    queued                  = pbuf_free_ooseq_pending;
    pbuf_free_ooseq_pending = 1;
    SYS_ARCH_UNPROTECT(old_level);

    if (!queued) {
        /* queue a call to pbuf_free_ooseq if not already queued */
        PBUF_POOL_FREE_OOSEQ_QUEUE_CALL();
    }

#endif /* PBUF_POOL_FREE_OOSEQ_QUEUE_CALL */
}
#endif /* !LWIP_TCP || !TCP_QUEUE_OOSEQ || !PBUF_POOL_FREE_OOSEQ */

/**
 * @brief 按指定的层、长度和类型分配 pbuf。
 *
 * @details 先根据 layer 计算需要预留的协议头空间：PBUF_TRANSPORT 预留链路 +
 *          IP + 传输层头，PBUF_IP 预留链路 + IP 头，PBUF_LINK 预留链路头，
 *          PBUF_RAW 不预留。然后按 type 分配：
 *          - PBUF_POOL：从 MEMP_PBUF_POOL 池分配首块，并按剩余长度继续分配后
 *            续块组成 pbuf 链，每块长度取池块大小与剩余长度的较小值；
 *            某块分配失败时释放已分配的链并返回 NULL。
 *          - PBUF_RAM：用 mem_malloc() 一次分配结构体、头空间和负载。
 *          - PBUF_ROM/PBUF_REF：只从 MEMP_PBUF 池分配 pbuf 结构，payload 由
 *            调用者随后设置。
 *          所有类型的 ref 均初始化为 1、flags 清零。
 *
 * @param[in] layer  决定预留多少协议头空间
 * @param[in] length pbuf 负载长度
 * @param[in] type   分配方式：PBUF_RAM、PBUF_ROM、PBUF_REF 或 PBUF_POOL
 *
 * @return 分配到的 pbuf；PBUF_POOL 可能返回一条链的首块；失败返回 NULL
 */
struct pbuf *pbuf_alloc(pbuf_layer layer, u16_t length, pbuf_type type)
{
    struct pbuf *p, *q, *r;
    u16_t        offset;
    s32_t        rem_len; /* remaining length */
    LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_alloc(length=%" U16_F ")\n", length));

    /* determine header offset */
    switch (layer) {
        case PBUF_TRANSPORT:
            /* add room for transport (often TCP) layer header */
            offset = PBUF_LINK_HLEN + PBUF_IP_HLEN + PBUF_TRANSPORT_HLEN;
            break;

        case PBUF_IP:
            /* add room for IP layer header */
            offset = PBUF_LINK_HLEN + PBUF_IP_HLEN;
            break;

        case PBUF_LINK:
            /* add room for link layer header */
            offset = PBUF_LINK_HLEN;
            break;

        case PBUF_RAW:
            offset = 0;
            break;

        default:
            LWIP_ASSERT("pbuf_alloc: bad pbuf layer", 0);
            return NULL;
    }

    switch (type) {
        case PBUF_POOL:
            /* allocate head of pbuf chain into p */
            p = (struct pbuf *)memp_malloc(MEMP_PBUF_POOL);
            LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_alloc: allocated pbuf %p\n", (void *)p));

            if (p == NULL) {
                PBUF_POOL_IS_EMPTY();
                return NULL;
            }

            p->type    = type;
            p->next    = NULL;

            /* make the payload pointer point 'offset' bytes into pbuf data memory */
            p->payload = LWIP_MEM_ALIGN((void *)((u8_t *)p + (SIZEOF_STRUCT_PBUF + offset)));
            LWIP_ASSERT("pbuf_alloc: pbuf p->payload properly aligned", ((mem_ptr_t)p->payload % MEM_ALIGNMENT) == 0);
            /* the total length of the pbuf chain is the requested size */
            p->tot_len = length;
            /* set the length of the first pbuf in the chain */
            p->len     = LWIP_MIN(length, PBUF_POOL_BUFSIZE_ALIGNED - LWIP_MEM_ALIGN_SIZE(offset));
            LWIP_ASSERT(
                "check p->payload + p->len does not overflow pbuf",
                ((u8_t *)p->payload + p->len <= (u8_t *)p + SIZEOF_STRUCT_PBUF + PBUF_POOL_BUFSIZE_ALIGNED));
            LWIP_ASSERT("PBUF_POOL_BUFSIZE must be bigger than MEM_ALIGNMENT", (PBUF_POOL_BUFSIZE_ALIGNED - LWIP_MEM_ALIGN_SIZE(offset)) > 0);
            /* set reference count (needed here in case we fail) */
            p->ref  = 1;

            /* now allocate the tail of the pbuf chain */

            /* remember first pbuf for linkage in next iteration */
            r       = p;
            /* remaining length to be allocated */
            rem_len = length - p->len;

            /* any remaining pbufs to be allocated? */
            while (rem_len > 0) {
                q = (struct pbuf *)memp_malloc(MEMP_PBUF_POOL);

                if (q == NULL) {
                    PBUF_POOL_IS_EMPTY();
                    /* free chain so far allocated */
                    pbuf_free(p);
                    /* bail out unsuccesfully */
                    return NULL;
                }

                q->type  = type;
                q->flags = 0;
                q->next  = NULL;
                /* make previous pbuf point to this pbuf */
                r->next  = q;
                /* set total length of this pbuf and next in chain */
                LWIP_ASSERT("rem_len < max_u16_t", rem_len < 0xffff);
                q->tot_len = (u16_t)rem_len;
                /* this pbuf length is pool size, unless smaller sized tail */
                q->len     = LWIP_MIN((u16_t)rem_len, PBUF_POOL_BUFSIZE_ALIGNED);
                q->payload = (void *)((u8_t *)q + SIZEOF_STRUCT_PBUF);
                LWIP_ASSERT("pbuf_alloc: pbuf q->payload properly aligned", ((mem_ptr_t)q->payload % MEM_ALIGNMENT) == 0);
                LWIP_ASSERT(
                    "check p->payload + p->len does not overflow pbuf",
                    ((u8_t *)p->payload + p->len <= (u8_t *)p + SIZEOF_STRUCT_PBUF + PBUF_POOL_BUFSIZE_ALIGNED));
                q->ref = 1;
                /* calculate remaining length to be allocated */
                rem_len -= q->len;
                /* remember this pbuf for linkage in next iteration */
                r = q;
            }

            /* end of chain */
            /*r->next = NULL;*/

            break;

        case PBUF_RAM:
            /* If pbuf is to be allocated in RAM, allocate memory for it. */
            p = (struct pbuf *)mem_malloc(LWIP_MEM_ALIGN_SIZE(SIZEOF_STRUCT_PBUF + offset) + LWIP_MEM_ALIGN_SIZE(length));

            if (p == NULL) {
                return NULL;
            }

            /* Set up internal structure of the pbuf. */
            p->payload = LWIP_MEM_ALIGN((void *)((u8_t *)p + SIZEOF_STRUCT_PBUF + offset));
            p->len = p->tot_len = length;
            p->next             = NULL;
            p->type             = type;

            LWIP_ASSERT("pbuf_alloc: pbuf->payload properly aligned", ((mem_ptr_t)p->payload % MEM_ALIGNMENT) == 0);
            break;

        /* pbuf references existing (non-volatile static constant) ROM payload? */
        case PBUF_ROM:

        /* pbuf references existing (externally allocated) RAM payload? */
        case PBUF_REF:
            /* only allocate memory for the pbuf structure */
            p = (struct pbuf *)memp_malloc(MEMP_PBUF);

            if (p == NULL) {
                LWIP_DEBUGF(
                    PBUF_DEBUG | LWIP_DBG_LEVEL_SERIOUS,
                    ("pbuf_alloc: Could not allocate MEMP_PBUF for PBUF_%s.\n", (type == PBUF_ROM) ? "ROM" : "REF"));
                return NULL;
            }

            /* caller must set this field properly, afterwards */
            p->payload = NULL;
            p->len = p->tot_len = length;
            p->next             = NULL;
            p->type             = type;
            break;

        default:
            LWIP_ASSERT("pbuf_alloc: erroneous type", 0);
            return NULL;
    }

    /* set reference count */
    p->ref   = 1;
    /* set flags */
    p->flags = 0;
    LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_alloc(length=%" U16_F ") == %p\n", length, (void *)p));
    return p;
}

#if LWIP_SUPPORT_CUSTOM_PBUF
/**
 * @brief 初始化一个由调用者预先分配的自定义 pbuf。
 *
 * @details 不分配任何内存，只按 layer 计算头部偏移并填充已分配的
 *          struct pbuf_custom：检查 payload_mem 是否足以容纳对齐后的头空间
 *          加负载，payload 指向 payload_mem 偏移处（payload_mem 为 NULL 时
 *          置 NULL），置位 PBUF_FLAG_IS_CUSTOM，len/tot_len/type/ref 初始化。
 *
 * @param[in]  l               决定预留多少协议头空间
 * @param[in]  length          pbuf 负载长度
 * @param[in]  type            pbuf 类型，仅用于后续按类型处理
 * @param[out] p               待初始化的自定义 pbuf
 * @param[in]  payload_mem     存放头与负载的缓冲区，可为 NULL
 * @param[in]  payload_mem_len payload_mem 的字节长度
 *
 * @return 初始化后的 pbuf（即 &p->pbuf）；缓冲区不够大或 layer 非法时返回
 *         NULL
 */
struct pbuf *pbuf_alloced_custom(pbuf_layer l, u16_t length, pbuf_type type, struct pbuf_custom *p, void *payload_mem, u16_t payload_mem_len)
{
    u16_t offset;
    LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_alloced_custom(length=%" U16_F ")\n", length));

    /* determine header offset */
    switch (l) {
        case PBUF_TRANSPORT:
            /* add room for transport (often TCP) layer header */
            offset = PBUF_LINK_HLEN + PBUF_IP_HLEN + PBUF_TRANSPORT_HLEN;
            break;

        case PBUF_IP:
            /* add room for IP layer header */
            offset = PBUF_LINK_HLEN + PBUF_IP_HLEN;
            break;

        case PBUF_LINK:
            /* add room for link layer header */
            offset = PBUF_LINK_HLEN;
            break;

        case PBUF_RAW:
            offset = 0;
            break;

        default:
            LWIP_ASSERT("pbuf_alloced_custom: bad pbuf layer", 0);
            return NULL;
    }

    if (LWIP_MEM_ALIGN_SIZE(offset) + length > payload_mem_len) {
        LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_LEVEL_WARNING, ("pbuf_alloced_custom(length=%" U16_F ") buffer too short\n", length));
        return NULL;
    }

    p->pbuf.next = NULL;

    if (payload_mem != NULL) {
        p->pbuf.payload = (u8_t *)payload_mem + LWIP_MEM_ALIGN_SIZE(offset);
    } else {
        p->pbuf.payload = NULL;
    }

    p->pbuf.flags = PBUF_FLAG_IS_CUSTOM;
    p->pbuf.len = p->pbuf.tot_len = length;
    p->pbuf.type                  = type;
    p->pbuf.ref                   = 1;
    return &p->pbuf;
}
#endif /* LWIP_SUPPORT_CUSTOM_PBUF */

/**
 * @brief 把 pbuf 链收缩到指定长度。
 *
 * @details 新长度不小于当前 tot_len 时直接返回（本函数不能扩大 pbuf）。否则
 *          逐块减去多余长度并更新 tot_len，定位到新的最后一块：若该块是
 *          PBUF_RAM 且长度变化，则用 mem_trim() 缩小其内存；随后更新
 *          len/tot_len，释放链上剩余的 pbuf，并把最后一块的 next 置 NULL。
 *          对 PBUF_ROM/PBUF_REF 只调整长度字段。
 *
 * @param[in,out] p       要收缩的 pbuf 链
 * @param[in]     new_len 期望的新长度
 *
 * @note 不得对报文队列调用；名字虽为 realloc，但不能增大 pbuf。
 */
void pbuf_realloc(struct pbuf *p, u16_t new_len)
{
    struct pbuf *q;
    u16_t        rem_len; /* remaining length */
    s32_t        grow;

    LWIP_ASSERT("pbuf_realloc: p != NULL", p != NULL);
    LWIP_ASSERT("pbuf_realloc: sane p->type", p->type == PBUF_POOL || p->type == PBUF_ROM || p->type == PBUF_RAM || p->type == PBUF_REF);

    /* desired length larger than current length? */
    if (new_len >= p->tot_len) {
        /* enlarging not yet supported */
        return;
    }

    /* the pbuf chain grows by (new_len - p->tot_len) bytes
     * (which may be negative in case of shrinking) */
    grow    = new_len - p->tot_len;

    /* first, step over any pbufs that should remain in the chain */
    rem_len = new_len;
    q       = p;

    /* should this pbuf be kept? */
    while (rem_len > q->len) {
        /* decrease remaining length by pbuf length */
        rem_len -= q->len;
        /* decrease total length indicator */
        LWIP_ASSERT("grow < max_u16_t", grow < 0xffff);
        q->tot_len += (u16_t)grow;
        /* proceed to next pbuf in chain */
        q = q->next;
        LWIP_ASSERT("pbuf_realloc: q != NULL", q != NULL);
    }

    /* we have now reached the new last pbuf (in q) */
    /* rem_len == desired length for pbuf q */

    /* shrink allocated memory for PBUF_RAM */
    /* (other types merely adjust their length fields */
    if ((q->type == PBUF_RAM) && (rem_len != q->len)) {
        /* reallocate and adjust the length of the pbuf that will be split */
        q = (struct pbuf *)mem_trim(q, (u16_t)((u8_t *)q->payload - (u8_t *)q) + rem_len);
        LWIP_ASSERT("mem_trim returned q == NULL", q != NULL);
    }

    /* adjust length fields for new last pbuf */
    q->len     = rem_len;
    q->tot_len = q->len;

    /* any remaining pbufs in chain? */
    if (q->next != NULL) {
        /* free remaining pbufs in chain */
        pbuf_free(q->next);
    }

    /* q is last packet in chain */
    q->next = NULL;
}

/**
 * @brief 调整 payload 指针以在数据前隐藏或显露协议头空间。
 *
 * @details header_size_increment 为正时在 payload 前新增空间（payload 前移、
 *          len/tot_len 增大）；为负时移除前部空间（payload 后移、len/tot_len
 *          减小）。PBUF_RAM/PBUF_POOL 会检查新 payload 不得越过 pbuf 结构体
 *          末尾；PBUF_ROM/PBUF_REF 只允许缩小（隐藏头部），不允许扩大。增量
 *          为 0 时直接返回成功。
 *
 * @param[in,out] p                    要调整的 pbuf
 * @param[in]     header_size_increment 头部空间增量，可为负
 *
 * @return 0 表示成功，非 0 表示失败（空间不足或类型不支持）
 */
u8_t pbuf_header(struct pbuf *p, s16_t header_size_increment)
{
    u16_t type;
    void *payload;
    u16_t increment_magnitude;

    LWIP_ASSERT("p != NULL", p != NULL);

    if ((header_size_increment == 0) || (p == NULL)) {
        return 0;
    }

    if (header_size_increment < 0) {
        increment_magnitude = -header_size_increment;
        /* Check that we aren't going to move off the end of the pbuf */
        LWIP_ERROR("increment_magnitude <= p->len", (increment_magnitude <= p->len), return 1;);
    } else {
        increment_magnitude = header_size_increment;
#if 0
        /* Can't assert these as some callers speculatively call
             pbuf_header() to see if it's OK.  Will return 1 below instead. */
        /* Check that we've got the correct type of pbuf to work with */
        LWIP_ASSERT("p->type == PBUF_RAM || p->type == PBUF_POOL",
                    p->type == PBUF_RAM || p->type == PBUF_POOL);
        /* Check that we aren't going to move off the beginning of the pbuf */
        LWIP_ASSERT("p->payload - increment_magnitude >= p + SIZEOF_STRUCT_PBUF",
                    (u8_t *)p->payload - increment_magnitude >= (u8_t *)p + SIZEOF_STRUCT_PBUF);
#endif
    }

    type    = p->type;
    /* remember current payload pointer */
    payload = p->payload;

    /* pbuf types containing payloads? */
    if (type == PBUF_RAM || type == PBUF_POOL) {
        /* set new payload pointer */
        p->payload = (u8_t *)p->payload - header_size_increment;

        /* boundary check fails? */
        if ((u8_t *)p->payload < (u8_t *)p + SIZEOF_STRUCT_PBUF) {
            LWIP_DEBUGF(
                PBUF_DEBUG | LWIP_DBG_LEVEL_SERIOUS,
                ("pbuf_header: failed as %p < %p (not enough space for new header size)\n", (void *)p->payload, (void *)(p + 1)));
            /* restore old payload pointer */
            p->payload = payload;
            /* bail out unsuccesfully */
            return 1;
        }

        /* pbuf types refering to external payloads? */
    } else if (type == PBUF_REF || type == PBUF_ROM) {
        /* hide a header in the payload? */
        if ((header_size_increment < 0) && (increment_magnitude <= p->len)) {
            /* increase payload pointer */
            p->payload = (u8_t *)p->payload - header_size_increment;
        } else {
            /* cannot expand payload to front (yet!)
             * bail out unsuccesfully */
            return 1;
        }
    } else {
        /* Unknown type */
        LWIP_ASSERT("bad pbuf type", 0);
        return 1;
    }

    /* modify pbuf length fields */
    p->len += header_size_increment;
    p->tot_len += header_size_increment;

    LWIP_DEBUGF(
        PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_header: old %p new %p (%" S16_F ")\n", (void *)payload, (void *)p->payload, header_size_increment));

    return 0;
}

/**
 * @brief 递减 pbuf 链的引用计数并释放引用归零的 pbuf。
 *
 * @details 从链头开始逐块递减 ref（在 SYS_ARCH 保护下进行），只要某块递减后
 *          归零就继续处理下一块，直到遇到仍被引用的块为止。归零的 pbuf 按
 *          类型释放：自定义 pbuf 调用其 custom_free_function；PBUF_POOL 归还
 *          MEMP_PBUF_POOL；PBUF_ROM/PBUF_REF 归还 MEMP_PBUF；PBUF_RAM 用
 *          mem_free() 释放。
 *
 * @param[in] p 要解除引用的 pbuf 链，可为 NULL
 *
 * @return 从链头起被实际释放的 pbuf 数量
 *
 * @note 不得对报文队列调用。
 */
u8_t pbuf_free(struct pbuf *p)
{
    u16_t        type;
    struct pbuf *q;
    u8_t         count;

    if (p == NULL) {
        LWIP_ASSERT("p != NULL", p != NULL);
        /* if assertions are disabled, proceed with debug output */
        LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("pbuf_free(p == NULL) was called.\n"));
        return 0;
    }

    LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_free(%p)\n", (void *)p));

    PERF_START;

    LWIP_ASSERT("pbuf_free: sane type", p->type == PBUF_RAM || p->type == PBUF_ROM || p->type == PBUF_REF || p->type == PBUF_POOL);

    count = 0;

    /* de-allocate all consecutive pbufs from the head of the chain that
     * obtain a zero reference count after decrementing*/
    while (p != NULL) {
        u16_t ref;
        SYS_ARCH_DECL_PROTECT(old_level);
        /* Since decrementing ref cannot be guaranteed to be a single machine operation
         * we must protect it. We put the new ref into a local variable to prevent
         * further protection. */
        SYS_ARCH_PROTECT(old_level);
        /* all pbufs in a chain are referenced at least once */
        LWIP_ASSERT("pbuf_free: p->ref > 0", p->ref > 0);
        /* decrease reference count (number of pointers to pbuf) */
        ref = --(p->ref);
        SYS_ARCH_UNPROTECT(old_level);

        /* this pbuf is no longer referenced to? */
        if (ref == 0) {
            /* remember next pbuf in chain for next iteration */
            q = p->next;
            LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_free: deallocating %p\n", (void *)p));
            type = p->type;
#if LWIP_SUPPORT_CUSTOM_PBUF

            /* is this a custom pbuf? */
            if ((p->flags & PBUF_FLAG_IS_CUSTOM) != 0) {
                struct pbuf_custom *pc = (struct pbuf_custom *)p;
                LWIP_ASSERT("pc->custom_free_function != NULL", pc->custom_free_function != NULL);
                pc->custom_free_function(p);
            } else
#endif /* LWIP_SUPPORT_CUSTOM_PBUF */
            {
                /* is this a pbuf from the pool? */
                if (type == PBUF_POOL) {
                    memp_free(MEMP_PBUF_POOL, p);
                    /* is this a ROM or RAM referencing pbuf? */
                } else if (type == PBUF_ROM || type == PBUF_REF) {
                    memp_free(MEMP_PBUF, p);
                    /* type == PBUF_RAM */
                } else {
                    mem_free(p);
                }
            }

            count++;
            /* proceed to next pbuf */
            p = q;
            /* p->ref > 0, this pbuf is still referenced to */
            /* (and so the remaining pbufs in chain as well) */
        } else {
            LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_free: %p has ref %" U16_F ", ending here.\n", (void *)p, ref));
            /* stop walking through the chain */
            p = NULL;
        }
    }

    PERF_STOP("pbuf_free");
    /* return number of de-allocated pbufs */
    return count;
}

/**
 * @brief 统计 pbuf 链中的 pbuf 个数。
 *
 * @param[in] p 链首 pbuf
 *
 * @return 链中 pbuf 的个数；p 为 NULL 时返回 0
 */
u8_t pbuf_clen(struct pbuf *p)
{
    u8_t len;

    len = 0;

    while (p != NULL) {
        ++len;
        p = p->next;
    }

    return len;
}

/**
 * @brief 递增 pbuf 的引用计数。
 *
 * @details 在 SYS_ARCH 保护下自增 ref；p 为 NULL 时不做任何事。
 *
 * @param[in,out] p 要增加引用的 pbuf
 */
void pbuf_ref(struct pbuf *p)
{
    SYS_ARCH_DECL_PROTECT(old_level);

    /* pbuf given? */
    if (p != NULL) {
        SYS_ARCH_PROTECT(old_level);
        ++(p->ref);
        SYS_ARCH_UNPROTECT(old_level);
    }
}

/**
 * @brief 把尾 pbuf 链接到头 pbuf 链之后，并接管调用者对尾链的引用。
 *
 * @details 遍历头链，把尾链的 tot_len 累加到途经的每个 pbuf 上，最后把头链
 *          末块的 next 指向尾链首块。调用者不得再引用尾链（引用计数不发生
 *          净变化，因为调用者的引用被转交给头链）。
 *
 * @param[in,out] h 头 pbuf 链
 * @param[in]     t 尾 pbuf 链
 *
 * @note 两条链必须属于同一个报文；不得用于报文队列。
 */
void pbuf_cat(struct pbuf *h, struct pbuf *t)
{
    struct pbuf *p;

    LWIP_ERROR("(h != NULL) && (t != NULL) (programmer violates API)", ((h != NULL) && (t != NULL)), return;);

    /* proceed to last pbuf of chain */
    for (p = h; p->next != NULL; p = p->next) {
        /* add total length of second chain to all totals of first chain */
        p->tot_len += t->tot_len;
    }

    /* { p is last pbuf of first h chain, p->next == NULL } */
    LWIP_ASSERT("p->tot_len == p->len (of last pbuf in chain)", p->tot_len == p->len);
    LWIP_ASSERT("p->next == NULL", p->next == NULL);
    /* add total length of second chain to last pbuf total of first chain */
    p->tot_len += t->tot_len;
    /* chain last pbuf of head (p) with first of tail (t) */
    p->next = t;
    /* p->next now references t, but the caller will drop its reference to t,
     * so netto there is no change to the reference count of t.
     */
}

/**
 * @brief 把尾 pbuf 链接到头 pbuf 链之后，并增加尾链的引用计数。
 *
 * @details 先调用 pbuf_cat() 完成链接，再对尾链首块调用 pbuf_ref()，因此
 *          调用者在用完后仍须自行 pbuf_free(t)。
 *
 * @param[in,out] h 头 pbuf 链
 * @param[in,out] t 尾 pbuf 链
 *
 * @note 两条链必须属于同一个报文；不得用于报文队列。
 */
void pbuf_chain(struct pbuf *h, struct pbuf *t)
{
    pbuf_cat(h, t);
    /* t is now referenced by h */
    pbuf_ref(t);
    LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_chain: %p references %p\n", (void *)h, (void *)t));
}

/**
 * @brief 把 pbuf 链的首块与后续块分离。
 *
 * @details 若有后继，则按 tot_len 不变式修正后继的 tot_len，断开首块的
 *          next，把首块 tot_len 设为自身 len，并对后继链调用 pbuf_free()；
 *          若后继引用归零被释放则返回 NULL，否则返回剩余链。
 *
 * @param[in,out] p 要拆链的 pbuf
 *
 * @return 剩余的后继链；后继不存在或已被释放时返回 NULL
 *
 * @note 不得对报文队列调用。
 */
struct pbuf *pbuf_dechain(struct pbuf *p)
{
    struct pbuf *q;
    u8_t         tail_gone = 1;
    /* tail */
    q                      = p->next;

    /* pbuf has successor in chain? */
    if (q != NULL) {
        /* assert tot_len invariant: (p->tot_len == p->len + (p->next? p->next->tot_len: 0) */
        LWIP_ASSERT("p->tot_len == p->len + q->tot_len", q->tot_len == p->tot_len - p->len);
        /* enforce invariant if assertion is disabled */
        q->tot_len = p->tot_len - p->len;
        /* decouple pbuf from remainder */
        p->next    = NULL;
        /* total length of pbuf p is its own length only */
        p->tot_len = p->len;
        /* q is no longer referenced by p, free it */
        LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_dechain: unreferencing %p\n", (void *)q));
        tail_gone = pbuf_free(q);

        if (tail_gone > 0) {
            LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_dechain: deallocated %p (as it is no longer referenced)\n", (void *)q));
        }

        /* return remaining tail or NULL if deallocated */
    }

    /* assert tot_len invariant: (p->tot_len == p->len + (p->next? p->next->tot_len: 0) */
    LWIP_ASSERT("p->tot_len == p->len", p->tot_len == p->len);
    return ((tail_gone > 0) ? NULL : q);
}

/**
 * @brief 把一个报文的所有内容复制到另一个 pbuf 链。
 *
 * @details 要求目标链的 tot_len 不小于源链，逐块计算本次可拷贝长度并
 *          MEMCPY，跨越块边界时推进源/目标指针，直到源链复制完毕。若源或
 *          目标实际是报文队列（某块 len == tot_len 但仍有 next），返回
 *          ERR_VAL。
 *
 * @param[in,out] p_to   目标 pbuf 链
 * @param[in]     p_from 源 pbuf 链
 *
 * @return ERR_OK 表示复制成功；ERR_ARG 表示参数为 NULL 或目标容量不足；
 *         ERR_VAL 表示遇到报文队列
 */
err_t pbuf_copy(struct pbuf *p_to, struct pbuf *p_from)
{
    u16_t offset_to = 0, offset_from = 0, len;

    LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_copy(%p, %p)\n", (void *)p_to, (void *)p_from));

    /* is the target big enough to hold the source? */
    LWIP_ERROR("pbuf_copy: target not big enough to hold source", ((p_to != NULL) && (p_from != NULL) && (p_to->tot_len >= p_from->tot_len)),
               return ERR_ARG;);

    /* iterate through pbuf chain */
    do {
        /* copy one part of the original chain */
        if ((p_to->len - offset_to) >= (p_from->len - offset_from)) {
            /* complete current p_from fits into current p_to */
            len = p_from->len - offset_from;
        } else {
            /* current p_from does not fit into current p_to */
            len = p_to->len - offset_to;
        }

        MEMCPY((u8_t *)p_to->payload + offset_to, (u8_t *)p_from->payload + offset_from, len);
        offset_to += len;
        offset_from += len;
        LWIP_ASSERT("offset_to <= p_to->len", offset_to <= p_to->len);
        LWIP_ASSERT("offset_from <= p_from->len", offset_from <= p_from->len);

        if (offset_from >= p_from->len) {
            /* on to next p_from (if any) */
            offset_from = 0;
            p_from      = p_from->next;
        }

        if (offset_to == p_to->len) {
            /* on to next p_to (if any) */
            offset_to = 0;
            p_to      = p_to->next;
            LWIP_ERROR("p_to != NULL", (p_to != NULL) || (p_from == NULL), return ERR_ARG;);
        }

        if ((p_from != NULL) && (p_from->len == p_from->tot_len)) {
            /* don't copy more than one packet! */
            LWIP_ERROR("pbuf_copy() does not allow packet queues!\n", (p_from->next == NULL), return ERR_VAL;);
        }

        if ((p_to != NULL) && (p_to->len == p_to->tot_len)) {
            /* don't copy more than one packet! */
            LWIP_ERROR("pbuf_copy() does not allow packet queues!\n", (p_to->next == NULL), return ERR_VAL;);
        }
    } while (p_from);

    LWIP_DEBUGF(PBUF_DEBUG | LWIP_DBG_TRACE, ("pbuf_copy: end of chain reached.\n"));
    return ERR_OK;
}

/**
 * @brief 从 pbuf 链的指定偏移处复制部分内容到应用缓冲区。
 *
 * @details 跳过偏移之前的 pbuf，从目标位置起逐块复制，最多复制 len 字节，
 *          也不会超过链中剩余的数据量。
 *
 * @param[in]  buf    源 pbuf 链
 * @param[out] dataptr 应用提供的目标缓冲区
 * @param[in]  len    最多复制的字节数
 * @param[in]  offset 从 pbuf 负载起始处开始的偏移
 *
 * @return 实际复制的字节数；参数非法时返回 0
 */
u16_t pbuf_copy_partial(struct pbuf *buf, void *dataptr, u16_t len, u16_t offset)
{
    struct pbuf *p;
    u16_t        left;
    u16_t        buf_copy_len;
    u16_t        copied_total = 0;

    LWIP_ERROR("pbuf_copy_partial: invalid buf", (buf != NULL), return 0;);
    LWIP_ERROR("pbuf_copy_partial: invalid dataptr", (dataptr != NULL), return 0;);

    left = 0;

    if ((buf == NULL) || (dataptr == NULL)) {
        return 0;
    }

    /* Note some systems use byte copy if dataptr or one of the pbuf payload pointers are unaligned. */
    for (p = buf; len != 0 && p != NULL; p = p->next) {
        if ((offset != 0) && (offset >= p->len)) {
            /* don't copy from this buffer -> on to the next */
            offset -= p->len;
        } else {
            /* copy from this buffer. maybe only partially. */
            buf_copy_len = p->len - offset;

            if (buf_copy_len > len) {
                buf_copy_len = len;
            }

            /* copy the necessary parts of the buffer */
            MEMCPY(&((char *)dataptr)[left], &((char *)p->payload)[offset], buf_copy_len);
            copied_total += buf_copy_len;
            left += buf_copy_len;
            len -= buf_copy_len;
            offset = 0;
        }
    }

    return copied_total;
}

/**
 * @brief 把应用数据复制进 pbuf 链。
 *
 * @details 要求 buf 的 tot_len 不小于 len，逐块把 dataptr 中的数据拷入
 *          payload，直到 len 字节全部复制完。
 *
 * @param[in,out] buf     目标 pbuf 链
 * @param[in]     dataptr 应用数据缓冲区
 * @param[in]     len     要复制的字节数
 *
 * @return ERR_OK 表示成功；buf/dataptr 为 NULL 或 pbuf 容量不足时返回
 *         ERR_ARG
 *
 * @note 参数非法时 LWIP_ERROR 分支执行 `return 0`，而 err_t 的 0 正是
 *       ERR_OK，断言不终止时调用者会把失败误判为成功。属代码现状，本批仅
 *       登记不改。
 */
err_t pbuf_take(struct pbuf *buf, const void *dataptr, u16_t len)
{
    struct pbuf *p;
    u16_t        buf_copy_len;
    u16_t        total_copy_len = len;
    u16_t        copied_total   = 0;

    LWIP_ERROR("pbuf_take: invalid buf", (buf != NULL), return 0;);
    LWIP_ERROR("pbuf_take: invalid dataptr", (dataptr != NULL), return 0;);

    if ((buf == NULL) || (dataptr == NULL) || (buf->tot_len < len)) {
        return ERR_ARG;
    }

    /* Note some systems use byte copy if dataptr or one of the pbuf payload pointers are unaligned. */
    for (p = buf; total_copy_len != 0; p = p->next) {
        LWIP_ASSERT("pbuf_take: invalid pbuf", p != NULL);
        buf_copy_len = total_copy_len;

        if (buf_copy_len > p->len) {
            /* this pbuf cannot hold all remaining data */
            buf_copy_len = p->len;
        }

        /* copy the necessary parts of the buffer */
        MEMCPY(p->payload, &((char *)dataptr)[copied_total], buf_copy_len);
        total_copy_len -= buf_copy_len;
        copied_total += buf_copy_len;
    }

    LWIP_ASSERT("did not copy all data", total_copy_len == 0 && copied_total == len);
    return ERR_OK;
}

/**
 * @brief 把 pbuf 队列合并成单个 pbuf。
 *
 * @details 若 p 只有一块则直接返回；否则按 p->tot_len 分配一个 PBUF_RAM
 *          pbuf，复制全部内容后释放原链并返回新 pbuf。分配失败时返回原 pbuf。
 *
 * @param[in] p     源 pbuf
 * @param[in] layer 新 pbuf 的层
 *
 * @return 合并后的单块 pbuf；分配失败时返回原 pbuf
 *
 * @note 成功时原 pbuf 已被释放，调用者必须使用返回值。
 */
struct pbuf *pbuf_coalesce(struct pbuf *p, pbuf_layer layer)
{
    struct pbuf *q;
    err_t        err;

    if (p->next == NULL) {
        return p;
    }

    q = pbuf_alloc(layer, p->tot_len, PBUF_RAM);

    if (q == NULL) {
        /* @todo: what do we do now? */
        return p;
    }

    err = pbuf_copy(q, p);
    LWIP_ASSERT("pbuf_copy failed", err == ERR_OK);
    pbuf_free(p);
    return q;
}

#if LWIP_CHECKSUM_ON_COPY
/**
 * @brief 把数据复制进单个 pbuf，并在复制过程中累加校验和。
 *
 * @details 仅在开启 LWIP_CHECKSUM_ON_COPY 时编译。要求复制范围完全落在首个
 *          pbuf 内；用 LWIP_CHKSUM_COPY() 边复制边计算，起始偏移为奇数时
 *          交换字节序，再把结果累加到 *chksum 并折叠为 16 位。
 *
 * @param[in,out] p            目标 pbuf（不能是队列）
 * @param[in]     start_offset 从 p->payload 起算的复制偏移
 * @param[in]     dataptr      要复制的数据
 * @param[in]     len          要复制的字节数
 * @param[in,out] chksum       累加校验和
 *
 * @return ERR_OK 表示成功；数据超出首个 pbuf 范围时返回 ERR_ARG
 */
err_t pbuf_fill_chksum(struct pbuf *p, u16_t start_offset, const void *dataptr, u16_t len, u16_t *chksum)
{
    u32_t acc;
    u16_t copy_chksum;
    char *dst_ptr;
    LWIP_ASSERT("p != NULL", p != NULL);
    LWIP_ASSERT("dataptr != NULL", dataptr != NULL);
    LWIP_ASSERT("chksum != NULL", chksum != NULL);
    LWIP_ASSERT("len != 0", len != 0);

    if ((start_offset >= p->len) || (start_offset + len > p->len)) {
        return ERR_ARG;
    }

    dst_ptr     = ((char *)p->payload) + start_offset;
    copy_chksum = LWIP_CHKSUM_COPY(dst_ptr, dataptr, len);

    if ((start_offset & 1) != 0) {
        copy_chksum = SWAP_BYTES_IN_WORD(copy_chksum);
    }

    acc = *chksum;
    acc += copy_chksum;
    *chksum = FOLD_U32T(acc);
    return ERR_OK;
}
#endif /* LWIP_CHECKSUM_ON_COPY */

/**
 * @brief 读取 pbuf 链中指定偏移处的 1 个字节。
 *
 * @details 逐块跳过偏移之前的 pbuf，定位到目标块后返回对应字节。
 *
 * @param[in] p      源 pbuf
 * @param[in] offset 相对负载起始处的偏移
 *
 * @return 该偏移处的字节；offset 超出 p->tot_len 时返回 0
 */
u8_t pbuf_get_at(struct pbuf *p, u16_t offset)
{
    u16_t        copy_from = offset;
    struct pbuf *q         = p;

    /* get the correct pbuf */
    while ((q != NULL) && (q->len <= copy_from)) {
        copy_from -= q->len;
        q = q->next;
    }

    /* return requested data if pbuf is OK */
    if ((q != NULL) && (q->len > copy_from)) {
        return ((u8_t *)q->payload)[copy_from];
    }

    return 0;
}

/**
 * @brief 比较 pbuf 中指定偏移处的内容与内存缓冲区。
 *
 * @details 先定位到 offset 所在的 pbuf，再逐字节比较 n 个字节，任一字节不同
 *          即返回其位置信息。
 *
 * @param[in] p      源 pbuf
 * @param[in] offset 比较起始偏移
 * @param[in] s2     待比较的内存缓冲区
 * @param[in] n      比较长度
 *
 * @return 0 表示内容相同；否则返回首个不同字节的位置加 1；pbuf 长度不足时
 *         返回 0xffff
 */
u16_t pbuf_memcmp(struct pbuf *p, u16_t offset, const void *s2, u16_t n)
{
    u16_t        start = offset;
    struct pbuf *q     = p;

    /* get the correct pbuf */
    while ((q != NULL) && (q->len <= start)) {
        start -= q->len;
        q = q->next;
    }

    /* return requested data if pbuf is OK */
    if ((q != NULL) && (q->len > start)) {
        u16_t i;

        for (i = 0; i < n; i++) {
            u8_t a = pbuf_get_at(q, start + i);
            u8_t b = ((u8_t *)s2)[i];

            if (a != b) {
                return i + 1;
            }
        }

        return 0;
    }

    return 0xffff;
}

/**
 * @brief 在 pbuf 中从指定偏移开始查找一段内存内容。
 *
 * @details 只在 tot_len 足够容纳 mem_len + start_offset 时搜索，逐位置调用
 *          pbuf_memcmp()，不匹配时按返回的差异位置跳跃前进。
 *
 * @param[in] p            要搜索的 pbuf，最大长度 0xFFFE
 * @param[in] mem          要查找的内容
 * @param[in] mem_len      mem 的长度
 * @param[in] start_offset 搜索起始偏移
 *
 * @return 找到时返回首次出现的偏移；未找到返回 0xFFFF
 */
u16_t pbuf_memfind(struct pbuf *p, const void *mem, u16_t mem_len, u16_t start_offset)
{
    u16_t i;
    u16_t max = p->tot_len - mem_len;

    if (p->tot_len >= mem_len + start_offset) {
        for (i = start_offset; i <= max;) {
            u16_t plus = pbuf_memcmp(p, i, mem, mem_len);

            if (plus == 0) {
                return i;
            } else {
                i += plus;
            }
        }
    }

    return 0xFFFF;
}

/**
 * @brief 在 pbuf 中查找以 NUL 结尾的子串。
 *
 * @details 与 strstr() 不同，本函数不因 pbuf 中的 '\0' 而停止。substr 为
 *          NULL 或空串、pbuf 总长为 0xFFFF、子串长度达到 0xFFFF 时返回
 *          0xFFFF，否则转调 pbuf_memfind() 从偏移 0 开始查找。
 *
 * @param[in] p      要搜索的 pbuf，最大长度 0xFFFE
 * @param[in] substr 要查找的 NUL 结尾字符串
 *
 * @return 找到时返回首次出现的偏移；未找到返回 0xFFFF
 */
u16_t pbuf_strstr(struct pbuf *p, const char *substr)
{
    size_t substr_len;

    if ((substr == NULL) || (substr[0] == 0) || (p->tot_len == 0xFFFF)) {
        return 0xFFFF;
    }

    substr_len = strlen(substr);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (substr_len >= 0xFFFF) {
        return 0xFFFF;
    }

    return pbuf_memfind(p, substr, (u16_t)substr_len, 0);
}
