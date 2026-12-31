/**
 * @file inet6.c
 * @brief TCP/IPv6 各模块共用的通用函数（Internet 校验和计算与字节序处理）。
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
#include "lwip/inet.h"

/**
 * @brief 累加内存区域中的全部 16 位字（含奇数字节）
 *
 * @details 供其他校验和函数调用的内部辅助函数，以 16 位为单位累加；
 *          长度剩余 1 字节时尝试按高字节对齐补入。
 *
 * @param[in] dataptr 待累加数据的起始地址
 * @param[in] len 数据字节数
 *
 * @return 32 位累加和（尚未折叠进位）
 *
 * @note 处理尾部奇数字节时读取的是 dataptr 所指的首字节而非末尾字节，指针也未前移，奇数长度数据的校验和可能不正确。属代码现状，本批仅登记不改。
 */

static u32_t chksum(void *dataptr, u16_t len)
{
    u16_t *sdataptr = dataptr;
    u32_t  acc;

    for (acc = 0; len > 1; len -= 2) {
        acc += *sdataptr++;
    }

    /* add up any odd byte */
    if (len == 1) {
        acc += htons((u16_t)(*(u8_t *)dataptr) << 8);
    }

    return acc;
}

/**
 * @brief 计算 IPv6 下 TCP/UDP 使用的伪首部校验和
 *
 * @details 累加 pbuf 链数据、源与目的 IPv6 地址（各 16 字节）、协议号和
 *          上层长度；对奇数字节的分片做字节交换补偿，最后折叠进位并取反。
 *
 * @param[in] p pbuf 链
 * @param[in] src 源 IPv6 地址
 * @param[in] dest 目的 IPv6 地址
 * @param[in] proto 上层协议号
 * @param[in] proto_len 上层协议数据长度
 *
 * @return 16 位校验和（网络字节序）
 */

u16_t inet_chksum_pseudo(struct pbuf *p, struct ip_addr *src, struct ip_addr *dest, u8_t proto, u32_t proto_len)
{
    u32_t        acc;
    struct pbuf *q;
    u8_t         swapped, i;

    acc     = 0;
    swapped = 0;

    for (q = p; q != NULL; q = q->next) {
        acc += chksum(q->payload, q->len);

        while (acc >> 16) {
            acc = (acc & 0xffff) + (acc >> 16);
        }

        if (q->len % 2 != 0) {
            swapped = 1 - swapped;
            acc     = ((acc & 0xff) << 8) | ((acc & 0xff00) >> 8);
        }
    }

    if (swapped) {
        acc = ((acc & 0xff) << 8) | ((acc & 0xff00) >> 8);
    }

    for (i = 0; i < 8; i++) {
        acc += ((u16_t *)src->addr)[i] & 0xffff;
        acc += ((u16_t *)dest->addr)[i] & 0xffff;

        while (acc >> 16) {
            acc = (acc & 0xffff) + (acc >> 16);
        }
    }

    acc += (u16_t)htons((u16_t)proto);
    acc += ((u16_t *)&proto_len)[0] & 0xffff;
    acc += ((u16_t *)&proto_len)[1] & 0xffff;

    while (acc >> 16) {
        acc = (acc & 0xffff) + (acc >> 16);
    }

    return ~(acc & 0xffff);
}

/**
 * @brief 计算一段内存区域的 Internet 校验和
 *
 * @details 在 chksum() 的累加结果上折叠进位并取反，主要用于 IP 与 ICMPv6 报文。
 *
 * @param[in] dataptr 数据起始地址
 * @param[in] len 数据字节数
 *
 * @return 16 位校验和
 */

u16_t inet_chksum(void *dataptr, u16_t len)
{
    u32_t acc, sum;

    acc = chksum(dataptr, len);
    sum = (acc & 0xffff) + (acc >> 16);
    sum += (sum >> 16);
    return ~(sum & 0xffff);
}

/**
 * @brief 计算 pbuf 链的 Internet 校验和（不含伪首部）
 *
 * @details 逐段累加并折叠进位，遇到奇数长度的分片时尝试交换字节序。
 *
 * @param[in] p pbuf 链
 *
 * @return 16 位校验和
 *
 * @note 交换字节的表达式受 C 运算符优先级影响（先移位后按位与），实际并未交换任何位，奇数长度分片链的校验和可能错误。属代码现状，本批仅登记不改。
 */

u16_t inet_chksum_pbuf(struct pbuf *p)
{
    u32_t        acc;
    struct pbuf *q;
    u8_t         swapped;

    acc     = 0;
    swapped = 0;

    for (q = p; q != NULL; q = q->next) {
        acc += chksum(q->payload, q->len);

        while (acc >> 16) {
            acc = (acc & 0xffff) + (acc >> 16);
        }

        if (q->len % 2 != 0) {
            swapped = 1 - swapped;
            acc     = (acc & 0xff << 8) | (acc & 0xff00 >> 8);
        }
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (swapped) {
        acc = ((acc & 0xff) << 8) | ((acc & 0xff00) >> 8);
    }

    return ~(acc & 0xffff);
}
