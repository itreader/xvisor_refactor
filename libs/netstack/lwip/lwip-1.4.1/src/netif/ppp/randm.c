/**
 * @file randm.c
 * @brief PPP 随机数生成器（随机池与伪随机接口）实现。
 *
 *****************************************************************************
 * randm.c - Random number generator program file.
 *
 * Copyright (c) 2003 by Marc Boucher, Services Informatiques (MBSI) inc.
 * Copyright (c) 1998 by Global Election Systems Inc.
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
 * 98-06-03 Guy Lancaster <lancasterg@acm.org>, Global Election Systems Inc.
 *   Extracted from avos.
 *****************************************************************************/

#include "lwip/opt.h"

#if PPP_SUPPORT /* don't build if not configured for use in lwipopts.h */

#include "md5.h"
#include "randm.h"

#include "ppp_impl.h"
#include "pppdebug.h"

#include <string.h>

#if MD5_SUPPORT       /* this module depends on MD5 */
#define RANDPOOLSZ 16 /* Bytes stored in the pool of randomness. */

/*****************************/
/*** LOCAL DATA STRUCTURES ***/
/*****************************/
static char randPool[RANDPOOLSZ]; /* Pool of randomness. */
static long randCount = 0;        /* Pseudo-random incrementer */

/***********************************/
/*** PUBLIC FUNCTION DEFINITIONS ***/
/***********************************/
/**
 * @brief 初始化随机数生成器。
 *
 * @details 上电阶段可用的系统熵很少，这里调用 avChurnRand(NULL, 0)
 *          把当前系统状态混入随机池；此后每次随机事件都会继续补充熵。
 */
void avRandomInit()
{
    avChurnRand(NULL, 0);
}

/**
 * @brief 将新随机数据或系统噪声混入随机池。
 *
 * @details 以随机池当前内容和 randData 为输入计算 MD5，并把 16 字节摘要
 *          写回 randPool。randData 为 NULL 时改用函数内的 sysData 占位结构，
 *          该结构目前没有包含任何真实熵源字段。
 *
 * @param[in] randData 新的随机数据，可为 NULL。
 * @param[in] randLen  randData 的字节数，randData 为 NULL 时忽略。
 */
void avChurnRand(char *randData, u32_t randLen)
{
    MD5_CTX md5;

    /* LWIP_DEBUGF(LOG_INFO, ("churnRand: %u@%P\n", randLen, randData)); */
    MD5Init(&md5);
    MD5Update(&md5, (uint8_t *)randPool, sizeof(randPool));

    if (randData) {
        MD5Update(&md5, (uint8_t *)randData, randLen);
    } else {
        struct {
            /* INCLUDE fields for any system sources of randomness */
            char foobar;
        } sysData;

        /* Load sysData fields here. */
        MD5Update(&md5, (uint8_t *)&sysData, sizeof(sysData));
    }

    MD5Final((uint8_t *)randPool, &md5);
    /*  LWIP_DEBUGF(LOG_INFO, ("churnRand: -> 0\n")); */
}

/**
 * @brief 从随机池生成指定长度的随机数据。
 *
 * @details 每轮最多输出 RANDPOOLSZ 字节，以 MD5(randPool || randCount)
 *          计算一块输出并递增 randCount；当调用速度快于熵注入速度时，
 *          输出会退化为伪随机序列。
 *
 * @param[out] buf    接收随机数据的缓冲区。
 * @param[in]  bufLen 需要生成的字节数。
 */
void avGenRand(char *buf, u32_t bufLen)
{
    MD5_CTX md5;
    uint8_t tmp[16];
    u32_t   n;

    while (bufLen > 0) {
        n = LWIP_MIN(bufLen, RANDPOOLSZ);
        MD5Init(&md5);
        MD5Update(&md5, (uint8_t *)randPool, sizeof(randPool));
        MD5Update(&md5, (uint8_t *)&randCount, sizeof(randCount));
        MD5Final(tmp, &md5);
        randCount++;
        MEMCPY(buf, tmp, n);
        buf += n;
        bufLen -= n;
    }
}

/**
 * @brief 返回一个 32 位随机数。
 *
 * @return 由 avGenRand() 填充的 32 位随机值。
 */
u32_t avRandom()
{
    u32_t newRand;

    avGenRand((char *)&newRand, sizeof(newRand));

    return newRand;
}

#else /* MD5_SUPPORT */

/*****************************/
/*** LOCAL DATA STRUCTURES ***/
/*****************************/
static int   avRandomized = 0; /* Set when truely randomized. */
static u32_t avRandomSeed = 0; /* Seed used for random number generation. */

/***********************************/
/*** PUBLIC FUNCTION DEFINITIONS ***/
/***********************************/
/**
 * @brief 初始化伪随机数发生器的种子。
 *
 * @details 当前实现通过 sys_jiffies() 累积种子，再调用 srand() 初始化
 *          C 库随机数发生器；基于实时钟、空闲计数和硬件节拍计数的
 *          采集代码仍保留在 #if 0 分支中，未参与编译。
 */
void avRandomInit()
{
#if 0
    /* Get a pointer into the last 4 bytes of clockBuf. */
    u32_t *lptr1 = (u32_t *)((char *)&clockBuf[3]);

    /*
     * Initialize our seed using the real-time clock, the idle
     * counter, the millisecond timer, and the hardware timer
     * tick counter.  The real-time clock and the hardware
     * tick counter are the best sources of randomness but
     * since the tick counter is only 16 bit (and truncated
     * at that), the idle counter and millisecond timer
     * (which may be small values) are added to help
     * randomize the lower 16 bits of the seed.
     */
    readClk();
    avRandomSeed += *(u32_t *)clockBuf + *lptr1 + OSIdleCtr
                    + ppp_mtime() + ((u32_t)TM1 << 16) + TM1;
#else
    avRandomSeed += sys_jiffies(); /* XXX */
#endif

    /* Initialize the Borland random number generator. */
    srand((unsigned)avRandomSeed);
}

/**
 * @brief 在随机事件发生时更新随机种子。
 *
 * @details 首次调用时置位 avRandomized 并调用 avRandomInit() 建立种子；
 *          之后把两次 sys_jiffies() 的差值累加到 avRandomSeed。原先使用
 *          TM1 的混合公式已被注释停用。
 */
void avRandomize(void)
{
    static u32_t last_jiffies;

    if (!avRandomized) {
        avRandomized = !0;
        avRandomInit();
        /* The initialization function also updates the seed. */
    } else {
        /* avRandomSeed += (avRandomSeed << 16) + TM1; */
        avRandomSeed += (sys_jiffies() - last_jiffies); /* XXX */
    }

    last_jiffies = sys_jiffies();
}

/**
 * @brief 返回一个 32 位伪随机数。
 *
 * @details 将两次 rand() 调用拼接为 32 位值，再叠加由随机事件维护的
 *          avRandomSeed，以降低输出可预测性。
 *
 * @return 32 位随机数。
 */
u32_t avRandom()
{
    return ((((u32_t)rand() << 16) + rand()) + avRandomSeed);
}

#endif /* MD5_SUPPORT */

#endif /* PPP_SUPPORT */
