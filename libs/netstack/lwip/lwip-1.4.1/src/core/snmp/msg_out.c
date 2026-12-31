/**
 * @file msg_out.c
 * @brief SNMP 输出报文处理（RFC1157）
 *
 * 响应与 trap 报文分两遍构造：
 *
 * 第一遍（pass 0）：从后向前遍历输出报文，计算各字段的编码长度；
 * 第二遍（pass 1）：从前向后把内部表示真正编码为 ASN.1 写入 pbuf。
 *
 * Comer 与 Stevens 描述的单遍编码方法需要额外缓冲区并对报文做反转拷贝，
 * 载荷较大（>= 484 字节）时缓冲区开销过高，因此这里采用两遍编码。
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

#include "lwip/netif.h"
#include "lwip/snmp.h"
#include "lwip/snmp_asn1.h"
#include "lwip/snmp_msg.h"
#include "lwip/udp.h"

struct snmp_trap_dst {
    /* destination IP address in network order */
    ip_addr_t dip;
    /* set to 0 when disabled, >0 when enabled */
    u8_t      enable;
};
struct snmp_trap_dst trap_dst[SNMP_TRAP_DESTINATIONS];

/** TRAP message structure */
struct snmp_msg_trap trap_msg;

static u16_t snmp_resp_header_sum(struct snmp_msg_pstat *m_stat, u16_t vb_len);
static u16_t snmp_trap_header_sum(struct snmp_msg_trap *m_trap, u16_t vb_len);
static u16_t snmp_varbind_list_sum(struct snmp_varbind_root *root);

static u16_t snmp_resp_header_enc(struct snmp_msg_pstat *m_stat, struct pbuf *p);
static u16_t snmp_trap_header_enc(struct snmp_msg_trap *m_trap, struct pbuf *p);
static u16_t snmp_varbind_list_enc(struct snmp_varbind_root *root, struct pbuf *p, u16_t ofs);

/**
 * @brief 设置某个 trap 目的地的使能开关
 *
 * @details 索引必须在 0 .. SNMP_TRAP_DESTINATIONS-1 范围内，越界时静默忽略。
 *
 * @param[in] dst_idx trap 目的地索引
 * @param[in] enable  0 表示禁用，非 0 表示启用
 */
void snmp_trap_dst_enable(u8_t dst_idx, u8_t enable)
{
    if (dst_idx < SNMP_TRAP_DESTINATIONS) {
        trap_dst[dst_idx].enable = enable;
    }
}

/**
 * @brief 设置某个 trap 目的地的 IPv4 地址
 *
 * @details 把地址拷贝到 trap_dst 表中；索引越界时静默忽略。
 *
 * @param[in] dst_idx trap 目的地索引
 * @param[in] dst     目的 IPv4 地址
 */
void snmp_trap_dst_ip_set(u8_t dst_idx, ip_addr_t *dst)
{
    if (dst_idx < SNMP_TRAP_DESTINATIONS) {
        ip_addr_set(&trap_dst[dst_idx].dip, dst);
    }
}

/**
 * @brief 向请求方发送 get-response 报文
 *
 * @details 采用两遍编码：第一遍从尾部向前累计变量绑定与响应头各字段的编码
 *          长度，据此一次性分配 pbuf；若分配失败，则把错误状态改为 tooBig、
 *          清空变量绑定列表后重算长度并重试分配一次。第二遍从头到尾把响应头
 *          与变量绑定编码进 pbuf，按 error_status 累加对应的 snmpOut* 统计，
 *          然后连接回源地址/端口发送并断开连接，最后释放 pbuf。
 *
 * @param[in,out] m_stat 当前请求状态，调用者需已填好 outvb、error_status 与 error_index
 *
 * @return ERR_OK 发送成功；ERR_MEM pbuf 分配失败或 UDP 发送时内存不足
 *
 * @note 调用者负责填充 m_stat 中的 outvb 以及 error-status 和 index
 *       （tooBig 错误除外）。
 */
err_t snmp_send_response(struct snmp_msg_pstat *m_stat)
{
    struct snmp_varbind_root emptyvb = {NULL, NULL, 0, 0, 0};
    struct pbuf             *p;
    u16_t                    tot_len;
    err_t                    err;

    /* pass 0, calculate length fields */
    tot_len = snmp_varbind_list_sum(&m_stat->outvb);
    tot_len = snmp_resp_header_sum(m_stat, tot_len);

    /* try allocating pbuf(s) for complete response */
    p       = pbuf_alloc(PBUF_TRANSPORT, tot_len, PBUF_POOL);

    if (p == NULL) {
        LWIP_DEBUGF(SNMP_MSG_DEBUG, ("snmp_snd_response() tooBig\n"));

        /* can't construct reply, return error-status tooBig */
        m_stat->error_status = SNMP_ES_TOOBIG;
        m_stat->error_index  = 0;
        /* pass 0, recalculate lengths, for empty varbind-list */
        tot_len              = snmp_varbind_list_sum(&emptyvb);
        tot_len              = snmp_resp_header_sum(m_stat, tot_len);
        /* retry allocation once for header and empty varbind-list */
        p                    = pbuf_alloc(PBUF_TRANSPORT, tot_len, PBUF_POOL);
    }

    if (p != NULL) {
        /* first pbuf alloc try or retry alloc success */
        u16_t ofs;

        LWIP_DEBUGF(SNMP_MSG_DEBUG, ("snmp_snd_response() p != NULL\n"));

        /* pass 1, size error, encode packet ino the pbuf(s) */
        ofs = snmp_resp_header_enc(m_stat, p);
        snmp_varbind_list_enc(&m_stat->outvb, p, ofs);

        switch (m_stat->error_status) {
            case SNMP_ES_TOOBIG:
                snmp_inc_snmpouttoobigs();
                break;

            case SNMP_ES_NOSUCHNAME:
                snmp_inc_snmpoutnosuchnames();
                break;

            case SNMP_ES_BADVALUE:
                snmp_inc_snmpoutbadvalues();
                break;

            case SNMP_ES_GENERROR:
                snmp_inc_snmpoutgenerrs();
                break;
            default:
                break;
        }

        snmp_inc_snmpoutgetresponses();
        snmp_inc_snmpoutpkts();

        /** @todo do we need separate rx and tx pcbs for threaded case? */
        /** connect to the originating source */
        udp_connect(m_stat->pcb, &m_stat->sip, m_stat->sp);
        err = udp_send(m_stat->pcb, p);

        if (err == ERR_MEM) {
            /** @todo release some memory, retry and return tooBig? tooMuchHassle? */
            err = ERR_MEM;
        } else {
            err = ERR_OK;
        }

        /** disassociate remote address and port with this pcb */
        udp_disconnect(m_stat->pcb);

        pbuf_free(p);
        LWIP_DEBUGF(SNMP_MSG_DEBUG, ("snmp_snd_response() done\n"));
        return err;
    } else {
        /* first pbuf alloc try or retry alloc failed
           very low on memory, couldn't return tooBig */
        return ERR_MEM;
    }
}

/**
 * @brief 向所有已启用的目的地发送通用或企业专用 trap
 *
 * @details 遍历 trap_dst 表，对已启用且地址非零的目的地：记录目的地址，用
 *          ip_route() 查出出口接口并把其源地址填入 agent-addr 字段，设置
 *          generic/specific trap 号；企业专用 trap 使用调用者传入的 eoid，
 *          通用 trap 使用 mib-2.snmp 组 OID。随后填入 sysUpTime，两遍编码
 *          （先算长度再分配 pbuf 编码），累计 snmpOutTraps/snmpOutPkts 后通过
 *          UDP 162 端口发出。
 *
 * @param[in] generic_trap  通用 trap 编号（SNMP_GENTRAP_*），6 表示企业专用
 * @param[in] eoid          企业专用 trap 使用的 enterprise OID
 * @param[in] specific_trap 企业专用 trap 的 specific-trap 编号
 *
 * @return ERR_OK 全部已启用目的地处理完毕；ERR_MEM 某个目的地 pbuf 分配失败
 *
 * @note ip_route() 的返回值未做 NULL 判断即解引用 dst_if->ip_addr，路由不可达时
 *       会访问空指针，属代码现状，本批仅登记不改。
 */
err_t snmp_send_trap(s8_t generic_trap, struct snmp_obj_id *eoid, s32_t specific_trap)
{
    struct snmp_trap_dst *td;
    struct netif         *dst_if;
    ip_addr_t             dst_ip;
    struct pbuf          *p;
    u16_t                 i, tot_len;

    for (i = 0, td = &trap_dst[0]; i < SNMP_TRAP_DESTINATIONS; i++, td++) {
        if ((td->enable != 0) && !ip_addr_isany(&td->dip)) {
            /* network order trap destination */
            ip_addr_copy(trap_msg.dip, td->dip);
            /* lookup current source address for this dst */
            dst_if = ip_route(&td->dip);
            ip_addr_copy(dst_ip, dst_if->ip_addr);
            /* @todo: what about IPv6? */
            trap_msg.sip_raw[0] = ip4_addr1(&dst_ip);
            trap_msg.sip_raw[1] = ip4_addr2(&dst_ip);
            trap_msg.sip_raw[2] = ip4_addr3(&dst_ip);
            trap_msg.sip_raw[3] = ip4_addr4(&dst_ip);
            trap_msg.gen_trap   = generic_trap;
            trap_msg.spc_trap   = specific_trap;

            if (generic_trap == SNMP_GENTRAP_ENTERPRISESPC) {
                /* enterprise-Specific trap */
                trap_msg.enterprise = eoid;
            } else {
                /* generic (MIB-II) trap */
                snmp_get_snmpgrpid_ptr(&trap_msg.enterprise);
            }

            snmp_get_sysuptime(&trap_msg.ts);

            /* pass 0, calculate length fields */
            tot_len = snmp_varbind_list_sum(&trap_msg.outvb);
            tot_len = snmp_trap_header_sum(&trap_msg, tot_len);

            /* allocate pbuf(s) */
            p       = pbuf_alloc(PBUF_TRANSPORT, tot_len, PBUF_POOL);

            if (p != NULL) {
                u16_t ofs;

                /* pass 1, encode packet ino the pbuf(s) */
                ofs = snmp_trap_header_enc(&trap_msg, p);
                snmp_varbind_list_enc(&trap_msg.outvb, p, ofs);

                snmp_inc_snmpouttraps();
                snmp_inc_snmpoutpkts();

                /** send to the TRAP destination */
                udp_sendto(trap_msg.pcb, p, &trap_msg.dip, SNMP_TRAP_PORT);

                pbuf_free(p);
            } else {
                return ERR_MEM;
            }
        }
    }

    return ERR_OK;
}

/**
 * @brief 发送 coldStart 通用 trap
 *
 * @details 先清空 trap 消息的变量绑定链表，再以 generic-trap 0、无企业 OID、
 *          specific-trap 0 调用 snmp_send_trap()。代理启动时由 snmp_init()
 *          调用。
 */
void snmp_coldstart_trap(void)
{
    trap_msg.outvb.head  = NULL;
    trap_msg.outvb.tail  = NULL;
    trap_msg.outvb.count = 0;
    snmp_send_trap(SNMP_GENTRAP_COLDSTART, NULL, 0);
}

/**
 * @brief 在 community 校验失败时发送 authenticationFailure trap
 *
 * @details 读取 mib-2.snmp.snmpEnableAuthenTraps 的当前值，仅当其为 1（启用）
 *          时才清空变量绑定链表并发送 generic-trap 4。
 */
void snmp_authfail_trap(void)
{
    u8_t enable;
    snmp_get_snmpenableauthentraps(&enable);

    if (enable == 1) {
        trap_msg.outvb.head  = NULL;
        trap_msg.outvb.tail  = NULL;
        trap_msg.outvb.count = 0;
        snmp_send_trap(SNMP_GENTRAP_AUTHFAIL, NULL, 0);
    }
}

/**
 * @brief 从尾到头累计响应头各字段的编码长度
 *
 * @details 依次计算 error-index、error-status、request-id、PDU 长度、
 *          community、版本号和整个 SEQUENCE 的类型/长度开销，并把每个字段的
 *          长度及其“长度字段的长度”记录到 m_stat->rhl，供第二遍编码直接使用。
 *
 * @param[in]  m_stat 当前请求状态
 * @param[in]  vb_len 变量绑定列表已占用的编码长度
 *
 * @return 编码整个响应报文所需的总字节数
 */
static u16_t snmp_resp_header_sum(struct snmp_msg_pstat *m_stat, u16_t vb_len)
{
    u16_t                            tot_len;
    struct snmp_resp_header_lengths *rhl;

    rhl     = &m_stat->rhl;
    tot_len = vb_len;
    snmp_asn1_enc_s32t_cnt(m_stat->error_index, &rhl->erridxlen);
    snmp_asn1_enc_length_cnt(rhl->erridxlen, &rhl->erridxlenlen);
    tot_len += 1 + rhl->erridxlenlen + rhl->erridxlen;

    snmp_asn1_enc_s32t_cnt(m_stat->error_status, &rhl->errstatlen);
    snmp_asn1_enc_length_cnt(rhl->errstatlen, &rhl->errstatlenlen);
    tot_len += 1 + rhl->errstatlenlen + rhl->errstatlen;

    snmp_asn1_enc_s32t_cnt(m_stat->rid, &rhl->ridlen);
    snmp_asn1_enc_length_cnt(rhl->ridlen, &rhl->ridlenlen);
    tot_len += 1 + rhl->ridlenlen + rhl->ridlen;

    rhl->pdulen = tot_len;
    snmp_asn1_enc_length_cnt(rhl->pdulen, &rhl->pdulenlen);
    tot_len += 1 + rhl->pdulenlen;

    rhl->comlen = m_stat->com_strlen;
    snmp_asn1_enc_length_cnt(rhl->comlen, &rhl->comlenlen);
    tot_len += 1 + rhl->comlenlen + rhl->comlen;

    snmp_asn1_enc_s32t_cnt(snmp_version, &rhl->verlen);
    snmp_asn1_enc_length_cnt(rhl->verlen, &rhl->verlenlen);
    tot_len += 1 + rhl->verlen + rhl->verlenlen;

    rhl->seqlen = tot_len;
    snmp_asn1_enc_length_cnt(rhl->seqlen, &rhl->seqlenlen);
    tot_len += 1 + rhl->seqlenlen;

    return tot_len;
}

/**
 * @brief 从尾到头累计 trap 头各字段的编码长度
 *
 * @details 依次计算时间戳、specific-trap、generic-trap、agent-addr、
 *          enterprise OID、PDU 长度、community、版本号和整个 SEQUENCE 的
 *          开销，并把各项长度记录到 m_trap->thl，供第二遍编码使用。
 *
 * @param[in]  m_trap trap 消息状态
 * @param[in]  vb_len 变量绑定列表已占用的编码长度
 *
 * @return 编码整个 trap 报文所需的总字节数
 */
static u16_t snmp_trap_header_sum(struct snmp_msg_trap *m_trap, u16_t vb_len)
{
    u16_t                            tot_len;
    struct snmp_trap_header_lengths *thl;

    thl     = &m_trap->thl;
    tot_len = vb_len;

    snmp_asn1_enc_u32t_cnt(m_trap->ts, &thl->tslen);
    snmp_asn1_enc_length_cnt(thl->tslen, &thl->tslenlen);
    tot_len += 1 + thl->tslen + thl->tslenlen;

    snmp_asn1_enc_s32t_cnt(m_trap->spc_trap, &thl->strplen);
    snmp_asn1_enc_length_cnt(thl->strplen, &thl->strplenlen);
    tot_len += 1 + thl->strplen + thl->strplenlen;

    snmp_asn1_enc_s32t_cnt(m_trap->gen_trap, &thl->gtrplen);
    snmp_asn1_enc_length_cnt(thl->gtrplen, &thl->gtrplenlen);
    tot_len += 1 + thl->gtrplen + thl->gtrplenlen;

    thl->aaddrlen = 4;
    snmp_asn1_enc_length_cnt(thl->aaddrlen, &thl->aaddrlenlen);
    tot_len += 1 + thl->aaddrlen + thl->aaddrlenlen;

    snmp_asn1_enc_oid_cnt(m_trap->enterprise->len, &m_trap->enterprise->id[0], &thl->eidlen);
    snmp_asn1_enc_length_cnt(thl->eidlen, &thl->eidlenlen);
    tot_len += 1 + thl->eidlen + thl->eidlenlen;

    thl->pdulen = tot_len;
    snmp_asn1_enc_length_cnt(thl->pdulen, &thl->pdulenlen);
    tot_len += 1 + thl->pdulenlen;

    thl->comlen = sizeof(snmp_publiccommunity) - 1;
    snmp_asn1_enc_length_cnt(thl->comlen, &thl->comlenlen);
    tot_len += 1 + thl->comlenlen + thl->comlen;

    snmp_asn1_enc_s32t_cnt(snmp_version, &thl->verlen);
    snmp_asn1_enc_length_cnt(thl->verlen, &thl->verlenlen);
    tot_len += 1 + thl->verlen + thl->verlenlen;

    thl->seqlen = tot_len;
    snmp_asn1_enc_length_cnt(thl->seqlen, &thl->seqlenlen);
    tot_len += 1 + thl->seqlenlen;

    return tot_len;
}

/**
 * @brief 从尾到头累计变量绑定列表的编码长度
 *
 * @details 对每个 varbind 按值类型计算编码后的值长度 vlen（INTEGER 用有符号
 *          计数，Counter/Gauge/TimeTicks 用无符号计数，OCTET STRING/NULL/
 *          IpAddress/Opaque 直接取值长度，OID 用 OID 计数），再算出 OID 长度
 *          olen、单个 varbind 的 SEQ 长度 seqlen；最后汇总出整个列表的 seqlen，
 *          结果写回 varbind 与 root，供第二遍编码使用。
 *
 * @param[in,out] root 变量绑定链表的根
 *
 * @return 编码整个变量绑定列表所需的总字节数
 */
static u16_t snmp_varbind_list_sum(struct snmp_varbind_root *root)
{
    struct snmp_varbind *vb;
    u32_t               *uint_ptr;
    s32_t               *sint_ptr;
    u16_t                tot_len;

    tot_len = 0;
    vb      = root->tail;

    while (vb != NULL) {
        /* encoded value lenght depends on type */
        switch (vb->value_type) {
            case (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG):
                sint_ptr = (s32_t *)vb->value;
                snmp_asn1_enc_s32t_cnt(*sint_ptr, &vb->vlen);
                break;

            case (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_COUNTER):
            case (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_GAUGE):
            case (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_TIMETICKS):
                uint_ptr = (u32_t *)vb->value;
                snmp_asn1_enc_u32t_cnt(*uint_ptr, &vb->vlen);
                break;

            case (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR):
            case (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_NUL):
            case (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_IPADDR):
            case (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_OPAQUE):
                vb->vlen = vb->value_len;
                break;

            case (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OBJ_ID):
                sint_ptr = (s32_t *)vb->value;
                snmp_asn1_enc_oid_cnt(vb->value_len / sizeof(s32_t), sint_ptr, &vb->vlen);
                break;

            default:
                /* unsupported type */
                vb->vlen = 0;
                break;
        };

        /* encoding length of value length field */
        snmp_asn1_enc_length_cnt(vb->vlen, &vb->vlenlen);

        snmp_asn1_enc_oid_cnt(vb->ident_len, vb->ident, &vb->olen);

        snmp_asn1_enc_length_cnt(vb->olen, &vb->olenlen);

        vb->seqlen = 1 + vb->vlenlen + vb->vlen;

        vb->seqlen += 1 + vb->olenlen + vb->olen;

        snmp_asn1_enc_length_cnt(vb->seqlen, &vb->seqlenlen);

        /* varbind seq */
        tot_len += 1 + vb->seqlenlen + vb->seqlen;

        vb = vb->prev;
    }

    /* varbind-list seq */
    root->seqlen = tot_len;
    snmp_asn1_enc_length_cnt(root->seqlen, &root->seqlenlen);
    tot_len += 1 + root->seqlenlen;

    return tot_len;
}

/**
 * @brief 从前往后把响应头编码进 pbuf
 *
 * @details 按 SEQUENCE、版本号、community、GetResponse PDU、request-id、
 *          error-status、error-index 的顺序写入类型与长度，各字段长度直接取自
 *          snmp_resp_header_sum() 预先算好的 m_stat->rhl。
 *
 * @param[in]     m_stat 当前请求状态
 * @param[in,out] p      输出报文的 pbuf 链
 *
 * @return 头部编码结束后的字节偏移，即变量绑定列表的写入位置
 */
static u16_t snmp_resp_header_enc(struct snmp_msg_pstat *m_stat, struct pbuf *p)
{
    u16_t ofs;

    ofs = 0;
    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_CONSTR | SNMP_ASN1_SEQ));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_stat->rhl.seqlen);
    ofs += m_stat->rhl.seqlenlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_stat->rhl.verlen);
    ofs += m_stat->rhl.verlenlen;
    snmp_asn1_enc_s32t(p, ofs, m_stat->rhl.verlen, snmp_version);
    ofs += m_stat->rhl.verlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_stat->rhl.comlen);
    ofs += m_stat->rhl.comlenlen;
    snmp_asn1_enc_raw(p, ofs, m_stat->rhl.comlen, m_stat->community);
    ofs += m_stat->rhl.comlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_CONTXT | SNMP_ASN1_CONSTR | SNMP_ASN1_PDU_GET_RESP));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_stat->rhl.pdulen);
    ofs += m_stat->rhl.pdulenlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_stat->rhl.ridlen);
    ofs += m_stat->rhl.ridlenlen;
    snmp_asn1_enc_s32t(p, ofs, m_stat->rhl.ridlen, m_stat->rid);
    ofs += m_stat->rhl.ridlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_stat->rhl.errstatlen);
    ofs += m_stat->rhl.errstatlenlen;
    snmp_asn1_enc_s32t(p, ofs, m_stat->rhl.errstatlen, m_stat->error_status);
    ofs += m_stat->rhl.errstatlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_stat->rhl.erridxlen);
    ofs += m_stat->rhl.erridxlenlen;
    snmp_asn1_enc_s32t(p, ofs, m_stat->rhl.erridxlen, m_stat->error_index);
    ofs += m_stat->rhl.erridxlen;

    return ofs;
}

/**
 * @brief 从前往后把 trap 头编码进 pbuf
 *
 * @details 按 SEQUENCE、版本号、community、Trap PDU、enterprise OID、
 *          agent-addr、generic-trap、specific-trap、time-stamp 的顺序写入类型与
 *          长度，各字段长度取自 snmp_trap_header_sum() 预先算好的 m_trap->thl。
 *
 * @param[in]     m_trap trap 消息状态
 * @param[in,out] p      输出报文的 pbuf 链
 *
 * @return 头部编码结束后的字节偏移，即变量绑定列表的写入位置
 */
static u16_t snmp_trap_header_enc(struct snmp_msg_trap *m_trap, struct pbuf *p)
{
    u16_t ofs;

    ofs = 0;
    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_CONSTR | SNMP_ASN1_SEQ));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_trap->thl.seqlen);
    ofs += m_trap->thl.seqlenlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_trap->thl.verlen);
    ofs += m_trap->thl.verlenlen;
    snmp_asn1_enc_s32t(p, ofs, m_trap->thl.verlen, snmp_version);
    ofs += m_trap->thl.verlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_trap->thl.comlen);
    ofs += m_trap->thl.comlenlen;
    snmp_asn1_enc_raw(p, ofs, m_trap->thl.comlen, (u8_t *)&snmp_publiccommunity[0]);
    ofs += m_trap->thl.comlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_CONTXT | SNMP_ASN1_CONSTR | SNMP_ASN1_PDU_TRAP));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_trap->thl.pdulen);
    ofs += m_trap->thl.pdulenlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OBJ_ID));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_trap->thl.eidlen);
    ofs += m_trap->thl.eidlenlen;
    snmp_asn1_enc_oid(p, ofs, m_trap->enterprise->len, &m_trap->enterprise->id[0]);
    ofs += m_trap->thl.eidlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_IPADDR));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_trap->thl.aaddrlen);
    ofs += m_trap->thl.aaddrlenlen;
    snmp_asn1_enc_raw(p, ofs, m_trap->thl.aaddrlen, &m_trap->sip_raw[0]);
    ofs += m_trap->thl.aaddrlen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_trap->thl.gtrplen);
    ofs += m_trap->thl.gtrplenlen;
    snmp_asn1_enc_u32t(p, ofs, m_trap->thl.gtrplen, m_trap->gen_trap);
    ofs += m_trap->thl.gtrplen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_trap->thl.strplen);
    ofs += m_trap->thl.strplenlen;
    snmp_asn1_enc_u32t(p, ofs, m_trap->thl.strplen, m_trap->spc_trap);
    ofs += m_trap->thl.strplen;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_TIMETICKS));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, m_trap->thl.tslen);
    ofs += m_trap->thl.tslenlen;
    snmp_asn1_enc_u32t(p, ofs, m_trap->thl.tslen, m_trap->ts);
    ofs += m_trap->thl.tslen;

    return ofs;
}

/**
 * @brief 从前往后把变量绑定列表编码进 pbuf
 *
 * @details 先写列表的 SEQUENCE 类型与长度，然后对链表中每个 varbind 依次写入
 *          其 SEQ 头、OID 字段和值字段；值按类型分派到 snmp_asn1_enc_s32t()、
 *          snmp_asn1_enc_u32t()、snmp_asn1_enc_raw() 或 snmp_asn1_enc_oid()，
 *          NULL 类型不写值内容。所有长度均使用第一遍累计的结果。
 *
 * @param[in]     root 变量绑定链表的根
 * @param[in,out] p    输出报文的 pbuf 链
 * @param[in]     ofs  列表起始写入偏移
 *
 * @return 列表编码结束后的字节偏移
 */
static u16_t snmp_varbind_list_enc(struct snmp_varbind_root *root, struct pbuf *p, u16_t ofs)
{
    struct snmp_varbind *vb;
    s32_t               *sint_ptr;
    u32_t               *uint_ptr;
    u8_t                *raw_ptr;

    snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_CONSTR | SNMP_ASN1_SEQ));
    ofs += 1;
    snmp_asn1_enc_length(p, ofs, root->seqlen);
    ofs += root->seqlenlen;

    vb = root->head;

    while (vb != NULL) {
        snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_CONSTR | SNMP_ASN1_SEQ));
        ofs += 1;
        snmp_asn1_enc_length(p, ofs, vb->seqlen);
        ofs += vb->seqlenlen;

        snmp_asn1_enc_type(p, ofs, (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OBJ_ID));
        ofs += 1;
        snmp_asn1_enc_length(p, ofs, vb->olen);
        ofs += vb->olenlen;
        snmp_asn1_enc_oid(p, ofs, vb->ident_len, &vb->ident[0]);
        ofs += vb->olen;

        snmp_asn1_enc_type(p, ofs, vb->value_type);
        ofs += 1;
        snmp_asn1_enc_length(p, ofs, vb->vlen);
        ofs += vb->vlenlen;

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (vb->value_type) {
            case (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG):
                sint_ptr = (s32_t *)vb->value;
                snmp_asn1_enc_s32t(p, ofs, vb->vlen, *sint_ptr);
                break;

            case (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_COUNTER):
            case (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_GAUGE):
            case (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_TIMETICKS):
                uint_ptr = (u32_t *)vb->value;
                snmp_asn1_enc_u32t(p, ofs, vb->vlen, *uint_ptr);
                break;

            case (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR):
            case (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_IPADDR):
            case (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_OPAQUE):
                raw_ptr = (u8_t *)vb->value;
                snmp_asn1_enc_raw(p, ofs, vb->vlen, raw_ptr);
                break;

            case (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_NUL):
                break;

            case (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OBJ_ID):
                sint_ptr = (s32_t *)vb->value;
                snmp_asn1_enc_oid(p, ofs, vb->value_len / sizeof(s32_t), sint_ptr);
                break;

            default:
                /* unsupported type */
                break;
        };

        ofs += vb->vlen;

        vb = vb->next;
    }

    return ofs;
}

#endif /* LWIP_SNMP */
