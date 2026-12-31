/**
 * @file fsm.c
 * @brief PPP 链路控制协议（LCP）与网络控制协议（IPCP 等）共用的有限状态机。
 *
 *****************************************************************************
 * fsm.c - Network Control Protocol Finite State Machine program file.
 *
 * Copyright (c) 2003 by Marc Boucher, Services Informatiques (MBSI) inc.
 * portions Copyright (c) 1997 by Global Election Systems Inc.
 *
 * The authors hereby grant permission to use, copy, modify, distribute,
 * and license this software and its documentation for any purpose, provided
 * that existing copyright notices are retained in all copies and that this
 * notice and the following disclaimer are included verbatim in any
 * distributions. No written agreement, license, or royalty fee is required
 * for any of the authorized uses.
 *
 * THIS SOFTWARE IS PROVIDED BY THE CONTRIBUTORS *AS IS* AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 ******************************************************************************
 * REVISION HISTORY
 *
 * 03-01-01 Marc Boucher <marc@mbsi.ca>
 *   Ported to lwIP.
 * 97-12-01 Guy Lancaster <lancasterg@acm.org>, Global Election Systems Inc.
 *   Original based on BSD fsm.c.
 *****************************************************************************/
/*
 * fsm.c - {Link, IP} Control Protocol Finite State Machine.
 *
 * Copyright (c) 1989 Carnegie Mellon University.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms are permitted
 * provided that the above copyright notice and this paragraph are
 * duplicated in all such forms and that any documentation,
 * advertising materials, and other materials related to such
 * distribution and use acknowledge that the software was developed
 * by Carnegie Mellon University.  The name of the
 * University may not be used to endorse or promote products derived
 * from this software without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED ``AS IS'' AND WITHOUT ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, WITHOUT LIMITATION, THE IMPLIED
 * WARRANTIES OF MERCHANTIBILITY AND FITNESS FOR A PARTICULAR PURPOSE.
 */

/*
 * TODO:
 * Randomize fsm id on link/init.
 * Deal with variable outgoing MTU.
 */

#include "lwip/opt.h"

#if PPP_SUPPORT /* don't build if not configured for use in lwipopts.h */

#include "ppp_impl.h"
#include "pppdebug.h"

#include "fsm.h"

#include <string.h>

#if PPP_DEBUG
static const char *ppperr_strerr[] = {
    "LS_INITIAL",  /* LS_INITIAL  0 */
    "LS_STARTING", /* LS_STARTING 1 */
    "LS_CLOSED",   /* LS_CLOSED   2 */
    "LS_STOPPED",  /* LS_STOPPED  3 */
    "LS_CLOSING",  /* LS_CLOSING  4 */
    "LS_STOPPING", /* LS_STOPPING 5 */
    "LS_REQSENT",  /* LS_REQSENT  6 */
    "LS_ACKRCVD",  /* LS_ACKRCVD  7 */
    "LS_ACKSENT",  /* LS_ACKSENT  8 */
    "LS_OPENED"    /* LS_OPENED   9 */
};
#endif             /* PPP_DEBUG */

static void fsm_timeout(void *);
static void fsm_rconfreq(fsm *, uint8_t, uint8_t *, int);
static void fsm_rconfack(fsm *, int, uint8_t *, int);
static void fsm_rconfnakrej(fsm *, int, int, uint8_t *, int);
static void fsm_rtermreq(fsm *, int, uint8_t *, int);
static void fsm_rtermack(fsm *);
static void fsm_rcoderej(fsm *, uint8_t *, int);
static void fsm_sconfreq(fsm *, int);

#define PROTO_NAME(f) ((f)->callbacks->proto_name)

int peer_mru[NUM_PPP];

/**
 * @brief 初始化有限状态机。
 *
 * @details 把状态置为 LS_INITIAL，清零标志、报文 id 和终止原因长度，
 *          并恢复默认的重传超时、最大 Configure-Request/Terminate-Request
 *          重传次数及最大 Nak 循环次数。
 *
 * @param[out] f 待初始化的 FSM。
 */
void fsm_init(fsm *f)
{
    f->state               = LS_INITIAL;
    f->flags               = 0;
    f->id                  = 0; /* XXX Start with random id? */
    f->timeouttime         = FSM_DEFTIMEOUT;
    f->maxconfreqtransmits = FSM_DEFMAXCONFREQS;
    f->maxtermtransmits    = FSM_DEFMAXTERMREQS;
    f->maxnakloops         = FSM_DEFMAXNAKLOOPS;
    f->term_reason_len     = 0;
}

/**
 * @brief 通知 FSM 底层链路已就绪。
 *
 * @details LS_INITIAL 直接进入 LS_CLOSED；LS_STARTING 时若设置 OPT_SILENT
 *          则进入 LS_STOPPED，否则发送初始 Configure-Request 并进入
 *          LS_REQSENT；其余状态只记录调试日志。
 *
 * @param[in,out] f FSM 实例。
 */
void fsm_lowerup(fsm *f)
{
    int oldState = f->state;

    LWIP_UNUSED_ARG(oldState);

    switch (f->state) {
        case LS_INITIAL:
            f->state = LS_CLOSED;
            break;

        case LS_STARTING:
            if (f->flags & OPT_SILENT) {
                f->state = LS_STOPPED;
            } else {
                /* Send an initial configure-request */
                fsm_sconfreq(f, 0);
                f->state = LS_REQSENT;
            }

            break;

        default:
            FSMDEBUG(LOG_INFO, ("%s: Up event in state %d (%s)!\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));
    }

    FSMDEBUG(
        LOG_INFO, ("%s: lowerup state %d (%s) -> %d (%s)\n", PROTO_NAME(f), oldState, ppperr_strerr[oldState], f->state, ppperr_strerr[f->state]));
}

/**
 * @brief 通知 FSM 底层链路已关闭。
 *
 * @details 按当前状态迁移：LS_CLOSED→LS_INITIAL；LS_STOPPED→LS_STARTING
 *          并回调 starting；LS_CLOSING→LS_INITIAL 并取消定时器；
 *          LS_STOPPING/REQSENT/ACKRCVD/ACKSENT→LS_STARTING 并取消定时器；
 *          LS_OPENED 先回调 down 再进入 LS_STARTING。
 *
 * @param[in,out] f FSM 实例。
 */
void fsm_lowerdown(fsm *f)
{
    int oldState = f->state;

    LWIP_UNUSED_ARG(oldState);

    switch (f->state) {
        case LS_CLOSED:
            f->state = LS_INITIAL;
            break;

        case LS_STOPPED:
            f->state = LS_STARTING;

            if (f->callbacks->starting) {
                (*f->callbacks->starting)(f);
            }

            break;

        case LS_CLOSING:
            f->state = LS_INITIAL;
            UNTIMEOUT(fsm_timeout, f); /* Cancel timeout */
            break;

        case LS_STOPPING:
        case LS_REQSENT:
        case LS_ACKRCVD:
        case LS_ACKSENT:
            f->state = LS_STARTING;
            UNTIMEOUT(fsm_timeout, f); /* Cancel timeout */
            break;

        case LS_OPENED:
            if (f->callbacks->down) {
                (*f->callbacks->down)(f);
            }

            f->state = LS_STARTING;
            break;

        default:
            FSMDEBUG(LOG_INFO, ("%s: Down event in state %d (%s)!\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));
    }

    FSMDEBUG(
        LOG_INFO, ("%s: lowerdown state %d (%s) -> %d (%s)\n", PROTO_NAME(f), oldState, ppperr_strerr[oldState], f->state, ppperr_strerr[f->state]));
}

/**
 * @brief 上层允许链路建立时启动 FSM。
 *
 * @details LS_INITIAL→LS_STARTING 并回调 starting；LS_CLOSED 时按
 *          OPT_SILENT 进入 LS_STOPPED 或发送 Configure-Request 后进入
 *          LS_REQSENT；LS_CLOSING 先转 LS_STOPPING，随后与 LS_STOPPED/
 *          LS_OPENED 一样在设置 OPT_RESTART 时通过 lowerdown+lowerup 重启。
 *
 * @param[in,out] f FSM 实例。
 */
void fsm_open(fsm *f)
{
    int oldState = f->state;

    LWIP_UNUSED_ARG(oldState);

    switch (f->state) {
        case LS_INITIAL:
            f->state = LS_STARTING;

            if (f->callbacks->starting) {
                (*f->callbacks->starting)(f);
            }

            break;

        case LS_CLOSED:
            if (f->flags & OPT_SILENT) {
                f->state = LS_STOPPED;
            } else {
                /* Send an initial configure-request */
                fsm_sconfreq(f, 0);
                f->state = LS_REQSENT;
            }

            break;

        case LS_CLOSING:
            f->state = LS_STOPPING;

        /* fall through */
        case LS_STOPPED:
        case LS_OPENED:
            if (f->flags & OPT_RESTART) {
                fsm_lowerdown(f);
                fsm_lowerup(f);
            }

            break;
        default:
            break;
    }

    FSMDEBUG(LOG_INFO, ("%s: open state %d (%s) -> %d (%s)\n", PROTO_NAME(f), oldState, ppperr_strerr[oldState], f->state, ppperr_strerr[f->state]));
}

#if 0 /* backport pppd 2.4.4b1; */
/*
 * terminate_layer - Start process of shutting down the FSM
 *
 * Cancel any timeout running, notify upper layers we're done, and
 * send a terminate-request message as configured.
 */
static void
terminate_layer(fsm *f, int nextstate)
{
    /* @todo */
}
#endif

/**
 * @brief 开始关闭链路。
 *
 * @details 保存终止原因及其长度：LS_STARTING→LS_INITIAL，LS_STOPPED→
 *          LS_CLOSED，LS_STOPPING→LS_CLOSING；在 REQSENT/ACKRCVD/ACKSENT/
 *          OPENED 状态下取消定时器（OPENED 还回调 down）、初始化重传计数、
 *          发送 Terminate-Request、启动定时器并进入 LS_CLOSING。
 *
 * @param[in,out] f      FSM 实例。
 * @param[in]     reason 终止原因字符串，可为 NULL；仅保存指针。
 */
void fsm_close(fsm *f, char *reason)
{
    int oldState = f->state;

    LWIP_UNUSED_ARG(oldState);

    f->term_reason     = reason;
    f->term_reason_len = (reason == NULL ? 0 : (int)strlen(reason));

    switch (f->state) {
        case LS_STARTING:
            f->state = LS_INITIAL;
            break;

        case LS_STOPPED:
            f->state = LS_CLOSED;
            break;

        case LS_STOPPING:
            f->state = LS_CLOSING;
            break;

        case LS_REQSENT:
        case LS_ACKRCVD:
        case LS_ACKSENT:
        case LS_OPENED:
            if (f->state != LS_OPENED) {
                UNTIMEOUT(fsm_timeout, f); /* Cancel timeout */
            } else if (f->callbacks->down) {
                (*f->callbacks->down)(f);  /* Inform upper layers we're down */
            }

            /* Init restart counter, send Terminate-Request */
            f->retransmits = f->maxtermtransmits;
            fsm_sdata(f, TERMREQ, f->reqid = ++f->id, (uint8_t *)f->term_reason, f->term_reason_len);
            TIMEOUT(fsm_timeout, f, f->timeouttime);
            --f->retransmits;

            f->state = LS_CLOSING;
            break;
        default:
            break;
    }

    FSMDEBUG(
        LOG_INFO, ("%s: close reason=%s state %d (%s) -> %d (%s)\n", PROTO_NAME(f), reason, oldState, ppperr_strerr[oldState], f->state,
                   ppperr_strerr[f->state]));
}

/**
 * @brief FSM 重传定时器回调。
 *
 * @details 在 LS_CLOSING/LS_STOPPING 状态下，重传耗尽则迁移到
 *          LS_CLOSED/LS_STOPPED 并回调 finished，否则重发 Terminate-Request；
 *          在 LS_REQSENT/ACKRCVD/ACKSENT 状态下，重传耗尽则进入 LS_STOPPED
 *          （非被动模式回调 finished），否则回调 retransmit 并重发
 *          Configure-Request，若原状态为 LS_ACKRCVD 则退回 LS_REQSENT。
 *
 * @param[in] arg 指向 fsm 的指针。
 */
static void fsm_timeout(void *arg)
{
    fsm *f = (fsm *)arg;

    switch (f->state) {
        case LS_CLOSING:
        case LS_STOPPING:
            if (f->retransmits <= 0) {
                FSMDEBUG(LOG_WARNING, ("%s: timeout sending Terminate-Request state=%d (%s)\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));
                /*
                 * We've waited for an ack long enough.  Peer probably heard us.
                 */
                f->state = (f->state == LS_CLOSING) ? LS_CLOSED : LS_STOPPED;

                if (f->callbacks->finished) {
                    (*f->callbacks->finished)(f);
                }
            } else {
                FSMDEBUG(LOG_WARNING, ("%s: timeout resending Terminate-Requests state=%d (%s)\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));
                /* Send Terminate-Request */
                fsm_sdata(f, TERMREQ, f->reqid = ++f->id, (uint8_t *)f->term_reason, f->term_reason_len);
                TIMEOUT(fsm_timeout, f, f->timeouttime);
                --f->retransmits;
            }

            break;

        case LS_REQSENT:
        case LS_ACKRCVD:
        case LS_ACKSENT:
            if (f->retransmits <= 0) {
                FSMDEBUG(LOG_WARNING, ("%s: timeout sending Config-Requests state=%d (%s)\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));
                f->state = LS_STOPPED;

                if ((f->flags & OPT_PASSIVE) == 0 && f->callbacks->finished) {
                    (*f->callbacks->finished)(f);
                }
            } else {
                FSMDEBUG(LOG_WARNING, ("%s: timeout resending Config-Request state=%d (%s)\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));

                /* Retransmit the configure-request */
                if (f->callbacks->retransmit) {
                    (*f->callbacks->retransmit)(f);
                }

                fsm_sconfreq(f, 1); /* Re-send Configure-Request */

                if (f->state == LS_ACKRCVD) {
                    f->state = LS_REQSENT;
                }
            }

            break;

        default:
            FSMDEBUG(LOG_INFO, ("%s: UNHANDLED timeout event in state %d (%s)!\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));
    }
}

/**
 * @brief 处理收到的 FSM 报文。
 *
 * @details 解析并校验 code、id、length 头部；处于 LS_INITIAL/LS_STARTING
 *          时丢弃报文。随后按 code 分派给 Configure-Request/Ack/Nak/Reject、
 *          Terminate-Request/Ack、Code-Reject 处理函数；未知 code 先交给
 *          extcode 回调，未被处理时回复 Code-Reject。
 *
 * @param[in,out] f        FSM 实例。
 * @param[in]     inpacket 报文起始地址。
 * @param[in]     l        报文总长度。
 */
void fsm_input(fsm *f, uint8_t *inpacket, int l)
{
    uint8_t *inp = inpacket;
    uint8_t  code, id;
    int      len;

    /*
     * Parse header (code, id and length).
     * If packet too short, drop it.
     */
    if (l < HEADERLEN) {
        FSMDEBUG(LOG_WARNING, ("fsm_input(%x): Rcvd short header.\n", f->protocol));
        return;
    }

    GETCHAR(code, inp);
    GETCHAR(id, inp);
    GETSHORT(len, inp);

    if (len < HEADERLEN) {
        FSMDEBUG(LOG_INFO, ("fsm_input(%x): Rcvd illegal length.\n", f->protocol));
        return;
    }

    if (len > l) {
        FSMDEBUG(LOG_INFO, ("fsm_input(%x): Rcvd short packet.\n", f->protocol));
        return;
    }

    len -= HEADERLEN; /* subtract header length */

    if (f->state == LS_INITIAL || f->state == LS_STARTING) {
        FSMDEBUG(LOG_INFO, ("fsm_input(%x): Rcvd packet in state %d (%s).\n", f->protocol, f->state, ppperr_strerr[f->state]));
        return;
    }

    FSMDEBUG(LOG_INFO, ("fsm_input(%s):%d,%d,%d\n", PROTO_NAME(f), code, id, l));

    /*
     * Action depends on code.
     */
    switch (code) {
        case CONFREQ:
            fsm_rconfreq(f, id, inp, len);
            break;

        case CONFACK:
            fsm_rconfack(f, id, inp, len);
            break;

        case CONFNAK:
        case CONFREJ:
            fsm_rconfnakrej(f, code, id, inp, len);
            break;

        case TERMREQ:
            fsm_rtermreq(f, id, inp, len);
            break;

        case TERMACK:
            fsm_rtermack(f);
            break;

        case CODEREJ:
            fsm_rcoderej(f, inp, len);
            break;

        default:
            FSMDEBUG(LOG_INFO, ("fsm_input(%s): default: \n", PROTO_NAME(f)));

            if (!f->callbacks->extcode || !(*f->callbacks->extcode)(f, code, id, inp, len)) {
                fsm_sdata(f, CODEREJ, ++f->id, inpacket, len + HEADERLEN);
            }

            break;
    }
}

/**
 * @brief 处理 Configure-Request。
 *
 * @details 按状态响应：LS_CLOSED 回复 Terminate-Ack；LS_CLOSING/
 *          LS_STOPPING 忽略；LS_OPENED 回调 down 后重发 Configure-Request；
 *          LS_STOPPED 发送 Configure-Request 并进入 LS_REQSENT。随后把选项
 *          交给 reqci 回调检查（无回调时按是否有选项决定全部 Ack 或 Rej），
 *          发送 Ack/Nak/Rej；Ack 且原状态为 LS_ACKRCVD 时进入 LS_OPENED 并
 *          回调 up，否则进入 LS_ACKSENT 并清零 nakloops；非 Ack 时除
 *          LS_ACKRCVD 外退回 LS_REQSENT，Nak 时递增 nakloops。
 *
 * @param[in,out] f   FSM 实例。
 * @param[in]     id  请求报文 id。
 * @param[in,out] inp 选项数据，可能被 reqci 就地修改。
 * @param[in]     len 选项数据长度。
 */
static void fsm_rconfreq(fsm *f, uint8_t id, uint8_t *inp, int len)
{
    int code, reject_if_disagree;

    FSMDEBUG(LOG_INFO, ("fsm_rconfreq(%s): Rcvd id %d state=%d (%s)\n", PROTO_NAME(f), id, f->state, ppperr_strerr[f->state]));

    switch (f->state) {
        case LS_CLOSED:
            /* Go away, we're closed */
            fsm_sdata(f, TERMACK, id, NULL, 0);
            return;

        case LS_CLOSING:
        case LS_STOPPING:
            return;

        case LS_OPENED:

            /* Go down and restart negotiation */
            if (f->callbacks->down) {
                (*f->callbacks->down)(f); /* Inform upper layers */
            }

            fsm_sconfreq(f, 0);           /* Send initial Configure-Request */
            break;

        case LS_STOPPED:
            /* Negotiation started by our peer */
            fsm_sconfreq(f, 0); /* Send initial Configure-Request */
            f->state = LS_REQSENT;
            break;
        default:
            break;
    }

    /*
     * Pass the requested configuration options
     * to protocol-specific code for checking.
     */
    if (f->callbacks->reqci) { /* Check CI */
        reject_if_disagree = (f->nakloops >= f->maxnakloops);
        code               = (*f->callbacks->reqci)(f, inp, &len, reject_if_disagree);
    } else if (len) {
        code = CONFREJ; /* Reject all CI */
    } else {
        code = CONFACK;
    }

    /* send the Ack, Nak or Rej to the peer */
    fsm_sdata(f, (uint8_t)code, id, inp, len);

    if (code == CONFACK) {
        if (f->state == LS_ACKRCVD) {
            UNTIMEOUT(fsm_timeout, f); /* Cancel timeout */
            f->state = LS_OPENED;

            if (f->callbacks->up) {
                (*f->callbacks->up)(f); /* Inform upper layers */
            }
        } else {
            f->state = LS_ACKSENT;
        }

        f->nakloops = 0;
    } else {
        /* we sent CONFNAK or CONFREJ */
        if (f->state != LS_ACKRCVD) {
            f->state = LS_REQSENT;
        }

        if (code == CONFNAK) {
            ++f->nakloops;
        }
    }
}

/**
 * @brief 处理 Configure-Ack。
 *
 * @details id 与 reqid 不匹配或已见过 Ack 时丢弃；ackci 回调校验失败也
 *          丢弃。通过后置 seen_ack：LS_CLOSED/LS_STOPPED 回复 Terminate-Ack；
 *          LS_REQSENT→LS_ACKRCVD 并重置重传计数；LS_ACKRCVD 取消定时器、
 *          重发 Configure-Request 并回到 LS_REQSENT；LS_ACKSENT→LS_OPENED
 *          并回调 up；LS_OPENED 回调 down 后重新协商。
 *
 * @param[in,out] f   FSM 实例。
 * @param[in]     id  应答报文 id。
 * @param[in]     inp 选项数据。
 * @param[in]     len 选项数据长度。
 */
static void fsm_rconfack(fsm *f, int id, uint8_t *inp, int len)
{
    FSMDEBUG(LOG_INFO, ("fsm_rconfack(%s): Rcvd id %d state=%d (%s)\n", PROTO_NAME(f), id, f->state, ppperr_strerr[f->state]));

    if (id != f->reqid || f->seen_ack) { /* Expected id? */
        return;                          /* Nope, toss... */
    }

    if (!(f->callbacks->ackci ? (*f->callbacks->ackci)(f, inp, len) : (len == 0))) {
        /* Ack is bad - ignore it */
        FSMDEBUG(LOG_INFO, ("%s: received bad Ack (length %d)\n", PROTO_NAME(f), len));
        return;
    }

    f->seen_ack = 1;

    switch (f->state) {
        case LS_CLOSED:
        case LS_STOPPED:
            fsm_sdata(f, TERMACK, (uint8_t)id, NULL, 0);
            break;

        case LS_REQSENT:
            f->state       = LS_ACKRCVD;
            f->retransmits = f->maxconfreqtransmits;
            break;

        case LS_ACKRCVD:
            /* Huh? an extra valid Ack? oh well... */
            UNTIMEOUT(fsm_timeout, f); /* Cancel timeout */
            fsm_sconfreq(f, 0);
            f->state = LS_REQSENT;
            break;

        case LS_ACKSENT:
            UNTIMEOUT(fsm_timeout, f); /* Cancel timeout */
            f->state       = LS_OPENED;
            f->retransmits = f->maxconfreqtransmits;

            if (f->callbacks->up) {
                (*f->callbacks->up)(f); /* Inform upper layers */
            }

            break;

        case LS_OPENED:

            /* Go down and restart negotiation */
            if (f->callbacks->down) {
                (*f->callbacks->down)(f); /* Inform upper layers */
            }

            fsm_sconfreq(f, 0);           /* Send initial Configure-Request */
            f->state = LS_REQSENT;
            break;
        default:
            break;
    }
}

/**
 * @brief 处理 Configure-Nak 或 Configure-Reject。
 *
 * @details 校验 id 与 seen_ack，并按 code 选择 nakci 或 rejci 回调；回调
 *          缺失或返回 0 时丢弃报文。通过后置 seen_ack：LS_CLOSED/
 *          LS_STOPPED 回复 Terminate-Ack；LS_REQSENT/LS_ACKSENT 取消定时器，
 *          回调返回负值时进入 LS_STOPPED（用于停止 CCP），否则重发
 *          Configure-Request；LS_ACKRCVD 取消定时器、重发请求并回到
 *          LS_REQSENT；LS_OPENED 回调 down 后重新协商。
 *
 * @param[in,out] f    FSM 实例。
 * @param[in]     code CONFNAK 或 CONFREJ。
 * @param[in]     id   报文 id。
 * @param[in]     inp  选项数据。
 * @param[in]     len  选项数据长度。
 */
static void fsm_rconfnakrej(fsm *f, int code, int id, uint8_t *inp, int len)
{
    int (*proc)(fsm *, uint8_t *, int);
    int ret;

    FSMDEBUG(LOG_INFO, ("fsm_rconfnakrej(%s): Rcvd id %d state=%d (%s)\n", PROTO_NAME(f), id, f->state, ppperr_strerr[f->state]));

    if (id != f->reqid || f->seen_ack) { /* Expected id? */
        return;                          /* Nope, toss... */
    }

    proc = (code == CONFNAK) ? f->callbacks->nakci : f->callbacks->rejci;

    if (!proc || !((ret = proc(f, inp, len)))) {
        /* Nak/reject is bad - ignore it */
        FSMDEBUG(LOG_INFO, ("%s: received bad %s (length %d)\n", PROTO_NAME(f), (code == CONFNAK ? "Nak" : "reject"), len));
        return;
    }

    f->seen_ack = 1;

    switch (f->state) {
        case LS_CLOSED:
        case LS_STOPPED:
            fsm_sdata(f, TERMACK, (uint8_t)id, NULL, 0);
            break;

        case LS_REQSENT:
        case LS_ACKSENT:
            /* They didn't agree to what we wanted - try another request */
            UNTIMEOUT(fsm_timeout, f); /* Cancel timeout */

            if (ret < 0) {
                f->state = LS_STOPPED; /* kludge for stopping CCP */
            } else {
                fsm_sconfreq(f, 0);    /* Send Configure-Request */
            }

            break;

        case LS_ACKRCVD:
            /* Got a Nak/reject when we had already had an Ack?? oh well... */
            UNTIMEOUT(fsm_timeout, f); /* Cancel timeout */
            fsm_sconfreq(f, 0);
            f->state = LS_REQSENT;
            break;

        case LS_OPENED:

            /* Go down and restart negotiation */
            if (f->callbacks->down) {
                (*f->callbacks->down)(f); /* Inform upper layers */
            }

            fsm_sconfreq(f, 0);           /* Send initial Configure-Request */
            f->state = LS_REQSENT;
            break;
        default:
            break;
    }
}

/**
 * @brief 处理 Terminate-Request。
 *
 * @details LS_ACKRCVD/LS_ACKSENT 退回 LS_REQSENT 继续尝试；LS_OPENED 时
 *          打印终止原因、回调 down、把重传计数清零、进入 LS_STOPPING 并
 *          启动定时器。无论处于何种状态，最后都回复 Terminate-Ack。
 *
 * @param[in,out] f   FSM 实例。
 * @param[in]     id  请求报文 id。
 * @param[in]     p   终止原因数据，仅用于调试打印。
 * @param[in]     len 终止原因长度。
 */
static void fsm_rtermreq(fsm *f, int id, uint8_t *p, int len)
{
    LWIP_UNUSED_ARG(p);

    FSMDEBUG(LOG_INFO, ("fsm_rtermreq(%s): Rcvd id %d state=%d (%s)\n", PROTO_NAME(f), id, f->state, ppperr_strerr[f->state]));

    switch (f->state) {
        case LS_ACKRCVD:
        case LS_ACKSENT:
            f->state = LS_REQSENT; /* Start over but keep trying */
            break;

        case LS_OPENED:
            if (len > 0) {
                FSMDEBUG(LOG_INFO, ("%s terminated by peer (%p)\n", PROTO_NAME(f), p));
            } else {
                FSMDEBUG(LOG_INFO, ("%s terminated by peer\n", PROTO_NAME(f)));
            }

            if (f->callbacks->down) {
                (*f->callbacks->down)(f); /* Inform upper layers */
            }

            f->retransmits = 0;
            f->state       = LS_STOPPING;
            TIMEOUT(fsm_timeout, f, f->timeouttime);
            break;
        default:
            break;
    }

    fsm_sdata(f, TERMACK, (uint8_t)id, NULL, 0);
}

/**
 * @brief 处理 Terminate-Ack。
 *
 * @details LS_CLOSING 取消定时器、进入 LS_CLOSED 并回调 finished；
 *          LS_STOPPING 取消定时器、进入 LS_STOPPED 并回调 finished；
 *          LS_ACKRCVD 退回 LS_REQSENT；LS_OPENED 回调 down 后重发
 *          Configure-Request。
 *
 * @param[in,out] f FSM 实例。
 */
static void fsm_rtermack(fsm *f)
{
    FSMDEBUG(LOG_INFO, ("fsm_rtermack(%s): state=%d (%s)\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));

    switch (f->state) {
        case LS_CLOSING:
            UNTIMEOUT(fsm_timeout, f);
            f->state = LS_CLOSED;

            if (f->callbacks->finished) {
                (*f->callbacks->finished)(f);
            }

            break;

        case LS_STOPPING:
            UNTIMEOUT(fsm_timeout, f);
            f->state = LS_STOPPED;

            if (f->callbacks->finished) {
                (*f->callbacks->finished)(f);
            }

            break;

        case LS_ACKRCVD:
            f->state = LS_REQSENT;
            break;

        case LS_OPENED:
            if (f->callbacks->down) {
                (*f->callbacks->down)(f); /* Inform upper layers */
            }

            fsm_sconfreq(f, 0);
            break;

        default:
            FSMDEBUG(LOG_INFO, ("fsm_rtermack(%s): UNHANDLED state=%d (%s)!!!\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));
    }
}

/**
 * @brief 处理 Code-Reject。
 *
 * @details 长度不足时丢弃；否则解析被拒绝的 code 和 id 并记录日志；
 *          若当前处于 LS_ACKRCVD 则退回 LS_REQSENT 重新协商。
 *
 * @param[in,out] f   FSM 实例。
 * @param[in]     inp 被拒绝报文的起始地址。
 * @param[in]     len 报文长度。
 */
static void fsm_rcoderej(fsm *f, uint8_t *inp, int len)
{
    uint8_t code, id;

    FSMDEBUG(LOG_INFO, ("fsm_rcoderej(%s): state=%d (%s)\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));

    if (len < HEADERLEN) {
        FSMDEBUG(LOG_INFO, ("fsm_rcoderej: Rcvd short Code-Reject packet!\n"));
        return;
    }

    GETCHAR(code, inp);
    GETCHAR(id, inp);
    FSMDEBUG(LOG_WARNING, ("%s: Rcvd Code-Reject for code %d, id %d\n", PROTO_NAME(f), code, id));

    if (f->state == LS_ACKRCVD) {
        f->state = LS_REQSENT;
    }
}

/**
 * @brief 处理 Protocol-Reject（对端不支持本协议）。
 *
 * @details 视为严重错误：LS_CLOSING 取消定时器后落入 LS_CLOSED；
 *          LS_STOPPING/REQSENT/ACKRCVD/ACKSENT 取消定时器后落入
 *          LS_STOPPED，以上两种情况都会回调 finished。LS_OPENED 则回调
 *          down、发送 Terminate-Request 并进入 LS_STOPPING。
 *
 * @param[in,out] f FSM 实例。
 */
void fsm_protreject(fsm *f)
{
    switch (f->state) {
        case LS_CLOSING:
            UNTIMEOUT(fsm_timeout, f); /* Cancel timeout */

        /* fall through */
        case LS_CLOSED:
            f->state = LS_CLOSED;

            if (f->callbacks->finished) {
                (*f->callbacks->finished)(f);
            }

            break;

        case LS_STOPPING:
        case LS_REQSENT:
        case LS_ACKRCVD:
        case LS_ACKSENT:
            UNTIMEOUT(fsm_timeout, f); /* Cancel timeout */

        /* fall through */
        case LS_STOPPED:
            f->state = LS_STOPPED;

            if (f->callbacks->finished) {
                (*f->callbacks->finished)(f);
            }

            break;

        case LS_OPENED:
            if (f->callbacks->down) {
                (*f->callbacks->down)(f);
            }

            /* Init restart counter, send Terminate-Request */
            f->retransmits = f->maxtermtransmits;
            fsm_sdata(f, TERMREQ, f->reqid = ++f->id, (uint8_t *)f->term_reason, f->term_reason_len);
            TIMEOUT(fsm_timeout, f, f->timeouttime);
            --f->retransmits;

            f->state = LS_STOPPING;
            break;

        default:
            FSMDEBUG(LOG_INFO, ("%s: Protocol-reject event in state %d (%s)!\n", PROTO_NAME(f), f->state, ppperr_strerr[f->state]));
    }
}

/**
 * @brief 构造并发送 Configure-Request。
 *
 * @details 若当前不在 LS_REQSENT/LS_ACKRCVD/LS_ACKSENT，则调用 resetci
 *          重置选项并清零 nakloops；非重传时重置重传计数并分配新 reqid；
 *          清零 seen_ack 后通过 cilen/addci 回调生成选项（长度不超过对端
 *          MRU），调用 fsm_sdata 发送，并启动重传定时器、递减计数。
 *
 * @param[in,out] f          FSM 实例。
 * @param[in]     retransmit 非 0 表示重传，沿用当前 reqid。
 */
static void fsm_sconfreq(fsm *f, int retransmit)
{
    uint8_t *outp;
    int      cilen;

    if (f->state != LS_REQSENT && f->state != LS_ACKRCVD && f->state != LS_ACKSENT) {
        /* Not currently negotiating - reset options */
        if (f->callbacks->resetci) {
            (*f->callbacks->resetci)(f);
        }

        f->nakloops = 0;
    }

    if (!retransmit) {
        /* New request - reset retransmission counter, use new ID */
        f->retransmits = f->maxconfreqtransmits;
        f->reqid       = ++f->id;
    }

    f->seen_ack = 0;

    /*
     * Make up the request packet
     */
    outp        = outpacket_buf[f->unit] + PPP_HDRLEN + HEADERLEN;

    if (f->callbacks->cilen && f->callbacks->addci) {
        cilen = (*f->callbacks->cilen)(f);

        if (cilen > peer_mru[f->unit] - (int)HEADERLEN) {
            cilen = peer_mru[f->unit] - HEADERLEN;
        }

        if (f->callbacks->addci) {
            (*f->callbacks->addci)(f, outp, &cilen);
        }
    } else {
        cilen = 0;
    }

    /* send the request to our peer */
    fsm_sdata(f, CONFREQ, f->reqid, outp, cilen);

    /* start the retransmit timer */
    --f->retransmits;
    TIMEOUT(fsm_timeout, f, f->timeouttime);

    FSMDEBUG(LOG_INFO, ("%s: sending Configure-Request, id %d\n", PROTO_NAME(f), f->reqid));
}

/**
 * @brief 通过 PPP 链路发送一个 FSM 报文。
 *
 * @details 按对端 MRU 截断数据长度；若数据不在 outpacket_buf 的预期位置
 *          则先复制到协议头之后，然后填写 code、id、长度并调用 pppWrite()
 *          发送。
 *
 * @param[in] f       FSM 实例。
 * @param[in] code    报文 code。
 * @param[in] id      报文 id。
 * @param[in] data    数据区，可为 NULL。
 * @param[in] datalen 数据长度。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void fsm_sdata(fsm *f, uint8_t code, uint8_t id, uint8_t *data, int datalen)
{
    uint8_t *outp;
    int      outlen;

    /* Adjust length to be smaller than MTU */
    outp = outpacket_buf[f->unit];

    if (datalen > peer_mru[f->unit] - (int)HEADERLEN) {
        datalen = peer_mru[f->unit] - HEADERLEN;
    }

    if (datalen && data != outp + PPP_HDRLEN + HEADERLEN) {
        BCOPY(data, outp + PPP_HDRLEN + HEADERLEN, datalen);
    }

    outlen = datalen + HEADERLEN;
    MAKEHEADER(outp, f->protocol);
    PUTCHAR(code, outp);
    PUTCHAR(id, outp);
    PUTSHORT(outlen, outp);
    pppWrite(f->unit, outpacket_buf[f->unit], outlen + PPP_HDRLEN);
    FSMDEBUG(LOG_INFO, ("fsm_sdata(%s): Sent code %d,%d,%d.\n", PROTO_NAME(f), code, id, outlen));
}

#endif /* PPP_SUPPORT */
