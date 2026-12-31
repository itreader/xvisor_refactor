/**
 * @file asn1_enc.c
 * @brief SNMP 抽象语法记法一（ISO 8824、8825）编码实现
 *
 * 把类型、长度、整数、对象标识符和原始字节按 ASN.1 格式写入 pbuf 链。
 *
 * @todo 尚未做性能优化，当前优先保证正确性，其次才考虑速度与体积
 */

/*
 * Copyright (c) 2006 Axon Digital Design B.V., The Netherlands.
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
 * Author: Christiaan Simons <christiaan.simons@axon.tv>
 */

#include "lwip/opt.h"

#if LWIP_SNMP /* don't build if not configured for use in lwipopts.h */

#include "lwip/snmp_asn1.h"

/**
 * @brief 计算编码指定长度值所需的字节数
 *
 * @details 小于 0x80 用单字节短形式（1 字节）；小于 0x100 需要 0x81 前缀加
 *          1 个长度字节（2 字节）；其余按 0x82 前缀加 2 个长度字节（3 字节）。
 *
 * @param[in]  length        待编码的主机序长度值
 * @param[out] octets_needed 返回所需的编码字节数
 */
void snmp_asn1_enc_length_cnt(u16_t length, u8_t *octets_needed)
{
    if (length < 0x80U) {
        *octets_needed = 1;
    } else if (length < 0x100U) {
        *octets_needed = 2;
    } else {
        *octets_needed = 3;
    }
}

/**
 * @brief 计算编码一个 u32_t 所需的字节数
 *
 * @details 按 0x80、0x8000、0x800000、0x80000000 四个阈值划分 1 到 4 字节；
 *          达到或超过 0x80000000 时需要额外一个前导 0x00 符号字节，共 5 字节。
 *
 * @param[in]  value         待编码的无符号整数
 * @param[out] octets_needed 返回所需的编码字节数（1 到 5）
 *
 * @note ASN.1 整数始终按有符号数编码，例如 +0xFFFF 编码为 0x00,0xFF,0xFF。
 */
void snmp_asn1_enc_u32t_cnt(u32_t value, u16_t *octets_needed)
{
    if (value < 0x80UL) {
        *octets_needed = 1;
    } else if (value < 0x8000UL) {
        *octets_needed = 2;
    } else if (value < 0x800000UL) {
        *octets_needed = 3;
    } else if (value < 0x80000000UL) {
        *octets_needed = 4;
    } else {
        *octets_needed = 5;
    }
}

/**
 * @brief 计算编码一个 s32_t 所需的字节数
 *
 * @details 负数先按位取反再与正数共用阈值判断，因此 -1 到 -128 与 0 到 127
 *          一样只需 1 个字节；结果范围为 1 到 4 字节。
 *
 * @param[in]  value         待编码的有符号整数
 * @param[out] octets_needed 返回所需的编码字节数（1 到 4）
 */
void snmp_asn1_enc_s32t_cnt(s32_t value, u16_t *octets_needed)
{
    if (value < 0) {
        value = ~value;
    }

    if (value < 0x80L) {
        *octets_needed = 1;
    } else if (value < 0x8000L) {
        *octets_needed = 2;
    } else if (value < 0x800000L) {
        *octets_needed = 3;
    } else {
        *octets_needed = 4;
    }
}

/**
 * @brief 计算编码一个对象标识符所需的字节数
 *
 * @details 前两个子标识会被压缩进一个字节（仅当 ident_len 大于 1），因此先计
 *          1 字节并把指针后移两位；其余每个子标识按 7 位一组计算组数，
 *          每组占一个字节。
 *
 * @param[in]  ident_len     OID 子标识个数
 * @param[in]  ident         指向 OID 子标识数组
 * @param[out] octets_needed 返回所需的编码字节数
 */
void snmp_asn1_enc_oid_cnt(u8_t ident_len, s32_t *ident, u16_t *octets_needed)
{
    s32_t sub_id;
    u8_t  cnt;

    cnt = 0;

    if (ident_len > 1) {
        /* compressed prefix in one octet */
        cnt++;
        ident_len -= 2;
        ident += 2;
    }

    while (ident_len > 0) {
        ident_len--;
        sub_id = *ident;

        sub_id >>= 7;
        cnt++;

        while (sub_id > 0) {
            sub_id >>= 7;
            cnt++;
        }

        ident++;
    }

    *octets_needed = cnt;
}

/**
 * @brief 把 ASN.1 类型字节写入 pbuf 链中的指定偏移
 *
 * @details 沿 pbuf 链累加长度定位 ofs，命中后写入 type；跨 pbuf 时自动定位到
 *          正确的 pbuf 及其内部偏移。
 *
 * @param[in,out] p    输出报文的 pbuf 链
 * @param[in]     ofs  类型字段在链中的字节偏移
 * @param[in]     type 待写入的 ASN.1 类型字节
 *
 * @return ERR_OK 写入成功；ERR_ARG 偏移超出已分配的 pbuf 空间
 */
err_t snmp_asn1_enc_type(struct pbuf *p, u16_t ofs, u8_t type)
{
    u16_t plen, base;
    u8_t *msg_ptr;

    plen = 0;

    while (p != NULL) {
        base = plen;
        plen += p->len;

        if (ofs < plen) {
            msg_ptr = (u8_t *)p->payload;
            msg_ptr += ofs - base;
            *msg_ptr = type;
            return ERR_OK;
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

/**
 * @brief 把主机序长度值按 ASN.1 长度格式写入 pbuf 链
 *
 * @details 小于 0x80 用单字节短形式；小于 0x100 写 0x81 加 1 个长度字节；
 *          其余写 0x82 加 2 个长度字节（大端序）。
 *
 * @param[in,out] p      输出报文的 pbuf 链
 * @param[in]     ofs    长度字段在链中的偏移
 * @param[in]     length 待编码的主机序长度值
 *
 * @return ERR_OK 写入成功；ERR_ARG 偏移超出已分配的 pbuf 空间
 */
err_t snmp_asn1_enc_length(struct pbuf *p, u16_t ofs, u16_t length)
{
    u16_t plen, base;
    u8_t *msg_ptr;

    plen = 0;

    while (p != NULL) {
        base = plen;
        plen += p->len;

        if (ofs < plen) {
            msg_ptr = (u8_t *)p->payload;
            msg_ptr += ofs - base;

            if (length < 0x80) {
                *msg_ptr = (u8_t)length;
                return ERR_OK;
            } else if (length < 0x100) {
                *msg_ptr = 0x81;
                ofs += 1;

                if (ofs >= plen) {
                    /* next octet in next pbuf */
                    p = p->next;

                    if (p == NULL) {
                        return ERR_ARG;
                    }

                    msg_ptr = (u8_t *)p->payload;
                } else {
                    /* next octet in same pbuf */
                    msg_ptr++;
                }

                *msg_ptr = (u8_t)length;
                return ERR_OK;
            } else {
                u8_t i;

                /* length >= 0x100 && length <= 0xFFFF */
                *msg_ptr = 0x82;
                i        = 2;

                while (i > 0) {
                    i--;
                    ofs += 1;

                    if (ofs >= plen) {
                        /* next octet in next pbuf */
                        p = p->next;

                        if (p == NULL) {
                            return ERR_ARG;
                        }

                        msg_ptr = (u8_t *)p->payload;
                        plen += p->len;
                    } else {
                        /* next octet in same pbuf */
                        msg_ptr++;
                    }

                    if (i == 0) {
                        /* least significant length octet */
                        *msg_ptr = (u8_t)length;
                    } else {
                        /* most significant length octet */
                        *msg_ptr = (u8_t)(length >> 8);
                    }
                }

                return ERR_OK;
            }
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

/**
 * @brief 把 u32_t（Counter/Gauge/TimeTicks）按 ASN.1 整数格式写入 pbuf 链
 *
 * @details octets_needed 为 5 时先写一个前导 0x00 符号字节，避免最高位被解释
 *          为负数；随后从最高有效字节到最低有效字节依次写入，最后一个字节
 *          直接取 value 的低 8 位。
 *
 * @param[in,out] p             输出报文的 pbuf 链
 * @param[in]     ofs           值字段在链中的偏移
 * @param[in]     octets_needed 编码长度，取自 snmp_asn1_enc_u32t_cnt()
 * @param[in]     value         待编码的主机序无符号整数
 *
 * @return ERR_OK 编码成功；ERR_ARG 偏移超出已分配的 pbuf 空间
 *
 * @see snmp_asn1_enc_u32t_cnt()
 */
err_t snmp_asn1_enc_u32t(struct pbuf *p, u16_t ofs, u16_t octets_needed, u32_t value)
{
    u16_t plen, base;
    u8_t *msg_ptr;

    plen = 0;

    while (p != NULL) {
        base = plen;
        plen += p->len;

        if (ofs < plen) {
            msg_ptr = (u8_t *)p->payload;
            msg_ptr += ofs - base;

            if (octets_needed == 5) {
                /* not enough bits in 'value' add leading 0x00 */
                octets_needed--;
                *msg_ptr = 0x00;
                ofs += 1;

                if (ofs >= plen) {
                    /* next octet in next pbuf */
                    p = p->next;

                    if (p == NULL) {
                        return ERR_ARG;
                    }

                    msg_ptr = (u8_t *)p->payload;
                    plen += p->len;
                } else {
                    /* next octet in same pbuf */
                    msg_ptr++;
                }
            }

            while (octets_needed > 1) {
                octets_needed--;
                *msg_ptr = (u8_t)(value >> (octets_needed << 3));
                ofs += 1;

                if (ofs >= plen) {
                    /* next octet in next pbuf */
                    p = p->next;

                    if (p == NULL) {
                        return ERR_ARG;
                    }

                    msg_ptr = (u8_t *)p->payload;
                    plen += p->len;
                } else {
                    /* next octet in same pbuf */
                    msg_ptr++;
                }
            }

            /* (only) one least significant octet */
            *msg_ptr = (u8_t)value;
            return ERR_OK;
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

/**
 * @brief 把 s32_t 按 ASN.1 有符号整数格式写入 pbuf 链
 *
 * @details 从最高有效字节开始逐字节右移写出，最低字节直接截取 value 的低 8 位；
 *          负数依赖算术右移完成符号位填充。
 *
 * @param[in,out] p             输出报文的 pbuf 链
 * @param[in]     ofs           值字段在链中的偏移
 * @param[in]     octets_needed 编码长度，取自 snmp_asn1_enc_s32t_cnt()
 * @param[in]     value         待编码的主机序有符号整数
 *
 * @return ERR_OK 编码成功；ERR_ARG 偏移超出已分配的 pbuf 空间
 *
 * @see snmp_asn1_enc_s32t_cnt()
 */
err_t snmp_asn1_enc_s32t(struct pbuf *p, u16_t ofs, u16_t octets_needed, s32_t value)
{
    u16_t plen, base;
    u8_t *msg_ptr;

    plen = 0;

    while (p != NULL) {
        base = plen;
        plen += p->len;

        if (ofs < plen) {
            msg_ptr = (u8_t *)p->payload;
            msg_ptr += ofs - base;

            while (octets_needed > 1) {
                octets_needed--;
                *msg_ptr = (u8_t)(value >> (octets_needed << 3));
                ofs += 1;

                if (ofs >= plen) {
                    /* next octet in next pbuf */
                    p = p->next;

                    if (p == NULL) {
                        return ERR_ARG;
                    }

                    msg_ptr = (u8_t *)p->payload;
                    plen += p->len;
                } else {
                    /* next octet in same pbuf */
                    msg_ptr++;
                }
            }

            /* (only) one least significant octet */
            *msg_ptr = (u8_t)value;
            return ERR_OK;
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

/**
 * @brief 把对象标识符按 ASN.1 格式写入 pbuf 链
 *
 * @details 前两个子标识压缩为一个字节：1.3 直接写 0x2B，否则写
 *          ident[0]*40+ident[1]；其余子标识按 7 位一组、非末组置最高位续接标志
 *          的方式编码。ident_len 小于等于 1 时无法表示，返回 ERR_ARG。
 *
 * @param[in,out] p         输出报文的 pbuf 链
 * @param[in]     ofs       OID 字段在链中的偏移
 * @param[in]     ident_len OID 子标识个数
 * @param[in]     ident     指向 OID 子标识数组
 *
 * @return ERR_OK 编码成功；ERR_ARG 子标识个数不足或偏移超出 pbuf 空间
 */
err_t snmp_asn1_enc_oid(struct pbuf *p, u16_t ofs, u8_t ident_len, s32_t *ident)
{
    u16_t plen, base;
    u8_t *msg_ptr;

    plen = 0;

    while (p != NULL) {
        base = plen;
        plen += p->len;

        if (ofs < plen) {
            msg_ptr = (u8_t *)p->payload;
            msg_ptr += ofs - base;

            if (ident_len > 1) {
                if ((ident[0] == 1) && (ident[1] == 3)) {
                    /* compressed (most common) prefix .iso.org */
                    *msg_ptr = 0x2b;
                } else {
                    /* calculate prefix */
                    *msg_ptr = (u8_t)((ident[0] * 40) + ident[1]);
                }

                ofs += 1;

                if (ofs >= plen) {
                    /* next octet in next pbuf */
                    p = p->next;

                    if (p == NULL) {
                        return ERR_ARG;
                    }

                    msg_ptr = (u8_t *)p->payload;
                    plen += p->len;
                } else {
                    /* next octet in same pbuf */
                    msg_ptr++;
                }

                ident_len -= 2;
                ident += 2;
            } else {
                /* @bug:  allow empty varbinds for symmetry (we must decode them for getnext), allow partial compression??  */
                /* ident_len <= 1, at least we need zeroDotZero (0.0) (ident_len == 2) */
                return ERR_ARG;
            }

            while (ident_len > 0) {
                s32_t sub_id;
                u8_t  shift, tail;

                ident_len--;
                sub_id = *ident;
                tail   = 0;
                shift  = 28;

                while (shift > 0) {
                    u8_t code;

                    code = (u8_t)(sub_id >> shift);

                    if ((code != 0) || (tail != 0)) {
                        tail     = 1;
                        *msg_ptr = code | 0x80;
                        ofs += 1;

                        if (ofs >= plen) {
                            /* next octet in next pbuf */
                            p = p->next;

                            if (p == NULL) {
                                return ERR_ARG;
                            }

                            msg_ptr = (u8_t *)p->payload;
                            plen += p->len;
                        } else {
                            /* next octet in same pbuf */
                            msg_ptr++;
                        }
                    }

                    shift -= 7;
                }

                *msg_ptr = (u8_t)sub_id & 0x7F;

                if (ident_len > 0) {
                    ofs += 1;

                    if (ofs >= plen) {
                        /* next octet in next pbuf */
                        p = p->next;

                        if (p == NULL) {
                            return ERR_ARG;
                        }

                        msg_ptr = (u8_t *)p->payload;
                        plen += p->len;
                    } else {
                        /* next octet in same pbuf */
                        msg_ptr++;
                    }
                }

                /* proceed to next sub-identifier */
                ident++;
            }

            return ERR_OK;
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

/**
 * @brief 把原始字节（八位组串、Opaque）写入 pbuf 链
 *
 * @details 逐字节拷贝 raw_len 个字节，前 raw_len-1 个字节在循环中写出，
 *          最后一个字节单独处理；raw_len 为 0 时循环跳过且不写任何内容。
 *
 * @param[in,out] p       输出报文的 pbuf 链
 * @param[in]     ofs     原始数据在链中的偏移
 * @param[in]     raw_len 原始数据长度（字节）
 * @param[in]     raw     指向待写入的原始数据
 *
 * @return ERR_OK 编码成功；ERR_ARG 偏移超出已分配的 pbuf 空间
 */
err_t snmp_asn1_enc_raw(struct pbuf *p, u16_t ofs, u16_t raw_len, u8_t *raw)
{
    u16_t plen, base;
    u8_t *msg_ptr;

    plen = 0;

    while (p != NULL) {
        base = plen;
        plen += p->len;

        if (ofs < plen) {
            msg_ptr = (u8_t *)p->payload;
            msg_ptr += ofs - base;

            /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









while (raw_len > 1) {
                /* copy raw_len - 1 octets */
                raw_len--;
                *msg_ptr = *raw;
                raw++;
                ofs += 1;

                if (ofs >= plen) {
                    /* next octet in next pbuf */
                    p = p->next;

                    if (p == NULL) {
                        return ERR_ARG;
                    }

                    msg_ptr = (u8_t *)p->payload;
                    plen += p->len;
                } else {
                    /* next octet in same pbuf */
                    msg_ptr++;
                }
            }

            if (raw_len > 0) {
                /* copy last or single octet */
                *msg_ptr = *raw;
            }

            return ERR_OK;
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

#endif /* LWIP_SNMP */
