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
 * @file vmm_mbuf.h
 * @author Sukanto Ghosh <sukantoghosh@gmail.com>
 * @brief 网络缓冲区（mbuf）处理
 *
 * @details 定义 mbuf 头部、报文头、外部存储等数据结构，以及分配、释放、
 *          数据访问和空间计算相关的宏与接口。代码改编自 NetBSD 5.1.2
 *          的 src/sys/sys/mbuf.h。
 */

/*
 * Copyright (c) 1996, 1997, 1999, 2001, 2007 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * This code is derived from software contributed to The NetBSD Foundation
 * by Jason R. Thorpe of the Numerical Aerospace Simulation Facility,
 * NASA Ames Research Center and Matt Thomas of 3am Software Foundry.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE NETBSD FOUNDATION, INC. AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * Copyright (c) 1982, 1986, 1988, 1993
 *  The Regents of the University of California.  All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the University nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 *  @(#)mbuf.h  8.5 (Berkeley) 2/19/95
 */

#ifndef __VMM_MBUF_H_
#define __VMM_MBUF_H_

#include <libs/list.h>
#include <vmm_heap.h>
#include <vmm_macros.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

struct vmm_mbuf;

/**
 * @brief mbuf 头部，保存链指针、数据位置、长度、标志和释放函数
 *
 * @details 每个 mbuf 都内嵌该结构；mh_len 只描述当前 mbuf 的数据量，
 *          整条链的报文长度见 struct m_pkthdr。
 */
struct m_hdr {
    uint32_t         mh_refcnt;           /**< mbuf 自身引用计数，减到 0 时释放该 mbuf */
    struct vmm_mbuf *mh_next;             /**< 链中的下一个 mbuf；NULL 表示链尾 */
    char            *mh_data;             /**< 当前数据起始位置，可指向外部存储中的某个偏移 */
    void (*mh_freefn)(struct vmm_mbuf *); /**< mbuf 自身的释放函数，参数为待释放的 mbuf，由 m_get 按分配来源设置 */
    int mh_len;                           /**< 本 mbuf 中的数据长度（字节），不含 mbuf 头部开销 */
    int mh_flags;                         /**< 标志位，取值见 M_PKTHDR、M_EXT_* 等宏 */
};

/**
 * @brief 报文头，仅链中第一个 mbuf（置位 M_PKTHDR）的该字段有效
 */
struct m_pkthdr {
    int len; /**< 整条 mbuf 链的数据包总长度（字节） */
};

/**
 * @brief mbuf 外部存储，描述 mbuf 使用的独立内存缓冲区
 *
 * @details 仅当 m_flags 置位 M_EXT_* 标志时有效；可被多个 mbuf 共享，
 *          通过 ext_refcnt 引用计数管理。
 */
struct m_ext {
    uint32_t ext_refcnt; /**< 外部存储引用计数，减到 0 且未置位 M_EXT_DONTFREE 时调用 ext_free 释放 */
    char    *ext_buf;    /**< 外部存储起始地址 */
    uint32_t ext_size;   /**< 外部存储大小（字节），释放时传给 ext_free */
    void (*ext_free)(
        struct vmm_mbuf *, void *, uint32_t,
        void *); /**< 外部存储释放函数，参数依次为 mbuf、缓冲区地址、大小和 ext_arg；为 NULL 时 m_ext_free 会触发 BUG_ON */
    void *ext_arg; /**< 传给 ext_free 的参数（池分配时为 mempool 指针） */
};

/**
 * @brief 网络缓冲区（mbuf）
 *
 * @details 多个 mbuf 可通过 m_next 组成一条链来表示一个数据包，也可通过
 *          m_list 挂入网络端口/交换机的 mbuf 链表。
 */
struct vmm_mbuf {
    double_list_t   m_list;         /**< 挂入 mbuf 链表（如网络端口的收包队列）的链表节点 */
    void           *m_list_private; /**< mbuf 链表的私有数据；网络交换机队列中保存源端口 */
    struct m_hdr    m_hdr;          /**< mbuf 头部（公共字段），通过 m_xxx 宏访问 */
    struct m_pkthdr m_pkthdr;       /**< 报文头，仅链首且置位 M_PKTHDR 时有效 */
    struct m_ext    m_ext;          /**< 外部存储描述，通过 m_extxxx 宏访问 */
};

/** @name mbuf 字段别名宏
 *  @{ */
#define m_next                 m_hdr.mh_next    /**< 链中的下一个 mbuf */
#define m_ref                  m_hdr.mh_refcnt  /**< mbuf 自身引用计数 */
#define m_data                 m_hdr.mh_data    /**< 当前数据起始位置 */
#define m_len                  m_hdr.mh_len     /**< 本 mbuf 的数据长度（字节） */
#define m_flags                m_hdr.mh_flags   /**< 标志位 */
#define m_pktlen               m_pkthdr.len     /**< 整条链的数据包总长度（字节） */
#define m_extbuf               m_ext.ext_buf    /**< 外部存储起始地址 */
#define m_extlen               m_ext.ext_size   /**< 外部存储大小（字节） */
#define m_extref               m_ext.ext_refcnt /**< 外部存储引用计数 */
#define m_extfree              m_ext.ext_free   /**< 外部存储释放函数 */
#define m_extarg               m_ext.ext_arg    /**< 外部存储释放函数的参数 */
#define m_freefn               m_hdr.mh_freefn  /**< mbuf 自身的释放函数 */
/** @} */

/**
 * @brief 从链表节点获取所属的 mbuf 指针
 *
 * @param l mbuf 的 m_list 链表节点指针
 */
#define m_list_entry(l)        list_entry(l, struct vmm_mbuf, m_list)
/*
 * 类型转换宏
 */
/**
 * @brief 将 mbuf 当前数据指针转换为指定类型的指针
 *
 * @param m mbuf 指针
 * @param t 目标指针类型
 */
#define mtod(m, t)             ((t)((m)->m_data))

/** @name mbuf 标志
 *  @{ */
#define M_PKTHDR               0x00001 /**< 链首报文标志：该 mbuf 的 m_pkthdr 有效，表示一个报文开始 */

/* 外部存储（M_EXT）mbuf 的附加标志 */
#define M_EXT_FLAGS            0xff000000 /**< 外部存储相关标志的掩码（高 8 位） */
#define M_EXT_RW               0x01000000 /**< 外部存储可写 */
#define M_EXT_ROMAP            0x02000000 /**< 外部存储在 MMU 层面为只读映射 */
#define M_EXT_DONTFREE         0x04000000 /**< 释放时不需要调用 ext_free（不释放外部存储） */
#define M_EXT_POOL             0x08000000 /**< 外部存储由 mbuf 外部存储 slab 池分配 */
#define M_EXT_HEAP             0x10000000 /**< 外部存储由普通堆分配 */
#define M_EXT_DMA              0x20000000 /**< 外部存储由 DMA 堆分配 */

/* 复制 m_pkthdr 时一并复制的标志 */
#define M_COPYFLAGS            (M_PKTHDR) /**< 复制 m_pkthdr 时需要一并复制的标志（当前仅 M_PKTHDR） */

/* 浅拷贝外部存储时一并复制的标志 */
#define M_EXTCOPYFLAGS         (M_EXT_FLAGS) /**< 浅拷贝外部存储时需要一并复制的标志 */
/** @} */

/** @brief mbuf cluster 的字节数（2048），MCLGET 按此大小分配外部存储 */
#define MCLBYTES               2048

/*
 * mbuf 分配/释放宏
 */
/**
 * @brief 分配一个 mbuf（不置位 M_PKTHDR）
 *
 * @param m 用于接收 mbuf 指针的左值
 * @param how 传给 m_get() 的 nowait 参数（当前未使用）
 * @param flags 标志位，原样保存到 m_flags
 */
#define MGET(m, how, flags)    ((m) = m_get((how), (flags)))
/**
 * @brief 分配一个用作报文头的 mbuf（置位 M_PKTHDR）
 *
 * @param m 用于接收 mbuf 指针的左值
 * @param how 传给 m_get() 的 nowait 参数（当前未使用）
 * @param flags 附加标志位，与 M_PKTHDR 一起保存到 m_flags
 */
#define MGETHDR(m, how, flags) ((m) = m_get((how), ((flags) | M_PKTHDR)))

/**
 * @brief 将外部存储引用计数初始化为 1，表示当前 mbuf 独占该存储
 *
 * @param m mbuf 指针
 */
#define MCLINITREFERENCE(m)    ((m)->m_ext.ext_refcnt = 1)

/*
 * mbuf 外部存储宏。
 *
 * MEXTADD 将预分配的外部存储挂接到普通 mbuf。
 *
 * MEXTMALLOC 分配外部存储并挂接到普通 mbuf。
 *
 * MCLGET 分配一个 mbuf cluster 并挂接到普通 mbuf。
 */

/**
 * @brief 将调用者预分配的外部存储挂接到 mbuf
 *
 * @details 把外部存储引用计数置为 1，令 m_data 与 m_extbuf 指向 buf，
 *          置位 M_EXT_RW 并记录大小和释放函数；M_EXT_POOL/HEAP/DMA
 *          等来源标志由调用者自行设置。
 *
 * @param m mbuf 指针
 * @param buf 外部存储起始地址
 * @param size 外部存储大小（字节）
 * @param free 外部存储释放函数，参数为 mbuf、缓冲区地址、大小和 arg
 * @param arg 传给 free 的参数
 */
#define MEXTADD(m, buf, size, free, arg)                                                                                                             \
    do {                                                                                                                                             \
        MCLINITREFERENCE(m);                                                                                                                         \
        (m)->m_data = (m)->m_extbuf = (void *)(buf);                                                                                                 \
        (m)->m_flags |= M_EXT_RW;                                                                                                                    \
        (m)->m_ext.ext_size = (size);                                                                                                                \
        (m)->m_ext.ext_free = (free);                                                                                                                \
        (m)->m_ext.ext_arg  = (arg);                                                                                                                 \
    } while (/* CONSTCOND */ 0)

/**
 * @brief 为 mbuf 分配指定大小的外部存储并挂接
 *
 * @param m mbuf 指针
 * @param size 外部存储大小（字节）
 * @param how 分配类型（VMM_MBUF_ALLOC_DEFAULT 或 VMM_MBUF_ALLOC_DMA）
 */
#define MEXTMALLOC(m, size, how) m_ext_get((m), (size), (how))

/**
 * @brief 为 mbuf 分配一个 MCLBYTES 大小的 cluster 并挂接
 *
 * @param m mbuf 指针
 * @param how 分配类型（VMM_MBUF_ALLOC_DEFAULT 或 VMM_MBUF_ALLOC_DMA）
 */
#define MCLGET(m, how)           MEXTMALLOC((m), MCLBYTES, (how))

/*
 * 重置 mbuf 的数据指针。
 */
/**
 * @brief 将数据指针重置到外部存储起始位置，并把 m_len 清 0
 *
 * @param m mbuf 指针
 */
#define MRESETDATA(m)                                                                                                                                \
    do {                                                                                                                                             \
        (m)->m_data = (m)->m_extbuf;                                                                                                                 \
        (m)->m_len  = 0;                                                                                                                             \
    } while (/* CONSTCOND */ 0)

/*
 * 释放单个 mbuf 及其关联的外部存储，
 * 并将后继 mbuf 保存到 n。
 */
/**
 * @brief 释放单个 mbuf，并把链中的下一个 mbuf 保存到 n
 *
 * @details 先取出 m_next，再调用 m_ext_free() 递减引用计数；
 *          因此 n 在释放后仍然有效。
 *
 * @param m 待释放的 mbuf 指针
 * @param n 用于接收链中下一个 mbuf 指针的左值
 */
#define MFREE(m, n)                                                                                                                                  \
    do {                                                                                                                                             \
        (n) = (m)->m_next;                                                                                                                           \
        m_ext_free(m);                                                                                                                               \
    } while (/* CONSTCOND */ 0)

/**
 * @brief 增加外部存储引用计数（共享同一外部存储的 mbuf 增加一个）
 *
 * @param o 共享外部存储的 mbuf 指针
 */
#define MCLADDREFERENCE(o)       ((o)->m_extref++)
/**
 * @brief 增加 mbuf 自身的引用计数
 *
 * @param o mbuf 指针
 */
#define MADDREFERENCE(o)         ((o)->m_ref++)

/**
 * @brief 判断 mbuf 数据区是否只读
 *
 * @details 外部存储为 MMU 只读映射、未置位 M_EXT_RW，或被多个 mbuf
 *          引用（m_extref > 1）时视为只读。
 *
 * @param m mbuf 指针
 */
#define M_READONLY(m)            (((m)->m_flags & (M_EXT_ROMAP | M_EXT_RW)) != M_EXT_RW || ((m)->m_extref > 1))

/**
 * @brief 判断 mbuf 数据区是否不可写
 *
 * @details m_len 小于指定长度，或数据区只读时返回真。
 *
 * @param __m mbuf 指针
 * @param __len 需要写入的字节数
 */
#define M_UNWRITABLE(__m, __len) ((__m)->m_len < (__len) || M_READONLY((__m)))
/**
 * @brief 判断 mbuf 数据区在 MMU 层面是否为只读映射
 *
 * @param m mbuf 指针
 */
#define M_ROMAP(m)               (!!((m)->m_flags & (M_EXT_ROMAP)))

/**
 * @brief 计算 mbuf 数据起始位置之前可用空间的字节数（不做只读检查）
 *
 * @param m mbuf 指针
 */
#define _M_LEADINGSPACE(m)       ((m)->m_data - (m)->m_extbuf)

/**
 * @brief 计算 mbuf 数据区前部可用空间，只读时为 0
 *
 * @param m mbuf 指针
 */
#define M_LEADINGSPACE(m)        (M_READONLY((m)) ? 0 : _M_LEADINGSPACE((m)))

/**
 * @brief 计算 mbuf 数据末尾之后可用空间的字节数（不做只读检查）
 *
 * @param m mbuf 指针
 */
#define _M_TRAILINGSPACE(m)      ((m)->m_extbuf + (m)->m_extlen - ((m)->m_data + (m)->m_len))

/**
 * @brief 计算 mbuf 数据区尾部可用空间，只读时为 0
 *
 * @param m mbuf 指针
 */
#define M_TRAILINGSPACE(m)       (M_READONLY((m)) ? 0 : _M_TRAILINGSPACE((m)))

/**
 * @brief 获取 mbuf 当前数据指针（即 m_data，不一定是外部存储起始地址）
 *
 * @param m mbuf 指针
 */
#define M_BUFADDR(m)             ((m)->m_data)

/*
 * mbuf 分配类型。
 */
/**
 * @brief mbuf 外部存储的分配类型
 */
enum vmm_mbuf_alloc_types {
    VMM_MBUF_ALLOC_DEFAULT = 0, /**< 默认：优先从外部存储 slab 池分配，池不可用时回退到普通堆 */
    VMM_MBUF_ALLOC_DMA     = 1  /**< 从 DMA 堆分配，使缓冲区可用于 DMA */
};

/*
 * mbuf 接口。
 */
/**
 * @brief 释放一个 mbuf 并返回链中的下一个 mbuf
 *
 * @details 通过 MFREE 取出 m_next 后调用 m_ext_free()，递减外部存储和
 *          mbuf 自身的引用计数，计数减到 0 时真正释放。
 *
 * @param m 待释放的 mbuf 指针，不能为 NULL
 * @return 链中的下一个 mbuf；m 为链尾时返回 NULL
 */
struct vmm_mbuf *m_free(struct vmm_mbuf *m);
/**
 * @brief 分配一个 mbuf
 *
 * @details 优先从 mbuf 内存池分配，失败时回退到普通堆；m_freefn 按
 *          分配来源设置为池释放或堆释放。初始化链表节点、m_list_private、
 *          m_next、m_data、m_len；flags 原样保存到 m_flags，其中包含
 *          M_PKTHDR 时把 m_pktlen 清 0；m_ref 初始化为 1。
 *
 * @param nowait 是否非阻塞（当前未使用）
 * @param flags 标志位（如 M_PKTHDR）
 * @return 成功返回 mbuf 指针，池和堆均分配失败时返回 NULL
 */
struct vmm_mbuf *m_get(int nowait, int flags);
/**
 * @brief 为 mbuf 分配外部存储并挂接
 *
 * @details DMA 类型从 DMA 堆分配；默认类型按大小选择 512/1024/1536/2048
 *          字节的 slab 池，池分配失败时回退到普通堆。成功后会置位对应的
 *          M_EXT_POOL、M_EXT_HEAP 或 M_EXT_DMA 标志，并通过 MEXTADD
 *          把外部存储挂接到 mbuf（引用计数初始化为 1）。
 *
 * @param m mbuf 指针
 * @param size 外部存储大小（字节）
 * @param how 外部存储分配类型
 * @return 成功返回外部存储起始地址（m_extbuf），分配失败返回 NULL
 */
void            *m_ext_get(struct vmm_mbuf *m, uint32_t size, enum vmm_mbuf_alloc_types how);
/**
 * @brief 确保 mbuf 的外部数据位于 DMA 堆中
 *
 * @details 若 m_extbuf 已位于 DMA 堆则直接返回；否则按 m_len 字节分配
 *          DMA 缓冲区，从 m_extbuf 拷贝 m_len 字节，释放旧的外部存储，
 *          再用 MEXTADD 将新缓冲区挂接到 mbuf（m_data 指向新缓冲区起始
 *          位置，外部存储引用计数重置为 1）。不会清除原有的外部存储来源
 *          标志。
 *
 * @param m mbuf 指针
 */
void             m_ext_dma_ensure(struct vmm_mbuf *m);
/**
 * @brief 从 mbuf 链复制指定范围的数据到缓冲区
 *
 * @details 从链首偏移 off 处开始，跨多个 mbuf 复制 len 字节到 vp，
 *          不修改 mbuf 的内容和长度。m 或 vp 为 NULL、off 或 len 为负时
 *          调用 vmm_panic()；不检查 off + len 是否超出链长度。
 *
 * @param m mbuf 链指针
 * @param off 相对链首的复制起始偏移（字节）
 * @param len 复制长度（字节）
 * @param vp 目标缓冲区指针
 */
void             m_copydata(struct vmm_mbuf *m, int off, int len, void *vp);
/**
 * @brief 释放整条 mbuf 链
 *
 * @details 从链首开始逐个调用 MFREE，直到链尾；m 为 NULL 时直接返回。
 *
 * @param m mbuf 链头指针
 */
void             m_freem(struct vmm_mbuf *m);
/**
 * @brief 释放 mbuf 对外部存储和自身的引用
 *
 * @details 先递减外部存储引用计数，减到 0 且未置位 M_EXT_DONTFREE 时
 *          调用 m_extfree 释放外部存储；再递减 mbuf 自身引用计数，减到
 *          0 时调用 m_freefn 释放 mbuf。需要释放而对应函数为 NULL 时
 *          触发 BUG_ON。
 *
 * @note 即使 mbuf 没有外部存储也会递减 ext_refcnt，此时该计数从 0
 *       回绕，但结果非 0，因此不会误释放外部存储。
 *
 * @param m mbuf 指针
 */
void             m_ext_free(struct vmm_mbuf *m);
/**
 * @brief 打印单个 mbuf 的内容用于调试
 *
 * @details 输出 mbuf 头部、报文头、外部存储的各字段，并按以太网帧格式
 *          打印 m_len 字节的数据（前 14 字节按 MAC 地址分组）；不会遍历
 *          m_next 指向的后续 mbuf。
 *
 * @note 假定 m_data 有效且至少可读 14 字节，不检查实际长度。
 *
 * @param m mbuf 指针
 */
void             m_dump(struct vmm_mbuf *m);

/*
 * mbuf 内存池的初始化与退出。
 */
/**
 * @brief 初始化 mbuf 内存池
 *
 * @details 创建可容纳 CONFIG_NET_MBUF_POOL_SIZE 个 mbuf 的对象池，以及
 *          512/1024/1536/2048 字节四种外部存储 slab 池（按
 *          CONFIG_NET_MBUF_EXT_POOL_SIZE_KB 以 1:1:4:2 的权重分配）。
 *          slab 池创建失败时对应项置 NULL，后续分配会回退到普通堆。
 *
 * @return 成功返回 VMM_OK；mbuf 对象池创建失败返回 VMM_ERR_NOMEM
 */
int  vmm_mbufpool_init(void);
/**
 * @brief 退出并销毁 mbuf 内存池
 *
 * @details 销毁 mbuf 对象池以及已创建的外部存储 slab 池。
 */
void vmm_mbufpool_exit(void);

#endif /* __VMM_MBUF_H_ */
