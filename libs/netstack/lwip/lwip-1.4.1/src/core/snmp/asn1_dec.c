/**
 * @file asn1_dec.c
 * @brief SNMP 抽象语法记法一（ISO 8824、8825）解码实现
 *
 * 从 pbuf 链中解码 ASN.1 类型、长度、无符号/有符号整数、对象标识符和原始字节。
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
 * @brief 从 pbuf 链中取出 ASN.1 类型（tag）字段
 *
 * @details 依次累加各 pbuf 的 len 定位全局偏移 ofs，命中后直接读取该字节；
 *          若整条链遍历完仍未覆盖 ofs，则视为报文截断。
 *
 * @param[in]  p    承载 ASN.1 报文的 pbuf 链
 * @param[in]  ofs  类型字段在整条链中的字节偏移
 * @param[out] type 返回读到的 ASN.1 类型字节
 *
 * @return ERR_OK 读取成功；ERR_ARG 偏移超出报文长度
 */
err_t snmp_asn1_dec_type(struct pbuf *p, u16_t ofs, u8_t *type)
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
            *type = *msg_ptr;
            return ERR_OK;
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

/**
 * @brief 解码 ASN.1 长度字段为 16 位主机序长度
 *
 * @details 支持短形式（首字节小于 0x80）、0x80 不定长形式（向后扫描直到出现
 *          连续两个 0 字节）以及 0x81、0x82 两种定长形式；0x83 及以上编码
 *          超出 64K 表示范围，直接判为解码失败。读取可跨 pbuf，越界时切换到
 *          链上的下一个 pbuf。
 *
 * @param[in]  p           承载长度字段的 pbuf 链
 * @param[in]  ofs         长度字段首字节在链中的偏移
 * @param[out] octets_used 返回长度字段占用的字节数（含长度前缀字节本身）
 * @param[out] length      返回主机序长度值；不定长形式下为扫描过的字节总数
 *
 * @return ERR_OK 解码成功；ERR_ARG 报文中途结束或长度编码过大
 */
err_t snmp_asn1_dec_length(struct pbuf *p, u16_t ofs, u8_t *octets_used, u16_t *length)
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

            if (*msg_ptr < 0x80) {
                /* primitive definite length format */
                *octets_used = 1;
                *length      = *msg_ptr;
                return ERR_OK;
            } else if (*msg_ptr == 0x80) {
                /* constructed indefinite length format, termination with two zero octets */
                u8_t zeros;
                u8_t i;

                *length = 0;
                zeros   = 0;

                while (zeros != 2) {
                    i = 2;

                    while (i > 0) {
                        i--;
                        (*length) += 1;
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

                        if (*msg_ptr == 0) {
                            zeros++;

                            if (zeros == 2) {
                                /* stop while (i > 0) */
                                i = 0;
                            }
                        } else {
                            zeros = 0;
                        }
                    }
                }

                *octets_used = 1;
                return ERR_OK;
            } else if (*msg_ptr == 0x81) {
                /* constructed definite length format, one octet */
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

                *length      = *msg_ptr;
                *octets_used = 2;
                return ERR_OK;
            } else if (*msg_ptr == 0x82) {
                u8_t i;

                /* constructed definite length format, two octets */
                i = 2;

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
                        *length |= *msg_ptr;
                    } else {
                        /* most significant length octet */
                        *length = (*msg_ptr) << 8;
                    }
                }

                *octets_used = 3;
                return ERR_OK;
            } else {
                /* constructed definite length format 3..127 octets, this is too big (>64k) */
                /**  @todo: do we need to accept inefficient codings with many leading zero's? */
                *octets_used = 1 + ((*msg_ptr) & 0x7f);
                return ERR_ARG;
            }
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

/**
 * @brief 把 ASN.1 编码的正整数（Counter/Gauge/TimeTicks）解码为 u32_t
 *
 * @details 仅接受 1 到 5 个字节的编码。首字节最高位为 1 表示负数，直接拒绝；
 *          当长度大于 1 且首字节为 0x00 时，跳过该前导符号字节，再按大端序
 *          逐字节移位拼接到 *value。
 *
 * @param[in]  p     承载整数字段的 pbuf 链
 * @param[in]  ofs   整数字段在链中的偏移
 * @param[in]  len   整数字段的编码长度（字节）
 * @param[out] value 返回主机序无符号整数值
 *
 * @return ERR_OK 解码成功；ERR_ARG 长度非法、值为负或报文截断
 */
err_t snmp_asn1_dec_u32t(struct pbuf *p, u16_t ofs, u16_t len, u32_t *value)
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

            if ((len > 0) && (len < 6)) {
                /* start from zero */
                *value = 0;

                if (*msg_ptr & 0x80) {
                    /* negative, expecting zero sign bit! */
                    return ERR_ARG;
                } else {
                    /* positive */
                    if ((len > 1) && (*msg_ptr == 0)) {
                        /* skip leading "sign byte" octet 0x00 */
                        len--;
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
                }

                /* OR octets with value */
                while (len > 1) {
                    len--;
                    *value |= *msg_ptr;
                    *value <<= 8;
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

                *value |= *msg_ptr;
                return ERR_OK;
            } else {
                return ERR_ARG;
            }
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

/**
 * @brief 把 ASN.1 编码的有符号整数解码为 s32_t
 *
 * @details 仅接受 1 到 4 个字节。首字节最高位决定符号：负数从 -1 开始、
 *          正数从 0 开始，随后逐字节左移合并，并对最低字节做与/或操作以完成
 *          符号扩展；最低字节的位置在编译期按字节序选择。
 *
 * @param[in]  p     承载整数字段的 pbuf 链
 * @param[in]  ofs   整数字段在链中的偏移
 * @param[in]  len   整数字段的编码长度（字节）
 * @param[out] value 返回主机序有符号整数值
 *
 * @return ERR_OK 解码成功；ERR_ARG 长度非法或报文截断
 *
 * @note ASN.1 整数始终按有符号数编码，例如 +0xFFFF 会编码为 0x00,0xFF,0xFF。
 */
err_t snmp_asn1_dec_s32t(struct pbuf *p, u16_t ofs, u16_t len, s32_t *value)
{
    u16_t plen, base;
    u8_t *msg_ptr;
#if BYTE_ORDER == LITTLE_ENDIAN
    u8_t *lsb_ptr = (u8_t *)value;
#endif
#if BYTE_ORDER == BIG_ENDIAN
    u8_t *lsb_ptr = (u8_t *)value + sizeof(s32_t) - 1;
#endif
    u8_t sign;

    plen = 0;

    while (p != NULL) {
        base = plen;
        plen += p->len;

        if (ofs < plen) {
            msg_ptr = (u8_t *)p->payload;
            msg_ptr += ofs - base;

            if ((len > 0) && (len < 5)) {
                if (*msg_ptr & 0x80) {
                    /* negative, start from -1 */
                    *value = -1;
                    sign   = 1;
                } else {
                    /* positive, start from 0 */
                    *value = 0;
                    sign   = 0;
                }

                /* OR/AND octets with value */
                while (len > 1) {
                    len--;

                    if (sign) {
                        *lsb_ptr &= *msg_ptr;
                        *value <<= 8;
                        *lsb_ptr |= 255;
                    } else {
                        *lsb_ptr |= *msg_ptr;
                        *value <<= 8;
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
                }

                if (sign) {
                    *lsb_ptr &= *msg_ptr;
                } else {
                    *lsb_ptr |= *msg_ptr;
                }

                return ERR_OK;
            } else {
                return ERR_ARG;
            }
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

/**
 * @brief 把 ASN.1 编码的对象标识符解码为 s32_t 数组
 *
 * @details 首字节同时压缩了前两个子标识：0x2B 表示常见的 1.3，小于 40 时为
 *          0.x，小于 80 时为 1.(x-40)，否则为 2.(x-80)。后续子标识按 7 位
 *          一组、最高位为续接标志的多字节形式解码。长度为 0 的标识符合法
 *          （getnext 会用到），此时 oid->len 置 0 并返回成功。
 *
 * @param[in]  p   承载 OID 字段的 pbuf 链
 * @param[in]  ofs OID 字段在链中的偏移
 * @param[in]  len OID 字段的编码长度（字节）
 * @param[out] oid 返回解码后的对象标识符，容量为 LWIP_SNMP_OBJ_ID_LEN
 *
 * @return ERR_OK 解码成功；ERR_ARG 子标识过多（超出 oid 容量）、编码畸形或报文截断
 */
err_t snmp_asn1_dec_oid(struct pbuf *p, u16_t ofs, u16_t len, struct snmp_obj_id *oid)
{
    u16_t  plen, base;
    u8_t  *msg_ptr;
    s32_t *oid_ptr;

    plen = 0;

    while (p != NULL) {
        base = plen;
        plen += p->len;

        if (ofs < plen) {
            msg_ptr = (u8_t *)p->payload;
            msg_ptr += ofs - base;

            oid->len = 0;
            oid_ptr  = &oid->id[0];

            if (len > 0) {
                /* first compressed octet */
                if (*msg_ptr == 0x2B) {
                    /* (most) common case 1.3 (iso.org) */
                    *oid_ptr = 1;
                    oid_ptr++;
                    *oid_ptr = 3;
                    oid_ptr++;
                } else if (*msg_ptr < 40) {
                    *oid_ptr = 0;
                    oid_ptr++;
                    *oid_ptr = *msg_ptr;
                    oid_ptr++;
                } else if (*msg_ptr < 80) {
                    *oid_ptr = 1;
                    oid_ptr++;
                    *oid_ptr = (*msg_ptr) - 40;
                    oid_ptr++;
                } else {
                    *oid_ptr = 2;
                    oid_ptr++;
                    *oid_ptr = (*msg_ptr) - 80;
                    oid_ptr++;
                }

                oid->len = 2;
            } else {
                /* accepting zero length identifiers e.g. for
                   getnext operation. uncommon but valid */
                return ERR_OK;
            }

            len--;

            if (len > 0) {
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

            while ((len > 0) && (oid->len < LWIP_SNMP_OBJ_ID_LEN)) {
                /* sub-identifier uses multiple octets */
                if (*msg_ptr & 0x80) {
                    s32_t sub_id = 0;

                    while ((*msg_ptr & 0x80) && (len > 1)) {
                        len--;
                        sub_id = (sub_id << 7) + (*msg_ptr & ~0x80);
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

                    if (!(*msg_ptr & 0x80) && (len > 0)) {
                        /* last octet sub-identifier */
                        len--;
                        sub_id   = (sub_id << 7) + *msg_ptr;
                        *oid_ptr = sub_id;
                    }
                } else {
                    /* !(*msg_ptr & 0x80) sub-identifier uses single octet */
                    len--;
                    *oid_ptr = *msg_ptr;
                }

                if (len > 0) {
                    /* remaining oid bytes available ... */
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

                oid_ptr++;
                oid->len++;
            }

            if (len == 0) {
                /* len == 0, end of oid */
                return ERR_OK;
            } else {
                /* len > 0, oid->len == LWIP_SNMP_OBJ_ID_LEN or malformed encoding */
                return ERR_ARG;
            }
        }

        p = p->next;
    }

    /* p == NULL, ofs >= plen */
    return ERR_ARG;
}

/**
 * @brief 把 ASN.1 原始字节（IP 地址、八位组串、Opaque）拷贝到缓冲区
 *
 * @details 仅当目标缓冲区 raw_len 不小于源长度 len 时才逐字节拷贝；len 为 0
 *          表示空串，直接返回成功。
 *
 * @param[in]  p       承载原始数据的 pbuf 链
 * @param[in]  ofs     原始数据在链中的偏移
 * @param[in]  len     原始数据的编码长度（字节，允许为 0）
 * @param[in]  raw_len 目标缓冲区容量（字节）
 * @param[out] raw     目标缓冲区
 *
 * @return ERR_OK 拷贝成功或空串；ERR_ARG 目标空间不足或报文截断
 */
err_t snmp_asn1_dec_raw(struct pbuf *p, u16_t ofs, u16_t len, u16_t raw_len, u8_t *raw)
{
    u16_t plen, base;
    u8_t *msg_ptr;

    if (len > 0) {
        plen = 0;

        while (p != NULL) {
            base = plen;
            plen += p->len;

            if (ofs < plen) {
                msg_ptr = (u8_t *)p->payload;
                msg_ptr += ofs - base;

                if (raw_len >= len) {
                    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









while (len > 1) {
                        /* copy len - 1 octets */
                        len--;
                        *raw = *msg_ptr;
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

                    /* copy last octet */
                    *raw = *msg_ptr;
                    return ERR_OK;
                } else {
                    /* raw_len < len, not enough dst space */
                    return ERR_ARG;
                }
            }

            p = p->next;
        }

        /* p == NULL, ofs >= plen */
        return ERR_ARG;
    } else {
        /* len == 0, empty string */
        return ERR_OK;
    }
}

#endif /* LWIP_SNMP */
