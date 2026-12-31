/**
 * @file slipif.c
 * @brief 基于串口的 SLIP 网络接口实现
 *
 */

/*
 * Copyright (c) 2001-2004 Swedish Institute of Computer Science.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the Institute nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE INSTITUTE AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE INSTITUTE OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * This file is built upon the file: src/arch/rtxc/netif/sioslip.c
 *
 * Author: Magnus Ivarsson <magnus.ivarsson(at)volvo.com>
 *         Simon Goldschmidt
 *
 * Usage: This netif can be used in three ways:
 *        1) For NO_SYS==0, an RX thread can be used which blocks on sio_read()
 *           until data is received.
 *        2) In your main loop, call slipif_poll() to check for new RX bytes,
 *           completed packets are fed into netif->input().
 *        3) Call slipif_received_byte[s]() from your serial RX ISR and
 *           slipif_process_rxqueue() from your main loop. ISR level decodes
 *           packets and puts completed packets on a queue which is fed into
 *           the stack from the main loop (needs SYS_LIGHTWEIGHT_PROT for
 *           pbuf_alloc to work on ISR level!).
 *
 */

/*
 * This is an arch independent SLIP netif. The specific serial hooks must be
 * provided by another file. They are sio_open, sio_read/sio_tryread and sio_send
 */

#include "netif/slipif.h"
#include "lwip/opt.h"

#if LWIP_HAVE_SLIPIF

#include "lwip/def.h"
#include "lwip/pbuf.h"
#include "lwip/sio.h"
#include "lwip/snmp.h"
#include "lwip/stats.h"
#include "lwip/sys.h"

#define SLIP_END     0xC0 /* 0300: start and end of every packet */
#define SLIP_ESC     0xDB /* 0333: escape start (one byte escaped data follows) */
#define SLIP_ESC_END 0xDC /* 0334: following escape: original byte is 0xC0 (END) */
#define SLIP_ESC_ESC 0xDD /* 0335: following escape: original byte is 0xDB (ESC) */

/** Maximum packet size that is received by this netif */
#ifndef SLIP_MAX_SIZE
#define SLIP_MAX_SIZE 1500
#endif

/** Define this to the interface speed for SNMP
 * (sio_fd is the sio_fd_t returned by sio_open).
 * The default value of zero means 'unknown'.
 */
#ifndef SLIP_SIO_SPEED
#define SLIP_SIO_SPEED(sio_fd) 0
#endif

enum slipif_recv_state {
    SLIP_RECV_NORMAL,
    SLIP_RECV_ESCAPE,
};

struct slipif_priv {
    sio_fd_t     sd;
    /* q is the whole pbuf chain for a packet, p is the current pbuf in the chain */
    struct pbuf *p, *q;
    u8_t         state;
    u16_t        i, recved;
#if SLIP_RX_FROM_ISR
    struct pbuf *rxpackets;
#endif
};

/**
 * @brief 发送一个 pbuf，并完成 SLIP 封装
 *
 * @details 先发送帧起始定界符 SLIP_END，再沿 pbuf 链逐字节发送，对 0xC0 与
 *          0xDB 按 SLIP 规则转义，最后发送结束定界符。
 *
 * @param[in] netif 本 SLIP 接口对应的网络接口
 * @param[in] p 待发送的 pbuf 链
 * @param[in] ipaddr 目的 IP 地址（SLIP 为点对点链路，不使用）
 *
 * @return 恒返回 ERR_OK，串口层不提供发送失败反馈
 *
 * @note sio_send() 的返回值全部被忽略，发送失败无法上报；属代码现状，本批仅登记不改。
 */
err_t slipif_output(struct netif *netif, struct pbuf *p, ip_addr_t *ipaddr)
{
    struct slipif_priv *private;
    struct pbuf *q;
    u16_t        i;
    u8_t         c;

    LWIP_ASSERT("netif != NULL", (netif != NULL));
    LWIP_ASSERT("netif->state != NULL", (netif->state != NULL));
    LWIP_ASSERT("p != NULL", (p != NULL));

    LWIP_UNUSED_ARG(ipaddr);

    LWIP_DEBUGF(SLIP_DEBUG, ("slipif_output(%" U16_F "): sending %" U16_F " bytes\n", (u16_t)netif->num, p->tot_len));
    private = netif->state;

    /* Send pbuf out on the serial I/O device. */
    /* Start with packet delimiter. */
    sio_send(SLIP_END, private->sd);

    for (q = p; q != NULL; q = q->next) {
        for (i = 0; i < q->len; i++) {
            c = ((u8_t *)q->payload)[i];

            switch (c) {
                case SLIP_END:
                    /* need to escape this byte (0xC0 -> 0xDB, 0xDC) */
                    sio_send(SLIP_ESC, private->sd);
                    sio_send(SLIP_ESC_END, private->sd);
                    break;

                case SLIP_ESC:
                    /* need to escape this byte (0xDB -> 0xDB, 0xDD) */
                    sio_send(SLIP_ESC, private->sd);
                    sio_send(SLIP_ESC_ESC, private->sd);
                    break;

                default:
                    /* normal byte - no need for escaping */
                    sio_send(c, private->sd);
                    break;
            }
        }
    }

    /* End with packet delimiter. */
    sio_send(SLIP_END, private->sd);
    return ERR_OK;
}

/**
 * @brief 逐字节解析收到的 SLIP 数据流
 *
 * @details 在正常/转义两个状态间切换并完成反转义，把字节依次写入 pbuf 链；
 *          收到 SLIP_END 且已累积数据时按实际长度裁剪 pbuf 并整包返回。
 *
 * @param[in] netif 本 SLIP 接口对应的网络接口
 * @param[in] c 本次收到的字节
 *
 * @return 收齐一个完整报文时返回该报文的 pbuf，否则返回 NULL
 */
static struct pbuf *slipif_rxbyte(struct netif *netif, u8_t c)
{
    struct slipif_priv *private;
    struct pbuf *t;

    LWIP_ASSERT("netif != NULL", (netif != NULL));
    LWIP_ASSERT("netif->state != NULL", (netif->state != NULL));

    private = netif->state;

    switch (private->state) {
        case SLIP_RECV_NORMAL:
            switch (c) {
                case SLIP_END:
                    if (private->recved > 0) {
                        /* Received whole packet. */
                        /* Trim the pbuf to the size of the received packet. */
                        pbuf_realloc(private->q, private->recved);

                        LINK_STATS_INC(link.recv);

                        LWIP_DEBUGF(SLIP_DEBUG, ("slipif: Got packet (%" U16_F " bytes)\n", private->recved));
                        t          = private->q;
                        private->p = private->q = NULL;
                        private->i = private->recved = 0;
                        return t;
                    }

                    return NULL;

                case SLIP_ESC:
                    private
                    ->state = SLIP_RECV_ESCAPE;
                    return NULL;
                default:
                    break;
            } /* end switch (c) */

            break;

        case SLIP_RECV_ESCAPE:

            /* un-escape END or ESC bytes, leave other bytes
               (although that would be a protocol error) */
            switch (c) {
                case SLIP_ESC_END:
                    c = SLIP_END;
                    break;

                case SLIP_ESC_ESC:
                    c = SLIP_ESC;
                    break;
                default:
                    break;
            }

            private->state = SLIP_RECV_NORMAL;
            break;
        default:
            break;
    } /* end switch (private->state) */

    /* byte received, packet not yet completely received */
    if (private->p == NULL) {
        /* allocate a new pbuf */
        LWIP_DEBUGF(SLIP_DEBUG, ("slipif_input: alloc\n"));
        private->p = pbuf_alloc(PBUF_LINK, (PBUF_POOL_BUFSIZE - PBUF_LINK_HLEN), PBUF_POOL);

        if (private->p == NULL) {
            LINK_STATS_INC(link.drop);
            LWIP_DEBUGF(SLIP_DEBUG, ("slipif_input: no new pbuf! (DROP)\n"));
            /* don't process any further since we got no pbuf to receive to */
            return NULL;
        }

        if (private->q != NULL) {
            /* 'chain' the pbuf to the existing chain */
            pbuf_cat(private->q, private->p);
        } else {
            /* p is the first pbuf in the chain */
            private->q = private->p;
        }
    }

    /* this automatically drops bytes if > SLIP_MAX_SIZE */
    if ((private->p != NULL) && (private->recved <= SLIP_MAX_SIZE)) {
        ((u8_t *)private->p->payload)[private->i] = c;
        private->recved++;
        private->i++;

        if (private->i >= private->p->len) {
            /* on to the next pbuf */
            private->i = 0;

            if (private->p->next != NULL && private->p->next->len > 0) {
                /* p is a chain, on to the next in the chain */
                private->p = private->p->next;
            } else {
                /* p is a single pbuf, set it to NULL so next time a new
                 * pbuf is allocated */
                private->p = NULL;
            }
        }
    }

    return NULL;
}

/**
 * @brief 处理单个接收字节，并把收齐的报文交给协议栈
 *
 * @details 调用 slipif_rxbyte() 解析字节，得到完整报文后通过 netif->input()
 *          上送，上送失败时释放该 pbuf。
 *
 * @param[in] netif 本 SLIP 接口对应的网络接口
 * @param[in] c 本次收到的字节
 */
static void slipif_rxbyte_input(struct netif *netif, u8_t c)
{
    struct pbuf *p;
    p = slipif_rxbyte(netif, c);

    if (p != NULL) {
        if (netif->input(p, netif) != ERR_OK) {
            pbuf_free(p);
        }
    }
}

#if SLIP_USE_RX_THREAD
/**
 * @brief SLIP 接收线程主循环
 *
 * @details 在使能接收线程时，循环阻塞读取串口字节并逐个交给协议栈，永不退出。
 *
 * @param[in] nf 本 SLIP 接口对应的网络接口
 *
 * @note 循环中引用了未声明的变量 private（应为本函数中的 priv），线程模式无法编译；属代码现状，本批仅登记不改。
 */
static void slipif_loop_thread(void *nf)
{
    u8_t                c;
    struct netif       *netif = (struct netif *)nf;
    struct slipif_priv *priv  = (struct slipif_priv *)netif->state;

    for (;;) {
        if (sio_read(private->sd, &c, 1) > 0) {
            slipif_rxbyte_input(netif, c);
        }
    }
}
#endif /* SLIP_USE_RX_THREAD */

/**
 * @brief 初始化 SLIP 网络接口
 *
 * @details 分配私有数据，设置接口名、输出函数、MTU 与点对点标志，按
 *          netif->state 或 netif->num 指定的编号打开串口，初始化接收状态并
 *          创建接收线程。
 *
 * @param[in,out] netif 待初始化的网络接口，state 可存放串口编号
 *
 * @return ERR_OK 表示串口打开成功，ERR_MEM 表示私有数据分配失败，
 *         ERR_IF 表示串口打开失败
 *
 * @note 私有数据按 sizeof(struct slipif_private) 分配，而实际类型名为
 *        struct slipif_priv，该表达式无法编译；属代码现状，本批仅登记不改。
 */
err_t slipif_init(struct netif *netif)
{
    struct slipif_priv *private;
    u8_t sio_num;

    LWIP_DEBUGF(SLIP_DEBUG, ("slipif_init: netif->num=%" U16_F "\n", (u16_t)netif->num));

    /* Allocate private data */
    private = (struct slipif_priv *)mem_malloc(sizeof(struct slipif_private));

    if (!private) {
        return ERR_MEM;
    }

    netif->name[0] = 's';
    netif->name[1] = 'l';
    netif->output  = slipif_output;
    netif->mtu     = SLIP_MAX_SIZE;
    netif->flags |= NETIF_FLAG_POINTTOPOINT;

    /* netif->state or netif->num contain the port number */
    if (netif->state != NULL) {
        sio_num = *(u8_t *)netif->state;
    } else {
        sio_num = netif->num;
    }

    /* Try to open the serial port. */
    private->sd = sio_open(sio_num);

    if (!private->sd) {
        /* Opening the serial port failed. */
        mem_free(private);
        return ERR_IF;
    }

    /* Initialize private data */
    private->p      = NULL;
    private->q      = NULL;
    private->state  = SLIP_RECV_NORMAL;
    private->i      = 0;
    private->recved = 0;
#if SLIP_RX_FROM_ISR
    private->rxpackets = NULL;
#endif

    netif->state = private;

    /* initialize the snmp variables and counters inside the struct netif */
    NETIF_INIT_SNMP(netif, snmp_ifType_slip, SLIP_SIO_SPEED(private->sd));

#if SLIP_USE_RX_THREAD
    /* Create a thread to poll the serial line. */
    sys_thread_new(SLIPIF_THREAD_NAME, slipif_loop_thread, netif, SLIPIF_THREAD_STACKSIZE, SLIPIF_THREAD_PRIO);
#endif /* SLIP_USE_RX_THREAD */
    return ERR_OK;
}

/**
 * @brief 轮询串口并把收到的报文上送协议栈
 *
 * @details 以非阻塞方式尽可能多地读取串口字节，每读完一个完整报文就交给
 *          netif->input() 处理，适用于主循环轮询模式。
 *
 * @param[in] netif 本 SLIP 接口对应的网络接口
 */
void slipif_poll(struct netif *netif)
{
    u8_t c;
    struct slipif_priv *private;

    LWIP_ASSERT("netif != NULL", (netif != NULL));
    LWIP_ASSERT("netif->state != NULL", (netif->state != NULL));

    private = (struct slipif_priv *)netif->state;

    while (sio_tryread(private->sd, &c, 1) > 0) {
        slipif_rxbyte_input(netif, c);
    }
}

#if SLIP_RX_FROM_ISR
/**
 * @brief 处理中断接收队列中已收齐的报文
 *
 * @details 在临界区保护下从 rxpackets 队列摘取报文，退出临界区后再逐个交给
 *          协议栈，适用于中断收包 + 主循环处理的模式。
 *
 * @param[in] netif 本 SLIP 接口对应的网络接口
 */
void slipif_process_rxqueue(struct netif *netif)
{
    struct slipif_priv *private;
    SYS_ARCH_DECL_PROTECT(old_level);

    LWIP_ASSERT("netif != NULL", (netif != NULL));
    LWIP_ASSERT("netif->state != NULL", (netif->state != NULL));

    private = (struct slipif_priv *)netif->state;

    SYS_ARCH_PROTECT(old_level);

    while (private->rxpackets != NULL) {
        struct pbuf *p = private->rxpackets;
#if SLIP_RX_QUEUE
        /* dequeue packet */
        struct pbuf *q = p;

        while ((q->len != q->tot_len) && (q->next != NULL)) {
            q = q->next;
        }

        private->rxpackets = q->next;
        q->next            = NULL;
#else  /* SLIP_RX_QUEUE */
        private->rxpackets = NULL;
#endif /* SLIP_RX_QUEUE */
        SYS_ARCH_UNPROTECT(old_level);

        if (netif->input(p, netif) != ERR_OK) {
            pbuf_free(p);
        }

        SYS_ARCH_PROTECT(old_level);
    }
}

/**
 * @brief 处理单个接收字节，并把收齐的报文放入中断接收队列
 *
 * @details 调用 slipif_rxbyte() 解析字节，得到完整报文后在临界区内挂入
 *          rxpackets 队列，供 slipif_process_rxqueue() 后续处理。
 *
 * @param[in] netif 本 SLIP 接口对应的网络接口
 * @param[in] data 本次收到的字节
 *
 * @note 使能 SLIP_RX_QUEUE 时入队语句把链表尾节点指向报文首部，会形成环；
 *        属代码现状，本批仅登记不改。
 */
static void slipif_rxbyte_enqueue(struct netif *netif, u8_t data)
{
    struct pbuf *p;
    struct slipif_priv *private = (struct slipif_priv *)netif->state;
    SYS_ARCH_DECL_PROTECT(old_level);

    p = slipif_rxbyte(netif, data);

    if (p != NULL) {
        SYS_ARCH_PROTECT(old_level);

        if (private->rxpackets != NULL) {
#if SLIP_RX_QUEUE
            /* queue multiple pbufs */
            struct pbuf *q = p;

            while (q->next != NULL) {
                q = q->next;
            }

            q->next = p;
        } else {
#else  /* SLIP_RX_QUEUE */
            pbuf_free(private->rxpackets);
        }

        {
#endif /* SLIP_RX_QUEUE */
            private->rxpackets = p;
        }

        SYS_ARCH_UNPROTECT(old_level);
    }
}

/**
 * @brief 接收一个串口字节（可在中断上下文调用）
 *
 * @details 完成参数断言后把字节交给 slipif_rxbyte_enqueue() 解析并入队，
 *          收齐的报文稍后由 slipif_process_rxqueue() 上送协议栈。
 *
 * @param[in] netif 本 SLIP 接口对应的网络接口
 * @param[in] data 本次收到的字节
 */
void slipif_received_byte(struct netif *netif, u8_t data)
{
    LWIP_ASSERT("netif != NULL", (netif != NULL));
    LWIP_ASSERT("netif->state != NULL", (netif->state != NULL));
    slipif_rxbyte_enqueue(netif, data);
}

/**
 * @brief 批量接收串口字节（可在中断上下文调用）
 *
 * @details 依次遍历缓冲区中的每个字节并交给 slipif_rxbyte_enqueue() 解析，
 *          收齐的报文稍后由 slipif_process_rxqueue() 上送协议栈。
 *
 * @param[in] netif 本 SLIP 接口对应的网络接口
 * @param[in] data 收到的字节缓冲区
 * @param[in] len 收到的字节数
 *
 * @note 长度参数为 u8_t，单次最多只能处理 255 字节；属代码现状，本批仅登记不改。
 */
void slipif_received_bytes(struct netif *netif, u8_t *data, u8_t len)
{
    u8_t  i;
    u8_t *rxdata = data;
    LWIP_ASSERT("netif != NULL", (netif != NULL));
    LWIP_ASSERT("netif->state != NULL", (netif->state != NULL));

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 0; i < len; i++, rxdata++) {
        slipif_rxbyte_enqueue(netif, *rxdata);
    }
}
#endif /* SLIP_RX_FROM_ISR */

#endif /* LWIP_HAVE_SLIPIF */
