/**
 * @file memp.c
 * @brief lwIP 固定大小内存池管理器。
 *
 * Dynamic pool memory manager
 *
 * lwIP has dedicated pools for many structures (netconn, protocol control blocks,
 * packet buffers, ...). All these pools are managed here.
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

#include "lwip/api.h"
#include "lwip/api_msg.h"
#include "lwip/dns.h"
#include "lwip/igmp.h"
#include "lwip/ip_frag.h"
#include "lwip/memp.h"
#include "lwip/pbuf.h"
#include "lwip/raw.h"
#include "lwip/snmp_msg.h"
#include "lwip/snmp_structs.h"
#include "lwip/stats.h"
#include "lwip/sys.h"
#include "lwip/tcp_impl.h"
#include "lwip/tcpip.h"
#include "lwip/timers.h"
#include "lwip/udp.h"
#include "netif/etharp.h"
#include "netif/ppp_oe.h"

#include <libs/stringlib.h>

#if !MEMP_MEM_MALLOC /* don't build if not configured for use in lwipopts.h */

struct memp {
    struct memp *next;
#if MEMP_OVERFLOW_CHECK
    const char *file;
    int         line;
#endif /* MEMP_OVERFLOW_CHECK */
};

#if MEMP_OVERFLOW_CHECK
/* if MEMP_OVERFLOW_CHECK is turned on, we reserve some bytes at the beginning
 * and at the end of each element, initialize them as 0xcd and check
 * them later. */
/* If MEMP_OVERFLOW_CHECK is >= 2, on every call to memp_malloc or memp_free,
 * every single element in each pool is checked!
 * This is VERY SLOW but also very helpful. */
/* MEMP_SANITY_REGION_BEFORE and MEMP_SANITY_REGION_AFTER can be overridden in
 * lwipopts.h to change the amount reserved for checking. */
#ifndef MEMP_SANITY_REGION_BEFORE
#define MEMP_SANITY_REGION_BEFORE 16
#endif /* MEMP_SANITY_REGION_BEFORE*/
#if MEMP_SANITY_REGION_BEFORE > 0
#define MEMP_SANITY_REGION_BEFORE_ALIGNED LWIP_MEM_ALIGN_SIZE(MEMP_SANITY_REGION_BEFORE)
#else
#define MEMP_SANITY_REGION_BEFORE_ALIGNED 0
#endif /* MEMP_SANITY_REGION_BEFORE*/
#ifndef MEMP_SANITY_REGION_AFTER
#define MEMP_SANITY_REGION_AFTER 16
#endif /* MEMP_SANITY_REGION_AFTER*/
#if MEMP_SANITY_REGION_AFTER > 0
#define MEMP_SANITY_REGION_AFTER_ALIGNED LWIP_MEM_ALIGN_SIZE(MEMP_SANITY_REGION_AFTER)
#else
#define MEMP_SANITY_REGION_AFTER_ALIGNED 0
#endif /* MEMP_SANITY_REGION_AFTER*/

/* MEMP_SIZE: save space for struct memp and for sanity check */
#define MEMP_SIZE          (LWIP_MEM_ALIGN_SIZE(sizeof(struct memp)) + MEMP_SANITY_REGION_BEFORE_ALIGNED)
#define MEMP_ALIGN_SIZE(x) (LWIP_MEM_ALIGN_SIZE(x) + MEMP_SANITY_REGION_AFTER_ALIGNED)

#else /* MEMP_OVERFLOW_CHECK */

/* No sanity checks
 * We don't need to preserve the struct memp while not allocated, so we
 * can save a little space and set MEMP_SIZE to 0.
 */
#define MEMP_SIZE          0
#define MEMP_ALIGN_SIZE(x) (LWIP_MEM_ALIGN_SIZE(x))

#endif /* MEMP_OVERFLOW_CHECK */

/** This array holds the first free element of each pool.
 *  Elements form a linked list. */
static struct memp *memp_tab[MEMP_MAX];

#else /* MEMP_MEM_MALLOC */

#define MEMP_ALIGN_SIZE(x) (LWIP_MEM_ALIGN_SIZE(x))

#endif /* MEMP_MEM_MALLOC */

/** This array holds the element sizes of each pool. */
#if !MEM_USE_POOLS && !MEMP_MEM_MALLOC
static
#endif
    const u16_t memp_sizes[MEMP_MAX] = {
#define LWIP_MEMPOOL(name, num, size, desc) LWIP_MEM_ALIGN_SIZE(size),
#include "lwip/memp_std.h"
};

#if !MEMP_MEM_MALLOC /* don't build if not configured for use in lwipopts.h */

/** This array holds the number of elements in each pool. */
static const u16_t memp_num[MEMP_MAX] = {
#define LWIP_MEMPOOL(name, num, size, desc) (num),
#include "lwip/memp_std.h"
};

/** This array holds a textual description of each pool. */
#ifdef LWIP_DEBUG
static const char *memp_desc[MEMP_MAX] = {
#define LWIP_MEMPOOL(name, num, size, desc) (desc),
#include "lwip/memp_std.h"
};
#endif /* LWIP_DEBUG */

#if MEMP_SEPARATE_POOLS

/** This creates each memory pool. These are named memp_memory_XXX_base (where
 * XXX is the name of the pool defined in memp_std.h).
 * To relocate a pool, declare it as extern in cc.h. Example for GCC:
 *   extern u8_t __attribute__((section(".onchip_mem"))) memp_memory_UDP_PCB_base[];
 */
#define LWIP_MEMPOOL(name, num, size, desc) u8_t memp_memory_##name##_base[((num) * (MEMP_SIZE + MEMP_ALIGN_SIZE(size)))];
#include "lwip/memp_std.h"

/** This array holds the base of each memory pool. */
static u8_t *const memp_bases[] = {
#define LWIP_MEMPOOL(name, num, size, desc) memp_memory_##name##_base,
#include "lwip/memp_std.h"
};

#else /* MEMP_SEPARATE_POOLS */

/** This is the actual memory used by the pools (all pools in one big block). */
static u8_t memp_memory
    [MEM_ALIGNMENT - 1
#define LWIP_MEMPOOL(name, num, size, desc) +((num) * (MEMP_SIZE + MEMP_ALIGN_SIZE(size)))
#include "lwip/memp_std.h"
];

#endif /* MEMP_SEPARATE_POOLS */

#if MEMP_SANITY_CHECK
/**
 * @brief 检查各内存池的空闲链表是否成环。
 *
 * @details 对每个池使用 Floyd 判圈算法：慢指针每次前进一个元素，快指针每次
 *          前进两个元素，若两者相遇说明链表存在环。
 *
 * @return 所有池的链表均无环时返回 1，发现环时返回 0
 */
static int memp_sanity(void)
{
    s16_t        i;
    struct memp *t, *h;

    for (i = 0; i < MEMP_MAX; i++) {
        t = memp_tab[i];

        if (t != NULL) {
            for (h = t->next; (t != NULL) && (h != NULL); t = t->next, h = (((h->next != NULL) && (h->next->next != NULL)) ? h->next->next : NULL)) {
                if (t == h) {
                    return 0;
                }
            }
        }
    }

    return 1;
}
#endif /* MEMP_SANITY_CHECK*/
#if MEMP_OVERFLOW_CHECK
#if defined(LWIP_DEBUG) && MEMP_STATS
static const char *memp_overflow_names[] = {
#define LWIP_MEMPOOL(name, num, size, desc) "/" desc,
#include "lwip/memp_std.h"
};
#endif

/**
 * @brief 检查一个内存池元素尾部的保护区域是否被改写。
 *
 * @details 保护区域位于元素数据之后，长度为 MEMP_SANITY_REGION_AFTER_ALIGNED，
 *          初始化时全部填 0xcd。逐个字节比较，发现不等于 0xcd 时拼接出错池号
 *          与池名并触发断言。
 *
 * @param[in] p         待检查的内存池元素
 * @param[in] memp_type 该元素所属的池编号
 */
static void memp_overflow_check_element_overflow(struct memp *p, u16_t memp_type)
{
    u16_t k;
    u8_t *m;
#if MEMP_SANITY_REGION_AFTER_ALIGNED > 0
    m = (u8_t *)p + MEMP_SIZE + memp_sizes[memp_type];

    for (k = 0; k < MEMP_SANITY_REGION_AFTER_ALIGNED; k++) {
        if (m[k] != 0xcd) {
            char errstr[128] = "detected memp overflow in pool ";
            char digit[]     = "0";

            if (memp_type >= 10) {
                digit[0] = '0' + (memp_type / 10);
                strcat(errstr, digit);
            }

            digit[0] = '0' + (memp_type % 10);
            strcat(errstr, digit);
#if defined(LWIP_DEBUG) && MEMP_STATS
            strcat(errstr, memp_overflow_names[memp_type]);
#endif
            LWIP_ASSERT(errstr, 0);
        }
    }

#endif
}

/**
 * @brief 检查一个内存池元素头部的保护区域是否被改写。
 *
 * @details 保护区域位于元素数据之前，长度为 MEMP_SANITY_REGION_BEFORE_ALIGNED，
 *          初始化时全部填 0xcd。逐个字节比较，发现不等于 0xcd 时拼接出错池号
 *          与池名并触发断言。
 *
 * @param[in] p         待检查的内存池元素
 * @param[in] memp_type 该元素所属的池编号
 */
static void memp_overflow_check_element_underflow(struct memp *p, u16_t memp_type)
{
    u16_t k;
    u8_t *m;
#if MEMP_SANITY_REGION_BEFORE_ALIGNED > 0
    m = (u8_t *)p + MEMP_SIZE - MEMP_SANITY_REGION_BEFORE_ALIGNED;

    for (k = 0; k < MEMP_SANITY_REGION_BEFORE_ALIGNED; k++) {
        if (m[k] != 0xcd) {
            char errstr[128] = "detected memp underflow in pool ";
            char digit[]     = "0";

            if (memp_type >= 10) {
                digit[0] = '0' + (memp_type / 10);
                strcat(errstr, digit);
            }

            digit[0] = '0' + (memp_type % 10);
            strcat(errstr, digit);
#if defined(LWIP_DEBUG) && MEMP_STATS
            strcat(errstr, memp_overflow_names[memp_type]);
#endif
            LWIP_ASSERT(errstr, 0);
        }
    }

#endif
}

/**
 * @brief 遍历所有池的所有元素，检查头部与尾部保护区。
 *
 * @details 第一轮从 memp_memory 起始按池顺序逐个元素调用
 *          memp_overflow_check_element_overflow()，第二轮再调用
 *          memp_overflow_check_element_underflow()。
 *
 * @note 该检查逐个元素扫描全部池，开销很大，仅在 MEMP_OVERFLOW_CHECK >= 2
 *       时于每次 memp_malloc()/memp_free() 中调用。
 */
static void memp_overflow_check_all(void)
{
    u16_t        i, j;
    struct memp *p;

    p = (struct memp *)LWIP_MEM_ALIGN(memp_memory);

    for (i = 0; i < MEMP_MAX; ++i) {
        p = p;

        for (j = 0; j < memp_num[i]; ++j) {
            memp_overflow_check_element_overflow(p, i);
            p = (struct memp *)((u8_t *)p + MEMP_SIZE + memp_sizes[i] + MEMP_SANITY_REGION_AFTER_ALIGNED);
        }
    }

    p = (struct memp *)LWIP_MEM_ALIGN(memp_memory);

    for (i = 0; i < MEMP_MAX; ++i) {
        p = p;

        for (j = 0; j < memp_num[i]; ++j) {
            memp_overflow_check_element_underflow(p, i);
            p = (struct memp *)((u8_t *)p + MEMP_SIZE + memp_sizes[i] + MEMP_SANITY_REGION_AFTER_ALIGNED);
        }
    }
}

/**
 * @brief 把所有内存池元素的头部、尾部保护区初始化为 0xcd。
 *
 * @details 从 memp_memory 起始按池顺序遍历每个元素，按
 *          MEMP_SANITY_REGION_BEFORE_ALIGNED / MEMP_SANITY_REGION_AFTER_ALIGNED
 *          的长度分别用 memset() 填充 0xcd，便于后续检测越界写。
 */
static void memp_overflow_init(void)
{
    u16_t        i, j;
    struct memp *p;
    u8_t        *m;

    p = (struct memp *)LWIP_MEM_ALIGN(memp_memory);

    for (i = 0; i < MEMP_MAX; ++i) {
        p = p;

        for (j = 0; j < memp_num[i]; ++j) {
#if MEMP_SANITY_REGION_BEFORE_ALIGNED > 0
            m = (u8_t *)p + MEMP_SIZE - MEMP_SANITY_REGION_BEFORE_ALIGNED;
            memset(m, 0xcd, MEMP_SANITY_REGION_BEFORE_ALIGNED);
#endif
#if MEMP_SANITY_REGION_AFTER_ALIGNED > 0
            m = (u8_t *)p + MEMP_SIZE + memp_sizes[i];
            memset(m, 0xcd, MEMP_SANITY_REGION_AFTER_ALIGNED);
#endif
            p = (struct memp *)((u8_t *)p + MEMP_SIZE + memp_sizes[i] + MEMP_SANITY_REGION_AFTER_ALIGNED);
        }
    }
}
#endif /* MEMP_OVERFLOW_CHECK */

/**
 * @brief 初始化内存池模块。
 *
 * @details 先把每个池的 used/max/err 统计清零、avail 置为池元素个数；随后对
 *          每个池把 memp_memory（或 MEMP_SEPARATE_POOLS 下的 memp_bases[i]）
 *          切分成 memp_num[i] 个元素并头插成空闲单链表，memp_tab[i] 指向表头。
 *          若开启 MEMP_OVERFLOW_CHECK，最后初始化保护区并完整自检一次。
 */
void memp_init(void)
{
    struct memp *memp;
    u16_t        i, j;

    for (i = 0; i < MEMP_MAX; ++i) {
        MEMP_STATS_AVAIL(used, i, 0);
        MEMP_STATS_AVAIL(max, i, 0);
        MEMP_STATS_AVAIL(err, i, 0);
        MEMP_STATS_AVAIL(avail, i, memp_num[i]);
    }

#if !MEMP_SEPARATE_POOLS
    memp = (struct memp *)LWIP_MEM_ALIGN(memp_memory);
#endif /* !MEMP_SEPARATE_POOLS */

    /* for every pool: */
    for (i = 0; i < MEMP_MAX; ++i) {
        memp_tab[i] = NULL;
#if MEMP_SEPARATE_POOLS
        memp = (struct memp *)memp_bases[i];
#endif /* MEMP_SEPARATE_POOLS */

        /* create a linked list of memp elements */
        for (j = 0; j < memp_num[i]; ++j) {
            memp->next  = memp_tab[i];
            memp_tab[i] = memp;
            memp        = (struct memp *)(void *)((u8_t *)memp + MEMP_SIZE + memp_sizes[i]
#if MEMP_OVERFLOW_CHECK
                                           + MEMP_SANITY_REGION_AFTER_ALIGNED
#endif
            );
        }
    }

#if MEMP_OVERFLOW_CHECK
    memp_overflow_init();
    /* check everything a first time to see if it worked */
    memp_overflow_check_all();
#endif /* MEMP_OVERFLOW_CHECK */
}

/**
 * @brief 从指定内存池中取出一个空闲元素。
 *
 * @details 先断言 type 小于 MEMP_MAX；加中断保护后（MEMP_OVERFLOW_CHECK >= 2
 *          时先做全池检查），取 memp_tab[type] 表头元素并把表头后移；调试配置
 *          下记录调用者的文件名与行号，递增 used 统计，最后返回跳过元素头
 *          （MEMP_SIZE）后的数据地址。池为空时不修改链表，仅递增 err 统计并
 *          返回 NULL。
 *
 * @param[in] type         要分配的池编号
 * @param[in] file         调用者文件名（仅 MEMP_OVERFLOW_CHECK 版本）
 * @param[in] line         调用者行号（仅 MEMP_OVERFLOW_CHECK 版本）
 *
 * @return 成功时返回池元素的数据指针；池已耗尽时返回 NULL
 */
void *
#if !MEMP_OVERFLOW_CHECK
memp_malloc(memp_t type)
#else
memp_malloc_fn(memp_t type, const char *file, const int line)
#endif
{
    struct memp *memp;
    SYS_ARCH_DECL_PROTECT(old_level);

    LWIP_ERROR("memp_malloc: type < MEMP_MAX", (type < MEMP_MAX), return NULL;);

    SYS_ARCH_PROTECT(old_level);
#if MEMP_OVERFLOW_CHECK >= 2
    memp_overflow_check_all();
#endif /* MEMP_OVERFLOW_CHECK >= 2 */

    memp = memp_tab[type];

    if (memp != NULL) {
        memp_tab[type] = memp->next;
#if MEMP_OVERFLOW_CHECK
        memp->next = NULL;
        memp->file = file;
        memp->line = line;
#endif /* MEMP_OVERFLOW_CHECK */
        MEMP_STATS_INC_USED(used, type);
        LWIP_ASSERT("memp_malloc: memp properly aligned", ((mem_ptr_t)memp % MEM_ALIGNMENT) == 0);
        memp = (struct memp *)(void *)((u8_t *)memp + MEMP_SIZE);
    } else {
        LWIP_DEBUGF(MEMP_DEBUG | LWIP_DBG_LEVEL_SERIOUS, ("memp_malloc: out of memory in pool %s\n", memp_desc[type]));
        MEMP_STATS_INC(err, type);
    }

    SYS_ARCH_UNPROTECT(old_level);

    return memp;
}

/**
 * @brief 把一个元素归还到它所属的内存池。
 *
 * @details NULL 直接返回；校验指针对齐后由数据指针减去 MEMP_SIZE 得到元素头。
 *          加中断保护后（MEMP_OVERFLOW_CHECK 开启时先做保护区检查），递减 used
 *          统计，把元素头插到 memp_tab[type] 链表首部；若开启 MEMP_SANITY_CHECK
 *          再断言链表无环。
 *
 * @param[in] type 元素所属的池编号
 * @param[in] mem  待归还的元素指针（memp_malloc() 的返回值）
 */
void memp_free(memp_t type, void *mem)
{
    struct memp *memp;
    SYS_ARCH_DECL_PROTECT(old_level);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (mem == NULL) {
        return;
    }

    LWIP_ASSERT("memp_free: mem properly aligned", ((mem_ptr_t)mem % MEM_ALIGNMENT) == 0);

    memp = (struct memp *)(void *)((u8_t *)mem - MEMP_SIZE);

    SYS_ARCH_PROTECT(old_level);
#if MEMP_OVERFLOW_CHECK
#if MEMP_OVERFLOW_CHECK >= 2
    memp_overflow_check_all();
#else
    memp_overflow_check_element_overflow(memp, type);
    memp_overflow_check_element_underflow(memp, type);
#endif /* MEMP_OVERFLOW_CHECK >= 2 */
#endif /* MEMP_OVERFLOW_CHECK */

    MEMP_STATS_DEC(used, type);

    memp->next     = memp_tab[type];
    memp_tab[type] = memp;

#if MEMP_SANITY_CHECK
    LWIP_ASSERT("memp sanity", memp_sanity());
#endif /* MEMP_SANITY_CHECK */

    SYS_ARCH_UNPROTECT(old_level);
}

#endif /* MEMP_MEM_MALLOC */
