/**
 * @file autoip.c
 * @brief AutoIP 自动链路本地地址配置（符合 RFC 3927）。
 *
 * AutoIP Automatic LinkLocal IP Configuration
 *
 */

/*
 *
 * Copyright (c) 2007 Dominik Spies <kontakt@dspies.de>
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
 * Author: Dominik Spies <kontakt@dspies.de>
 *
 * This is a AutoIP implementation for the lwIP TCP/IP stack. It aims to conform
 * with RFC 3927.
 *
 *
 * Please coordinate changes and requests with Dominik Spies
 * <kontakt@dspies.de>
 */

/*******************************************************************************
 * USAGE:
 *
 * define LWIP_AUTOIP 1  in your lwipopts.h
 *
 * If you don't use tcpip.c (so, don't call, you don't call tcpip_init):
 * - First, call autoip_init().
 * - call autoip_tmr() all AUTOIP_TMR_INTERVAL msces,
 *   that should be defined in autoip.h.
 *   I recommend a value of 100. The value must divide 1000 with a remainder almost 0.
 *   Possible values are 1000, 500, 333, 250, 200, 166, 142, 125, 111, 100 ....
 *
 * Without DHCP:
 * - Call autoip_start() after netif_add().
 *
 * With DHCP:
 * - define LWIP_DHCP_AUTOIP_COOP 1 in your lwipopts.h.
 * - Configure your DHCP Client.
 *
 */

#include "lwip/opt.h"

#if LWIP_AUTOIP /* don't build if not configured for use in lwipopts.h */

#include "lwip/autoip.h"
#include "lwip/ip_addr.h"
#include "lwip/mem.h"
#include "lwip/netif.h"
#include "lwip/udp.h"
#include "netif/etharp.h"

#include <stdlib.h>
#include <string.h>

/* 169.254.0.0 */
#define AUTOIP_NET         0xA9FE0000
/* 169.254.1.0 */
#define AUTOIP_RANGE_START (AUTOIP_NET | 0x0100)
/* 169.254.254.255 */
#define AUTOIP_RANGE_END   (AUTOIP_NET | 0xFEFF)

/** Pseudo random macro based on netif informations.
 * You could use "rand()" from the C Library if you define LWIP_AUTOIP_RAND in lwipopts.h */
#ifndef LWIP_AUTOIP_RAND
#define LWIP_AUTOIP_RAND(netif)                                                                                                                      \
    ((((u32_t)((netif->hwaddr[5]) & 0xff) << 24) | ((u32_t)((netif->hwaddr[3]) & 0xff) << 16) | ((u32_t)((netif->hwaddr[2]) & 0xff) << 8) |          \
      ((u32_t)((netif->hwaddr[4]) & 0xff))) +                                                                                                        \
     (netif->autoip ? netif->autoip->tried_llipaddr : 0))
#endif /* LWIP_AUTOIP_RAND */

/**
 * Macro that generates the initial IP address to be tried by AUTOIP.
 * If you want to override this, define it to something else in lwipopts.h.
 */
#ifndef LWIP_AUTOIP_CREATE_SEED_ADDR
#define LWIP_AUTOIP_CREATE_SEED_ADDR(netif)                                                                                                          \
    htonl(AUTOIP_RANGE_START + ((u32_t)(((u8_t)(netif->hwaddr[4])) | ((u32_t)((u8_t)(netif->hwaddr[5]))) << 8)))
#endif /* LWIP_AUTOIP_CREATE_SEED_ADDR */

/* static functions */
static void autoip_handle_arp_conflict(struct netif *netif);

/* creates a pseudo random LL IP-Address for a network interface */
static void autoip_create_addr(struct netif *netif, ip_addr_t *ipaddr);

/* sends an ARP probe */
static err_t autoip_arp_probe(struct netif *netif);

/* sends an ARP announce */
static err_t autoip_arp_announce(struct netif *netif);

/* configure interface for use with current LL IP-Address */
static err_t autoip_bind(struct netif *netif);

/* start sending probes for llipaddr */
static void autoip_start_probing(struct netif *netif);

/**
 * @brief 为网络接口绑定一个由调用者静态分配的 struct autoip。
 *
 * @details 先清零该结构（状态即为 AUTOIP_STATE_OFF），再挂到 netif->autoip 上。
 *          这样做可以避免 autoip_start() 使用 mem_malloc() 动态分配。
 *
 * @param[in] netif  要绑定 AutoIP 结构的网络接口
 * @param[in] autoip 由应用分配、尚未初始化的 struct autoip
 */
void autoip_set_struct(struct netif *netif, struct autoip *autoip)
{
    LWIP_ASSERT("netif != NULL", netif != NULL);
    LWIP_ASSERT("autoip != NULL", autoip != NULL);
    LWIP_ASSERT("netif already has a struct autoip set", netif->autoip == NULL);

    /* clear data structure */
    memset(autoip, 0, sizeof(struct autoip));
    /* autoip->state = AUTOIP_STATE_OFF; */
    netif->autoip = autoip;
}

/**
 * @brief 检测到地址冲突后重启 AutoIP 并尝试下一个候选地址。
 *
 * @details 把 tried_llipaddr 加 1（使 autoip_create_addr() 生成新地址）后调用
 *          autoip_start() 重新开始探测。
 *
 * @param[in] netif 处于 AutoIP 控制下的网络接口
 */
static void autoip_restart(struct netif *netif)
{
    netif->autoip->tried_llipaddr++;
    autoip_start(netif);
}

/**
 * @brief 处理已绑定地址后检测到的 ARP 冲突（RFC 3927 第 2.5 节）。
 *
 * @details 代码中 defend 恒为 1，即总是先防御：若距上次冲突的时间
 *          （lastconflict）仍大于 0，说明处于 DEFEND_INTERVAL 内再次冲突，必须
 *          退让并调用 autoip_restart() 更换地址；否则发送 ARP Announce 声明
 *          地址所有权，并把 lastconflict 置为 DEFEND_INTERVAL 对应的 tick 数。
 *
 * @param[in] netif 发生地址冲突的网络接口
 *
 * @note defend 被硬编码为 1，冲突时总是先防御再退让，函数内注释所称的
 *       “判断防御还是退让”并未真正实现。属代码现状，本批仅登记不改。
 */
static void autoip_handle_arp_conflict(struct netif *netif)
{
    /* Somehow detect if we are defending or retreating */
    unsigned char defend = 1; /* tbd */

    if (defend) {
        if (netif->autoip->lastconflict > 0) {
            /* retreat, there was a conflicting ARP in the last
             * DEFEND_INTERVAL seconds
             */
            LWIP_DEBUGF(
                AUTOIP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
                ("autoip_handle_arp_conflict(): we are defending, but in DEFEND_INTERVAL, retreating\n"));

            /* TODO: close all TCP sessions */
            autoip_restart(netif);
        } else {
            LWIP_DEBUGF(AUTOIP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("autoip_handle_arp_conflict(): we are defend, send ARP Announce\n"));
            autoip_arp_announce(netif);
            netif->autoip->lastconflict = DEFEND_INTERVAL * AUTOIP_TICKS_PER_SECOND;
        }
    } else {
        LWIP_DEBUGF(AUTOIP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE, ("autoip_handle_arp_conflict(): we do not defend, retreating\n"));
        /* TODO: close all TCP sessions */
        autoip_restart(netif);
    }
}

/**
 * @brief 在 169.254.1.0 ~ 169.254.254.255 范围内生成一个候选链路本地地址。
 *
 * @details 由 LWIP_AUTOIP_CREATE_SEED_ADDR() 与 tried_llipaddr 得到种子，仅保留
 *          低 16 位并或上 169.254.0.0 网段；若落在保留的 169.254.0.x 或
 *          169.254.255.x 区间，则平移 254*256 个地址回到合法范围，最后以网络
 *          字节序写入 ipaddr。
 *
 * @param[in]  netif  用于生成地址（读取 MAC 地址与已尝试次数）的网络接口
 * @param[out] ipaddr 生成的候选地址
 */
static void autoip_create_addr(struct netif *netif, ip_addr_t *ipaddr)
{
    /* Here we create an IP-Address out of range 169.254.1.0 to 169.254.254.255
     * compliant to RFC 3927 Section 2.1
     * We have 254 * 256 possibilities */

    u32_t addr = ntohl(LWIP_AUTOIP_CREATE_SEED_ADDR(netif));
    addr += netif->autoip->tried_llipaddr;
    addr = AUTOIP_NET | (addr & 0xffff);
    /* Now, 169.254.0.0 <= addr <= 169.254.255.255 */

    if (addr < AUTOIP_RANGE_START) {
        addr += AUTOIP_RANGE_END - AUTOIP_RANGE_START + 1;
    }

    if (addr > AUTOIP_RANGE_END) {
        addr -= AUTOIP_RANGE_END - AUTOIP_RANGE_START + 1;
    }

    LWIP_ASSERT("AUTOIP address not in range", (addr >= AUTOIP_RANGE_START) && (addr <= AUTOIP_RANGE_END));
    ip4_addr_set_u32(ipaddr, htonl(addr));

    LWIP_DEBUGF(
        AUTOIP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
        ("autoip_create_addr(): tried_llipaddr=%" U16_F ", %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", (u16_t)(netif->autoip->tried_llipaddr),
         ip4_addr1_16(ipaddr), ip4_addr2_16(ipaddr), ip4_addr3_16(ipaddr), ip4_addr4_16(ipaddr)));
}

/**
 * @brief 发送一个 ARP 探测报文，检查候选地址是否已被占用。
 *
 * @details 以全 0 源 IP、全 0 目的 MAC、候选地址作为目标地址构造 ARP 请求，
 *          交由 etharp_raw() 从本接口发出。
 *
 * @param[in] netif 发送探测报文的网络接口
 *
 * @return etharp_raw() 的返回值，成功为 ERR_OK
 */
static err_t autoip_arp_probe(struct netif *netif)
{
    return etharp_raw(
        netif, (struct eth_addr *)netif->hwaddr, &ethbroadcast, (struct eth_addr *)netif->hwaddr, IP_ADDR_ANY, &ethzero, &netif->autoip->llipaddr,
        ARP_REQUEST);
}

/**
 * @brief 发送一个 ARP 通告（声明）报文。
 *
 * @details 以本接口 MAC 与链路本地地址同时作为源和 ARP 目标地址、全 0 目的
 *          MAC 构造 ARP 请求，用于向网段声明该地址已被本机占用。
 *
 * @param[in] netif 发送通告报文的网络接口
 *
 * @return etharp_raw() 的返回值，成功为 ERR_OK
 */
static err_t autoip_arp_announce(struct netif *netif)
{
    return etharp_raw(
        netif, (struct eth_addr *)netif->hwaddr, &ethbroadcast, (struct eth_addr *)netif->hwaddr, &netif->autoip->llipaddr, &ethzero,
        &netif->autoip->llipaddr, ARP_REQUEST);
}

/**
 * @brief 把当前链路本地地址正式配置到接口上并启用接口。
 *
 * @details 将 netif 的 IP 地址设为 llipaddr、掩码设为 255.255.0.0、网关清零，
 *          并调用 netif_set_up() 启用接口（此动作会触发一次免费 ARP，相当于
 *          第一次通告）。
 *
 * @param[in] netif 要配置的网络接口
 *
 * @return 固定返回 ERR_OK
 */
static err_t autoip_bind(struct netif *netif)
{
    struct autoip *autoip = netif->autoip;
    ip_addr_t      sn_mask, gw_addr;

    LWIP_DEBUGF(
        AUTOIP_DEBUG | LWIP_DBG_TRACE, ("autoip_bind(netif=%p) %c%c%" U16_F " %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", (void *)netif,
                                        netif->name[0], netif->name[1], (u16_t)netif->num, ip4_addr1_16(&autoip->llipaddr),
                                        ip4_addr2_16(&autoip->llipaddr), ip4_addr3_16(&autoip->llipaddr), ip4_addr4_16(&autoip->llipaddr)));

    IP4_ADDR(&sn_mask, 255, 255, 0, 0);
    IP4_ADDR(&gw_addr, 0, 0, 0, 0);

    netif_set_ipaddr(netif, &autoip->llipaddr);
    netif_set_netmask(netif, &sn_mask);
    netif_set_gw(netif, &gw_addr);

    /* bring the interface up */
    netif_set_up(netif);

    return ERR_OK;
}

/**
 * @brief 启动 AutoIP 客户端，开始为新地址进行探测。
 *
 * @details 若接口已启用则先关闭，并把 IP 地址、掩码、网关清零，保证 ARP 报文
 *          构造正确。若尚未绑定 struct autoip，则用 mem_malloc() 分配并清零后
 *          挂到接口上，分配失败返回 ERR_MEM；已绑定时复位状态、计时、已发送
 *          次数与冲突记录。随后生成候选地址并进入 PROBING 状态。
 *
 * @param[in] netif 要启动 AutoIP 的网络接口
 *
 * @return 成功返回 ERR_OK；分配 struct autoip 失败返回 ERR_MEM
 */
err_t autoip_start(struct netif *netif)
{
    struct autoip *autoip = netif->autoip;
    err_t          result = ERR_OK;

    if (netif_is_up(netif)) {
        netif_set_down(netif);
    }

    /* Set IP-Address, Netmask and Gateway to 0 to make sure that
     * ARP Packets are formed correctly
     */
    ip_addr_set_zero(&netif->ip_addr);
    ip_addr_set_zero(&netif->netmask);
    ip_addr_set_zero(&netif->gw);

    LWIP_DEBUGF(
        AUTOIP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
        ("autoip_start(netif=%p) %c%c%" U16_F "\n", (void *)netif, netif->name[0], netif->name[1], (u16_t)netif->num));

    if (autoip == NULL) {
        /* no AutoIP client attached yet? */
        LWIP_DEBUGF(AUTOIP_DEBUG | LWIP_DBG_TRACE, ("autoip_start(): starting new AUTOIP client\n"));
        autoip = (struct autoip *)mem_malloc(sizeof(struct autoip));

        if (autoip == NULL) {
            LWIP_DEBUGF(AUTOIP_DEBUG | LWIP_DBG_TRACE, ("autoip_start(): could not allocate autoip\n"));
            return ERR_MEM;
        }

        memset(autoip, 0, sizeof(struct autoip));
        /* store this AutoIP client in the netif */
        netif->autoip = autoip;
        LWIP_DEBUGF(AUTOIP_DEBUG | LWIP_DBG_TRACE, ("autoip_start(): allocated autoip"));
    } else {
        autoip->state    = AUTOIP_STATE_OFF;
        autoip->ttw      = 0;
        autoip->sent_num = 0;
        ip_addr_set_zero(&autoip->llipaddr);
        autoip->lastconflict = 0;
    }

    autoip_create_addr(netif, &(autoip->llipaddr));
    autoip_start_probing(netif);

    return result;
}

/**
 * @brief 进入 PROBING 状态并设置首个探测前的随机等待时间。
 *
 * @details 把状态置为 AUTOIP_STATE_PROBING、已发送次数清零，并在
 *          0 ~ PROBE_WAIT 秒之间取随机等待时间（RFC 3927 第 2.2.1 节）。若
 *          此前冲突次数已超过 MAX_CONFLICTS，则把等待时间改为
 *          RATE_LIMIT_INTERVAL 秒以限制地址获取速率。
 *
 * @param[in] netif 要开始探测的网络接口
 */
static void autoip_start_probing(struct netif *netif)
{
    struct autoip *autoip = netif->autoip;

    autoip->state         = AUTOIP_STATE_PROBING;
    autoip->sent_num      = 0;
    LWIP_DEBUGF(
        AUTOIP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
        ("autoip_start_probing(): changing state to PROBING: %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n", ip4_addr1_16(&netif->autoip->llipaddr),
         ip4_addr2_16(&netif->autoip->llipaddr), ip4_addr3_16(&netif->autoip->llipaddr), ip4_addr4_16(&netif->autoip->llipaddr)));

    /* time to wait to first probe, this is randomly
     * choosen out of 0 to PROBE_WAIT seconds.
     * compliant to RFC 3927 Section 2.2.1
     */
    autoip->ttw = (u16_t)(LWIP_AUTOIP_RAND(netif) % (PROBE_WAIT * AUTOIP_TICKS_PER_SECOND));

    /*
     * if we tried more then MAX_CONFLICTS we must limit our rate for
     * accquiring and probing address
     * compliant to RFC 3927 Section 2.2.1
     */
    if (autoip->tried_llipaddr > MAX_CONFLICTS) {
        autoip->ttw = RATE_LIMIT_INTERVAL * AUTOIP_TICKS_PER_SECOND;
    }
}

/**
 * @brief 处理网络配置变化：关闭接口并用同一地址重新探测。
 *
 * @details 仅当接口已绑定 AutoIP 且状态不是 AUTOIP_STATE_OFF 时，先关闭接口，
 *          再调用 autoip_start_probing() 重新走探测流程。
 *
 * @param[in] netif 网络配置发生变化的接口
 */
void autoip_network_changed(struct netif *netif)
{
    if (netif->autoip && netif->autoip->state != AUTOIP_STATE_OFF) {
        netif_set_down(netif);
        autoip_start_probing(netif);
    }
}

/**
 * @brief 停止 AutoIP 客户端。
 *
 * @details 把 AutoIP 状态置为 AUTOIP_STATE_OFF 并关闭网络接口。
 *
 * @param[in] netif 要停止 AutoIP 的网络接口
 *
 * @return 固定返回 ERR_OK
 *
 * @note 函数直接解引用 netif->autoip，未做 NULL 判断；若接口未绑定
 *       struct autoip 就调用本函数会访问空指针。属代码现状，本批仅登记不改。
 */
err_t autoip_stop(struct netif *netif)
{
    netif->autoip->state = AUTOIP_STATE_OFF;
    netif_set_down(netif);
    return ERR_OK;
}

/**
 * @brief AutoIP 定时器，需每 AUTOIP_TMR_INTERVAL 毫秒调用一次。
 *
 * @details 遍历 netif_list 中绑定了 AutoIP 的接口：先递减 lastconflict，再按
 *          状态推进状态机。PROBING 状态下 ttw 归零后，若已发送 PROBE_NUM 个
 *          探测则转入 ANNOUNCING 并等待 ANNOUNCE_WAIT，否则发送 ARP 探测并按
 *          PROBE_MIN~PROBE_MAX 随机设置下次等待时间；ANNOUNCING 状态下 ttw
 *          归零后，首次调用 autoip_bind() 绑定地址，其后发送 ARP 通告，按
 *          ANNOUNCE_INTERVAL 间隔共发送 ANNOUNCE_NUM 次后进入 BOUND 状态。
 */
void autoip_tmr()
{
    struct netif *netif = netif_list;

    /* loop through netif's */
    while (netif != NULL) {
        /* only act on AutoIP configured interfaces */
        if (netif->autoip != NULL) {
            if (netif->autoip->lastconflict > 0) {
                netif->autoip->lastconflict--;
            }

            LWIP_DEBUGF(
                AUTOIP_DEBUG | LWIP_DBG_TRACE,
                ("autoip_tmr() AutoIP-State: %" U16_F ", ttw=%" U16_F "\n", (u16_t)(netif->autoip->state), netif->autoip->ttw));

            switch (netif->autoip->state) {
                case AUTOIP_STATE_PROBING:
                    if (netif->autoip->ttw > 0) {
                        netif->autoip->ttw--;
                    } else {
                        if (netif->autoip->sent_num >= PROBE_NUM) {
                            netif->autoip->state    = AUTOIP_STATE_ANNOUNCING;
                            netif->autoip->sent_num = 0;
                            netif->autoip->ttw      = ANNOUNCE_WAIT * AUTOIP_TICKS_PER_SECOND;
                            LWIP_DEBUGF(
                                AUTOIP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
                                ("autoip_tmr(): changing state to ANNOUNCING: %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n",
                                 ip4_addr1_16(&netif->autoip->llipaddr), ip4_addr2_16(&netif->autoip->llipaddr),
                                 ip4_addr3_16(&netif->autoip->llipaddr), ip4_addr4_16(&netif->autoip->llipaddr)));
                        } else {
                            autoip_arp_probe(netif);
                            LWIP_DEBUGF(AUTOIP_DEBUG | LWIP_DBG_TRACE, ("autoip_tmr() PROBING Sent Probe\n"));
                            netif->autoip->sent_num++;
                            /* calculate time to wait to next probe */
                            netif->autoip->ttw = (u16_t)((LWIP_AUTOIP_RAND(netif) % ((PROBE_MAX - PROBE_MIN) * AUTOIP_TICKS_PER_SECOND)) +
                                                         PROBE_MIN * AUTOIP_TICKS_PER_SECOND);
                        }
                    }

                    break;

                case AUTOIP_STATE_ANNOUNCING:
                    if (netif->autoip->ttw > 0) {
                        netif->autoip->ttw--;
                    } else {
                        if (netif->autoip->sent_num == 0) {
                            /* We are here the first time, so we waited ANNOUNCE_WAIT seconds
                             * Now we can bind to an IP address and use it.
                             *
                             * autoip_bind calls netif_set_up. This triggers a gratuitous ARP
                             * which counts as an announcement.
                             */
                            autoip_bind(netif);
                        } else {
                            autoip_arp_announce(netif);
                            LWIP_DEBUGF(AUTOIP_DEBUG | LWIP_DBG_TRACE, ("autoip_tmr() ANNOUNCING Sent Announce\n"));
                        }

                        netif->autoip->ttw = ANNOUNCE_INTERVAL * AUTOIP_TICKS_PER_SECOND;
                        netif->autoip->sent_num++;

                        if (netif->autoip->sent_num >= ANNOUNCE_NUM) {
                            netif->autoip->state    = AUTOIP_STATE_BOUND;
                            netif->autoip->sent_num = 0;
                            netif->autoip->ttw      = 0;
                            LWIP_DEBUGF(
                                AUTOIP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE,
                                ("autoip_tmr(): changing state to BOUND: %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F "\n",
                                 ip4_addr1_16(&netif->autoip->llipaddr), ip4_addr2_16(&netif->autoip->llipaddr),
                                 ip4_addr3_16(&netif->autoip->llipaddr), ip4_addr4_16(&netif->autoip->llipaddr)));
                        }
                    }

                    break;
                default:
                    break;
            }
        }

        /* proceed to next network interface */
        netif = netif->next;
    }
}

/**
 * @brief 处理收到的 ARP 报文，检测链路本地地址冲突。
 *
 * @details 仅处理已绑定且未关闭 AutoIP 的接口。PROBING 阶段以及 ANNOUNCING
 *          且尚未绑定（sent_num == 0）时，按 RFC 3927 第 2.2.1 节判定冲突：
 *          报文的源 IP 等于候选地址，或目的 IP 等于候选地址而源 MAC 不是本机
 *          MAC；此时调用 autoip_restart() 更换地址。其余状态按第 2.5 节判定：
 *          仅当源 IP 等于候选地址且源 MAC 不是本机 MAC 时才算冲突，交给
 *          autoip_handle_arp_conflict() 处理。
 *
 * @param[in] netif 收到报文的网络接口
 * @param[in] hdr   收到的 ARP 报文首部
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void autoip_arp_reply(struct netif *netif, struct etharp_hdr *hdr)
{
    LWIP_DEBUGF(AUTOIP_DEBUG | LWIP_DBG_TRACE, ("autoip_arp_reply()\n"));

    if ((netif->autoip != NULL) && (netif->autoip->state != AUTOIP_STATE_OFF)) {
        /* when ip.src == llipaddr && hw.src != netif->hwaddr
         *
         * when probing  ip.dst == llipaddr && hw.src != netif->hwaddr
         * we have a conflict and must solve it
         */
        ip_addr_t       sipaddr, dipaddr;
        struct eth_addr netifaddr;
        ETHADDR16_COPY(netifaddr.addr, netif->hwaddr);

        /* Copy struct ip_addr2 to aligned ip_addr, to support compilers without
         * structure packing (not using structure copy which breaks strict-aliasing rules).
         */
        IPADDR2_COPY(&sipaddr, &hdr->sipaddr);
        IPADDR2_COPY(&dipaddr, &hdr->dipaddr);

        if ((netif->autoip->state == AUTOIP_STATE_PROBING) || ((netif->autoip->state == AUTOIP_STATE_ANNOUNCING) && (netif->autoip->sent_num == 0))) {
            /* RFC 3927 Section 2.2.1:
             * from beginning to after ANNOUNCE_WAIT
             * seconds we have a conflict if
             * ip.src == llipaddr OR
             * ip.dst == llipaddr && hw.src != own hwaddr
             */
            if ((ip_addr_cmp(&sipaddr, &netif->autoip->llipaddr)) ||
                (ip_addr_cmp(&dipaddr, &netif->autoip->llipaddr) && !eth_addr_cmp(&netifaddr, &hdr->shwaddr))) {
                LWIP_DEBUGF(
                    AUTOIP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE | LWIP_DBG_LEVEL_WARNING, ("autoip_arp_reply(): Probe Conflict detected\n"));
                autoip_restart(netif);
            }
        } else {
            /* RFC 3927 Section 2.5:
             * in any state we have a conflict if
             * ip.src == llipaddr && hw.src != own hwaddr
             */
            if (ip_addr_cmp(&sipaddr, &netif->autoip->llipaddr) && !eth_addr_cmp(&netifaddr, &hdr->shwaddr)) {
                LWIP_DEBUGF(
                    AUTOIP_DEBUG | LWIP_DBG_TRACE | LWIP_DBG_STATE | LWIP_DBG_LEVEL_WARNING,
                    ("autoip_arp_reply(): Conflicting ARP-Packet detected\n"));
                autoip_handle_arp_conflict(netif);
            }
        }
    }
}

#endif /* LWIP_AUTOIP */
