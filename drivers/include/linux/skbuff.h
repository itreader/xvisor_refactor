/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file skbuff.h
 * @author Sukanto Ghosh <sukantoghoshgmail.com>
 * @brief Linux skbuff compatibility APIs
 *
 * Portions of this file has been adapted from following linux files-
 *  include/linux/skbuff.h
 *  net/core/skbuff.c
 *
 * Their authors are
 *  Alan Cox, <gw4ptsgw4pts.ampr.org>
 *  Florian La Roche, <rzsflrz.uni-sb.de>
 *
 * The original code is licensed under the GPL.
 */

#ifndef __LINUX_SKBUFF_H_
#define __LINUX_SKBUFF_H_

#include <linux/irqflags.h>
#include <linux/printk.h>
#include <linux/sched.h>
#include <linux/types.h>
#include <net/vmm_mbuf.h>
#include <vmm_host_address_space.h>
#include <vmm_macros.h>

/* To allow 64K frame to be packed as single skb without frag_list we
 * require 64K/PAGE_SIZE pages plus 1 additional page to allow for
 * buffers which do not start on a page boundary.
 *
 * Since GRO uses frags we allocate at least 16 regardless of page
 * size.
 */
#if (65536 / VMM_PAGE_SIZE + 1) < 16
#define MAX_SKB_FRAGS 16UL
#else
#define MAX_SKB_FRAGS (65536 / VMM_PAGE_SIZE + 1)
#endif

/**
 * Our goal is not to be 100% compatibilty with sk_buff (as much as
 * possible by not defining data structure other than vmm_mbuf)
 *
 * In general the 4 primary skb pointers are emulated as follows:
 * skb->head = mbuf->m_extbuf
 * skb->data = mbuf->m_data
 * skb->tail = (mbuf->m_data + mbuf->m_len)
 * skb->end  = (mbuf->m_extbuf + mbuf->m_extlen)
 */
#define sk_buff       vmm_mbuf

#define skb_head(skb) ((skb)->m_extbuf)
#define skb_data(skb) ((skb)->m_data)
#define skb_len(skb)  ((skb)->m_len)

/**
 * @brief 分配一个挂载外部数据区的新 skbuff
 *
 * 先用 MGETHDR 取一个 mbuf 头，再按其容量用 MEXTMALLOC 分配 `size` 字节的
 * 外部缓冲；本仓库把 sk_buff 直接别名为 vmm_mbuf，因此头部与数据区是分离的。
 *
 * - size：外部数据区字节数
 * - dummy_priority：兼容 Linux 原型的占位参数，本实现不读取
 * - ext_how：外部缓冲的分配方式，原样透传给 MEXTMALLOC
 *
 * @return 新 skbuff；mbuf 头或数据区任一分配失败时返回 NULL
 */
static inline struct sk_buff *__alloc_skb(uint32_t size, uint8_t dummy_priority, int ext_how)
{
    struct vmm_mbuf *m;
    MGETHDR(m, 0, 0);

    if (m == NULL) {
        return NULL;
    }

    MEXTMALLOC(m, size, ext_how);

    if (m->m_extbuf == NULL) {
        m_freem(m);
        return NULL;
    }

    return m;
}

/**
 * @brief 以默认分配方式分配 skbuff
 *
 * - size：外部数据区字节数
 * - dummy_priority：兼容 Linux 原型的占位参数，本实现不读取
 *
 * 等价于以 `ext_how` 为 0 调用 __alloc_skb()。
 *
 * @return 新 skbuff；分配失败时返回 NULL
 */
static inline struct sk_buff *alloc_skb(uint32_t size, uint8_t dummy_priority)
{
    return __alloc_skb(size, dummy_priority, 0);
}

/**
 * @brief 确保 skbuff 的外部数据区可用于 DMA
 *
 * 直接调用 m_ext_dma_ensure()，把 mbuf 上的外部缓冲按平台要求做
 * 地址转换/缓存维护。
 *
 * - skb：待处理的 skbuff，须已挂载外部数据区
 */
static inline void skb_dma_ensure(struct sk_buff *skb)
{
    m_ext_dma_ensure(skb);
}

/**
 * @brief 跳过数据区开头的若干字节，为协议头预留空间
 *
 * 只把数据指针前移 `len` 字节，不修改长度字段，也不检查剩余空间。
 *
 * - skb：buffer to use
 * - len：跳过的字节数
 *
 * @note 本实现不做越界校验，调用方必须保证已分配的数据区足够容纳
 *       `len` 字节的头部预留，否则后续收发会越过缓冲尾部。
 *       属代码现状，本批仅登记不改。
 */
static inline void skb_reserve(struct sk_buff *skb, int len)
{
    skb_data(skb) += len;
}

/**
 * @brief 取得数据区中已用部分的尾指针
 *
 * 本仓库不保存独立的 tail 字段，尾指针按「数据指针 + 长度」现算。
 *
 * - skb：待查询的 skbuff
 *
 * @return 指向已用数据末尾（即下一个待写入字节）的指针
 */
static inline unsigned char *skb_tail_pointer(const struct sk_buff *skb)
{
    return ((unsigned char *)skb_data(skb) + skb_len(skb));
}

/**
 * @brief 把数据长度清零，使尾指针回到数据区起点
 *
 * - skb：buffer to use
 */
static inline void skb_reset_tail_pointer(struct sk_buff *skb)
{
    skb_len(skb) = 0;
}

/**
 * @brief 把数据长度直接设为指定偏移
 *
 * - skb：buffer to use
 * - offset：相对数据区起点的偏移，即新的已用长度
 *
 * @note 本实现不校验 `offset` 是否落在数据区容量内，调用方须自行保证。
 *       属代码现状，本批仅登记不改。
 */
static inline void skb_set_tail_pointer(struct sk_buff *skb, const int offset)
{
    skb_len(skb) = offset;
}

/**
 * @brief 判断 skbuff 是否由多个分片串成
 *
 * - skb：待判断的 skbuff
 *
 * @return 存在后继分片（`m_next` 非空）时返回非 0，否则返回 0
 */
static inline int skb_is_nonlinear(const struct sk_buff *skb)
{
    return (skb->m_next != NULL);
}

#define SKB_LINEAR_ASSERT(skb) BUG_ON(skb_is_nonlinear(skb))

/**
 * @brief 在数据区尾部追加空间，不做容量校验
 *
 * 记录旧的尾指针，把长度与报文总长各增加 `len`，然后返回旧尾指针。
 * 线性性由 SKB_LINEAR_ASSERT() 在取指针之后断言。
 *
 * - skb：buffer to use
 * - len：追加的字节数
 *
 * @return 追加区域的首字节指针，即可写入的位置
 *
 * @note 本函数不检查追加后是否超出数据区容量，容量校验由外层
 *       skb_put() 在扩长之后补做。
 *       属代码现状，本批仅登记不改。
 */
static inline unsigned char *__skb_put(struct sk_buff *skb, uint32_t len)
{
    unsigned char *tmp = skb_tail_pointer(skb);
    SKB_LINEAR_ASSERT(skb);
    skb_len(skb) += len;
    skb->m_pktlen += len;
    return tmp;
}

/**
 * @brief add data to a buffer
 *
 * - skb：buffer to use
 * - len：amount of data to add
 *
 * This function extends the used data area of the buffer. If this would
 * exceed the total buffer size the kernel will panic. A pointer to the
 * first byte of the extra data is returned.
 */
static inline unsigned char *skb_put(struct sk_buff *skb, uint32_t len)
{
    unsigned char *tmp = __skb_put(skb, len);

    if (unlikely(skb_len(skb) > skb->m_extlen)) {
        vmm_panic("%s: skb->tail crossing skb->end\n", __func__);
    }

    return tmp;
}

/**
 * @brief add data to the start of a buffer
 *
 * - skb：buffer to use
 * - len：amount of data to add
 *
 * This function extends the used data area of the buffer at the buffer
 * start. If this would exceed the total buffer headroom the kernel will
 * panic. A pointer to the first byte of the extra data is returned.
 */
static inline unsigned char *skb_push(struct sk_buff *skb, uint32_t len)
{
    skb_data(skb) -= len;
    skb_len(skb) += len;
    skb->m_pktlen += len;

    if (unlikely(skb_data(skb) < skb_head(skb))) {
        vmm_panic("%s: skb->data crossing skb->head\n", __func__);
    }

    return (unsigned char *)(skb_data(skb));
}

#ifndef NET_IP_ALIGN
#define NET_IP_ALIGN 2
#endif

#ifndef NET_SKB_PAD
#define NET_SKB_PAD 32
#endif

/**
 * __dev_alloc_skb - Do the same as dev_alloc_skb (see below) but with
 * allocation flags.
 */
/**
 * @brief 带分配标志地为接收方向分配 skbuff
 *
 * 在 `length` 之上额外分配 NET_SKB_PAD 字节，分配成功后把这部分预留
 * 从数据区开头跳过，使上层无需感知内建余量。与 dev_alloc_skb() 的区别
 * 仅在于可显式指定分配方式。
 *
 * - length：上层期望的可用长度
 * - how：外部缓冲的分配方式，透传给 __alloc_skb()
 *
 * @return 新 skbuff；分配失败时返回 NULL
 */
static inline struct sk_buff *__dev_alloc_skb(uint32_t length, int how)
{
    struct sk_buff *skb;
    skb = __alloc_skb(length + NET_SKB_PAD, 0, how);

    if (likely(skb != NULL)) {
        skb_reserve(skb, NET_SKB_PAD);
    }

    return skb;
}

/**
 * @brief allocate an skbuff for receiving
 *
 * - length：length to allocate
 *
 * Allocate a new &sk_buff and assign it a usage count of one. The
 * buffer has unspecified headroom built in. Users should allocate
 * the headroom they think they need without accounting for the
 * built in space. The built in space is used for optimisations.
 *
 * NULL is returned if there is no free memory.
 */
static inline struct sk_buff *dev_alloc_skb(uint32_t length)
{
    return __dev_alloc_skb(length, 0);
}

#define dev_kfree_skb(skb) m_freem((struct vmm_mbuf *)skb)

/**
 * @brief 在任意上下文释放 skbuff
 *
 * 转发到 dev_kfree_skb()，即 m_freem()。
 *
 * - skb：待释放的 skbuff
 *
 * @note 函数名暗示可在中断上下文调用，但当前实现保留了一处
 *       `BUG_ON(in_interrupt() || irqs_disabled())`，在中断或关中断上下文
 *       会直接断言失败，真实的延迟释放路径仍被 `#if 0` 屏蔽。
 *       属代码现状，本批仅登记不改。
 */
static inline void dev_kfree_skb_any(struct sk_buff *skb)
{
#if 0

    if (in_irq() || irqs_disabled())
        __dev_kfree_skb_irq(skb, reason);
    else
        dev_kfree_skb(skb);

#else /* 0 */
    /* FIXME: Not implemented yet */
    BUG_ON(in_interrupt() || irqs_disabled());
    dev_kfree_skb(skb);
#endif /* 0 */
}

#define netdev_alloc_skb(dev, length)          dev_alloc_skb(length)
#define __netdev_alloc_skb(dev, length, flags) __dev_alloc_skb(length, flags)

#define skb_checksum_none_assert(skb)

/**
 * @brief 从 skbuff 的线性数据区拷贝指定长度到目标缓冲
 *
 * - skb：源 skbuff
 * - to：目标缓冲
 * - len：拷贝字节数
 *
 * 直接对数据区做 memcpy()，不做线性性检查，也不校验 `len` 是否超过
 * 已用长度，调用方须自行保证。
 */
static inline void skb_copy_from_linear_data(const struct sk_buff *skb, void *to, const uint32_t len)
{
    memcpy(to, skb_data(skb), len);
}

/**
 * @brief 拷贝 skbuff 数据到设备缓冲
 *
 * - skb：源 skbuff
 * - to：目标缓冲
 *
 * @note 函数名中的 checksum 部分尚未实现，当前只把线性数据整体拷出，
 *       不会写入校验和，依赖校验和的设备驱动不能直接使用。
 *       属代码现状，本批仅登记不改。
 */
static inline void skb_copy_and_csum_dev(const struct sk_buff *skb, void *to)
{
    /* FIXME: Add csum */
    skb_copy_from_linear_data(skb, to, skb_len(skb));
}

/**
 * @brief 查询 skbuff 所属的发送队列编号
 *
 * - skb：待查询的 skbuff，本实现未使用
 *
 * @return 恒为 0，本兼容层不支持多发送队列
 */
static inline uint16_t skb_get_queue_mapping(const struct sk_buff *skb)
{
    return 0;
}

/**
 * @brief Driver hook for transmit timestamping
 *
 * Ethernet MAC Drivers should call this function in their hard_xmit()
 * function immediately before giving the sk_buff to the MAC hardware.
 *
 * Specifically, one should make absolutely sure that this function is
 * called before TX completion of this packet can trigger.  Otherwise
 * the packet could potentially already be freed.
 *
 * - skb：A socket buffer.
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline void skb_tx_timestamp(struct sk_buff *skb)
{
    /* FIXME: Implement */
}

#endif /* __LINUX_SKBUFF_H_ */
