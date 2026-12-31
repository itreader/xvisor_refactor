/**
 * @file inet_chksum.c
 * @brief Internet 校验和的各种参考实现及伪首部、pbuf 链校验和计算。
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

#include "lwip/def.h"
#include "lwip/inet_chksum.h"

#if 0
#include <stddef.h>
#endif
#include <libs/stringlib.h>

/* 以下给出若干简单、正确且可移植的校验和参考实现。校验和通常是应当最先
 * 针对平台优化的环节：如有自己的实现，可将其链接进来并在 cc.h 中把
 * LWIP_CHKSUM 宏指向该例程；也可以把 LWIP_CHKSUM_ALGORITHM 定义为 1、2 或 3，
 * 选择下面提供的实现之一。
 */

#ifndef LWIP_CHKSUM
#define LWIP_CHKSUM lwip_standard_chksum
#ifndef LWIP_CHKSUM_ALGORITHM
#define LWIP_CHKSUM_ALGORITHM 2
#endif
#endif
/* If none set: */
#ifndef LWIP_CHKSUM_ALGORITHM
#define LWIP_CHKSUM_ALGORITHM 0
#endif

#if (LWIP_CHKSUM_ALGORITHM == 1) /* Version #1 */
/**
 * @brief 计算 16 位部分和的参考实现（版本 1，逐字节处理）
 *
 * @details 按网络字节序把相邻两字节拼成一个 16 位字累加，长度剩余 1 字节时
 *          以该字节作为高字节补入；随后折叠进位并用 htons() 调整字节序。
 *
 * @param[in] dataptr 待累加数据的起始地址，可位于任意对齐位置
 * @param[in] len 数据字节数
 *
 * @return 主机字节序的 16 位部分和（未取反）
 *
 * @note len 为 u16_t，单次可累加的数据长度受限于 64KB。
 */
static u16_t lwip_standard_chksum(void *dataptr, u16_t len)
{
    u32_t acc;
    u16_t src;
    u8_t *octetptr;

    acc      = 0;
    /* dataptr may be at odd or even addresses */
    octetptr = (u8_t *)dataptr;

    while (len > 1) {
        /* declare first octet as most significant
           thus assume network order, ignoring host order */
        src = (*octetptr) << 8;
        octetptr++;
        /* declare second octet as least significant */
        src |= (*octetptr);
        octetptr++;
        acc += src;
        len -= 2;
    }

    if (len > 0) {
        /* accumulate remaining octet */
        src = (*octetptr) << 8;
        acc += src;
    }

    /* add deferred carry bits */
    acc = (acc >> 16) + (acc & 0x0000ffffUL);

    if ((acc & 0xffff0000UL) != 0) {
        acc = (acc >> 16) + (acc & 0x0000ffffUL);
    }

    /* This maybe a little confusing: reorder sum using htons()
       instead of ntohs() since it has a little less call overhead.
       The caller must invert bits for Internet sum ! */
    return htons((u16_t)acc);
}
#endif

#if (LWIP_CHKSUM_ALGORITHM == 2) /* Alternative version #2 */
/**
 * @brief 计算 16 位部分和的参考实现（版本 2，按 16 位读取）
 *
 * @details 先单独处理奇地址处的首字节，再按 16 位字批量累加，最后处理剩余的
 *          尾字节；两次折叠为 16 位，起始地址为奇数时交换结果字节。
 *          支持非对齐缓冲区，长度上限 0x20000。
 *
 * @param[in] dataptr 待累加数据的起始地址
 * @param[in] len 数据字节数
 *
 * @return 主机字节序的 16 位部分和（未取反）
 */

static u16_t lwip_standard_chksum(void *dataptr, int len)
{
    u8_t  *pb = (u8_t *)dataptr;
    u16_t *ps, t = 0;
    u32_t  sum = 0;
    int    odd = ((mem_ptr_t)pb & 1);

    /* Get aligned to u16_t */
    if (odd && len > 0) {
        ((u8_t *)&t)[1] = *pb++;
        len--;
    }

    /* Add the bulk of the data */
    ps = (u16_t *)(void *)pb;

    while (len > 1) {
        sum += *ps++;
        len -= 2;
    }

    /* Consume left-over byte, if any */
    if (len > 0) {
        ((u8_t *)&t)[0] = *(u8_t *)ps;
    }

    /* Add end bytes */
    sum += t;

    /* Fold 32-bit sum to 16 bits
       calling this twice is propably faster than if statements... */
    sum = FOLD_U32T(sum);
    sum = FOLD_U32T(sum);

    /* Swap if alignment was odd */
    if (odd) {
        sum = SWAP_BYTES_IN_WORD(sum);
    }

    return (u16_t)sum;
}
#endif

#if (LWIP_CHKSUM_ALGORITHM == 3) /* Alternative version #3 */
/**
 * @brief 计算 16 位部分和的参考实现（版本 3，循环展开优化）
 *
 * @details 单独处理头部奇数字节与尾部零头，主体循环每次读取 8 字节并即时
 *          回加进位；最后折叠为 16 位，起始地址为奇数时交换结果字节。
 *
 * @param[in] dataptr 待累加数据的起始地址，可为奇地址
 * @param[in] len 数据字节数
 *
 * @return 主机字节序的 16 位部分和（未取反）
 */

static u16_t lwip_standard_chksum(void *dataptr, int len)
{
    u8_t  *pb = (u8_t *)dataptr;
    u16_t *ps, t = 0;
    u32_t *pl;
    u32_t  sum = 0, tmp;
    /* starts at odd byte address? */
    int    odd = ((mem_ptr_t)pb & 1);

    if (odd && len > 0) {
        ((u8_t *)&t)[1] = *pb++;
        len--;
    }

    ps = (u16_t *)pb;

    if (((mem_ptr_t)ps & 3) && len > 1) {
        sum += *ps++;
        len -= 2;
    }

    pl = (u32_t *)ps;

    while (len > 7) {
        tmp = sum + *pl++; /* ping */

        if (tmp < sum) {
            tmp++;         /* add back carry */
        }

        sum = tmp + *pl++; /* pong */

        if (sum < tmp) {
            sum++;         /* add back carry */
        }

        len -= 8;
    }

    /* make room in upper bits */
    sum = FOLD_U32T(sum);

    ps  = (u16_t *)pl;

    /* 16-bit aligned word remaining? */
    while (len > 1) {
        sum += *ps++;
        len -= 2;
    }

    /* dangling tail byte remaining? */
    if (len > 0) { /* include odd byte */
        ((u8_t *)&t)[0] = *(u8_t *)ps;
    }

    sum += t; /* add end bytes */

    /* Fold 32-bit sum to 16 bits
       calling this twice is propably faster than if statements... */
    sum = FOLD_U32T(sum);
    sum = FOLD_U32T(sum);

    if (odd) {
        sum = SWAP_BYTES_IN_WORD(sum);
    }

    return (u16_t)sum;
}
#endif

/**
 * @brief 计算 IPv4 下 TCP/UDP 使用的伪首部校验和
 *
 * @details 逐段累加 pbuf 数据并折叠进位，遇到奇数长度分片时交换字节序；
 *          随后加上源/目的地址、协议号与上层长度，折叠两次后取反。
 *          地址须为网络字节序。
 *
 * @param[in] p 参与计算的 pbuf 链（IP 负载部分）
 * @param[in] src 源 IP 地址
 * @param[in] dest 目的 IP 地址
 * @param[in] proto 上层协议号
 * @param[in] proto_len IP 负载长度
 *
 * @return 可直接写入协议首部的 16 位校验和
 */
u16_t inet_chksum_pseudo(struct pbuf *p, ip_addr_t *src, ip_addr_t *dest, u8_t proto, u16_t proto_len)
{
    u32_t        acc;
    u32_t        addr;
    struct pbuf *q;
    u8_t         swapped;

    acc     = 0;
    swapped = 0;

    /* iterate through all pbuf in chain */
    for (q = p; q != NULL; q = q->next) {
        LWIP_DEBUGF(INET_DEBUG, ("inet_chksum_pseudo(): checksumming pbuf %p (has next %p) \n", (void *)q, (void *)q->next));
        acc += LWIP_CHKSUM(q->payload, q->len);
        /*LWIP_DEBUGF(INET_DEBUG, ("inet_chksum_pseudo(): unwrapped lwip_chksum()=%"X32_F" \n", acc));*/
        /* just executing this next line is probably faster that the if statement needed
           to check whether we really need to execute it, and does no harm */
        acc = FOLD_U32T(acc);

        if (q->len % 2 != 0) {
            swapped = 1 - swapped;
            acc     = SWAP_BYTES_IN_WORD(acc);
        }

        /*LWIP_DEBUGF(INET_DEBUG, ("inet_chksum_pseudo(): wrapped lwip_chksum()=%"X32_F" \n", acc));*/
    }

    if (swapped) {
        acc = SWAP_BYTES_IN_WORD(acc);
    }

    addr = ip4_addr_get_u32(src);
    acc += (addr & 0xffffUL);
    acc += ((addr >> 16) & 0xffffUL);
    addr = ip4_addr_get_u32(dest);
    acc += (addr & 0xffffUL);
    acc += ((addr >> 16) & 0xffffUL);
    acc += (u32_t)htons((u16_t)proto);
    acc += (u32_t)htons(proto_len);

    /* Fold 32-bit sum to 16 bits
       calling this twice is propably faster than if statements... */
    acc = FOLD_U32T(acc);
    acc = FOLD_U32T(acc);
    LWIP_DEBUGF(INET_DEBUG, ("inet_chksum_pseudo(): pbuf chain lwip_chksum()=%" X32_F "\n", acc));
    return (u16_t) ~(acc & 0xffffUL);
}

/**
 * @brief 计算仅覆盖部分数据的伪首部校验和
 *
 * @details 与 inet_chksum_pseudo() 相同，但数据部分只累加 pbuf 链的前
 *          chksum_len 个字节，伪首部中的长度仍使用 proto_len；
 *          用于首部与数据分处不同 pbuf、只需校验前段的场景。
 *
 * @param[in] p 参与计算的 pbuf 链
 * @param[in] src 源 IP 地址
 * @param[in] dest 目的 IP 地址
 * @param[in] proto 上层协议号
 * @param[in] proto_len IP 负载总长度（写入伪首部）
 * @param[in] chksum_len 实际参与累加的数据字节数
 *
 * @return 16 位校验和
 *
 * @note 奇偶补偿依据 q->len 而非本次实际累加的 chklen，当 chksum_len 截断在分片中间时字节交换补偿可能不正确。属代码现状，本批仅登记不改。
 */
u16_t inet_chksum_pseudo_partial(struct pbuf *p, ip_addr_t *src, ip_addr_t *dest, u8_t proto, u16_t proto_len, u16_t chksum_len)
{
    u32_t        acc;
    u32_t        addr;
    struct pbuf *q;
    u8_t         swapped;
    u16_t        chklen;

    acc     = 0;
    swapped = 0;

    /* iterate through all pbuf in chain */
    for (q = p; (q != NULL) && (chksum_len > 0); q = q->next) {
        LWIP_DEBUGF(INET_DEBUG, ("inet_chksum_pseudo(): checksumming pbuf %p (has next %p) \n", (void *)q, (void *)q->next));
        chklen = q->len;

        if (chklen > chksum_len) {
            chklen = chksum_len;
        }

        acc += LWIP_CHKSUM(q->payload, chklen);
        chksum_len -= chklen;
        LWIP_ASSERT("delete me", chksum_len < 0x7fff);
        /*LWIP_DEBUGF(INET_DEBUG, ("inet_chksum_pseudo(): unwrapped lwip_chksum()=%"X32_F" \n", acc));*/
        /* fold the upper bit down */
        acc = FOLD_U32T(acc);

        if (q->len % 2 != 0) {
            swapped = 1 - swapped;
            acc     = SWAP_BYTES_IN_WORD(acc);
        }

        /*LWIP_DEBUGF(INET_DEBUG, ("inet_chksum_pseudo(): wrapped lwip_chksum()=%"X32_F" \n", acc));*/
    }

    if (swapped) {
        acc = SWAP_BYTES_IN_WORD(acc);
    }

    addr = ip4_addr_get_u32(src);
    acc += (addr & 0xffffUL);
    acc += ((addr >> 16) & 0xffffUL);
    addr = ip4_addr_get_u32(dest);
    acc += (addr & 0xffffUL);
    acc += ((addr >> 16) & 0xffffUL);
    acc += (u32_t)htons((u16_t)proto);
    acc += (u32_t)htons(proto_len);

    /* Fold 32-bit sum to 16 bits
       calling this twice is propably faster than if statements... */
    acc = FOLD_U32T(acc);
    acc = FOLD_U32T(acc);
    LWIP_DEBUGF(INET_DEBUG, ("inet_chksum_pseudo(): pbuf chain lwip_chksum()=%" X32_F "\n", acc));
    return (u16_t) ~(acc & 0xffffUL);
}

/**
 * @brief 计算一段内存区域的 Internet 校验和
 *
 * @details 直接对 LWIP_CHKSUM() 得到的部分和取反，主要供 IP 与 ICMP 使用。
 *
 * @param[in] dataptr 缓冲区起始地址（无对齐要求）
 * @param[in] len 缓冲区字节数
 *
 * @return 可直接写入协议首部的 16 位校验和
 */

u16_t inet_chksum(void *dataptr, u16_t len)
{
    return ~LWIP_CHKSUM(dataptr, len);
}

/**
 * @brief 计算 pbuf 链的 Internet 校验和（不含伪首部）
 *
 * @details 逐段累加并折叠进位，遇到奇数长度分片时交换字节序，最终取反。
 *
 * @param[in] p 参与计算的 pbuf 链
 *
 * @return 可直接写入协议首部的 16 位校验和
 */
u16_t inet_chksum_pbuf(struct pbuf *p)
{
    u32_t        acc;
    struct pbuf *q;
    u8_t         swapped;

    acc     = 0;
    swapped = 0;

    for (q = p; q != NULL; q = q->next) {
        acc += LWIP_CHKSUM(q->payload, q->len);
        acc = FOLD_U32T(acc);

        if (q->len % 2 != 0) {
            swapped = 1 - swapped;
            acc     = SWAP_BYTES_IN_WORD(acc);
        }
    }

    if (swapped) {
        acc = SWAP_BYTES_IN_WORD(acc);
    }

    return (u16_t) ~(acc & 0xffffUL);
}

/* These are some implementations for LWIP_CHKSUM_COPY, which copies data
 * like MEMCPY but generates a checksum at the same time. Since this is a
 * performance-sensitive function, you might want to create your own version
 * in assembly targeted at your hardware by defining it in lwipopts.h:
 *   #define LWIP_CHKSUM_COPY(dst, src, len) your_chksum_copy(dst, src, len)
 */

#if (LWIP_CHKSUM_COPY_ALGORITHM == 1) /* Version #1 */
/**
 * @brief 拷贝数据并同时计算其校验和（简单实现）
 *
 * @details 先调用 MEMCPY() 完成拷贝，再对目标缓冲区调用 LWIP_CHKSUM()；
 *          仅在 LWIP_CHKSUM_COPY_ALGORITHM == 1 时编译。
 *
 * @param[out] dst 目标缓冲区
 * @param[in] src 源缓冲区
 * @param[in] len 字节数
 *
 * @return 目标数据的 16 位部分和（未取反）
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









u16_t lwip_chksum_copy(void *dst, const void *src, u16_t len)
{
    MEMCPY(dst, src, len);
    return LWIP_CHKSUM(dst, len);
}
#endif /* (LWIP_CHKSUM_COPY_ALGORITHM == 1) */
