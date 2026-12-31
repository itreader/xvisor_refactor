/**
 * @file pap.c
 * @brief PAP（密码认证协议）客户端与服务器状态机实现。
 *
 *****************************************************************************
 * pap.c - Network Password Authentication Protocol program file.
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
 * 97-12-12 Guy Lancaster <lancasterg@acm.org>, Global Election Systems Inc.
 *   Original.
 *****************************************************************************/
/*
 * upap.c - User/Password Authentication Protocol.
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

#if PAP_SUPPORT /* don't build if not configured for use in lwipopts.h */

#include "ppp_impl.h"
#include "pppdebug.h"

#include "auth.h"
#include "pap.h"

#include <string.h>

#if 0 /* UNUSED */
static bool hide_password = 1;

/*
 * Command-line options.
 */
static option_t pap_option_list[] = {
    {   "hide-password", o_bool, &hide_password,
        "Don't output passwords to log", 1
    },
    {   "show-password", o_bool, &hide_password,
        "Show password string in debug log messages", 0
    },
    {   "pap-restart", o_int, &upap[0].us_timeouttime,
        "Set retransmit timeout for PAP"
    },
    {   "pap-max-authreq", o_int, &upap[0].us_maxtransmits,
        "Set max number of transmissions for auth-reqs"
    },
    {   "pap-timeout", o_int, &upap[0].us_reqtimeout,
        "Set time limit for peer PAP authentication"
    },
    { NULL }
};
#endif

/*
 * Protocol entry points.
 */
static void upap_init(int);
static void upap_lowerup(int);
static void upap_lowerdown(int);
static void upap_input(int, uint8_t *, int);
static void upap_protrej(int);
#if PPP_ADDITIONAL_CALLBACKS
static int upap_printpkt(uint8_t *, int, void (*)(void *, char *, ...), void *);
#endif /* PPP_ADDITIONAL_CALLBACKS */

struct protent pap_protent = {
    PPP_PAP,
    upap_init,
    upap_input,
    upap_protrej,
    upap_lowerup,
    upap_lowerdown,
    NULL,
    NULL,
#if PPP_ADDITIONAL_CALLBACKS
    upap_printpkt,
    NULL,
#endif /* PPP_ADDITIONAL_CALLBACKS */
    1,
    "PAP",
#if PPP_ADDITIONAL_CALLBACKS
    NULL,
    NULL,
    NULL
#endif                    /* PPP_ADDITIONAL_CALLBACKS */
};

upap_state upap[NUM_PPP]; /* UPAP state; one for each unit */

static void upap_timeout(void *);
static void upap_reqtimeout(void *);
static void upap_rauthreq(upap_state *, uint8_t *, uint8_t, int);
static void upap_rauthack(upap_state *, uint8_t *, int, int);
static void upap_rauthnak(upap_state *, uint8_t *, int, int);
static void upap_sauthreq(upap_state *);
static void upap_sresp(upap_state *, uint8_t, uint8_t, char *, int);

/**
 * @brief 初始化一个 UPAP 单元。
 *
 * @details 清空用户名/密码指针与长度，把客户端状态和服务端状态都置为
 *          UPAPCS_INITIAL/UPAPSS_INITIAL，复位报文 id，并恢复默认的
 *          重传超时、最大重传次数和对端请求等待时间。
 *
 * @param[in] unit PPP 单元号，用于索引 upap[] 状态数组。
 */
static void upap_init(int unit)
{
    upap_state *u = &upap[unit];

    UPAPDEBUG(LOG_INFO, ("upap_init: %d\n", unit));
    u->us_unit         = unit;
    u->us_user         = NULL;
    u->us_userlen      = 0;
    u->us_passwd       = NULL;
    u->us_passwdlen    = 0;
    u->us_clientstate  = UPAPCS_INITIAL;
    u->us_serverstate  = UPAPSS_INITIAL;
    u->us_id           = 0;
    u->us_timeouttime  = UPAP_DEFTIMEOUT;
    u->us_maxtransmits = 10;
    u->us_reqtimeout   = UPAP_DEFREQTIME;
}

/**
 * @brief 以客户端身份向对端发起 PAP 认证。
 *
 * @details 只保存 user/password 指针及其 strlen 长度，并清零重传计数。
 *          若底层尚未就绪则把客户端状态置为 UPAPCS_PENDING，等待
 *          upap_lowerup() 再发送；否则立即调用 upap_sauthreq() 发送
 *          Authenticate-Request。
 *
 * @param[in] unit     PPP 单元号。
 * @param[in] user     用户名（调用者需保证生命周期）。
 * @param[in] password 密码（调用者需保证生命周期）。
 */
void upap_authwithpeer(int unit, char *user, char *password)
{
    upap_state *u = &upap[unit];

    UPAPDEBUG(LOG_INFO, ("upap_authwithpeer: %d user=%s password=%s s=%d\n", unit, user, password, u->us_clientstate));

    /* Save the username and password we're given */
    u->us_user      = user;
    u->us_userlen   = (int)strlen(user);
    u->us_passwd    = password;
    u->us_passwdlen = (int)strlen(password);

    u->us_transmits = 0;

    /* Lower layer up yet? */
    if (u->us_clientstate == UPAPCS_INITIAL || u->us_clientstate == UPAPCS_PENDING) {
        u->us_clientstate = UPAPCS_PENDING;
        return;
    }

    upap_sauthreq(u); /* Start protocol */
}

/**
 * @brief 以服务器身份开始认证对端。
 *
 * @details 若底层尚未就绪，把服务端状态置为 UPAPSS_PENDING；否则进入
 *          UPAPSS_LISTEN 状态，并在 us_reqtimeout 大于 0 时启动等待对端
 *          Authenticate-Request 的定时器。
 *
 * @param[in] unit PPP 单元号。
 */
void upap_authpeer(int unit)
{
    upap_state *u = &upap[unit];

    /* Lower layer up yet? */
    if (u->us_serverstate == UPAPSS_INITIAL || u->us_serverstate == UPAPSS_PENDING) {
        u->us_serverstate = UPAPSS_PENDING;
        return;
    }

    u->us_serverstate = UPAPSS_LISTEN;

    if (u->us_reqtimeout > 0) {
        TIMEOUT(upap_reqtimeout, u, u->us_reqtimeout);
    }
}

/**
 * @brief 客户端 Authenticate-Request 重传定时器回调。
 *
 * @details 仅在 UPAPCS_AUTHREQ 状态有效；当已发送次数达到
 *          us_maxtransmits 时把状态置为 UPAPCS_BADAUTH 并调用
 *          auth_withpeer_fail()，否则调用 upap_sauthreq() 重发请求并重启定时器。
 *
 * @param[in] arg 指向对应 upap_state 的指针。
 */
static void upap_timeout(void *arg)
{
    upap_state *u = (upap_state *)arg;

    UPAPDEBUG(LOG_INFO, ("upap_timeout: %d timeout %d expired s=%d\n", u->us_unit, u->us_timeouttime, u->us_clientstate));

    if (u->us_clientstate != UPAPCS_AUTHREQ) {
        UPAPDEBUG(LOG_INFO, ("upap_timeout: not in AUTHREQ state!\n"));
        return;
    }

    if (u->us_transmits >= u->us_maxtransmits) {
        /* give up in disgust */
        UPAPDEBUG(LOG_ERR, ("No response to PAP authenticate-requests\n"));
        u->us_clientstate = UPAPCS_BADAUTH;
        auth_withpeer_fail(u->us_unit, PPP_PAP);
        return;
    }

    upap_sauthreq(u); /* Send Authenticate-Request and set upap timeout*/
}

/**
 * @brief 服务器等待对端 Authenticate-Request 的超时回调。
 *
 * @details 仅在 UPAPSS_LISTEN 状态处理：调用 auth_peer_fail() 并把握手
 *          状态置为 UPAPSS_BADAUTH。
 *
 * @param[in] arg 指向对应 upap_state 的指针。
 */
static void upap_reqtimeout(void *arg)
{
    upap_state *u = (upap_state *)arg;

    if (u->us_serverstate != UPAPSS_LISTEN) {
        return; /* huh?? */
    }

    auth_peer_fail(u->us_unit, PPP_PAP);
    u->us_serverstate = UPAPSS_BADAUTH;
}

/**
 * @brief 通知 PAP 底层链路已就绪。
 *
 * @details 客户端：UPAPCS_INITIAL 转为 UPAPCS_CLOSED；UPAPCS_PENDING 则
 *          发送 Authenticate-Request。服务器：UPAPSS_INITIAL 转为
 *          UPAPSS_CLOSED；UPAPSS_PENDING 则进入 UPAPSS_LISTEN 并按需启动
 *          等待请求的定时器。
 *
 * @param[in] unit PPP 单元号。
 */
static void upap_lowerup(int unit)
{
    upap_state *u = &upap[unit];

    UPAPDEBUG(LOG_INFO, ("upap_lowerup: init %d clientstate s=%d\n", unit, u->us_clientstate));

    if (u->us_clientstate == UPAPCS_INITIAL) {
        u->us_clientstate = UPAPCS_CLOSED;
    } else if (u->us_clientstate == UPAPCS_PENDING) {
        upap_sauthreq(u); /* send an auth-request */
        /* now client state is UPAPCS__AUTHREQ */
    }

    if (u->us_serverstate == UPAPSS_INITIAL) {
        u->us_serverstate = UPAPSS_CLOSED;
    } else if (u->us_serverstate == UPAPSS_PENDING) {
        u->us_serverstate = UPAPSS_LISTEN;

        if (u->us_reqtimeout > 0) {
            TIMEOUT(upap_reqtimeout, u, u->us_reqtimeout);
        }
    }
}

/**
 * @brief 通知 PAP 底层链路已关闭。
 *
 * @details 取消客户端重传定时器和服务器等待定时器（如处于对应状态），
 *          并把客户端与服务端状态都复位为 INITIAL。
 *
 * @param[in] unit PPP 单元号。
 */
static void upap_lowerdown(int unit)
{
    upap_state *u = &upap[unit];

    UPAPDEBUG(LOG_INFO, ("upap_lowerdown: %d s=%d\n", unit, u->us_clientstate));

    if (u->us_clientstate == UPAPCS_AUTHREQ) { /* Timeout pending? */
        UNTIMEOUT(upap_timeout, u);            /* Cancel timeout */
    }

    if (u->us_serverstate == UPAPSS_LISTEN && u->us_reqtimeout > 0) {
        UNTIMEOUT(upap_reqtimeout, u);
    }

    u->us_clientstate = UPAPCS_INITIAL;
    u->us_serverstate = UPAPSS_INITIAL;
}

/**
 * @brief 处理对端发来的 Protocol-Reject。
 *
 * @details 客户端处于 AUTHREQ 时调用 auth_withpeer_fail()；服务器处于
 *          LISTEN 时调用 auth_peer_fail()；随后执行 upap_lowerdown()
 *          复位状态并取消定时器。
 *
 * @param[in] unit PPP 单元号。
 */
static void upap_protrej(int unit)
{
    upap_state *u = &upap[unit];

    if (u->us_clientstate == UPAPCS_AUTHREQ) {
        UPAPDEBUG(LOG_ERR, ("PAP authentication failed due to protocol-reject\n"));
        auth_withpeer_fail(unit, PPP_PAP);
    }

    if (u->us_serverstate == UPAPSS_LISTEN) {
        UPAPDEBUG(LOG_ERR, ("PAP authentication of peer failed (protocol-reject)\n"));
        auth_peer_fail(unit, PPP_PAP);
    }

    upap_lowerdown(unit);
}

/**
 * @brief 解析并分发收到的 PAP 报文。
 *
 * @details 校验报文头（code、id、length）是否完整及长度是否越过实际接收
 *          长度，然后按 code 分派给 upap_rauthreq()、upap_rauthack() 或
 *          upap_rauthnak()；无法识别的 code 仅记录调试日志后丢弃。
 *
 * @param[in] unit     PPP 单元号。
 * @param[in] inpacket 报文起始地址。
 * @param[in] l        报文总长度。
 */
static void upap_input(int unit, uint8_t *inpacket, int l)
{
    upap_state *u = &upap[unit];
    uint8_t    *inp;
    uint8_t     code, id;
    int         len;

    /*
     * Parse header (code, id and length).
     * If packet too short, drop it.
     */
    inp = inpacket;

    if (l < (int)UPAP_HEADERLEN) {
        UPAPDEBUG(LOG_INFO, ("pap_input: rcvd short header.\n"));
        return;
    }

    GETCHAR(code, inp);
    GETCHAR(id, inp);
    GETSHORT(len, inp);

    if (len < (int)UPAP_HEADERLEN) {
        UPAPDEBUG(LOG_INFO, ("pap_input: rcvd illegal length.\n"));
        return;
    }

    if (len > l) {
        UPAPDEBUG(LOG_INFO, ("pap_input: rcvd short packet.\n"));
        return;
    }

    len -= UPAP_HEADERLEN;

    /*
     * Action depends on code.
     */
    switch (code) {
        case UPAP_AUTHREQ:
            upap_rauthreq(u, inp, id, len);
            break;

        case UPAP_AUTHACK:
            upap_rauthack(u, inp, id, len);
            break;

        case UPAP_AUTHNAK:
            upap_rauthnak(u, inp, id, len);
            break;

        default: /* XXX Need code reject */
            UPAPDEBUG(LOG_INFO, ("pap_input: UNHANDLED default: code: %d, id: %d, len: %d.\n", code, id, len));
            break;
    }
}

/**
 * @brief 服务器处理收到的 Authenticate-Request。
 *
 * @details 状态低于 LISTEN 时忽略；已 OPEN 时重发 AuthAck，已 BADAUTH 时
 *          重发 AuthNak。其余情况解析用户名/密码长度和内容，调用
 *          check_passwd() 校验，清零报文中的密码副本后发送响应，并按结果
 *          更新状态、通知 auth_peer_success()/auth_peer_fail()，最后取消
 *          等待定时器。
 *
 * @param[in,out] u   对应单元的 UPAP 状态。
 * @param[in]     inp 指向用户名长度字段的报文指针。
 * @param[in]     id  请求报文 id，用于回复。
 * @param[in]     len 报文净荷长度。
 */
static void upap_rauthreq(upap_state *u, uint8_t *inp, uint8_t id, int len)
{
    uint8_t ruserlen, rpasswdlen;
    char   *ruser, *rpasswd;
    uint8_t retcode;
    char   *msg;
    int     msglen;

    UPAPDEBUG(LOG_INFO, ("pap_rauth: Rcvd id %d.\n", id));

    if (u->us_serverstate < UPAPSS_LISTEN) {
        return;
    }

    /*
     * If we receive a duplicate authenticate-request, we are
     * supposed to return the same status as for the first request.
     */
    if (u->us_serverstate == UPAPSS_OPEN) {
        upap_sresp(u, UPAP_AUTHACK, id, "", 0); /* return auth-ack */
        return;
    }

    if (u->us_serverstate == UPAPSS_BADAUTH) {
        upap_sresp(u, UPAP_AUTHNAK, id, "", 0); /* return auth-nak */
        return;
    }

    /*
     * Parse user/passwd.
     */
    if (len < (int)sizeof(uint8_t)) {
        UPAPDEBUG(LOG_INFO, ("pap_rauth: rcvd short packet.\n"));
        return;
    }

    GETCHAR(ruserlen, inp);
    len -= sizeof(uint8_t) + ruserlen + sizeof(uint8_t);

    if (len < 0) {
        UPAPDEBUG(LOG_INFO, ("pap_rauth: rcvd short packet.\n"));
        return;
    }

    ruser = (char *)inp;
    INCPTR(ruserlen, inp);
    GETCHAR(rpasswdlen, inp);

    if (len < rpasswdlen) {
        UPAPDEBUG(LOG_INFO, ("pap_rauth: rcvd short packet.\n"));
        return;
    }

    rpasswd = (char *)inp;

    /*
     * Check the username and password given.
     */
    retcode = check_passwd(u->us_unit, ruser, ruserlen, rpasswd, rpasswdlen, &msg, &msglen);
    /* lwip: currently retcode is always UPAP_AUTHACK */
    BZERO(rpasswd, rpasswdlen);

    upap_sresp(u, retcode, id, msg, msglen);

    if (retcode == UPAP_AUTHACK) {
        u->us_serverstate = UPAPSS_OPEN;
        auth_peer_success(u->us_unit, PPP_PAP, ruser, ruserlen);
    } else {
        u->us_serverstate = UPAPSS_BADAUTH;
        auth_peer_fail(u->us_unit, PPP_PAP);
    }

    if (u->us_reqtimeout > 0) {
        UNTIMEOUT(upap_reqtimeout, u);
    }
}

/**
 * @brief 客户端处理收到的 Authenticate-Ack。
 *
 * @details 仅在 UPAPCS_AUTHREQ 状态处理；若带有消息则解析消息长度并打印。
 *          随后取消重传定时器，把状态置为 UPAPCS_OPEN，并调用
 *          auth_withpeer_success() 通知认证成功。
 *
 * @param[in,out] u   对应单元的 UPAP 状态。
 * @param[in]     inp 指向消息长度字段的报文指针。
 * @param[in]     id  报文 id，本实现未使用。
 * @param[in]     len 报文净荷长度。
 */
static void upap_rauthack(upap_state *u, uint8_t *inp, int id, int len)
{
    uint8_t msglen;
    char   *msg;

    LWIP_UNUSED_ARG(id);

    UPAPDEBUG(LOG_INFO, ("pap_rauthack: Rcvd id %d s=%d\n", id, u->us_clientstate));

    if (u->us_clientstate != UPAPCS_AUTHREQ) { /* XXX */
        UPAPDEBUG(LOG_INFO, ("pap_rauthack: us_clientstate != UPAPCS_AUTHREQ\n"));
        return;
    }

    /*
     * Parse message.
     */
    if (len < (int)sizeof(uint8_t)) {
        UPAPDEBUG(LOG_INFO, ("pap_rauthack: ignoring missing msg-length.\n"));
    } else {
        GETCHAR(msglen, inp);

        if (msglen > 0) {
            len -= sizeof(uint8_t);

            if (len < msglen) {
                UPAPDEBUG(LOG_INFO, ("pap_rauthack: rcvd short packet.\n"));
                return;
            }

            msg = (char *)inp;
            PRINTMSG(msg, msglen);
        }
    }

    UNTIMEOUT(upap_timeout, u); /* Cancel timeout */
    u->us_clientstate = UPAPCS_OPEN;

    auth_withpeer_success(u->us_unit, PPP_PAP);
}

/**
 * @brief 客户端处理收到的 Authenticate-Nak。
 *
 * @details 仅在 UPAPCS_AUTHREQ 状态处理；若带有消息则解析消息长度并打印。
 *          随后把状态置为 UPAPCS_BADAUTH，并调用 auth_withpeer_fail()
 *          通知认证失败。
 *
 * @param[in,out] u   对应单元的 UPAP 状态。
 * @param[in]     inp 指向消息长度字段的报文指针。
 * @param[in]     id  报文 id，本实现未使用。
 * @param[in]     len 报文净荷长度。
 */
static void upap_rauthnak(upap_state *u, uint8_t *inp, int id, int len)
{
    uint8_t msglen;
    char   *msg;

    LWIP_UNUSED_ARG(id);

    UPAPDEBUG(LOG_INFO, ("pap_rauthnak: Rcvd id %d s=%d\n", id, u->us_clientstate));

    if (u->us_clientstate != UPAPCS_AUTHREQ) { /* XXX */
        return;
    }

    /*
     * Parse message.
     */
    if (len < sizeof(uint8_t)) {
        UPAPDEBUG(LOG_INFO, ("pap_rauthnak: ignoring missing msg-length.\n"));
    } else {
        GETCHAR(msglen, inp);

        if (msglen > 0) {
            len -= sizeof(uint8_t);

            if (len < msglen) {
                UPAPDEBUG(LOG_INFO, ("pap_rauthnak: rcvd short packet.\n"));
                return;
            }

            msg = (char *)inp;
            PRINTMSG(msg, msglen);
        }
    }

    u->us_clientstate = UPAPCS_BADAUTH;

    UPAPDEBUG(LOG_ERR, ("PAP authentication failed\n"));
    auth_withpeer_fail(u->us_unit, PPP_PAP);
}

/**
 * @brief 组装并发送 Authenticate-Request。
 *
 * @details 按用户名、密码长度计算报文总长，写入 PPP 协议头、code、
 *          自增后的报文 id、长度、用户名和密码，调用 pppWrite() 发送，
 *          然后启动重传定时器、递增发送计数并把客户端状态置为
 *          UPAPCS_AUTHREQ。
 *
 * @param[in,out] u 对应单元的 UPAP 状态。
 */
static void upap_sauthreq(upap_state *u)
{
    uint8_t *outp;
    int      outlen;

    outlen = UPAP_HEADERLEN + 2 * sizeof(uint8_t) + u->us_userlen + u->us_passwdlen;
    outp   = outpacket_buf[u->us_unit];

    MAKEHEADER(outp, PPP_PAP);

    PUTCHAR(UPAP_AUTHREQ, outp);
    PUTCHAR(++u->us_id, outp);
    PUTSHORT(outlen, outp);
    PUTCHAR(u->us_userlen, outp);
    BCOPY(u->us_user, outp, u->us_userlen);
    INCPTR(u->us_userlen, outp);
    PUTCHAR(u->us_passwdlen, outp);
    BCOPY(u->us_passwd, outp, u->us_passwdlen);

    pppWrite(u->us_unit, outpacket_buf[u->us_unit], outlen + PPP_HDRLEN);

    UPAPDEBUG(LOG_INFO, ("pap_sauth: Sent id %d\n", u->us_id));

    TIMEOUT(upap_timeout, u, u->us_timeouttime);
    ++u->us_transmits;
    u->us_clientstate = UPAPCS_AUTHREQ;
}

/**
 * @brief 发送 Authenticate-Ack 或 Authenticate-Nak 响应。
 *
 * @details 按消息长度计算报文总长，依次写入 PPP 协议头、code、id、
 *          长度、消息长度和消息体，最后通过 pppWrite() 发送。
 *
 * @param[in] u      对应单元的 UPAP 状态。
 * @param[in] code   UPAP_AUTHACK 或 UPAP_AUTHNAK。
 * @param[in] id     被响应的请求报文 id。
 * @param[in] msg    可选的提示消息。
 * @param[in] msglen 提示消息长度，可为 0。
 */
static void upap_sresp(upap_state *u, uint8_t code, uint8_t id, char *msg, int msglen)
{
    uint8_t *outp;
    int      outlen;

    outlen = UPAP_HEADERLEN + sizeof(uint8_t) + msglen;
    outp   = outpacket_buf[u->us_unit];
    MAKEHEADER(outp, PPP_PAP);

    PUTCHAR(code, outp);
    PUTCHAR(id, outp);
    PUTSHORT(outlen, outp);
    PUTCHAR(msglen, outp);
    BCOPY(msg, outp, msglen);
    pppWrite(u->us_unit, outpacket_buf[u->us_unit], outlen + PPP_HDRLEN);

    UPAPDEBUG(LOG_INFO, ("pap_sresp: Sent code %d, id %d s=%d\n", code, id, u->us_clientstate));
}

#if PPP_ADDITIONAL_CALLBACKS
static char *upap_codenames[] = {"AuthReq", "AuthAck", "AuthNak"};

/**
 * @brief 打印 PAP 报文内容（调试回调）。
 *
 * @details 当前实现为空，仅把参数标记为未使用并直接返回 0。
 *
 * @param[in] p       报文起始地址。
 * @param[in] plen    报文长度。
 * @param[in] printer 输出回调。
 * @param[in] arg     传给输出回调的上下文。
 *
 * @return 恒为 0。
 */
static int upap_printpkt(uint8_t *p, int plen, void (*printer)(void *, char *, ...), void *arg)
{
    LWIP_UNUSED_ARG(p);
    LWIP_UNUSED_ARG(plen);
    LWIP_UNUSED_ARG(printer);
    LWIP_UNUSED_ARG(arg);
    return 0;
}
#endif /* PPP_ADDITIONAL_CALLBACKS */

#endif /* PAP_SUPPORT */

#endif /* PPP_SUPPORT */
