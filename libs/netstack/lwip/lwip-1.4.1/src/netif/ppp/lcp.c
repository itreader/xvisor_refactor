/**
 * @file lcp.c
 * @brief PPP 链路控制协议（LCP）实现：配置项协商、Echo 保活与链路终止。
 *
 * lcp.c - Network Link Control Protocol program file.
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
 *   Original.
 *****************************************************************************/

/*
 * lcp.c - PPP Link Control Protocol.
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

#include "lwip/opt.h"

#if PPP_SUPPORT /* don't build if not configured for use in lwipopts.h */

#include "ppp_impl.h"
#include "pppdebug.h"

#include "auth.h"
#include "chap.h"
#include "fsm.h"
#include "lcp.h"
#include "magic.h"

#include <string.h>

#if PPPOE_SUPPORT
#include "netif/ppp_oe.h"
#else
#define PPPOE_MAXMTU PPP_MAXMRU
#endif

#if 0  /* UNUSED */
/*
 * LCP-related command-line options.
 */
int lcp_echo_interval = 0;  /* Interval between LCP echo-requests */
int lcp_echo_fails = 0;     /* Tolerance to unanswered echo-requests */
bool  lax_recv = 0;         /* accept control chars in asyncmap */

static int setescape (char **);

static option_t lcp_option_list[] = {
    /* LCP options */
    /* list stripped for simplicity */
    {NULL}
};
#endif /* UNUSED */

/* options */
LinkPhase    lcp_phase[NUM_PPP];                   /* Phase of link session (RFC 1661) */
static u_int lcp_echo_interval = LCP_ECHOINTERVAL; /* Interval between LCP echo-requests */
static u_int lcp_echo_fails    = LCP_MAXECHOFAILS; /* Tolerance to unanswered echo-requests */

/* global vars */
static fsm  lcp_fsm[NUM_PPP];            /* LCP fsm structure (global)*/
lcp_options lcp_wantoptions[NUM_PPP];    /* Options that we want to request */
lcp_options lcp_gotoptions[NUM_PPP];     /* Options that peer ack'd */
lcp_options lcp_allowoptions[NUM_PPP];   /* Options we allow peer to request */
lcp_options lcp_hisoptions[NUM_PPP];     /* Options that we ack'd */
ext_accm    xmit_accm[NUM_PPP];          /* extended transmit ACCM */

static u32_t lcp_echos_pending      = 0; /* Number of outstanding echo msgs */
static u32_t lcp_echo_number        = 0; /* ID number of next echo frame */
static u32_t lcp_echo_timer_running = 0; /* TRUE if a timer is running */

/* @todo: do we really need such a large buffer? The typical 1500 bytes seem too much. */
static uint8_t nak_buffer[PPP_MRU]; /* where we construct a nak packet */

/*
 * Callbacks for fsm code.  (CI = Configuration Information)
 */
static void lcp_resetci(fsm *);                      /* Reset our CI */
static int  lcp_cilen(fsm *);                        /* Return length of our CI */
static void lcp_addci(fsm *, uint8_t *, int *);      /* Add our CI to pkt */
static int  lcp_ackci(fsm *, uint8_t *, int);        /* Peer ack'd our CI */
static int  lcp_nakci(fsm *, uint8_t *, int);        /* Peer nak'd our CI */
static int  lcp_rejci(fsm *, uint8_t *, int);        /* Peer rej'd our CI */
static int  lcp_reqci(fsm *, uint8_t *, int *, int); /* Rcv peer CI */
static void lcp_up(fsm *);                           /* We're UP */
static void lcp_down(fsm *);                         /* We're DOWN */
static void lcp_starting(fsm *);                     /* We need lower layer up */
static void lcp_finished(fsm *);                     /* We need lower layer down */
static int  lcp_extcode(fsm *, int, uint8_t, uint8_t *, int);
static void lcp_rprotrej(fsm *, uint8_t *, int);

/*
 * routines to send LCP echos to peer
 */

static void lcp_echo_lowerup(int);
static void lcp_echo_lowerdown(int);
static void LcpEchoTimeout(void *);
static void lcp_received_echo_reply(fsm *, int, uint8_t *, int);
static void LcpSendEchoRequest(fsm *);
static void LcpLinkFailure(fsm *);
static void LcpEchoCheck(fsm *);

static fsm_callbacks lcp_callbacks = {
    /* LCP callback routines */
    lcp_resetci,  /* Reset our Configuration Information */
    lcp_cilen,    /* Length of our Configuration Information */
    lcp_addci,    /* Add our Configuration Information */
    lcp_ackci,    /* ACK our Configuration Information */
    lcp_nakci,    /* NAK our Configuration Information */
    lcp_rejci,    /* Reject our Configuration Information */
    lcp_reqci,    /* Request peer's Configuration Information */
    lcp_up,       /* Called when fsm reaches LS_OPENED state */
    lcp_down,     /* Called when fsm leaves LS_OPENED state */
    lcp_starting, /* Called when we want the lower layer up */
    lcp_finished, /* Called when we want the lower layer down */
    NULL,         /* Called when Protocol-Reject received */
    NULL,         /* Retransmission is necessary */
    lcp_extcode,  /* Called to handle LCP-specific codes */
    "LCP"         /* String name of protocol */
};

/*
 * Protocol entry points.
 * Some of these are called directly.
 */

static void lcp_input(int, uint8_t *, int);
static void lcp_protrej(int);

struct protent lcp_protent = {
    PPP_LCP,
    lcp_init,
    lcp_input,
    lcp_protrej,
    lcp_lowerup,
    lcp_lowerdown,
    lcp_open,
    lcp_close,
#if PPP_ADDITIONAL_CALLBACKS
    lcp_printpkt,
    NULL,
#endif /* PPP_ADDITIONAL_CALLBACKS */
    1,
    "LCP",
#if PPP_ADDITIONAL_CALLBACKS
    NULL,
    NULL,
    NULL
#endif /* PPP_ADDITIONAL_CALLBACKS */
};

int lcp_loopbackfail = DEFLOOPBACKFAIL;

/*
 * Length of each type of configuration option (in octets)
 */
#define CILEN_VOID  2
#define CILEN_CHAR  3
#define CILEN_SHORT 4 /* CILEN_VOID + sizeof(short) */
#define CILEN_CHAP  5 /* CILEN_VOID + sizeof(short) + 1 */
#define CILEN_LONG  6 /* CILEN_VOID + sizeof(long) */
#define CILEN_LQR   8 /* CILEN_VOID + sizeof(short) + sizeof(long) */
#define CILEN_CBCP  3

#define CODENAME(x) ((x) == CONFACK ? "ACK" : (x) == CONFNAK ? "NAK" : "REJ")

#if 0  /* UNUSED */
/*
 * setescape - add chars to the set we escape on transmission.
 */
static int
setescape(argv)
char **argv;
{
    int n, ret;
    char *p, *endp;

    p = *argv;
    ret = 1;

    while (*p) {
        n = strtol(p, &endp, 16);

        if (p == endp) {
            option_error("escape parameter contains invalid hex number '%s'", p);
            return 0;
        }

        p = endp;

        if (n < 0 || n == 0x5E || n > 0xFF) {
            option_error("can't escape character 0x%x", n);
            ret = 0;
        } else
            xmit_accm[0][n >> 5] |= 1 << (n & 0x1F);

        while (*p == ',' || *p == ' ')
            ++p;
    }

    return ret;
}
#endif /* UNUSED */

/**
 * @brief 初始化指定单元的 LCP 协议实例。
 *
 * @details 绑定单元号、协议号与回调表并调用 fsm_init() 复位状态机；
 *          随后分别设置本端期望协商的选项（lcp_wantoptions）与允许
 *          对端请求的选项（lcp_allowoptions），涉及 MRU、ACCM、
 *          CHAP/PAP、魔术字、协议压缩与地址压缩等。最后按允许的
 *          ACCM 构造发送转义表 xmit_accm（并额外置位 0x7D 与 0x7E
 *          两个必须转义的字符），把链路相位置为 PHASE_INITIALIZE。
 *
 * @param[in] unit PPP 单元号，用于索引 lcp_fsm 等全局数组
 */
void lcp_init(int unit)
{
    fsm         *f  = &lcp_fsm[unit];
    lcp_options *wo = &lcp_wantoptions[unit];
    lcp_options *ao = &lcp_allowoptions[unit];

    f->unit         = unit;
    f->protocol     = PPP_LCP;
    f->callbacks    = &lcp_callbacks;

    fsm_init(f);

    wo->passive           = 0;
    wo->silent            = 0;
    wo->restart           = 0; /* Set to 1 in kernels or multi-line implementations */
    wo->neg_mru           = 1;
    wo->mru               = PPP_DEFMRU;
    wo->neg_asyncmap      = 1;
    wo->asyncmap          = 0x00000000l; /* Assume don't need to escape any ctl chars. */
    wo->neg_chap          = 0;           /* Set to 1 on server */
    wo->neg_upap          = 0;           /* Set to 1 on server */
    wo->chap_mdtype       = CHAP_DIGEST_MD5;
    wo->neg_magicnumber   = 1;
    wo->neg_pcompression  = 1;
    wo->neg_accompression = 1;
    wo->neg_lqr           = 0; /* no LQR implementation yet */
    wo->neg_cbcp          = 0;

    ao->neg_mru           = 1;
    ao->mru               = PPP_MAXMRU;
    ao->neg_asyncmap      = 1;
    ao->asyncmap          = 0x00000000l; /* Assume don't need to escape any ctl chars. */
    ao->neg_chap          = (CHAP_SUPPORT != 0);
    ao->chap_mdtype       = CHAP_DIGEST_MD5;
    ao->neg_upap          = (PAP_SUPPORT != 0);
    ao->neg_magicnumber   = 1;
    ao->neg_pcompression  = 1;
    ao->neg_accompression = 1;
    ao->neg_lqr           = 0; /* no LQR implementation yet */
    ao->neg_cbcp          = (CBCP_SUPPORT != 0);

    /*
     * Set transmit escape for the flag and escape characters plus anything
     * set for the allowable options.
     */
    memset(xmit_accm[unit], 0, sizeof(xmit_accm[0]));
    xmit_accm[unit][15] = 0x60;
    xmit_accm[unit][0]  = (uint8_t)((ao->asyncmap & 0xFF));
    xmit_accm[unit][1]  = (uint8_t)((ao->asyncmap >> 8) & 0xFF);
    xmit_accm[unit][2]  = (uint8_t)((ao->asyncmap >> 16) & 0xFF);
    xmit_accm[unit][3]  = (uint8_t)((ao->asyncmap >> 24) & 0xFF);
    LCPDEBUG(LOG_INFO, ("lcp_init: xmit_accm=%X %X %X %X\n", xmit_accm[unit][0], xmit_accm[unit][1], xmit_accm[unit][2], xmit_accm[unit][3]));

    lcp_phase[unit] = PHASE_INITIALIZE;
}

/**
 * @brief 允许 LCP 进入开启流程。
 *
 * @details 清除 fsm 标志后，按 lcp_wantoptions 中的 passive/silent
 *          设置 OPT_PASSIVE/OPT_SILENT，再调用 fsm_open() 启动链路
 *          建立，并把链路相位切换为 PHASE_ESTABLISH。
 *
 * @param[in] unit PPP 单元号
 */
void lcp_open(int unit)
{
    fsm         *f  = &lcp_fsm[unit];
    lcp_options *wo = &lcp_wantoptions[unit];

    f->flags        = 0;

    if (wo->passive) {
        f->flags |= OPT_PASSIVE;
    }

    if (wo->silent) {
        f->flags |= OPT_SILENT;
    }

    fsm_open(f);

    lcp_phase[unit] = PHASE_ESTABLISH;
}

/**
 * @brief 关闭 LCP 并触发链路终止。
 *
 * @details 若当前相位不是 PHASE_DEAD，则先置为 PHASE_TERMINATE。
 *          当状态机处于 LS_STOPPED 且配置了 passive/silent 时，直接把
 *          状态改为 LS_CLOSED 并调用 lcp_finished()，以保证被动/静默
 *          模式下尚未建立连接时程序仍能退出；其余情况交给 fsm_close()
 *          按 RFC 1661 发送 Terminate-Request。
 *
 * @param[in] unit   PPP 单元号
 * @param[in] reason 关闭原因字符串，供日志与上层通知使用
 */
void lcp_close(int unit, char *reason)
{
    fsm *f = &lcp_fsm[unit];

    if (lcp_phase[unit] != PHASE_DEAD) {
        lcp_phase[unit] = PHASE_TERMINATE;
    }

    if (f->state == LS_STOPPED && f->flags & (OPT_PASSIVE | OPT_SILENT)) {
        /*
         * This action is not strictly according to the FSM in RFC1548,
         * but it does mean that the program terminates if you do an
         * lcp_close() in passive/silent mode when a connection hasn't
         * been established.
         */
        f->state = LS_CLOSED;
        lcp_finished(f);
    } else {
        fsm_close(f, reason);
    }
}

/**
 * @brief 通知 LCP 底层链路已就绪。
 *
 * @details 安装发送转义表 xmit_accm，随后把发送侧配置为转义全部控制字符
 *          且不做地址/控制域与协议域压缩，接收侧按期望选项决定是否接受
 *          压缩；再用 xmit_accm 前 4 字节重建允许的 asyncmap，最后调用
 *          fsm_lowerup() 驱动状态机。
 *
 * @param[in] unit PPP 单元号
 */
void lcp_lowerup(int unit)
{
    lcp_options *wo = &lcp_wantoptions[unit];

    /*
     * Don't use A/C or protocol compression on transmission,
     * but accept A/C and protocol compressed packets
     * if we are going to ask for A/C and protocol compression.
     */
    ppp_set_xaccm(unit, &xmit_accm[unit]);
    ppp_send_config(unit, PPP_MRU, 0xffffffffl, 0, 0);
    ppp_recv_config(unit, PPP_MRU, 0x00000000l, wo->neg_pcompression, wo->neg_accompression);
    peer_mru[unit]                  = PPP_MRU;
    lcp_allowoptions[unit].asyncmap = (uint64_t)xmit_accm[unit][0] | ((uint64_t)xmit_accm[unit][1] << 8) | ((uint64_t)xmit_accm[unit][2] << 16) |
                                      ((uint64_t)xmit_accm[unit][3] << 24);
    LCPDEBUG(LOG_INFO, ("lcp_lowerup: asyncmap=%X %X %X %X\n", xmit_accm[unit][3], xmit_accm[unit][2], xmit_accm[unit][1], xmit_accm[unit][0]));

    fsm_lowerup(&lcp_fsm[unit]);
}

/**
 * @brief 通知 LCP 底层链路已断开。
 *
 * @details 将 lowerdown 事件转交 fsm_lowerdown() 处理。
 *
 * @param[in] unit PPP 单元号
 */
void lcp_lowerdown(int unit)
{
    fsm_lowerdown(&lcp_fsm[unit]);
}

/**
 * @brief 处理收到的 LCP 报文。
 *
 * @details 直接把报文交给 LCP 状态机 fsm_input() 解析和处理。
 *
 * @param[in] unit PPP 单元号
 * @param[in] p    报文缓冲区（含 LCP 头）
 * @param[in] len  报文长度
 */
static void lcp_input(int unit, uint8_t *p, int len)
{
    fsm *f = &lcp_fsm[unit];

    fsm_input(f, p, len);
}

/**
 * @brief 处理 LCP 专属码字（配置协商之外的报文）。
 *
 * @details 支持四类码字：
 *          - PROTREJ：转 lcp_rprotrej() 定位被拒绝的协议并通知其所有者；
 *          - ECHOREQ：仅在 LS_OPENED 状态下，用本端魔术字覆盖请求中的
 *            魔术字字段并回复 Echo-Reply；
 *          - ECHOREP：交给 lcp_received_echo_reply() 复位待应答计数；
 *          - DISCREQ：直接忽略。
 *
 * @param[in] f    LCP 状态机
 * @param[in] code 报文码字
 * @param[in] id   报文标识
 * @param[in] inp  数据区指针（Echo-Request 会被原地改写）
 * @param[in] len  数据区长度
 *
 * @return 1 表示已处理；0 表示码字未知、未处理
 */
static int lcp_extcode(fsm *f, int code, uint8_t id, uint8_t *inp, int len)
{
    uint8_t *magp;

    switch (code) {
        case PROTREJ:
            lcp_rprotrej(f, inp, len);
            break;

        case ECHOREQ:
            if (f->state != LS_OPENED) {
                break;
            }

            LCPDEBUG(LOG_INFO, ("lcp: Echo-Request, Rcvd id %d\n", id));
            magp = inp;
            PUTLONG(lcp_gotoptions[f->unit].magicnumber, magp);
            fsm_sdata(f, ECHOREP, id, inp, len);
            break;

        case ECHOREP:
            lcp_received_echo_reply(f, id, inp, len);
            break;

        case DISCREQ:
            break;

        default:
            return 0;
    }

    return 1;
}

/**
 * @brief 处理收到的 Protocol-Reject 报文。
 *
 * @details 从数据区首部读取 2 字节协议号；报文过短或 LCP 不处于
 *          LS_OPENED 状态时按 RFC 1661 静默丢弃。否则遍历
 *          ppp_protocols 表，找到协议号匹配且已启用的协议项并调用其
 *          protrej 回调；找不到则仅记录日志。
 *
 * @param[in] f   LCP 状态机
 * @param[in] inp 数据区指针，前 2 字节为被拒绝的协议号
 * @param[in] len 数据区长度
 */
static void lcp_rprotrej(fsm *f, uint8_t *inp, int len)
{
    int             i;
    struct protent *protp;
    u_short         prot;

    if (len < (int)sizeof(u_short)) {
        LCPDEBUG(LOG_INFO, ("lcp_rprotrej: Rcvd short Protocol-Reject packet!\n"));
        return;
    }

    GETSHORT(prot, inp);

    LCPDEBUG(LOG_INFO, ("lcp_rprotrej: Rcvd Protocol-Reject packet for %x!\n", prot));

    /*
     * Protocol-Reject packets received in any state other than the LCP
     * LS_OPENED state SHOULD be silently discarded.
     */
    if (f->state != LS_OPENED) {
        LCPDEBUG(LOG_INFO, ("Protocol-Reject discarded: LCP in state %d\n", f->state));
        return;
    }

    /*
     * Upcall the proper Protocol-Reject routine.
     */
    for (i = 0; (protp = ppp_protocols[i]) != NULL; ++i) {
        if (protp->protocol == prot && protp->enabled_flag) {
            (*protp->protrej)(f->unit);
            return;
        }
    }

    LCPDEBUG(LOG_WARNING, ("Protocol-Reject for unsupported protocol 0x%x\n", prot));
}

/**
 * @brief 收到针对 LCP 自身的 Protocol-Reject 时的回调。
 *
 * @details LCP 不能被拒绝，记录告警后交由 fsm_protreject() 按状态机
 *          规则处理（通常导致链路关闭）。
 *
 * @param[in] unit PPP 单元号
 */
static void lcp_protrej(int unit)
{
    LWIP_UNUSED_ARG(unit);
    /*
     * Can't reject LCP!
     */
    LCPDEBUG(LOG_WARNING, ("lcp_protrej: Received Protocol-Reject for LCP!\n"));
    fsm_protreject(&lcp_fsm[unit]);
}

/**
 * @brief 为某个协议发送 Protocol-Reject 报文。
 *
 * @details 回送被拒绝报文的协议号与信息字段，报文 ID 取自 LCP 状态机
 *          的自增计数器。仅在 LCP 处于 LS_OPENED 时才会走到这里。
 *
 * @param[in] unit PPP 单元号
 * @param[in] p    被拒绝报文的协议号及信息字段
 * @param[in] len  上述数据长度
 */
void lcp_sprotrej(int unit, uint8_t *p, int len)
{
    /*
     * Send back the protocol and the information field of the
     * rejected packet.  We only get here if LCP is in the LS_OPENED state.
     */

    fsm_sdata(&lcp_fsm[unit], PROTREJ, ++lcp_fsm[unit].id, p, len);
}

/**
 * @brief 复位本端待协商的配置信息（CI）。
 *
 * @details 生成新的魔术字并清零回环计数，用 lcp_wantoptions 覆盖
 *          lcp_gotoptions，把对端 MRU 复位为 PPP_MRU，并复位认证模块。
 *
 * @param[in] f LCP 状态机
 */
static void lcp_resetci(fsm *f)
{
    lcp_wantoptions[f->unit].magicnumber = magic();
    lcp_wantoptions[f->unit].numloops    = 0;
    lcp_gotoptions[f->unit]              = lcp_wantoptions[f->unit];
    peer_mru[f->unit]                    = PPP_MRU;
    auth_reset(f->unit);
}

/**
 * @brief 计算本端 Configure-Request 中配置项的总长度。
 *
 * @details 仅当选项被协商且取值非默认（MRU 不等于 PPP_DEFMRU、ACCM
 *          不等于 0xFFFFFFFF）时才计入；CHAP 与 PAP 只选其一（优先
 *          CHAP），与 lcp_addci() 的填充顺序保持一致。
 *
 * @param[in] f LCP 状态机
 *
 * @return 配置项总字节数
 */
static int lcp_cilen(fsm *f)
{
    lcp_options *go = &lcp_gotoptions[f->unit];

#define LENCIVOID(neg)  ((neg) ? CILEN_VOID : 0)
#define LENCICHAP(neg)  ((neg) ? CILEN_CHAP : 0)
#define LENCISHORT(neg) ((neg) ? CILEN_SHORT : 0)
#define LENCILONG(neg)  ((neg) ? CILEN_LONG : 0)
#define LENCILQR(neg)   ((neg) ? CILEN_LQR : 0)
#define LENCICBCP(neg)  ((neg) ? CILEN_CBCP : 0)
    /*
     * NB: we only ask for one of CHAP and UPAP, even if we will
     * accept either.
     */
    return (
        LENCISHORT(go->neg_mru && go->mru != PPP_DEFMRU) + LENCILONG(go->neg_asyncmap && go->asyncmap != 0xFFFFFFFFl) + LENCICHAP(go->neg_chap) +
        LENCISHORT(!go->neg_chap && go->neg_upap) + LENCILQR(go->neg_lqr) + LENCICBCP(go->neg_cbcp) + LENCILONG(go->neg_magicnumber) +
        LENCIVOID(go->neg_pcompression) + LENCIVOID(go->neg_accompression));
}

/**
 * @brief 把本端配置项按协商顺序写入报文缓冲区。
 *
 * @details 依次写入 MRU、ACCM、认证类型（CHAP 优先，其次 PAP）、链路
 *          质量报告、回调、魔术字、协议压缩与地址压缩，每一步通过
 *          ADDC* 宏按需写入并推进 ucp。写完后用实际写入长度与 *lenp
 *          比对，不一致时仅打印调试信息，不修改 *lenp。
 *
 * @param[in]  f    LCP 状态机
 * @param[out] ucp  输出缓冲区，用于写入配置项
 * @param[in]  lenp 预期配置项长度，仅用于一致性检查
 */
static void lcp_addci(fsm *f, uint8_t *ucp, int *lenp)
{
    lcp_options *go        = &lcp_gotoptions[f->unit];
    uint8_t     *start_ucp = ucp;

#define ADDCIVOID(opt, neg)                                                                                                                          \
    if (neg) {                                                                                                                                       \
        LCPDEBUG(LOG_INFO, ("lcp_addci: opt=%d\n", opt));                                                                                            \
        PUTCHAR(opt, ucp);                                                                                                                           \
        PUTCHAR(CILEN_VOID, ucp);                                                                                                                    \
    }
#define ADDCISHORT(opt, neg, val)                                                                                                                    \
    if (neg) {                                                                                                                                       \
        LCPDEBUG(LOG_INFO, ("lcp_addci: INT opt=%d %X\n", opt, val));                                                                                \
        PUTCHAR(opt, ucp);                                                                                                                           \
        PUTCHAR(CILEN_SHORT, ucp);                                                                                                                   \
        PUTSHORT(val, ucp);                                                                                                                          \
    }
#define ADDCICHAP(opt, neg, val, digest)                                                                                                             \
    if (neg) {                                                                                                                                       \
        LCPDEBUG(LOG_INFO, ("lcp_addci: CHAP opt=%d %X\n", opt, val));                                                                               \
        PUTCHAR(opt, ucp);                                                                                                                           \
        PUTCHAR(CILEN_CHAP, ucp);                                                                                                                    \
        PUTSHORT(val, ucp);                                                                                                                          \
        PUTCHAR(digest, ucp);                                                                                                                        \
    }
#define ADDCILONG(opt, neg, val)                                                                                                                     \
    if (neg) {                                                                                                                                       \
        LCPDEBUG(LOG_INFO, ("lcp_addci: L opt=%d %lX\n", opt, val));                                                                                 \
        PUTCHAR(opt, ucp);                                                                                                                           \
        PUTCHAR(CILEN_LONG, ucp);                                                                                                                    \
        PUTLONG(val, ucp);                                                                                                                           \
    }
#define ADDCILQR(opt, neg, val)                                                                                                                      \
    if (neg) {                                                                                                                                       \
        LCPDEBUG(LOG_INFO, ("lcp_addci: LQR opt=%d %lX\n", opt, val));                                                                               \
        PUTCHAR(opt, ucp);                                                                                                                           \
        PUTCHAR(CILEN_LQR, ucp);                                                                                                                     \
        PUTSHORT(PPP_LQR, ucp);                                                                                                                      \
        PUTLONG(val, ucp);                                                                                                                           \
    }
#define ADDCICHAR(opt, neg, val)                                                                                                                     \
    if (neg) {                                                                                                                                       \
        LCPDEBUG(LOG_INFO, ("lcp_addci: CHAR opt=%d %X '%z'\n", opt, val, val));                                                                     \
        PUTCHAR(opt, ucp);                                                                                                                           \
        PUTCHAR(CILEN_CHAR, ucp);                                                                                                                    \
        PUTCHAR(val, ucp);                                                                                                                           \
    }

    ADDCISHORT(CI_MRU, go->neg_mru && go->mru != PPP_DEFMRU, go->mru);
    ADDCILONG(CI_ASYNCMAP, go->neg_asyncmap && go->asyncmap != 0xFFFFFFFFl, go->asyncmap);
    ADDCICHAP(CI_AUTHTYPE, go->neg_chap, PPP_CHAP, go->chap_mdtype);
    ADDCISHORT(CI_AUTHTYPE, !go->neg_chap && go->neg_upap, PPP_PAP);
    ADDCILQR(CI_QUALITY, go->neg_lqr, go->lqr_period);
    ADDCICHAR(CI_CALLBACK, go->neg_cbcp, CBCP_OPT);
    ADDCILONG(CI_MAGICNUMBER, go->neg_magicnumber, go->magicnumber);
    ADDCIVOID(CI_PCOMPRESSION, go->neg_pcompression);
    ADDCIVOID(CI_ACCOMPRESSION, go->neg_accompression);

    if (ucp - start_ucp != *lenp) {
        /* this should never happen, because peer_mtu should be 1500 */
        LCPDEBUG(LOG_ERR, ("Bug in lcp_addci: wrong length\n"));
    }
}

/**
 * @brief 校验对端 Configure-Ack 是否与本端发出的配置项一致。
 *
 * @details 按发送顺序逐项比对类型、长度与取值；任何偏差、长度不足或
 *          报文末尾残留多余配置项都判为非法。校验失败时不修改任何
 *          全局选项状态。
 *
 * @param[in] f   LCP 状态机
 * @param[in] p   Configure-Ack 数据区
 * @param[in] len 数据区长度
 *
 * @return 1 表示 Ack 合法；0 表示 Ack 非法
 */
static int lcp_ackci(fsm *f, uint8_t *p, int len)
{
    lcp_options *go = &lcp_gotoptions[f->unit];
    uint8_t      cilen, citype, cichar;
    u_short      cishort;
    u32_t        cilong;

    /*
     * CIs must be in exactly the same order that we sent.
     * Check packet length and CI length at each step.
     * If we find any deviations, then this packet is bad.
     */
#define ACKCIVOID(opt, neg)                                                                                                                          \
    if (neg) {                                                                                                                                       \
        if ((len -= CILEN_VOID) < 0)                                                                                                                 \
            goto bad;                                                                                                                                \
        GETCHAR(citype, p);                                                                                                                          \
        GETCHAR(cilen, p);                                                                                                                           \
        if (cilen != CILEN_VOID || citype != opt)                                                                                                    \
            goto bad;                                                                                                                                \
    }
#define ACKCISHORT(opt, neg, val)                                                                                                                    \
    if (neg) {                                                                                                                                       \
        if ((len -= CILEN_SHORT) < 0)                                                                                                                \
            goto bad;                                                                                                                                \
        GETCHAR(citype, p);                                                                                                                          \
        GETCHAR(cilen, p);                                                                                                                           \
        if (cilen != CILEN_SHORT || citype != opt)                                                                                                   \
            goto bad;                                                                                                                                \
        GETSHORT(cishort, p);                                                                                                                        \
        if (cishort != val)                                                                                                                          \
            goto bad;                                                                                                                                \
    }
#define ACKCICHAR(opt, neg, val)                                                                                                                     \
    if (neg) {                                                                                                                                       \
        if ((len -= CILEN_CHAR) < 0)                                                                                                                 \
            goto bad;                                                                                                                                \
        GETCHAR(citype, p);                                                                                                                          \
        GETCHAR(cilen, p);                                                                                                                           \
        if (cilen != CILEN_CHAR || citype != opt)                                                                                                    \
            goto bad;                                                                                                                                \
        GETCHAR(cichar, p);                                                                                                                          \
        if (cichar != val)                                                                                                                           \
            goto bad;                                                                                                                                \
    }
#define ACKCICHAP(opt, neg, val, digest)                                                                                                             \
    if (neg) {                                                                                                                                       \
        if ((len -= CILEN_CHAP) < 0)                                                                                                                 \
            goto bad;                                                                                                                                \
        GETCHAR(citype, p);                                                                                                                          \
        GETCHAR(cilen, p);                                                                                                                           \
        if (cilen != CILEN_CHAP || citype != opt)                                                                                                    \
            goto bad;                                                                                                                                \
        GETSHORT(cishort, p);                                                                                                                        \
        if (cishort != val)                                                                                                                          \
            goto bad;                                                                                                                                \
        GETCHAR(cichar, p);                                                                                                                          \
        if (cichar != digest)                                                                                                                        \
            goto bad;                                                                                                                                \
    }
#define ACKCILONG(opt, neg, val)                                                                                                                     \
    if (neg) {                                                                                                                                       \
        if ((len -= CILEN_LONG) < 0)                                                                                                                 \
            goto bad;                                                                                                                                \
        GETCHAR(citype, p);                                                                                                                          \
        GETCHAR(cilen, p);                                                                                                                           \
        if (cilen != CILEN_LONG || citype != opt)                                                                                                    \
            goto bad;                                                                                                                                \
        GETLONG(cilong, p);                                                                                                                          \
        if (cilong != val)                                                                                                                           \
            goto bad;                                                                                                                                \
    }
#define ACKCILQR(opt, neg, val)                                                                                                                      \
    if (neg) {                                                                                                                                       \
        if ((len -= CILEN_LQR) < 0)                                                                                                                  \
            goto bad;                                                                                                                                \
        GETCHAR(citype, p);                                                                                                                          \
        GETCHAR(cilen, p);                                                                                                                           \
        if (cilen != CILEN_LQR || citype != opt)                                                                                                     \
            goto bad;                                                                                                                                \
        GETSHORT(cishort, p);                                                                                                                        \
        if (cishort != PPP_LQR)                                                                                                                      \
            goto bad;                                                                                                                                \
        GETLONG(cilong, p);                                                                                                                          \
        if (cilong != val)                                                                                                                           \
            goto bad;                                                                                                                                \
    }

    ACKCISHORT(CI_MRU, go->neg_mru && go->mru != PPP_DEFMRU, go->mru);
    ACKCILONG(CI_ASYNCMAP, go->neg_asyncmap && go->asyncmap != 0xFFFFFFFFl, go->asyncmap);
    ACKCICHAP(CI_AUTHTYPE, go->neg_chap, PPP_CHAP, go->chap_mdtype);
    ACKCISHORT(CI_AUTHTYPE, !go->neg_chap && go->neg_upap, PPP_PAP);
    ACKCILQR(CI_QUALITY, go->neg_lqr, go->lqr_period);
    ACKCICHAR(CI_CALLBACK, go->neg_cbcp, CBCP_OPT);
    ACKCILONG(CI_MAGICNUMBER, go->neg_magicnumber, go->magicnumber);
    ACKCIVOID(CI_PCOMPRESSION, go->neg_pcompression);
    ACKCIVOID(CI_ACCOMPRESSION, go->neg_accompression);

    /*
     * If there are any remaining CIs, then this packet is bad.
     */
    if (len != 0) {
        goto bad;
    }

    LCPDEBUG(LOG_INFO, ("lcp_acki: Ack\n"));
    return (1);
bad:
    LCPDEBUG(LOG_WARNING, ("lcp_acki: received bad Ack!\n"));
    return (0);
}

/**
 * @brief 处理对端 Configure-Nak，并调整下一次要请求的配置。
 *
 * @details 先把当前 gotoptions 复制到临时变量 try，再按发送顺序解析被
 *          Nak 的配置项：MRU 采纳对端更小的建议值；ACCM 与对端建议值
 *          取并集；认证类型或 CHAP 摘要算法不可接受时放弃对应选项；
 *          LQR 周期采纳对端值；魔术字被 Nak 视为线路回环，重新生成
 *          魔术字并累加回环次数，次数达到 lcp_loopbackfail 时关闭链路。
 *          解析中任何格式异常都判为非法报文且不修改状态；仅当 LCP 未
 *          处于 LS_OPENED 时才把 try 写回 gotoptions。
 *
 * @param[in] f   LCP 状态机
 * @param[in] p   Configure-Nak 数据区
 * @param[in] len 数据区长度
 *
 * @return 1 表示 Nak 合法；0 表示 Nak 非法
 */
static int lcp_nakci(fsm *f, uint8_t *p, int len)
{
    lcp_options *go = &lcp_gotoptions[f->unit];
    lcp_options *wo = &lcp_wantoptions[f->unit];
    uint8_t      citype, cichar, *next;
    u_short      cishort;
    u32_t        cilong;
    lcp_options  no; /* options we've seen Naks for */

    lcp_options try; /* options to request next time */

    int looped_back = 0;
    int cilen;

    BZERO(&no, sizeof(no));

    try = *go;

    /*
     * Any Nak'd CIs must be in exactly the same order that we sent.
     * Check packet length and CI length at each step.
     * If we find any deviations, then this packet is bad.
     */
#define NAKCIVOID(opt, neg, code)                                                                                                                    \
    if (go->neg && len >= CILEN_VOID && p[1] == CILEN_VOID && p[0] == opt) {                                                                         \
        len -= CILEN_VOID;                                                                                                                           \
        INCPTR(CILEN_VOID, p);                                                                                                                       \
        no.neg = 1;                                                                                                                                  \
        code                                                                                                                                         \
    }
#define NAKCICHAP(opt, neg, code)                                                                                                                    \
    if (go->neg && len >= CILEN_CHAP && p[1] == CILEN_CHAP && p[0] == opt) {                                                                         \
        len -= CILEN_CHAP;                                                                                                                           \
        INCPTR(2, p);                                                                                                                                \
        GETSHORT(cishort, p);                                                                                                                        \
        GETCHAR(cichar, p);                                                                                                                          \
        no.neg = 1;                                                                                                                                  \
        code                                                                                                                                         \
    }
#define NAKCICHAR(opt, neg, code)                                                                                                                    \
    if (go->neg && len >= CILEN_CHAR && p[1] == CILEN_CHAR && p[0] == opt) {                                                                         \
        len -= CILEN_CHAR;                                                                                                                           \
        INCPTR(2, p);                                                                                                                                \
        GETCHAR(cichar, p);                                                                                                                          \
        no.neg = 1;                                                                                                                                  \
        code                                                                                                                                         \
    }
#define NAKCISHORT(opt, neg, code)                                                                                                                   \
    if (go->neg && len >= CILEN_SHORT && p[1] == CILEN_SHORT && p[0] == opt) {                                                                       \
        len -= CILEN_SHORT;                                                                                                                          \
        INCPTR(2, p);                                                                                                                                \
        GETSHORT(cishort, p);                                                                                                                        \
        no.neg = 1;                                                                                                                                  \
        code                                                                                                                                         \
    }
#define NAKCILONG(opt, neg, code)                                                                                                                    \
    if (go->neg && len >= CILEN_LONG && p[1] == CILEN_LONG && p[0] == opt) {                                                                         \
        len -= CILEN_LONG;                                                                                                                           \
        INCPTR(2, p);                                                                                                                                \
        GETLONG(cilong, p);                                                                                                                          \
        no.neg = 1;                                                                                                                                  \
        code                                                                                                                                         \
    }
#define NAKCILQR(opt, neg, code)                                                                                                                     \
    if (go->neg && len >= CILEN_LQR && p[1] == CILEN_LQR && p[0] == opt) {                                                                           \
        len -= CILEN_LQR;                                                                                                                            \
        INCPTR(2, p);                                                                                                                                \
        GETSHORT(cishort, p);                                                                                                                        \
        GETLONG(cilong, p);                                                                                                                          \
        no.neg = 1;                                                                                                                                  \
        code                                                                                                                                         \
    }

    /*
     * We don't care if they want to send us smaller packets than
     * we want.  Therefore, accept any MRU less than what we asked for,
     * but then ignore the new value when setting the MRU in the kernel.
     * If they send us a bigger MRU than what we asked, accept it, up to
     * the limit of the default MRU we'd get if we didn't negotiate.
     */
    if (go->neg_mru && go->mru != PPP_DEFMRU) {

        NAKCISHORT(CI_MRU, neg_mru, if (cishort <= wo->mru || cishort < PPP_DEFMRU) { try.mru = cishort; });
    }

    /*
     * Add any characters they want to our (receive-side) asyncmap.
     */
    if (go->neg_asyncmap && go->asyncmap != 0xFFFFFFFFl) {
        NAKCILONG(CI_ASYNCMAP, neg_asyncmap, try.asyncmap = go->asyncmap | cilong;);
    }

    /*
     * If they've nak'd our authentication-protocol, check whether
     * they are proposing a different protocol, or a different
     * hash algorithm for CHAP.
     */
    if ((go->neg_chap || go->neg_upap) && len >= CILEN_SHORT && p[0] == CI_AUTHTYPE && p[1] >= CILEN_SHORT && p[1] <= len) {
        cilen = p[1];
        len -= cilen;
        no.neg_chap = go->neg_chap;
        no.neg_upap = go->neg_upap;
        INCPTR(2, p);
        GETSHORT(cishort, p);

        if (cishort == PPP_PAP && cilen == CILEN_SHORT) {
            /*
             * If we were asking for CHAP, they obviously don't want to do it.
             * If we weren't asking for CHAP, then we were asking for PAP,
             * in which case this Nak is bad.
             */
            if (!go->neg_chap) {
                goto bad;
            }

            try.neg_chap = 0;

        } else if (cishort == PPP_CHAP && cilen == CILEN_CHAP) {
            GETCHAR(cichar, p);

            if (go->neg_chap) {
                /*
                 * We were asking for CHAP/MD5; they must want a different
                 * algorithm.  If they can't do MD5, we'll have to stop
                 * asking for CHAP.
                 */
                if (cichar != go->chap_mdtype) {
                    try.neg_chap = 0;
                }
            } else {
                /*
                 * Stop asking for PAP if we were asking for it.
                 */
                try.neg_upap = 0;
            }

        } else {
            /*
             * We don't recognize what they're suggesting.
             * Stop asking for what we were asking for.
             */
            if (go->neg_chap) {
                try.neg_chap = 0;
            } else {
                try.neg_upap = 0;
            }

            p += cilen - CILEN_SHORT;
        }
    }

    /*
     * If they can't cope with our link quality protocol, we'll have
     * to stop asking for LQR.  We haven't got any other protocol.
     * If they Nak the reporting period, take their value XXX ?
     */

    NAKCILQR(CI_QUALITY, neg_lqr, if (cishort != PPP_LQR) { try.neg_lqr = 0; } else { try.lqr_period = cilong; });

    /*
     * Only implementing CBCP...not the rest of the callback options
     */
    NAKCICHAR(CI_CALLBACK, neg_cbcp, try.neg_cbcp = 0;);

    /*
     * Check for a looped-back line.
     */
    NAKCILONG(CI_MAGICNUMBER, neg_magicnumber, try.magicnumber = magic(); looped_back = 1;);

    /*
     * Peer shouldn't send Nak for protocol compression or
     * address/control compression requests; they should send
     * a Reject instead.  If they send a Nak, treat it as a Reject.
     */
    NAKCIVOID(CI_PCOMPRESSION, neg_pcompression, try.neg_pcompression = 0;);
    NAKCIVOID(CI_ACCOMPRESSION, neg_accompression, try.neg_accompression = 0;);

    /*
     * There may be remaining CIs, if the peer is requesting negotiation
     * on an option that we didn't include in our request packet.
     * If we see an option that we requested, or one we've already seen
     * in this packet, then this packet is bad.
     * If we wanted to respond by starting to negotiate on the requested
     * option(s), we could, but we don't, because except for the
     * authentication type and quality protocol, if we are not negotiating
     * an option, it is because we were told not to.
     * For the authentication type, the Nak from the peer means
     * `let me authenticate myself with you' which is a bit pointless.
     * For the quality protocol, the Nak means `ask me to send you quality
     * reports', but if we didn't ask for them, we don't want them.
     * An option we don't recognize represents the peer asking to
     * negotiate some option we don't support, so ignore it.
     */
    while (len > CILEN_VOID) {
        GETCHAR(citype, p);
        GETCHAR(cilen, p);

        if (cilen < CILEN_VOID || (len -= cilen) < 0) {
            goto bad;
        }

        next = p + cilen - 2;

        switch (citype) {
            case CI_MRU:
                if ((go->neg_mru && go->mru != PPP_DEFMRU) || no.neg_mru || cilen != CILEN_SHORT) {
                    goto bad;
                }

                GETSHORT(cishort, p);

                if (cishort < PPP_DEFMRU) {
                    try.mru = cishort;
                }

                break;

            case CI_ASYNCMAP:
                if ((go->neg_asyncmap && go->asyncmap != 0xFFFFFFFFl) || no.neg_asyncmap || cilen != CILEN_LONG) {
                    goto bad;
                }

                break;

            case CI_AUTHTYPE:
                if (go->neg_chap || no.neg_chap || go->neg_upap || no.neg_upap) {
                    goto bad;
                }

                break;

            case CI_MAGICNUMBER:
                if (go->neg_magicnumber || no.neg_magicnumber || cilen != CILEN_LONG) {
                    goto bad;
                }

                break;

            case CI_PCOMPRESSION:
                if (go->neg_pcompression || no.neg_pcompression || cilen != CILEN_VOID) {
                    goto bad;
                }

                break;

            case CI_ACCOMPRESSION:
                if (go->neg_accompression || no.neg_accompression || cilen != CILEN_VOID) {
                    goto bad;
                }

                break;

            case CI_QUALITY:
                if (go->neg_lqr || no.neg_lqr || cilen != CILEN_LQR) {
                    goto bad;
                }

                break;
            default:
                break;
        }

        p = next;
    }

    /* If there is still anything left, this packet is bad. */
    if (len != 0) {
        goto bad;
    }

    /*
     * OK, the Nak is good.  Now we can update state.
     */
    if (f->state != LS_OPENED) {
        if (looped_back) {
            if (++try.numloops >= lcp_loopbackfail) {
                LCPDEBUG(LOG_NOTICE, ("Serial line is looped back.\n"));
                lcp_close(f->unit, "Loopback detected");
            }
        } else {
            try.numloops = 0;
        }

        *go = try;
    }

    return 1;

bad:
    LCPDEBUG(LOG_WARNING, ("lcp_nakci: received bad Nak!\n"));
    return 0;
}

/**
 * @brief 处理对端 Configure-Reject，关闭被拒绝的配置项。
 *
 * @details 按发送顺序匹配被拒绝的配置项，校验类型、长度与取值是否与
 *          本端发出的一致，一致则把 try 中对应选项的协商标志清零
 *          （CHAP 被拒绝时同时清掉 PAP）。格式异常或报文末尾残留配置项
 *          判为非法。仅当 LCP 未处于 LS_OPENED 时才写回 gotoptions。
 *
 * @param[in] f   LCP 状态机
 * @param[in] p   Configure-Reject 数据区
 * @param[in] len 数据区长度
 *
 * @return 1 表示 Reject 合法；0 表示 Reject 非法
 */
static int lcp_rejci(fsm *f, uint8_t *p, int len)
{
    lcp_options *go = &lcp_gotoptions[f->unit];
    uint8_t      cichar;
    u_short      cishort;
    u32_t        cilong;

    lcp_options try; /* options to request next time */

    try = *go;

    /*
     * Any Rejected CIs must be in exactly the same order that we sent.
     * Check packet length and CI length at each step.
     * If we find any deviations, then this packet is bad.
     */
#define REJCIVOID(opt, neg)                                                                                                                          \
    if (go->neg && len >= CILEN_VOID && p[1] == CILEN_VOID && p[0] == opt) {                                                                         \
        len -= CILEN_VOID;                                                                                                                           \
        INCPTR(CILEN_VOID, p);                                                                                                                       \
        try.neg = 0;                                                                                                                                 \
        LCPDEBUG(LOG_INFO, ("lcp_rejci: void opt %d rejected\n", opt));                                                                              \
    }
#define REJCISHORT(opt, neg, val)                                                                                                                    \
    if (go->neg && len >= CILEN_SHORT && p[1] == CILEN_SHORT && p[0] == opt) {                                                                       \
        len -= CILEN_SHORT;                                                                                                                          \
        INCPTR(2, p);                                                                                                                                \
        GETSHORT(cishort, p);                                                                                                                        \
        /* Check rejected value. */                                                                                                                  \
        if (cishort != val) {                                                                                                                        \
            goto bad;                                                                                                                                \
        }                                                                                                                                            \
        try.neg = 0;                                                                                                                                 \
        LCPDEBUG(LOG_INFO, ("lcp_rejci: short opt %d rejected\n", opt));                                                                             \
    }
#define REJCICHAP(opt, neg, val, digest)                                                                                                             \
    if (go->neg && len >= CILEN_CHAP && p[1] == CILEN_CHAP && p[0] == opt) {                                                                         \
        len -= CILEN_CHAP;                                                                                                                           \
        INCPTR(2, p);                                                                                                                                \
        GETSHORT(cishort, p);                                                                                                                        \
        GETCHAR(cichar, p);                                                                                                                          \
        /* Check rejected value. */                                                                                                                  \
        if (cishort != val || cichar != digest) {                                                                                                    \
            goto bad;                                                                                                                                \
        }                                                                                                                                            \
        try.neg      = 0;                                                                                                                            \
        try.neg_upap = 0;                                                                                                                            \
        LCPDEBUG(LOG_INFO, ("lcp_rejci: chap opt %d rejected\n", opt));                                                                              \
    }
#define REJCILONG(opt, neg, val)                                                                                                                     \
    if (go->neg && len >= CILEN_LONG && p[1] == CILEN_LONG && p[0] == opt) {                                                                         \
        len -= CILEN_LONG;                                                                                                                           \
        INCPTR(2, p);                                                                                                                                \
        GETLONG(cilong, p);                                                                                                                          \
        /* Check rejected value. */                                                                                                                  \
        if (cilong != val) {                                                                                                                         \
            goto bad;                                                                                                                                \
        }                                                                                                                                            \
        try.neg = 0;                                                                                                                                 \
        LCPDEBUG(LOG_INFO, ("lcp_rejci: long opt %d rejected\n", opt));                                                                              \
    }
#define REJCILQR(opt, neg, val)                                                                                                                      \
    if (go->neg && len >= CILEN_LQR && p[1] == CILEN_LQR && p[0] == opt) {                                                                           \
        len -= CILEN_LQR;                                                                                                                            \
        INCPTR(2, p);                                                                                                                                \
        GETSHORT(cishort, p);                                                                                                                        \
        GETLONG(cilong, p);                                                                                                                          \
        /* Check rejected value. */                                                                                                                  \
        if (cishort != PPP_LQR || cilong != val) {                                                                                                   \
            goto bad;                                                                                                                                \
        }                                                                                                                                            \
        try.neg = 0;                                                                                                                                 \
        LCPDEBUG(LOG_INFO, ("lcp_rejci: LQR opt %d rejected\n", opt));                                                                               \
    }
#define REJCICBCP(opt, neg, val)                                                                                                                     \
    if (go->neg && len >= CILEN_CBCP && p[1] == CILEN_CBCP && p[0] == opt) {                                                                         \
        len -= CILEN_CBCP;                                                                                                                           \
        INCPTR(2, p);                                                                                                                                \
        GETCHAR(cichar, p);                                                                                                                          \
        /* Check rejected value. */                                                                                                                  \
        if (cichar != val) {                                                                                                                         \
            goto bad;                                                                                                                                \
        }                                                                                                                                            \
        try.neg = 0;                                                                                                                                 \
        LCPDEBUG(LOG_INFO, ("lcp_rejci: Callback opt %d rejected\n", opt));                                                                          \
    }

    REJCISHORT(CI_MRU, neg_mru, go->mru);
    REJCILONG(CI_ASYNCMAP, neg_asyncmap, go->asyncmap);
    REJCICHAP(CI_AUTHTYPE, neg_chap, PPP_CHAP, go->chap_mdtype);

    if (!go->neg_chap) {
        REJCISHORT(CI_AUTHTYPE, neg_upap, PPP_PAP);
    }

    REJCILQR(CI_QUALITY, neg_lqr, go->lqr_period);
    REJCICBCP(CI_CALLBACK, neg_cbcp, CBCP_OPT);
    REJCILONG(CI_MAGICNUMBER, neg_magicnumber, go->magicnumber);
    REJCIVOID(CI_PCOMPRESSION, neg_pcompression);
    REJCIVOID(CI_ACCOMPRESSION, neg_accompression);

    /*
     * If there are any remaining CIs, then this packet is bad.
     */
    if (len != 0) {
        goto bad;
    }

    /*
     * Now we can update state.
     */
    if (f->state != LS_OPENED) {

        *go = try;
    }

    return 1;

bad:
    LCPDEBUG(LOG_WARNING, ("lcp_rejci: received bad Reject!\n"));
    return 0;
}

/**
 * @brief 逐项检查对端 Configure-Request 并生成应答码。
 *
 * @details 先清空 lcp_hisoptions，再遍历报文中的每个配置项，按
 *          lcp_allowoptions 判断是否允许及长度是否合法：
 *          - MRU 小于 PPP_MINMRU 时回 Nak 并建议 PPP_MINMRU；
 *          - ACCM 缺少本端要求必须转义的位时回 Nak 并给出并集；
 *          - 认证类型只接受 PAP/CHAP 之一，摘要算法不可接受时回 Nak
 *            建议本端支持的算法，其他协议回 Nak 建议可用协议；
 *          - 魔术字与本端相同视为回环，回 Nak 一个新魔术字；
 *          - 其余不支持的配置项一律 Reject。
 *          应答时把被 Nak 的配置项写入全局 nak_buffer，把被 Reject 的
 *          配置项就地前移压缩到 inp 首部，最后按 rc 回填 *lenp；
 *          reject_if_disagree 非 0 时不再回 Nak 而是直接 Reject（魔术字
 *          除外），用于对端反复纠错时尽快收敛。
 *
 * @param[in]     f                  LCP 状态机
 * @param[in,out] inp                对端配置项缓冲区；返回时按 rc 改写为
 *                                   被 Reject 的配置项或被 Nak 的建议项
 * @param[in,out] lenp               输入为配置项总长度，输出为应答数据长度
 * @param[in]     reject_if_disagree 非 0 表示对不一致项直接 Reject
 *
 * @return CONFACK、CONFNAK 或 CONFREJ
 *
 * @note CI_QUALITY 分支在检查 cilen 之前就读取了 short+long 共 6 字节，
 *       若对端把该配置项声明为 2~5 字节，会越界读取报文之外的内存；
 *       属代码现状，本批仅登记不改。
 */
static int lcp_reqci(
    fsm *f, uint8_t *inp, /* Requested CIs */
    int *lenp,            /* Length of requested CIs */
    int  reject_if_disagree)
{
    lcp_options *go = &lcp_gotoptions[f->unit];
    lcp_options *ho = &lcp_hisoptions[f->unit];
    lcp_options *ao = &lcp_allowoptions[f->unit];
    uint8_t     *cip, *next;    /* Pointer to current and next CIs */
    int          cilen, citype; /* Parsed len, type */
    uint8_t      cichar;        /* Parsed char value */
    u_short      cishort;       /* Parsed short value */
    u32_t        cilong;        /* Parse long value */
    int          rc = CONFACK;  /* Final packet return code */
    int          orc;           /* Individual option return code */
    uint8_t     *p;             /* Pointer to next char to parse */
    uint8_t     *rejp;          /* Pointer to next char in reject frame */
    uint8_t     *nakp;          /* Pointer to next char in Nak frame */
    int          l = *lenp;     /* Length left */
#if TRACELCP > 0
    char   traceBuf[80];
    size_t traceNdx = 0;
#endif

    /*
     * Reset all his options.
     */
    BZERO(ho, sizeof(*ho));

    /*
     * Process all his options.
     */
    next = inp;
    nakp = nak_buffer;
    rejp = inp;

    while (l) {
        orc = CONFACK;        /* Assume success */
        cip = p = next;       /* Remember begining of CI */

        if (l < 2 ||          /* Not enough data for CI header or */
            p[1] < 2 ||       /*  CI length too small or */
            p[1] > l) {       /*  CI length too big? */
            LCPDEBUG(LOG_WARNING, ("lcp_reqci: bad CI length!\n"));
            orc    = CONFREJ; /* Reject bad CI */
            cilen  = l;       /* Reject till end of packet */
            l      = 0;       /* Don't loop again */
            citype = 0;
            goto endswitch;
        }

        GETCHAR(citype, p);                        /* Parse CI type */
        GETCHAR(cilen, p);                         /* Parse CI length */
        l -= cilen;                                /* Adjust remaining length */
        next += cilen;                             /* Step to next CI */

        switch (citype) {                          /* Check CI type */
            case CI_MRU:
                if (!ao->neg_mru) {                /* Allow option? */
                    LCPDEBUG(LOG_INFO, ("lcp_reqci: Reject MRU - not allowed\n"));
                    orc = CONFREJ;                 /* Reject CI */
                    break;
                } else if (cilen != CILEN_SHORT) { /* Check CI length */
                    LCPDEBUG(LOG_INFO, ("lcp_reqci: Reject MRU - bad length\n"));
                    orc = CONFREJ;                 /* Reject CI */
                    break;
                }

                GETSHORT(cishort, p); /* Parse MRU */

                /*
                 * He must be able to receive at least our minimum.
                 * No need to check a maximum.  If he sends a large number,
                 * we'll just ignore it.
                 */
                if (cishort < PPP_MINMRU) {
                    LCPDEBUG(LOG_INFO, ("lcp_reqci: Nak - MRU too small\n"));
                    orc = CONFNAK;              /* Nak CI */
                    PUTCHAR(CI_MRU, nakp);
                    PUTCHAR(CILEN_SHORT, nakp);
                    PUTSHORT(PPP_MINMRU, nakp); /* Give him a hint */
                    break;
                }

                ho->neg_mru = 1;       /* Remember he sent MRU */
                ho->mru     = cishort; /* And remember value */
#if TRACELCP > 0
                snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " MRU %d", cishort);
                traceNdx = strlen(traceBuf);
#endif
                break;

            case CI_ASYNCMAP:
                if (!ao->neg_asyncmap) {
                    LCPDEBUG(LOG_INFO, ("lcp_reqci: Reject ASYNCMAP not allowed\n"));
                    orc = CONFREJ;
                    break;
                } else if (cilen != CILEN_LONG) {
                    LCPDEBUG(LOG_INFO, ("lcp_reqci: Reject ASYNCMAP bad length\n"));
                    orc = CONFREJ;
                    break;
                }

                GETLONG(cilong, p);

                /*
                 * Asyncmap must have set at least the bits
                 * which are set in lcp_allowoptions[unit].asyncmap.
                 */
                if ((ao->asyncmap & ~cilong) != 0) {
                    LCPDEBUG(LOG_INFO, ("lcp_reqci: Nak ASYNCMAP %lX missing %lX\n", cilong, ao->asyncmap));
                    orc = CONFNAK;
                    PUTCHAR(CI_ASYNCMAP, nakp);
                    PUTCHAR(CILEN_LONG, nakp);
                    PUTLONG(ao->asyncmap | cilong, nakp);
                    break;
                }

                ho->neg_asyncmap = 1;
                ho->asyncmap     = cilong;
#if TRACELCP > 0
                snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " ASYNCMAP=%lX", cilong);
                traceNdx = strlen(traceBuf);
#endif
                break;

            case CI_AUTHTYPE:
                if (cilen < CILEN_SHORT) {
                    LCPDEBUG(LOG_INFO, ("lcp_reqci: Reject AUTHTYPE missing arg\n"));
                    orc = CONFREJ;
                    break;
                } else if (!(ao->neg_upap || ao->neg_chap)) {
                    /*
                     * Reject the option if we're not willing to authenticate.
                     */
                    LCPDEBUG(LOG_INFO, ("lcp_reqci: Reject AUTHTYPE not allowed\n"));
                    orc = CONFREJ;
                    break;
                }

                GETSHORT(cishort, p);

                /*
                 * Authtype must be UPAP or CHAP.
                 *
                 * Note: if both ao->neg_upap and ao->neg_chap are set,
                 * and the peer sends a Configure-Request with two
                 * authenticate-protocol requests, one for CHAP and one
                 * for UPAP, then we will reject the second request.
                 * Whether we end up doing CHAP or UPAP depends then on
                 * the ordering of the CIs in the peer's Configure-Request.
                 */

                if (cishort == PPP_PAP) {
                    if (ho->neg_chap) { /* we've already accepted CHAP */
                        LCPDEBUG(LOG_WARNING, ("lcp_reqci: Reject AUTHTYPE PAP already accepted\n"));
                        orc = CONFREJ;
                        break;
                    } else if (cilen != CILEN_SHORT) {
                        LCPDEBUG(LOG_WARNING, ("lcp_reqci: Reject AUTHTYPE PAP bad len\n"));
                        orc = CONFREJ;
                        break;
                    }

                    if (!ao->neg_upap) { /* we don't want to do PAP */
                        LCPDEBUG(LOG_WARNING, ("lcp_reqci: Nak AUTHTYPE PAP not allowed\n"));
                        orc = CONFNAK;   /* NAK it and suggest CHAP */
                        PUTCHAR(CI_AUTHTYPE, nakp);
                        PUTCHAR(CILEN_CHAP, nakp);
                        PUTSHORT(PPP_CHAP, nakp);
                        PUTCHAR(ao->chap_mdtype, nakp);
                        break;
                    }

                    ho->neg_upap = 1;
#if TRACELCP > 0
                    snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " PAP (%X)", cishort);
                    traceNdx = strlen(traceBuf);
#endif
                    break;
                }

                if (cishort == PPP_CHAP) {
                    if (ho->neg_upap) { /* we've already accepted PAP */
                        LCPDEBUG(LOG_WARNING, ("lcp_reqci: Reject AUTHTYPE CHAP accepted PAP\n"));
                        orc = CONFREJ;
                        break;
                    } else if (cilen != CILEN_CHAP) {
                        LCPDEBUG(LOG_WARNING, ("lcp_reqci: Reject AUTHTYPE CHAP bad len\n"));
                        orc = CONFREJ;
                        break;
                    }

                    if (!ao->neg_chap) { /* we don't want to do CHAP */
                        LCPDEBUG(LOG_WARNING, ("lcp_reqci: Nak AUTHTYPE CHAP not allowed\n"));
                        orc = CONFNAK;   /* NAK it and suggest PAP */
                        PUTCHAR(CI_AUTHTYPE, nakp);
                        PUTCHAR(CILEN_SHORT, nakp);
                        PUTSHORT(PPP_PAP, nakp);
                        break;
                    }

                    GETCHAR(cichar, p); /* get digest type*/

                    if (cichar != CHAP_DIGEST_MD5
#if MSCHAP_SUPPORT
                        && cichar != CHAP_MICROSOFT
#endif
                    ) {
                        LCPDEBUG(LOG_WARNING, ("lcp_reqci: Nak AUTHTYPE CHAP digest=%d\n", (int)cichar));
                        orc = CONFNAK;
                        PUTCHAR(CI_AUTHTYPE, nakp);
                        PUTCHAR(CILEN_CHAP, nakp);
                        PUTSHORT(PPP_CHAP, nakp);
                        PUTCHAR(ao->chap_mdtype, nakp);
                        break;
                    }

#if TRACELCP > 0
                    snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " CHAP %X,%d", cishort, (int)cichar);
                    traceNdx = strlen(traceBuf);
#endif
                    ho->chap_mdtype = cichar; /* save md type */
                    ho->neg_chap    = 1;
                    break;
                }

                /*
                 * We don't recognize the protocol they're asking for.
                 * Nak it with something we're willing to do.
                 * (At this point we know ao->neg_upap || ao->neg_chap.)
                 */
                orc = CONFNAK;
                PUTCHAR(CI_AUTHTYPE, nakp);

                if (ao->neg_chap) {
                    LCPDEBUG(LOG_WARNING, ("lcp_reqci: Nak AUTHTYPE %d req CHAP\n", cishort));
                    PUTCHAR(CILEN_CHAP, nakp);
                    PUTSHORT(PPP_CHAP, nakp);
                    PUTCHAR(ao->chap_mdtype, nakp);
                } else {
                    LCPDEBUG(LOG_WARNING, ("lcp_reqci: Nak AUTHTYPE %d req PAP\n", cishort));
                    PUTCHAR(CILEN_SHORT, nakp);
                    PUTSHORT(PPP_PAP, nakp);
                }

                break;

            case CI_QUALITY:
                GETSHORT(cishort, p);
                GETLONG(cilong, p);
#if TRACELCP > 0
                snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " QUALITY (%x %x)", cishort, (uint32_t)cilong);
                traceNdx = strlen(traceBuf);
#endif

                if (!ao->neg_lqr || cilen != CILEN_LQR) {
                    orc = CONFREJ;
                    break;
                }

                /*
                 * Check the protocol and the reporting period.
                 * XXX When should we Nak this, and what with?
                 */
                if (cishort != PPP_LQR) {
                    orc = CONFNAK;
                    PUTCHAR(CI_QUALITY, nakp);
                    PUTCHAR(CILEN_LQR, nakp);
                    PUTSHORT(PPP_LQR, nakp);
                    PUTLONG(ao->lqr_period, nakp);
                    break;
                }

                break;

            case CI_MAGICNUMBER:
                if (!(ao->neg_magicnumber || go->neg_magicnumber) || cilen != CILEN_LONG) {
                    orc = CONFREJ;
                    break;
                }

                GETLONG(cilong, p);
#if TRACELCP > 0
                snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " MAGICNUMBER (%lX)", cilong);
                traceNdx = strlen(traceBuf);
#endif

                /*
                 * He must have a different magic number.
                 */
                if (go->neg_magicnumber && cilong == go->magicnumber) {
                    cilong = magic(); /* Don't put magic() inside macro! */
                    orc    = CONFNAK;
                    PUTCHAR(CI_MAGICNUMBER, nakp);
                    PUTCHAR(CILEN_LONG, nakp);
                    PUTLONG(cilong, nakp);
                    break;
                }

                ho->neg_magicnumber = 1;
                ho->magicnumber     = cilong;
                break;

            case CI_PCOMPRESSION:
#if TRACELCP > 0
                snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " PCOMPRESSION");
                traceNdx = strlen(traceBuf);
#endif

                if (!ao->neg_pcompression || cilen != CILEN_VOID) {
                    orc = CONFREJ;
                    break;
                }

                ho->neg_pcompression = 1;
                break;

            case CI_ACCOMPRESSION:
#if TRACELCP > 0
                snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " ACCOMPRESSION");
                traceNdx = strlen(traceBuf);
#endif

                if (!ao->neg_accompression || cilen != CILEN_VOID) {
                    orc = CONFREJ;
                    break;
                }

                ho->neg_accompression = 1;
                break;

            case CI_MRRU:
#if TRACELCP > 0
                snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " CI_MRRU");
                traceNdx = strlen(traceBuf);
#endif
                orc = CONFREJ;
                break;

            case CI_SSNHF:
#if TRACELCP > 0
                snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " CI_SSNHF");
                traceNdx = strlen(traceBuf);
#endif
                orc = CONFREJ;
                break;

            case CI_EPDISC:
#if TRACELCP > 0
                snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " CI_EPDISC");
                traceNdx = strlen(traceBuf);
#endif
                orc = CONFREJ;
                break;

            default:
#if TRACELCP
                snprintf(&traceBuf[traceNdx], sizeof(traceBuf), " unknown %d", citype);
                traceNdx = strlen(traceBuf);
#endif
                orc = CONFREJ;
                break;
        }

    endswitch:
#if TRACELCP

        if (traceNdx >= 80 - 32) {
            LCPDEBUG(LOG_INFO, ("lcp_reqci: rcvd%s\n", traceBuf));
            traceNdx = 0;
        }

#endif

        if (orc == CONFACK &&        /* Good CI */
            rc != CONFACK) {         /*  but prior CI wasnt? */
            continue;                /* Don't send this one */
        }

        if (orc == CONFNAK) {        /* Nak this CI? */
            if (reject_if_disagree   /* Getting fed up with sending NAKs? */
                && citype != CI_MAGICNUMBER) {
                orc = CONFREJ;       /* Get tough if so */
            } else {
                if (rc == CONFREJ) { /* Rejecting prior CI? */
                    continue;        /* Don't send this one */
                }

                rc = CONFNAK;
            }
        }

        if (orc == CONFREJ) {            /* Reject this CI */
            rc = CONFREJ;

            if (cip != rejp) {           /* Need to move rejected CI? */
                BCOPY(cip, rejp, cilen); /* Move it */
            }

            INCPTR(cilen, rejp);         /* Update output pointer */
        }
    }

    /*
     * If we wanted to send additional NAKs (for unsent CIs), the
     * code would go here.  The extra NAKs would go at *nakp.
     * At present there are no cases where we want to ask the
     * peer to negotiate an option.
     */

    switch (rc) {
        case CONFACK:
            *lenp = (int)(next - inp);
            break;

        case CONFNAK:
            /*
             * Copy the Nak'd options from the nak_buffer to the caller's buffer.
             */
            *lenp = (int)(nakp - nak_buffer);
            BCOPY(nak_buffer, inp, *lenp);
            break;

        case CONFREJ:
            *lenp = (int)(rejp - inp);
            break;
        default:
            break;
    }

#if TRACELCP > 0

    if (traceNdx > 0) {
        LCPDEBUG(LOG_INFO, ("lcp_reqci: %s\n", traceBuf));
    }

#endif
    LCPDEBUG(LOG_INFO, ("lcp_reqci: returning CONF%s.\n", CODENAME(rc)));
    return (rc); /* Return final code */
}

/**
 * @brief LCP 状态机进入 LS_OPENED 时的回调。
 *
 * @details 未协商魔术字时把两侧魔术字清零；随后按协商结果设置发送配置
 *          （MTU 取允许 MRU 与对端 MRU 的较小值，ACCM 取对端值或全 1，
 *          压缩标志取对端协商结果）与接收配置（MRU 取本端期望值与
 *          协商值的较大者，ACCM 与压缩标志取本端 gotoptions）。若对端
 *          协商了 MRU 则更新 peer_mru，之后启动 echo 定时器并调用
 *          link_established() 进入认证阶段。
 *
 * @param[in] f LCP 状态机
 */
static void lcp_up(fsm *f)
{
    lcp_options *wo = &lcp_wantoptions[f->unit];
    lcp_options *ho = &lcp_hisoptions[f->unit];
    lcp_options *go = &lcp_gotoptions[f->unit];
    lcp_options *ao = &lcp_allowoptions[f->unit];

    if (!go->neg_magicnumber) {
        go->magicnumber = 0;
    }

    if (!ho->neg_magicnumber) {
        ho->magicnumber = 0;
    }

    /*
     * Set our MTU to the smaller of the MTU we wanted and
     * the MRU our peer wanted.  If we negotiated an MRU,
     * set our MRU to the larger of value we wanted and
     * the value we got in the negotiation.
     */
    ppp_send_config(
        f->unit, LWIP_MIN(ao->mru, (ho->neg_mru ? ho->mru : PPP_MRU)), (ho->neg_asyncmap ? ho->asyncmap : 0xffffffffl), ho->neg_pcompression,
        ho->neg_accompression);
    /*
     * If the asyncmap hasn't been negotiated, we really should
     * set the receive asyncmap to ffffffff, but we set it to 0
     * for backwards contemptibility.
     */
    ppp_recv_config(
        f->unit, (go->neg_mru ? LWIP_MAX(wo->mru, go->mru) : PPP_MRU), (go->neg_asyncmap ? go->asyncmap : 0x00000000), go->neg_pcompression,
        go->neg_accompression);

    if (ho->neg_mru) {
        peer_mru[f->unit] = ho->mru;
    }

    lcp_echo_lowerup(f->unit); /* Enable echo messages */

    link_established(f->unit); /* The link is up; authenticate now */
}

/**
 * @brief LCP 状态机离开 LS_OPENED 时的回调。
 *
 * @details 停止 echo 定时器，调用 link_down() 通知上层链路断开，把收发
 *          配置恢复到默认值（MRU=PPP_MRU、发送不压缩、接收沿用本端协商
 *          结果），并把 peer_mru 复位。
 *
 * @param[in] f LCP 状态机
 */
static void lcp_down(fsm *f)
{
    lcp_options *go = &lcp_gotoptions[f->unit];

    lcp_echo_lowerdown(f->unit);

    link_down(f->unit);

    ppp_send_config(f->unit, PPP_MRU, 0xffffffffl, 0, 0);
    ppp_recv_config(f->unit, PPP_MRU, (go->neg_asyncmap ? go->asyncmap : 0x00000000), go->neg_pcompression, go->neg_accompression);
    peer_mru[f->unit] = PPP_MRU;
}

/**
 * @brief LCP 需要底层链路开启时的回调。
 *
 * @details 调用 link_required() 通知上层（lwIP 移植层当前为空实现）。
 *
 * @param[in] f LCP 状态机
 */
static void lcp_starting(fsm *f)
{
    link_required(f->unit); /* lwip: currently does nothing */
}

/**
 * @brief LCP 结束使用底层链路时的回调。
 *
 * @details 调用 link_terminated() 通知上层链路已终止。
 *
 * @param[in] f LCP 状态机
 */
static void lcp_finished(fsm *f)
{
    link_terminated(f->unit); /* we are finished with the link */
}

#if PPP_ADDITIONAL_CALLBACKS
/**
 * @brief 以可读形式打印一段字节串。
 *
 * @details 用双引号包裹输出；可打印字符原样输出（反斜杠与双引号前补转义
 *          符），换行/回车/制表符输出为 \\n、\\r、\\t，其余字节输出为三位
 *          八进制转义。
 *
 * @param[in] p       待打印数据
 * @param[in] len     数据长度
 * @param[in] printer 输出函数指针
 * @param[in] arg     传给 printer 的上下文参数
 */
static void print_string(char *p, int len, void (*printer)(void *, char *, ...), void *arg)
{
    int c;

    printer(arg, "\"");

    for (; len > 0; --len) {
        c = *p++;

        if (' ' <= c && c <= '~') {
            if (c == '\\' || c == '"') {
                printer(arg, "\\");
            }

            printer(arg, "%c", c);
        } else {
            switch (c) {
                case '\n':
                    printer(arg, "\\n");
                    break;

                case '\r':
                    printer(arg, "\\r");
                    break;

                case '\t':
                    printer(arg, "\\t");
                    break;

                default:
                    printer(arg, "\\%.3o", c);
            }
        }
    }

    printer(arg, "\"");
}

/*
 * lcp_printpkt - print the contents of an LCP packet.
 */
static char *lcp_codenames[] = {"ConfReq", "ConfAck", "ConfNak", "ConfRej", "TermReq", "TermAck",
                                "CodeRej", "ProtRej", "EchoReq", "EchoRep", "DiscReq"};

/**
 * @brief 把 LCP 报文格式化为可读文本。
 *
 * @details 解析报文头（码字、ID、长度），校验长度合法后输出码字名，再按
 *          码字类型输出内容：配置类报文逐项打印配置项；Terminate 类打印
 *          原因字符串；Echo/Discard 类打印魔术字；剩余字节以十六进制输出。
 *
 * @param[in] p       报文起始地址
 * @param[in] plen    报文可用长度
 * @param[in] printer 输出函数指针
 * @param[in] arg     传给 printer 的上下文参数
 *
 * @return 已解析的字节数；报文头非法时返回 0
 */
static int lcp_printpkt(uint8_t *p, int plen, void (*printer)(void *, char *, ...), void *arg)
{
    int      code, id, len, olen;
    uint8_t *pstart, *optend;
    u_short  cishort;
    u32_t    cilong;

    if (plen < HEADERLEN) {
        return 0;
    }

    pstart = p;
    GETCHAR(code, p);
    GETCHAR(id, p);
    GETSHORT(len, p);

    if (len < HEADERLEN || len > plen) {
        return 0;
    }

    if (code >= 1 && code <= sizeof(lcp_codenames) / sizeof(char *)) {
        printer(arg, " %s", lcp_codenames[code - 1]);
    } else {
        printer(arg, " code=0x%x", code);
    }

    printer(arg, " id=0x%x", id);
    len -= HEADERLEN;

    switch (code) {
        case CONFREQ:
        case CONFACK:
        case CONFNAK:
        case CONFREJ:

            /* print option list */
            while (len >= 2) {
                GETCHAR(code, p);
                GETCHAR(olen, p);
                p -= 2;

                if (olen < 2 || olen > len) {
                    break;
                }

                printer(arg, " <");
                len -= olen;
                optend = p + olen;

                switch (code) {
                    case CI_MRU:
                        if (olen == CILEN_SHORT) {
                            p += 2;
                            GETSHORT(cishort, p);
                            printer(arg, "mru %d", cishort);
                        }

                        break;

                    case CI_ASYNCMAP:
                        if (olen == CILEN_LONG) {
                            p += 2;
                            GETLONG(cilong, p);
                            printer(arg, "asyncmap 0x%lx", cilong);
                        }

                        break;

                    case CI_AUTHTYPE:
                        if (olen >= CILEN_SHORT) {
                            p += 2;
                            printer(arg, "auth ");
                            GETSHORT(cishort, p);

                            switch (cishort) {
                                case PPP_PAP:
                                    printer(arg, "pap");
                                    break;

                                case PPP_CHAP:
                                    printer(arg, "chap");
                                    break;

                                default:
                                    printer(arg, "0x%x", cishort);
                            }
                        }

                        break;

                    case CI_QUALITY:
                        if (olen >= CILEN_SHORT) {
                            p += 2;
                            printer(arg, "quality ");
                            GETSHORT(cishort, p);

                            switch (cishort) {
                                case PPP_LQR:
                                    printer(arg, "lqr");
                                    break;

                                default:
                                    printer(arg, "0x%x", cishort);
                            }
                        }

                        break;

                    case CI_CALLBACK:
                        if (olen >= CILEN_CHAR) {
                            p += 2;
                            printer(arg, "callback ");
                            GETSHORT(cishort, p);

                            switch (cishort) {
                                case CBCP_OPT:
                                    printer(arg, "CBCP");
                                    break;

                                default:
                                    printer(arg, "0x%x", cishort);
                            }
                        }

                        break;

                    case CI_MAGICNUMBER:
                        if (olen == CILEN_LONG) {
                            p += 2;
                            GETLONG(cilong, p);
                            printer(arg, "magic 0x%x", cilong);
                        }

                        break;

                    case CI_PCOMPRESSION:
                        if (olen == CILEN_VOID) {
                            p += 2;
                            printer(arg, "pcomp");
                        }

                        break;

                    case CI_ACCOMPRESSION:
                        if (olen == CILEN_VOID) {
                            p += 2;
                            printer(arg, "accomp");
                        }

                        break;
                    default:
                        break;
                }

                while (p < optend) {
                    GETCHAR(code, p);
                    printer(arg, " %.2x", code);
                }

                printer(arg, ">");
            }

            break;

        case TERMACK:
        case TERMREQ:
            if (len > 0 && *p >= ' ' && *p < 0x7f) {
                printer(arg, " ");
                print_string((char *)p, len, printer, arg);
                p += len;
                len = 0;
            }

            break;

        case ECHOREQ:
        case ECHOREP:
        case DISCREQ:
            if (len >= 4) {
                GETLONG(cilong, p);
                printer(arg, " magic=0x%x", cilong);
                p += 4;
                len -= 4;
            }

            break;
        default:
            break;
    }

    /* print the rest of the bytes in the packet */
    for (; len > 0; --len) {
        GETCHAR(code, p);
        printer(arg, " %.2x", code);
    }

    return (int)(p - pstart);
}
#endif /* PPP_ADDITIONAL_CALLBACKS */

/**
 * @brief 判定对端无响应并关闭链路。
 *
 * @details 仅当状态机处于 LS_OPENED 时记录日志，并以
 *          "Peer not responding" 为原因调用 lcp_close()。
 *
 * @param[in] f LCP 状态机
 */
static void LcpLinkFailure(fsm *f)
{
    if (f->state == LS_OPENED) {
        LCPDEBUG(LOG_INFO, ("No response to %d echo-requests\n", lcp_echos_pending));
        LCPDEBUG(LOG_NOTICE, ("Serial link appears to be disconnected.\n"));
        lcp_close(f->unit, "Peer not responding");
    }
}

/**
 * @brief echo 定时器到时处理：发送一次 Echo-Request 并重启定时器。
 *
 * @details 先调用 LcpSendEchoRequest() 发送请求，再断言当前没有正在运行
 *          的定时器，随后以 lcp_echo_interval 为周期重新注册
 *          LcpEchoTimeout 并置位运行标志。
 *
 * @param[in] f LCP 状态机
 */
static void LcpEchoCheck(fsm *f)
{
    LcpSendEchoRequest(f);

    /*
     * Start the timer for the next interval.
     */
    LWIP_ASSERT("lcp_echo_timer_running == 0", lcp_echo_timer_running == 0);

    TIMEOUT(LcpEchoTimeout, f, lcp_echo_interval);
    lcp_echo_timer_running = 1;
}

/**
 * @brief echo 定时器超时回调。
 *
 * @details 若定时器运行标志仍为真，则清除标志并调用 LcpEchoCheck()
 *          继续下一轮发送。
 *
 * @param[in] arg LCP 状态机指针（注册定时器时传入）
 */
static void LcpEchoTimeout(void *arg)
{
    if (lcp_echo_timer_running != 0) {
        lcp_echo_timer_running = 0;
        LcpEchoCheck((fsm *)arg);
    }
}

/**
 * @brief 处理收到的 Echo-Reply。
 *
 * @details 数据区不足 4 字节，或其中的魔术字等于本端魔术字时，视为自身
 *          回环或非法报文直接丢弃；否则清零待应答的 echo 计数。
 *          报文 ID 未参与匹配。
 *
 * @param[in] f   LCP 状态机
 * @param[in] id  Echo-Reply 的报文标识（当前实现未使用）
 * @param[in] inp 数据区指针，首 4 字节为魔术字
 * @param[in] len 数据区长度
 */
static void lcp_received_echo_reply(fsm *f, int id, uint8_t *inp, int len)
{
    u32_t magic;

    LWIP_UNUSED_ARG(id);

    /* Check the magic number - don't count replies from ourselves. */
    if (len < 4) {
        LCPDEBUG(LOG_WARNING, ("lcp: received short Echo-Reply, length %d\n", len));
        return;
    }

    GETLONG(magic, inp);

    if (lcp_gotoptions[f->unit].neg_magicnumber && magic == lcp_gotoptions[f->unit].magicnumber) {
        LCPDEBUG(LOG_WARNING, ("appear to have received our own echo-reply!\n"));
        return;
    }

    /* Reset the number of outstanding echo frames */
    lcp_echos_pending = 0;
}

/**
 * @brief 向对端发送一个 Echo-Request。
 *
 * @details 若配置了最大失败次数且待应答计数已达到该值，则判定链路故障
 *          （LcpLinkFailure）并清零计数。仅在 LS_OPENED 状态下构造含
 *          本端魔术字的 4 字节载荷发送，ID 取自增计数器的低 8 位，并
 *          累加待应答计数。
 *
 * @param[in] f LCP 状态机
 */
static void LcpSendEchoRequest(fsm *f)
{
    u32_t   lcp_magic;
    uint8_t pkt[4], *pktp;

    /*
     * Detect the failure of the peer at this point.
     */
    if (lcp_echo_fails != 0) {
        if (lcp_echos_pending >= lcp_echo_fails) {
            LcpLinkFailure(f);
            lcp_echos_pending = 0;
        }
    }

    /*
     * Make and send the echo request frame.
     */
    if (f->state == LS_OPENED) {
        lcp_magic = lcp_gotoptions[f->unit].magicnumber;
        pktp      = pkt;
        PUTLONG(lcp_magic, pktp);
        fsm_sdata(f, ECHOREQ, (uint8_t)(lcp_echo_number++ & 0xFF), pkt, (int)(pktp - pkt));
        ++lcp_echos_pending;
    }
}

/**
 * @brief 启动 LCP echo 保活检测。
 *
 * @details 清零待应答计数、报文序号与定时器运行标志；若
 *          lcp_echo_interval 非 0，则立即进入 LcpEchoCheck() 开始周期发送。
 *
 * @param[in] unit PPP 单元号
 *
 * @note lcp_echos_pending、lcp_echo_number 与 lcp_echo_timer_running 均为
 *       文件级静态变量而非按 unit 的数组，多单元并发时会相互覆盖计数与
 *       定时器状态；属代码现状，本批仅登记不改。
 */
static void lcp_echo_lowerup(int unit)
{
    fsm *f                 = &lcp_fsm[unit];

    /* Clear the parameters for generating echo frames */
    lcp_echos_pending      = 0;
    lcp_echo_number        = 0;
    lcp_echo_timer_running = 0;

    /* If a timeout interval is specified then start the timer */
    if (lcp_echo_interval != 0) {
        LcpEchoCheck(f);
    }
}

/**
 * @brief 停止 LCP echo 保活检测。
 *
 * @details 若定时器正在运行，则注销 LcpEchoTimeout 并清除运行标志。
 *
 * @param[in] unit PPP 单元号
 */
static void lcp_echo_lowerdown(int unit)
{
    fsm *f = &lcp_fsm[unit];

    if (lcp_echo_timer_running != 0) {
        UNTIMEOUT(LcpEchoTimeout, f);
        lcp_echo_timer_running = 0;
    }
}

#endif /* PPP_SUPPORT */
