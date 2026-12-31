/**
 * @file tcp.c
 * @brief TCP 公共功能：控制块管理、连接建立/关闭与定时器。
 *
 * Transmission Control Protocol for IP
 *
 * This file contains common functions for the TCP implementation, such as functinos
 * for manipulating the data structures and the TCP timer functions. TCP functions
 * related to input and output is found in tcp_in.c and tcp_out.c respectively.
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

#if LWIP_TCP /* don't build if not configured for use in lwipopts.h */

#include "lwip/debug.h"
#include "lwip/def.h"
#include "lwip/mem.h"
#include "lwip/memp.h"
#include "lwip/snmp.h"
#include "lwip/stats.h"
#include "lwip/tcp.h"
#include "lwip/tcp_impl.h"

#include <libs/stringlib.h>

#ifndef TCP_LOCAL_PORT_RANGE_START
/* From http://www.iana.org/assignments/port-numbers:
   "The Dynamic and/or Private Ports are those from 49152 through 65535" */
#define TCP_LOCAL_PORT_RANGE_START        0xc000
#define TCP_LOCAL_PORT_RANGE_END          0xffff
#define TCP_ENSURE_LOCAL_PORT_RANGE(port) (((port) & ~TCP_LOCAL_PORT_RANGE_START) + TCP_LOCAL_PORT_RANGE_START)
#endif

#if LWIP_TCP_KEEPALIVE
#define TCP_KEEP_DUR(pcb)   ((pcb)->keep_cnt * (pcb)->keep_intvl)
#define TCP_KEEP_INTVL(pcb) ((pcb)->keep_intvl)
#else  /* LWIP_TCP_KEEPALIVE */
#define TCP_KEEP_DUR(pcb)   TCP_MAXIDLE
#define TCP_KEEP_INTVL(pcb) TCP_KEEPINTVL_DEFAULT
#endif /* LWIP_TCP_KEEPALIVE */

const char *const tcp_state_str[] = {"CLOSED",     "LISTEN",     "SYN_SENT", "SYN_RCVD", "ESTABLISHED", "FIN_WAIT_1",
                                     "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING",  "LAST_ACK", "TIME_WAIT"};

/* last local TCP port */
static u16_t tcp_port             = TCP_LOCAL_PORT_RANGE_START;

/* Incremented every coarse grained timer shot (typically every 500 ms). */
u32_t      tcp_ticks;
const u8_t tcp_backoff[13]              = {1, 2, 3, 4, 5, 6, 7, 7, 7, 7, 7, 7, 7};
/* Times per slowtmr hits */
const u8_t tcp_persist_backoff[7]       = {3, 6, 12, 24, 48, 96, 120};

/* The TCP PCB lists. */

/** List of all TCP PCBs bound but not yet (connected || listening) */
struct tcp_pcb         *tcp_bound_pcbs  = NULL;
/** List of all TCP PCBs in LISTEN state */
union tcp_listen_pcbs_t tcp_listen_pcbs = {0};
/** List of all TCP PCBs that are in a state in which
 * they accept or send data. */
struct tcp_pcb         *tcp_active_pcbs = NULL;
/** List of all TCP PCBs in TIME-WAIT state */
struct tcp_pcb         *tcp_tw_pcbs     = NULL;

#define NUM_TCP_PCB_LISTS              4
#define NUM_TCP_PCB_LISTS_NO_TIME_WAIT 3
/** An array with all (non-temporary) PCB lists, mainly used for smaller code size */
struct tcp_pcb **const tcp_pcb_lists[] = {&tcp_listen_pcbs.pcbs, &tcp_bound_pcbs, &tcp_active_pcbs, &tcp_tw_pcbs};

/** Only used for temporary storage. */
struct tcp_pcb *tcp_tmp_pcb            = NULL;

u8_t tcp_active_pcbs_changed           = 0;

/** Timer counter to handle calling slow-timer from tcp_tmr() */
static u8_t  tcp_timer;
static u8_t  tcp_timer_ctr;
static u16_t tcp_new_port(void);

/**
 * @brief 初始化 TCP 模块。
 *
 * @details 仅在开启 LWIP_RANDOMIZE_INITIAL_LOCAL_PORTS 且提供 LWIP_RAND 时，
 *          用随机数初始化本地端口分配游标 tcp_port 并保证落在
 *          TCP_LOCAL_PORT_RANGE_START..TCP_LOCAL_PORT_RANGE_END 范围内。
 */
void tcp_init(void)
{
#if LWIP_RANDOMIZE_INITIAL_LOCAL_PORTS && defined(LWIP_RAND)
    tcp_port = TCP_ENSURE_LOCAL_PORT_RANGE(LWIP_RAND());
#endif /* LWIP_RANDOMIZE_INITIAL_LOCAL_PORTS && defined(LWIP_RAND) */
}

/**
 * @brief TCP 定时器入口，需每 250 ms 调用一次。
 *
 * @details 每次调用 tcp_fasttmr()；再通过内部计数器每两次调用一次
 *          tcp_slowtmr()，即慢定时器周期为 500 ms。
 */
void tcp_tmr(void)
{
    /* Call tcp_fasttmr() every 250 ms */
    tcp_fasttmr();

    if (++tcp_timer & 1) {
        /* Call tcp_tmr() every 500 ms, i.e., every other timer
           tcp_tmr() is called. */
        tcp_slowtmr();
    }
}

/**
 * @brief 关闭连接的发送方向（tcp_close/tcp_shutdown 的公共实现）。
 *
 * @details 当 rst_on_unacked_data 非 0、连接处于 ESTABLISHED/CLOSE_WAIT 且仍
 *          有未被应用取走的数据（refused_data 非空或 rcv_wnd 未恢复满）时，
 *          发送 RST、清空队列并移出活动表：ESTABLISHED 转入 TIME_WAIT 并挂到
 *          TIME-WAIT 表，CLOSE_WAIT 直接释放 pcb。否则按状态处理：CLOSED
 *          释放 pcb；LISTEN 从监听表移除并释放监听 pcb；SYN_SENT 直接释放；
 *          SYN_RCVD/ESTABLISHED/CLOSE_WAIT 发送 FIN 并分别进入
 *          FIN_WAIT_1/LAST_ACK；其余已关闭状态不再处理。成功关闭后调用
 *          tcp_output() 尽量把 FIN 发出。
 *
 * @param[in,out] pcb                 要关闭的连接
 * @param[in]     rst_on_unacked_data 是否对未取走的数据回 RST
 *
 * @return ERR_OK 表示已关闭或已进入关闭流程；否则为 tcp_send_fin() 的错误码
 *
 * @note 监听 pcb、未连接 pcb 会被直接释放，调用后不得再引用。
 */
static err_t tcp_close_shutdown(struct tcp_pcb *pcb, u8_t rst_on_unacked_data)
{
    err_t err;

    if (rst_on_unacked_data && ((pcb->state == ESTABLISHED) || (pcb->state == CLOSE_WAIT))) {
        if ((pcb->refused_data != NULL) || (pcb->rcv_wnd != TCP_WND)) {
            /* Not all data received by application, send RST to tell the remote
               side about this. */
            LWIP_ASSERT("pcb->flags & TF_RXCLOSED", pcb->flags & TF_RXCLOSED);

            /* don't call tcp_abort here: we must not deallocate the pcb since
               that might not be expected when calling tcp_close */
            tcp_rst(pcb->snd_nxt, pcb->rcv_nxt, &pcb->local_ip, &pcb->remote_ip, pcb->local_port, pcb->remote_port);

            tcp_pcb_purge(pcb);
            TCP_RMV_ACTIVE(pcb);

            if (pcb->state == ESTABLISHED) {
                /* move to TIME_WAIT since we close actively */
                pcb->state = TIME_WAIT;
                TCP_REG(&tcp_tw_pcbs, pcb);
            } else {
                /* CLOSE_WAIT: deallocate the pcb since we already sent a RST for it */
                memp_free(MEMP_TCP_PCB, pcb);
            }

            return ERR_OK;
        }
    }

    switch (pcb->state) {
        case CLOSED:
            /* Closing a pcb in the CLOSED state might seem erroneous,
             * however, it is in this state once allocated and as yet unused
             * and the user needs some way to free it should the need arise.
             * Calling tcp_close() with a pcb that has already been closed, (i.e. twice)
             * or for a pcb that has been used and then entered the CLOSED state
             * is erroneous, but this should never happen as the pcb has in those cases
             * been freed, and so any remaining handles are bogus. */
            err = ERR_OK;

            if (pcb->local_port != 0) {
                TCP_RMV(&tcp_bound_pcbs, pcb);
            }

            memp_free(MEMP_TCP_PCB, pcb);
            pcb = NULL;
            break;

        case LISTEN:
            err = ERR_OK;
            tcp_pcb_remove(&tcp_listen_pcbs.pcbs, pcb);
            memp_free(MEMP_TCP_PCB_LISTEN, pcb);
            pcb = NULL;
            break;

        case SYN_SENT:
            err = ERR_OK;
            TCP_PCB_REMOVE_ACTIVE(pcb);
            memp_free(MEMP_TCP_PCB, pcb);
            pcb = NULL;
            snmp_inc_tcpattemptfails();
            break;

        case SYN_RCVD:
            err = tcp_send_fin(pcb);

            if (err == ERR_OK) {
                snmp_inc_tcpattemptfails();
                pcb->state = FIN_WAIT_1;
            }

            break;

        case ESTABLISHED:
            err = tcp_send_fin(pcb);

            if (err == ERR_OK) {
                snmp_inc_tcpestabresets();
                pcb->state = FIN_WAIT_1;
            }

            break;

        case CLOSE_WAIT:
            err = tcp_send_fin(pcb);

            if (err == ERR_OK) {
                snmp_inc_tcpestabresets();
                pcb->state = LAST_ACK;
            }

            break;

        default:
            /* Has already been closed, do nothing. */
            err = ERR_OK;
            pcb = NULL;
            break;
    }

    if (pcb != NULL && err == ERR_OK) {
        /* To ensure all data has been sent when tcp_close returns, we have
           to make sure tcp_output doesn't fail.
           Since we don't really have to ensure all data has been sent when tcp_close
           returns (unsent data is sent from tcp timer functions, also), we don't care
           for the return value of tcp_output for now. */
        /* @todo: When implementing SO_LINGER, this must be changed somehow:
           If SOF_LINGER is set, the data should be sent and acked before close returns.
           This can only be valid for sequential APIs, not for the raw API. */
        tcp_output(pcb);
    }

    return err;
}

/**
 * @brief 关闭连接（优雅关闭，必要时对未读数据回 RST）。
 *
 * @details 非 LISTEN 连接先置 TF_RXCLOSED 停止接收新数据，再调用
 *          tcp_close_shutdown(pcb, 1)。监听 pcb 与未连接 pcb 会被释放；已建立
 *          连接会进入关闭状态并在 tcp_slowtmr() 中最终释放。
 *
 * @param[in,out] pcb 要关闭的连接
 *
 * @return ERR_OK 表示关闭成功；否则 pcb 未被释放
 */
err_t tcp_close(struct tcp_pcb *pcb)
{
#if TCP_DEBUG
    LWIP_DEBUGF(TCP_DEBUG, ("tcp_close: closing in "));
    tcp_debug_print_state(pcb->state);
#endif /* TCP_DEBUG */

    if (pcb->state != LISTEN) {
        /* Set a flag not to receive any more data... */
        pcb->flags |= TF_RXCLOSED;
    }

    /* ... and close */
    return tcp_close_shutdown(pcb, 1);
}

/**
 * @brief 关闭连接的一个或两个方向。
 *
 * @details LISTEN 状态返回 ERR_CONN。shut_rx 非 0 时置 TF_RXCLOSED，若同时
 *          shut_tx 也非 0 则等同于 tcp_close_shutdown(pcb, 1)；否则释放
 *          refused_data。仅 shut_tx 非 0 时，只有 SYN_RCVD、ESTABLISHED、
 *          CLOSE_WAIT 状态允许关闭发送方向（调用 tcp_close_shutdown），其余
 *          状态返回 ERR_CONN，以免把 pcb 直接销毁。
 *
 * @param[in,out] pcb     要关闭的连接
 * @param[in]     shut_rx 非 0 表示关闭接收方向
 * @param[in]     shut_tx 非 0 表示关闭发送方向
 *
 * @return ERR_OK 表示成功或已关闭；ERR_CONN 表示当前状态不允许该操作
 */
err_t tcp_shutdown(struct tcp_pcb *pcb, int shut_rx, int shut_tx)
{
    if (pcb->state == LISTEN) {
        return ERR_CONN;
    }

    if (shut_rx) {
        /* shut down the receive side: set a flag not to receive any more data... */
        pcb->flags |= TF_RXCLOSED;

        if (shut_tx) {
            /* shutting down the tx AND rx side is the same as closing for the raw API */
            return tcp_close_shutdown(pcb, 1);
        }

        /* ... and free buffered data */
        if (pcb->refused_data != NULL) {
            pbuf_free(pcb->refused_data);
            pcb->refused_data = NULL;
        }
    }

    if (shut_tx) {
        /* This can't happen twice since if it succeeds, the pcb's state is changed.
           Only close in these states as the others directly deallocate the PCB */
        switch (pcb->state) {
            case SYN_RCVD:
            case ESTABLISHED:
            case CLOSE_WAIT:
                return tcp_close_shutdown(pcb, shut_rx);

            default:
                /* Not (yet?) connected, cannot shutdown the TX side as that would bring us
                  into CLOSED state, where the PCB is deallocated. */
                return ERR_CONN;
        }
    }

    return ERR_OK;
}

/**
 * @brief 放弃连接，可选发送 RST，并释放 pcb。
 *
 * @details TIME_WAIT 状态的 pcb 直接从 TIME-WAIT 表移除并释放。其余状态先
 *          保存 snd_nxt/rcv_nxt、错误回调及其参数，移出活动表并释放
 *          unacked/unsent/ooseq 队列；reset 非 0 时发送 RST；随后释放 pcb 并
 *          以 ERR_ABRT 调用错误回调，通知应用连接已终止。
 *
 * @param[in,out] pcb   要放弃的连接（不能是 LISTEN pcb）
 * @param[in]     reset 非 0 表示向对端发送 RST
 */
void tcp_abandon(struct tcp_pcb *pcb, int reset)
{
    u32_t seqno, ackno;
#if LWIP_CALLBACK_API
    tcp_err_fn errf;
#endif /* LWIP_CALLBACK_API */
    void *errf_arg;

    /* pcb->state LISTEN not allowed here */
    LWIP_ASSERT("don't call tcp_abort/tcp_abandon for listen-pcbs", pcb->state != LISTEN);

    /* Figure out on which TCP PCB list we are, and remove us. If we
       are in an active state, call the receive function associated with
       the PCB with a NULL argument, and send an RST to the remote end. */
    if (pcb->state == TIME_WAIT) {
        tcp_pcb_remove(&tcp_tw_pcbs, pcb);
        memp_free(MEMP_TCP_PCB, pcb);
    } else {
        seqno = pcb->snd_nxt;
        ackno = pcb->rcv_nxt;
#if LWIP_CALLBACK_API
        errf = pcb->errf;
#endif /* LWIP_CALLBACK_API */
        errf_arg = pcb->callback_arg;
        TCP_PCB_REMOVE_ACTIVE(pcb);

        if (pcb->unacked != NULL) {
            tcp_segs_free(pcb->unacked);
        }

        if (pcb->unsent != NULL) {
            tcp_segs_free(pcb->unsent);
        }

#if TCP_QUEUE_OOSEQ

        if (pcb->ooseq != NULL) {
            tcp_segs_free(pcb->ooseq);
        }

#endif /* TCP_QUEUE_OOSEQ */

        if (reset) {
            LWIP_DEBUGF(TCP_RST_DEBUG, ("tcp_abandon: sending RST\n"));
            tcp_rst(seqno, ackno, &pcb->local_ip, &pcb->remote_ip, pcb->local_port, pcb->remote_port);
        }

        memp_free(MEMP_TCP_PCB, pcb);
        TCP_EVENT_ERR(errf, errf_arg, ERR_ABRT);
    }
}

/**
 * @brief 中止连接：发送 RST 并释放 pcb。
 *
 * @details 直接调用 tcp_abandon(pcb, 1)，因此函数不会失败。在 TCP 回调中调用
 *          本函数后必须返回 ERR_ABRT，且不得再访问该 pcb。
 *
 * @param[in,out] pcb 要中止的连接
 */
void tcp_abort(struct tcp_pcb *pcb)
{
    tcp_abandon(pcb, 1);
}

/**
 * @brief 把连接绑定到本地地址和端口。
 *
 * @details 只允许在 CLOSED 状态绑定，否则返回 ERR_VAL。端口为 0 时调用
 *          tcp_new_port() 自动分配，失败返回 ERR_BUF。随后遍历 bound、
 *          listen、active、TIME-WAIT 各表（开启 SO_REUSE 且本 pcb 置了
 *          SOF_REUSEADDR 时跳过 TIME-WAIT 表），若已有 pcb 占用相同端口且
 *          本地地址相同或任一方为 ANY 则返回 ERR_USE（双方都置
 *          SOF_REUSEADDR 时除外）。成功后保存地址与端口并挂到 bound 表。
 *
 * @param[in,out] pcb    要绑定的连接
 * @param[in]     ipaddr 本地 IP 地址，ANY 表示任意地址
 * @param[in]     port   本地端口，0 表示自动分配
 *
 * @return ERR_OK 表示绑定成功；ERR_USE 表示端口冲突；ERR_VAL 表示状态非法；
 *         ERR_BUF 表示无可用本地端口
 */
err_t tcp_bind(struct tcp_pcb *pcb, ip_addr_t *ipaddr, u16_t port)
{
    int             i;
    int             max_pcb_list = NUM_TCP_PCB_LISTS;
    struct tcp_pcb *cpcb;

    LWIP_ERROR("tcp_bind: can only bind in state CLOSED", pcb->state == CLOSED, return ERR_VAL);

#if SO_REUSE

    /* Unless the REUSEADDR flag is set,
       we have to check the pcbs in TIME-WAIT state, also.
       We do not dump TIME_WAIT pcb's; they can still be matched by incoming
       packets using both local and remote IP addresses and ports to distinguish.
     */
    if (ip_get_option(pcb, SOF_REUSEADDR)) {
        max_pcb_list = NUM_TCP_PCB_LISTS_NO_TIME_WAIT;
    }

#endif /* SO_REUSE */

    if (port == 0) {
        port = tcp_new_port();

        if (port == 0) {
            return ERR_BUF;
        }
    }

    /* Check if the address already is in use (on all lists) */
    for (i = 0; i < max_pcb_list; i++) {
        for (cpcb = *tcp_pcb_lists[i]; cpcb != NULL; cpcb = cpcb->next) {
            if (cpcb->local_port == port) {
#if SO_REUSE

                /* Omit checking for the same port if both pcbs have REUSEADDR set.
                   For SO_REUSEADDR, the duplicate-check for a 5-tuple is done in
                   tcp_connect. */
                if (!ip_get_option(pcb, SOF_REUSEADDR) || !ip_get_option(cpcb, SOF_REUSEADDR))
#endif /* SO_REUSE */
                {
                    if (ip_addr_isany(&(cpcb->local_ip)) || ip_addr_isany(ipaddr) || ip_addr_cmp(&(cpcb->local_ip), ipaddr)) {
                        return ERR_USE;
                    }
                }
            }
        }
    }

    if (!ip_addr_isany(ipaddr)) {
        pcb->local_ip = *ipaddr;
    }

    pcb->local_port = port;
    TCP_REG(&tcp_bound_pcbs, pcb);
    LWIP_DEBUGF(TCP_DEBUG, ("tcp_bind: bind to port %" U16_F "\n", port));
    return ERR_OK;
}
#if LWIP_CALLBACK_API
/**
 * @brief 默认的 accept 回调：拒绝所有新连接。
 *
 * @details 未注册 accept 回调时使用，始终返回 ERR_ABRT，使 tcp_process()
 *          中止新建立的连接。
 *
 * @param[in] arg 未使用
 * @param[in] pcb 未使用
 * @param[in] err 未使用
 *
 * @return 恒为 ERR_ABRT
 */
static err_t tcp_accept_null(void *arg, struct tcp_pcb *pcb, err_t err)
{
    LWIP_UNUSED_ARG(arg);
    LWIP_UNUSED_ARG(pcb);
    LWIP_UNUSED_ARG(err);

    return ERR_ABRT;
}
#endif /* LWIP_CALLBACK_API */

/**
 * @brief 把 pcb 置为 LISTEN 状态，转换为更省内存的监听 pcb。
 *
 * @details 只允许 CLOSED 状态，否则返回 NULL；已是 LISTEN 则原样返回。开启
 *          SO_REUSE 且置了 SOF_REUSEADDR 时，先检查同一本地地址/端口是否已有
 *          监听 pcb，冲突返回 NULL。随后分配 tcp_pcb_listen，复制回调参数、
 *          端口、优先级、套接字选项（并置 SOF_ACCEPTCONN）、TTL、TOS 和本地
 *          地址；把原 pcb 从 bound 表移除并释放；默认 accept 设为
 *          tcp_accept_null，初始化 backlog（0 时取 1），最后挂入监听表。
 *
 * @param[in] pcb     原连接 pcb，函数成功后即被释放
 * @param[in] backlog 未完成连接队列上限
 *
 * @return 新的监听 pcb（更省内存）；状态非法、地址冲突或内存不足时返回 NULL
 *
 * @note 必须写成 pcb = tcp_listen_with_backlog(pcb, backlog)，不得再使用原 pcb。
 */
struct tcp_pcb *tcp_listen_with_backlog(struct tcp_pcb *pcb, u8_t backlog)
{
    struct tcp_pcb_listen *lpcb;

    LWIP_UNUSED_ARG(backlog);
    LWIP_ERROR("tcp_listen: pcb already connected", pcb->state == CLOSED, return NULL);

    /* already listening? */
    if (pcb->state == LISTEN) {
        return pcb;
    }

#if SO_REUSE

    if (ip_get_option(pcb, SOF_REUSEADDR)) {
        /* Since SOF_REUSEADDR allows reusing a local address before the pcb's usage
           is declared (listen-/connection-pcb), we have to make sure now that
           this port is only used once for every local IP. */
        for (lpcb = tcp_listen_pcbs.listen_pcbs; lpcb != NULL; lpcb = lpcb->next) {
            if (lpcb->local_port == pcb->local_port) {
                if (ip_addr_cmp(&lpcb->local_ip, &pcb->local_ip)) {
                    /* this address/port is already used */
                    return NULL;
                }
            }
        }
    }

#endif /* SO_REUSE */
    lpcb = (struct tcp_pcb_listen *)memp_malloc(MEMP_TCP_PCB_LISTEN);

    if (lpcb == NULL) {
        return NULL;
    }

    lpcb->callback_arg = pcb->callback_arg;
    lpcb->local_port   = pcb->local_port;
    lpcb->state        = LISTEN;
    lpcb->prio         = pcb->prio;
    lpcb->so_options   = pcb->so_options;
    ip_set_option(lpcb, SOF_ACCEPTCONN);
    lpcb->ttl = pcb->ttl;
    lpcb->tos = pcb->tos;
    ip_addr_copy(lpcb->local_ip, pcb->local_ip);

    if (pcb->local_port != 0) {
        TCP_RMV(&tcp_bound_pcbs, pcb);
    }

    memp_free(MEMP_TCP_PCB, pcb);
#if LWIP_CALLBACK_API
    lpcb->accept = tcp_accept_null;
#endif /* LWIP_CALLBACK_API */
#if TCP_LISTEN_BACKLOG
    lpcb->accepts_pending = 0;
    lpcb->backlog         = (backlog ? backlog : 1);
#endif /* TCP_LISTEN_BACKLOG */
    TCP_REG(&tcp_listen_pcbs.pcbs, (struct tcp_pcb *)lpcb);
    return (struct tcp_pcb *)lpcb;
}

/**
 * @brief 更新准备通告的接收窗口。
 *
 * @details 计算新的窗口右边界 rcv_nxt + rcv_wnd；若它比上次通告的右边界至少
 *          前进 min(TCP_WND/2, mss)，则直接通告完整 rcv_wnd 并返回右边界
 *          增量；否则若 rcv_nxt 已越过上次通告的右边界（对端越过通告窗口
 *          发送），把通告窗口置 0；其余情况保持右边界不变并据此重算通告
 *          窗口；后两种返回 0。
 *
 * @param[in,out] pcb 连接控制块
 *
 * @return 本次可额外通告的窗口字节数，0 表示暂不更新
 */
u32_t tcp_update_rcv_ann_wnd(struct tcp_pcb *pcb)
{
    u32_t new_right_edge = pcb->rcv_nxt + pcb->rcv_wnd;

    if (TCP_SEQ_GEQ(new_right_edge, pcb->rcv_ann_right_edge + LWIP_MIN((TCP_WND / 2), pcb->mss))) {
        /* we can advertise more window */
        pcb->rcv_ann_wnd = pcb->rcv_wnd;
        return new_right_edge - pcb->rcv_ann_right_edge;
    } else {
        if (TCP_SEQ_GT(pcb->rcv_nxt, pcb->rcv_ann_right_edge)) {
            /* Can happen due to other end sending out of advertised window,
             * but within actual available (but not yet advertised) window */
            pcb->rcv_ann_wnd = 0;
        } else {
            /* keep the right edge of window constant */
            u32_t new_rcv_ann_wnd = pcb->rcv_ann_right_edge - pcb->rcv_nxt;
            LWIP_ASSERT("new_rcv_ann_wnd <= 0xffff", new_rcv_ann_wnd <= 0xffff);
            pcb->rcv_ann_wnd = (u16_t)new_rcv_ann_wnd;
        }

        return 0;
    }
}

/**
 * @brief 应用处理完数据后调用，用于扩大并通告接收窗口。
 *
 * @details 把 len 加回 rcv_wnd 并限制不超过 TCP_WND，调用
 *          tcp_update_rcv_ann_wnd() 更新通告窗口；若右边界增量达到
 *          TCP_WND_UPDATE_THRESHOLD，则立即置 ACK_NOW 并调用 tcp_output()
 *          发送窗口更新。
 *
 * @param[in,out] pcb 连接控制块（不能是 LISTEN pcb）
 * @param[in]     len 应用已处理的字节数
 */
void tcp_recved(struct tcp_pcb *pcb, u16_t len)
{
    int wnd_inflation;

    /* pcb->state LISTEN not allowed here */
    LWIP_ASSERT("don't call tcp_recved for listen-pcbs", pcb->state != LISTEN);
    LWIP_ASSERT("tcp_recved: len would wrap rcv_wnd\n", len <= 0xffff - pcb->rcv_wnd);

    pcb->rcv_wnd += len;

    if (pcb->rcv_wnd > TCP_WND) {
        pcb->rcv_wnd = TCP_WND;
    }

    wnd_inflation = tcp_update_rcv_ann_wnd(pcb);

    /* If the change in the right edge of window is significant (default
     * watermark is TCP_WND/4), then send an explicit update now.
     * Otherwise wait for a packet to be sent in the normal course of
     * events (or more window to be available later) */
    if (wnd_inflation >= TCP_WND_UPDATE_THRESHOLD) {
        tcp_ack_now(pcb);
        tcp_output(pcb);
    }

    LWIP_DEBUGF(TCP_DEBUG, ("tcp_recved: recveived %" U16_F " bytes, wnd %" U16_F " (%" U16_F ").\n", len, pcb->rcv_wnd, TCP_WND - pcb->rcv_wnd));
}

/**
 * @brief 从本地端口范围中分配一个空闲 TCP 端口。
 *
 * @details 从 tcp_port 游标处开始轮转，依次检查 bound、listen、active 和
 *          TIME-WAIT 表中的 local_port；扫描次数超过端口范围大小即判定耗尽。
 *
 * @return 找到的空闲端口；端口耗尽时返回 0
 */
static u16_t tcp_new_port(void)
{
    u8_t            i;
    u16_t           n = 0;
    struct tcp_pcb *pcb;

again:

    if (tcp_port++ == TCP_LOCAL_PORT_RANGE_END) {
        tcp_port = TCP_LOCAL_PORT_RANGE_START;
    }

    /* Check all PCB lists. */
    for (i = 0; i < NUM_TCP_PCB_LISTS; i++) {
        for (pcb = *tcp_pcb_lists[i]; pcb != NULL; pcb = pcb->next) {
            if (pcb->local_port == tcp_port) {
                if (++n > (TCP_LOCAL_PORT_RANGE_END - TCP_LOCAL_PORT_RANGE_START)) {
                    return 0;
                }

                goto again;
            }
        }
    }

    return tcp_port;
}

/**
 * @brief 主动连接远端主机。
 *
 * @details 只允许 CLOSED 状态（否则 ERR_ISCONN），ipaddr 不能为 NULL。记录
 *          远端地址与端口；本地地址为 ANY 时先选路，无路由返回 ERR_RTE，
 *          否则用出口 netif 的地址作为本地地址；本地端口为 0 时自动分配，
 *          失败返回 ERR_BUF。开启 SO_REUSE 且置了 SOF_REUSEADDR 时检查
 *          active/TIME-WAIT 表中是否存在相同五元组，冲突返回 ERR_USE。随后
 *          初始化序号、窗口、MSS、cwnd、ssthresh 和 connected 回调，入队 SYN；
 *          成功后把状态置为 SYN_SENT、从 bound 表移除（若已预绑定）、挂入活动
 *          表、更新 SNMP 计数并立即 tcp_output()。
 *
 * @param[in,out] pcb       要发起连接的 pcb
 * @param[in]     ipaddr    远端 IP 地址
 * @param[in]     port      远端 TCP 端口
 * @param[in]     connected 连接建立或失败时的回调
 *
 * @return ERR_OK 表示 SYN 已发出；ERR_VAL/ERR_ISCONN/ERR_RTE/ERR_BUF/ERR_USE
 *         分别表示参数非法、状态非法、无路由、无可用端口和五元组冲突
 */
err_t tcp_connect(struct tcp_pcb *pcb, ip_addr_t *ipaddr, u16_t port, tcp_connected_fn connected)
{
    err_t ret;
    u32_t iss;
    u16_t old_local_port;

    LWIP_ERROR("tcp_connect: can only connect from state CLOSED", pcb->state == CLOSED, return ERR_ISCONN);

    LWIP_DEBUGF(TCP_DEBUG, ("tcp_connect to port %" U16_F "\n", port));

    if (ipaddr != NULL) {
        pcb->remote_ip = *ipaddr;
    } else {
        return ERR_VAL;
    }

    pcb->remote_port = port;

    /* check if we have a route to the remote host */
    if (ip_addr_isany(&(pcb->local_ip))) {
        /* no local IP address set, yet. */
        struct netif *netif = ip_route(&(pcb->remote_ip));

        if (netif == NULL) {
            /* Don't even try to send a SYN packet if we have no route
               since that will fail. */
            return ERR_RTE;
        }

        /* Use the netif's IP address as local address. */
        ip_addr_copy(pcb->local_ip, netif->ip_addr);
    }

    old_local_port = pcb->local_port;

    if (pcb->local_port == 0) {
        pcb->local_port = tcp_new_port();

        if (pcb->local_port == 0) {
            return ERR_BUF;
        }
    }

#if SO_REUSE

    if (ip_get_option(pcb, SOF_REUSEADDR)) {
        /* Since SOF_REUSEADDR allows reusing a local address, we have to make sure
           now that the 5-tuple is unique. */
        struct tcp_pcb *cpcb;
        int             i;

        /* Don't check listen- and bound-PCBs, check active- and TIME-WAIT PCBs. */
        for (i = 2; i < NUM_TCP_PCB_LISTS; i++) {
            for (cpcb = *tcp_pcb_lists[i]; cpcb != NULL; cpcb = cpcb->next) {
                if ((cpcb->local_port == pcb->local_port) && (cpcb->remote_port == port) && ip_addr_cmp(&cpcb->local_ip, &pcb->local_ip) &&
                    ip_addr_cmp(&cpcb->remote_ip, ipaddr)) {
                    /* linux returns EISCONN here, but ERR_USE should be OK for us */
                    return ERR_USE;
                }
            }
        }
    }

#endif /* SO_REUSE */
    iss                     = tcp_next_iss();
    pcb->rcv_nxt            = 0;
    pcb->snd_nxt            = iss;
    pcb->lastack            = iss - 1;
    pcb->snd_lbb            = iss - 1;
    pcb->rcv_wnd            = TCP_WND;
    pcb->rcv_ann_wnd        = TCP_WND;
    pcb->rcv_ann_right_edge = pcb->rcv_nxt;
    pcb->snd_wnd            = TCP_WND;
    /* As initial send MSS, we use TCP_MSS but limit it to 536.
       The send MSS is updated when an MSS option is received. */
    pcb->mss                = (TCP_MSS > 536) ? 536 : TCP_MSS;
#if TCP_CALCULATE_EFF_SEND_MSS
    pcb->mss = tcp_eff_send_mss(pcb->mss, ipaddr);
#endif /* TCP_CALCULATE_EFF_SEND_MSS */
    pcb->cwnd     = 1;
    pcb->ssthresh = pcb->mss * 10;
#if LWIP_CALLBACK_API
    pcb->connected = connected;
#else  /* LWIP_CALLBACK_API */
    LWIP_UNUSED_ARG(connected);
#endif /* LWIP_CALLBACK_API */

    /* Send a SYN together with the MSS option. */
    ret = tcp_enqueue_flags(pcb, TCP_SYN);

    if (ret == ERR_OK) {
        /* SYN segment was enqueued, changed the pcbs state now */
        pcb->state = SYN_SENT;

        if (old_local_port != 0) {
            TCP_RMV(&tcp_bound_pcbs, pcb);
        }

        TCP_REG_ACTIVE(pcb);
        snmp_inc_tcpactiveopens();

        tcp_output(pcb);
    }

    return ret;
}

/**
 * @brief TCP 慢定时器，每 500 ms 调用一次。
 *
 * @details 递增 tcp_ticks 与 tcp_timer_ctr，遍历活动 pcb（已在本轮处理过的
 *          跳过）：达到 SYN 或数据最大重传次数时标记删除；否则处理 persist
 *          退避探测，或在重传定时器到期时按退避表加倍 RTO、收缩
 *          ssthresh/cwnd 并调用 tcp_rexmit_rto()；再处理 FIN_WAIT_2 超时
 *          （仅已关闭接收方向时）、KEEPALIVE 探测与超时（超时则删除并回
 *          RST）、乱序队列长期不活跃时丢弃、SYN_RCVD 与 LAST_ACK 超时。需要
 *          删除的 pcb 会先 purge、移出链表、按需回 RST、释放内存并以
 *          ERR_ABRT 调用错误回调；回调改变了活动链表时重新开始遍历。未删除
 *          的 pcb 递增 polltmr，到期调用 poll 回调并在成功时 tcp_output()。
 *          最后遍历 TIME-WAIT 表，超过 2*MSL 的 pcb 被 purge 并释放。
 */
void tcp_slowtmr(void)
{
    struct tcp_pcb *pcb, *prev;
    u16_t           eff_wnd;
    u8_t            pcb_remove; /* flag if a PCB should be removed */
    u8_t            pcb_reset;  /* flag if a RST should be sent when removing */
    err_t           err;

    err = ERR_OK;

    ++tcp_ticks;
    ++tcp_timer_ctr;

tcp_slowtmr_start:
    /* Steps through all of the active PCBs. */
    prev = NULL;
    pcb  = tcp_active_pcbs;

    if (pcb == NULL) {
        LWIP_DEBUGF(TCP_DEBUG, ("tcp_slowtmr: no active pcbs\n"));
    }

    while (pcb != NULL) {
        LWIP_DEBUGF(TCP_DEBUG, ("tcp_slowtmr: processing active pcb\n"));
        LWIP_ASSERT("tcp_slowtmr: active pcb->state != CLOSED\n", pcb->state != CLOSED);
        LWIP_ASSERT("tcp_slowtmr: active pcb->state != LISTEN\n", pcb->state != LISTEN);
        LWIP_ASSERT("tcp_slowtmr: active pcb->state != TIME-WAIT\n", pcb->state != TIME_WAIT);

        if (pcb->last_timer == tcp_timer_ctr) {
            /* skip this pcb, we have already processed it */
            pcb = pcb->next;
            continue;
        }

        pcb->last_timer = tcp_timer_ctr;

        pcb_remove      = 0;
        pcb_reset       = 0;

        if (pcb->state == SYN_SENT && pcb->nrtx == TCP_SYNMAXRTX) {
            ++pcb_remove;
            LWIP_DEBUGF(TCP_DEBUG, ("tcp_slowtmr: max SYN retries reached\n"));
        } else if (pcb->nrtx == TCP_MAXRTX) {
            ++pcb_remove;
            LWIP_DEBUGF(TCP_DEBUG, ("tcp_slowtmr: max DATA retries reached\n"));
        } else {
            if (pcb->persist_backoff > 0) {
                /* If snd_wnd is zero, use persist timer to send 1 byte probes
                 * instead of using the standard retransmission mechanism. */
                pcb->persist_cnt++;

                if (pcb->persist_cnt >= tcp_persist_backoff[pcb->persist_backoff - 1]) {
                    pcb->persist_cnt = 0;

                    if (pcb->persist_backoff < sizeof(tcp_persist_backoff)) {
                        pcb->persist_backoff++;
                    }

                    tcp_zero_window_probe(pcb);
                }
            } else {
                /* Increase the retransmission timer if it is running */
                if (pcb->rtime >= 0) {
                    ++pcb->rtime;
                }

                if (pcb->unacked != NULL && pcb->rtime >= pcb->rto) {
                    /* Time for a retransmission. */
                    LWIP_DEBUGF(TCP_RTO_DEBUG, ("tcp_slowtmr: rtime %" S16_F " pcb->rto %" S16_F "\n", pcb->rtime, pcb->rto));

                    /* Double retransmission time-out unless we are trying to
                     * connect to somebody (i.e., we are in SYN_SENT). */
                    if (pcb->state != SYN_SENT) {
                        pcb->rto = ((pcb->sa >> 3) + pcb->sv) << tcp_backoff[pcb->nrtx];
                    }

                    /* Reset the retransmission timer. */
                    pcb->rtime    = 0;

                    /* Reduce congestion window and ssthresh. */
                    eff_wnd       = LWIP_MIN(pcb->cwnd, pcb->snd_wnd);
                    pcb->ssthresh = eff_wnd >> 1;

                    if (pcb->ssthresh < (pcb->mss << 1)) {
                        pcb->ssthresh = (pcb->mss << 1);
                    }

                    pcb->cwnd = pcb->mss;
                    LWIP_DEBUGF(TCP_CWND_DEBUG, ("tcp_slowtmr: cwnd %" U16_F " ssthresh %" U16_F "\n", pcb->cwnd, pcb->ssthresh));

                    /* The following needs to be called AFTER cwnd is set to one
                       mss - STJ */
                    tcp_rexmit_rto(pcb);
                }
            }
        }

        /* Check if this PCB has stayed too long in FIN-WAIT-2 */
        if (pcb->state == FIN_WAIT_2) {
            /* If this PCB is in FIN_WAIT_2 because of SHUT_WR don't let it time out. */
            if (pcb->flags & TF_RXCLOSED) {
                /* PCB was fully closed (either through close() or SHUT_RDWR):
                   normal FIN-WAIT timeout handling. */
                if ((u32_t)(tcp_ticks - pcb->tmr) > TCP_FIN_WAIT_TIMEOUT / TCP_SLOW_INTERVAL) {
                    ++pcb_remove;
                    LWIP_DEBUGF(TCP_DEBUG, ("tcp_slowtmr: removing pcb stuck in FIN-WAIT-2\n"));
                }
            }
        }

        /* Check if KEEPALIVE should be sent */
        if (ip_get_option(pcb, SOF_KEEPALIVE) && ((pcb->state == ESTABLISHED) || (pcb->state == CLOSE_WAIT))) {
            if ((u32_t)(tcp_ticks - pcb->tmr) > (pcb->keep_idle + TCP_KEEP_DUR(pcb)) / TCP_SLOW_INTERVAL) {
                LWIP_DEBUGF(
                    TCP_DEBUG,
                    ("tcp_slowtmr: KEEPALIVE timeout. Aborting connection to %" U16_F ".%" U16_F ".%" U16_F ".%" U16_F ".\n",
                     ip4_addr1_16(&pcb->remote_ip), ip4_addr2_16(&pcb->remote_ip), ip4_addr3_16(&pcb->remote_ip), ip4_addr4_16(&pcb->remote_ip)));

                ++pcb_remove;
                ++pcb_reset;
            } else if ((u32_t)(tcp_ticks - pcb->tmr) > (pcb->keep_idle + pcb->keep_cnt_sent * TCP_KEEP_INTVL(pcb)) / TCP_SLOW_INTERVAL) {
                tcp_keepalive(pcb);
                pcb->keep_cnt_sent++;
            }
        }

        /* If this PCB has queued out of sequence data, but has been
           inactive for too long, will drop the data (it will eventually
           be retransmitted). */
#if TCP_QUEUE_OOSEQ

        if (pcb->ooseq != NULL && (u32_t)tcp_ticks - pcb->tmr >= pcb->rto * TCP_OOSEQ_TIMEOUT) {
            tcp_segs_free(pcb->ooseq);
            pcb->ooseq = NULL;
            LWIP_DEBUGF(TCP_CWND_DEBUG, ("tcp_slowtmr: dropping OOSEQ queued data\n"));
        }

#endif /* TCP_QUEUE_OOSEQ */

        /* Check if this PCB has stayed too long in SYN-RCVD */
        if (pcb->state == SYN_RCVD) {
            if ((u32_t)(tcp_ticks - pcb->tmr) > TCP_SYN_RCVD_TIMEOUT / TCP_SLOW_INTERVAL) {
                ++pcb_remove;
                LWIP_DEBUGF(TCP_DEBUG, ("tcp_slowtmr: removing pcb stuck in SYN-RCVD\n"));
            }
        }

        /* Check if this PCB has stayed too long in LAST-ACK */
        if (pcb->state == LAST_ACK) {
            if ((u32_t)(tcp_ticks - pcb->tmr) > 2 * TCP_MSL / TCP_SLOW_INTERVAL) {
                ++pcb_remove;
                LWIP_DEBUGF(TCP_DEBUG, ("tcp_slowtmr: removing pcb stuck in LAST-ACK\n"));
            }
        }

        /* If the PCB should be removed, do it. */
        if (pcb_remove) {
            struct tcp_pcb *pcb2;
            tcp_err_fn      err_fn;
            void           *err_arg;
            tcp_pcb_purge(pcb);

            /* Remove PCB from tcp_active_pcbs list. */
            if (prev != NULL) {
                LWIP_ASSERT("tcp_slowtmr: middle tcp != tcp_active_pcbs", pcb != tcp_active_pcbs);
                prev->next = pcb->next;
            } else {
                /* This PCB was the first. */
                LWIP_ASSERT("tcp_slowtmr: first pcb == tcp_active_pcbs", tcp_active_pcbs == pcb);
                tcp_active_pcbs = pcb->next;
            }

            if (pcb_reset) {
                tcp_rst(pcb->snd_nxt, pcb->rcv_nxt, &pcb->local_ip, &pcb->remote_ip, pcb->local_port, pcb->remote_port);
            }

            err_fn  = pcb->errf;
            err_arg = pcb->callback_arg;
            pcb2    = pcb;
            pcb     = pcb->next;
            memp_free(MEMP_TCP_PCB, pcb2);

            tcp_active_pcbs_changed = 0;
            TCP_EVENT_ERR(err_fn, err_arg, ERR_ABRT);

            if (tcp_active_pcbs_changed) {
                goto tcp_slowtmr_start;
            }
        } else {
            /* get the 'next' element now and work with 'prev' below (in case of abort) */
            prev = pcb;
            pcb  = pcb->next;

            /* We check if we should poll the connection. */
            ++prev->polltmr;

            if (prev->polltmr >= prev->pollinterval) {
                prev->polltmr = 0;
                LWIP_DEBUGF(TCP_DEBUG, ("tcp_slowtmr: polling application\n"));
                tcp_active_pcbs_changed = 0;
                TCP_EVENT_POLL(prev, err);

                if (tcp_active_pcbs_changed) {
                    goto tcp_slowtmr_start;
                }

                /* if err == ERR_ABRT, 'prev' is already deallocated */
                if (err == ERR_OK) {
                    tcp_output(prev);
                }
            }
        }
    }

    /* Steps through all of the TIME-WAIT PCBs. */
    prev = NULL;
    pcb  = tcp_tw_pcbs;

    while (pcb != NULL) {
        LWIP_ASSERT("tcp_slowtmr: TIME-WAIT pcb->state == TIME-WAIT", pcb->state == TIME_WAIT);
        pcb_remove = 0;

        /* Check if this PCB has stayed long enough in TIME-WAIT */
        if ((u32_t)(tcp_ticks - pcb->tmr) > 2 * TCP_MSL / TCP_SLOW_INTERVAL) {
            ++pcb_remove;
        }

        /* If the PCB should be removed, do it. */
        if (pcb_remove) {
            struct tcp_pcb *pcb2;
            tcp_pcb_purge(pcb);

            /* Remove PCB from tcp_tw_pcbs list. */
            if (prev != NULL) {
                LWIP_ASSERT("tcp_slowtmr: middle tcp != tcp_tw_pcbs", pcb != tcp_tw_pcbs);
                prev->next = pcb->next;
            } else {
                /* This PCB was the first. */
                LWIP_ASSERT("tcp_slowtmr: first pcb == tcp_tw_pcbs", tcp_tw_pcbs == pcb);
                tcp_tw_pcbs = pcb->next;
            }

            pcb2 = pcb;
            pcb  = pcb->next;
            memp_free(MEMP_TCP_PCB, pcb2);
        } else {
            prev = pcb;
            pcb  = pcb->next;
        }
    }
}

/**
 * @brief TCP 快定时器，每 250 ms 调用一次。
 *
 * @details 递增 tcp_timer_ctr，遍历本轮尚未处理的活动 pcb：对置了
 *          TF_ACK_DELAY 的连接立即发送延迟 ACK 并清除延迟/立即 ACK 标志；若
 *          存在被应用拒收的数据则调用 tcp_process_refused_data() 再次尝试
 *          上交。若回调改变了活动 pcb 链表，则从头重新遍历。
 */
void tcp_fasttmr(void)
{
    struct tcp_pcb *pcb;

    ++tcp_timer_ctr;

tcp_fasttmr_start:
    pcb = tcp_active_pcbs;

    while (pcb != NULL) {
        if (pcb->last_timer != tcp_timer_ctr) {
            struct tcp_pcb *next;
            pcb->last_timer = tcp_timer_ctr;

            /* send delayed ACKs */
            if (pcb->flags & TF_ACK_DELAY) {
                LWIP_DEBUGF(TCP_DEBUG, ("tcp_fasttmr: delayed ACK\n"));
                tcp_ack_now(pcb);
                tcp_output(pcb);
                pcb->flags &= ~(TF_ACK_DELAY | TF_ACK_NOW);
            }

            next = pcb->next;

            /* If there is data which was previously "refused" by upper layer */
            if (pcb->refused_data != NULL) {
                tcp_active_pcbs_changed = 0;
                tcp_process_refused_data(pcb);

                if (tcp_active_pcbs_changed) {
                    /* application callback has changed the pcb list: restart the loop */
                    goto tcp_fasttmr_start;
                }
            }

            pcb = next;
        }
    }
}

/**
 * @brief 再次尝试把被应用拒收的数据交给 recv 回调。
 *
 * @details 先取出并清空 pcb->refused_data（防止回调中释放 pcb 后继续访问），
 *          调用 recv 回调：成功且该 pbuf 带 PBUF_FLAG_TCP_FIN 时，补回 FIN
 *          占用的窗口并调用 closed 回调；回调返回 ERR_ABRT 时直接返回；
 *          其余错误表示数据仍被拒收，重新挂回 pcb->refused_data。
 *
 * @param[in,out] pcb 连接控制块，refused_data 必须非空
 *
 * @return ERR_OK 表示数据已被接收或仍被拒收；ERR_ABRT 表示回调已中止连接
 */
err_t tcp_process_refused_data(struct tcp_pcb *pcb)
{
    err_t        err;
    u8_t         refused_flags = pcb->refused_data->flags;
    /* set pcb->refused_data to NULL in case the callback frees it and then
       closes the pcb */
    struct pbuf *refused_data  = pcb->refused_data;
    pcb->refused_data          = NULL;
    /* Notify again application with data previously received. */
    LWIP_DEBUGF(TCP_INPUT_DEBUG, ("tcp_input: notify kept packet\n"));
    TCP_EVENT_RECV(pcb, refused_data, ERR_OK, err);

    if (err == ERR_OK) {
        /* did refused_data include a FIN? */
        if (refused_flags & PBUF_FLAG_TCP_FIN) {
            /* correct rcv_wnd as the application won't call tcp_recved()
               for the FIN's seqno */
            if (pcb->rcv_wnd != TCP_WND) {
                pcb->rcv_wnd++;
            }

            TCP_EVENT_CLOSED(pcb, err);

            if (err == ERR_ABRT) {
                return ERR_ABRT;
            }
        }
    } else if (err == ERR_ABRT) {
        /* if err == ERR_ABRT, 'pcb' is already deallocated */
        /* Drop incoming packets because pcb is "full" (only if the incoming
           segment contains data). */
        LWIP_DEBUGF(TCP_INPUT_DEBUG, ("tcp_input: drop incoming packets, because pcb is \"full\"\n"));
        return ERR_ABRT;
    } else {
        /* data is still refused, pbuf is still valid (go on for ACK-only packets) */
        pcb->refused_data = refused_data;
    }

    return ERR_OK;
}

/**
 * @brief 释放整条 tcp_seg 链表。
 *
 * @param[in] seg 要释放的段链表，可为 NULL
 */
void tcp_segs_free(struct tcp_seg *seg)
{
    while (seg != NULL) {
        struct tcp_seg *next = seg->next;
        tcp_seg_free(seg);
        seg = next;
    }
}

/**
 * @brief 释放单个 tcp_seg 及其持有的 pbuf。
 *
 * @details pbuf 非空时先 pbuf_free()（调试模式下把指针置 NULL），再把段结构
 *          归还 MEMP_TCP_SEG 内存池；seg 为 NULL 时直接返回。
 *
 * @param[in] seg 要释放的段
 */
void tcp_seg_free(struct tcp_seg *seg)
{
    if (seg != NULL) {
        if (seg->p != NULL) {
            pbuf_free(seg->p);
#if TCP_DEBUG
            seg->p = NULL;
#endif /* TCP_DEBUG */
        }

        memp_free(MEMP_TCP_SEG, seg);
    }
}

/**
 * @brief 设置连接的优先级。
 *
 * @details 优先级用于内存紧张时 tcp_kill_prio() 选择要中止的连接。
 *
 * @param[in,out] pcb  连接控制块
 * @param[in]     prio 新优先级
 */
void tcp_setprio(struct tcp_pcb *pcb, u8_t prio)
{
    pcb->prio = prio;
}

#if TCP_QUEUE_OOSEQ
/**
 * @brief 复制一个 tcp_seg（只复制结构，不复制 pbuf 数据）。
 *
 * @details 从 MEMP_TCP_SEG 池分配新段，整体拷贝原段内容，并对 pbuf 调用
 *          pbuf_ref() 增加引用，使两个段共享同一份数据。
 *
 * @param[in] seg 原段
 *
 * @return 新段；内存池耗尽时返回 NULL
 */
struct tcp_seg *tcp_seg_copy(struct tcp_seg *seg)
{
    struct tcp_seg *cseg;

    cseg = (struct tcp_seg *)memp_malloc(MEMP_TCP_SEG);

    if (cseg == NULL) {
        return NULL;
    }

    SMEMCPY((u8_t *)cseg, (const u8_t *)seg, sizeof(struct tcp_seg));
    pbuf_ref(cseg->p);
    return cseg;
}
#endif /* TCP_QUEUE_OOSEQ */

#if LWIP_CALLBACK_API
/**
 * @brief 默认的 recv 回调：丢弃数据并在对端关闭时关闭连接。
 *
 * @details 收到数据时调用 tcp_recved() 归还窗口并释放 pbuf；收到 NULL 且
 *          err 为 ERR_OK（对端 FIN）时调用 tcp_close() 关闭连接。
 *
 * @param[in] arg 未使用
 * @param[in,out] pcb 连接控制块
 * @param[in] p   收到的数据，NULL 表示对端关闭
 * @param[in] err 错误码
 *
 * @return ERR_OK，或 tcp_close() 的错误码
 */
err_t tcp_recv_null(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    LWIP_UNUSED_ARG(arg);

    if (p != NULL) {
        tcp_recved(pcb, p->tot_len);
        pbuf_free(p);
    } else if (err == ERR_OK) {
        return tcp_close(pcb);
    }

    return ERR_OK;
}
#endif /* LWIP_CALLBACK_API */

/**
 * @brief 中止优先级不高于给定值的最老活动连接。
 *
 * @details 遍历活动 pcb，在 prio 不大于给定值且优先级最低（相同优先级取更
 *          久未活动者）的连接中选出最老的一个，调用 tcp_abort() 释放，以便
 *          为新连接腾出内存。
 *
 * @param[in] prio 可被中止连接的最高优先级
 */
static void tcp_kill_prio(u8_t prio)
{
    struct tcp_pcb *pcb, *inactive;
    u32_t           inactivity;
    u8_t            mprio;

    mprio      = TCP_PRIO_MAX;

    /* We kill the oldest active connection that has lower priority than prio. */
    inactivity = 0;
    inactive   = NULL;

    for (pcb = tcp_active_pcbs; pcb != NULL; pcb = pcb->next) {
        if (pcb->prio <= prio && pcb->prio <= mprio && (u32_t)(tcp_ticks - pcb->tmr) >= inactivity) {
            inactivity = tcp_ticks - pcb->tmr;
            inactive   = pcb;
            mprio      = pcb->prio;
        }
    }

    if (inactive != NULL) {
        LWIP_DEBUGF(TCP_DEBUG, ("tcp_kill_prio: killing oldest PCB %p (%" S32_F ")\n", (void *)inactive, inactivity));
        tcp_abort(inactive);
    }
}

/**
 * @brief 中止最老的 TIME-WAIT 连接。
 *
 * @details 遍历 TIME-WAIT 表选出停留时间最长的 pcb，调用 tcp_abort() 释放；
 *          供 tcp_alloc() 在内存池耗尽时回收资源。
 */
static void tcp_kill_timewait(void)
{
    struct tcp_pcb *pcb, *inactive;
    u32_t           inactivity;

    inactivity = 0;
    inactive   = NULL;

    /* Go through the list of TIME_WAIT pcbs and get the oldest pcb. */
    for (pcb = tcp_tw_pcbs; pcb != NULL; pcb = pcb->next) {
        if ((u32_t)(tcp_ticks - pcb->tmr) >= inactivity) {
            inactivity = tcp_ticks - pcb->tmr;
            inactive   = pcb;
        }
    }

    if (inactive != NULL) {
        LWIP_DEBUGF(TCP_DEBUG, ("tcp_kill_timewait: killing oldest TIME-WAIT PCB %p (%" S32_F ")\n", (void *)inactive, inactivity));
        tcp_abort(inactive);
    }
}

/**
 * @brief 分配并初始化一个 tcp_pcb。
 *
 * @details 先从 MEMP_TCP_PCB 池分配；失败时依次尝试回收最老的 TIME-WAIT
 *          连接、中止优先级更低的活动连接后再分配，并修正内存池错误统计。
 *          成功后清零整个结构，设置优先级、发送缓冲与队列长度、接收窗口与
 *          通告窗口、TOS/TTL、初始 MSS（不超过 536）、RTO/SA/SV、rtime=-1、
 *          cwnd=1、初始序号相关字段、活动定时器时间戳、默认 recv 回调和
 *          KEEPALIVE 参数。新 pcb 处于 CLOSED 状态且不在任何链表中。
 *
 * @param[in] prio 新 pcb 的优先级
 *
 * @return 新建的 pcb；无法回收到内存时返回 NULL
 */
struct tcp_pcb *tcp_alloc(u8_t prio)
{
    struct tcp_pcb *pcb;
    u32_t           iss;

    pcb = (struct tcp_pcb *)memp_malloc(MEMP_TCP_PCB);

    if (pcb == NULL) {
        /* Try killing oldest connection in TIME-WAIT. */
        LWIP_DEBUGF(TCP_DEBUG, ("tcp_alloc: killing off oldest TIME-WAIT connection\n"));
        tcp_kill_timewait();
        /* Try to allocate a tcp_pcb again. */
        pcb = (struct tcp_pcb *)memp_malloc(MEMP_TCP_PCB);

        if (pcb == NULL) {
            /* Try killing active connections with lower priority than the new one. */
            LWIP_DEBUGF(TCP_DEBUG, ("tcp_alloc: killing connection with prio lower than %d\n", prio));
            tcp_kill_prio(prio);
            /* Try to allocate a tcp_pcb again. */
            pcb = (struct tcp_pcb *)memp_malloc(MEMP_TCP_PCB);

            if (pcb != NULL) {
                /* adjust err stats: memp_malloc failed twice before */
                MEMP_STATS_DEC(err, MEMP_TCP_PCB);
            }
        }

        if (pcb != NULL) {
            /* adjust err stats: timewait PCB was freed above */
            MEMP_STATS_DEC(err, MEMP_TCP_PCB);
        }
    }

    if (pcb != NULL) {
        memset(pcb, 0, sizeof(struct tcp_pcb));
        pcb->prio         = prio;
        pcb->snd_buf      = TCP_SND_BUF;
        pcb->snd_queuelen = 0;
        pcb->rcv_wnd      = TCP_WND;
        pcb->rcv_ann_wnd  = TCP_WND;
        pcb->tos          = 0;
        pcb->ttl          = TCP_TTL;
        /* As initial send MSS, we use TCP_MSS but limit it to 536.
           The send MSS is updated when an MSS option is received. */
        pcb->mss          = (TCP_MSS > 536) ? 536 : TCP_MSS;
        pcb->rto          = 3000 / TCP_SLOW_INTERVAL;
        pcb->sa           = 0;
        pcb->sv           = 3000 / TCP_SLOW_INTERVAL;
        pcb->rtime        = -1;
        pcb->cwnd         = 1;
        iss               = tcp_next_iss();
        pcb->snd_wl2      = iss;
        pcb->snd_nxt      = iss;
        pcb->lastack      = iss;
        pcb->snd_lbb      = iss;
        pcb->tmr          = tcp_ticks;
        pcb->last_timer   = tcp_timer_ctr;

        pcb->polltmr      = 0;

#if LWIP_CALLBACK_API
        pcb->recv = tcp_recv_null;
#endif /* LWIP_CALLBACK_API */

        /* Init KEEPALIVE timer */
        pcb->keep_idle = TCP_KEEPIDLE_DEFAULT;

#if LWIP_TCP_KEEPALIVE
        pcb->keep_intvl = TCP_KEEPINTVL_DEFAULT;
        pcb->keep_cnt   = TCP_KEEPCNT_DEFAULT;
#endif /* LWIP_TCP_KEEPALIVE */

        pcb->keep_cnt_sent = 0;
    }

    return pcb;
}

/**
 * @brief 创建一个普通优先级的 TCP 控制块。
 *
 * @details 等价于 tcp_alloc(TCP_PRIO_NORMAL)。新 pcb 处于 CLOSED 状态，未挂入
 *          任何链表，需 tcp_bind()/tcp_connect()/tcp_listen_with_backlog()
 *          后才能使用。
 *
 * @return 新建的 pcb；内存不足时返回 NULL
 */
struct tcp_pcb *tcp_new(void)
{
    return tcp_alloc(TCP_PRIO_NORMAL);
}

/**
 * @brief 设置传给各回调函数的用户参数。
 *
 * @details 对监听 pcb 和连接 pcb 均有效，写入 callback_arg。
 *
 * @param[in,out] pcb 连接或监听 pcb
 * @param[in]     arg 用户参数
 */
void tcp_arg(struct tcp_pcb *pcb, void *arg)
{
    /* This function is allowed to be called for both listen pcbs and
       connection pcbs. */
    pcb->callback_arg = arg;
}
#if LWIP_CALLBACK_API

/**
 * @brief 注册接收数据回调。
 *
 * @details 仅在开启 LWIP_CALLBACK_API 时可用；要求不是 LISTEN pcb。
 *
 * @param[in,out] pcb  连接控制块
 * @param[in]     recv 接收回调
 */
void tcp_recv(struct tcp_pcb *pcb, tcp_recv_fn recv)
{
    LWIP_ASSERT("invalid socket state for recv callback", pcb->state != LISTEN);
    pcb->recv = recv;
}

/**
 * @brief 注册数据被对端确认后的发送完成回调。
 *
 * @details 仅在开启 LWIP_CALLBACK_API 时可用；要求不是 LISTEN pcb。
 *
 * @param[in,out] pcb  连接控制块
 * @param[in]     sent 发送完成回调
 */
void tcp_sent(struct tcp_pcb *pcb, tcp_sent_fn sent)
{
    LWIP_ASSERT("invalid socket state for sent callback", pcb->state != LISTEN);
    pcb->sent = sent;
}

/**
 * @brief 注册致命错误回调。
 *
 * @details 仅在开启 LWIP_CALLBACK_API 时可用；要求不是 LISTEN pcb。连接被
 *          中止时会以 ERR_ABRT 等错误码调用该回调，此时 pcb 已被释放。
 *
 * @param[in,out] pcb 连接控制块
 * @param[in]     err 错误回调
 */
void tcp_err(struct tcp_pcb *pcb, tcp_err_fn err)
{
    LWIP_ASSERT("invalid socket state for err callback", pcb->state != LISTEN);
    pcb->errf = err;
}

/**
 * @brief 注册新连接到来时的 accept 回调。
 *
 * @details 仅在开启 LWIP_CALLBACK_API 时可用，对监听 pcb 和连接 pcb 均有效。
 *
 * @param[in,out] pcb    监听或连接 pcb
 * @param[in]     accept accept 回调
 */
void tcp_accept(struct tcp_pcb *pcb, tcp_accept_fn accept)
{
    /* This function is allowed to be called for both listen pcbs and
       connection pcbs. */
    pcb->accept = accept;
}
#endif /* LWIP_CALLBACK_API */

/**
 * @brief 注册周期轮询回调并设置轮询间隔。
 *
 * @details 要求不是 LISTEN pcb；开启 LWIP_CALLBACK_API 时保存 poll 回调，
 *          否则忽略回调参数。间隔以慢定时器周期（500 ms）为单位，由
 *          tcp_slowtmr() 递增 polltmr 到期后调用。
 *
 * @param[in,out] pcb      连接控制块
 * @param[in]     poll     轮询回调
 * @param[in]     interval 轮询间隔（慢定时器周期数）
 */
void tcp_poll(struct tcp_pcb *pcb, tcp_poll_fn poll, u8_t interval)
{
    LWIP_ASSERT("invalid socket state for poll", pcb->state != LISTEN);
#if LWIP_CALLBACK_API
    pcb->poll = poll;
#else  /* LWIP_CALLBACK_API */
    LWIP_UNUSED_ARG(poll);
#endif /* LWIP_CALLBACK_API */
    pcb->pollinterval = interval;
}

/**
 * @brief 清空 pcb 上缓冲的数据和发送队列。
 *
 * @details 仅对非 CLOSED、非 TIME-WAIT、非 LISTEN 的 pcb 动作：SYN_RCVD 时
 *          找到对应监听 pcb 并递减 accepts_pending；释放 refused_data、ooseq、
 *          unsent 和 unacked 队列，停止重传定时器（rtime = -1），并清除
 *          unsent_oversize。pcb 本身不释放，状态也不改变。
 *
 * @param[in,out] pcb 要清空的 pcb
 */
void tcp_pcb_purge(struct tcp_pcb *pcb)
{
    if (pcb->state != CLOSED && pcb->state != TIME_WAIT && pcb->state != LISTEN) {

        LWIP_DEBUGF(TCP_DEBUG, ("tcp_pcb_purge\n"));

#if TCP_LISTEN_BACKLOG

        if (pcb->state == SYN_RCVD) {
            /* Need to find the corresponding listen_pcb and decrease its accepts_pending */
            struct tcp_pcb_listen *lpcb;
            LWIP_ASSERT("tcp_pcb_purge: pcb->state == SYN_RCVD but tcp_listen_pcbs is NULL", tcp_listen_pcbs.listen_pcbs != NULL);

            for (lpcb = tcp_listen_pcbs.listen_pcbs; lpcb != NULL; lpcb = lpcb->next) {
                if ((lpcb->local_port == pcb->local_port) && (ip_addr_isany(&lpcb->local_ip) || ip_addr_cmp(&pcb->local_ip, &lpcb->local_ip))) {
                    /* port and address of the listen pcb match the timed-out pcb */
                    LWIP_ASSERT("tcp_pcb_purge: listen pcb does not have accepts pending", lpcb->accepts_pending > 0);
                    lpcb->accepts_pending--;
                    break;
                }
            }
        }

#endif /* TCP_LISTEN_BACKLOG */

        if (pcb->refused_data != NULL) {
            LWIP_DEBUGF(TCP_DEBUG, ("tcp_pcb_purge: data left on ->refused_data\n"));
            pbuf_free(pcb->refused_data);
            pcb->refused_data = NULL;
        }

        if (pcb->unsent != NULL) {
            LWIP_DEBUGF(TCP_DEBUG, ("tcp_pcb_purge: not all data sent\n"));
        }

        if (pcb->unacked != NULL) {
            LWIP_DEBUGF(TCP_DEBUG, ("tcp_pcb_purge: data left on ->unacked\n"));
        }

#if TCP_QUEUE_OOSEQ

        if (pcb->ooseq != NULL) {
            LWIP_DEBUGF(TCP_DEBUG, ("tcp_pcb_purge: data left on ->ooseq\n"));
        }

        tcp_segs_free(pcb->ooseq);
        pcb->ooseq = NULL;
#endif /* TCP_QUEUE_OOSEQ */

        /* Stop the retransmission timer as it will expect data on unacked
           queue if it fires */
        pcb->rtime = -1;

        tcp_segs_free(pcb->unsent);
        tcp_segs_free(pcb->unacked);
        pcb->unacked = pcb->unsent = NULL;
#if TCP_OVERSIZE
        pcb->unsent_oversize = 0;
#endif /* TCP_OVERSIZE */
    }
}

/**
 * @brief 把 pcb 从指定链表移除并清空其队列。
 *
 * @details 先从 pcblist 摘除，再调用 tcp_pcb_purge()；若仍有延迟 ACK 且不是
 *          TIME-WAIT/LISTEN，则置 ACK_NOW 立即输出；随后用断言确认各发送
 *          队列已空，把状态置为 CLOSED，并校验 pcb 链表一致性。
 *
 * @param[in,out] pcblist 要摘除的链表头指针
 * @param[in,out] pcb     要移除的 pcb（本身不释放）
 */
void tcp_pcb_remove(struct tcp_pcb **pcblist, struct tcp_pcb *pcb)
{
    TCP_RMV(pcblist, pcb);

    tcp_pcb_purge(pcb);

    /* if there is an outstanding delayed ACKs, send it */
    if (pcb->state != TIME_WAIT && pcb->state != LISTEN && pcb->flags & TF_ACK_DELAY) {
        pcb->flags |= TF_ACK_NOW;
        tcp_output(pcb);
    }

    if (pcb->state != LISTEN) {
        LWIP_ASSERT("unsent segments leaking", pcb->unsent == NULL);
        LWIP_ASSERT("unacked segments leaking", pcb->unacked == NULL);
#if TCP_QUEUE_OOSEQ
        LWIP_ASSERT("ooseq segments leaking", pcb->ooseq == NULL);
#endif /* TCP_QUEUE_OOSEQ */
    }

    pcb->state = CLOSED;

    LWIP_ASSERT("tcp_pcb_remove: tcp_pcbs_sane()", tcp_pcbs_sane());
}

/**
 * @brief 生成新的初始发送序号（ISS）。
 *
 * @details 使用静态变量 iss（初值 6510）累加当前 tcp_ticks 后返回。该实现只
 *          提供粗略的递增随机性，并非密码学安全的随机数。
 *
 * @return 新的 32 位初始序号
 */
u32_t tcp_next_iss(void)
{
    static u32_t iss = 6510;

    iss += tcp_ticks; /* XXX */
    return iss;
}

#if TCP_CALCULATE_EFF_SEND_MSS
/**
 * @brief 根据出口接口 MTU 计算有效发送 MSS。
 *
 * @details 通过 ip_route() 找到发往 addr 的出口 netif；若其 MTU 非 0，则取
 *          调用者给定 MSS 与 mtu - IP 头 - TCP 头 的较小值。
 *
 * @param[in] sendmss 期望的发送 MSS
 * @param[in] addr     远端地址
 *
 * @return 实际可用的发送 MSS；无路由或 MTU 未知时原样返回 sendmss
 */
u16_t tcp_eff_send_mss(u16_t sendmss, ip_addr_t *addr)
{
    u16_t         mss_s;
    struct netif *outif;

    outif = ip_route(addr);

    if ((outif != NULL) && (outif->mtu != 0)) {
        mss_s   = outif->mtu - IP_HLEN - TCP_HLEN;
        /* RFC 1122, chap 4.2.2.6:
         * Eff.snd.MSS = min(SendMSS+20, MMS_S) - TCPhdrsize - IPoptionsize
         * We correct for TCP options in tcp_write(), and don't support IP options.
         */
        sendmss = LWIP_MIN(sendmss, mss_s);
    }

    return sendmss;
}
#endif /* TCP_CALCULATE_EFF_SEND_MSS */

/**
 * @brief 返回 TCP 状态对应的可读字符串。
 *
 * @param[in] s TCP 状态枚举值
 *
 * @return 指向静态状态名数组中的字符串
 */
const char *tcp_debug_state_str(enum tcp_state s)
{
    return tcp_state_str[s];
}

#if TCP_DEBUG || TCP_INPUT_DEBUG || TCP_OUTPUT_DEBUG
/**
 * @brief 以调试格式打印 TCP 头各字段。
 *
 * @details 仅在任一 TCP 调试宏打开时编译，输出源/目的端口、序号、确认号、
 *          头长度、标志、窗口、校验和与紧急指针。
 *
 * @param[in] tcphdr 指向 TCP 头
 */
void tcp_debug_print(struct tcp_hdr *tcphdr)
{
    LWIP_DEBUGF(TCP_DEBUG, ("TCP header:\n"));
    LWIP_DEBUGF(TCP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(TCP_DEBUG, ("|    %5" U16_F "      |    %5" U16_F "      | (src port, dest port)\n", ntohs(tcphdr->src), ntohs(tcphdr->dest)));
    LWIP_DEBUGF(TCP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(TCP_DEBUG, ("|           %010" U32_F "          | (seq no)\n", ntohl(tcphdr->seqno)));
    LWIP_DEBUGF(TCP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(TCP_DEBUG, ("|           %010" U32_F "          | (ack no)\n", ntohl(tcphdr->ackno)));
    LWIP_DEBUGF(TCP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(
        TCP_DEBUG, ("| %2" U16_F " |   |%" U16_F "%" U16_F "%" U16_F "%" U16_F "%" U16_F "%" U16_F "|     %5" U16_F "     | (hdrlen, flags (",
                    TCPH_HDRLEN(tcphdr), TCPH_FLAGS(tcphdr) >> 5 & 1, TCPH_FLAGS(tcphdr) >> 4 & 1, TCPH_FLAGS(tcphdr) >> 3 & 1,
                    TCPH_FLAGS(tcphdr) >> 2 & 1, TCPH_FLAGS(tcphdr) >> 1 & 1, TCPH_FLAGS(tcphdr) & 1, ntohs(tcphdr->wnd)));
    tcp_debug_print_flags(TCPH_FLAGS(tcphdr));
    LWIP_DEBUGF(TCP_DEBUG, ("), win)\n"));
    LWIP_DEBUGF(TCP_DEBUG, ("+-------------------------------+\n"));
    LWIP_DEBUGF(TCP_DEBUG, ("|    0x%04" X16_F "     |     %5" U16_F "     | (chksum, urgp)\n", ntohs(tcphdr->chksum), ntohs(tcphdr->urgp)));
    LWIP_DEBUGF(TCP_DEBUG, ("+-------------------------------+\n"));
}

/**
 * @brief 以调试格式打印 TCP 状态。
 *
 * @param[in] s 要打印的状态
 */
void tcp_debug_print_state(enum tcp_state s)
{
    LWIP_DEBUGF(TCP_DEBUG, ("State: %s\n", tcp_state_str[s]));
}

/**
 * @brief 以调试格式打印 TCP 标志位。
 *
 * @details 依次输出所有置位的标志名称：FIN、SYN、RST、PSH、ACK、URG、ECE、
 *          CWR。
 *
 * @param[in] flags TCP 标志位组合
 */
void tcp_debug_print_flags(u8_t flags)
{
    if (flags & TCP_FIN) {
        LWIP_DEBUGF(TCP_DEBUG, ("FIN "));
    }

    if (flags & TCP_SYN) {
        LWIP_DEBUGF(TCP_DEBUG, ("SYN "));
    }

    if (flags & TCP_RST) {
        LWIP_DEBUGF(TCP_DEBUG, ("RST "));
    }

    if (flags & TCP_PSH) {
        LWIP_DEBUGF(TCP_DEBUG, ("PSH "));
    }

    if (flags & TCP_ACK) {
        LWIP_DEBUGF(TCP_DEBUG, ("ACK "));
    }

    if (flags & TCP_URG) {
        LWIP_DEBUGF(TCP_DEBUG, ("URG "));
    }

    if (flags & TCP_ECE) {
        LWIP_DEBUGF(TCP_DEBUG, ("ECE "));
    }

    if (flags & TCP_CWR) {
        LWIP_DEBUGF(TCP_DEBUG, ("CWR "));
    }

    LWIP_DEBUGF(TCP_DEBUG, ("\n"));
}

/**
 * @brief 以调试格式打印所有 TCP pcb 链表。
 *
 * @details 依次输出活动表、监听表和 TIME-WAIT 表中每个 pcb 的本地/远端端口、
 *          snd_nxt、rcv_nxt 及状态。
 */
void tcp_debug_print_pcbs(void)
{
    struct tcp_pcb *pcb;
    LWIP_DEBUGF(TCP_DEBUG, ("Active PCB states:\n"));

    for (pcb = tcp_active_pcbs; pcb != NULL; pcb = pcb->next) {
        LWIP_DEBUGF(
            TCP_DEBUG, ("Local port %" U16_F ", foreign port %" U16_F " snd_nxt %" U32_F " rcv_nxt %" U32_F " ", pcb->local_port, pcb->remote_port,
                        pcb->snd_nxt, pcb->rcv_nxt));
        tcp_debug_print_state(pcb->state);
    }

    LWIP_DEBUGF(TCP_DEBUG, ("Listen PCB states:\n"));

    for (pcb = (struct tcp_pcb *)tcp_listen_pcbs.pcbs; pcb != NULL; pcb = pcb->next) {
        LWIP_DEBUGF(
            TCP_DEBUG, ("Local port %" U16_F ", foreign port %" U16_F " snd_nxt %" U32_F " rcv_nxt %" U32_F " ", pcb->local_port, pcb->remote_port,
                        pcb->snd_nxt, pcb->rcv_nxt));
        tcp_debug_print_state(pcb->state);
    }

    LWIP_DEBUGF(TCP_DEBUG, ("TIME-WAIT PCB states:\n"));

    for (pcb = tcp_tw_pcbs; pcb != NULL; pcb = pcb->next) {
        LWIP_DEBUGF(
            TCP_DEBUG, ("Local port %" U16_F ", foreign port %" U16_F " snd_nxt %" U32_F " rcv_nxt %" U32_F " ", pcb->local_port, pcb->remote_port,
                        pcb->snd_nxt, pcb->rcv_nxt));
        tcp_debug_print_state(pcb->state);
    }
}

/**
 * @brief 校验 TCP pcb 链表状态的一致性。
 *
 * @details 用断言检查活动表中没有 CLOSED/LISTEN/TIME_WAIT 状态的 pcb，以及
 *          TIME-WAIT 表中的 pcb 状态均为 TIME_WAIT。
 *
 * @return 恒为 1（断言失败时由断言机制处理）
 */
s16_t tcp_pcbs_sane(void)
{
    struct tcp_pcb *pcb;

    for (pcb = tcp_active_pcbs; pcb != NULL; pcb = pcb->next) {
        LWIP_ASSERT("tcp_pcbs_sane: active pcb->state != CLOSED", pcb->state != CLOSED);
        LWIP_ASSERT("tcp_pcbs_sane: active pcb->state != LISTEN", pcb->state != LISTEN);
        LWIP_ASSERT("tcp_pcbs_sane: active pcb->state != TIME-WAIT", pcb->state != TIME_WAIT);
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (pcb = tcp_tw_pcbs; pcb != NULL; pcb = pcb->next) {
        LWIP_ASSERT("tcp_pcbs_sane: tw pcb->state == TIME-WAIT", pcb->state == TIME_WAIT);
    }

    return 1;
}
#endif /* TCP_DEBUG */

#endif /* LWIP_TCP */
