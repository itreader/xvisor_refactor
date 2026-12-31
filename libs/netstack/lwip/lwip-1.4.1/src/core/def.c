/**
 * @file def.c
 * @brief 协议栈通用辅助函数（可移植的 16/32 位字节序转换参考实现）。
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
 * Author: Simon Goldschmidt
 *
 */

#include "lwip/def.h"
#include "lwip/opt.h"

/**
 * 以下为字节交换函数的参考实现，目标是简单、正确且完全可移植。
 * 字节交换是应当针对具体架构优化的环节：移植时可在 cc.h 中将
 * LWIP_PLATFORM_BYTESWAP 置为 1，并把 LWIP_PLATFORM_HTONS 与
 * LWIP_PLATFORM_HTONL 宏指向架构相关的实现。
 *
 * 注意 ntohs() 与 ntohl() 仅是对应 htons()/htonl() 的引用。
 */

#if (LWIP_PLATFORM_BYTESWAP == 0) && (BYTE_ORDER == LITTLE_ENDIAN)

/**
 * @brief 将 16 位整数由主机字节序转换为网络字节序
 *
 * @param[in] n 主机字节序的 16 位整数
 *
 * @return 网络字节序（大端）的 16 位整数
 */
u16_t lwip_htons(u16_t n)
{
    return ((n & 0xff) << 8) | ((n & 0xff00) >> 8);
}

/**
 * @brief 将 16 位整数由网络字节序转换为主机字节序
 *
 * @param[in] n 网络字节序的 16 位整数
 *
 * @return 主机字节序的 16 位整数
 */
u16_t lwip_ntohs(u16_t n)
{
    return lwip_htons(n);
}

/**
 * @brief 将 32 位整数由主机字节序转换为网络字节序
 *
 * @param[in] n 主机字节序的 32 位整数
 *
 * @return 网络字节序（大端）的 32 位整数
 */
u32_t lwip_htonl(u32_t n)
{
    return ((n & 0xff) << 24) | ((n & 0xff00) << 8) | ((n & 0xff0000UL) >> 8) | ((n & 0xff000000UL) >> 24);
}

/**
 * @brief 将 32 位整数由网络字节序转换为主机字节序
 *
 * @param[in] n 网络字节序的 32 位整数
 *
 * @return 主机字节序的 32 位整数
 */
u32_t lwip_ntohl(u32_t n)
{
    return lwip_htonl(n);
}

#endif /* (LWIP_PLATFORM_BYTESWAP == 0) && (BYTE_ORDER == LITTLE_ENDIAN) */
