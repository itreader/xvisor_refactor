/**
 * @file chap.c
 * @brief CHAP（挑战握手认证协议）客户端与服务器状态机实现。
 *
 * @warning THIS HAS NEVER BEEN FINISHED：本实现源自 BSD pppd，部分认证
 *          路径（如 MS-CHAP）仍不完整。
 */
/*****************************************************************************
 * chap.c - Network Challenge Handshake Authentication Protocol program file.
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
 * 97-12-04 Guy Lancaster <lancasterg@acm.org>, Global Election Systems Inc.
 *   Original based on BSD chap.c.
 *****************************************************************************/
/*
 * chap.c - Challenge Handshake Authentication Protocol.
 *
 * Copyright (c) 1993 The Australian National University.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms are permitted
 * provided that the above copyright notice and this paragraph are
 * duplicated in all such forms and that any documentation,
 * advertising materials, and other materials related to such
 * distribution and use acknowledge that the software was developed
 * by the Australian National University.  The name of the University
 * may not be used to endorse or promote products derived from this
 * software without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED ``AS IS'' AND WITHOUT ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, WITHOUT LIMITATION, THE IMPLIED
 * WARRANTIES OF MERCHANTIBILITY AND FITNESS FOR A PARTICULAR PURPOSE.
 *
 * Copyright (c) 1991 Gregory M. Christy.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms are permitted
 * provided that the above copyright notice and this paragraph are
 * duplicated in all such forms and that any documentation,
 * advertising materials, and other materials related to such
 * distribution and use acknowledge that the software was developed
 * by Gregory M. Christy.  The name of the author may not be used to
 * endorse or promote products derived from this software without
 * specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED ``AS IS'' AND WITHOUT ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, WITHOUT LIMITATION, THE IMPLIED
 * WARRANTIES OF MERCHANTIBILITY AND FITNESS FOR A PARTICULAR PURPOSE.
 */

#include "lwip/opt.h"

#if PPP_SUPPORT  /* don't build if not configured for use in lwipopts.h */

#if CHAP_SUPPORT /* don't build if not configured for use in lwipopts.h */

#include "ppp_impl.h"
#include "pppdebug.h"

#include "auth.h"
#include "chap.h"
#include "chpms.h"
#include "magic.h"
#include "md5.h"
#include "randm.h"

#include <string.h>

#if 0  /* UNUSED */
/*
 * Command-line options.
 */
static option_t chap_option_list[] = {
    {   "chap-restart", o_int, &chap[0].timeouttime,
        "Set timeout for CHAP"
    },
    {   "chap-max-challenge", o_int, &chap[0].max_transmits,
        "Set max #xmits for challenge"
    },
    {   "chap-interval", o_int, &chap[0].chal_interval,
        "Set interval for rechallenge"
    },
#ifdef MSLANMAN
    {   "ms-lanman", o_bool, &ms_lanman,
        "Use LanMan passwd when using MS-CHAP", 1
    },
#endif
    { NULL }
};
#endif /* UNUSED */

/*
 * Protocol entry points.
 */
static void ChapInit(int);
static void ChapLowerUp(int);
static void ChapLowerDown(int);
static void ChapInput(int, uint8_t *, int);
static void ChapProtocolReject(int);
#if PPP_ADDITIONAL_CALLBACKS
static int ChapPrintPkt(uint8_t *, int, void (*)(void *, char *, ...), void *);
#endif

struct protent chap_protent = {
    PPP_CHAP,
    ChapInit,
    ChapInput,
    ChapProtocolReject,
    ChapLowerUp,
    ChapLowerDown,
    NULL,
    NULL,
#if PPP_ADDITIONAL_CALLBACKS
    ChapPrintPkt,
    NULL,
#endif /* PPP_ADDITIONAL_CALLBACKS */
    1,
    "CHAP",
#if PPP_ADDITIONAL_CALLBACKS
    NULL,
    NULL,
    NULL
#endif                    /* PPP_ADDITIONAL_CALLBACKS */
};

chap_state chap[NUM_PPP]; /* CHAP state; one for each unit */

static void ChapChallengeTimeout(void *);
static void ChapResponseTimeout(void *);
static void ChapReceiveChallenge(chap_state *, uint8_t *, uint8_t, int);
static void ChapRechallenge(void *);
static void ChapReceiveResponse(chap_state *, uint8_t *, int, int);
static void ChapReceiveSuccess(chap_state *cstate, uint8_t *inp, uint8_t id, int len);
static void ChapReceiveFailure(chap_state *cstate, uint8_t *inp, uint8_t id, int len);
static void ChapSendStatus(chap_state *, int);
static void ChapSendChallenge(chap_state *);
static void ChapSendResponse(chap_state *);
static void ChapGenChallenge(chap_state *);

/**
 * @brief 初始化一个 CHAP 单元。
 *
 * @details 整体清零 chap_state，设置单元号、把客户端/服务器状态置为
 *          CHAPCS_INITIAL/CHAPSS_INITIAL，并恢复默认超时与最大重传次数；
 *          随机数发生器由 magic 模块负责初始化。
 *
 * @param[in] unit PPP 单元号，用于索引 chap[] 状态数组。
 */
static void ChapInit(int unit)
{
    chap_state *cstate = &chap[unit];

    BZERO(cstate, sizeof(*cstate));
    cstate->unit          = unit;
    cstate->clientstate   = CHAPCS_INITIAL;
    cstate->serverstate   = CHAPSS_INITIAL;
    cstate->timeouttime   = CHAP_DEFTIMEOUT;
    cstate->max_transmits = CHAP_DEFTRANSMITS;
    /* random number generator is initialized in magic_init */
}

/**
 * @brief 以客户端身份启动 CHAP 认证。
 *
 * @details 保存本端名称和摘要类型；底层未就绪时置 CHAPCS_PENDING 等待
 *          后续 lowerup，否则置 CHAPCS_LISTEN，等待对端发送 Challenge
 *          后由 ChapReceiveChallenge() 生成响应。
 *
 * @param[in] unit     PPP 单元号。
 * @param[in] our_name 本端名称，用于查找共享密钥。
 * @param[in] digest   协商的摘要算法类型。
 */
void ChapAuthWithPeer(int unit, char *our_name, uint8_t digest)
{
    chap_state *cstate = &chap[unit];

    cstate->resp_name  = our_name;
    cstate->resp_type  = digest;

    if (cstate->clientstate == CHAPCS_INITIAL || cstate->clientstate == CHAPCS_PENDING) {
        /* lower layer isn't up - wait until later */
        cstate->clientstate = CHAPCS_PENDING;
        return;
    }

    /*
     * We get here as a result of LCP coming up.
     * So even if CHAP was open before, we will
     * have to re-authenticate ourselves.
     */
    cstate->clientstate = CHAPCS_LISTEN;
}

/**
 * @brief 以服务器身份启动 CHAP 认证。
 *
 * @details 保存本端名称和摘要类型；底层未就绪时置 CHAPSS_PENDING 等待
 *          后续 lowerup，否则立即生成并发送 Challenge，把服务器状态置为
 *          CHAPSS_INITIAL_CHAL。
 *
 * @param[in] unit     PPP 单元号。
 * @param[in] our_name 本端名称，用于查找共享密钥。
 * @param[in] digest   协商的摘要算法类型。
 */
void ChapAuthPeer(int unit, char *our_name, uint8_t digest)
{
    chap_state *cstate = &chap[unit];

    cstate->chal_name  = our_name;
    cstate->chal_type  = digest;

    if (cstate->serverstate == CHAPSS_INITIAL || cstate->serverstate == CHAPSS_PENDING) {
        /* lower layer isn't up - wait until later */
        cstate->serverstate = CHAPSS_PENDING;
        return;
    }

    ChapGenChallenge(cstate);
    ChapSendChallenge(cstate); /* crank it up dude! */
    cstate->serverstate = CHAPSS_INITIAL_CHAL;
}

/**
 * @brief Challenge 重传定时器回调。
 *
 * @details 仅在 CHAPSS_INITIAL_CHAL 或 CHAPSS_RECHALLENGE 状态有效；
 *          当发送次数达到 max_transmits 时置 CHAPSS_BADAUTH 并调用
 *          auth_peer_fail()，否则重新发送 Challenge 并重启定时器。
 *
 * @param[in] arg 指向对应 chap_state 的指针。
 */
static void ChapChallengeTimeout(void *arg)
{
    chap_state *cstate = (chap_state *)arg;

    /* if we aren't sending challenges, don't worry.  then again we */
    /* probably shouldn't be here either */
    if (cstate->serverstate != CHAPSS_INITIAL_CHAL && cstate->serverstate != CHAPSS_RECHALLENGE) {
        return;
    }

    if (cstate->chal_transmits >= cstate->max_transmits) {
        /* give up on peer */
        CHAPDEBUG(LOG_ERR, ("Peer failed to respond to CHAP challenge\n"));
        cstate->serverstate = CHAPSS_BADAUTH;
        auth_peer_fail(cstate->unit, PPP_CHAP);
        return;
    }

    ChapSendChallenge(cstate); /* Re-send challenge */
}

/**
 * @brief Response 重传定时器回调。
 *
 * @details 仅在 CHAPCS_RESPONSE 状态有效，调用 ChapSendResponse() 重发
 *          响应；该函数会重新启动定时器。
 *
 * @param[in] arg 指向对应 chap_state 的指针。
 */
static void ChapResponseTimeout(void *arg)
{
    chap_state *cstate = (chap_state *)arg;

    /* if we aren't sending a response, don't worry. */
    if (cstate->clientstate != CHAPCS_RESPONSE) {
        return;
    }

    ChapSendResponse(cstate); /* re-send response */
}

/**
 * @brief 周期性重新挑战对端的定时器回调。
 *
 * @details 仅在 CHAPSS_OPEN 状态有效：生成新的 Challenge 并发送，随后把
 *          服务器状态置为 CHAPSS_RECHALLENGE，等待对端重新响应。
 *
 * @param[in] arg 指向对应 chap_state 的指针。
 */
static void ChapRechallenge(void *arg)
{
    chap_state *cstate = (chap_state *)arg;

    /* if we aren't sending a response, don't worry. */
    if (cstate->serverstate != CHAPSS_OPEN) {
        return;
    }

    ChapGenChallenge(cstate);
    ChapSendChallenge(cstate);
    cstate->serverstate = CHAPSS_RECHALLENGE;
}

/**
 * @brief 通知 CHAP 底层链路已就绪。
 *
 * @details 客户端：CHAPCS_INITIAL 转为 CHAPCS_CLOSED，CHAPCS_PENDING 转为
 *          CHAPCS_LISTEN。服务器：CHAPSS_INITIAL 转为 CHAPSS_CLOSED，
 *          CHAPSS_PENDING 则生成并发送 Challenge，进入 CHAPSS_INITIAL_CHAL。
 *
 * @param[in] unit PPP 单元号。
 */
static void ChapLowerUp(int unit)
{
    chap_state *cstate = &chap[unit];

    if (cstate->clientstate == CHAPCS_INITIAL) {
        cstate->clientstate = CHAPCS_CLOSED;
    } else if (cstate->clientstate == CHAPCS_PENDING) {
        cstate->clientstate = CHAPCS_LISTEN;
    }

    if (cstate->serverstate == CHAPSS_INITIAL) {
        cstate->serverstate = CHAPSS_CLOSED;
    } else if (cstate->serverstate == CHAPSS_PENDING) {
        ChapGenChallenge(cstate);
        ChapSendChallenge(cstate);
        cstate->serverstate = CHAPSS_INITIAL_CHAL;
    }
}

/**
 * @brief 通知 CHAP 底层链路已关闭。
 *
 * @details 按当前状态取消 Challenge 重传定时器、重挑战定时器或 Response
 *          重传定时器，然后把客户端和服务器状态都复位为 INITIAL。
 *
 * @param[in] unit PPP 单元号。
 */
static void ChapLowerDown(int unit)
{
    chap_state *cstate = &chap[unit];

    /* Timeout(s) pending?  Cancel if so. */
    if (cstate->serverstate == CHAPSS_INITIAL_CHAL || cstate->serverstate == CHAPSS_RECHALLENGE) {
        UNTIMEOUT(ChapChallengeTimeout, cstate);
    } else if (cstate->serverstate == CHAPSS_OPEN && cstate->chal_interval != 0) {
        UNTIMEOUT(ChapRechallenge, cstate);
    }

    if (cstate->clientstate == CHAPCS_RESPONSE) {
        UNTIMEOUT(ChapResponseTimeout, cstate);
    }

    cstate->clientstate = CHAPCS_INITIAL;
    cstate->serverstate = CHAPSS_INITIAL;
}

/**
 * @brief 处理对端发来的 Protocol-Reject。
 *
 * @details 服务器不处于 INITIAL/CLOSED 时调用 auth_peer_fail()；客户端
 *          不处于 INITIAL/CLOSED 时调用 auth_withpeer_fail()；最后执行
 *          ChapLowerDown() 关闭 CHAP 并复位状态。
 *
 * @param[in] unit PPP 单元号。
 */
static void ChapProtocolReject(int unit)
{
    chap_state *cstate = &chap[unit];

    if (cstate->serverstate != CHAPSS_INITIAL && cstate->serverstate != CHAPSS_CLOSED) {
        auth_peer_fail(unit, PPP_CHAP);
    }

    if (cstate->clientstate != CHAPCS_INITIAL && cstate->clientstate != CHAPCS_CLOSED) {
        auth_withpeer_fail(unit, PPP_CHAP); /* lwip: just sets the PPP error code on this unit to PPPERR_AUTHFAIL */
    }

    ChapLowerDown(unit);                    /* shutdown chap */
}

/**
 * @brief 解析并分发收到的 CHAP 报文。
 *
 * @details 校验报文头（code、id、length）完整且声明长度不超过实际接收
 *          长度，然后按 code 分派给 Challenge、Response、Success、Failure
 *          处理函数；未知 code 仅记录警告后丢弃。
 *
 * @param[in] unit       PPP 单元号。
 * @param[in] inpacket   报文起始地址。
 * @param[in] packet_len 报文总长度。
 */
static void ChapInput(int unit, uint8_t *inpacket, int packet_len)
{
    chap_state *cstate = &chap[unit];
    uint8_t    *inp;
    uint8_t     code, id;
    int         len;

    /*
     * Parse header (code, id and length).
     * If packet too short, drop it.
     */
    inp = inpacket;

    if (packet_len < CHAP_HEADERLEN) {
        CHAPDEBUG(LOG_INFO, ("ChapInput: rcvd short header.\n"));
        return;
    }

    GETCHAR(code, inp);
    GETCHAR(id, inp);
    GETSHORT(len, inp);

    if (len < CHAP_HEADERLEN) {
        CHAPDEBUG(LOG_INFO, ("ChapInput: rcvd illegal length.\n"));
        return;
    }

    if (len > packet_len) {
        CHAPDEBUG(LOG_INFO, ("ChapInput: rcvd short packet.\n"));
        return;
    }

    len -= CHAP_HEADERLEN;

    /*
     * Action depends on code (as in fact it usually does :-).
     */
    switch (code) {
        case CHAP_CHALLENGE:
            ChapReceiveChallenge(cstate, inp, id, len);
            break;

        case CHAP_RESPONSE:
            ChapReceiveResponse(cstate, inp, id, len);
            break;

        case CHAP_FAILURE:
            ChapReceiveFailure(cstate, inp, id, len);
            break;

        case CHAP_SUCCESS:
            ChapReceiveSuccess(cstate, inp, id, len);
            break;

        default: /* Need code reject? */
            CHAPDEBUG(LOG_WARNING, ("Unknown CHAP code (%d) received.\n", code));
            break;
    }
}

/**
 * @brief 客户端处理 Challenge 并生成 Response。
 *
 * @details 状态为 CLOSED/PENDING 时忽略；解析 challenge 长度、内容和名称，
 *          必要时用配置的 remote_name 覆盖名称，按本端/对端名查找共享密钥；
 *          然后按协商的摘要类型计算响应（MD5 为 MD5(id || secret ||
 *          challenge)，MS-CHAP 交给 ChapMS()），清零密钥副本后发送 Response。
 *
 * @param[in,out] cstate 对应单元的 CHAP 状态。
 * @param[in]     inp    指向 challenge 长度字段的报文指针。
 * @param[in]     id     挑战报文 id，用作响应 id。
 * @param[in]     len    报文净荷长度。
 */
static void ChapReceiveChallenge(chap_state *cstate, uint8_t *inp, uint8_t id, int len)
{
    int      rchallenge_len;
    uint8_t *rchallenge;
    int      secret_len;
    char     secret[MAXSECRETLEN];
    char     rhostname[256];
    MD5_CTX  mdContext;
    uint8_t  hash[MD5_SIGNATURE_SIZE];

    CHAPDEBUG(LOG_INFO, ("ChapReceiveChallenge: Rcvd id %d.\n", id));

    if (cstate->clientstate == CHAPCS_CLOSED || cstate->clientstate == CHAPCS_PENDING) {
        CHAPDEBUG(LOG_INFO, ("ChapReceiveChallenge: in state %d\n", cstate->clientstate));
        return;
    }

    if (len < 2) {
        CHAPDEBUG(LOG_INFO, ("ChapReceiveChallenge: rcvd short packet.\n"));
        return;
    }

    GETCHAR(rchallenge_len, inp);
    len -= sizeof(uint8_t) + rchallenge_len; /* now name field length */

    if (len < 0) {
        CHAPDEBUG(LOG_INFO, ("ChapReceiveChallenge: rcvd short packet.\n"));
        return;
    }

    rchallenge = inp;
    INCPTR(rchallenge_len, inp);

    if (len >= (int)sizeof(rhostname)) {
        len = sizeof(rhostname) - 1;
    }

    BCOPY(inp, rhostname, len);
    rhostname[len] = '\000';

    CHAPDEBUG(LOG_INFO, ("ChapReceiveChallenge: received name field '%s'\n", rhostname));

    /* Microsoft doesn't send their name back in the PPP packet */
    if (ppp_settings.remote_name[0] != 0 && (ppp_settings.explicit_remote || rhostname[0] == 0)) {
        strncpy(rhostname, ppp_settings.remote_name, sizeof(rhostname));
        rhostname[sizeof(rhostname) - 1] = 0;
        CHAPDEBUG(LOG_INFO, ("ChapReceiveChallenge: using '%s' as remote name\n", rhostname));
    }

    /* get secret for authenticating ourselves with the specified host */
    if (!get_secret(cstate->unit, cstate->resp_name, rhostname, secret, &secret_len, 0)) {
        secret_len = 0; /* assume null secret if can't find one */
        CHAPDEBUG(LOG_WARNING, ("No CHAP secret found for authenticating us to %s\n", rhostname));
    }

    /* cancel response send timeout if necessary */
    if (cstate->clientstate == CHAPCS_RESPONSE) {
        UNTIMEOUT(ChapResponseTimeout, cstate);
    }

    cstate->resp_id        = id;
    cstate->resp_transmits = 0;

    /*  generate MD based on negotiated type */
    switch (cstate->resp_type) {

        case CHAP_DIGEST_MD5:
            MD5Init(&mdContext);
            MD5Update(&mdContext, &cstate->resp_id, 1);
            MD5Update(&mdContext, (uint8_t *)secret, secret_len);
            MD5Update(&mdContext, rchallenge, rchallenge_len);
            MD5Final(hash, &mdContext);
            BCOPY(hash, cstate->response, MD5_SIGNATURE_SIZE);
            cstate->resp_length = MD5_SIGNATURE_SIZE;
            break;

#if MSCHAP_SUPPORT

        case CHAP_MICROSOFT:
            ChapMS(cstate, rchallenge, rchallenge_len, secret, secret_len);
            break;
#endif

        default:
            CHAPDEBUG(LOG_INFO, ("unknown digest type %d\n", cstate->resp_type));
            return;
    }

    BZERO(secret, sizeof(secret));
    ChapSendResponse(cstate);
}

/**
 * @brief 服务器处理 Response 并校验对端身份。
 *
 * @details 状态为 CLOSED/PENDING 或 id 与最近 Challenge 不匹配时忽略；
 *          OPEN/BADAUTH 状态下重发与首次相同的 Success/Failure。其余情况
 *          解析摘要和名称，查找共享密钥并按 chal_type 重新计算摘要比较，
 *          随后发送状态：成功则置 CHAPSS_OPEN、按需启动重挑战定时器并
 *          调用 auth_peer_success()，失败则置 CHAPSS_BADAUTH 并
 *          auth_peer_fail()。
 *
 * @param[in,out] cstate 对应单元的 CHAP 状态。
 * @param[in]     inp    指向摘要长度字段的报文指针。
 * @param[in]     id     响应报文 id，必须等于 chal_id。
 * @param[in]     len    报文净荷长度。
 */
static void ChapReceiveResponse(chap_state *cstate, uint8_t *inp, int id, int len)
{
    uint8_t *remmd, remmd_len;
    int      secret_len, old_state;
    int      code;
    char     rhostname[256];
    MD5_CTX  mdContext;
    char     secret[MAXSECRETLEN];
    uint8_t  hash[MD5_SIGNATURE_SIZE];

    CHAPDEBUG(LOG_INFO, ("ChapReceiveResponse: Rcvd id %d.\n", id));

    if (cstate->serverstate == CHAPSS_CLOSED || cstate->serverstate == CHAPSS_PENDING) {
        CHAPDEBUG(LOG_INFO, ("ChapReceiveResponse: in state %d\n", cstate->serverstate));
        return;
    }

    if (id != cstate->chal_id) {
        return; /* doesn't match ID of last challenge */
    }

    /*
     * If we have received a duplicate or bogus Response,
     * we have to send the same answer (Success/Failure)
     * as we did for the first Response we saw.
     */
    if (cstate->serverstate == CHAPSS_OPEN) {
        ChapSendStatus(cstate, CHAP_SUCCESS);
        return;
    }

    if (cstate->serverstate == CHAPSS_BADAUTH) {
        ChapSendStatus(cstate, CHAP_FAILURE);
        return;
    }

    if (len < 2) {
        CHAPDEBUG(LOG_INFO, ("ChapReceiveResponse: rcvd short packet.\n"));
        return;
    }

    GETCHAR(remmd_len, inp); /* get length of MD */
    remmd = inp;             /* get pointer to MD */
    INCPTR(remmd_len, inp);

    len -= sizeof(uint8_t) + remmd_len;

    if (len < 0) {
        CHAPDEBUG(LOG_INFO, ("ChapReceiveResponse: rcvd short packet.\n"));
        return;
    }

    UNTIMEOUT(ChapChallengeTimeout, cstate);

    if (len >= (int)sizeof(rhostname)) {
        len = sizeof(rhostname) - 1;
    }

    BCOPY(inp, rhostname, len);
    rhostname[len] = '\000';

    CHAPDEBUG(LOG_INFO, ("ChapReceiveResponse: received name field: %s\n", rhostname));

    /*
     * Get secret for authenticating them with us,
     * do the hash ourselves, and compare the result.
     */
    code = CHAP_FAILURE;

    if (!get_secret(cstate->unit, rhostname, cstate->chal_name, secret, &secret_len, 1)) {
        CHAPDEBUG(LOG_WARNING, ("No CHAP secret found for authenticating %s\n", rhostname));
    } else {
        /*  generate MD based on negotiated type */
        switch (cstate->chal_type) {

            case CHAP_DIGEST_MD5: /* only MD5 is defined for now */
                if (remmd_len != MD5_SIGNATURE_SIZE) {
                    break;        /* it's not even the right length */
                }

                MD5Init(&mdContext);
                MD5Update(&mdContext, &cstate->chal_id, 1);
                MD5Update(&mdContext, (uint8_t *)secret, secret_len);
                MD5Update(&mdContext, cstate->challenge, cstate->chal_len);
                MD5Final(hash, &mdContext);

                /* compare local and remote MDs and send the appropriate status */
                if (memcmp(hash, remmd, MD5_SIGNATURE_SIZE) == 0) {
                    code = CHAP_SUCCESS; /* they are the same! */
                }

                break;

            default:
                CHAPDEBUG(LOG_INFO, ("unknown digest type %d\n", cstate->chal_type));
        }
    }

    BZERO(secret, sizeof(secret));
    ChapSendStatus(cstate, code);

    if (code == CHAP_SUCCESS) {
        old_state           = cstate->serverstate;
        cstate->serverstate = CHAPSS_OPEN;

        if (old_state == CHAPSS_INITIAL_CHAL) {
            auth_peer_success(cstate->unit, PPP_CHAP, rhostname, len);
        }

        if (cstate->chal_interval != 0) {
            TIMEOUT(ChapRechallenge, cstate, cstate->chal_interval);
        }
    } else {
        CHAPDEBUG(LOG_ERR, ("CHAP peer authentication failed\n"));
        cstate->serverstate = CHAPSS_BADAUTH;
        auth_peer_fail(cstate->unit, PPP_CHAP);
    }
}

/**
 * @brief 客户端处理认证成功报文。
 *
 * @details 已处于 CHAPCS_OPEN 时视为重复响应直接返回；仅在
 *          CHAPCS_RESPONSE 状态处理：取消重传定时器、打印可选消息、
 *          把状态置为 CHAPCS_OPEN 并调用 auth_withpeer_success()。
 *
 * @param[in,out] cstate 对应单元的 CHAP 状态。
 * @param[in]     inp    消息内容指针。
 * @param[in]     id     报文 id，本实现未使用。
 * @param[in]     len    消息长度。
 */
static void ChapReceiveSuccess(chap_state *cstate, uint8_t *inp, uint8_t id, int len)
{
    LWIP_UNUSED_ARG(id);
    LWIP_UNUSED_ARG(inp);

    CHAPDEBUG(LOG_INFO, ("ChapReceiveSuccess: Rcvd id %d.\n", id));

    if (cstate->clientstate == CHAPCS_OPEN) {
        /* presumably an answer to a duplicate response */
        return;
    }

    if (cstate->clientstate != CHAPCS_RESPONSE) {
        /* don't know what this is */
        CHAPDEBUG(LOG_INFO, ("ChapReceiveSuccess: in state %d\n", cstate->clientstate));
        return;
    }

    UNTIMEOUT(ChapResponseTimeout, cstate);

    /*
     * Print message.
     */
    if (len > 0) {
        PRINTMSG(inp, len);
    }

    cstate->clientstate = CHAPCS_OPEN;

    auth_withpeer_success(cstate->unit, PPP_CHAP);
}

/**
 * @brief 客户端处理认证失败报文。
 *
 * @details 仅在 CHAPCS_RESPONSE 状态处理：取消重传定时器、打印可选消息，
 *          并调用 auth_withpeer_fail() 通知上层认证失败。
 *
 * @param[in,out] cstate 对应单元的 CHAP 状态。
 * @param[in]     inp    消息内容指针。
 * @param[in]     id     报文 id，本实现未使用。
 * @param[in]     len    消息长度。
 */
static void ChapReceiveFailure(chap_state *cstate, uint8_t *inp, uint8_t id, int len)
{
    LWIP_UNUSED_ARG(id);
    LWIP_UNUSED_ARG(inp);

    CHAPDEBUG(LOG_INFO, ("ChapReceiveFailure: Rcvd id %d.\n", id));

    if (cstate->clientstate != CHAPCS_RESPONSE) {
        /* don't know what this is */
        CHAPDEBUG(LOG_INFO, ("ChapReceiveFailure: in state %d\n", cstate->clientstate));
        return;
    }

    UNTIMEOUT(ChapResponseTimeout, cstate);

    /*
     * Print message.
     */
    if (len > 0) {
        PRINTMSG(inp, len);
    }

    CHAPDEBUG(LOG_ERR, ("CHAP authentication failed\n"));
    auth_withpeer_fail(cstate->unit, PPP_CHAP); /* lwip: just sets the PPP error code on this unit to PPPERR_AUTHFAIL */
}

/**
 * @brief 组装并发送 CHAP Challenge。
 *
 * @details 写入 PPP 协议头、code、chal_id 和报文长度，随后写入 challenge
 *          长度、challenge 内容以及本端名称；发送完成后启动 Challenge
 *          重传定时器并递增发送计数。
 *
 * @param[in,out] cstate 对应单元的 CHAP 状态。
 */
static void ChapSendChallenge(chap_state *cstate)
{
    uint8_t *outp;
    int      chal_len, name_len;
    int      outlen;

    chal_len = cstate->chal_len;
    name_len = (int)strlen(cstate->chal_name);
    outlen   = CHAP_HEADERLEN + sizeof(uint8_t) + chal_len + name_len;
    outp     = outpacket_buf[cstate->unit];

    MAKEHEADER(outp, PPP_CHAP); /* paste in a CHAP header */

    PUTCHAR(CHAP_CHALLENGE, outp);
    PUTCHAR(cstate->chal_id, outp);
    PUTSHORT(outlen, outp);

    PUTCHAR(chal_len, outp); /* put length of challenge */
    BCOPY(cstate->challenge, outp, chal_len);
    INCPTR(chal_len, outp);

    BCOPY(cstate->chal_name, outp, name_len); /* append hostname */

    pppWrite(cstate->unit, outpacket_buf[cstate->unit], outlen + PPP_HDRLEN);

    CHAPDEBUG(LOG_INFO, ("ChapSendChallenge: Sent id %d.\n", cstate->chal_id));

    TIMEOUT(ChapChallengeTimeout, cstate, cstate->timeouttime);
    ++cstate->chal_transmits;
}

/**
 * @brief 发送 CHAP Success 或 Failure 状态报文。
 *
 * @details 根据 code 选择固定提示消息（成功为 "Welcome!"，失败为
 *          "I don't like you.  Go 'way."），写入协议头、code、chal_id、
 *          长度和消息体后通过 pppWrite() 发送。
 *
 * @param[in] cstate 对应单元的 CHAP 状态。
 * @param[in] code   CHAP_SUCCESS 或 CHAP_FAILURE。
 */
static void ChapSendStatus(chap_state *cstate, int code)
{
    uint8_t *outp;
    int      outlen, msglen;
    char     msg[256]; /* @todo: this can be a char*, no strcpy needed */

    if (code == CHAP_SUCCESS) {
        strcpy(msg, "Welcome!");
    } else {
        strcpy(msg, "I don't like you.  Go 'way.");
    }

    msglen = (int)strlen(msg);

    outlen = CHAP_HEADERLEN + msglen;
    outp   = outpacket_buf[cstate->unit];

    MAKEHEADER(outp, PPP_CHAP); /* paste in a header */

    PUTCHAR(code, outp);
    PUTCHAR(cstate->chal_id, outp);
    PUTSHORT(outlen, outp);
    BCOPY(msg, outp, msglen);
    pppWrite(cstate->unit, outpacket_buf[cstate->unit], outlen + PPP_HDRLEN);

    CHAPDEBUG(LOG_INFO, ("ChapSendStatus: Sent code %d, id %d.\n", code, cstate->chal_id));
}

/**
 * @brief 生成随机 Challenge 并初始化发送参数。
 *
 * @details 用 magic() 计算 32~63 字节的随机长度，保存到 chal_len；把自增
 *          后的 id 作为 chal_id，复位发送计数，再用 magic() 逐字节填充
 *          challenge 缓冲区。
 *
 * @note LWIP_ASSERT 的提示文本为 "chal_len <= 0xff"，实际比较条件却是
 *       chal_len <= 0xffff，且随后被强制转换为 uint8_t；提示与判断不一致，
 *       属代码现状，本批仅登记不改。
 *
 * @param[in,out] cstate 对应单元的 CHAP 状态。
 */
static void ChapGenChallenge(chap_state *cstate)
{
    int      chal_len;
    uint8_t *ptr = cstate->challenge;
    int      i;

    /* pick a random challenge length between MIN_CHALLENGE_LENGTH and
       MAX_CHALLENGE_LENGTH */
    chal_len = (unsigned)((((magic() >> 16) * (MAX_CHALLENGE_LENGTH - MIN_CHALLENGE_LENGTH)) >> 16) + MIN_CHALLENGE_LENGTH);
    LWIP_ASSERT("chal_len <= 0xff", chal_len <= 0xffff);
    cstate->chal_len       = (uint8_t)chal_len;
    cstate->chal_id        = ++cstate->id;
    cstate->chal_transmits = 0;

    /* generate a random string */
    for (i = 0; i < chal_len; i++) {
        *ptr++ = (char)(magic() & 0xff);
    }
}

/*
 * ChapSendResponse - send a response packet with values as specified
 * in *cstate.
 */
/**
 * @brief 组装并发送 CHAP Response。
 *
 * @details 写入协议头、code、resp_id、报文长度、摘要长度与摘要内容，再
 *          追加本端名称后通过 pppWrite() 发送；随后把客户端状态置为
 *          CHAPCS_RESPONSE、启动重传定时器并递增发送计数。
 *
 * @param[in,out] cstate 对应单元的 CHAP 状态。
 */
static void ChapSendResponse(chap_state *cstate)
{
    uint8_t *outp;
    int      outlen, md_len, name_len;

    md_len   = cstate->resp_length;
    name_len = (int)strlen(cstate->resp_name);
    outlen   = CHAP_HEADERLEN + sizeof(uint8_t) + md_len + name_len;
    outp     = outpacket_buf[cstate->unit];

    MAKEHEADER(outp, PPP_CHAP);

    PUTCHAR(CHAP_RESPONSE, outp);             /* we are a response */
    PUTCHAR(cstate->resp_id, outp);           /* copy id from challenge packet */
    PUTSHORT(outlen, outp);                   /* packet length */

    PUTCHAR(md_len, outp);                    /* length of MD */
    BCOPY(cstate->response, outp, md_len);    /* copy MD to buffer */
    INCPTR(md_len, outp);

    BCOPY(cstate->resp_name, outp, name_len); /* append our name */

    /* send the packet */
    pppWrite(cstate->unit, outpacket_buf[cstate->unit], outlen + PPP_HDRLEN);

    cstate->clientstate = CHAPCS_RESPONSE;
    TIMEOUT(ChapResponseTimeout, cstate, cstate->timeouttime);
    ++cstate->resp_transmits;
}

#if PPP_ADDITIONAL_CALLBACKS
static char *ChapCodenames[] = {"Challenge", "Response", "Success", "Failure"};

/**
 * @brief 打印 CHAP 报文内容（调试回调）。
 *
 * @details 先校验报文头长度，再打印 code 名称和 id；Challenge/Response
 *          打印摘要的十六进制内容和名称，Success/Failure 打印消息文本，
 *          未知 code 则打印原始字节。
 *
 * @param[in] p       报文起始地址。
 * @param[in] plen    报文长度。
 * @param[in] printer 输出回调。
 * @param[in] arg     传给输出回调的上下文。
 *
 * @return 报文总长度；头部非法时返回 0。
 */
static int ChapPrintPkt(uint8_t *p, int plen, void (*printer)(void *, char *, ...), void *arg)
{
    int     code, id, len;
    int     clen, nlen;
    uint8_t x;

    if (plen < CHAP_HEADERLEN) {
        return 0;
    }

    GETCHAR(code, p);
    GETCHAR(id, p);
    GETSHORT(len, p);

    if (len < CHAP_HEADERLEN || len > plen) {
        return 0;
    }

    if (code >= 1 && code <= sizeof(ChapCodenames) / sizeof(char *)) {
        printer(arg, " %s", ChapCodenames[code - 1]);
    } else {
        printer(arg, " code=0x%x", code);
    }

    printer(arg, " id=0x%x", id);
    len -= CHAP_HEADERLEN;

    switch (code) {
        case CHAP_CHALLENGE:
        case CHAP_RESPONSE:
            if (len < 1) {
                break;
            }

            clen = p[0];

            if (len < clen + 1) {
                break;
            }

            ++p;
            nlen = len - clen - 1;
            printer(arg, " <");

            for (; clen > 0; --clen) {
                GETCHAR(x, p);
                printer(arg, "%.2x", x);
            }

            printer(arg, ">, name = %.*Z", nlen, p);
            break;

        case CHAP_FAILURE:
        case CHAP_SUCCESS:
            printer(arg, " %.*Z", len, p);
            break;

        default:
            /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (clen = len; clen > 0; --clen) {
                GETCHAR(x, p);
                printer(arg, " %.2x", x);
            }
    }

    return len + CHAP_HEADERLEN;
}
#endif /* PPP_ADDITIONAL_CALLBACKS */

#endif /* CHAP_SUPPORT */

#endif /* PPP_SUPPORT */
