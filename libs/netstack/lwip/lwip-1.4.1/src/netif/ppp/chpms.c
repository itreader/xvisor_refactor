/**
 * @file chpms.c
 * @brief MS-CHAP（Microsoft 挑战握手认证协议）响应计算实现。
 *
 * @warning THIS CODE HAS NOT BEEN FINISHED! 原 PPPD 代码要求使用 UNIX DES 的
 *          encrypt(3)/setkey(3) 或 libdes 库，而 lwIP 未包含二者，因此
 *          MSCHAP 当前无法工作。
 */
/*****************************************************************************
 * chpms.c - Network MicroSoft Challenge Handshake Authentication Protocol program file.
 *
 * Copyright (c) 2003 by Marc Boucher, Services Informatiques (MBSI) inc.
 * Copyright (c) 1997 by Global Election Systems Inc.  All rights reserved.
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
 * 97-12-08 Guy Lancaster <lancasterg@acm.org>, Global Election Systems Inc.
 *   Original based on BSD chap_ms.c.
 *****************************************************************************/
/*
 * chap_ms.c - Microsoft MS-CHAP compatible implementation.
 *
 * Copyright (c) 1995 Eric Rosenquist, Strata Software Limited.
 * http://www.strataware.com/
 *
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms are permitted
 * provided that the above copyright notice and this paragraph are
 * duplicated in all such forms and that any documentation,
 * advertising materials, and other materials related to such
 * distribution and use acknowledge that the software was developed
 * by Eric Rosenquist.  The name of the author may not be used to
 * endorse or promote products derived from this software without
 * specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED ``AS IS'' AND WITHOUT ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, WITHOUT LIMITATION, THE IMPLIED
 * WARRANTIES OF MERCHANTIBILITY AND FITNESS FOR A PARTICULAR PURPOSE.
 */

/*
 * Modifications by Lauri Pesonen / lpesonen@clinet.fi, april 1997
 *
 *   Implemented LANManager type password response to MS-CHAP challenges.
 *   Now pppd provides both NT style and LANMan style blocks, and the
 *   prefered is set by option "ms-lanman". Default is to use NT.
 *   The hash text (StdText) was taken from Win95 RASAPI32.DLL.
 *
 *   You should also use DOMAIN\\USERNAME as described in README.MSCHAP80
 */

#define USE_CRYPT

#include "lwip/opt.h"

#if PPP_SUPPORT    /* don't build if not configured for use in lwipopts.h */

#if MSCHAP_SUPPORT /* don't build if not configured for use in lwipopts.h */

#include "ppp_impl.h"
#include "pppdebug.h"

#include "md4.h"
#ifndef USE_CRYPT
#include "des.h"
#endif
#include "chap.h"
#include "chpms.h"

#include <string.h>

/*************************/
/*** LOCAL DEFINITIONS ***/
/*************************/

/************************/
/*** LOCAL DATA TYPES ***/
/************************/
typedef struct {
    uint8_t LANManResp[24];
    uint8_t NTResp[24];
    uint8_t UseNT; /* If 1, ignore the LANMan response field */
} MS_ChapResponse;

/* We use MS_CHAP_RESPONSE_LEN, rather than sizeof(MS_ChapResponse),
   in case this struct gets padded. */

/***********************************/
/*** LOCAL FUNCTION DECLARATIONS ***/
/***********************************/

/* XXX Don't know what to do with these. */
extern void setkey(const char *);
extern void encrypt(char *, int);

static void DesEncrypt(uint8_t *, uint8_t *, uint8_t *);
static void MakeKey(uint8_t *, uint8_t *);

#ifdef USE_CRYPT
static void Expand(uint8_t *, uint8_t *);
static void Collapse(uint8_t *, uint8_t *);
#endif

static void ChallengeResponse(
    uint8_t *challenge, /* IN   8 octets */
    uint8_t *pwHash,    /* IN  16 octets */
    uint8_t *response   /* OUT 24 octets */
);
static void    ChapMS_NT(char *rchallenge, int rchallenge_len, char *secret, int secret_len, MS_ChapResponse *response);
static uint8_t Get7Bits(uint8_t *input, int startBit);

/**
 * @brief 由 16 字节密码哈希计算 24 字节 MS-CHAP 响应。
 *
 * @details 将 16 字节 pwHash 放入 21 字节缓冲区（尾部补零），再拆成三个
 *          7 字节 DES 密钥，分别对同一 8 字节 challenge 加密，拼接成
 *          24 字节响应。
 *
 * @param[in]  challenge 8 字节挑战值。
 * @param[in]  pwHash    16 字节密码哈希（NT 或 LANMan）。
 * @param[out] response  24 字节响应缓冲区。
 */
static void ChallengeResponse(
    uint8_t *challenge, /* IN   8 octets */
    uint8_t *pwHash,    /* IN  16 octets */
    uint8_t *response /* OUT 24 octets */)
{
    uint8_t ZPasswordHash[21];

    BZERO(ZPasswordHash, sizeof(ZPasswordHash));
    BCOPY(pwHash, ZPasswordHash, 16);

#if 0
    log_packet(ZPasswordHash, sizeof(ZPasswordHash), "ChallengeResponse - ZPasswordHash", LOG_DEBUG);
#endif

    DesEncrypt(challenge, ZPasswordHash + 0, response + 0);
    DesEncrypt(challenge, ZPasswordHash + 7, response + 8);
    DesEncrypt(challenge, ZPasswordHash + 14, response + 16);

#if 0
    log_packet(response, 24, "ChallengeResponse - response", LOG_DEBUG);
#endif
}

#ifdef USE_CRYPT

/**
 * @brief 用 56 位 DES 密钥加密 8 字节明文。
 *
 * @details 先由 MakeKey() 把 7 字节密钥扩展为带奇偶校验位的 8 字节密钥；
 *          本分支再经 Expand() 转为 64 字节位数组后调用 encrypt(3)，
 *          最后用 Collapse() 还原为 8 字节密文。
 *
 * @param[in]  clear  8 字节明文。
 * @param[in]  key    7 字节 DES 密钥（不含校验位）。
 * @param[out] cipher 8 字节密文缓冲区。
 */
static void DesEncrypt(
    uint8_t *clear, /* IN  8 octets */
    uint8_t *key,   /* IN  7 octets */
    uint8_t *cipher /* OUT 8 octets */)
{
    uint8_t des_key[8];
    uint8_t crypt_key[66];
    uint8_t des_input[66];

    MakeKey(key, des_key);

    Expand(des_key, crypt_key);
    setkey((char *)crypt_key);

#if 0
    CHAPDEBUG(LOG_INFO, ("DesEncrypt: 8 octet input : %02X%02X%02X%02X%02X%02X%02X%02X\n",
                         clear[0], clear[1], clear[2], clear[3], clear[4], clear[5], clear[6], clear[7]));
#endif

    Expand(clear, des_input);
    encrypt((char *)des_input, 0);
    Collapse(des_input, cipher);

#if 0
    CHAPDEBUG(LOG_INFO, ("DesEncrypt: 8 octet output: %02X%02X%02X%02X%02X%02X%02X%02X\n",
                         cipher[0], cipher[1], cipher[2], cipher[3], cipher[4], cipher[5], cipher[6], cipher[7]));
#endif
}

#else /* USE_CRYPT */

/**
 * @brief 用 56 位 DES 密钥加密 8 字节明文。
 *
 * @details 先由 MakeKey() 把 7 字节密钥扩展为带奇偶校验位的 8 字节密钥；
 *          本分支直接调用 libdes 的 des_set_key() 与 des_ecb_encrypt()
 *          完成 ECB 加密。由于文件顶部定义了 USE_CRYPT，此分支当前不参与编译。
 *
 * @param[in]  clear  8 字节明文。
 * @param[in]  key    7 字节 DES 密钥（不含校验位）。
 * @param[out] cipher 8 字节密文缓冲区。
 */
static void DesEncrypt(
    uint8_t *clear, /* IN  8 octets */
    uint8_t *key,   /* IN  7 octets */
    uint8_t *cipher /* OUT 8 octets */)
{
    des_cblock       des_key;
    des_key_schedule key_schedule;

    MakeKey(key, des_key);

    des_set_key(&des_key, key_schedule);

#if 0
    CHAPDEBUG(LOG_INFO, ("DesEncrypt: 8 octet input : %02X%02X%02X%02X%02X%02X%02X%02X\n",
                         clear[0], clear[1], clear[2], clear[3], clear[4], clear[5], clear[6], clear[7]));
#endif

    des_ecb_encrypt((des_cblock *)clear, (des_cblock *)cipher, key_schedule, 1);

#if 0
    CHAPDEBUG(LOG_INFO, ("DesEncrypt: 8 octet output: %02X%02X%02X%02X%02X%02X%02X%02X\n",
                         cipher[0], cipher[1], cipher[2], cipher[3], cipher[4], cipher[5], cipher[6], cipher[7]));
#endif
}

#endif /* USE_CRYPT */

/**
 * @brief 从位流中提取 7 位密钥片段。
 *
 * @details 从 input 的第 startBit 位开始取 7 位，结果放在返回值的高 7 位，
 *          最低位清零，供 MakeKey() 组装带校验位的 DES 密钥。
 *
 * @param[in] input    密钥字节流。
 * @param[in] startBit 起始位偏移。
 *
 * @return 高 7 位有效的密钥片段。
 */
static uint8_t Get7Bits(uint8_t *input, int startBit)
{
    register uint32_t word;

    word = (unsigned)input[startBit / 8] << 8;
    word |= (unsigned)input[startBit / 8 + 1];

    word >>= 15 - (startBit % 8 + 7);

    return word & 0xFE;
}

#ifdef USE_CRYPT

/**
 * @brief 将 8 字节密钥展开为 64 个位字节。
 *
 * @details 每个输入字节按高位到低位拆成 8 个取值为 0/1 的字节，输出共
 *          64 字节，以适配 encrypt(3)/setkey(3) 的位数组接口；每个字节的
 *          最低位会被 setkey() 忽略。
 *
 * @param[in]  in  8 字节输入。
 * @param[out] out 64 字节位数组。
 */
static void Expand(uint8_t *in, uint8_t *out)
{
    int j, c;
    int i;

    for (i = 0; i < 64; in++) {
        c = *in;

        for (j = 7; j >= 0; j--) {
            *out++ = (c >> j) & 01;
        }

        i += 8;
    }
}

/**
 * @brief 将 64 个位字节压缩回 8 字节。
 *
 * @details 每 8 个 0/1 字节按高位到低位重新组合为一个字节，是 Expand()
 *          的逆操作，用于把 encrypt(3) 的输出还原为密文。
 *
 * @param[in]  in  64 字节位数组。
 * @param[out] out 8 字节输出。
 */
static void Collapse(uint8_t *in, uint8_t *out)
{
    int      j;
    int      i;
    uint32_t c;

    for (i = 0; i < 64; i += 8, out++) {
        c = 0;

        for (j = 7; j >= 0; j--, in++) {
            c |= *in << j;
        }

        *out = c & 0xff;
    }
}
#endif

/**
 * @brief 将 56 位 DES 密钥扩展为 64 位带校验位的密钥。
 *
 * @details 按 0、7、14、…、49 的位偏移调用 Get7Bits() 取出 8 个 7 位片段，
 *          组成 8 字节密钥；非 USE_CRYPT 分支还会调用 des_set_odd_parity()
 *          设置奇校验位。
 *
 * @param[in]  key     7 字节、56 位密钥（缺少校验位）。
 * @param[out] des_key 8 字节、64 位密钥（含校验位）。
 */
static void MakeKey(
    uint8_t *key, /* IN  56 bit DES key missing parity bits */
    uint8_t *des_key /* OUT 64 bit DES key with parity bits added */)
{
    des_key[0] = Get7Bits(key, 0);
    des_key[1] = Get7Bits(key, 7);
    des_key[2] = Get7Bits(key, 14);
    des_key[3] = Get7Bits(key, 21);
    des_key[4] = Get7Bits(key, 28);
    des_key[5] = Get7Bits(key, 35);
    des_key[6] = Get7Bits(key, 42);
    des_key[7] = Get7Bits(key, 49);

#ifndef USE_CRYPT
    des_set_odd_parity((des_cblock *)des_key);
#endif

#if 0
    CHAPDEBUG(LOG_INFO, ("MakeKey: 56-bit input : %02X%02X%02X%02X%02X%02X%02X\n",
                         key[0], key[1], key[2], key[3], key[4], key[5], key[6]));
    CHAPDEBUG(LOG_INFO, ("MakeKey: 64-bit output: %02X%02X%02X%02X%02X%02X%02X%02X\n",
                         des_key[0], des_key[1], des_key[2], des_key[3], des_key[4], des_key[5], des_key[6], des_key[7]));
#endif
}

/**
 * @brief 计算 MS-CHAP 的 NT 风格响应。
 *
 * @details 将 secret 逐字符扩展为 Unicode（低字节为原字符、高字节补零），
 *          用 MD4 计算密码哈希，必要时按主机字节序调用 MDreverse() 调整
 *          字节序，最后由 ChallengeResponse() 生成 24 字节 NTResp。
 *
 * @param[in]  rchallenge     8 字节挑战值。
 * @param[in]  rchallenge_len 挑战值长度，本实现未使用。
 * @param[in]  secret         明文密码。
 * @param[in]  secret_len     密码字节数。
 * @param[out] response       保存 NTResp 的响应结构。
 */
static void ChapMS_NT(char *rchallenge, int rchallenge_len, char *secret, int secret_len, MS_ChapResponse *response)
{
    int        i;
    MDstruct   md4Context;
    uint8_t    unicodePassword[MAX_NT_PASSWORD * 2];
    static int low_byte_first = -1;

    LWIP_UNUSED_ARG(rchallenge_len);

    /* Initialize the Unicode version of the secret (== password). */
    /* This implicitly supports 8-bit ISO8859/1 characters. */
    BZERO(unicodePassword, sizeof(unicodePassword));

    for (i = 0; i < secret_len; i++) {
        unicodePassword[i * 2] = (uint8_t)secret[i];
    }

    MDbegin(&md4Context);
    MDupdate(&md4Context, unicodePassword, secret_len * 2 * 8); /* Unicode is 2 bytes/char, *8 for bit count */

    if (low_byte_first == -1) {
        low_byte_first = (PP_HTONS((unsigned short int)1) != 1);
    }

    if (low_byte_first == 0) {
        /* @todo: arg type - uint64_t* or u_int* ? */
        MDreverse((uint32_t *)&md4Context); /*  sfb 961105 */
    }

    MDupdate(&md4Context, NULL, 0);         /* Tell MD4 we're done */

    ChallengeResponse((uint8_t *)rchallenge, (uint8_t *)md4Context.buffer, response->NTResp);
}

#ifdef MSLANMAN
static uint8_t *StdText = (uint8_t *)"KGS!@#$%"; /* key from rasapi32.dll */

/**
 * @brief 计算 MS-CHAP 的 LANManager 风格响应。
 *
 * @details 将密码逐字符转为大写（LANMan 密码不区分大小写），以固定字符串
 *          "KGS!@#$%" 为 DES 明文、密码前 14 字节为密钥计算 16 字节哈希，
 *          再由 ChallengeResponse() 生成 24 字节 LANManResp。
 *
 * @param[in]  rchallenge     8 字节挑战值。
 * @param[in]  rchallenge_len 挑战值长度，本实现未使用。
 * @param[in]  secret         明文密码。
 * @param[in]  secret_len     密码字节数。
 * @param[out] response       保存 LANManResp 的响应结构。
 */
static void ChapMS_LANMan(char *rchallenge, int rchallenge_len, char *secret, int secret_len, MS_ChapResponse *response)
{
    int     i;
    uint8_t UcasePassword[MAX_NT_PASSWORD]; /* max is actually 14 */
    uint8_t PasswordHash[16];

    /* LANMan password is case insensitive */
    BZERO(UcasePassword, sizeof(UcasePassword));

    for (i = 0; i < secret_len; i++) {
        UcasePassword[i] = (uint8_t)toupper(secret[i]);
    }

    DesEncrypt(StdText, UcasePassword + 0, PasswordHash + 0);
    DesEncrypt(StdText, UcasePassword + 7, PasswordHash + 8);
    ChallengeResponse(rchallenge, PasswordHash, response->LANManResp);
}
#endif

/**
 * @brief 生成 MS-CHAP 响应并写入 CHAP 状态。
 *
 * @details 清零响应结构后总是计算 NT 响应；启用 MSLANMAN 时同时计算
 *          LANMan 响应，并根据全局 ms_lanman 选项设置 UseNT 标志。最终把
 *          49 字节 MS_ChapResponse 复制到 cstate->response。
 *
 * @param[in,out] cstate         CHAP 状态，response/resp_length 被更新。
 * @param[in]     rchallenge     8 字节挑战值。
 * @param[in]     rchallenge_len 挑战值长度。
 * @param[in]     secret         明文密码。
 * @param[in]     secret_len     密码字节数。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void ChapMS(chap_state *cstate, char *rchallenge, int rchallenge_len, char *secret, int secret_len)
{
    MS_ChapResponse response;
#ifdef MSLANMAN
    extern int ms_lanman;
#endif

#if 0
    CHAPDEBUG(LOG_INFO, ("ChapMS: secret is '%.*s'\n", secret_len, secret));
#endif
    BZERO(&response, sizeof(response));

    /* Calculate both always */
    ChapMS_NT(rchallenge, rchallenge_len, secret, secret_len, &response);

#ifdef MSLANMAN
    ChapMS_LANMan(rchallenge, rchallenge_len, secret, secret_len, &response);

    /* prefered method is set by option  */
    response.UseNT = !ms_lanman;
#else
    response.UseNT = 1;
#endif

    BCOPY(&response, cstate->response, MS_CHAP_RESPONSE_LEN);
    cstate->resp_length = MS_CHAP_RESPONSE_LEN;
}

#endif /* MSCHAP_SUPPORT */

#endif /* PPP_SUPPORT */
