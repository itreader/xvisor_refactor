/**
 * @file ip_addr.c
 * @brief IPv4 地址工具实现（广播/掩码判断、点分十进制与二进制地址互转）。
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

#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/opt.h"

/* used by IP_ADDR_ANY and IP_ADDR_BROADCAST in ip_addr.h */
const ip_addr_t ip_addr_any       = {IPADDR_ANY};
const ip_addr_t ip_addr_broadcast = {IPADDR_BROADCAST};

/**
 * @brief 判断给定 IPv4 地址是否为某网络接口上的广播地址
 *
 * @details 全 1（255.255.255.255）或全 0 的地址视为广播；接口未置位
 *          NETIF_FLAG_BROADCAST 时视为不支持广播；与接口自身地址相同则不是广播；
 *          与接口同子网且主机位全 1 时为子网广播地址。
 *
 * @param[in] addr 待检查的 IPv4 地址（网络字节序）
 * @param[in] netif 用于比较的网络接口
 *
 * @return 是广播地址返回 1，否则返回 0
 */
u8_t ip4_addr_isbroadcast(u32_t addr, const struct netif *netif)
{
    ip_addr_t ipaddr;
    ip4_addr_set_u32(&ipaddr, addr);

    /* all ones (broadcast) or all zeroes (old skool broadcast) */
    if ((~addr == IPADDR_ANY) || (addr == IPADDR_ANY)) {
        return 1;
        /* no broadcast support on this network interface? */
    } else if ((netif->flags & NETIF_FLAG_BROADCAST) == 0) {
        /* the given address cannot be a broadcast address
         * nor can we check against any broadcast addresses */
        return 0;
        /* address matches network interface address exactly? => no broadcast */
    } else if (addr == ip4_addr_get_u32(&netif->ip_addr)) {
        return 0;
        /*  on the same (sub) network... */
    } else if (
        ip_addr_netcmp(&ipaddr, &(netif->ip_addr), &(netif->netmask))
        /* ...and host identifier bits are all ones? =>... */
        && ((addr & ~ip4_addr_get_u32(&netif->netmask)) == (IPADDR_BROADCAST & ~ip4_addr_get_u32(&netif->netmask)))) {
        /* => network broadcast address */
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 检查 IPv4 子网掩码是否合法
 *
 * @details 先转换为主机字节序，再要求高位连续为 1、其后全部为 0。
 *
 * @param[in] netmask 待检查的子网掩码（网络字节序）
 *
 * @return 合法返回 1，不合法返回 0
 */
u8_t ip4_addr_netmask_valid(u32_t netmask)
{
    u32_t mask;
    u32_t nm_hostorder = lwip_htonl(netmask);

    /* first, check for the first zero */
    for (mask = 1UL << 31; mask != 0; mask >>= 1) {
        if ((nm_hostorder & mask) == 0) {
            break;
        }
    }

    /* then check that there is no one */
    for (; mask != 0; mask >>= 1) {
        if ((nm_hostorder & mask) != 0) {
            /* there is a one after the first zero -> invalid */
            return 0;
        }
    }

    /* no one after the first zero -> valid */
    return 1;
}

/* Here for now until needed in other places in lwIP */
#ifndef isprint
#define in_range(c, lo, up) ((u8_t)c >= lo && (u8_t)c <= up)
#define isprint(c)          in_range(c, 0x20, 0x7f)
#define isdigit(c)          in_range(c, '0', '9')
#define isxdigit(c)         (isdigit(c) || in_range(c, 'a', 'f') || in_range(c, 'A', 'F'))
#define islower(c)          in_range(c, 'a', 'z')
#define isspace(c)          (c == ' ' || c == '\f' || c == '\n' || c == '\r' || c == '\t' || c == '\v')
#endif

/**
 * @brief 将点分十进制字符串转换为 IPv4 地址
 *
 * @param[in] cp 以 '\0' 结尾的地址字符串
 *
 * @return 成功返回网络字节序地址，失败返回 IPADDR_NONE（255.255.255.255）
 *
 * @note 失败返回值与合法的广播地址 255.255.255.255 无法区分，需要区分时应使用 ipaddr_aton()。
 */
u32_t ipaddr_addr(const char *cp)
{
    ip_addr_t val;

    if (ipaddr_aton(cp, &val)) {
        return ip4_addr_get_u32(&val);
    }

    return (IPADDR_NONE);
}

/**
 * @brief 解析 IPv4 地址字符串并转换为二进制地址
 *
 * @details 支持 a.b.c.d、a.b.c、a.b、a 四种形式；每段支持十进制、以 0 开头的
 *          八进制以及以 0x 开头的十六进制；地址末尾允许空白字符。
 *          相比 inet_addr，可通过返回值区分解析失败与本地广播地址。
 *
 * @param[in] cp 以 '\0' 结尾的地址字符串
 * @param[out] addr 解析结果（网络字节序）；为 NULL 时只做语法校验
 *
 * @return 解析成功返回 1，失败返回 0
 */
int ipaddr_aton(const char *cp, ip_addr_t *addr)
{
    u32_t  val;
    u8_t   base;
    char   c;
    u32_t  parts[4];
    u32_t *pp = parts;

    c         = *cp;

    for (;;) {
        /*
         * Collect number up to ``.''.
         * Values are specified as for C:
         * 0x=hex, 0=octal, 1-9=decimal.
         */
        if (!isdigit(c)) {
            return (0);
        }

        val  = 0;
        base = 10;

        if (c == '0') {
            c = *++cp;

            if (c == 'x' || c == 'X') {
                base = 16;
                c    = *++cp;
            } else {
                base = 8;
            }
        }

        for (;;) {
            if (isdigit(c)) {
                val = (val * base) + (int)(c - '0');
                c   = *++cp;
            } else if (base == 16 && isxdigit(c)) {
                val = (val << 4) | (int)(c + 10 - (islower(c) ? 'a' : 'A'));
                c   = *++cp;
            } else {
                break;
            }
        }

        if (c == '.') {
            /*
             * Internet format:
             *  a.b.c.d
             *  a.b.c   (with c treated as 16 bits)
             *  a.b (with b treated as 24 bits)
             */
            if (pp >= parts + 3) {
                return (0);
            }

            *pp++ = val;
            c     = *++cp;
        } else {
            break;
        }
    }

    /*
     * Check for trailing characters.
     */
    if (c != '\0' && !isspace(c)) {
        return (0);
    }

    /*
     * Concoct the address according to
     * the number of parts specified.
     */
    switch (pp - parts + 1) {

        case 0:
            return (0); /* initial nondigit */

        case 1:         /* a -- 32 bits */
            break;

        case 2:         /* a.b -- 8.24 bits */
            if (val > 0xffffffUL) {
                return (0);
            }

            val |= parts[0] << 24;
            break;

        case 3: /* a.b.c -- 8.8.16 bits */
            if (val > 0xffff) {
                return (0);
            }

            val |= (parts[0] << 24) | (parts[1] << 16);
            break;

        case 4: /* a.b.c.d -- 8.8.8.8 bits */
            if (val > 0xff) {
                return (0);
            }

            val |= (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8);
            break;

        default:
            LWIP_ASSERT("unhandled", 0);
            break;
    }

    if (addr) {
        ip4_addr_set_u32(addr, htonl(val));
    }

    return (1);
}

/**
 * @brief 将 IPv4 地址转换为点分十进制字符串
 *
 * @details 结果写入函数内部的 16 字节静态缓冲区。
 *
 * @param[in] addr 网络字节序的 IPv4 地址
 *
 * @return 指向静态缓冲区内字符串的指针
 *
 * @note 使用静态缓冲区，不可重入，连续调用会相互覆盖；多线程环境应使用 ipaddr_ntoa_r()。
 */
char *ipaddr_ntoa(const ip_addr_t *addr)
{
    static char str[16];
    return ipaddr_ntoa_r(addr, str, 16);
}

/**
 * @brief 将 IPv4 地址转换为点分十进制字符串（可重入版本）
 *
 * @details 逐个八位组在副本上做除 10 取余，反序写入调用者提供的缓冲区。
 *
 * @param[in] addr 网络字节序的 IPv4 地址
 * @param[out] buf 输出缓冲区
 * @param[in] buflen 缓冲区长度
 *
 * @return 成功返回 buf，缓冲区不足时返回 NULL
 */
char *ipaddr_ntoa_r(const ip_addr_t *addr, char *buf, int buflen)
{
    u32_t s_addr;
    char  inv[3];
    char *rp;
    u8_t *ap;
    u8_t  rem;
    u8_t  n;
    u8_t  i;
    int   len = 0;

    s_addr    = ip4_addr_get_u32(addr);

    rp        = buf;
    ap        = (u8_t *)&s_addr;

    for (n = 0; n < 4; n++) {
        i = 0;

        do {
            rem = *ap % (u8_t)10;
            *ap /= (u8_t)10;
            inv[i++] = '0' + rem;
        } while (*ap);

        while (i--) {
            if (len++ >= buflen) {
                return NULL;
            }

            *rp++ = inv[i];
        }

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (len++ >= buflen) {
            return NULL;
        }

        *rp++ = '.';
        ap++;
    }

    *--rp = 0;
    return buf;
}
