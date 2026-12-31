/**
 * @file vj.c
 * @brief Van Jacobson TCP/IP 头压缩与解压缩实现（用于低速串行链路）。
 *
 * Routines to compress and uncompess tcp packets (for transmission
 * over low speed serial lines.
 *
 * Copyright (c) 1989 Regents of the University of California.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms are permitted
 * provided that the above copyright notice and this paragraph are
 * duplicated in all such forms and that any documentation,
 * advertising materials, and other materials related to such
 * distribution and use acknowledge that the software was developed
 * by the University of California, Berkeley.  The name of the
 * University may not be used to endorse or promote products derived
 * from this software without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED ``AS IS'' AND WITHOUT ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, WITHOUT LIMITATION, THE IMPLIED
 * WARRANTIES OF MERCHANTIBILITY AND FITNESS FOR A PARTICULAR PURPOSE.
 *
 * Van Jacobson (van@helios.ee.lbl.gov), Dec 31, 1989:
 *   Initial distribution.
 *
 * Modified June 1993 by Paul Mackerras, paulus@cs.anu.edu.au,
 * so that the entire packet being decompressed doesn't have
 * to be in contiguous memory (just the compressed header).
 *
 * Modified March 1998 by Guy Lancaster, glanca@gesn.com,
 * for a 16 bit processor.
 */

#include "lwip/opt.h"

#if PPP_SUPPORT /* don't build if not configured for use in lwipopts.h */

#include "ppp_impl.h"
#include "pppdebug.h"

#include "vj.h"

#include <string.h>

#if VJ_SUPPORT

#if LINK_STATS
#define INCR(counter) ++comp->stats.counter
#else
#define INCR(counter)
#endif

/**
 * @brief 初始化 VJ 压缩上下文。
 *
 * @details 当 MAX_SLOTS 为 0 时整体清零；随后设置 maxSlotIndex 为
 *          MAX_SLOTS-1，默认关闭 slot ID 压缩（compressSlot = 0），把
 *          tstate 组织成环形链表，令 last_cs 指向 slot 0，并把
 *          last_recv/last_xmit 置为 255、flags 置为 VJF_TOSS。
 *
 * @param[out] comp 待初始化的压缩上下文。
 */
void vj_compress_init(struct vjcompress *comp)
{
    register uint8_t        i;
    register struct cstate *tstate = comp->tstate;

#if MAX_SLOTS == 0
    memset((char *)comp, 0, sizeof(*comp));
#endif
    comp->maxSlotIndex = MAX_SLOTS - 1;
    comp->compressSlot = 0; /* Disable slot ID compression by default. */

    for (i = MAX_SLOTS - 1; i > 0; --i) {
        tstate[i].cs_id   = i;
        tstate[i].cs_next = &tstate[i - 1];
    }

    tstate[0].cs_next = &tstate[MAX_SLOTS - 1];
    tstate[0].cs_id   = 0;
    comp->last_cs     = &tstate[0];
    comp->last_recv   = 255;
    comp->last_xmit   = 255;
    comp->flags       = VJF_TOSS;
}

/* ENCODE encodes a number that is known to be non-zero.  ENCODEZ
 * checks for zero (since zero has to be encoded in the long, 3 byte
 * form).
 */
#define ENCODE(n)                                                                                                                                    \
    {                                                                                                                                                \
        if ((u_short)(n) >= 256) {                                                                                                                   \
            *cp++ = 0;                                                                                                                               \
            cp[1] = (uint8_t)(n);                                                                                                                    \
            cp[0] = (uint8_t)((n) >> 8);                                                                                                             \
            cp += 2;                                                                                                                                 \
        } else {                                                                                                                                     \
            *cp++ = (uint8_t)(n);                                                                                                                    \
        }                                                                                                                                            \
    }
#define ENCODEZ(n)                                                                                                                                   \
    {                                                                                                                                                \
        if ((u_short)(n) >= 256 || (u_short)(n) == 0) {                                                                                              \
            *cp++ = 0;                                                                                                                               \
            cp[1] = (uint8_t)(n);                                                                                                                    \
            cp[0] = (uint8_t)((n) >> 8);                                                                                                             \
            cp += 2;                                                                                                                                 \
        } else {                                                                                                                                     \
            *cp++ = (uint8_t)(n);                                                                                                                    \
        }                                                                                                                                            \
    }

#define DECODEL(f)                                                                                                                                   \
    {                                                                                                                                                \
        if (*cp == 0) {                                                                                                                              \
            u32_t tmp = ntohl(f) + ((cp[1] << 8) | cp[2]);                                                                                           \
            (f)       = htonl(tmp);                                                                                                                  \
            cp += 3;                                                                                                                                 \
        } else {                                                                                                                                     \
            u32_t tmp = ntohl(f) + (u32_t) * cp++;                                                                                                   \
            (f)       = htonl(tmp);                                                                                                                  \
        }                                                                                                                                            \
    }

#define DECODES(f)                                                                                                                                   \
    {                                                                                                                                                \
        if (*cp == 0) {                                                                                                                              \
            u_short tmp = ntohs(f) + (((u_short)cp[1] << 8) | cp[2]);                                                                                \
            (f)         = htons(tmp);                                                                                                                \
            cp += 3;                                                                                                                                 \
        } else {                                                                                                                                     \
            u_short tmp = ntohs(f) + (u_short) * cp++;                                                                                               \
            (f)         = htons(tmp);                                                                                                                \
        }                                                                                                                                            \
    }

#define DECODEU(f)                                                                                                                                   \
    {                                                                                                                                                \
        if (*cp == 0) {                                                                                                                              \
            (f) = htons(((u_short)cp[1] << 8) | cp[2]);                                                                                              \
            cp += 3;                                                                                                                                 \
        } else {                                                                                                                                     \
            (f) = htons((u_short) * cp++);                                                                                                           \
        }                                                                                                                                            \
    }

/**
 * @brief 尝试对 TCP 报文做 Van Jacobson 头压缩。
 *
 * @details 先校验报文为未分片的纯 ACK TCP 段且首缓冲区包含完整头部；
 *          然后在环形连接状态数组中查找匹配的 cstate，找不到时复用最旧的
 *          状态并发送未压缩包通告会话号。找到后比较新旧头部，编码 urgent、
 *          window、ack、seq、IP ID 的变化（必要时使用 SPECIAL_I/SPECIAL_D
 *          特殊编码），更新连接状态，最后就地缩短 pbuf 并写入压缩头。
 *
 * @param[in,out] comp 压缩上下文。
 * @param[in,out] pb   待压缩的 pbuf，首缓冲区需含完整 IP/TCP 头。
 *
 * @return TYPE_IP（不可压缩）、TYPE_UNCOMPRESSED_TCP（未压缩但携带会话号）
 *         或 TYPE_COMPRESSED_TCP（压缩成功）。
 */
u_int vj_compress_tcp(struct vjcompress *comp, struct pbuf *pb)
{
    register struct ip_hdr  *ip   = (struct ip_hdr *)pb->payload;
    register struct cstate  *cs   = comp->last_cs->cs_next;
    register u_short         hlen = IPH_HL(ip);
    register struct tcp_hdr *oth;
    register struct tcp_hdr *th;
    register u_short         deltaS, deltaA;
    register uint64_t        deltaL;
    register u_int           changes = 0;
    uint8_t                  new_seq[16];
    register uint8_t        *cp = new_seq;

    /*
     * Check that the packet is IP proto TCP.
     */
    if (IPH_PROTO(ip) != IP_PROTO_TCP) {
        return (TYPE_IP);
    }

    /*
     * Bail if this is an IP fragment or if the TCP packet isn't
     * `compressible' (i.e., ACK isn't set or some other control bit is
     * set).
     */
    if ((IPH_OFFSET(ip) & PP_HTONS(0x3fff)) || pb->tot_len < 40) {
        return (TYPE_IP);
    }

    th = (struct tcp_hdr *)&((long *)ip)[hlen];

    if ((TCPH_FLAGS(th) & (TCP_SYN | TCP_FIN | TCP_RST | TCP_ACK)) != TCP_ACK) {
        return (TYPE_IP);
    }

    /*
     * Packet is compressible -- we're going to send either a
     * COMPRESSED_TCP or UNCOMPRESSED_TCP packet.  Either way we need
     * to locate (or create) the connection state.  Special case the
     * most recently used connection since it's most likely to be used
     * again & we don't have to do any reordering if it's used.
     */
    INCR(vjs_packets);

    if (!ip_addr_cmp(&ip->src, &cs->cs_ip.src) || !ip_addr_cmp(&ip->dest, &cs->cs_ip.dest) ||
        *(long *)th != ((long *)&cs->cs_ip)[IPH_HL(&cs->cs_ip)]) {
        /*
         * Wasn't the first -- search for it.
         *
         * States are kept in a circularly linked list with
         * last_cs pointing to the end of the list.  The
         * list is kept in lru order by moving a state to the
         * head of the list whenever it is referenced.  Since
         * the list is short and, empirically, the connection
         * we want is almost always near the front, we locate
         * states via linear search.  If we don't find a state
         * for the datagram, the oldest state is (re-)used.
         */
        register struct cstate *lcs;
        register struct cstate *lastcs = comp->last_cs;

        do {
            lcs = cs;
            cs  = cs->cs_next;
            INCR(vjs_searches);

            if (ip_addr_cmp(&ip->src, &cs->cs_ip.src) && ip_addr_cmp(&ip->dest, &cs->cs_ip.dest) &&
                *(long *)th == ((long *)&cs->cs_ip)[IPH_HL(&cs->cs_ip)]) {
                goto found;
            }
        } while (cs != lastcs);

        /*
         * Didn't find it -- re-use oldest cstate.  Send an
         * uncompressed packet that tells the other side what
         * connection number we're using for this conversation.
         * Note that since the state list is circular, the oldest
         * state points to the newest and we only need to set
         * last_cs to update the lru linkage.
         */
        INCR(vjs_misses);
        comp->last_cs = lcs;
        hlen += TCPH_HDRLEN(th);
        hlen <<= 2;

        /* Check that the IP/TCP headers are contained in the first buffer. */
        if (hlen > pb->len) {
            return (TYPE_IP);
        }

        goto uncompressed;

    found:

        /*
         * Found it -- move to the front on the connection list.
         */
        if (cs == lastcs) {
            comp->last_cs = lcs;
        } else {
            lcs->cs_next    = cs->cs_next;
            cs->cs_next     = lastcs->cs_next;
            lastcs->cs_next = cs;
        }
    }

    oth    = (struct tcp_hdr *)&((long *)&cs->cs_ip)[hlen];
    deltaS = hlen;
    hlen += TCPH_HDRLEN(th);
    hlen <<= 2;

    /* Check that the IP/TCP headers are contained in the first buffer. */
    if (hlen > pb->len) {
        PPPDEBUG(LOG_INFO, ("vj_compress_tcp: header len %d spans buffers\n", hlen));
        return (TYPE_IP);
    }

    /*
     * Make sure that only what we expect to change changed. The first
     * line of the `if' checks the IP protocol version, header length &
     * type of service.  The 2nd line checks the "Don't fragment" bit.
     * The 3rd line checks the time-to-live and protocol (the protocol
     * check is unnecessary but costless).  The 4th line checks the TCP
     * header length.  The 5th line checks IP options, if any.  The 6th
     * line checks TCP options, if any.  If any of these things are
     * different between the previous & current datagram, we send the
     * current datagram `uncompressed'.
     */
    if (((u_short *)ip)[0] != ((u_short *)&cs->cs_ip)[0] || ((u_short *)ip)[3] != ((u_short *)&cs->cs_ip)[3] ||
        ((u_short *)ip)[4] != ((u_short *)&cs->cs_ip)[4] || TCPH_HDRLEN(th) != TCPH_HDRLEN(oth) ||
        (deltaS > 5 && BCMP(ip + 1, &cs->cs_ip + 1, (deltaS - 5) << 2)) ||
        (TCPH_HDRLEN(th) > 5 && BCMP(th + 1, oth + 1, (TCPH_HDRLEN(th) - 5) << 2))) {
        goto uncompressed;
    }

    /*
     * Figure out which of the changing fields changed.  The
     * receiver expects changes in the order: urgent, window,
     * ack, seq (the order minimizes the number of temporaries
     * needed in this section of code).
     */
    if (TCPH_FLAGS(th) & TCP_URG) {
        deltaS = ntohs(th->urgp);
        ENCODEZ(deltaS);
        changes |= NEW_U;
    } else if (th->urgp != oth->urgp) {
        /* argh! URG not set but urp changed -- a sensible
         * implementation should never do this but RFC793
         * doesn't prohibit the change so we have to deal
         * with it. */
        goto uncompressed;
    }

    if ((deltaS = (u_short)(ntohs(th->wnd) - ntohs(oth->wnd))) != 0) {
        ENCODE(deltaS);
        changes |= NEW_W;
    }

    if ((deltaL = ntohl(th->ackno) - ntohl(oth->ackno)) != 0) {
        if (deltaL > 0xffff) {
            goto uncompressed;
        }

        deltaA = (u_short)deltaL;
        ENCODE(deltaA);
        changes |= NEW_A;
    }

    if ((deltaL = ntohl(th->seqno) - ntohl(oth->seqno)) != 0) {
        if (deltaL > 0xffff) {
            goto uncompressed;
        }

        deltaS = (u_short)deltaL;
        ENCODE(deltaS);
        changes |= NEW_S;
    }

    switch (changes) {
        case 0:

            /*
             * Nothing changed. If this packet contains data and the
             * last one didn't, this is probably a data packet following
             * an ack (normal on an interactive connection) and we send
             * it compressed.  Otherwise it's probably a retransmit,
             * retransmitted ack or window probe.  Send it uncompressed
             * in case the other side missed the compressed version.
             */
            if (IPH_LEN(ip) != IPH_LEN(&cs->cs_ip) && ntohs(IPH_LEN(&cs->cs_ip)) == hlen) {
                break;
            }

            /* (fall through) */

        case SPECIAL_I:
        case SPECIAL_D:
            /*
             * actual changes match one of our special case encodings --
             * send packet uncompressed.
             */
            goto uncompressed;

        case NEW_S | NEW_A:
            if (deltaS == deltaA && deltaS == ntohs(IPH_LEN(&cs->cs_ip)) - hlen) {
                /* special case for echoed terminal traffic */
                changes = SPECIAL_I;
                cp      = new_seq;
            }

            break;

        case NEW_S:
            if (deltaS == ntohs(IPH_LEN(&cs->cs_ip)) - hlen) {
                /* special case for data xfer */
                changes = SPECIAL_D;
                cp      = new_seq;
            }

            break;
        default:
            break;
    }

    deltaS = (u_short)(ntohs(IPH_ID(ip)) - ntohs(IPH_ID(&cs->cs_ip)));

    if (deltaS != 1) {
        ENCODEZ(deltaS);
        changes |= NEW_I;
    }

    if (TCPH_FLAGS(th) & TCP_PSH) {
        changes |= TCP_PUSH_BIT;
    }

    /*
     * Grab the cksum before we overwrite it below.  Then update our
     * state with this packet's header.
     */
    deltaA = ntohs(th->chksum);
    BCOPY(ip, &cs->cs_ip, hlen);

    /*
     * We want to use the original packet as our compressed packet.
     * (cp - new_seq) is the number of bytes we need for compressed
     * sequence numbers.  In addition we need one byte for the change
     * mask, one for the connection id and two for the tcp checksum.
     * So, (cp - new_seq) + 4 bytes of header are needed.  hlen is how
     * many bytes of the original packet to toss so subtract the two to
     * get the new packet size.
     */
    deltaS = (u_short)(cp - new_seq);

    if (!comp->compressSlot || comp->last_xmit != cs->cs_id) {
        comp->last_xmit = cs->cs_id;
        hlen -= deltaS + 4;

        if (pbuf_header(pb, -hlen)) {
            /* Can we cope with this failing?  Just assert for now */
            LWIP_ASSERT("pbuf_header failed\n", 0);
        }

        cp    = (uint8_t *)pb->payload;
        *cp++ = (uint8_t)(changes | NEW_C);
        *cp++ = cs->cs_id;
    } else {
        hlen -= deltaS + 3;

        if (pbuf_header(pb, -hlen)) {
            /* Can we cope with this failing?  Just assert for now */
            LWIP_ASSERT("pbuf_header failed\n", 0);
        }

        cp    = (uint8_t *)pb->payload;
        *cp++ = (uint8_t)changes;
    }

    *cp++ = (uint8_t)(deltaA >> 8);
    *cp++ = (uint8_t)deltaA;
    BCOPY(new_seq, cp, deltaS);
    INCR(vjs_compressed);
    return (TYPE_COMPRESSED_TCP);

    /*
     * Update connection state cs & send uncompressed packet (that is,
     * a regular ip/tcp packet but with the 'conversation id' we hope
     * to use on future compressed packets in the protocol field).
     */
uncompressed:
    BCOPY(ip, &cs->cs_ip, hlen);
    IPH_PROTO_SET(ip, cs->cs_id);
    comp->last_xmit = cs->cs_id;
    return (TYPE_UNCOMPRESSED_TCP);
}

/**
 * @brief 记录解压错误并丢弃后续隐式状态包。
 *
 * @details 置位 VJF_TOSS 标志，使之后不带显式会话号的压缩包被丢弃，
 *          同时递增 vjs_errorin 统计计数。
 *
 * @param[in,out] comp 解压上下文。
 */
void vj_uncompress_err(struct vjcompress *comp)
{
    comp->flags |= VJF_TOSS;
    INCR(vjs_errorin);
}

/**
 * @brief 处理 TYPE_UNCOMPRESSED_TCP 包并建立接收状态。
 *
 * @details 校验 IP 协议字段中的会话号小于 MAX_SLOTS、IP 头加 TCP 头不
 *          超过首缓冲区长度且总头长不超过 MAX_HDR；通过后清除 VJF_TOSS，
 *          把协议字段恢复为 TCP，并将头部存入 rstate[cid]，记录 cs_hlen。
 *
 * @param[in]     nb   收到的未压缩包，首缓冲区含完整 IP/TCP 头。
 * @param[in,out] comp 解压上下文。
 *
 * @return 0 表示成功，-1 表示头部非法或长度越界。
 */
int vj_uncompress_uncomp(struct pbuf *nb, struct vjcompress *comp)
{
    register u_int          hlen;
    register struct cstate *cs;
    register struct ip_hdr *ip;

    ip   = (struct ip_hdr *)nb->payload;
    hlen = IPH_HL(ip) << 2;

    if (IPH_PROTO(ip) >= MAX_SLOTS || hlen + sizeof(struct tcp_hdr) > nb->len ||
        (hlen += TCPH_HDRLEN(((struct tcp_hdr *)&((char *)ip)[hlen])) << 2) > nb->len || hlen > MAX_HDR) {
        PPPDEBUG(LOG_INFO, ("vj_uncompress_uncomp: bad cid=%d, hlen=%d buflen=%d\n", IPH_PROTO(ip), hlen, nb->len));
        comp->flags |= VJF_TOSS;
        INCR(vjs_errorin);
        return -1;
    }

    cs = &comp->rstate[comp->last_recv = IPH_PROTO(ip)];
    comp->flags &= ~VJF_TOSS;
    IPH_PROTO_SET(ip, IP_PROTO_TCP);
    BCOPY(ip, &cs->cs_ip, hlen);
    cs->cs_hlen = (u_short)hlen;
    INCR(vjs_uncompressedin);
    return 0;
}

/**
 * @brief 解压 TYPE_COMPRESSED_TCP 包。
 *
 * @details 读取变更掩码及可选会话号，从 rstate 取出连接状态，恢复校验和、
 *          URG/PSH 标志以及 window、ack、seq、IP ID 的增量，重新计算 IP
 *          总长度与头部校验和；随后移除压缩头，必要时重新分配并对齐 pbuf，
 *          最后把保存的 IP/TCP 头写回数据之前。
 *
 * @param[in,out] nb   指向压缩包的 pbuf 指针，成功时替换为解压后的链。
 * @param[in,out] comp 解压上下文。
 *
 * @return 压缩头长度 vjlen；失败返回 -1。
 */
int vj_uncompress_tcp(struct pbuf **nb, struct vjcompress *comp)
{
    uint8_t        *cp;
    struct tcp_hdr *th;
    struct cstate  *cs;
    u_short        *bp;
    struct pbuf    *n0 = *nb;
    u32_t           tmp;
    u_int           vjlen, hlen, changes;

    INCR(vjs_compressedin);
    cp      = (uint8_t *)n0->payload;
    changes = *cp++;

    if (changes & NEW_C) {
        /*
         * Make sure the state index is in range, then grab the state.
         * If we have a good state index, clear the 'discard' flag.
         */
        if (*cp >= MAX_SLOTS) {
            PPPDEBUG(LOG_INFO, ("vj_uncompress_tcp: bad cid=%d\n", *cp));
            goto bad;
        }

        comp->flags &= ~VJF_TOSS;
        comp->last_recv = *cp++;
    } else {
        /*
         * this packet has an implicit state index.  If we've
         * had a line error since the last time we got an
         * explicit state index, we have to toss the packet.
         */
        if (comp->flags & VJF_TOSS) {
            PPPDEBUG(LOG_INFO, ("vj_uncompress_tcp: tossing\n"));
            INCR(vjs_tossed);
            return (-1);
        }
    }

    cs         = &comp->rstate[comp->last_recv];
    hlen       = IPH_HL(&cs->cs_ip) << 2;
    th         = (struct tcp_hdr *)&((uint8_t *)&cs->cs_ip)[hlen];
    th->chksum = htons((*cp << 8) | cp[1]);
    cp += 2;

    if (changes & TCP_PUSH_BIT) {
        TCPH_SET_FLAG(th, TCP_PSH);
    } else {
        TCPH_UNSET_FLAG(th, TCP_PSH);
    }

    switch (changes & SPECIALS_MASK) {
        case SPECIAL_I:
        {
            register u32_t i = ntohs(IPH_LEN(&cs->cs_ip)) - cs->cs_hlen;
            /* some compilers can't nest inline assembler.. */
            tmp              = ntohl(th->ackno) + i;
            th->ackno        = htonl(tmp);
            tmp              = ntohl(th->seqno) + i;
            th->seqno        = htonl(tmp);
        } break;

        case SPECIAL_D:
            /* some compilers can't nest inline assembler.. */
            tmp       = ntohl(th->seqno) + ntohs(IPH_LEN(&cs->cs_ip)) - cs->cs_hlen;
            th->seqno = htonl(tmp);
            break;

        default:
            if (changes & NEW_U) {
                TCPH_SET_FLAG(th, TCP_URG);
                DECODEU(th->urgp);
            } else {
                TCPH_UNSET_FLAG(th, TCP_URG);
            }

            if (changes & NEW_W) {
                DECODES(th->wnd);
            }

            if (changes & NEW_A) {
                DECODEL(th->ackno);
            }

            if (changes & NEW_S) {
                DECODEL(th->seqno);
            }

            break;
    }

    if (changes & NEW_I) {
        DECODES(cs->cs_ip._id);
    } else {
        IPH_ID_SET(&cs->cs_ip, ntohs(IPH_ID(&cs->cs_ip)) + 1);
        IPH_ID_SET(&cs->cs_ip, htons(IPH_ID(&cs->cs_ip)));
    }

    /*
     * At this point, cp points to the first byte of data in the
     * packet.  Fill in the IP total length and update the IP
     * header checksum.
     */
    vjlen = (u_short)(cp - (uint8_t *)n0->payload);

    if (n0->len < vjlen) {
        /*
         * We must have dropped some characters (crc should detect
         * this but the old slip framing won't)
         */
        PPPDEBUG(LOG_INFO, ("vj_uncompress_tcp: head buffer %d too short %d\n", n0->len, vjlen));
        goto bad;
    }

#if BYTE_ORDER == LITTLE_ENDIAN
    tmp = n0->tot_len - vjlen + cs->cs_hlen;
    IPH_LEN_SET(&cs->cs_ip, htons((u_short)tmp));
#else
    IPH_LEN_SET(&cs->cs_ip, htons(n0->tot_len - vjlen + cs->cs_hlen));
#endif

    /* recompute the ip header checksum */
    bp = (u_short *)&cs->cs_ip;
    IPH_CHKSUM_SET(&cs->cs_ip, 0);

    for (tmp = 0; hlen > 0; hlen -= 2) {
        tmp += *bp++;
    }

    tmp = (tmp & 0xffff) + (tmp >> 16);
    tmp = (tmp & 0xffff) + (tmp >> 16);
    IPH_CHKSUM_SET(&cs->cs_ip, (u_short)(~tmp));

    /* Remove the compressed header and prepend the uncompressed header. */
    if (pbuf_header(n0, -((s16_t)(vjlen)))) {
        /* Can we cope with this failing?  Just assert for now */
        LWIP_ASSERT("pbuf_header failed\n", 0);
        goto bad;
    }

    if (LWIP_MEM_ALIGN(n0->payload) != n0->payload) {
        struct pbuf *np, *q;
        u8_t        *bufptr;

        np = pbuf_alloc(PBUF_RAW, n0->len + cs->cs_hlen, PBUF_POOL);

        if (!np) {
            PPPDEBUG(LOG_WARNING, ("vj_uncompress_tcp: realign failed\n"));
            goto bad;
        }

        if (pbuf_header(np, -cs->cs_hlen)) {
            /* Can we cope with this failing?  Just assert for now */
            LWIP_ASSERT("pbuf_header failed\n", 0);
            goto bad;
        }

        bufptr = n0->payload;

        for (q = np; q != NULL; q = q->next) {
            MEMCPY(q->payload, bufptr, q->len);
            bufptr += q->len;
        }

        if (n0->next) {
            pbuf_chain(np, n0->next);
            pbuf_dechain(n0);
        }

        pbuf_free(n0);
        n0 = np;
    }

    if (pbuf_header(n0, cs->cs_hlen)) {
        struct pbuf *np;

        LWIP_ASSERT("vj_uncompress_tcp: cs->cs_hlen <= PBUF_POOL_BUFSIZE", cs->cs_hlen <= PBUF_POOL_BUFSIZE);
        np = pbuf_alloc(PBUF_RAW, cs->cs_hlen, PBUF_POOL);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!np) {
            PPPDEBUG(LOG_WARNING, ("vj_uncompress_tcp: prepend failed\n"));
            goto bad;
        }

        pbuf_cat(np, n0);
        n0 = np;
    }

    LWIP_ASSERT("n0->len >= cs->cs_hlen", n0->len >= cs->cs_hlen);
    MEMCPY(n0->payload, &cs->cs_ip, cs->cs_hlen);

    *nb = n0;

    return vjlen;

bad:
    comp->flags |= VJF_TOSS;
    INCR(vjs_errorin);
    return (-1);
}

#endif /* VJ_SUPPORT */

#endif /* PPP_SUPPORT */
